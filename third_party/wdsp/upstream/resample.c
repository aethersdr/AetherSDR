/*  resample.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2025, 2026 Warren Pratt, NR0V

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

typedef struct _resampleF
{
	int run;			// run
	int size;			// number of input samples per buffer
	float* in;			// input buffer for resampler
	float* out;			// output buffer for resampler
	int idx_in;			// index for input into ring
	int ncoef;			// number of coefficients
	int L;				// interpolation factor
	int M;				// decimation factor
	double* h;			// coefficients
	int ringsize;		// number of values the ring buffer holds
	double* ring;		// ring buffer
	int cpp;			// coefficients of the phase
	int phnum;			// phase number
} resampleF, *RESAMPLEF;

static void calc_resample (RESAMPLE a)
{
	int x, y, z;
	int i, j, k;
	int min_rate;
	double full_rate;
	double fc_norm_high, fc_norm_low;
	double* impulse;
	a->fc = a->fcin;
	a->ncoef = a->ncoefin;
	a->h = NULL;
	a->ring = NULL;
	a->ringsize = 0;
	a->cpp = 0;
	a->idx_in = 0;
	a->phnum = 0;
	if ((x = a->in_rate)  <= 0) return;
	if ((y = a->out_rate) <= 0) return;
	while (y != 0)
	{
		z = y;
		y = x % y;
		x = z;
	}
	a->L = a->out_rate / x;
	a->M = a->in_rate / x;
	if (a->in_rate < a->out_rate) min_rate = a->in_rate;
	else min_rate = a->out_rate;
	if (a->fc == 0.0) a->fc = 0.45 * (double)min_rate;
	full_rate = (double)a->in_rate * (double)a->L;
	fc_norm_high = a->fc / full_rate;
	if (a->fc_low < 0.0)
		fc_norm_low = - fc_norm_high;
	else
		fc_norm_low = a->fc_low / full_rate;
	if (a->ncoef == 0) a->ncoef = (int)(140.0 * full_rate / min_rate);
	a->ncoef = (a->ncoef / a->L + 1) * a->L;
	a->cpp = a->ncoef / a->L;
	a->h = (double *)malloc0(a->ncoef * sizeof(double));
	impulse = fir_bandpass(a->ncoef, fc_norm_low, fc_norm_high, 1.0, 1, 0, a->gain * (double)a->L);
	i = 0;
	for (j = 0; j < a->L; j++)
		for (k = 0; k < a->ncoef; k += a->L)
			a->h[i++] = impulse[j + k];
	a->ringsize = a->cpp;
	a->ring = (double *)malloc0(2 * a->ringsize * sizeof(complex));
	a->idx_in = a->ringsize - 1;
	a->phnum = 0;
	_aligned_free(impulse);
}

static void decalc_resample (RESAMPLE a)
{
	_aligned_free(a->ring);
	_aligned_free(a->h);
	a->ring = NULL;
	a->h = NULL;
}

PORT
RESAMPLE create_resample ( int run, int size, double* in, double* out, int in_rate, int out_rate, double fc, int ncoef, double gain)
{
	RESAMPLE a = (RESAMPLE) malloc0 (sizeof (resample));
	
	a->run = run;
	a->size = size;
	a->in = in;
	a->out = out;
	a->in_rate = in_rate;
	a->out_rate = out_rate;
	a->fcin = fc;
	a->fc_low = -1.0;
	a->ncoefin = ncoef;
	a->gain = gain;
	calc_resample (a);
	return a;
}

PORT
void destroy_resample (RESAMPLE a)
{
	decalc_resample (a);
	_aligned_free (a);
}

PORT
void flush_resample (RESAMPLE a)
{
	if (a->ring) memset (a->ring, 0, 2 * a->ringsize * sizeof (complex));
	a->idx_in = a->ringsize - 1;
	a->phnum = 0;
}

PORT
int xresample (RESAMPLE a)
{
	int outsamps = 0;
	if (a->run && a->ring)
	{
		int i, j, n;
		double I, Q;

		int cpp = a->cpp;
		int idx_in = a->idx_in;
		int ringsize = a->ringsize;
		double* h = a->h;
		double* ring = a->ring;
		const double* w;

		for (i = 0; i < a->size; i++)
		{
			ring[2 * idx_in + 0] = ring[2 * (idx_in + ringsize) + 0] = a->in[2 * i + 0];
			ring[2 * idx_in + 1] = ring[2 * (idx_in + ringsize) + 1] = a->in[2 * i + 1];
			w = ring + 2 * idx_in;
			while (a->phnum < a->L)
			{
				I = 0.0;
				Q = 0.0;
				n = cpp * a->phnum;
				for (j = 0; j < cpp; j++)
				{
					I += h[n + j] * w[2 * j + 0];
					Q += h[n + j] * w[2 * j + 1];
				}
				a->out[2 * outsamps + 0] = I;
				a->out[2 * outsamps + 1] = Q;
				outsamps++;
				a->phnum += a->M;
			}
			a->phnum -= a->L;
			if (--idx_in < 0) idx_in = a->ringsize - 1;
		}
		a->idx_in = idx_in;
	}
	else if (a->run)
		;
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->size * sizeof (complex));
	return outsamps;
}

void setBuffers_resample(RESAMPLE a, double* in, double* out)
{
	a->in = in;
	a->out = out;
}

void setSize_resample(RESAMPLE a, int size)
{
	a->size = size;
	flush_resample (a);
}

void setInRate_resample(RESAMPLE a, int rate)
{
	if (rate <= 0) return;
	decalc_resample (a);
	a->in_rate = rate;
	calc_resample (a);
}

void setOutRate_resample(RESAMPLE a, int rate)
{
	if (rate <= 0) return;
	decalc_resample (a);
	a->out_rate = rate;
	calc_resample (a);
}

void setFCLow_resample (RESAMPLE a, double fc_low)
{
	if (fc_low != a->fc_low)
	{
		decalc_resample (a);
		a->fc_low = fc_low;
		calc_resample (a);
	}
}

void setBandwidth_resample (RESAMPLE a, double fc_low, double fc_high)
{
	if (fc_low != a->fc_low || fc_high != a->fcin)
	{
		decalc_resample (a);
		a->fc_low = fc_low;
		a->fcin = fc_high;
		calc_resample (a);
	}
}

PORT
void* create_resampleV (int in_rate, int out_rate)
{
	return (void *)create_resample (1, 0, 0, 0, in_rate, out_rate, 0.0, 0, 1.0);
}

PORT
void xresampleV (double* input, double* output, int numsamps, int* outsamps, void* ptr)
{
	RESAMPLE a = (RESAMPLE)ptr;
	a->in = input;
	a->out = output;
	a->size = numsamps;
	*outsamps = xresample(a);
}

PORT
void destroy_resampleV (void* ptr)
{
	destroy_resample ( (RESAMPLE)ptr );
}

static RESAMPLEF create_resampleF ( int run, int size, float* in, float* out, int in_rate, int out_rate)
{
	RESAMPLEF a = (RESAMPLEF) malloc0 (sizeof (resampleF));
	int x, y, z;
	int i, j, k;
	int min_rate;
	double full_rate;
	double fc;
	double fc_norm;
	double* impulse;
	a->run = run;
	a->size = size;
	a->in = in;
	a->out = out;
	if ((x = in_rate)  <= 0) return a;
	if ((y = out_rate) <= 0) return a;
	while (y != 0)
	{
		z = y;
		y = x % y;
		x = z;
    }
	a->L = out_rate / x;
	a->M = in_rate / x;
	if (in_rate < out_rate) min_rate = in_rate;
	else min_rate = out_rate;
	fc = 0.45 * (double)min_rate;
	full_rate = (double)in_rate * (double)a->L;
	fc_norm = fc / full_rate;
	a->ncoef = (int)(60.0 / fc_norm);
	a->ncoef = (a->ncoef / a->L + 1) * a->L;
	a->cpp = a->ncoef / a->L;
	a->h = (double *) malloc0 (a->ncoef * sizeof (double));
	impulse = fir_bandpass (a->ncoef, -fc_norm, +fc_norm, 1.0, 1, 0, (double)a->L);
	i = 0;
	for (j = 0; j < a->L; j ++)
		for (k = 0; k < a->ncoef; k += a->L)
			a->h[i++] = impulse[j + k];
	a->ringsize = a->cpp;
	a->ring = (double *) malloc0 (2 * a->ringsize * sizeof (double));
	a->idx_in = a->ringsize - 1;
	a->phnum = 0;
	_aligned_free (impulse);
	return a;
}

static void destroy_resampleF (RESAMPLEF a)
{
	_aligned_free (a->ring);
	_aligned_free (a->h);
	_aligned_free (a);
}

void flush_resampleF (RESAMPLEF a)
{
	if (a->ring) memset (a->ring, 0, 2 * a->ringsize * sizeof (double));
	a->idx_in = a->ringsize - 1;
	a->phnum = 0;
}

static int xresampleF (RESAMPLEF a)
{
	int outsamps = 0;
	if (a->run && a->ring)
	{
		int i, j, n;
		double I;
		const double* w;

		for (i = 0; i < a->size; i++)
		{
			a->ring[a->idx_in] = a->ring[a->idx_in + a->ringsize] = (double)a->in[i];
			w = a->ring + a->idx_in;

			while (a->phnum < a->L)
			{
				I = 0.0;
				n = a->cpp * a->phnum;
				for (j = 0; j < a->cpp; j++)
					I += a->h[n + j] * w[j];
				a->out[outsamps] = (float)I;

				outsamps++;
				a->phnum += a->M;
			}
			a->phnum -= a->L;
			if (--a->idx_in < 0) a->idx_in = a->ringsize - 1;
		}
	}
	else if (a->run)
		;
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->size * sizeof (float));
	return outsamps;
}

PORT
void* create_resampleFV (int in_rate, int out_rate)
{
	return (void *)create_resampleF (1, 0, 0, 0, in_rate, out_rate);
}

PORT
void xresampleFV (float* input, float* output, int numsamps, int* outsamps, void* ptr)
{
	RESAMPLEF a = (RESAMPLEF)ptr;
	a->in = input;
	a->out = output;
	a->size = numsamps;
	*outsamps = xresampleF(a);
}

PORT
void destroy_resampleFV (void* ptr)
{
	destroy_resampleF ( (RESAMPLEF)ptr );
}
