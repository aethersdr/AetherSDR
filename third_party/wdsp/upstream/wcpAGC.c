/*  wcpAGC.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2011 - 2017, 2026 Warren Pratt, NR0V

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

or by paper mail at

Warren Pratt
11303 Empire Grade
Santa Cruz, CA  95060

*/

#include "comm.h"

#define TP_OVER		8
#define TP_TAPS		12

typedef struct _wcpagc
{
	int run;
	int mode;
	int pmode;
	double* in;
	double* out;
	int io_buffsize;
	double sample_rate;

	double tau_attack;
	double tau_decay;
	int n_tau;
	double max_gain;
	double var_gain;
	double fixed_gain;
	double min_volts;
	double max_input;
	double out_targ;
	double out_target;
	double inv_max_input;
	double slope_constant;

	double gain;
	double inv_out_target;

	int out_index;
	int in_index;
	int attack_buffsize;

	double* ring;
	double* abs_ring;
	int ring_buffsize;
	double ring_max;

	double attack_mult;
	double decay_mult;
	double volts;
	double save_volts;
	double out_sample[2];
	double abs_out_sample;
	int state;

	double tau_fast_backaverage;
	double fast_backmult;
	double onemfast_backmult;
	double fast_backaverage;
	double tau_fast_decay;
	double fast_decay_mult;
	double pop_ratio;

	int hang_enable;
	double hang_backaverage;
	double tau_hang_backmult;
	double hang_backmult;
	double onemhang_backmult;
	int hang_counter;
	double hangtime;
	double hang_thresh;
	double hang_level;

	double tau_hang_decay;
	double hang_decay_mult;
	int decay_type;
	int tp_run;
	int tp_index;
	double tp_h[TP_OVER - 1][TP_TAPS];
} wcpagc, *WCPAGC;

static void loadWcpAGC (WCPAGC a);

static void tp_coeffs (WCPAGC a)
{
	const double beta = 8.0, half = 0.5 * TP_TAPS;
	for (int k = 1; k < TP_OVER; k++)
	{
		double sum = 0.0;
		for (int j = 0; j < TP_TAPS; j++)
		{
			double d = (half - 1.0) + (double)k / TP_OVER - (double)j;
			double r = d / half, w = (r * r < 1.0) ? bessel_i0 (beta * sqrt (1.0 - r * r)) / bessel_i0 (beta) : 0.0;
			double s = (d == 0.0) ? 1.0 : sin (PI * d) / (PI * d);
			a->tp_h[k - 1][j] = s * w;
			sum += s * w;
		}
		for (int j = 0; j < TP_TAPS; j++)
			a->tp_h[k - 1][j] /= sum;
	}
}

static void tp_peak (WCPAGC a)
{
	int first = a->in_index - (TP_TAPS - 1);
	if (first < 0) first += a->ring_buffsize;
	double pk = 0.0;
	for (int k = 0; k < TP_OVER - 1; k++)
	{
		double I = 0.0, Q = 0.0, m;
		int n = first;
		for (int j = 0; j < TP_TAPS; j++)
		{
			I += a->tp_h[k][j] * a->ring[2 * n + 0];
			Q += a->tp_h[k][j] * a->ring[2 * n + 1];
			if (++n == a->ring_buffsize) n = 0;
		}
		if (a->pmode == 0)
			m = max (fabs (I), fabs (Q));
		else
			m = I * I + Q * Q;
		if (m > pk) pk = m;
	}
	if (a->pmode != 0) pk = sqrt (pk);
	int t = a->in_index - (TP_TAPS / 2 - 1);
	if (t < 0) t += a->ring_buffsize;
	if (pk > a->abs_ring[t]) a->abs_ring[t] = pk;
	a->tp_index = t;
}

