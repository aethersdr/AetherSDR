/*  siphon.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2024, 2026 Warren Pratt, NR0V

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

typedef struct _siphon
{
	int run;
	int position;
	int mode;
	int disp;
	int insize;
	double* in;
	int sipsize;	// NOTE:  sipsize MUST BE A POWER OF TWO!!
	double* sipbuff;
	int outsize;
	int idx;
	double* sipout;
	int fftsize;
	double* specout;
	volatile long specmode;
	fftw_plan sipplan;
	double* window;
	CRITICAL_SECTION update;
	int n_alloc_disps;			// number of additional allocated displays for this channel
	int* alloc_run;				// vector of 'run' variables for the add'l allocated disps
	int* alloc_disp;			// vector of 'disp' identifiers for the additional allocated disps
} siphon, *SIPHON;

static void build_window (SIPHON a)
{
	int i;
	double arg0, cosphi;
	double sum, scale;
	arg0 = 2.0 * PI / ((double)a->fftsize - 1.0);
	sum = 0.0;
	for (i = 0; i < a->fftsize; i++)
	{
		cosphi = cos (arg0 * (double)i);
		a->window[i] = blackman_harris_7 (cosphi);
		sum += a->window[i];
	}
	scale = 1.0 / sum;
	for (i = 0; i < a->fftsize; i++)
		a->window[i] *= scale;
}

SIPHON create_siphon (int run, int position, int mode, int disp, int insize, 
	double* in, int sipsize, int fftsize, int specmode)
{
	SIPHON a = (SIPHON) malloc0 (sizeof (siphon));
	a->run = run;
	a->position = position;
	a->mode = mode;
	a->disp = disp;
	a->insize = insize;
	a->in = in;
	a->sipsize = sipsize;
	a->fftsize = fftsize;
	a->specmode = specmode;
	a->sipbuff = (double *) malloc0 (a->sipsize * sizeof (complex));
	a->idx = 0;
	a->sipout  = (double *) malloc0 (a->sipsize * sizeof (complex));
	a->specout = (double *) malloc0 (a->fftsize * sizeof (complex));
	a->sipplan = wdsp_plan_dft_1d (a->fftsize, (fftw_complex *)a->sipout, (fftw_complex *)a->specout, FFTW_FORWARD, FFTW_PATIENT);
	a->window  = (double *) malloc0 (a->fftsize * sizeof (complex));
	InitializeCriticalSectionAndSpinCount(&a->update, 2500);
	build_window (a);
	a->n_alloc_disps = 0;
	a->alloc_run  = (int*) malloc0 (dMAX_DISPLAYS * sizeof(int));
	a->alloc_disp = (int*) malloc0 (dMAX_DISPLAYS * sizeof(int));
	return a;
}

void destroy_siphon (SIPHON a)
{
	_aligned_free (a->alloc_disp);
	_aligned_free (a->alloc_run);
	DeleteCriticalSection (&a->update);
	wdsp_destroy_plan (a->sipplan);
	_aligned_free (a->window);
	_aligned_free (a->specout);
	_aligned_free (a->sipout);
	_aligned_free (a->sipbuff);
	_aligned_free (a);
}

void flush_siphon (SIPHON a)
{
	EnterCriticalSection (&a->update);
	memset (a->sipbuff, 0, a->sipsize * sizeof (complex));
	memset (a->sipout , 0, a->sipsize * sizeof (complex));
	memset (a->specout, 0, a->fftsize * sizeof (complex));
	a->idx = 0;
	LeaveCriticalSection (&a->update);
}

void xsiphon (SIPHON a, int pos)
{
	int first, second, i;
	EnterCriticalSection(&a->update);
	if (a->run && a->position == pos)
	{
		switch (a->mode)
		{
		case 0:
			if (a->insize >= a->sipsize)
				memcpy (a->sipbuff, &(a->in[2 * (a->insize - a->sipsize)]), a->sipsize * sizeof (complex));
			else
			{
				if (a->insize > (a->sipsize - a->idx))
				{
					first = a->sipsize - a->idx;
					second = a->insize - first;
				}
				else
				{
					first = a->insize;
					second = 0;
				}
				memcpy (a->sipbuff + 2 * a->idx, a->in, first * sizeof (complex));
				memcpy (a->sipbuff, a->in + 2 * first, second * sizeof (complex));
				if ((a->idx += a->insize) >= a->sipsize) a->idx -= a->sipsize;
			}
			break;
		case 1:
			Spectrum0 (1, a->disp, 0, 0, a->in);
			for (i = 0; i < a->n_alloc_disps; i++)
				Spectrum0 (a->alloc_run[i], a->alloc_disp[i], 0, 0, a->in);
			break;
		}
	}
	LeaveCriticalSection(&a->update);
}

void setBuffers_siphon (SIPHON a, double* in)
{
	a->in = in;
}

void setSamplerate_siphon (SIPHON a, int rate)
{
	flush_siphon (a);
}

void setSize_siphon (SIPHON a, int size)
{
	a->insize = size;
	flush_siphon (a);
}

static void suck (SIPHON a)
{
	if (a->outsize <= a->sipsize)
	{
		int mask = a->sipsize - 1;
		int j = (a->idx - a->outsize) & mask;
		int size = a->sipsize - j;
		if (size >= a->outsize)
			memcpy (a->sipout, &(a->sipbuff[2 * j]), a->outsize * sizeof (complex));
		else
		{
			memcpy (a->sipout, &(a->sipbuff[2 * j]), size * sizeof (complex));
			memcpy (&(a->sipout[2 * size]), a->sipbuff, (a->outsize - size) * sizeof (complex));
		}
	}
}

static void sip_spectrum (SIPHON a)
{
	int i;
	for (i = 0; i < a->fftsize; i++)
	{
		a->sipout[2 * i + 0] *= a->window[i];
		a->sipout[2 * i + 1] *= a->window[i];
	}
	fftw_execute (a->sipplan);
}

PORT
void RXAGetaSipF (int channel, float* out, int size)
{
	if (!unit_open (channel, 0)) return;
	SIPHON a= rxa[channel].sip1.p;
	int i;
	EnterCriticalSection (&a->update);
	if (size < 0 || size > a->sipsize)
	{
		LeaveCriticalSection (&a->update);
		return;
	}
	a->outsize = size;
	suck (a);
	for (i = 0; i < size; i++)
	{
		out[i] = (float)a->sipout[2 * i + 0];
	}
	LeaveCriticalSection (&a->update);
}

PORT
void RXAGetaSipF1 (int channel, float* out, int size)
{
	if (!unit_open (channel, 0)) return;
	SIPHON a= rxa[channel].sip1.p;
	int i;
	EnterCriticalSection (&a->update);
	if (size < 0 || size > a->sipsize)
	{
		LeaveCriticalSection (&a->update);
		return;
	}
	a->outsize = size;
	suck (a);
	for (i = 0; i < size; i++)
	{
		out[2 * i + 0] = (float)a->sipout[2 * i + 0];
		out[2 * i + 1] = (float)a->sipout[2 * i + 1];
	}
	LeaveCriticalSection (&a->update);
}

PORT
void TXASetSipPosition (int channel, int pos)
{
	if (!unit_open (channel, 1)) return;
	SIPHON a = txa[channel].sip1.p;
	EnterCriticalSection (&a->update);
	a->position = pos;
	LeaveCriticalSection (&a->update);
}

PORT
void TXASetSipMode (int channel, int mode)
{
	if (!unit_open (channel, 1)) return;
	SIPHON a = txa[channel].sip1.p;
	EnterCriticalSection (&a->update);
	a->mode = mode;
	LeaveCriticalSection (&a->update);
}

PORT
void TXASetSipDisplay (int channel, int disp)
{
	if (!unit_open (channel, 1)) return;
	SIPHON a = txa[channel].sip1.p;
	EnterCriticalSection (&a->update);
	a->disp = disp;
	LeaveCriticalSection (&a->update);
}

PORT
void TXAGetaSipF (int channel, float* out, int size)
{
	if (!unit_open (channel, 1)) return;
	SIPHON a = txa[channel].sip1.p;
	int i;
	EnterCriticalSection (&a->update);
	if (size < 0 || size > a->sipsize)
	{
		LeaveCriticalSection (&a->update);
		return;
	}
	a->outsize = size;
	suck (a);
	for (i = 0; i < size; i++)
	{
		out[i] = (float)a->sipout[2 * i + 0];
	}
	LeaveCriticalSection (&a->update);
}

PORT
void TXAGetaSipF1 (int channel, float* out, int size)
{
	if (!unit_open (channel, 1)) return;
	SIPHON a = txa[channel].sip1.p;
	int i;
	EnterCriticalSection (&a->update);
	if (size < 0 || size > a->sipsize)
	{
		LeaveCriticalSection (&a->update);
		return;
	}
	a->outsize = size;
	suck (a);
	for (i = 0; i < size; i++)
	{
		out[2 * i + 0] = (float)a->sipout[2 * i + 0];
		out[2 * i + 1] = (float)a->sipout[2 * i + 1];
	}
	LeaveCriticalSection (&a->update);
}

PORT
void TXASetSipSpecmode (int channel, int mode)
{
	if (!unit_open (channel, 1)) return;
	SIPHON a = txa[channel].sip1.p;
	if (mode == 0)
		InterlockedBitTestAndReset (&a->specmode, 0);
	else
		InterlockedBitTestAndSet   (&a->specmode, 0);
}

PORT
void TXAGetSpecF1 (int channel, float* out)
{
	if (!unit_open (channel, 1)) return;
	SIPHON a = txa[channel].sip1.p;
	int i, j, mid, m, n;
	EnterCriticalSection (&a->update);
	a->outsize = a->fftsize;
	suck (a);
	sip_spectrum (a);
	mid = a->fftsize / 2;
	if (!InterlockedAnd (&a->specmode, 1))
		for (i = 0, j = mid; i < mid; i++, j++)
		{
			out[i] = (float)(10.0 * mlog10 (a->specout[2 * j + 0] * a->specout[2 * j + 0] + a->specout[2 * j + 1] * a->specout[2 * j + 1] + 1.0e-60));
			out[j] = (float)(10.0 * mlog10 (a->specout[2 * i + 0] * a->specout[2 * i + 0] + a->specout[2 * i + 1] * a->specout[2 * i + 1] + 1.0e-60));
		}
	else
		for (i = 0, j = mid - 1, m = mid, n = a->fftsize - 1; i < mid; i++, j--, m++, n--)
		{
			out[i] = (float)(10.0 * mlog10 (a->specout[2 * j + 0] * a->specout[2 * j + 0] + a->specout[2 * j + 1] * a->specout[2 * j + 1] + 1.0e-60));
			out[m] = (float)(10.0 * mlog10 (a->specout[2 * n + 0] * a->specout[2 * n + 0] + a->specout[2 * n + 1] * a->specout[2 * n + 1] + 1.0e-60));
		}
	LeaveCriticalSection (&a->update);
}

PORT
void TXASetSipAllocDisps (int channel, int n_alloc_disps, int* alloc_run, int* alloc_disp)
{
	if (!unit_open (channel, 1)) return;
	SIPHON a = txa[channel].sip1.p;
	int i;
	EnterCriticalSection(&a->update);
	if (n_alloc_disps < 0 || n_alloc_disps > dMAX_DISPLAYS ||
		(n_alloc_disps > 0 && (alloc_run == 0 || alloc_disp == 0)))
	{
		LeaveCriticalSection(&a->update);
		return;
	}
	a->n_alloc_disps = n_alloc_disps;
	for (i = 0; i < a->n_alloc_disps; i++)
	{
		a->alloc_run[i]  = alloc_run[i];
		a->alloc_disp[i] = alloc_disp[i];
	}
	LeaveCriticalSection(&a->update);
}

#define MAX_EXT_SIPHONS	(2)
static __declspec (align (16)) SIPHON psiphon[MAX_EXT_SIPHONS];

static int ext_siphon (int id)
{
	return id >= 0 && id < MAX_EXT_SIPHONS && psiphon[id] != NULL;
}

PORT
void create_siphonEXT (int id, int run, int insize, int sipsize, int fftsize, int specmode)
{
	if (id < 0 || id >= MAX_EXT_SIPHONS) return;
	if (insize < 1 || !is_pow2 (sipsize) || !is_pow2 (fftsize) || fftsize > sipsize) return;
	if (psiphon[id]) destroy_siphon (psiphon[id]);
	psiphon[id] = create_siphon (run, 0, 0, 0, insize, 0, sipsize, fftsize, specmode);
}

PORT
void destroy_siphonEXT (int id)
{
	if (!ext_siphon (id)) return;
	destroy_siphon (psiphon[id]);
	psiphon[id] = NULL;
}

PORT
void flush_siphonEXT (int id)
{
	if (!ext_siphon (id)) return;
	flush_siphon (psiphon[id]);
}

PORT
void xsiphonEXT (int id, double* buff)
{
	SIPHON a;
	if (!ext_siphon (id) || buff == NULL) return;
	a = psiphon[id];
	a->in = buff;
	xsiphon (a, 0);
}

PORT
void GetaSipF1EXT (int id, float* out, int size)
{
	SIPHON a;
	int i;
	if (!ext_siphon (id) || out == NULL) return;
	a = psiphon[id];
	EnterCriticalSection (&a->update);
	if (size < 0 || size > a->sipsize)
	{
		LeaveCriticalSection (&a->update);
		return;
	}
	a->outsize = size;
	suck (a);
	for (i = 0; i < size; i++)
	{
		out[2 * i + 0] = (float)a->sipout[2 * i + 0];
		out[2 * i + 1] = (float)a->sipout[2 * i + 1];
	}
	LeaveCriticalSection (&a->update);
}

PORT
void SetSiphonInsize (int id, int size)
{
	SIPHON a;
	if (!ext_siphon (id) || size < 1) return;
	a = psiphon[id];
	EnterCriticalSection (&a->update);
	a->insize = size;
	LeaveCriticalSection (&a->update);
}
