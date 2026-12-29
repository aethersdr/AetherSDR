/*  fcurve.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2016, 2025, 2026 Warren Pratt, NR0V

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.

The author can be reached by email at  

warren@pratt.one

*/

#include "comm.h"

typedef struct _fcimp
{
	int nc;
	int wintype;
	double* A;
	double* impulse;
	FSAMP pfsamp;
}fcimp, *FCIMP;

FCIMP build_fcimp (int nc, int wintype)
{
	FCIMP a = (FCIMP)malloc0(sizeof(fcimp));
	a->nc = nc;
	a->wintype = wintype;
	a->A = (double*)malloc0((nc / 2 + 1) * sizeof(double));
	a->impulse = (double*)malloc0(a->nc * sizeof(complex));
	a->pfsamp = create_fsamp(a->nc, a->wintype);
	return a;
}

void teardown_fcimp (FCIMP a)
{
	destroy_fsamp(a->pfsamp);
	_aligned_free(a->impulse);
	_aligned_free(a->A);
	_aligned_free(a);
}

double* get_pfcpulse(FCIMP a)
{
	return a->impulse;
}

void exec_fcimp (FCIMP a, double f0, double f1, double g0, double g1, 
	int curve, double samplerate, double scale, int ctfmode)
{
	int i;
	double fn, f;
	int mid = a->nc / 2;
	double g0_lin = pow(10.0, g0 / 20.0);
	if (a->nc & 1)
	{
		for (i = 0; i <= mid; i++)
		{
			fn = (double)i / (double)mid;
			f = fn * samplerate / 2.0;
			switch (curve)
			{
			case 0:
				if (f0 > 0.0)
					a->A[i] = scale * (g0_lin * f / f0);
				else
					a->A[i] = 0.0;
				break;
			case 1:
				if (f > 0.0)
					a->A[i] = scale * (g0_lin * f0 / f);
				else
					a->A[i] = 0.0;
				break;
			}
		}
	}
	else
	{
		for (i = 0; i < mid; i++)
		{
			fn = (double)i / (double)mid;
			f = fn * samplerate / 2.0;
			switch (curve)
			{
			case 0:
				if (f0 > 0.0)
					a->A[i] = scale * (g0_lin * f / f0);
				else
					a->A[i] = 0.0;
				break;
			case 1:
				if (f > 0.0)
					a->A[i] = scale * (g0_lin * f0 / f);
				else
					a->A[i] = 0.0;
				break;
			}
		}
	}
	if (ctfmode == 0)
	{
		int k, low, high;
		double lowmag, highmag, flow4, fhigh4;
		if (a->nc & 1)
		{
			low = (int)(2.0 * f0 / samplerate * mid);
			high = (int)(2.0 * f1 / samplerate * mid + 0.5);
			if (low  < 0)   low  = 0;
			if (high < 0)   high = 0;
			if (low  > mid) low  = mid;
			if (high > mid) high = mid;
			lowmag = a->A[low];
			highmag = a->A[high];
			flow4 = pow((double)low / (double)mid, 4.0);
			fhigh4 = pow((double)high / (double)mid, 4.0);
			k = low;
			while (--k >= 0)
			{
				f = (double)k / (double)mid;
				lowmag *= (f * f * f * f) / flow4;
				if (lowmag < 1.0e-100) lowmag = 1.0e-100;
				a->A[k] = lowmag;
			}
			k = high;
			while (++k <= mid)
			{
				f = (double)k / (double)mid;
				highmag *= fhigh4 / (f * f * f * f);
				if (highmag < 1.0e-100) highmag = 1.0e-100;
				a->A[k] = highmag;
			}
		}
		else
		{
			low = (int)(2.0 * f0 / samplerate * mid);
			high = (int)(2.0 * f1 / samplerate * mid + 0.5);
			if (low  < 0)       low  = 0;
			if (high < 0)       high = 0;
			if (low  > mid - 1) low  = mid - 1;
			if (high > mid - 1) high = mid - 1;
			lowmag = a->A[low];
			highmag = a->A[high];
			flow4 = pow((double)low / (double)mid, 4.0);
			fhigh4 = pow((double)high / (double)mid, 4.0);
			k = low;
			while (--k >= 0)
			{
				f = (double)k / (double)mid;
				lowmag *= (f * f * f * f) / flow4;
				if (lowmag < 1.0e-100) lowmag = 1.0e-100;
				a->A[k] = lowmag;
			}
			k = high;
			while (++k < mid)
			{
				f = (double)k / (double)mid;
				highmag *= fhigh4 / (f * f * f * f);
				if (highmag < 1.0e-100) highmag = 1.0e-100;
				a->A[k] = highmag;
			}
		}
	}
	fsamp_exec(a->pfsamp, a->A, a->impulse, 1, 1.0);
}

