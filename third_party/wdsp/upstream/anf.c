/*  anf.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2012, 2013, 2026 Warren Pratt, NR0V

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

typedef struct _anf
{
	int run;
	int position;
	int buff_size;
	double *in_buff;
	double *out_buff;
	int dline_size;
	int mask;
	int n_taps;
	int delay;
	double two_mu;
	double gamma;
	double d [ANF_DLINE_SIZE];
	double w [ANF_DLINE_SIZE];
	int in_idx;

	double lidx;
	double lidx_min;
	double lidx_max;
	double ngamma;
	double den_mult;
	double lincr;
	double ldecr;
	double lidx0;			// lidx and ngamma as created:  flush_anf () puts them back
	double ngamma0;
} anf, *ANF;

ANF create_anf	(
				int run,
				int position,
				int buff_size,
				double *in_buff,
				double *out_buff,
				int dline_size,
				int n_taps,
				int delay,
				double two_mu,
				double gamma,

				double lidx,
				double lidx_min,
				double lidx_max,
				double ngamma,
				double den_mult,
				double lincr,
				double ldecr
			)
{
	ANF a = (ANF) malloc0 (sizeof(anf));
	a->run = run;
	a->position = position;
	a->buff_size = buff_size;
	a->in_buff = in_buff;
	a->out_buff = out_buff;
	a->dline_size = dline_size;
	a->mask = dline_size - 1;
	a->n_taps = n_taps;
	a->delay = delay;
	a->two_mu = two_mu;
	a->gamma = gamma;
	a->in_idx = 0;
	a->lidx = lidx;
	a->lidx_min = lidx_min;
	a->lidx_max = lidx_max;
	a->ngamma = ngamma;
	a->den_mult = den_mult;
	a->lincr = lincr;
	a->ldecr = ldecr;
	a->lidx0 = lidx;
	a->ngamma0 = ngamma;
	
	memset (a->d, 0, sizeof(double) * ANF_DLINE_SIZE);
	memset (a->w, 0, sizeof(double) * ANF_DLINE_SIZE);
	
	return a;
}

void destroy_anf (ANF a)
{
	_aligned_free (a);
}

void xanf(ANF a, int position)
{
    int i, j, idx;
    double c0, c1;
    double y, error, sigma, inv_sigp;
	double nel, nev;
    if (a->run && (a->position == position))
	{
		for (i = 0; i < a->buff_size; i++)
		{
			a->d[a->in_idx] = a->in_buff[2 * i + 0];

			y = 0;
			sigma = 0;

			for (j = 0; j < a->n_taps; j++)
			{
				idx = (a->in_idx + j + a->delay) & a->mask;
				y += a->w[j] * a->d[idx];
				sigma += a->d[idx] * a->d[idx];
			}
			// AetherSDR patch 27: the current sample's energy joins the
			// normalization. While the delay line still holds the near-zero
			// samples ahead of a minimum-phase bandpass's onset, sigma alone
			// lets one update drive the weights far out; this bounds the step
			// relative to the signal at any level, so a weak signal still
			// adapts as fast as 2.2.0's 1e-30 floor lets it (TAPR #12).
			inv_sigp = 1.0 / (sigma + a->d[a->in_idx] * a->d[a->in_idx] + 1e-30);
			error = a->d[a->in_idx] - y;

			a->out_buff[2 * i + 0] = error;
			a->out_buff[2 * i + 1] = 0.0;

			if((nel = error * (1.0 - a->two_mu * sigma * inv_sigp)) < 0.0) nel = -nel;
			if((nev = a->d[a->in_idx] - (1.0 - a->two_mu * a->ngamma) * y - a->two_mu * error * sigma * inv_sigp) < 0.0) nev = -nev;
			if (nev < nel)
			{
				if ((a->lidx += a->lincr) > a->lidx_max) a->lidx = a->lidx_max;
			}
			else
			{
				if ((a->lidx -= a->ldecr) < a->lidx_min) a->lidx = a->lidx_min;
			}
			a->ngamma = a->gamma * (a->lidx * a->lidx) * (a->lidx * a->lidx) * a->den_mult;

			c0 = 1.0 - a->two_mu * a->ngamma;
			c1 = a->two_mu * error * inv_sigp;

			for (j = 0; j < a->n_taps; j++)
			{
				idx = (a->in_idx + j + a->delay) & a->mask;
				a->w[j] = c0 * a->w[j] + c1 * a->d[idx];
			}
			a->in_idx = (a->in_idx + a->mask) & a->mask;
		}
	}
	else if (a->in_buff != a->out_buff)
		memcpy (a->out_buff, a->in_buff, a->buff_size * sizeof (complex));
}

void flush_anf (ANF a)
{
	memset (a->d, 0, sizeof(double) * ANF_DLINE_SIZE);
	memset (a->w, 0, sizeof(double) * ANF_DLINE_SIZE);
	a->in_idx = 0;
	a->lidx = a->lidx0;
	a->ngamma = a->ngamma0;
}

void setBuffers_anf (ANF a, double* in, double* out)
{
	a->in_buff = in;
	a->out_buff = out;
}

void setSamplerate_anf (ANF a, int rate)
{
	flush_anf (a);
}

void setSize_anf (ANF a, int size)
{
	a->buff_size = size;
	flush_anf (a);
}

int getRun_anf (ANF a)
{
	return a->run;
}

int getPosition_anf (ANF a)
{
	return a->position;
}

PORT void
SetRXAANFRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	ANF a = rxa[channel].anf.p;
	if (a->run != run)
	{
		RXAbp1Check (channel, getRun_amd (rxa[channel].amd.p), getRun_snba (rxa[channel].snba.p), 
			getRun_emnr (rxa[channel].emnr.p), getRun_nnrbypass (rxa[channel].nnrbypass.p), 
			run, getRun_anr (rxa[channel].anr.p));
		EnterCriticalSection (&ch[channel].csDSP);
		a->run = run;
		RXAbp1Set (channel);
		flush_anf (a);
		LeaveCriticalSection (&ch[channel].csDSP);
	}
}


PORT void
SetRXAANFVals (int channel, int taps, int delay, double gain, double leakage)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (gain) || !is_finite (leakage)) return;
	if (taps < 1) taps = 1;
	if (taps > ANF_DLINE_SIZE / 2) taps = ANF_DLINE_SIZE / 2;
	if (delay < 1) delay = 1;
	if (delay > ANF_DLINE_SIZE / 2) delay = ANF_DLINE_SIZE / 2;
	if (gain < 0.0) gain = 0.0;
	if (gain > 1.0) gain = 1.0;
	if (leakage < 0.0) leakage = 0.0;
	if (leakage > 1.0) leakage = 1.0;
	ANF a = rxa[channel].anf.p;
	EnterCriticalSection (&ch[channel].csDSP);
	int restart = (a->n_taps != taps || a->delay != delay);
	a->n_taps = taps;
	a->delay = delay;
	a->two_mu = gain;
	a->gamma = leakage;
	if (restart) flush_anf (a);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAANFTaps (int channel, int taps)
{
	if (!unit_open (channel, 0)) return;
	if (taps < 1) taps = 1;
	if (taps > ANF_DLINE_SIZE / 2) taps = ANF_DLINE_SIZE / 2;
	ANF a = rxa[channel].anf.p;
	EnterCriticalSection (&ch[channel].csDSP);
	if (a->n_taps != taps)
	{
		a->n_taps = taps;
		flush_anf (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAANFDelay (int channel, int delay)
{
	if (!unit_open (channel, 0)) return;
	if (delay < 1) delay = 1;
	if (delay > ANF_DLINE_SIZE / 2) delay = ANF_DLINE_SIZE / 2;
	ANF a = rxa[channel].anf.p;
	EnterCriticalSection (&ch[channel].csDSP);
	if (a->delay != delay)
	{
		a->delay = delay;
		flush_anf (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAANFGain (int channel, double gain)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (gain)) return;
	if (gain < 0.0) gain = 0.0;
	if (gain > 1.0) gain = 1.0;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].anf.p->two_mu = gain;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAANFLeakage (int channel, double leakage)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (leakage)) return;
	if (leakage < 0.0) leakage = 0.0;
	if (leakage > 1.0) leakage = 1.0;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].anf.p->gamma = leakage;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAANFPosition (int channel, int position)
{
	if (!unit_open (channel, 0)) return;
	if (position < 0 || position > 1) return;
	ANF a = rxa[channel].anf.p;
	if (a->position == position) return;
	EnterCriticalSection (&ch[channel].csDSP);
	a->position = position;
	RXAbp1Set (channel);
	flush_anf (a);
	LeaveCriticalSection (&ch[channel].csDSP);
}