static void calc_wcpagc (WCPAGC a)
{
	a->ring_buffsize = RB_SIZE;
	a->out_index = -1;
	a->ring_max = 0.0;
	a->volts = 0.0;
	a->save_volts = 0.0;
	a->fast_backaverage = 0.0;
	a->hang_backaverage = 0.0;
	a->hang_counter = 0;
	a->decay_type = 0;
	a->state = 0;
	a->ring = (double *)malloc0(RB_SIZE * sizeof(complex));
	a->abs_ring = (double *)malloc0(RB_SIZE * sizeof(double));
	tp_coeffs (a);
	loadWcpAGC(a);
}

static void decalc_wcpagc (WCPAGC a)
{
	_aligned_free(a->abs_ring);
	_aligned_free(a->ring);
}

WCPAGC create_wcpagc (	int run,
						int mode,
						int pmode,
						double* in,
						double* out,
						int io_buffsize,
						int sample_rate,
						double tau_attack,
						double tau_decay,
						int n_tau,
						double max_gain,
						double var_gain,
						double fixed_gain,
						double max_input,
						double out_targ,
						double tau_fast_backaverage,
						double tau_fast_decay,
						double pop_ratio,
						int hang_enable,
						double tau_hang_backmult,
						double hangtime,
						double hang_thresh,
						double tau_hang_decay
					)
{
	WCPAGC a;
	a = (WCPAGC) malloc0 (sizeof(wcpagc));
	a->run = run;
	a->mode = mode;
	a->pmode = pmode;
	a->in = in;
	a->out = out;
	a->io_buffsize = io_buffsize;
	a->sample_rate = (double)sample_rate;
	a->tau_attack = tau_attack;
	a->tau_decay = tau_decay;
	a->n_tau = n_tau;
	a->max_gain = max_gain;
	a->var_gain = var_gain;
	a->fixed_gain = fixed_gain;
	a->max_input = max_input;
	a->out_targ = out_targ;
	a->tau_fast_backaverage = tau_fast_backaverage;
	a->tau_fast_decay = tau_fast_decay;
	a->pop_ratio = pop_ratio;
	a->hang_enable = hang_enable;
	a->tau_hang_backmult = tau_hang_backmult;
	a->hangtime = hangtime;
	a->hang_thresh = hang_thresh;
	a->tau_hang_decay = tau_hang_decay;
	calc_wcpagc (a);
	return a;
}

static void loadWcpAGC (WCPAGC a)
{
	double tmp;
	int old_buffsize = a->attack_buffsize;
	a->attack_buffsize = (int)ceil(a->sample_rate * a->n_tau * a->tau_attack);
	if (a->attack_buffsize < 0) a->attack_buffsize = 0;
	if (a->attack_buffsize > a->ring_buffsize - 1) a->attack_buffsize = a->ring_buffsize - 1;
	a->in_index = a->attack_buffsize + a->out_index;
	if (a->attack_buffsize != old_buffsize)
	{
		int k, j;
		if (a->attack_buffsize > old_buffsize)
		{
			k = a->out_index + old_buffsize;
			for (j = old_buffsize; j < a->attack_buffsize; j++)
			{
				if (++k >= a->ring_buffsize) k -= a->ring_buffsize;
				if (k < 0) k += a->ring_buffsize;
				a->ring[2 * k + 0] = 0.0;
				a->ring[2 * k + 1] = 0.0;
				a->abs_ring[k] = 0.0;
			}
		}
		a->ring_max = 0.0;
		k = a->out_index;
		for (j = 0; j < a->attack_buffsize; j++)
		{
			if (++k >= a->ring_buffsize) k -= a->ring_buffsize;
			if (k < 0) k += a->ring_buffsize;
			if (a->abs_ring[k] > a->ring_max) a->ring_max = a->abs_ring[k];
		}
	}
	a->attack_mult = 1.0 - exp(-1.0 / (a->sample_rate * a->tau_attack));
	a->decay_mult = 1.0 - exp(-1.0 / (a->sample_rate * a->tau_decay));
	a->fast_decay_mult = 1.0 - exp(-1.0 / (a->sample_rate * a->tau_fast_decay));
	a->fast_backmult = 1.0 - exp(-1.0 / (a->sample_rate * a->tau_fast_backaverage));
	a->onemfast_backmult = 1.0 - a->fast_backmult;

	a->out_target = a->out_targ * (1.0 - exp(-(double)a->n_tau)) * 0.9999;
	a->min_volts = a->out_target / (a->var_gain * a->max_gain);
	a->inv_out_target = 1.0 / a->out_target;

	tmp = log10(a->out_target / (a->max_input * a->var_gain * a->max_gain));
	if (tmp == 0.0)
		tmp = 1e-16;
	a->slope_constant = (a->out_target * (1.0 - 1.0 / a->var_gain)) / tmp;

	a->inv_max_input = 1.0 / a->max_input;

	tmp = pow (10.0, (a->hang_thresh - 1.0) / 0.125);
	a->hang_level = (a->max_input * tmp + (a->out_target / 
		(a->var_gain * a->max_gain)) * (1.0 - tmp)) * 0.637;

	a->hang_backmult = 1.0 - exp(-1.0 / (a->sample_rate * a->tau_hang_backmult));
	a->onemhang_backmult = 1.0 - a->hang_backmult;

	a->hang_decay_mult = 1.0 - exp(-1.0 / (a->sample_rate * a->tau_hang_decay));
}

