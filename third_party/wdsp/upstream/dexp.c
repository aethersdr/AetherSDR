/*  dexp.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2018, 2019, 2026 Warren Pratt, NR0V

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

typedef struct _delring
{
	int cap;							// capacity, in samples
	int w;								// where the next sample is written
	int cplx;							// 1:  complex samples (2 doubles);  0:  real (gains)
	double fill;						// value of samples never written (0 for audio; gain for gains)
	double* ring;
} delring, *DELRING;

static DELRING create_ring (int cap, int cplx, double fill)
{
	DELRING r = (DELRING) malloc0 (sizeof (delring));
	int i, n;
	r->cap = cap;
	r->cplx = cplx;
	r->fill = fill;
	n = cplx ? 2 * cap : cap;
	r->ring = (double *) malloc0 (n * sizeof (double));
	if (fill != 0.0) for (i = 0; i < n; i++) r->ring[i] = fill;
	r->w = 0;
	return r;
}

static void destroy_ring (DELRING r)
{
	_aligned_free (r->ring);
	_aligned_free (r);
}

static void clear_ring (DELRING r, double fill)
{
	int i, n = r->cplx ? 2 * r->cap : r->cap;
	r->fill = fill;
	for (i = 0; i < n; i++) r->ring[i] = fill;
	r->w = 0;
}

static void resize_ring (DELRING r, int cap, double fill)
{
	int m = (r->cap < cap) ? r->cap : cap, k, d = r->cplx ? 2 : 1, i;
	double* nr = (double *) malloc0 (d * cap * sizeof (double));
	if (fill != 0.0) for (i = 0; i < d * cap; i++) nr[i] = fill;
	for (k = 1; k <= m; k++)
	{
		int src = (r->w - k + r->cap) % r->cap, dst = cap - k;
		memcpy (nr + d * dst, r->ring + d * src, d * sizeof (double));
	}
	_aligned_free (r->ring);
	r->ring = nr;
	r->cap = cap;
	r->fill = fill;
	r->w = 0;
}

static void write_ring (DELRING r, double* in, int n)
{
	int d = r->cplx ? 2 : 1, first = r->cap - r->w;
	if (first > n) first = n;
	memcpy (r->ring + d * r->w, in, d * first * sizeof (double));
	memcpy (r->ring, in + d * first, d * (n - first) * sizeof (double));
	r->w = (r->w + n) % r->cap;
}

static void read_ring (DELRING r, double* out, int n, int delay)
{
	int d = r->cplx ? 2 : 1, start = ((r->w - n - delay) % r->cap + r->cap) % r->cap, first = r->cap - start;
	if (first > n) first = n;
	memcpy (out, r->ring + d * start, d * first * sizeof (double));
	memcpy (out + d * first, r->ring, d * (n - first) * sizeof (double));
}

static void clear_ages (DELRING r, int a0, int a1)
{
	int k, d = r->cplx ? 2 : 1, j;
	if (a1 > r->cap) a1 = r->cap;
	for (k = a0 + 1; k <= a1; k++)
	{
		int p = (r->w - k + r->cap) % r->cap;
		for (j = 0; j < d; j++) r->ring[d * p + j] = r->fill;
	}
}

typedef struct _dexp
{
	int id;								// 'id' for this dexp
	int run_dexp;						// 0 if dexp is OFF; 1 if it's ON
	int size;							// size of input/output buffers
	double* in;							// audio input buffer
	double* out;						// audio output buffer; can be same as 'in'
	double rate;						// sample rate
	double dettau;						// detection averaging time constant
	double avm;							// averaging multiplier
	double onem_avm;					// one minus averaging multiplier
	double avsig;						// averaged detection signal
	int state;							// state machine control
	int count;							// count variable used within a state
	double tattack;						// attack time
	double tdecay;						// decay time
	int nattack;						// one less than total number of attack multipliers
	int ndecay;							// one less than total number of decay multipliers
	double* cattack;					// attack curve multipliers
	double* cdecay;						// decay curve multipliers
	double attack_thresh;				// attack threshold
	double hold_thresh;					// hold & decay threshold
	double thold;						// hold time
	int nhold;							// hold count
	double exp_ratio;					// expander ratio (high-gain to low-gain)
	double hysteresis_ratio;			// ratio hold_thresh/attack_thresh.  0.0 < ratio <= 1.0
	double low_gain;					// gain when gate is closed
	double* trigsig;					// buffer for trigger signal
	double* delsig;						// the audio, read from audring
	double* gbuf;						// this block's gains
	double* gdel;						// the gains in force, read from gainring
	double peak;						// peak signal value to return to console
	int run_filt;						// 1=>side-channel filter and compensating delay ON, 0=>OFF
	int nc;								// number of coefficients, as set
	int nc_use;							// number in use, raised to fit size
	int wintype;						// window type
	double low_cut;						// low cutoff frequency
	double high_cut;					// high cutoff frequency
	FIRCORE p;							// filter structure
	int ncomp;							// the filter delay, samples
	int run_audelay;					// 'run' variable for audio delay
	double audelay;						// audio output delay in seconds
	int naudelay;						// the audio delay, samples
	DELRING audring;					// the audio history
	DELRING gainring;					// the gains history
	int T;								// audio delay:  filter and look-ahead
	int Q;								// gain delay:  look-ahead after the gate
	int Lg;								// look-ahead before the gate
	int run_vox;
	void (__stdcall *pushvox)(int channel, int active);
	int vox_count;						// samples to VOX off;  -1, none due
	int vox_on;							// 1 from VOX 'on' until 'off'
	int vox_wait;						// samples from the release's end to VOX off
	CRITICAL_SECTION cs_update;
	int antivox_run;					// 'run' for anti-vox
	int antivox_new;					// new anti-vox data is available
	int antivox_size;					// size of anti-vox data buffer
	int antivox_n;						// samples of the latest anti-vox data
	double antivox_rate;				// sample-rate of anti-vox data
	double antivox_tau;					// time-constant of anti-vox smoothing
	double antivox_gain;				// anti-vox gain factor
	double antivox_mult;				// multiplier for anti-vox smoothing
	double antivox_onemmult;			// one minus antivox_mult
	double antivox_level;				// current anti-vox smoothed signal level
	double* antivox_data;				// buffer to hold new anti-vox data
} dexp, *DEXP;

enum _dexpstate
{
	DEXP_LOW,
	DEXP_ATTACK,
	DEXP_HIGH,
	DEXP_HOLD,
	DEXP_DECAY
};

#define DEXP_MAX_RAMP	(5.0)
#define DEXP_MAX_HOLD	(60.0)
#define DEXP_MAX_DELAY	(2.0)
#define DEXP_MAX_NC		(65536)

static double lim_hi (double v, double hi) { return v > hi ? hi : v; }
static int ok_time (double t) { return isfinite (t) && t >= 0.0; }

static int counts (double t, double rate)
{
	double c = t * rate;
	return c > 0.0 ? (int)c : 0;
}

static void calc_slews (DEXP a)
{
	cosine_ramp (a->cattack, a->nattack, a->low_gain, 0);
	cosine_ramp (a->cdecay,  a->ndecay,  a->low_gain, 1);
}

static void calc_ramps (DEXP a)
{
	_aligned_free (a->cattack);
	_aligned_free (a->cdecay);
	a->nattack = counts (a->tattack, a->rate);
	a->ndecay = counts (a->tdecay, a->rate);
	a->cattack = (double *)malloc0((a->nattack + 1) * sizeof(double));
	a->cdecay = (double *)malloc0((a->ndecay + 1) * sizeof(double));
	a->low_gain = 1.0 / a->exp_ratio;
	calc_slews(a);
}

static void calc_detector (DEXP a)
{
	a->avm = exp(-1.0 / (a->rate * a->dettau));
	a->onem_avm = 1.0 - a->avm;
}

static double gate_gain (DEXP a)
{
	switch (a->state)
	{
	case DEXP_LOW:		return a->low_gain;
	case DEXP_ATTACK:	return a->cattack[a->nattack - a->count];
	case DEXP_DECAY:	return a->cdecay[a->ndecay - a->count];
	default:			return 1.0;
	}
}

static void calc_delays (DEXP a)
{
	int D = a->run_audelay ? a->naudelay : 0;
	int C = a->run_filt ? a->ncomp : 0;
	int Lgate = counts (a->tattack + 2.0 * a->dettau, a->rate);
	int T = C + D, Q;
	a->Lg = (Lgate < D) ? Lgate : D;
	Q = D - a->Lg;
	if (a->audring && T > a->T) clear_ages (a->audring, a->T, T);
	a->T = T;
	a->Q = Q;
	a->vox_wait = (D > 0) ? Q : 1;
}

static void calc_rings (DEXP a)
{
	int acap = a->nc_use + a->naudelay + a->size;
	int gcap = a->naudelay + a->size;
	if (!a->audring) a->audring = create_ring (acap, 1, 0.0);
	else if (a->audring->cap != acap) resize_ring (a->audring, acap, 0.0);
	if (!a->gainring) a->gainring = create_ring (gcap, 0, a->low_gain);
	else if (a->gainring->cap != gcap) resize_ring (a->gainring, gcap, gate_gain (a));
}

static void calc_buffs (DEXP a)
{
	a->trigsig   = (double *)malloc0 (2 * a->size * sizeof(complex));
	a->delsig    = (double *)malloc0 (    a->size * sizeof(complex));
	a->gbuf      = (double *)malloc0 (    a->size * sizeof(double));
	a->gdel      = (double *)malloc0 (    a->size * sizeof(double));
}

static void decalc_buffs (DEXP a)
{
	_aligned_free (a->gdel);
	_aligned_free (a->gbuf);
	_aligned_free (a->delsig);
	_aligned_free (a->trigsig);
}

static void calc_dexp (DEXP a)
{
	calc_detector (a);
	a->avsig = 0.0;
	calc_ramps (a);
	a->state = DEXP_LOW;
	a->count = 0;
	a->hold_thresh = a->hysteresis_ratio * a->attack_thresh;
	a->nhold = counts (a->thold, a->rate);
	a->naudelay = counts (a->audelay, a->rate);
	a->vox_count = -1;
}

static void decalc_dexp (DEXP a)
{
	_aligned_free (a->cdecay);
	_aligned_free (a->cattack);
	a->cdecay = 0;
	a->cattack = 0;
}

static int filter_delay (DEXP a, double* impulse)
{
	int n, N = a->nc_use, d;
	double fc = 0.5 * (a->low_cut + a->high_cut), xr = 0.0, xi = 0.0, yr = 0.0, yi = 0.0, den;
	double* mp = (double *) malloc0 (N * sizeof (complex));
	MINPHASE m = create_minphase (N, 4);
	mp_imp_exec (m, impulse, mp);
	destroy_minphase (m);
	for (n = 0; n < N; n++)
	{
		double w = 2.0 * PI * fc * (double)n / a->rate, c = cos (w), s = sin (w);
		double hr = mp[2 * n + 0], hi = mp[2 * n + 1];
		double pr = hr * c - hi * s, pi = hr * s + hi * c;
		xr += pr;  xi += pi;
		yr += n * pr;  yi += n * pi;
	}
	_aligned_free (mp);
	den = xr * xr + xi * xi;
	if (!(den > 0.0)) return 0;
	d = (int)((yr * xr + yi * xi) / den + 0.5);
	if (d < 0) d = 0;
	if (d > N) d = N;
	return d;
}

static double* design_filter (DEXP a)
{
	int nc = a->size;
	while (nc < a->nc) nc *= 2;
	a->nc_use = nc;
	return fir_bandpass (a->nc_use, a->low_cut, a->high_cut, a->rate, a->wintype, 1, 2.0/(double)(2 * a->size));
}

static void calc_filter (DEXP a)
{
	double* impulse = design_filter (a);
	a->p = create_fircore (a->size, a->in, a->trigsig, a->nc_use, 1, 4, impulse);
	a->ncomp = filter_delay (a, impulse);
	_aligned_free (impulse);
}

static void decalc_filter (DEXP a)
{
	destroy_fircore (a->p);
}

static void calc_antivox(DEXP a)
{
	a->antivox_mult = exp(-1.0 / (a->antivox_rate * a->antivox_tau));
	a->antivox_onemmult = 1.0 - a->antivox_mult;
}

static void calc_antivox_data (DEXP a)
{
	a->antivox_data = (double *) malloc0 (a->antivox_size * sizeof (complex));
	a->antivox_new = 0;
	a->antivox_n = 0;
}

static void decalc_antivox(DEXP a)
{
	_aligned_free (a->antivox_data);
}

static void vox_push (DEXP a, int on)
{
	if (!a->pushvox) return;
	if (on && !a->vox_on)
	{
		(a->pushvox)(a->id, 1);
		a->vox_on = 1;
	}
	else if (!on && a->vox_on)
	{
		(a->pushvox)(a->id, 0);
		a->vox_on = 0;
	}
}

static DEXP create_dexp_unit (int id, int run_dexp, int size, double* in, double* out, int rate, double dettau, double tattack,
	double tdecay, double thold, double exp_ratio, double hyst_ratio, double attack_thresh, int nc, int wtype, double lowcut,
	double highcut, int run_filt, int run_vox, int run_audelay, double audelay, void (__stdcall *pushvox)(int id, int active),
	int antivox_run, int antivox_size, int antivox_rate, double antivox_gain, double antivox_tau)
{
	DEXP a = (DEXP) malloc0 (sizeof (dexp));
	a->id = id;
	a->run_dexp = run_dexp;
	a->size = size >= 1 ? size : 64;
	a->in = in;
	a->out = out;
	a->rate = rate > 0 ? (double)rate : 48000.0;
	a->dettau = ok_time (dettau) ? dettau : 0.01;
	a->tattack = ok_time (tattack) ? lim_hi (tattack, DEXP_MAX_RAMP) : 0.025;
	a->tdecay = ok_time (tdecay) ? lim_hi (tdecay, DEXP_MAX_RAMP) : 0.100;
	a->thold = ok_time (thold) ? lim_hi (thold, DEXP_MAX_HOLD) : 1.000;
	a->exp_ratio = isfinite (exp_ratio) ? (exp_ratio < 1.0 ? 1.0 : exp_ratio) : 4.0;
	a->hysteresis_ratio = (isfinite (hyst_ratio) && hyst_ratio > 0.0) ? lim_hi (hyst_ratio, 1.0) : 0.75;
	a->attack_thresh = isfinite (attack_thresh) ? attack_thresh : 0.05;
	a->nc = (nc >= 1) ? (nc > DEXP_MAX_NC ? DEXP_MAX_NC : nc) : 256;
	a->wintype = (wtype == 0 || wtype == 1) ? wtype : 0;
	a->low_cut = isfinite (lowcut) ? lowcut : 1000.0;
	a->high_cut = isfinite (highcut) ? highcut : 2000.0;
	a->run_filt = run_filt;
	a->run_vox = run_vox;
	a->run_audelay = run_audelay;
	a->audelay = ok_time (audelay) ? lim_hi (audelay, DEXP_MAX_DELAY) : 0.060;
	a->pushvox = pushvox;
	a->antivox_run = antivox_run;
	a->antivox_size = antivox_size >= 1 ? antivox_size : 64;
	a->antivox_rate = antivox_rate > 0 ? (double)antivox_rate : 48000.0;
	a->antivox_gain = isfinite (antivox_gain) ? antivox_gain : 0.01;
	a->antivox_tau = ok_time (antivox_tau) ? antivox_tau : 0.01;
	calc_buffs (a);
	calc_dexp (a);
	calc_filter (a);
	calc_rings (a);
	calc_delays (a);
	calc_antivox (a);
	calc_antivox_data (a);
	InitializeCriticalSectionAndSpinCount(&a->cs_update, 2500);
	return a;
}

static void destroy_dexp_unit (DEXP a)
{
	DeleteCriticalSection (&a->cs_update);
	decalc_antivox (a);
	decalc_filter (a);
	destroy_ring (a->gainring);
	destroy_ring (a->audring);
	decalc_dexp (a);
	decalc_buffs (a);
	_aligned_free (a);
}

#define MAX_DEXPS	(4)
static DEXP pdexp[MAX_DEXPS];

static DEXP dexp_ext (int id)
{
	if (id < 0 || id >= MAX_DEXPS) return 0;
	return pdexp[id];
}

PORT
void create_dexp (int id, int run_dexp, int size, double* in, double* out, int rate, double dettau, double tattack, double tdecay,
	double thold, double exp_ratio, double hyst_ratio, double attack_thresh, int nc, int wtype, double lowcut, double highcut,
	int run_filt, int run_vox, int run_audelay, double audelay, void (__stdcall *pushvox)(int id, int active),
	int antivox_run, int antivox_size, int antivox_rate, double antivox_gain, double antivox_tau)
{
	if (id < 0 || id >= MAX_DEXPS) return;
	if (pdexp[id]) destroy_dexp_unit (pdexp[id]);
	pdexp[id] = create_dexp_unit (id, run_dexp, size, in, out, rate, dettau, tattack, tdecay, thold, exp_ratio, hyst_ratio,
		attack_thresh, nc, wtype, lowcut, highcut, run_filt, run_vox, run_audelay, audelay, pushvox, antivox_run,
		antivox_size, antivox_rate, antivox_gain, antivox_tau);
}

PORT
void destroy_dexp (int id)
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	pdexp[id] = 0;
	destroy_dexp_unit (a);
}

PORT
void flush_dexp (int id)
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	memset (a->trigsig, 0, 2 * a->size * sizeof (complex));
	memset (a->delsig,  0, a->size * sizeof (complex));
	a->avsig = 0.0;
	a->state = DEXP_LOW;
	a->count = 0;
	flush_fircore (a->p);
	clear_ring (a->audring, 0.0);
	clear_ring (a->gainring, a->low_gain);
	a->vox_count = a->vox_on ? (a->vox_wait > 0 ? a->vox_wait : 1) : -1;
	a->antivox_level = 0.0;
	a->antivox_new = 0;
	a->peak = 0.0;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void xdexp (int id)
{
	DEXP a = dexp_ext (id);
	int i;
	double sig, gain, asig;
	double max = 0.0;
	if (!a) return;
	EnterCriticalSection (&a->cs_update);

	if (a->run_filt)
		xfircore (a->p);
	else
		memcpy (a->trigsig, a->in, a->size * sizeof (complex));
	write_ring (a->audring, a->in, a->size);

	if (a->state == DEXP_LOW && a->antivox_new != 0)
	{
		for (i = 0; i < a->antivox_n; i++)
		{
			sig = sqrt (a->antivox_data[2 * i + 0] * a->antivox_data[2 * i + 0] + a->antivox_data[2 * i + 1] * a->antivox_data[2 * i + 1]);
			a->antivox_level = a->antivox_mult * a->antivox_level + a->antivox_onemmult * sig;
		}
		a->antivox_new = 0;
	}

	for (i = 0; i < a->size; i++)
	{
		sig = sqrt (a->trigsig[2 * i + 0] * a->trigsig[2 * i + 0] + a->trigsig[2 * i + 1] * a->trigsig[2 * i + 1]);
		a->avsig = a->avm * a->avsig + a->onem_avm * sig;
		if (a->avsig > max)  max = a->avsig;
		switch (a->state)
		{
		case DEXP_LOW:
			if (a->antivox_run)
				asig = a->avsig - a->antivox_gain * a->antivox_level;
			else
				asig = a->avsig;
			if (asig > a->attack_thresh)
			{
				a->state = DEXP_ATTACK;
				a->count = a->nattack;
			}
			a->gbuf[i] = a->low_gain;

			if (a->state == DEXP_ATTACK)
			{
				if (a->run_vox) vox_push (a, 1);
				a->vox_count = -1;
			}
			else if (a->vox_count > 0 && --(a->vox_count) == 0)
			{
				vox_push (a, 0);
				a->vox_count = -1;
			}

			break;
		case DEXP_ATTACK:
			gain = a->cattack[a->nattack - a->count];
			a->gbuf[i] = gain;
			if (a->count-- == 0)
				a->state = DEXP_HIGH;
			break;
		case DEXP_HIGH:
			if (a->avsig < a->hold_thresh)
			{
				a->state = DEXP_HOLD;
				a->count = a->nhold + a->Lg;
			}
			a->gbuf[i] = 1.0;
			break;
		case DEXP_HOLD:
			a->gbuf[i] = 1.0;
			if (a->avsig > a->attack_thresh)
				a->state = DEXP_HIGH;
			else if (a->count-- == 0)
			{
				a->state = DEXP_DECAY;
				a->count = a->ndecay;
			}
			break;
		case DEXP_DECAY:
			gain = a->cdecay[a->ndecay - a->count];
			a->gbuf[i] = gain;
			if (a->avsig > a->attack_thresh)
			{
				int k = a->ndecay - a->count;
				a->state = DEXP_ATTACK;
				a->count = (a->ndecay > 0) ? (int)((double)a->nattack * (double)k / (double)a->ndecay + 0.5) : 0;
				if (a->count > a->nattack) a->count = a->nattack;
			}
			else if (a->count-- == 0)
			{
				a->state = DEXP_LOW;
				if (a->vox_on)
				{
					if (a->vox_wait > 0)
						a->vox_count = a->vox_wait;
					else
					{
						vox_push (a, 0);
						a->vox_count = -1;
					}
				}
			}
			break;
		}
	}
	a->peak = max;

	write_ring (a->gainring, a->gbuf, a->size);
	read_ring (a->audring, a->delsig, a->size, a->T);
	if (a->run_dexp)
	{
		read_ring (a->gainring, a->gdel, a->size, a->Q);
		for (i = 0; i < a->size; i++)
		{
			a->out[2 * i + 0] = a->delsig[2 * i + 0] * a->gdel[i];
			a->out[2 * i + 1] = a->delsig[2 * i + 1] * a->gdel[i];
		}
	}
	else
		memcpy (a->out, a->delsig, a->size * sizeof (complex));

	LeaveCriticalSection (&a->cs_update);
}

PORT
void SendCBPushDexpVox (int id, void (__stdcall *pushvox)(int id, int active))
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->pushvox = pushvox;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPRun (int id, int run)
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->run_dexp = run;
	LeaveCriticalSection (&a->cs_update);
}

static void remake (DEXP a)
{
	int vox_on = a->vox_on;
	decalc_filter (a);
	decalc_dexp (a);
	calc_dexp (a);
	calc_filter (a);
	destroy_ring (a->gainring);
	destroy_ring (a->audring);
	a->gainring = 0;
	a->audring = 0;
	a->T = 0;
	calc_rings (a);
	calc_delays (a);
	if (vox_on) a->vox_count = (a->vox_wait > 0) ? a->vox_wait : 1;
}

PORT
void SetDEXPSize (int id, int size)
{
	DEXP a = dexp_ext (id);
	if (!a || size < 1) return;
	EnterCriticalSection (&a->cs_update);
	decalc_buffs (a);
	a->size = size;
	calc_buffs (a);
	remake (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPIOBuffers (int id, double* in, double* out)
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->in = in;
	a->out = out;
	setBuffers_fircore (a->p, a->in, a->trigsig);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPRate (int id, double rate)
{
	DEXP a = dexp_ext (id);
	if (!a || !isfinite (rate) || rate <= 0.0) return;
	EnterCriticalSection (&a->cs_update);
	a->rate = rate;
	remake (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPDetectorTau (int id, double tau)
{
	DEXP a = dexp_ext (id);
	if (!a || !ok_time (tau)) return;
	EnterCriticalSection (&a->cs_update);
	a->dettau = tau;
	calc_detector (a);
	calc_delays (a);
	LeaveCriticalSection (&a->cs_update);
}

static void new_ramps (DEXP a)
{
	int na = a->nattack, nd = a->ndecay;
	calc_ramps (a);
	if (a->state == DEXP_ATTACK)
		a->count = (na > 0) ? (int)((double)a->count * (double)a->nattack / (double)na + 0.5) : 0;
	else if (a->state == DEXP_DECAY)
		a->count = (nd > 0) ? (int)((double)a->count * (double)a->ndecay / (double)nd + 0.5) : 0;
}

PORT
void SetDEXPAttackTime (int id, double time)
{
	DEXP a = dexp_ext (id);
	if (!a || !ok_time (time)) return;
	EnterCriticalSection (&a->cs_update);
	a->tattack = lim_hi (time, DEXP_MAX_RAMP);
	new_ramps (a);
	calc_delays (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPReleaseTime (int id, double time)
{
	DEXP a = dexp_ext (id);
	if (!a || !ok_time (time)) return;
	EnterCriticalSection (&a->cs_update);
	a->tdecay = lim_hi (time, DEXP_MAX_RAMP);
	new_ramps (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPHoldTime (int id, double time)
{
	DEXP a = dexp_ext (id);
	if (!a || !ok_time (time)) return;
	EnterCriticalSection (&a->cs_update);
	a->thold = lim_hi (time, DEXP_MAX_HOLD);
	a->nhold = counts (a->thold, a->rate);
	if (a->state == DEXP_HOLD && a->count > a->nhold + a->Lg)
		a->count = a->nhold + a->Lg;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPExpansionRatio (int id, double ratio)
{
	DEXP a = dexp_ext (id);
	if (!a || !isfinite (ratio)) return;
	EnterCriticalSection (&a->cs_update);
	a->exp_ratio = ratio < 1.0 ? 1.0 : ratio;
	new_ramps (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPHysteresisRatio (int id, double ratio)
{
	DEXP a = dexp_ext (id);
	if (!a || !isfinite (ratio) || ratio <= 0.0) return;
	EnterCriticalSection (&a->cs_update);
	a->hysteresis_ratio = lim_hi (ratio, 1.0);
	a->hold_thresh = a->hysteresis_ratio * a->attack_thresh;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPAttackThreshold (int id, double thresh)
{
	DEXP a = dexp_ext (id);
	if (!a || !isfinite (thresh)) return;
	EnterCriticalSection (&a->cs_update);
	a->attack_thresh = thresh;
	a->hold_thresh = a->hysteresis_ratio * a->attack_thresh;
	LeaveCriticalSection (&a->cs_update);
}

static void new_filter (DEXP a)
{
	int nc_old = a->nc_use;
	double* impulse = design_filter (a);
	if (a->nc_use == nc_old)
		setImpulse_fircore (a->p, impulse, 1);
	else
		setNc_fircore (a->p, a->nc_use, impulse);
	a->ncomp = filter_delay (a, impulse);
	_aligned_free (impulse);
	calc_rings (a);
	calc_delays (a);
}

PORT
void SetDEXPFilterTaps (int id, int taps)
{
	DEXP a = dexp_ext (id);
	if (!a || taps < 1) return;
	EnterCriticalSection (&a->cs_update);
	a->nc = taps > DEXP_MAX_NC ? DEXP_MAX_NC : taps;
	new_filter (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPWindowType (int id, int type)
{
	DEXP a = dexp_ext (id);
	if (!a || (type != 0 && type != 1)) return;
	EnterCriticalSection (&a->cs_update);
	a->wintype = type;
	new_filter (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPLowCut (int id, double lowcut)
{
	DEXP a = dexp_ext (id);
	if (!a || !isfinite (lowcut)) return;
	EnterCriticalSection (&a->cs_update);
	a->low_cut = lowcut;
	new_filter (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPHighCut (int id, double highcut)
{
	DEXP a = dexp_ext (id);
	if (!a || !isfinite (highcut)) return;
	EnterCriticalSection (&a->cs_update);
	a->high_cut = highcut;
	new_filter (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPRunSideChannelFilter (int id, int run)
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	if (run && !a->run_filt)
		flush_fircore (a->p);
	a->run_filt = run;
	calc_delays (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPRunVox (int id, int run)
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->run_vox = run;
	if (!run)
	{
		vox_push (a, 0);
		a->vox_count = -1;
	}
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPRunAudioDelay (int id, int run)
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->run_audelay = run;
	calc_delays (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetDEXPAudioDelay (int id, double delay)
{
	DEXP a = dexp_ext (id);
	if (!a || !ok_time (delay)) return;
	EnterCriticalSection (&a->cs_update);
	a->audelay = lim_hi (delay, DEXP_MAX_DELAY);
	a->naudelay = counts (a->audelay, a->rate);
	calc_rings (a);
	calc_delays (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void GetDEXPPeakSignal (int id, double* peak)
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	*peak = a->peak;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetAntiVOXRun (int id, int run)
{
	DEXP a = dexp_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->antivox_run = run;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetAntiVOXSize (int id, int size)
{
	DEXP a = dexp_ext (id);
	if (!a || size < 1) return;
	EnterCriticalSection (&a->cs_update);
	decalc_antivox(a);
	a->antivox_size = size;
	calc_antivox_data(a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetAntiVOXRate (int id, double rate)
{
	DEXP a = dexp_ext (id);
	if (!a || !isfinite (rate) || rate <= 0.0) return;
	EnterCriticalSection (&a->cs_update);
	a->antivox_rate = rate;
	calc_antivox(a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetAntiVOXGain (int id, double gain)
{
	DEXP a = dexp_ext (id);
	if (!a || !isfinite (gain)) return;
	EnterCriticalSection (&a->cs_update);
	a->antivox_gain = gain;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetAntiVOXDetectorTau (int id, double tau)
{
	DEXP a = dexp_ext (id);
	if (!a || !ok_time (tau)) return;
	EnterCriticalSection (&a->cs_update);
	a->antivox_tau = tau;
	calc_antivox (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SendAntiVOXData (int id, int nsamples, double* data)
{
	DEXP a = dexp_ext (id);
	int n;
	if (!a || !data || nsamples < 1) return;
	n = nsamples < a->antivox_size ? nsamples : a->antivox_size;
	EnterCriticalSection (&a->cs_update);
	memcpy (a->antivox_data, data, n * sizeof (complex));
	a->antivox_n = n;
	a->antivox_new = 1;
	LeaveCriticalSection (&a->cs_update);
}
