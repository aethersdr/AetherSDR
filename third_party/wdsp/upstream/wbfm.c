/*  wbfm.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2026 Warren Pratt, NR0V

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

#define _CRT_SECURE_NO_WARNINGS
#include <limits.h>
#include "comm.h"
#include "../include/aether_wbfm_observation.h"

typedef struct _wbfm
{
	int run;
	int size;
	double* in;
	double* out;
	double rate;

	int run_filin;
	FIRCORE pfilin;
	double* filin_out;
	double flow_filin;
	double fhigh_filin;
	int nc_filin;

	double* disc_out;
	double* fil19_out;
	double* fil53_out;
	double* LmR;
	double* LpR;
	double* L;
	double* R;

	double discSave_I;
	double discSave_Q;
	double dcb_fc;
	double dcb_R;
	double dcbSave_x[2];			// [0] for L, [1] for R
	double dcbSave_y[2];			// [0] for L, [1] for R
	double disc_gain_comp;
	// AetherSDR patch 19: opt-in continuous-FM discriminator response correction.
	int disc_compensate;
	double disc_history[13];
	int disc_history_index;
	
	FIRCORE pfil0_15;
	double flow_fil0_15;
	double fhigh_fil0_15;
	int nc_fil0_15;

	FIRCORE pfil19;
	double flow_fil19;
	double fhigh_fil19;
	double magComp_fil19;
	int nc_fil19;

	FIRCORE pfil23_53;
	double flow_fil23_53;
	double fhigh_fil23_53;
	double magComp_fil23_53;
	int nc_fil23_53;

	double tau_attack;
	double n_tau;
	double targ_mult;
	double out_targ;
	int agc_delay;
	WCPAGC pAGC_Pilot;

	DMPH dmphL;
	DMPH dmphR;

	INDY pIndy;

	WBSQL psql;
	int sq_method;			// squelch method (0 or 1)
	double sq_open;			// squelch threshold (dB)

	int stereo;
	// AetherSDR patch 19: lock-free publication of the last completed decoder block.
	long stereoPublished;
	// AetherSDR patch 21: all publication words use interlocked accesses. Word zero
	// is a sequence; the remaining fixed words form one coherent bounded snapshot.
	long receptionPublished[18];
	uint64_t receptionSamples, lockedSamples, stableSamples;
	uint32_t lockLossCount, reacquisitionCount;
	int receptionPreviousStereo, receptionHadPilot;
	int force_mono;
	double sqgain;
	double mag19;
	int dmph;
	int dmph_type;

	SDELAY del15;
	SDELAY del53;

} wbfm, *WBFM;


typedef struct _indy
{
	int size;
	double rate;
	double* pilot;
	double phs_delta;
	double phs;
	double filt_cutoff;
	double alpha;
	double oneMinusAlpha;
	double filtIstable;
	double filtQstable;
	double low_thresh;
	double high_thresh;
	int on_delay_frames;
	int off_delay_frames;
	int consecutive_high_frames;
	int consecutive_low_frames;
	int stereo;
}indy, * INDY;

static INDY create_indy(int size, double rate, double* pilot)
{
	INDY a = (INDY)malloc0(sizeof(indy));
	a->size = size;
	a->rate = rate;
	a->pilot = pilot;
	a->phs_delta = TWOPI * 19000.0 / a->rate;
	a->phs = 0.0;
	a->filt_cutoff = 4.0;
	a->alpha = (TWOPI * a->filt_cutoff) / a->rate;
	a->oneMinusAlpha = 1.0 - a->alpha;
	a->filtIstable = 0.0;
	a->filtQstable = 0.0;
	a->low_thresh  = 0.03;
	a->high_thresh = 0.06;
	a->on_delay_frames  = (int)((0.5 * a->rate)/ a->size);
	a->off_delay_frames = (int)((1.0 * a->rate)/ a->size);
	a->consecutive_high_frames = 0;
	a->consecutive_low_frames  = 0;
	a->stereo = 0;
	return a;
}

static void destroy_indy(INDY a)
{
	_aligned_free(a);
}

static void flush_indy(INDY a)
{
	a->phs = 0.0;
	a->filtIstable = 0.0;
	a->filtQstable = 0.0;
	a->consecutive_high_frames = 0;
	a->consecutive_low_frames = 0;
	a->stereo = 0;
}

static void xindy(INDY a, int* stereo, double* magnitude)
{
	double mag  = 0.0;
	double mixI = 0.0, mixQ = 0.0;
	double oscI = 0.0, oscQ = 0.0;
	for (int i = 0; i < a->size; i++)
	{
		oscI = +cos(a->phs);
		oscQ = +sin(a->phs);
		a->phs += a->phs_delta;
		if (a->phs >= TWOPI) a->phs -= TWOPI;
		mixI = a->pilot[2 * i + 0] * oscI - a->pilot[2 * i + 1] * oscQ;
		mixQ = a->pilot[2 * i + 0] * oscQ + a->pilot[2 * i + 1] * oscI;
		a->filtIstable = a->alpha * mixI + a->oneMinusAlpha * a->filtIstable;
		a->filtQstable = a->alpha * mixQ + a->oneMinusAlpha * a->filtQstable;
	}
	mag = sqrt(a->filtIstable * a->filtIstable + a->filtQstable * a->filtQstable);
	if (mag > a->high_thresh)
	{
		a->consecutive_low_frames = 0;
		if (a->consecutive_high_frames < INT_MAX) a->consecutive_high_frames++;
		if (a->consecutive_high_frames >= a->on_delay_frames)
			a->stereo = 1;
	}
	else if (mag < a->low_thresh)
	{
		a->consecutive_high_frames = 0;
		if (a->consecutive_low_frames < INT_MAX) a->consecutive_low_frames++;
		if (a->consecutive_low_frames >= a->off_delay_frames)
			a->stereo = 0;
	}
	else
	{
		a->consecutive_low_frames = 0;
		a->consecutive_high_frames = 0;
	}
	*stereo = a->stereo;
	*magnitude = mag;
}


typedef struct _dmph
{
	int run;
	double rate;
	int size;
	double* in;
	double* out;
	double tau;				// de-emphasis time-constant
	double b[2];
	double a[2];
	double x_z1;
	double y_z1;
}dmph, * DMPH;

static void calc_dmph(DMPH a)
{
	double c = 1.0 / tan(1.0 / (2.0 * a->rate * a->tau));
	double denominator = 1.0 + c;
	a->b[0] = 1.0 / denominator;
	a->b[1] = 1.0 / denominator;
	a->a[0] = 1.0;
	a->a[1] = (1.0 - c) / denominator;
	a->x_z1 = 0.0;
	a->y_z1 = 0.0;
}

static DMPH create_dmph(int run, double rate, int dmph_type, int size, double* in, double* out)
{
	DMPH a = (DMPH)malloc0(sizeof(dmph));
	a->run = run;
	a->rate = rate;
	a->size = size;
	a->in = in;
	a->out = out;
	if (!dmph_type) a->tau = 75.0e-6;
	else            a->tau = 50.0e-6;
	calc_dmph(a);
	return a;
}

static void destroy_dmph(DMPH a)
{
	_aligned_free(a);
}

static void xdmph(DMPH a)
{
	if (a->run)
	{
		double x = 0.0, y = 0.0;
		for (int i = 0; i < a->size; i++)
		{
			x = a->in[i];
			y = (a->b[0] * x) + (a->b[1] * a->x_z1) - (a->a[1] * a->y_z1);
			a->x_z1 = x;
			a->y_z1 = y;
			a->out[i] = y;
		}
	}
	else if (a->out != a->in)
		memcpy(a->out, a->in, a->size * sizeof(double));
}

static void flush_dmph(DMPH a)
{
	a->x_z1 = 0.0;
	a->y_z1 = 0.0;
}

static void setValues_dmph(DMPH a, int run, int dmph_type)
{
	a->run = run;
	if (!dmph_type) a->tau = 75.0e-6;
	else            a->tau = 50.0e-6;
	calc_dmph(a);
}


typedef struct _bq_section
{
	double b0, b1, b2;
	double a1, a2;
	double x_z1, x_z2;
	double y_z1, y_z2;
}bqs, *BQS;

typedef struct _noisepower
{
	double rate;
	int size;
	double* in;
	double* buff;
	double alpha_attack;
	double alpha_release;
	double pwr;
	bqs bqsec[2];
	int ok;
}nopwr, *NOPWR;

static int calc_bqs(double fs, double f_low, double f_high, bqs bqsec[])
{
	double w_low = 2.0 * fs * tan(PI * f_low / fs);
	double w_high = 2.0 * fs * tan(PI * f_high / fs);
	if (!(w_low * w_high > 0.0) || !isfinite(w_low) || !isfinite(w_high))
	{
		memset(bqsec, 0, 2 * sizeof(bqs));
		return 0;
	}
	double BW = w_high - w_low;
	double W0 = sqrt(w_low * w_high);
	double pole_re[2] = { -sin(PI / 4.0), -sin(3.0 * PI / 4.0) };
	double pole_im[2] = {  cos(PI / 4.0),  cos(3.0 * PI / 4.0) };
	double W0sq = W0 * W0;
	double T = 1.0 / fs;
	for (int k = 0; k < 2; k++) 
	{
		double a1_a = -BW * pole_re[k];
		double a2_a = W0sq + BW * BW * (pole_im[k] * pole_im[k]
			- pole_re[k] * pole_re[k]);
		double K = 2.0 / T;
		double Ksq = K * K;
		double d0 = Ksq + a1_a * K + a2_a;
		double d1 = -2.0 * Ksq + 2.0 * a2_a;
		double d2 = Ksq - a1_a * K + a2_a;
		double n0 = BW * K;
		double n1 = 0.0;
		double n2 = -BW * K;
		bqsec[k].b0 = n0 / d0;
		bqsec[k].b1 = n1 / d0;
		bqsec[k].b2 = n2 / d0;
		bqsec[k].a1 = d1 / d0;
		bqsec[k].a2 = d2 / d0;
	}
	for (int k = 0; k < 2; k++)
	{
		bqsec[k].x_z1 = 0.0;
		bqsec[k].x_z2 = 0.0;
		bqsec[k].y_z1 = 0.0;
		bqsec[k].y_z2 = 0.0;
	}

	return 1;
}

static void init_nopwr(double rate, int size, double* in, nopwr* npwr)
{
	npwr->rate = rate;
	npwr->size = size;
	npwr->in = in;
	npwr->buff = (double*)malloc0(npwr->size * sizeof(double));
	npwr->ok = calc_bqs(npwr->rate, 58000.0, 75000.0, npwr->bqsec);
	npwr->alpha_attack  = exp(-1.0 / (rate * 0.050));
	npwr->alpha_release = exp(-1.0 / (rate * 0.500));
	npwr->pwr = 0.0;
}

static void bqsecRun(BQS a, int size, double* buff)
{
	double x = 0.0, y = 0.0;
	for (int i = 0; i < size; i++)
	{
		x = buff[i];
		y =   a->b0 * x
			+ a->b1 * a->x_z1
			+ a->b2 * a->x_z2
			- a->a1 * a->y_z1
			- a->a2 * a->y_z2;
		a->x_z2 = a->x_z1;
		a->x_z1 = x;
		a->y_z2 = a->y_z1;
		a->y_z1 = y;
		buff[i] = y;
	}
}

static double nopwrRun(NOPWR a)
{
	memcpy(a->buff, a->in, a->size * sizeof(double));
	for (int i = 0; i < 2; i++)
	{
		bqsecRun(&(a->bqsec[i]), a->size, a->buff);
	}
	for (int i = 0; i < a->size; i++)
	{
		double new_sample = a->buff[i] * a->buff[i];
		double alpha = (new_sample > a->pwr) ? a->alpha_attack : a->alpha_release;
		a->pwr = alpha * a->pwr + (1.0 - alpha) * new_sample;
	}
	return a->pwr;
}

typedef struct _wbsql
{
	double* in;
	double rate;
	int size;
	nopwr npwr;
	double mag19;			
	double pwrNoise;
	double pilot_true_thresh;
	double pilot_good_thresh;
	double noise_high_thresh;
	double noise_low_thresh;
	double slew;
	double gain_min;
	double gain;
	int sqstate;
	int method;				// 0: MPX noise; 1: IQ CNR
	double cnr_open;		// opening threshold (dB)
	double cnr_hyst;		// hysteresis (dB)
	double cnr_lo;			// reading limits (dB)
	double cnr_hi;
	double cnr_bw_db;		// noise bandwidth correction (dB)
	int cnr_nblk;			// samples per block (0.5 ms)
	int cnr_count;			// samples in the current block so far
	double cnr_m2;			// block sum of |x|^2
	double cnr_m4;			// block sum of |x|^4
	double cnr_a_mean;		// per block:  the reading's average (30 ms)
	double cnr_a_up;		// squelch copy's rise (20 ms)
	double cnr_a_dn;		// squelch copy's fall (100 ms)
	double cnr_db;			// signal quality reading (dB)
	double cnr_sq;			// the squelch's copy
} wbsql, *WBSQL;

static void cnr_wbsquelch(WBSQL s, const double* iq)
{
	for (int i = 0; i < s->size; i++)
	{
		double p = iq[2 * i + 0] * iq[2 * i + 0] + iq[2 * i + 1] * iq[2 * i + 1];
		s->cnr_m2 += p;
		s->cnr_m4 += p * p;
		if (++s->cnr_count == s->cnr_nblk)
		{
			double m2 = s->cnr_m2 / s->cnr_nblk;
			double m4 = s->cnr_m4 / s->cnr_nblk;
			double s2 = 2.0 * m2 * m2 - m4;
			double sig = (s2 > 0.0) ? sqrt(s2) : 0.0;
			double nse = m2 - sig;
			double db, alpha;
			if (sig <= 0.0)       db = s->cnr_lo;
			else if (nse <= 0.0)  db = s->cnr_hi;
			else                  db = 10.0 * log10(sig / nse) + s->cnr_bw_db;
			if (!(db >= s->cnr_lo)) db = s->cnr_lo;
			if (db > s->cnr_hi)     db = s->cnr_hi;
			s->cnr_db = s->cnr_a_mean * s->cnr_db + (1.0 - s->cnr_a_mean) * db;
			alpha = (db > s->cnr_sq) ? s->cnr_a_up : s->cnr_a_dn;
			s->cnr_sq = alpha * s->cnr_sq + (1.0 - alpha) * db;
			s->cnr_m2 = 0.0;
			s->cnr_m4 = 0.0;
			s->cnr_count = 0;
		}
	}
}

static WBSQL create_wbsquelch(double* in, double rate, int size, int method, double cnr_open, double enbw)
{
	WBSQL s = (WBSQL)malloc0(sizeof(wbsql));
	s->in = in;
	s->rate = rate;
	s->size = size;
	init_nopwr(s->rate, s->size, s->in, &s->npwr);
	s->mag19 = 0.0;
	s->pwrNoise = 0.0;
	s->pilot_true_thresh = 0.03;
	s->pilot_good_thresh = 0.06;
	s->noise_high_thresh = 0.50;
	s->noise_low_thresh  = 0.15;
	s->slew = (double)s->size / (0.05 * s->rate);
	s->gain_min = 0.050;
	s->gain = s->gain_min;
	s->sqstate = 0;
	s->method = method;
	s->cnr_open = cnr_open;
	s->cnr_hyst = 3.0;
	s->cnr_lo = -10.0;
	s->cnr_hi = +50.0;
	s->cnr_bw_db = 10.0 * log10(enbw / 200000.0);
	s->cnr_nblk = (int)(0.0005 * s->rate + 0.5);
	if (s->cnr_nblk < 16) s->cnr_nblk = 16;
	s->cnr_count = 0;
	s->cnr_m2 = 0.0;
	s->cnr_m4 = 0.0;
	s->cnr_a_mean = exp(-(double)s->cnr_nblk / (0.030 * s->rate));
	s->cnr_a_up   = exp(-(double)s->cnr_nblk / (0.020 * s->rate));
	s->cnr_a_dn   = exp(-(double)s->cnr_nblk / (0.100 * s->rate));
	s->cnr_db = s->cnr_lo;
	s->cnr_sq = s->cnr_lo;
	return s;
}

static void xwbsquelch(WBSQL s, double mag19, const double* iq, double* gain)
{
	s->mag19 = mag19;
	cnr_wbsquelch(s, iq);
	s->pwrNoise = s->npwr.ok ? nopwrRun(&(s->npwr)) : 0.0;
	int noise_high = !s->npwr.ok || (s->pwrNoise > s->noise_high_thresh);
	int noise_low  =  s->npwr.ok && (s->pwrNoise < s->noise_low_thresh);
	int pilot_present = (s->mag19 > s->pilot_true_thresh);
	int pilot_good    = (s->mag19 > s->pilot_good_thresh);
	double gain_target = 0.0;
	if (s->method == 1)
	{
		if (s->sqstate == 0)
		{
			if (s->cnr_sq >= s->cnr_open) s->sqstate = 1;
		}
		else if (s->cnr_sq < s->cnr_open - s->cnr_hyst)
		{
			s->sqstate = 0;
		}
	}
	else
	{
		switch (s->sqstate)
		{
		case 0:
			if (noise_low && (pilot_good || !pilot_present))
			{
				s->sqstate = 1;
			}
			break;
		case 1:
			if (noise_high || (pilot_present && !pilot_good))
			{
				s->sqstate = 0;
			}
			break;
		default:
			break;
		}
	}
	if (s->sqstate) gain_target = 1.0;
	else            gain_target = s->gain_min;
	if (s->gain < gain_target)
		s->gain = fmin(s->gain + s->slew, gain_target);
	else if (s->gain > gain_target)
		s->gain = fmax(s->gain - s->slew, gain_target);
	*gain = s->gain;
}

static void destroy_wbsquelch(WBSQL s)
{
	_aligned_free(s->npwr.buff);
	_aligned_free(s);
}

typedef struct _sdelay
{
	uint32_t size;
	uint32_t inpos;
	uint32_t outpos;
	uint32_t samp_delay;
	double* in;
	double* out;
	double* buff;
	uint32_t bsize;
}sdelay, * SDELAY;

static void calc_delay(SDELAY a)
{
	a->outpos = 0;
	a->inpos = a->outpos + a->samp_delay;
	a->buff = (double*)malloc0(a->size * sizeof(complex));
}

static SDELAY create_sdelay(uint32_t dl_size, uint32_t s_delay, uint32_t buff_size, double* in, double* out)
{
	SDELAY a = (SDELAY)malloc0(sizeof(sdelay));
	a->samp_delay = s_delay;
	a->size = dl_size;
	a->bsize = buff_size;
	a->in = in;
	a->out = out;
	calc_delay(a);
	return a;
}

static void decalc_delay(SDELAY a)
{
	_aligned_free(a->buff);
}

static void destroy_sdelay(SDELAY a)
{
	decalc_delay(a);
	_aligned_free(a);
}

static void xsdelay(SDELAY a)
{
	for (uint32_t i = 0; i < a->bsize; i++)
	{
		a->buff[2 * a->inpos + 0] = a->in[2 * i + 0];
		a->buff[2 * a->inpos + 1] = a->in[2 * i + 1];
		a->out[2 * i + 0] = a->buff[2 * a->outpos + 0];
		a->out[2 * i + 1] = a->buff[2 * a->outpos + 1];
		if (++(a->inpos) >= a->size) a->inpos = 0;
		if (++(a->outpos) >= a->size) a->outpos = 0;
	}
}

static void flush_sdelay(SDELAY a)
{
	memset(a->buff, 0, a->size * sizeof(complex));
	a->outpos = 0;
	a->inpos = a->outpos + a->samp_delay;
}


// AetherSDR patch 19: adjacent phase differences average instantaneous frequency
// over one sample, giving sinc(omega/2) droop across the whole multiplex. This
// linear-phase FIR approximates the reciprocal through 53 kHz at 192 kHz with
// <0.005 dB residual error. Reproducible polynomial: sum(k=0..6)
// C(2k,k)/(4^k*(2k+1))*s^k, s=(2-z-z^-1)/4. Unity DC; six samples common delay;
// maximum gain <1.357. It is off for existing owners and enabled only by the
// opt-in RX recipe. While it runs, xwbfm() removes calc_wbfm()'s scalar 38 kHz
// L-R compensation (magComp_fil23_53), which it replaces.
static double compensate_discriminator(WBFM a, double value)
{
	static const double coefficients[13] = {
		 0.0000042365147517277646, -0.000072685988632949079,
		 0.00061676756022230263,  -0.0035621651746758562,
		 0.016914605226325121,    -0.085469246778679744,
		 1.1431369772813784,
		-0.085469246778679744,     0.016914605226325121,
		-0.0035621651746758562,    0.00061676756022230263,
		-0.000072685988632949079,  0.0000042365147517277646
	};
	a->disc_history[a->disc_history_index] = value;
	double result = 0.0;
	int index = a->disc_history_index;
	for (int tap = 0; tap < 13; ++tap) {
		result += coefficients[tap] * a->disc_history[index];
		if (--index < 0) index = 12;
	}
	if (++a->disc_history_index == 13) a->disc_history_index = 0;
	return result;
}

static void discriminator (WBFM a)
{
	double Inew = 0.0;
	double Qnew = 0.0;
	double Iold = 0.0;
	double Qold = 0.0;
	double phase_diff = 0.0;
	double out_val = 0.0;
	double* in = a->run_filin ? a->filin_out : a->in;
	for (int i = 0; i < a->size; i++)
	{
		Inew = in[2 * i + 0];
		Qnew = in[2 * i + 1];
		Iold = a->discSave_I;
		Qold = a->discSave_Q;
		phase_diff = atan2(Iold * Qnew - Inew * Qold, Inew * Iold + Qnew * Qold);
		out_val = a->disc_gain_comp * phase_diff;
		if (a->disc_compensate) out_val = compensate_discriminator(a, out_val);
		a->discSave_I = Inew;
		a->discSave_Q = Qnew;
		a->disc_out[2 * i + 0] = 2.0 * out_val;
		a->disc_out[2 * i + 1] = 0.0;
	}
}

static void dc_block(int size, double R, double* buff, double* xsave, double* ysave)
{
	double x   = 0.0;
	double xm1 = 0.0;
	double y   = 0.0;
	double ym1 = 0.0;
	for (int i = 0; i < size; i++)
	{
		x = buff[i];
		xm1 = *xsave;
		ym1 = *ysave;
		y = x - xm1 + R * ym1;
		*xsave = x;
		*ysave = y;
		buff[i] = y;
	}
}

static void dsb_demod (int size, double* inPilot, double* inDSB, double* outLmR)
{
	double square[2] = { 0.0 };
	double temp = 0;
	for (int i = 0; i < 2 * size; i += 2)
	{
		square[0] = inPilot[i + 0] * inPilot[i + 0] - inPilot[i + 1] * inPilot[i + 1];
		square[1] = 2.0 * inPilot[i + 0] * inPilot[i + 1];
		temp = square[0];
		square[0] = +square[1];
		square[1] = +temp;
		outLmR[i + 0] = square[0] * inDSB[i + 0] - square[1] * inDSB[i + 1];
		outLmR[i + 1] = square[0] * inDSB[i + 1] + square[1] * inDSB[i + 0];
	}
}

static void mx(int size, int stereo, double* LpR_in, double* LmR_in, double* L, double* R, double sqgain)
{
	if(stereo)
		for (int i = 0; i < size; i++)
		{
			L[i] = sqgain * (LpR_in[2 * i + 0] + LmR_in[2 * i + 0]);
			R[i] = sqgain * (LpR_in[2 * i + 0] - LmR_in[2 * i + 0]);
		}
	else
		for (int i = 0; i < size; i++)
		{
			L[i] = sqgain * LpR_in[2 * i + 0];
			R[i] = sqgain * LpR_in[2 * i + 0];
		}
}

static void combine (int size, double* L, double* R, double* out)
{
	for (int i = 0; i < size; i++)
	{
		out[2 * i + 0] = L[i];
		out[2 * i + 1] = R[i];
	}
}

static int calc_nc (int nc192, double rate, int size)
{
	int nc = 1;
	double target = (double)nc192 * (rate / 192000.0);
	while (nc < target) nc <<= 1;
	return (nc > size) ? nc : size;
}

static void calc_wbfm (WBFM a)
{
	double* impulse = NULL;

	a->run_filin = (a->rate >= 384000.0);
	a->flow_filin = -128000.0;
	a->fhigh_filin = +128000.0;
	a->nc_filin = calc_nc(1024, a->rate, a->size);
	a->filin_out = (double*)malloc0(2 * a->size * sizeof(complex));
	a->pfilin = NULL;
	if (a->run_filin)
	{
		impulse = fir_bandpass(a->nc_filin, a->flow_filin, a->fhigh_filin, a->rate, 0, 1, 1.0 / (2.0 * a->size));
		a->pfilin = create_fircore(a->size, a->in, a->filin_out, a->nc_filin, 0, 4, impulse);
		_aligned_free(impulse);
	}

	a->disc_out  = (double*)malloc0(    a->size * sizeof(complex));
	a->fil19_out = (double*)malloc0(2 * a->size * sizeof(complex));
	a->fil53_out = (double*)malloc0(2 * a->size * sizeof(complex));
	a->LmR       = (double*)malloc0(    a->size * sizeof(complex));
	a->LpR       = (double*)malloc0(2 * a->size * sizeof(complex));
	a->L         = (double*)malloc0(    a->size * sizeof(double));
	a->R         = (double*)malloc0(    a->size * sizeof(double));

	a->discSave_I = 0.0;
	a->discSave_Q = 0.0;
	memset(a->disc_history, 0, sizeof(a->disc_history));
	a->disc_history_index = 0;
	a->dcb_fc = 15.0;
	a->dcb_R  = exp(-TWOPI * a->dcb_fc / a->rate);
	a->dcbSave_x[0] = a->dcbSave_x[1] = 0.0;
	a->dcbSave_y[0] = a->dcbSave_y[1] = 0.0;
	a->disc_gain_comp = a->rate / (TWOPI * 75000.0);

	a->flow_fil0_15 = 0.0;
	a->fhigh_fil0_15 = 15200.0;
	a->nc_fil0_15 = calc_nc(4096, a->rate, a->size);
	impulse = fir_bandpass(a->nc_fil0_15, a->flow_fil0_15, a->fhigh_fil0_15, a->rate, 0, 1, 1.0 / (2.0 * a->size));
	a->pfil0_15 = create_fircore(a->size, a->disc_out, a->LpR, a->nc_fil0_15, 0, 4, impulse);
	_aligned_free(impulse);

	a->flow_fil19 = 18975.0;
	a->fhigh_fil19 = 19025.0;
	a->nc_fil19 = calc_nc(8192, a->rate, a->size);
	a->magComp_fil19 = 1.495;
	impulse = fir_bandpass(a->nc_fil19, a->flow_fil19, a->fhigh_fil19, a->rate, 0, 1, a->magComp_fil19 / (2.0 * a->size));
	a->pfil19 = create_fircore(a->size, a->disc_out, a->fil19_out, a->nc_fil19, 0, 4, impulse);
	_aligned_free(impulse);

	a->flow_fil23_53 = 22800.0;
	a->fhigh_fil23_53 = 53200.0;
	a->nc_fil23_53 = calc_nc(4096, a->rate, a->size);
	{
		double x = PI * 38000.0 / a->rate;
		a->magComp_fil23_53 = x / sin(x);
	}
	impulse = fir_bandpass(a->nc_fil23_53, a->flow_fil23_53, a->fhigh_fil23_53, a->rate, 0, 1, a->magComp_fil23_53 / (2.0 * a->size));
	a->pfil23_53 = create_fircore(a->size, a->disc_out, a->fil53_out, a->nc_fil23_53, 0, 4, impulse);
	_aligned_free(impulse);

	a->dmphL = create_dmph(a->dmph, a->rate, a->dmph_type, a->size, a->L, a->L);
	a->dmphR = create_dmph(a->dmph, a->rate, a->dmph_type, a->size, a->R, a->R);

	a->tau_attack = 0.001;
	a->n_tau = 4.0;
	a->targ_mult = 0.9999;
	a->out_targ = 1.0 / (a->targ_mult * (1.0 - exp(-a->n_tau)));
	a->agc_delay = (int)ceil(a->rate * a->n_tau * a->tau_attack);
	a->pAGC_Pilot = create_wcpagc(
		1,											// run - always ON
		5,											// mode
		1,											// 0 for max(I,Q), 1 for envelope
		a->fil19_out,								// input buff pointer
		a->fil19_out,								// output buff pointer
		a->size,									// io_buffsize
		(int)a->rate,								// sample rate
		a->tau_attack,								// tau_attack
		2.000,										// tau_decay
		(int)a->n_tau,								// n_tau
		1000.0,										// max_gain (sets threshold, initial value)
		1.0,										// var_gain / slope
		1.0,										// fixed_gain
		1.0,										// max_input
		a->out_targ,								// out_targ
		0.250,										// tau_fast_backaverage
		0.004,										// tau_fast_decay
		4.0,										// pop_ratio
		0,											// hang_enable
		0.500,										// tau_hang_backmult
		0.500,										// hangtime
		2.000,										// hang_thresh
		0.100);										// tau_hang_decay

	a->pIndy = create_indy(a->size, a->rate, a->fil19_out);

	a->psql = create_wbsquelch(a->disc_out, a->rate, a->size, a->sq_method, a->sq_open,
		a->run_filin ? (a->fhigh_filin - a->flow_filin) : a->rate);

	int delsamps15 = a->agc_delay + (a->nc_fil19 - a->nc_fil0_15) / 2;
	int delsize15 = delsamps15 + a->size;
	int delsamps53 = a->agc_delay + (a->nc_fil19 - a->nc_fil23_53) / 2;
	int delsize53 = delsamps53 + a->size;
	a->del15 = create_sdelay(delsize15, delsamps15, a->size, a->LpR, a->LpR);
	a->del53 = create_sdelay(delsize53, delsamps53, a->size, a->fil53_out, a->fil53_out);
}

static void decalc_wbfm (WBFM a)
{
	destroy_sdelay(a->del53);
	destroy_sdelay(a->del15);
	destroy_wbsquelch(a->psql);
	destroy_indy(a->pIndy);
	destroy_wcpagc(a->pAGC_Pilot);
	destroy_dmph(a->dmphL);
	destroy_dmph(a->dmphR);
	destroy_fircore(a->pfil23_53);
	destroy_fircore(a->pfil19);
	destroy_fircore(a->pfil0_15);
	_aligned_free(a->R);
	_aligned_free(a->L);
	_aligned_free(a->LpR);
	_aligned_free(a->LmR);
	_aligned_free(a->fil53_out);
	_aligned_free(a->fil19_out);
	_aligned_free(a->disc_out);
	if (a->pfilin) destroy_fircore(a->pfilin);
	_aligned_free(a->filin_out);
}

// AetherSDR patch 21: counters measure decoder work, independent of GUI
// sampling and audio-ring latency. Publishing all words atomically avoids a C
// data race during retry.
static uint32_t reception_ms(uint64_t samples, double rate)
{
	double value = 1000.0 * (double)samples / rate;
	return value >= INT_MAX ? INT_MAX : (uint32_t)value;
}

static void publish_reception(WBFM a, int valid)
{
	uint32_t words[17] = {0};
	double values[3] = {a->mag19, a->pIndy->low_thresh, a->pIndy->high_thresh};
	words[0] = valid;
	words[1] = a->stereo;
	words[2] = reception_ms(a->lockedSamples, a->rate);
	words[3] = a->lockLossCount;
	words[4] = a->reacquisitionCount;
	words[5] = reception_ms(a->receptionSamples, a->rate);
	words[6] = min(5000U, reception_ms(a->stableSamples, a->rate));
	words[7] = a->pIndy->consecutive_high_frames;
	words[8] = a->pIndy->consecutive_low_frames;
	words[9] = a->pIndy->on_delay_frames;
	words[10] = a->pIndy->off_delay_frames;
	memcpy(&words[11], values, sizeof(values));
	// Stay within signed 32-bit long on Windows; wrap only the sequence.
	long sequence = InterlockedAnd(&a->receptionPublished[0], ~0L);
	long next = (long)(((unsigned long)sequence + 2UL) & 0x7ffffffeUL);
	InterlockedExchange(&a->receptionPublished[0], sequence + 1);
	for (int i = 0; i < 17; ++i) {
		InterlockedExchange(&a->receptionPublished[i + 1], (long)words[i]);
	}
	InterlockedExchange(&a->receptionPublished[0], next);
}

static void reset_reception(WBFM a)
{
	a->stereo = 0; a->mag19 = 0.0;
	InterlockedExchange(&a->stereoPublished, 0);
	a->receptionSamples = a->lockedSamples = a->stableSamples = 0;
	a->lockLossCount = a->reacquisitionCount = 0;
	a->receptionPreviousStereo = a->receptionHadPilot = 0;
	publish_reception(a, 0);
}

static void observe_reception(WBFM a)
{
	// Saturation in samples prevents all long-session arithmetic overflow.
	const uint64_t maximum = (uint64_t)INT_MAX * (uint64_t)a->rate / 1000;
	a->receptionSamples = min(maximum, a->receptionSamples + (uint64_t)a->size);
	if (a->stereo != a->receptionPreviousStereo) {
		a->stableSamples = 0;
		a->lockedSamples = 0;
		if (a->stereo) {
			if (a->receptionHadPilot && a->reacquisitionCount < INT_MAX) { ++a->reacquisitionCount; }
			a->receptionHadPilot = 1;
		} else if (a->lockLossCount < INT_MAX) { ++a->lockLossCount; }
	} else {
		a->stableSamples = min(maximum, a->stableSamples + (uint64_t)a->size);
	}
	if (a->stereo && a->receptionPreviousStereo) {
		a->lockedSamples = min(maximum, a->lockedSamples + (uint64_t)a->size);
	} else { a->lockedSamples = 0; }
	a->receptionPreviousStereo = a->stereo;
	publish_reception(a, 1);
}

WBFM create_wbfm (int run, int size, double* in, double* out, double rate)
{
	WBFM a = (WBFM)malloc0(sizeof(wbfm));
	a->run = run;
	a->size = size;
	a->in = in;
	a->out = out;
	a->rate = rate;
	a->stereo = 0;
	a->sqgain = 0.0;
	a->dmph = 1;
	a->dmph_type = 0;
	a->sq_method = 1;
	a->sq_open = 8.0;
	calc_wbfm(a);
	reset_reception(a);
	return a;
}

void destroy_wbfm(WBFM a)
{
	decalc_wbfm(a);
	_aligned_free(a);
}

void flush_wbfm(WBFM a)
{
	if (a->pfilin) flush_fircore(a->pfilin);
	memset(a->filin_out, 0, 2 * a->size * sizeof(complex));
	memset(a->disc_out,  0,     a->size * sizeof(complex));
	memset(a->fil19_out, 0, 2 * a->size * sizeof(complex));
	memset(a->fil53_out, 0, 2 * a->size * sizeof(complex));
	memset(a->LmR,       0,     a->size * sizeof(complex));
	memset(a->LpR,       0, 2 * a->size * sizeof(complex));
	memset(a->L,         0,     a->size * sizeof(double));
	memset(a->R,         0,     a->size * sizeof(double));
	flush_dmph(a->dmphL);
	flush_dmph(a->dmphR);
	flush_sdelay(a->del15);
	flush_sdelay(a->del53);
	a->discSave_I = 0.0;
	a->discSave_Q = 0.0;
	a->dcbSave_x[0] = a->dcbSave_x[1] = 0.0;
	a->dcbSave_y[0] = a->dcbSave_y[1] = 0.0;
	flush_fircore(a->pfil0_15);
	flush_fircore(a->pfil19);
	flush_fircore(a->pfil23_53);
	flush_wcpagc(a->pAGC_Pilot);
	flush_indy(a->pIndy);
	// AetherSDR patch 19: a completed flush must not report the previous
	// station: no discriminator-correction history, no pilot observation, and
	// both squelch methods' histories back to a closed gate.
	memset(a->disc_history, 0, sizeof(a->disc_history));
	a->disc_history_index = 0;
	a->sqgain = a->psql->gain_min;
	a->psql->gain = a->psql->gain_min;
	a->psql->sqstate = 0;
	a->psql->npwr.pwr = 0.0;
	for (int section = 0; section < 2; ++section) {
		a->psql->npwr.bqsec[section].x_z1 = 0.0;
		a->psql->npwr.bqsec[section].x_z2 = 0.0;
		a->psql->npwr.bqsec[section].y_z1 = 0.0;
		a->psql->npwr.bqsec[section].y_z2 = 0.0;
	}
	a->psql->cnr_count = 0;
	a->psql->cnr_m2 = 0.0;
	a->psql->cnr_m4 = 0.0;
	a->psql->cnr_db = a->psql->cnr_lo;
	a->psql->cnr_sq = a->psql->cnr_lo;
	reset_reception(a);
}

void xwbfm(WBFM a)
{
	if (a->run)
	{
		if (a->run_filin) xfircore(a->pfilin);
		discriminator(a);
		xfircore(a->pfil0_15);
		xfircore(a->pfil19);
		xfircore(a->pfil23_53);
		xindy(a->pIndy, &a->stereo, &a->mag19);
		xwbsquelch(a->psql, a->mag19, a->run_filin ? a->filin_out : a->in, &a->sqgain);
		xwcpagc(a->pAGC_Pilot);
		xsdelay(a->del15);
		xsdelay(a->del53);
		dsb_demod(a->size, a->fil19_out, a->fil53_out, a->LmR);
		if (a->disc_compensate)
		{
			// AetherSDR patch 19: the discriminator FIR already restores L-R;
			// undo the scalar 38 kHz compensation designed into pfil23_53.
			const double undo = 1.0 / a->magComp_fil23_53;
			for (int i = 0; i < 2 * a->size; i++) a->LmR[i] *= undo;
		}
		mx(a->size, a->stereo && !a->force_mono, a->LpR, a->LmR, a->L, a->R, a->sqgain);
		dc_block(a->size, a->dcb_R, a->L, &a->dcbSave_x[0], &a->dcbSave_y[0]);
		dc_block(a->size, a->dcb_R, a->R, &a->dcbSave_x[1], &a->dcbSave_y[1]);
		xdmph(a->dmphL);
		xdmph(a->dmphR);
		combine(a->size, a->L, a->R, a->out);
		InterlockedExchange(&a->stereoPublished, a->stereo);
		observe_reception(a);
	}
	else if (a->in != a->out)
		memcpy(a->out, a->in, a->size * sizeof(complex));
}

void setBuffers_wbfm(WBFM a, double* in, double* out)
{
	a->in = in;
	a->out = out;
	if (a->pfilin) setBuffers_fircore(a->pfilin, a->in, a->filin_out);
}

void setSamplerate_wbfm(WBFM a, int rate)
{
	decalc_wbfm(a);
	a->rate = rate;
	calc_wbfm(a);
	reset_reception(a);
}

void setSize_wbfm(WBFM a, int size)
{
	decalc_wbfm(a);
	a->size = size;
	calc_wbfm(a);
	reset_reception(a);
}

void setRun_wbfm (WBFM a, int run)
{
	a->run = run;
}



PORT
void SetRXAWBFMDiscriminatorCompensation(int channel, int enabled)
{
	// AetherSDR patch 19: opt-in; the FIR is designed for the 192 kHz decoder.
	if (!unit_open (channel, 0)) return;
	WBFM a = rxa[channel].wbfm.p;
	EnterCriticalSection(&ch[channel].csDSP);
	a->disc_compensate = enabled && a->rate == 192000.0;
	memset(a->disc_history, 0, sizeof(a->disc_history));
	a->disc_history_index = 0;
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
void SetRXAWBFMForceMono(int channel, int forceMono)
{
	// AetherSDR patch 21: the L+R-only matrix branch; pilot detection and
	// squelch keep running.
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection(&ch[channel].csDSP);
	rxa[channel].wbfm.p->force_mono = forceMono != 0;
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
int GetRXAWBFMReception(int channel, AetherWdspWbfmObservation* observation)
{
	// AetherSDR patch 21: lock-free, at most four attempts; returns 0 on a
	// collision or a closed channel.
	if (!observation) { return 0; }
	if (!unit_open (channel, 0)) { return 0; }
	WBFM a = rxa[channel].wbfm.p;
	for (int attempt = 0; attempt < 4; ++attempt) {
		long sequence = InterlockedAnd(&a->receptionPublished[0], ~0L);
		if (sequence & 1) { continue; }
		uint32_t words[17];
		for (int i = 0; i < 17; ++i) {
			words[i] = (uint32_t)InterlockedAnd(&a->receptionPublished[i + 1], ~0L);
		}
		if (sequence != InterlockedAnd(&a->receptionPublished[0], ~0L)) { continue; }
		AetherWdspWbfmObservation result = {0};
		result.observationSequence = (uint32_t)sequence;
		result.valid = words[0]; result.pilotLocked = words[1];
		result.lockDurationMs = words[2]; result.lockLossCount = words[3];
		result.reacquisitionCount = words[4]; result.observationDurationMs = words[5];
		result.stableDurationMs = words[6]; result.consecutiveHighBlocks = words[7];
		result.consecutiveLowBlocks = words[8]; result.engageBlocks = words[9];
		result.releaseBlocks = words[10];
		double values[3]; memcpy(values, &words[11], sizeof(values));
		result.pilotMagnitude = values[0]; result.pilotReleaseThreshold = values[1];
		result.pilotEngageThreshold = values[2];
		*observation = result;
		return 1;
	}
	return 0;
}

PORT
void SetRXAWBFMdmph(int channel, int dmph_run, int dmph_continent)
{
	if (!unit_open (channel, 0)) return;
	WBFM a = rxa[channel].wbfm.p;
	if ((a->dmph != dmph_run) || (a->dmph_type != dmph_continent))
	{
		EnterCriticalSection(&ch[channel].csDSP);
		a->dmph = dmph_run;
		a->dmph_type = dmph_continent;
		setValues_dmph(a->dmphL, a->dmph, a->dmph_type);
		setValues_dmph(a->dmphR, a->dmph, a->dmph_type);
		LeaveCriticalSection(&ch[channel].csDSP);
	}
}

PORT
void SetRXAWBFMSQMethod(int channel, int method)
{
	if (!unit_open (channel, 0)) return;
	if (method != 0 && method != 1) return;
	WBFM a = rxa[channel].wbfm.p;
	EnterCriticalSection(&ch[channel].csDSP);
	a->sq_method = method;
	a->psql->method = method;
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
void SetRXAWBFMSQThreshold(int channel, double threshold)
{
	if (!unit_open (channel, 0)) return;
	if (!isfinite (threshold)) return;
	if (threshold < -10.0) threshold = -10.0;
	if (threshold > +50.0) threshold = +50.0;
	WBFM a = rxa[channel].wbfm.p;
	EnterCriticalSection(&ch[channel].csDSP);
	a->sq_open = threshold;
	a->psql->cnr_open = threshold;
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
double GetRXAWBFMSignalQuality(int channel)
{
	if (!unit_open (channel, 0)) return -10.0;
	WBFM a = rxa[channel].wbfm.p;
	double q;
	EnterCriticalSection(&ch[channel].csDSP);
	q = a->psql->cnr_db;
	LeaveCriticalSection(&ch[channel].csDSP);
	return q;
}

PORT
int GetRXAWBFMStereoIndicator(int channel)
{
	if (!unit_open (channel, 0)) return 0;
	WBFM a = rxa[channel].wbfm.p;
	// AetherSDR patch 19: read on the acquisition path, so no csDSP. The value
	// is the last completed decoder block's. InterlockedAnd with an all-ones
	// mask is the platform's atomic load.
	return (int)InterlockedAnd(&a->stereoPublished, ~0L);
}