void destroy_wcpagc (WCPAGC a)
{
	decalc_wcpagc (a);
	_aligned_free (a);
}

void flush_wcpagc (WCPAGC a)
{
	memset ((void *)a->ring, 0, sizeof(double) * RB_SIZE * 2);
	a->ring_max = 0.0;
	memset ((void *)a->abs_ring, 0, sizeof(double)* RB_SIZE);
	a->volts = 0.0;
	a->save_volts = 0.0;
	a->fast_backaverage = 0.0;
	a->hang_backaverage = 0.0;
	a->hang_counter = 0;
	a->decay_type = 0;
	a->state = 0;
}

void xwcpagc (WCPAGC a)
{
	int i, j, k;
	double mult;
	if (a->run)
	{
		for (i = 0; i < a->io_buffsize; i++)
		{
			if (++a->out_index >= a->ring_buffsize)
				a->out_index -= a->ring_buffsize;
			if (++a->in_index >= a->ring_buffsize)
				a->in_index -= a->ring_buffsize;
	
			a->out_sample[0] = a->ring[2 * a->out_index + 0];
			a->out_sample[1] = a->ring[2 * a->out_index + 1];
			a->abs_out_sample = a->abs_ring[a->out_index];
			a->ring[2 * a->in_index + 0] = a->in[2 * i + 0];
			a->ring[2 * a->in_index + 1] = a->in[2 * i + 1];
			if (a->pmode == 0)
				a->abs_ring[a->in_index] = max(fabs(a->ring[2 * a->in_index + 0]), fabs(a->ring[2 * a->in_index + 1]));
			else
				a->abs_ring[a->in_index] = sqrt(a->ring[2 * a->in_index + 0] * a->ring[2 * a->in_index + 0] + a->ring[2 * a->in_index + 1] * a->ring[2 * a->in_index + 1]);
			if (a->tp_run && a->attack_buffsize > TP_TAPS)
				tp_peak (a);

			a->fast_backaverage = a->fast_backmult * a->abs_out_sample + a->onemfast_backmult * a->fast_backaverage;
			a->hang_backaverage = a->hang_backmult * a->abs_out_sample + a->onemhang_backmult * a->hang_backaverage;

			if ((a->abs_out_sample >= a->ring_max) && (a->abs_out_sample > 0.0))
			{
				a->ring_max = 0.0;
				k = a->out_index;
				for (j = 0; j < a->attack_buffsize; j++)
				{
					if (++k == a->ring_buffsize)
						k = 0;
					if (a->abs_ring[k] > a->ring_max)
						a->ring_max = a->abs_ring[k];
				}
			}
			if (a->abs_ring[a->in_index] > a->ring_max)
				a->ring_max = a->abs_ring[a->in_index];
			if (a->tp_run && a->attack_buffsize > TP_TAPS && a->abs_ring[a->tp_index] > a->ring_max)
				a->ring_max = a->abs_ring[a->tp_index];

			if (a->hang_counter > 0)
				--a->hang_counter;

			switch (a->state)
			{
			case 0:
				{
					if (a->ring_max >= a->volts)
					{
						a->volts += (a->ring_max - a->volts) * a->attack_mult;
					}
					else
					{
						if (a->volts > a->pop_ratio * a->fast_backaverage)
						{
							a->state = 1;
							a->volts += (a->ring_max - a->volts) * a->fast_decay_mult;
						}
						else
						{
							if (a->hang_enable && (a->hangtime > 0.0) && (a->hang_backaverage > a->hang_level))
							{
								a->state = 2;
								a->hang_counter = (int)(a->hangtime * a->sample_rate);
								a->decay_type = 1;
							}
							else
							{
								a->state = 3;
								a->volts += (a->ring_max - a->volts) * a->decay_mult;
								a->decay_type = 0;
							}
						}
					}
					break;
				}
			case 1:
				{
					if (a->ring_max >= a->volts)
					{
						a->state = 0;
						a->volts += (a->ring_max - a->volts) * a->attack_mult;
					}
					else
					{
						if (a->volts > a->save_volts)
						{
							a->volts += (a->ring_max - a->volts) * a->fast_decay_mult;
						}
						else
						{
							if (a->hang_counter > 0)
							{
								a->state = 2;
							}
							else
							{
								if (a->decay_type == 0)
								{
									a->state = 3;
									a->volts += (a->ring_max - a->volts) * a->decay_mult;
								}
								else
								{
									a->state = 4;
									a->volts += (a->ring_max - a->volts) * a->hang_decay_mult;
								}
							}
						}
					}
					break;
				}
			case 2:
				{
					if (a->ring_max >= a->volts)
					{
						a->state = 0;
						a->save_volts = a->volts;
						a->volts += (a->ring_max - a->volts) * a->attack_mult;
					}
					else
					{
						if (a->hang_counter == 0)
						{
							a->state = 4;
							a->volts += (a->ring_max - a->volts) * a->hang_decay_mult;
						}
					}
					break;
				}
			case 3:
				{
					if (a->ring_max >= a->volts)
					{
						a->state = 0;
						a->save_volts = a->volts;
						a->volts += (a->ring_max - a->volts) * a->attack_mult;
					}
					else
					{
						a->volts += (a->ring_max - a->volts) * a->decay_mult;
					}
					break;
				}
			case 4:
				{
					if (a->ring_max >= a->volts)
					{
						a->state = 0;
						a->save_volts = a->volts;
						a->volts += (a->ring_max - a->volts) * a->attack_mult;
					}
					else
					{
						a->volts += (a->ring_max - a->volts) * a->hang_decay_mult;
					}
					break;
				}
			default:
				{
					a->state = 0;
				}
			}

			if (a->volts < a->min_volts)
				a->volts = a->min_volts;
			if (a->mode == 0)
			{
				a->gain = 1.0 / a->fixed_gain;
				mult = a->fixed_gain;
			}
			else
			{
				a->gain = a->volts * a->inv_out_target;
				mult = (a->out_target - a->slope_constant * min (0.0, log10(a->inv_max_input * a->volts))) / a->volts;
			}
			a->out[2 * i + 0] = a->out_sample[0] * mult;
			a->out[2 * i + 1] = a->out_sample[1] * mult;
		}
	}
	else if (a->out != a->in)
		memcpy(a->out, a->in, a->io_buffsize * sizeof (complex));
}

