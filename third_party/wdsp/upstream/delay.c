/*  delay.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2019, 2026 Warren Pratt, NR0V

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

typedef struct _delay
{
	int run;			// run
	int size;			// number of input samples per buffer
	double* in;			// input buffer
	double* out;		// output buffer
	int rate;			// samplerate
	double tdelta;		// delay increment required (seconds)
	double tdelay;		// delay requested (seconds)

	int L;				// interpolation factor
	int ncoef;			// number of coefficients
	int cpp;			// coefficients per phase
	double ft;			// normalized cutoff frequency
	double* h;			// coefficients
	int snum;			// starting sample number (0 for sub-sample delay)
	int phnum;			// phase number

	int idx_in;			// index for input into ring
	int rsize;			// ring size in complex samples
	double* ring;		// ring buffer

	double adelta;		// actual delay increment
	double adelay;		// actual delay

	double* hp;			// the current phase's taps, contiguous
	long long maxph;	// the longest delay, in phases

	CRITICAL_SECTION cs_update;

} delay, *DELAY;

#define DELAY_LMAX	16384

static void calc_phase (DELAY a)
{
	long long ph;
	double p = 0.5 + a->tdelay / a->adelta;
	if (!(p >= 1.0)) ph = 0;
	else if (p >= (double)a->maxph) ph = a->maxph;
	else ph = (long long)p;
	a->snum = (int)(ph / a->L);
	a->phnum = (int)(ph % a->L);
	a->adelay = a->adelta * ((double)a->snum * (double)a->L + (double)a->phnum);
	for (int j = 0; j < a->cpp; j++)
		a->hp[j] = a->h[a->L - 1 - a->phnum + j * a->L];
}

DELAY create_delay (int run, int size, double* in, double* out, int rate, double tdelta, double tdelay)
{
	DELAY a = (DELAY) malloc0 (sizeof (delay));
	a->run = run;
	a->size = size;
	a->in = in;
	a->out = out;
	a->rate = rate;
	a->tdelta = tdelta;
	a->tdelay = tdelay;
	InitializeCriticalSectionAndSpinCount ( &a->cs_update, 2500 );
	if (a->rate <= 0)
		return a;
	{
		double Ld = 1.0 / (a->tdelta * (double)a->rate);
		if (!(Ld >= 1.0)) a->L = 1;
		else if (Ld >= (double)DELAY_LMAX) a->L = DELAY_LMAX;
		else a->L = (int)(0.5 + Ld);
	}
	a->adelta = 1.0 / ((double)a->rate * (double)a->L);
	a->ft = 0.45 / (double)a->L;
	a->ncoef = (int)(60.0 / a->ft);
	a->ncoef = (a->ncoef / a->L + 1) * a->L;
	a->cpp = a->ncoef / a->L;
	a->maxph = (long long)(WSDEL - 1) * a->L + (a->L - 1);
	a->idx_in = 0;
	a->h = fir_bandpass (a->ncoef,-a->ft, +a->ft, 1.0, 1, 0, (double)a->L);	
	a->rsize = a->cpp + (WSDEL - 1);
	a->ring = (double *) malloc0 (2 * a->rsize * sizeof (complex));
	a->hp = (double *) malloc0 (a->cpp * sizeof (double));
	calc_phase (a);
	return a;
}

void destroy_delay (DELAY a)
{
	DeleteCriticalSection (&a->cs_update);
	_aligned_free (a->hp);
	_aligned_free (a->ring);
	_aligned_free (a->h);
	_aligned_free (a);
}

void flush_delay (DELAY a)
{
	if (a->ring) memset (a->ring, 0, 2 * a->rsize * sizeof (complex));
	a->idx_in = 0;
}

void xdelay (DELAY a)
{
	EnterCriticalSection (&a->cs_update);
	if (a->run && a->ring)
	{
		int i, j, n;
		double Itmp, Qtmp;
		const double* w;
		for (i = 0; i < a->size; i++)
		{
			a->ring[2 * a->idx_in + 0] = a->ring[2 * (a->idx_in + a->rsize) + 0] = a->in[2 * i + 0];
			a->ring[2 * a->idx_in + 1] = a->ring[2 * (a->idx_in + a->rsize) + 1] = a->in[2 * i + 1];
			Itmp = 0.0;
			Qtmp = 0.0;
			if ((n = a->idx_in + a->snum) >= a->rsize) n -= a->rsize;
			w = a->ring + 2 * n;
			for (j = 0; j < a->cpp; j++)
			{
				Itmp += w[2 * j + 0] * a->hp[j];
				Qtmp += w[2 * j + 1] * a->hp[j];
			}
			a->out[2 * i + 0] = Itmp;
			a->out[2 * i + 1] = Qtmp;
			if (--a->idx_in < 0) a->idx_in = a->rsize - 1;
		}
	}
	else if (a->out != a->in)
		memcpy (a->out, a->in, a->size * sizeof (complex));
	LeaveCriticalSection (&a->cs_update);
}

void SetDelayRun (DELAY a, int run)
{
	EnterCriticalSection (&a->cs_update);
	a->run = run;
	LeaveCriticalSection (&a->cs_update);
}

double SetDelayValue (DELAY a, double tdelay)
{
	double adelay;
	EnterCriticalSection (&a->cs_update);
	a->tdelay = tdelay;
	if (a->ring) calc_phase (a);
	adelay = a->adelay;
	LeaveCriticalSection (&a->cs_update);
	return adelay;
}

double GetDelayValue (DELAY a)
{
	return a->tdelay;
}

void SetDelayBuffs (DELAY a, int size, double* in, double* out)
{
	EnterCriticalSection (&a->cs_update);
	a->size = size;
	a->in = in;
	a->out = out;
	LeaveCriticalSection (&a->cs_update);
}
