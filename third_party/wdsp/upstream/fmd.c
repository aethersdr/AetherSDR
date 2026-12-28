/*  fmd.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2023, 2026 Warren Pratt, NR0V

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

#include "iir.h"
#include "firmin.h"
#include "wcpAGC.h"
typedef struct _fmd
{
	int run;
	int size;
	double* in;
	double* out;
	double rate;
	double f_low;						// audio low cutoff
	double f_high;						// audio high cutoff
	double fmin;						// pll - minimum carrier freq to lock
	double fmax;						// pll - maximum carrier freq to lock
	double omega_min;					// pll - minimum lock check parameter
	double omega_max;					// pll - maximum lock check parameter
	double zeta;						// pll - damping factor; as coded, must be <=1.0
	double omegaN;						// pll - natural frequency
	double phs;							// pll - phase accumulator
	double omega;						// pll - locked pll frequency
	double fil_out;						// pll - filter output
	double g1, g2;						// pll - filter gain parameters
	double pllpole;						// pll - pole frequency
	double tau;
	double mtau;
	double onem_mtau;
	double fmdc;
	double deviation;
	double again;
	double* audio;
	FIRCORE pde;
	int nc_de;
	int nc_de_req;
	int mp_de;
	FCIMP pfcimp;
	double g0_de;
	double g1_de;
	double scale_de;
	int wintype_de;
	FIRCORE paud;
	int nc_aud;
	int nc_aud_req;
	int mp_aud;
	double afgain;
	SNOTCH sntch;
	int sntch_run;
	double ctcss_freq;
	WCPAGC plim;
	int lim_run;
	double lim_gain;
	double lim_pre_gain;
} fmd, * FMD;

static double* aud_impulse (FMD a)
{
	double fh = 1.1 * a->f_high;
	if (fh > 0.5 * a->rate) fh = 0.5 * a->rate;
	return fir_bandpass (a->nc_aud, 0.8 * a->f_low, fh, a->rate, 0, 1, a->afgain / (2.0 * a->size));
}

static void calc_fmd (FMD a)
{
	a->omega_min = TWOPI * a->fmin / a->rate;
	a->omega_max = TWOPI * a->fmax / a->rate;
	a->g1 = 1.0 - exp(-2.0 * a->omegaN * a->zeta / a->rate);
	a->g2 = -a->g1 + 2.0 * (1 - exp(-a->omegaN * a->zeta / a->rate) * cos(a->omegaN / a->rate * sqrt(1.0 - a->zeta * a->zeta)));
	a->phs = 0.0;
	a->fil_out = 0.0;
	a->omega = 0.0;
	a->pllpole = a->omegaN * sqrt(2.0 * a->zeta * a->zeta + 1.0 + sqrt((2.0 * a->zeta * a->zeta + 1.0) * (2.0 * a->zeta * a->zeta + 1.0) + 1)) / TWOPI;
	a->mtau = exp(-1.0 / (a->rate * a->tau));
	a->onem_mtau = 1.0 - a->mtau;
	a->fmdc = 0.0;
	a->again = a->rate / (a->deviation * TWOPI);
	a->sntch = create_snotch(a->sntch_run, a->size, a->out, a->out, (int)a->rate, a->ctcss_freq,
		18.0 * PI / (3.0 * a->rate));
	a->plim = create_wcpagc (
		1,											// run - always ON
		5,											// mode
		1,											// 0 for max(I,Q), 1 for envelope
		a->out,										// input buff pointer
		a->out,										// output buff pointer
		a->size,									// io_buffsize
		(int)a->rate,								// sample rate
		0.001,										// tau_attack
		0.008,										// tau_decay
		4,											// n_tau
		a->lim_gain,								// max_gain (sets threshold, initial value)
		1.0,										// var_gain / slope
		1.0,										// fixed_gain
		1.0,										// max_input
		0.9,										// out_targ
		0.250,										// tau_fast_backaverage
		0.004,										// tau_fast_decay
		4.0,										// pop_ratio
		0,											// hang_enable
		0.500,										// tau_hang_backmult
		0.500,										// hangtime
		2.000,										// hang_thresh
		0.100);										// tau_hang_decay
}

static void decalc_fmd (FMD a)
{
	destroy_wcpagc(a->plim);
	destroy_snotch(a->sntch);
}

FMD create_fmd( int run, int size, double* in, double* out, int rate, double deviation, double f_low, double f_high, 
	double fmin, double fmax, double zeta, double omegaN, double tau, double afgain, int sntch_run, double ctcss_freq, 
	int nc_de, int mp_de, int nc_aud, int mp_aud)
{
	FMD a = (FMD) malloc0 (sizeof (fmd));
	a->run = run;
	a->size = size;
	a->in = in;
	a->out = out;
	a->rate = (double)rate;
	a->deviation = deviation;
	a->f_low = f_low;
	a->f_high = f_high;
	a->fmin = fmin;
	a->fmax = fmax;
	a->zeta = zeta;
	a->omegaN = omegaN;
	a->tau = tau;
	a->afgain = afgain;
	a->sntch_run = sntch_run;
	a->ctcss_freq = ctcss_freq;
	a->nc_de_req = nc_de;
	a->nc_de = fir_nc_for_size (a->nc_de_req, a->size);
	a->mp_de = mp_de;
	a->nc_aud_req = nc_aud;
	a->nc_aud = fir_nc_for_size (a->nc_aud_req, a->size);
	a->mp_aud = mp_aud;
	a->lim_run = 0;
	a->lim_pre_gain = 0.4;
	a->lim_gain = 2.5;
	calc_fmd (a);
	a->g0_de = +20.0 * log10 (a->f_high / a->f_low);
	a->g1_de = 0.0;
	a->scale_de = 1.0 / (2.0 * a->size);
	a->wintype_de = 0;
	a->pfcimp = build_fcimp (a->nc_de, a->wintype_de);
	a->audio = (double *) malloc0 (a->size * sizeof (complex));
	exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
	a->pde = create_fircore (a->size, a->audio, a->out, a->nc_de, a->mp_de, 4, get_pfcpulse(a->pfcimp));
	double* impulse = aud_impulse (a);
	a->paud = create_fircore (a->size, a->out, a->out, a->nc_aud, a->mp_aud, 4, impulse);
	_aligned_free (impulse);
	return a;
}

void destroy_fmd (FMD a)
{
	destroy_fircore (a->paud);
	destroy_fircore (a->pde);
	_aligned_free (a->audio);
	teardown_fcimp (a->pfcimp);
	decalc_fmd (a);
	_aligned_free (a);
}

void flush_fmd (FMD a)
{
	memset (a->audio, 0, a->size * sizeof (complex));
	flush_fircore (a->pde);
	flush_fircore (a->paud);
	a->phs = 0.0;
	a->fil_out = 0.0;
	a->omega = 0.0;
	a->fmdc = 0.0;
	flush_snotch (a->sntch);
	flush_wcpagc (a->plim);
}

void xfmd (FMD a)
{
	if (a->run)
	{
		int i;
		double det;
		double vco[2], corr[2];
		for (i = 0; i < a->size; i++)
		{
			vco[0]  = cos (a->phs);
			vco[1]  = sin (a->phs);
			corr[0] = + a->in[2 * i + 0] * vco[0] + a->in[2 * i + 1] * vco[1];
			corr[1] = - a->in[2 * i + 0] * vco[1] + a->in[2 * i + 1] * vco[0];
			if ((corr[0] == 0.0) && (corr[1] == 0.0)) corr[0] = 1.0;
			det = atan2 (corr[1], corr[0]);
			a->omega += a->g2 * det;
			if (a->omega < a->omega_min) a->omega = a->omega_min;
			if (a->omega > a->omega_max) a->omega = a->omega_max;
			a->fil_out = a->g1 * det + a->omega;
			a->phs += a->fil_out;
			while (a->phs >= TWOPI) a->phs -= TWOPI;
			while (a->phs < 0.0) a->phs += TWOPI;
			a->fmdc = a->mtau * a->fmdc + a->onem_mtau * a->fil_out;
			a->audio[2 * i + 0] = a->again * (a->fil_out - a->fmdc);
			a->audio[2 * i + 1] = a->audio[2 * i + 0];
		}
		xfircore (a->pde);
		xfircore (a->paud);
		xsnotch (a->sntch);
		if (a->lim_run)
		{
			for (i = 0; i < 2 * a->size; i++)
				a->out[i] *= a->lim_pre_gain;
			xwcpagc (a->plim);
		}
	}
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->size * sizeof (complex));
}

void setBuffers_fmd (FMD a, double* in, double* out)
{
	decalc_fmd (a);
	a->in = in;
	a->out = out;
	calc_fmd (a);
	setBuffers_fircore (a->pde,  a->audio, a->out);
	setBuffers_fircore (a->paud, a->out, a->out);
	setBuffers_wcpagc (a->plim, a->out, a->out);
}

void setSamplerate_fmd (FMD a, int rate)
{
	decalc_fmd (a);
	a->rate = rate;
	calc_fmd (a);
	exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
	setImpulse_fircore (a->pde, get_pfcpulse(a->pfcimp), 1);
	double* impulse = aud_impulse (a);
	setImpulse_fircore (a->paud, impulse, 1);
	_aligned_free (impulse);
	setSamplerate_wcpagc (a->plim, (int)a->rate);
}

void setSize_fmd (FMD a, int size)
{
	int nc_de;
	decalc_fmd (a);
	_aligned_free (a->audio);
	a->size = size;
	nc_de = fir_nc_for_size (a->nc_de_req, a->size);
	if (nc_de != a->nc_de)
	{
		a->nc_de = nc_de;
		teardown_fcimp (a->pfcimp);
		a->pfcimp = build_fcimp (a->nc_de, a->wintype_de);
	}
	a->nc_aud = fir_nc_for_size (a->nc_aud_req, a->size);
	calc_fmd (a);
	a->audio = (double *) malloc0 (a->size * sizeof (complex));
	a->scale_de = 1.0 / (2.0 * a->size);
	destroy_fircore (a->pde);
	exec_fcimp(a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
	a->pde = create_fircore (a->size, a->audio, a->out, a->nc_de, a->mp_de, 4, get_pfcpulse(a->pfcimp));
	destroy_fircore (a->paud);
	double* impulse = aud_impulse (a);
	a->paud = create_fircore (a->size, a->out, a->out, a->nc_aud, a->mp_aud, 4, impulse);
	_aligned_free (impulse);
	setSize_wcpagc (a->plim, a->size);
}

double* getFMDpAudio (int channel)
{
	FMD a = rxa[channel].fmd.p;
	return a->audio;
}

double* getFMDpPllpole (int channel)
{
	FMD a = rxa[channel].fmd.p;
	return &a->pllpole;
}

void setFMDRun(int channel, int run)
{
	FMD a = rxa[channel].fmd.p;
	a->run = run;
}

PORT
void SetRXAFMDeviation (int channel, double deviation)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (deviation)) return;
	if (!(deviation > 0.0)) return;
	FMD a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	a->deviation = deviation;
	a->again = a->rate / (a->deviation * TWOPI);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXACTCSSFreq (int channel, double freq)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (freq)) return;
	if (freq <  50.0) freq =  50.0;
	if (freq > 300.0) freq = 300.0;
	FMD a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	a->ctcss_freq = freq;
	SetSNCTCSSFreq (a->sntch, a->ctcss_freq);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXACTCSSRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	FMD a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	a->sntch_run = run;
	SetSNCTCSSRun (a->sntch, a->sntch_run);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
int SetRXAFMNCde (int channel, int nc)
{
	int rc;
	FMD a;
	if ((rc = check_filter_nc (channel, 0, nc)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	a->nc_de_req = nc;
	nc = fir_nc_for_size (a->nc_de_req, a->size);
	if (a->nc_de != nc)
	{
		a->nc_de = nc;
		teardown_fcimp (a->pfcimp);
		a->pfcimp = build_fcimp (a->nc_de, a->wintype_de);
		exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
		setNc_fircore (a->pde, a->nc_de, get_pfcpulse(a->pfcimp));
	}
	LeaveCriticalSection (&ch[channel].csDSP);
	return WDSP_OK;
}

PORT
void SetRXAFMMPde (int channel, int mp)
{
	if (!unit_open (channel, 0)) return;
	FMD a;
	a = rxa[channel].fmd.p;
	if (a->mp_de != mp)
	{
		a->mp_de = mp;
		setMp_fircore (a->pde, a->mp_de);
	}
}

PORT
int SetRXAFMNCaud (int channel, int nc)
{
	int rc;
	FMD a;
	double* impulse;
	if ((rc = check_filter_nc (channel, 0, nc)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	a->nc_aud_req = nc;
	nc = fir_nc_for_size (a->nc_aud_req, a->size);
	if (a->nc_aud != nc)
	{
		a->nc_aud = nc;
		impulse = aud_impulse (a);
		setNc_fircore (a->paud, a->nc_aud, impulse);
		_aligned_free (impulse);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
	return WDSP_OK;
}

int getNc_fmd (FMD a)
{
	return (a->nc_de < a->nc_aud) ? a->nc_de : a->nc_aud;
}

PORT
void SetRXAFMMPaud (int channel, int mp)
{
	if (!unit_open (channel, 0)) return;
	FMD a;
	a = rxa[channel].fmd.p;
	if (a->mp_aud != mp)
	{
		a->mp_aud = mp;
		setMp_fircore (a->paud, a->mp_aud);
	}
}

PORT
void SetRXAFMLimRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	FMD a;
	a = rxa[channel].fmd.p;
	EnterCriticalSection(&ch[channel].csDSP);
	if (a->lim_run != run)
	{
		if (run && !a->lim_run)
			flush_wcpagc (a->plim);
		a->lim_run = run;
	}
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
void SetRXAFMLimGain (int channel, double gaindB)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (gaindB)) return;
	if (gaindB < -30.0) gaindB = -30.0;
	if (gaindB >  60.0) gaindB =  60.0;
	double gain = pow(10.0, gaindB / 20.0);
	FMD a = rxa[channel].fmd.p;
	EnterCriticalSection(&ch[channel].csDSP);
	if (a->lim_gain != gain)
	{
		a->lim_gain = gain;
		setMaxGain_wcpagc (a->plim, a->lim_gain);
	}
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
void SetRXAFMAFFilter(int channel, double low, double high)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (low) || !is_finite (high)) return;
	if (!(low > 0.0 && low < high)) return;
	FMD a = rxa[channel].fmd.p;
	EnterCriticalSection(&ch[channel].csDSP);
	if (high > 0.5 * a->rate) high = 0.5 * a->rate;
	if (low >= high) { LeaveCriticalSection(&ch[channel].csDSP);  return; }
	if (a->f_low != low || a->f_high != high)
	{
		a->f_low = low;
		a->f_high = high;
		a->g0_de = +20.0 * log10(a->f_high / a->f_low);
		a->g1_de = 0.0;
		exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
		setImpulse_fircore (a->pde, get_pfcpulse (a->pfcimp), 1);
		double* impulse = aud_impulse (a);
		setImpulse_fircore (a->paud, impulse, 1);
		_aligned_free (impulse);
	}
	LeaveCriticalSection(&ch[channel].csDSP);
}