void setBuffers_wcpagc (WCPAGC a, double* in, double* out)
{
	a->in = in;
	a->out = out;
}

void setSamplerate_wcpagc (WCPAGC a, int rate)
{
	decalc_wcpagc (a);
	a->sample_rate = rate;
	calc_wcpagc (a);
}

void setSize_wcpagc (WCPAGC a, int size)
{
	decalc_wcpagc (a);
	a->io_buffsize = size;
	calc_wcpagc (a);
}

void setMaxGain_wcpagc (WCPAGC a, double max_gain)
{
	a->max_gain = max_gain;
	loadWcpAGC (a);
}

void setRun_wcpagc (WCPAGC a, int run)
{
	if (run && !a->run)
		flush_wcpagc (a);
	a->run = run;
}

int* getRunPtr_wcpagc (WCPAGC a)
{
	return &a->run;
}

double* getGainPtr_wcpagc (WCPAGC a)
{
	return &a->gain;
}

// AetherSDR patch 29: object-scoped leveler readouts for a standalone block
// (RFC #4836). Its setters follow SetTXALevelerHang, after txagc_ms().

// The look-ahead xwcpagc delays the signal by, in samples.
int getAttackBuffsize_wcpagc (WCPAGC a)
{
	return a->attack_buffsize;
}

