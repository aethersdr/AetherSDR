/*  bandpass.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2016, 2017, 2026 Warren Pratt, NR0V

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

typedef struct _bps
{
	int run;
	int position;
	int size;
	double* in;
	double* out;
	double f_low;
	double f_high;
	double* infilt;
	double* product;
	double* mults;
	double samplerate;
	int wintype;
	double gain;
	fftw_plan CFor;
	fftw_plan CRev;
}bps, *BPS;

typedef struct _bandpass
{
	int run;
	int position;
	int size;
	int nc;
	int nc_req;
	int mp;
	double* in;
	double* out;
	double f_low;
	double f_high;
	double samplerate;
	int wintype;
	double gain;
	int qi;
	FIRCORE p;
}bandpass, *BANDPASS;

static void calc_bps (BPS a)
{
	double* impulse;
	a->infilt = (double *)malloc0(2 * a->size * sizeof(complex));
	a->product = (double *)malloc0(2 * a->size * sizeof(complex));
	impulse = fir_bandpass(a->size + 1, a->f_low, a->f_high, a->samplerate, a->wintype, 1, 1.0 / (double)(2 * a->size));
	a->mults = fftcv_mults(2 * a->size, impulse);
	a->CFor = wdsp_plan_dft_1d (2 * a->size, (fftw_complex *)a->infilt, (fftw_complex *)a->product, FFTW_FORWARD, FFTW_PATIENT);
	a->CRev = wdsp_plan_dft_1d (2 * a->size, (fftw_complex *)a->product, (fftw_complex *)a->out, FFTW_BACKWARD, FFTW_PATIENT);
	_aligned_free(impulse);
}

static void decalc_bps (BPS a)
{
	wdsp_destroy_plan (a->CRev);
	wdsp_destroy_plan (a->CFor);
	_aligned_free(a->mults);
	_aligned_free(a->product);
	_aligned_free(a->infilt);
}

BPS create_bps (int run, int position, int size, double* in, double* out, 
	double f_low, double f_high, int samplerate, int wintype, double gain)
{
	BPS a = (BPS) malloc0 (sizeof (bps));
	a->run = run;
	a->position = position;
	a->size = size;
	a->samplerate = (double)samplerate;
	a->wintype = wintype;
	a->gain = gain;
	a->in = in;
	a->out = out;
	a->f_low = f_low;
	a->f_high = f_high;
	calc_bps (a);
	return a;
}

void destroy_bps (BPS a)
{
	decalc_bps (a);
	_aligned_free (a);
}

void flush_bps (BPS a)
{
	memset (a->infilt, 0, 2 * a->size * sizeof (complex));
}

void xbps (BPS a, int pos)
{
	int i;
	double I, Q;
	if (a->run && pos == a->position)
	{
		memcpy (&(a->infilt[2 * a->size]), a->in, a->size * sizeof (complex));
		fftw_execute (a->CFor);
		for (i = 0; i < 2 * a->size; i++)
		{
			I = a->gain * a->product[2 * i + 0];
			Q = a->gain * a->product[2 * i + 1];
			a->product[2 * i + 0] = I * a->mults[2 * i + 0] - Q * a->mults[2 * i + 1];
			a->product[2 * i + 1] = I * a->mults[2 * i + 1] + Q * a->mults[2 * i + 0];
		}
		fftw_execute (a->CRev);
		memcpy (a->infilt, &(a->infilt[2 * a->size]), a->size * sizeof(complex));
	}
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->size * sizeof (complex));
}

void setBuffers_bps (BPS a, double* in, double* out)
{
	decalc_bps (a);
	a->in = in;
	a->out = out;
	calc_bps (a);
}

void setSamplerate_bps (BPS a, int rate)
{
	decalc_bps (a);
	a->samplerate = rate;
	calc_bps (a);
}

void setSize_bps (BPS a, int size)
{
	decalc_bps (a);
	a->size = size;
	calc_bps (a);
}

void setFreqs_bps (BPS a, double f_low, double f_high)
{
	decalc_bps (a);
	a->f_low = f_low;
	a->f_high = f_high;
	calc_bps (a);
}

double getGain_bandpass (BANDPASS a)
{
	return a->gain;
}

int getRun_bandpass (BANDPASS a)
{
	return a->run;
}

void setRun_bandpass (BANDPASS a, int run)
{
	a->run = run;
}

int getPosition_bandpass (BANDPASS a)
{
	return a->position;
}

void setPosition_bandpass (BANDPASS a, int position)
{
	a->position = position;
}

void setUpdate_bandpass (BANDPASS a)
{
	setUpdate_fircore (a->p);
}

BANDPASS create_bandpass (int run, int position, int size, int nc, int mp, double* in, double* out, 
	double f_low, double f_high, int samplerate, int wintype, double gain)
{
	BANDPASS a = (BANDPASS) malloc0 (sizeof (bandpass));
	double* impulse;
	a->run = run;
	a->position = position;
	a->size = size;
	a->nc_req = nc;
	a->nc = fir_nc_for_size (a->nc_req, a->size);
	a->mp = mp;
	a->in = in;
	a->out = out;
	a->f_low = f_low;
	a->f_high = f_high;
	a->samplerate = samplerate;
	a->wintype = wintype;
	a->gain = gain;
	impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
	a->p = create_fircore (a->size, a->in, a->out, a->nc, a->mp, 16, impulse);
	_aligned_free (impulse);
	return a;
}

void destroy_bandpass (BANDPASS a)
{
	destroy_fircore (a->p);
	_aligned_free (a);
}

void flush_bandpass (BANDPASS a)
{
	flush_fircore (a->p);
}

void xbandpass (BANDPASS a, int pos)
{
	if (a->run && a->position == pos)
	{
		xfircore (a->p);
		if (a->qi)
			for (int i = 0; i < a->size; i++)
				a->out[2 * i + 1] = a->out[2 * i + 0];
	}
	else if (a->out != a->in)
		memcpy (a->out, a->in, a->size * sizeof (complex));
}

void setBuffers_bandpass (BANDPASS a, double* in, double* out)
{
	a->in = in;
	a->out = out;
	setBuffers_fircore (a->p, a->in, a->out);
}

void setSamplerate_bandpass (BANDPASS a, int rate)
{
	double* impulse;
	lock_fircore (a->p);
	a->samplerate = rate;
	impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
	setImpulse_fircore (a->p, impulse, 1);
	_aligned_free (impulse);
	unlock_fircore (a->p);
}

void setSize_bandpass (BANDPASS a, int size)
{
	double* impulse;
	int nc;
	lock_fircore (a->p);
	nc = fir_nc_for_size (a->nc_req, size);
	a->size = size;
	if (nc != a->nc)
	{
		a->nc = nc;
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setSizeNc_fircore (a->p, a->size, a->nc, impulse);
	}
	else
	{
		setSize_fircore (a->p, a->size);
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setImpulse_fircore (a->p, impulse, 1);
	}
	_aligned_free (impulse);
	unlock_fircore (a->p);
}

static void setNc_bandpass (BANDPASS a, int nc_req)
{
	double* impulse;
	int nc;
	lock_fircore (a->p);
	nc = fir_nc_for_size (nc_req, a->size);
	a->nc_req = nc_req;
	if (nc != a->nc)
	{
		a->nc = nc;
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setNc_fircore (a->p, a->nc, impulse);
		_aligned_free (impulse);
	}
	unlock_fircore (a->p);
}

void setGain_bandpass (BANDPASS a, double gain, int update)
{
	double* impulse;
	lock_fircore (a->p);
	a->gain = gain;
	impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
	setImpulse_fircore (a->p, impulse, update);
	_aligned_free (impulse);
	unlock_fircore (a->p);
}

static double bp1_gain (int amd_run, double f_low, double f_high)
{
	return (amd_run || f_low >= 0.0 || f_high <= 0.0) ? 2.0 : 1.0;
}

void setGain_bp1 (BANDPASS a, int amd_run, int update)
{
	double* impulse;
	double gain;
	lock_fircore (a->p);
	gain = bp1_gain (amd_run, a->f_low, a->f_high);
	if (gain != a->gain)
	{
		a->gain = gain;
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setImpulse_fircore (a->p, impulse, update);
		_aligned_free (impulse);
	}
	unlock_fircore (a->p);
}

int getQI_bandpass (BANDPASS a)
{
	return a->qi;
}

void CalcBandpassFilter (BANDPASS a, double f_low, double f_high, double gain)
{
	double* impulse;
	lock_fircore (a->p);
	if ((a->f_low != f_low) || (a->f_high != f_high) || (a->gain != gain))
	{
		a->f_low = f_low;
		a->f_high = f_high;
		a->gain = gain;
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setImpulse_fircore (a->p, impulse, 1);
		_aligned_free (impulse);
	}
	unlock_fircore (a->p);
}

PORT
void SetRXABandpassRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].bp1.p->run = run;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXABandpassFreqs (int channel, double f_low, double f_high)
{
	if (!unit_open (channel, 0)) return;
	double* impulse;
	double gain;
	int amd_run;
	BANDPASS a = rxa[channel].bp1.p;
	if (!is_finite (f_low) || !is_finite (f_high)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	amd_run = getRun_amd (rxa[channel].amd.p);
	LeaveCriticalSection (&ch[channel].csDSP);
	lock_fircore (a->p);
	{
		double nyq = 0.5 * a->samplerate;
		if (f_low  < -nyq) f_low  = -nyq;
		if (f_low  > nyq) f_low  = nyq;
		if (f_high < -nyq) f_high = -nyq;
		if (f_high > nyq) f_high = nyq;
	}
	gain = bp1_gain (amd_run, f_low, f_high);
	if ((f_low != a->f_low) || (f_high != a->f_high) || (gain != a->gain))
	{
		a->f_low = f_low;
		a->f_high = f_high;
		a->gain = gain;
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setImpulse_fircore (a->p, impulse, 1);
		_aligned_free (impulse);
	}
	unlock_fircore (a->p);
	EnterCriticalSection (&ch[channel].csDSP);
	a->qi = (f_low < 0.0 && f_high > 0.0);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXABandpassWindow (int channel, int wintype)
{
	if (!unit_open (channel, 0)) return;
	double* impulse;
	BANDPASS a = rxa[channel].bp1.p;
	lock_fircore (a->p);
	if ((a->wintype != wintype))
	{
		a->wintype = wintype;
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setImpulse_fircore (a->p, impulse, 1);
		_aligned_free (impulse);
	}
	unlock_fircore (a->p);
}

PORT
int SetRXABandpassNC (int channel, int nc)
{
	int rc;
	BANDPASS a;
	if ((rc = check_filter_nc (channel, 0, nc)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].bp1.p;
	setNc_bandpass (a, nc);
	LeaveCriticalSection (&ch[channel].csDSP);
	return WDSP_OK;
}

PORT
void SetRXABandpassMP (int channel, int mp)
{
	if (!unit_open (channel, 0)) return;
	BANDPASS a;
	a = rxa[channel].bp1.p;
	if (mp != a->mp)
	{
		a->mp = mp;
		setMp_fircore (a->p, a->mp);
	}
}

PORT
void SetTXABandpassRun (int channel, int run)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].bp1.p->run = run;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetTXABandpassWindow (int channel, int wintype)
{
	if (!unit_open (channel, 1)) return;
	double* impulse;
	BANDPASS a;
	a = txa[channel].bp0.p;
	lock_fircore (a->p);
	if (a->wintype != wintype)
	{
		a->wintype = wintype;
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setImpulse_fircore (a->p, impulse, 1);
		_aligned_free (impulse);
	}
	unlock_fircore (a->p);
	a = txa[channel].bp1.p;
	lock_fircore (a->p);
	if (a->wintype != wintype)
	{
		a->wintype = wintype;
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setImpulse_fircore (a->p, impulse, 1);
		_aligned_free (impulse);
	}
	unlock_fircore (a->p);
	a = txa[channel].bp2.p;
	lock_fircore (a->p);
	if (a->wintype != wintype)
	{
		a->wintype = wintype;
		impulse = fir_bandpass (a->nc, a->f_low, a->f_high, a->samplerate, a->wintype, 1, a->gain / (double)(2 * a->size));
		setImpulse_fircore (a->p, impulse, 1);
		_aligned_free (impulse);
	}
	unlock_fircore (a->p);
}

PORT
int SetTXABandpassNC (int channel, int nc)
{
	int rc;
	BANDPASS a;
	if ((rc = check_filter_nc (channel, 1, nc)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csDSP);
	a = txa[channel].bp0.p;
	setNc_bandpass (a, nc);
	a = txa[channel].bp1.p;
	setNc_bandpass (a, nc);
	a = txa[channel].bp2.p;
	setNc_bandpass (a, nc);
	LeaveCriticalSection (&ch[channel].csDSP);
	return WDSP_OK;
}

int getNc_bandpass (BANDPASS a)
{
	return a->nc;
}

int getMp_bandpass (BANDPASS a)
{
	return a->mp;
}

void setMp_bandpass (BANDPASS a, int mp)
{
	if (mp != a->mp)
	{
		a->mp = mp;
		setMp_fircore (a->p, a->mp);
	}
}

PORT
void SetTXABandpassMP (int channel, int mp)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	setMp_bandpass (txa[channel].bp0.p, mp);
	TXASetupBPPhase (channel);
	LeaveCriticalSection (&ch[channel].csDSP);
}