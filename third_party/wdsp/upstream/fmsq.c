/*  fmsq.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2016, 2026 Warren Pratt, NR0V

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

typedef struct _fmsq
{
	int run;							// 0 if squelch system is OFF; 1 if it's ON
	int size;							// size of input/output buffers
	double* insig;						// squelch input signal buffer
	double* outsig;						// squelch output signal buffer
	double* trigger;					// buffer of trigger samples, mute/unmute
	double rate;						// sample rate
	double* noise;
	double fc;							// corner frequency for sig / noise detection
	double* pllpole;					// pointer to pole frequency of the fm demodulator pll
	double F[4];
	double G[4];
	double avtau;						// time constant for averaging noise
	double avm;						
	double onem_avm;
	double avnoise;
	double longtau;						// time constant for long averaging
	double longavm;
	double onem_longavm;
	double longnoise;
	int state;							// state machine control
	int count;
	double tup;
	double tdown;
	int ntup;
	int ntdown;
	double* cup;
	double* cdown;
	double tail_thresh;
	double unmute_thresh;
	double min_tail;
	double max_tail;
	int ready;
	double ramp;
	double rstep;
	double tdelay;
	int nc;
	int nc_req;
	int mp;
	FIRCORE p;
	EQIMP peqimp;
	double* impulse;
	long gatePublished;					// AetherSDR patch 24: 1 while the gate passes audio, 0 while muted
} fmsq, *FMSQ;

static void calc_fmsq (FMSQ a)
{
	a->noise = (double *)malloc0(2 * a->size * sizeof(complex));
	a->F[0] = 0.0;
	a->F[1] = a->fc;
	a->F[2] = *a->pllpole;
	a->F[3] = 20000.0;
	a->G[0] = 0.0;
	a->G[1] = 0.0;
	a->G[2] = 3.0;
	a->G[3] = +20.0 * log10(20000.0 / *a->pllpole);
	a->peqimp = create_eqimp (3, a->nc, 2, 16);
	a->impulse = (double*) malloc0 (a->nc * sizeof (complex));
	eq_impulse (a->peqimp, a->nc, 3, a->F, a->G, a->rate, 1.0 / (2.0 * a->size), 0, 0, 0, 
		a->impulse);
	a->p = create_fircore (a->size, a->trigger, a->noise, a->nc, a->mp, 4, a->impulse);
	a->avm = exp(-1.0 / (a->rate * a->avtau));
	a->onem_avm = 1.0 - a->avm;
	a->avnoise = 100.0;
	a->longavm = exp(-1.0 / (a->rate * a->longtau));
	a->onem_longavm = 1.0 - a->longavm;
	a->longnoise = 1.0;
	a->ntup   = (int)(a->tup   * a->rate);
	a->ntdown = (int)(a->tdown * a->rate);
	a->cup   = (double *)malloc0 ((a->ntup   + 1) * sizeof(double));
	a->cdown = (double *)malloc0 ((a->ntdown + 1) * sizeof(double));
	cosine_ramp (a->cup,   a->ntup,   0.0, 0);
	cosine_ramp (a->cdown, a->ntdown, 0.0, 1);
	a->state = 0;
	a->ready = 0;
	a->ramp = 0.0;
	a->rstep = 1.0 / a->rate;
}

static void decalc_fmsq (FMSQ a)
{
	_aligned_free(a->cdown);
	_aligned_free(a->cup);
	_aligned_free(a->impulse);
	destroy_fircore (a->p);
	destroy_eqimp(a->peqimp);
	_aligned_free(a->noise);
}

FMSQ create_fmsq (int run, int size, double* insig, double* outsig, double* trigger, int rate, double fc, 
	double* pllpole, double tdelay, double avtau, double longtau, double tup, double tdown, double tail_thresh, 
	double unmute_thresh, double min_tail, double max_tail, int nc, int mp)
{
	FMSQ a = (FMSQ) malloc0 (sizeof (fmsq));
	a->run = run;
	a->size = size;
	a->insig = insig;
	a->outsig = outsig;
	a->trigger = trigger;
	a->rate = (double)rate;
	a->fc = fc;
	a->pllpole = pllpole;
	a->tdelay = tdelay;
	a->avtau = avtau;
	a->longtau = longtau;
	a->tup = tup;
	a->tdown = tdown;
	a->tail_thresh = tail_thresh;
	a->unmute_thresh = unmute_thresh;
	a->min_tail = min_tail;
	a->max_tail = max_tail;
	a->nc_req = nc;
	a->nc = fir_nc_for_size (a->nc_req, a->size);
	a->mp = mp;
	calc_fmsq (a);
	return a;
}

void destroy_fmsq (FMSQ a)
{
	decalc_fmsq (a);
	_aligned_free (a);
}

void flush_fmsq (FMSQ a)
{
	flush_fircore (a->p);
	a->avnoise = 100.0;
	a->longnoise = 1.0;
	a->state = 0;
	// AetherSDR patch 24: a flushed gate is muted.
	InterlockedExchange (&a->gatePublished, 0L);
	a->ready = 0;
	a->ramp = 0.0;
}

enum _fmsqstate
{
	MUTED,
	INCREASE,
	UNMUTED,
	TAIL,
	DECREASE
};

void xfmsq (FMSQ a)
{
	if (a->run)
	{
		int i;
		double noise, lnlimit;
		xfircore (a->p);
		for (i = 0; i < a->size; i++)
		{
			noise = sqrt(a->noise[2 * i + 0] * a->noise[2 * i + 0] + a->noise[2 * i + 1] * a->noise[2 * i + 1]);
			a->avnoise = a->avm * a->avnoise + a->onem_avm * noise;
			a->longnoise = a->longavm * a->longnoise + a->onem_longavm * noise;
			if (!a->ready) a->ramp += a->rstep;
			if (a->ramp >= a->tdelay) a->ready = 1;

			switch (a->state)
			{
			case MUTED:
				if (a->avnoise < a->unmute_thresh && a->ready)
				{
					a->state = INCREASE;
					a->count = a->ntup;
				}
				a->outsig[2 * i + 0] = 0.0;
				a->outsig[2 * i + 1] = 0.0;
				break;
			case INCREASE:
				a->outsig[2 * i + 0] = a->insig[2 * i + 0] * a->cup[a->ntup - a->count];
				a->outsig[2 * i + 1] = a->insig[2 * i + 1] * a->cup[a->ntup - a->count];
				if (a->count-- == 0)
					a->state = UNMUTED;
				break;
			case UNMUTED:
				if (a->avnoise > a->tail_thresh)
				{
					a->state = TAIL;
					if ((lnlimit = a->longnoise) > 1.0) lnlimit = 1.0;
					a->count = (int)((a->min_tail + (a->max_tail - a->min_tail) * lnlimit) * a->rate);
				}
				a->outsig[2 * i + 0] = a->insig[2 * i + 0];
				a->outsig[2 * i + 1] = a->insig[2 * i + 1];
				break;
			case TAIL:
				a->outsig[2 * i + 0] = a->insig[2 * i + 0];
				a->outsig[2 * i + 1] = a->insig[2 * i + 1];
				if (a->avnoise < a->unmute_thresh)
					a->state = UNMUTED;
				else if (a->count-- == 0)
				{
					a->state = DECREASE;
					a->count = a->ntdown;
				}
				break;
			case DECREASE:
				a->outsig[2 * i + 0] = a->insig[2 * i + 0] * a->cdown[a->ntdown - a->count];
				a->outsig[2 * i + 1] = a->insig[2 * i + 1] * a->cdown[a->ntdown - a->count];
				if (a->count-- == 0)
					a->state = MUTED;
				break;
			}
		}
		// AetherSDR patch 24: published once per block for a reader on another
		// thread. Every state but MUTED passes audio, ramps and tail included.
		InterlockedExchange (&a->gatePublished, a->state != MUTED ? 1L : 0L);
	}
	else if (a->insig != a->outsig)
		memcpy (a->outsig, a->insig, a->size * sizeof (complex));
}

void setBuffers_fmsq (FMSQ a, double* in, double* out, double* trig)
{
	a->insig = in;
	a->outsig = out;
	a->trigger = trig;
	setBuffers_fircore (a->p, a->trigger, a->noise);
}

void setSamplerate_fmsq (FMSQ a, int rate)
{
	decalc_fmsq (a);
	a->rate = rate;
	calc_fmsq (a);
}

void setSize_fmsq (FMSQ a, int size)
{
	decalc_fmsq (a);
	a->size = size;
	a->nc = fir_nc_for_size (a->nc_req, a->size);
	calc_fmsq (a);
}

PORT
void SetRXAFMSQRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].fmsq.p->run = run;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXAFMSQThreshold (int channel, double threshold)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (threshold)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].fmsq.p->tail_thresh = threshold;
	rxa[channel].fmsq.p->unmute_thresh = 0.9 * threshold;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
int GetRXAFMSQGateOpen (int channel)
{
	// AetherSDR patch 24: lock-free, so a DSP-rate poller never waits on
	// csDSP. InterlockedAnd with an all-ones mask is the platform's atomic load.
	if (!unit_open (channel, 0)) return 0;
	return (int)InterlockedAnd (&rxa[channel].fmsq.p->gatePublished, ~0L);
}

PORT
int SetRXAFMSQNC (int channel, int nc)
{
	int rc;
	FMSQ a;
	if ((rc = check_filter_nc (channel, 0, nc)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmsq.p;
	a->nc_req = nc;
	nc = fir_nc_for_size (a->nc_req, a->size);
	if (a->nc != nc)
	{
		a->nc = nc;
		destroy_eqimp(a->peqimp);
		_aligned_free(a->impulse);
		a->impulse = (double*)malloc0(a->nc * sizeof(complex));
		a->peqimp = create_eqimp(3, a->nc, 2, 16);
		eq_impulse(a->peqimp, a->nc, 3, a->F, a->G, a->rate, 1.0 / (2.0 * a->size), 0, 0, 0,
			a->impulse);
		setNc_fircore (a->p, a->nc, a->impulse);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
	return WDSP_OK;
}

int getNc_fmsq (FMSQ a)
{
	return a->nc;
}

PORT 
void SetRXAFMSQMP (int channel, int mp)
{
	if (!unit_open (channel, 0)) return;
	FMSQ a;
	a = rxa[channel].fmsq.p;
	if (a->mp != mp)
	{
		a->mp = mp;
		setMp_fircore (a->p, a->mp);
	}
}
