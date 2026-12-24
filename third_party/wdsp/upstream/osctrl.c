/*  osctrl.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2014, 2017, 2026 Warren Pratt, NR0V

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

typedef struct _osctrl
{
	int run;						// 1 to run; 0 otherwise
	int size;						// buffer size
	double *inbuff;					// input buffer
	double *outbuff;				// output buffer
	int rate;						// sample rate
	double osgain;					// gain applied to overshoot "clippings"
	double bw;						// bandwidth
	int pn;							// "peak stretcher" window, samples
	int dl_len;						// delay line length, samples
	double* dl;						// delay line for complex samples
	double* dlenv;					// delay line for envelope values
	int in_idx;						// input index for dl
	int out_idx;					// output index for dl
	double max_env;					// maximum env value in env delay line
	double env_out;
} osctrl, *OSCTRL;

static void calc_osctrl (OSCTRL a)
{
	a->pn = (int)((0.3 / a->bw) * a->rate + 0.5);
	if ((a->pn & 1) == 0) a->pn += 1;
	if (a->pn < 3) a->pn = 3;
	a->dl_len = a->pn >> 1;
	a->dl    = (double *) malloc0 (a->pn * sizeof (complex));
	a->dlenv = (double *) malloc0 (a->pn * sizeof (double));
	a->in_idx = 0;
	a->out_idx = a->in_idx + a->dl_len;
	a->max_env = 0.0;
}

static void decalc_osctrl (OSCTRL a)
{
	_aligned_free (a->dlenv);
	_aligned_free (a->dl);
}

OSCTRL create_osctrl (
				int run,
				int size,
				double* inbuff,
				double* outbuff,
				int rate,
				double osgain )
{
	OSCTRL a = (OSCTRL) malloc0 (sizeof (osctrl));
	a->run = run;
	a->size = size;
	a->inbuff = inbuff;
	a->outbuff = outbuff;
	a->rate = rate;
	a->osgain = osgain;
	a->bw = 3000.0;
	calc_osctrl (a);
	return a;
}

void destroy_osctrl (OSCTRL a)
{
	decalc_osctrl (a);
	_aligned_free (a);
}

void flush_osctrl (OSCTRL a)
{
	memset (a->dl,    0, a->pn * sizeof (complex));
	memset (a->dlenv, 0, a->pn * sizeof (double));
	a->max_env = 0.0;
}

void xosctrl (OSCTRL a)
{
	if (a->run)
	{
		int i, j;
		double divisor;
		for (i = 0; i < a->size; i++)
		{
			a->dl[2 * a->in_idx + 0] = a->inbuff[2 * i + 0];
			a->dl[2 * a->in_idx + 1] = a->inbuff[2 * i + 1];
			a->env_out = a->dlenv[a->in_idx];
			a->dlenv[a->in_idx] = sqrt (a->inbuff[2 * i + 0] * a->inbuff[2 * i + 0]
			                          + a->inbuff[2 * i + 1] * a->inbuff[2 * i + 1]);
			if (a->dlenv[a->in_idx]  >  a->max_env) a->max_env = a->dlenv[a->in_idx];
			if (a->env_out >= a->max_env && a->env_out > 0.0)
			{
				a->max_env = 0.0;
				for (j = 0; j < a->pn; j++)
					if (a->dlenv[j] > a->max_env) a->max_env = a->dlenv[j];
			}
			if (a->max_env > 1.0) divisor = 1.0 + a->osgain * (a->max_env - 1.0);
			else                  divisor = 1.0;
			a->outbuff[2 * i + 0] = a->dl[2 * a->out_idx + 0] / divisor;
			a->outbuff[2 * i + 1] = a->dl[2 * a->out_idx + 1] / divisor;
			if (--a->in_idx  < 0) a->in_idx  += a->pn;
			if (--a->out_idx < 0) a->out_idx += a->pn;
		}
	}
	else if (a->inbuff != a->outbuff)
		memcpy (a->outbuff, a->inbuff, a->size * sizeof (complex));
}

void setBuffers_osctrl (OSCTRL a, double* in, double* out)
{
	a->inbuff = in;
	a->outbuff = out;
}

void setSamplerate_osctrl (OSCTRL a, int rate)
{
	decalc_osctrl (a);
	a->rate = rate;
	calc_osctrl (a);
}

void setSize_osctrl (OSCTRL a, int size)
{
	a->size = size;
	flush_osctrl (a);
}

int getRun_osctrl (OSCTRL a)
{
	return a->run;
}

// AetherSDR patch 30: the run flag on the object, for a standalone overshoot
// control (RFC #4836). The body of SetTXAosctrlRun below without unit_open(),
// the txa[channel] lookup and the csDSP section, and without
// TXASetupBPFilters(): a standalone block has no TXA bandpasses to redesign.
// tools/check_wdsp_patch_twins.py checks it; locking is the caller's.
void setRun_osctrl (OSCTRL a, int run)
{
	if (a->run != run)
	{
		a->run = run;
	}
}

PORT
void SetTXAosctrlRun (int channel, int run)
{
	if (!unit_open (channel, 1)) return;
	if (txa[channel].osctrl.p->run != run)
	{
		EnterCriticalSection (&ch[channel].csDSP);
		txa[channel].osctrl.p->run = run;
		TXASetupBPFilters (channel);
		LeaveCriticalSection (&ch[channel].csDSP);
	}
}