// The multiplier xwcpagc applies from its current envelope; 0 before it has
// seen a signal.
double getMult_wcpagc (WCPAGC a)
{
	if (a->volts <= 0.0) return 0.0;
	if (a->mode == 0) return a->fixed_gain;
	return (a->out_target - a->slope_constant * min (0.0, log10 (a->inv_max_input * a->volts))) / a->volts;
}

static int rxagc_lim (int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

PORT void
SetRXAAGCMode (int channel, int mode)
{
	if (!unit_open (channel, 0)) return;
	if (mode < 0 || mode > 5) return;
	EnterCriticalSection (&ch[channel].csDSP);
	switch (mode)
	{
		case 0:
			rxa[channel].agc.p->mode = 0;
			loadWcpAGC ( rxa[channel].agc.p );
			break;
		case 1:
			rxa[channel].agc.p->mode = 1;
			rxa[channel].agc.p->hangtime = 2.000;
			rxa[channel].agc.p->tau_decay = 2.000;
			loadWcpAGC ( rxa[channel].agc.p );
			break;
		case 2:
			rxa[channel].agc.p->mode = 2;
			rxa[channel].agc.p->hangtime = 1.000;
			rxa[channel].agc.p->tau_decay = 0.500;
			loadWcpAGC ( rxa[channel].agc.p );
			break;
		case 3:
			rxa[channel].agc.p->mode = 3;
			rxa[channel].agc.p->hangtime = 0.000;
			rxa[channel].agc.p->tau_decay = 0.250;
			loadWcpAGC ( rxa[channel].agc.p );
			break;
		case 4:
			rxa[channel].agc.p->mode = 4;
			rxa[channel].agc.p->hangtime = 0.000;
			rxa[channel].agc.p->tau_decay = 0.050;
			loadWcpAGC ( rxa[channel].agc.p );
			break;
		default:
			rxa[channel].agc.p->mode = 5;
			break;
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAAGCAttack (int channel, int attack)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].agc.p->tau_attack = (double)rxagc_lim (attack, 1, 10) / 1000.0;
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAAGCDecay (int channel, int decay)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].agc.p->tau_decay = (double)rxagc_lim (decay, 1, 100000) / 1000.0;
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAAGCHang (int channel, int hang)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].agc.p->hangtime = (double)rxagc_lim (hang, 0, 100000) / 1000.0;
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void				
GetRXAAGCHangLevel(int channel, double *hangLevel)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	*hangLevel = 20.0 * log10( rxa[channel].agc.p->hang_level / 0.637 );
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void			
SetRXAAGCHangLevel(int channel, double hangLevel)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (hangLevel)) return;
	double convert, tmp;
	EnterCriticalSection (&ch[channel].csDSP);
	if (rxa[channel].agc.p->max_input > rxa[channel].agc.p->min_volts)
	{
		convert = pow (10.0, hangLevel / 20.0);
		tmp = max(1e-8, (convert - rxa[channel].agc.p->min_volts) / 
			(rxa[channel].agc.p->max_input - rxa[channel].agc.p->min_volts));
		if (tmp > 1.0) tmp = 1.0;
		rxa[channel].agc.p->hang_thresh = 1.0 + 0.125 * log10 (tmp);
	}
	else
		rxa[channel].agc.p->hang_thresh = 1.0;
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void				
GetRXAAGCHangThreshold(int channel, int *hangthreshold)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	*hangthreshold = (int)floor(100.0 * rxa[channel].agc.p->hang_thresh + 0.5);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAAGCHangThreshold (int channel, int hangthreshold)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].agc.p->hang_thresh = (double)rxagc_lim (hangthreshold, 0, 100) / 100.0;
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

