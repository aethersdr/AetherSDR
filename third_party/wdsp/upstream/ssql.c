/*  ssql.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2023, 2026 Warren Pratt, NR0V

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

typedef struct _ftov					// Frequency to Voltage Converter
{
	int run;							// 0 => don't run; 1 => run
	int size;							// buffer size
	int rate;							// sample-rate
	int rsize;							// rate * time_to_fill_ring, e.g., 48K/s * 50ms = 2400
	double fmax;						// frequency (Hz) for full output, e.g., 2000 (Hz)
	double* in;							// pointer to the intput buffer for ftov
	double* out;						// pointer to the output buffer for ftov
	int* ring;							// pointer to the base of the ring
	int rptr;							// index into the ring
	double inlast;						// holds last sample from previous buffer
	int rcount;							// count of zero-crossings currently in the ring
	double div;							// divisor for 'rcount' to produce output of 1.0 at 'fmax'
	double eps;							// minimum input change to count as a signal edge transition
} ftov, *FTOV;

typedef struct _ssql					// Syllabic Squelch
{
	int run;							// 0 if squelch system is OFF; 1 if it's ON
	int size;							// size of input/output buffers
	double* in;							// squelch input signal buffer
	double* out;						// squelch output signal buffer
	int rate;							// sample rate
	int state;							// state machine control
	int count;							// count variable for raised cosine transitions
	double tup;							// time for turn-on transition
	double tdown;						// time for turn-off transition
	int ntup;							// number of samples for turn-on transition
	int ntdown;							// number of samples for turn-off transition
	double* cup;						// coefficients for up-slew
	double* cdown;						// coefficients for down-slew
	double muted_gain;					// audio gain while muted; 0.0 for complete silence

	double* b1;							// buffer to hold output of dc-block function
	double* ibuff;						// buffer containing only 'I' component
	double* ftovbuff;					// buffer containing output of f to v converter
	double* lpbuff;						// buffer containing output of low-pass filter
	int* wdbuff;						// buffer containing output of window detector
	CBL dcbl;							// pointer to DC Blocker data structure
	FTOV cvtr;							// pointer to F to V Converter data structure
	BQLP filt;							// pointer to Bi-Quad Low-Pass Filter data structure
	int ftov_rsize;						// ring size for f_to_v converter
	double ftov_fmax;					// fmax for f_to_v converter
	double wdtau;						// window detector time constant
	double wdmult;						// window detector time constant multiplier
	double wdaverage;					// average signal value
	double wthresh;						// window threshold above/below average
	double tr_thresh;					// trigger threshold:  100K/(100K+22K)=0.8197
	double tr_tau_unmute;				// trigger unmute time-constant:  (100K||220K)*10uF = 0.6875
	double tr_ss_unmute;				// trigger steady-state level for unmute
	double tr_tau_mute;					// trigger mute time-constant:  220K*10uF = 2.2
	double tr_ss_mute;					// trigger steady-state level for mute:  1.0
	double tr_voltage;					// trigger voltage
	double mute_mult;					// multiplier for successive voltage calcs when muted
	double unmute_mult;					// multiplier for successive voltage calcs when unmuted
	int* tr_signal;						// trigger signal, 0 or 1
} ssql, * SSQL;

static FTOV create_ftov (int run, int size, int rate, int rsize, double fmax, double* in, double* out)
{
	FTOV a = (FTOV) malloc0 (sizeof (ftov));
	a->run = run;
	a->size = size;
	a->rate = rate;
	a->rsize = rsize;
	a->fmax = fmax;
	a->in = in;
	a->out = out;
	a->eps = 0.01;
	a->ring = (int*) malloc0 (a->rsize * sizeof (int));
	a->rptr = 0;
	a->inlast = 0.0;
	a->rcount = 0;
	a->div = a->fmax * 2.0 * a->rsize / a->rate;
	return a;
}

static void destroy_ftov (FTOV a)
{
	_aligned_free (a->ring);
	_aligned_free (a);
}

static void flush_ftov (FTOV a)
{
	memset (a->ring, 0, a->rsize * sizeof (int));
	a->rptr = 0;
	a->rcount = 0;
	a->inlast = 0.0;
}

static void xftov (FTOV a)
{
	if (a->run)
	{
		if (a->ring[a->rptr] == 1)
		{
			a->rcount--;
			a->ring[a->rptr] = 0;
		}
		if ((a->inlast * a->in[0] < 0.0) &&
			(fabs (a->inlast - a->in[0]) > a->eps))
		{
			a->ring[a->rptr] = 1;
			a->rcount++;
		}
		if (++a->rptr == a->rsize) a->rptr = 0;
		a->out[0] = min (1.0, (double)a->rcount / a->div);
		a->inlast = a->in[a->size - 1];
		for (int i = 1; i < a->size; i++)
		{
			if (a->ring[a->rptr] == 1)
			{
				a->rcount--;
				a->ring[a->rptr] = 0;
			}
			if ((a->in[i - 1] * a->in[i] < 0.0)	&&
				(fabs (a->in[i - 1] - a->in[i]) > a->eps))
			{
				a->ring[a->rptr] = 1;
				a->rcount++;
			}
			if (++a->rptr == a->rsize) a->rptr = 0;
			a->out[i] = min(1.0, (double)a->rcount / a->div);
		}
	}
}



static void compute_ssql_slews(SSQL a)
{
	cosine_ramp (a->cup,   a->ntup,   a->muted_gain, 0);
	cosine_ramp (a->cdown, a->ntdown, a->muted_gain, 1);
}

static void calc_ssql (SSQL a)
{
	a->b1 = (double*) malloc0 (a->size * sizeof (complex));
	a->dcbl = create_cbl (1, a->size, a->in, a->b1, 0, a->rate, 0.02);
	a->ibuff = (double*) malloc0 (a->size * sizeof (double));
	a->ftovbuff = (double*) malloc0(a->size * sizeof (double));
	a->cvtr = create_ftov (1, a->size, a->rate, a->ftov_rsize, a->ftov_fmax, a->ibuff, a->ftovbuff);
	a->lpbuff = (double*) malloc0 (a->size * sizeof (double));
	a->filt = create_dbqlp (1, a->size, a->ftovbuff, a->lpbuff, a->rate, 11.3, 1.0, 1.0, 1);
	a->wdbuff = (int*) malloc0 (a->size * sizeof (int));
	a->tr_signal = (int*) malloc0 (a->size * sizeof (int));
	a->wdmult = exp (-1.0 / (a->rate * a->wdtau));
	a->wdaverage = 0.0;
	a->tr_voltage = a->tr_thresh;
	a->mute_mult = 1.0 - exp (-1.0 / (a->rate * a->tr_tau_mute));
	a->unmute_mult = 1.0 - exp (-1.0 / (a->rate * a->tr_tau_unmute));
	a->ntup = (int)(a->tup * a->rate);
	a->ntdown = (int)(a->tdown * a->rate);
	a->cup = (double*) malloc0 ((a->ntup + 1) * sizeof (double));
	a->cdown = (double*) malloc0 ((a->ntdown + 1) * sizeof (double));
	compute_ssql_slews (a);
	a->state = 0;
	a->count = 0;
}

static void decalc_ssql (SSQL a)
{
	_aligned_free (a->tr_signal);
	_aligned_free (a->wdbuff);
	destroy_dbqlp (a->filt);
	_aligned_free (a->lpbuff);
	destroy_ftov (a->cvtr);
	_aligned_free (a->ftovbuff);
	_aligned_free (a->ibuff);
	destroy_cbl (a->dcbl);
	_aligned_free (a->b1);
	_aligned_free (a->cdown);
	_aligned_free (a->cup);
}

SSQL create_ssql (int run, int size, double* in, double* out, int rate, double tup, double tdown, 
	double muted_gain, double tau_mute, double tau_unmute, double wthresh, double tr_thresh, int rsize, double fmax)
{
	SSQL a = (SSQL) malloc0 (sizeof (ssql));
	a->run = run;
	a->size = size;
	a->in = in;
	a->out = out;
	a->rate = rate;
	a->tup = tup;
	a->tdown = tdown;
	a->muted_gain = muted_gain;
	a->tr_tau_mute = tau_mute;
	a->tr_tau_unmute = tau_unmute;
	a->wthresh = wthresh;
	a->tr_thresh = tr_thresh;
	a->tr_ss_mute = 1.0;
	a->tr_ss_unmute = 0.3125;
	a->wdtau = 0.5;
	a->ftov_rsize = rsize;
	a->ftov_fmax = fmax;
	calc_ssql (a);
	return a;
}

void destroy_ssql (SSQL a)
{
	decalc_ssql (a);
	_aligned_free (a);
}

void flush_ssql (SSQL a)
{
	
	memset (a->b1, 0, a->size * sizeof (complex));
	flush_cbl (a->dcbl);
	memset (a->ibuff, 0, a->size * sizeof (double));
	memset (a->ftovbuff, 0, a->size * sizeof (double));
	flush_ftov (a->cvtr);
	memset (a->lpbuff, 0, a->size * sizeof (double));
	flush_dbqlp (a->filt);
	memset (a->wdbuff, 0, a->size * sizeof (int));
	memset (a->tr_signal, 0, a->size * sizeof (int));
	a->wdaverage = 0.0;
	a->tr_voltage = a->tr_thresh;
	a->state = 0;
	a->count = 0;
}

enum _ssqlstate
{
	MUTED,
	INCREASE,
	UNMUTED,
	DECREASE
};

void xssql (SSQL a)
{
	if (a->run)
	{
		xcbl (a->dcbl);
		for (int i = 0; i < a->size; i++)
			a->ibuff[i] = a->b1[2 * i];
		xftov (a->cvtr);
		xdbqlp (a->filt);
		for (int i = 0; i < a->size; i++)
		{
			a->wdaverage = a->wdmult * a->wdaverage + (1.0 - a->wdmult) * a->lpbuff[i];
			if ((a->lpbuff[i] - a->wdaverage) > a->wthresh || (a->wdaverage - a->lpbuff[i]) > a->wthresh)
				a->wdbuff[i] = 0;
			else
				a->wdbuff[i] = 1;
		}
		for (int i = 0; i < a->size; i++)
		{
			if (a->wdbuff[i] == 0)
				a->tr_voltage += (a->tr_ss_unmute - a->tr_voltage) * a->unmute_mult;
			if (a->wdbuff[i] == 1)
				a->tr_voltage += (a->tr_ss_mute - a->tr_voltage) * a->mute_mult;
			if (a->tr_voltage > a->tr_thresh) a->tr_signal[i] = 0;
			else                              a->tr_signal[i] = 1;
		}
		for (int i = 0; i < a->size; i++)
		{
			switch (a->state)
			{
			case MUTED:
				if (a->tr_signal[i] == 1)
				{
					a->state = INCREASE;
					a->count = a->ntup;
				}
				a->out[2 * i + 0] = a->muted_gain * a->in[2 * i + 0];
				a->out[2 * i + 1] = a->muted_gain * a->in[2 * i + 1];
				break;
			case INCREASE:
				a->out[2 * i + 0] = a->in[2 * i + 0] * a->cup[a->ntup - a->count];
				a->out[2 * i + 1] = a->in[2 * i + 1] * a->cup[a->ntup - a->count];
				if (a->count-- == 0)
					a->state = UNMUTED;
				break;
			case UNMUTED:
				if (a->tr_signal[i] == 0)
				{
					a->state = DECREASE;
					a->count = a->ntdown;
				}
				a->out[2 * i + 0] = a->in[2 * i + 0];
				a->out[2 * i + 1] = a->in[2 * i + 1];
				break;
			case DECREASE:
				a->out[2 * i + 0] = a->in[2 * i + 0] * a->cdown[a->ntdown - a->count];
				a->out[2 * i + 1] = a->in[2 * i + 1] * a->cdown[a->ntdown - a->count];
				if (a->count-- == 0)
					a->state = MUTED;
				break;
			}
		}
	}
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->size * sizeof(complex));
}

void setBuffers_ssql (SSQL a, double* in, double* out)
{
	decalc_ssql (a);
	a->in = in;
	a->out = out;
	calc_ssql (a);
}

void setSamplerate_ssql (SSQL a, int rate)
{
	decalc_ssql (a);
	a->rate = rate;
	calc_ssql (a);
}

void setSize_ssql (SSQL a, int size)
{
	decalc_ssql (a);
	a->size = size;
	calc_ssql (a);
}

PORT
void SetRXASSQLRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].ssql.p->run = run;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXASSQLThreshold (int channel, double threshold)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (threshold)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].ssql.p->wthresh = threshold / 2.0;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXASSQLTauMute (int channel, double tau_mute)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (tau_mute)) return;
	SSQL a = rxa[channel].ssql.p;
	EnterCriticalSection (&ch[channel].csDSP);
	a->tr_tau_mute = tau_mute;
	a->mute_mult = 1.0 - exp (-1.0 / (a->rate * a->tr_tau_mute));
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXASSQLTauUnMute (int channel, double tau_unmute)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (tau_unmute)) return;
	SSQL a = rxa[channel].ssql.p;
	EnterCriticalSection (&ch[channel].csDSP);
	a->tr_tau_unmute = tau_unmute;
	a->unmute_mult = 1.0 - exp (-1.0 / (a->rate * a->tr_tau_unmute));
	LeaveCriticalSection (&ch[channel].csDSP);
}