static double agc_noise_bw (int channel)
{
	return getFhigh_nbp (rxa[channel].nbp0.p) - getFlow_nbp (rxa[channel].nbp0.p);
}

PORT void				
GetRXAAGCThresh(int channel, double *thresh, double size, double rate)
{
	if (!unit_open (channel, 0)) return;
	double noise_offset;
	if (!is_finite (size) || !is_finite (rate) || !(size > 0.0 && rate > 0.0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	if (!(agc_noise_bw (channel) > 0.0))
	{
		LeaveCriticalSection (&ch[channel].csDSP);
		return;
	}
	noise_offset = 10.0 * log10(agc_noise_bw (channel) * size / rate);
	*thresh = 20.0 * log10( rxa[channel].agc.p->min_volts ) - noise_offset;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void				
SetRXAAGCThresh(int channel, double thresh, double size, double rate)
{
	if (!unit_open (channel, 0)) return;
	double noise_offset, max_gain;
	if (!is_finite (thresh) || !is_finite (size) || !is_finite (rate)) return;
	if (!(size > 0.0 && rate > 0.0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	noise_offset = 10.0 * log10(agc_noise_bw (channel) * size / rate);
	max_gain = rxa[channel].agc.p->out_target / 
		(rxa[channel].agc.p->var_gain * pow (10.0, (thresh + noise_offset) / 20.0));
	if (!is_finite (max_gain)) { LeaveCriticalSection (&ch[channel].csDSP);  return; }
	if (max_gain < 0.1) max_gain = 0.1;
	if (max_gain > 1.0e6) max_gain = 1.0e6;
	rxa[channel].agc.p->max_gain = max_gain;
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void			
GetRXAAGCTop(int channel, double *max_agc)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	*max_agc = 20 * log10 (rxa[channel].agc.p->max_gain);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAAGCTop (int channel, double max_agc)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (max_agc)) return;
	if (max_agc < -20.0) max_agc = -20.0;
	if (max_agc > 120.0) max_agc = 120.0;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].agc.p->max_gain = pow (10.0, (double)max_agc / 20.0);
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAAGCSlope (int channel, int slope)
{
	if (!unit_open (channel, 0)) return;
	if (slope < 0) slope = 0;
	if (slope > 200) slope = 200;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].agc.p->var_gain = pow (10.0, (double)slope / 20.0 / 10.0);
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAAGCFixed (int channel, double fixed_agc)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (fixed_agc)) return;
	if (fixed_agc < -20.0) fixed_agc = -20.0;
	if (fixed_agc > 120.0) fixed_agc = 120.0;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].agc.p->fixed_gain = pow (10.0, (double)fixed_agc / 20.0);
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAAGCMaxInputLevel (int channel, double level)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (level)) return;
	if (!(level > 0.0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].agc.p->max_input = level;
	loadWcpAGC ( rxa[channel].agc.p );
	LeaveCriticalSection (&ch[channel].csDSP);
}

static int    txagc_ms   (int v, int lo, int hi)          { return v < lo ? lo : (v > hi ? hi : v); }
static double txagc_db   (double v)                       { return v < -60.0 ? -60.0 : (v > 120.0 ? 120.0 : v); }

PORT void
SetTXAALCSt (int channel, int state)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	setRun_wcpagc (txa[channel].alc.p, state);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetTXAALCAttack (int channel, int attack)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].alc.p->tau_attack = (double)txagc_ms (attack, 1, 10) / 1000.0;
	loadWcpAGC(txa[channel].alc.p);
	LeaveCriticalSection (&ch[channel].csDSP);
}
PORT void
SetTXAALCDecay (int channel, int decay)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].alc.p->tau_decay = (double)txagc_ms (decay, 1, 100000) / 1000.0;
	loadWcpAGC(txa[channel].alc.p);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetTXAALCHang (int channel, int hang)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].alc.p->hangtime = (double)txagc_ms (hang, 0, 100000) / 1000.0;
	loadWcpAGC(txa[channel].alc.p);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetTXAALCTruePeak (int channel, int run)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].alc.p->tp_run = (run != 0);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetTXAALCMaxGain (int channel, double maxgain)
{
	if (!unit_open (channel, 1)) return;
	if (!is_finite (maxgain)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].alc.p->max_gain = pow (10.0, txagc_db (maxgain) / 20.0);
	loadWcpAGC(txa[channel].alc.p);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetTXALevelerSt (int channel, int state)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	setRun_wcpagc (txa[channel].leveler.p, state);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetTXALevelerAttack (int channel, int attack)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].leveler.p->tau_attack = (double)txagc_ms (attack, 1, 10) / 1000.0;
	loadWcpAGC(txa[channel].leveler.p);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetTXALevelerDecay (int channel, int decay)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].leveler.p->tau_decay = (double)txagc_ms (decay, 1, 100000) / 1000.0;
	loadWcpAGC(txa[channel].leveler.p);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetTXALevelerHang (int channel, int hang)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].leveler.p->hangtime = (double)txagc_ms (hang, 0, 100000) / 1000.0;
	loadWcpAGC(txa[channel].leveler.p);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetTXALevelerTop (int channel, double maxgain)
{
	if (!unit_open (channel, 1)) return;
	if (!is_finite (maxgain)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].leveler.p->max_gain = pow (10.0, txagc_db (maxgain) / 20.0);
	loadWcpAGC(txa[channel].leveler.p);
	LeaveCriticalSection (&ch[channel].csDSP);
}

// AetherSDR patch 29: object-scoped leveler controls for a standalone block
// (RFC #4836). Each body is its SetTXALeveler* property's body above without
// unit_open(), the txa[channel] lookup and the csDSP section, which
// tools/check_wdsp_patch_twins.py checks; locking is the caller's.

void setAttack_wcpagc (WCPAGC a, int attack)
{
	a->tau_attack = (double)txagc_ms (attack, 1, 10) / 1000.0;
	loadWcpAGC(a);
}

void setDecay_wcpagc (WCPAGC a, int decay)
{
	a->tau_decay = (double)txagc_ms (decay, 1, 100000) / 1000.0;
	loadWcpAGC(a);
}

void setHang_wcpagc (WCPAGC a, int hang)
{
	a->hangtime = (double)txagc_ms (hang, 0, 100000) / 1000.0;
	loadWcpAGC(a);
}

// No TXA twin: SetTXALevelerHang sets the hang time alone, and create_txa's
// leveler keeps hang_enable 0, so a standalone block turns it on here.
void setHangEnable_wcpagc (WCPAGC a, int enable)
{
	a->hang_enable = enable ? 1 : 0;
	loadWcpAGC(a);
}
