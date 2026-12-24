/*  amd.c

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

typedef struct _amd
{
	int run;
	int buff_size;						// buffer size
	double *in_buff;					// pointer to input buffer
	double *out_buff;					// pointer to output buffer
	int mode;							// demodulation mode
	double sample_rate;					// sample rate
	double dc;							// dc component in demodulated output
	double fmin;						// pll - minimum carrier freq to lock
	double fmax;						// pll - maximum carrier freq to lock
	double omega_min;					// pll - minimum lock check parameter
	double omega_max;					// pll - maximum lock check parameter
	double zeta;						// pll - damping factor; as coded, must be <=1.0
	double omegaA;						// pll - natural frequency while acquiring (rad/s)
	double omegaT;						// pll - natural frequency once locked (tracking)
	double omegaM;						// pll - natural freq while the locked loop lags a drift
	double phs;							// pll - phase accumulator
	double omega;						// pll - locked pll frequency
	double fil_out;						// pll - filter output
	double g1, g2;						// pll - filter gain parameters in use
	double g1a, g2a, g1t, g2t, g1m, g2m;	// pll - the gains for the three speeds
	double lpm;							// carrier filter - its poles' multiplier
	double lp[4];						// carrier filter - first pole I, Q;  second pole I, Q
	double ldm;							// lock detector - its multiplier
	double ld;							// lock detector - the mean of cos (phase error)
	int locked;							// 1:  locked (tracking)
	double cavm;						// fade hold - the carrier's long average:  its multiplier
	double cav;							// fade hold - the carrier's long average
	int holding;						// 1:  holding through a fade
	int hcount;							// fade hold - samples held so far
	int hmax;							// fade hold - the most samples held
	int medium;							// 1:  in the drift gear (omegaM)
	double dmm;							// drift gear - the mean phase error's multiplier
	double dm;							// drift gear - the mean phase error (the loop's lag)
	int gcount;							// drift gear - samples settled so far
	int gmin;							// drift gear - samples settled before it is left
	double tauR;						// carrier removal time constant
	double tauI;						// carrier insertion time constant
	double mtauR;						// carrier removal multiplier
	double onem_mtauR;					// 1.0 - carrier_removal_multiplier
	double mtauI;						// carrier insertion multiplier
	double onem_mtauI;					// 1.0 - carrier_insertion_multiplier
	double a[3 * STAGES + 3];			// Filter a variables
	double b[3 * STAGES + 3];			// Filter b variables
	double c[3 * STAGES + 3];			// Filter c variables
	double d[3 * STAGES + 3];			// Filter d variables
	double c0[STAGES];					// Filter coefficients - path 0
	double c1[STAGES];					// Filter coefficients - path 1
	double dsI;							// delayed sample, I path
	double dsQ;							// delayed sample, Q path
	double dc_insert;					// dc component to insert in output
	int sbmode;							// sideband mode
	int levelfade;						// Fade Leveler switch

}amd, *AMD;

static void init_amd (AMD a);

#define SAM_LP_HZ			100.0
#define SAM_LD_TAU			0.020
#define SAM_LD_ON			0.4
#define SAM_LD_OFF			0.2
#define SAM_HOLD_K			0.1
#define SAM_HOLD_TAU		1.0
#define SAM_HOLD_MAX		1.0
#define SAM_DRIFT_TAU		0.2
#define SAM_DRIFT_ON		0.1
#define SAM_DRIFT_OFF		0.03
#define SAM_DRIFT_MIN		0.5

static void loop_gains (double wn, double zeta, double rate, double* g1, double* g2)
{
	*g1 = 1.0 - exp(-2.0 * wn * zeta / rate);
	*g2 = -(*g1) + 2.0 * (1 - exp(-wn * zeta / rate) * cos(wn / rate * sqrt(1.0 - zeta * zeta)));
}

static void reset_lock (AMD a)
{
	a->lp[0] = a->lp[1] = a->lp[2] = a->lp[3] = 0.0;
	a->ld = 0.0;
	a->locked = 0;
	a->cav = 0.0;
	a->holding = 0;
	a->hcount = 0;
	a->medium = 0;
	a->dm = 0.0;
	a->gcount = 0;
	a->g1 = a->g1a;
	a->g2 = a->g2a;
}

AMD create_amd
	(
	int run,
	int buff_size,
	double *in_buff,
	double *out_buff,
	int mode,
	int levelfade,
	int sbmode,
	int sample_rate,
	double fmin,
	double fmax,
	double zeta,
	double omegaA,
	double omegaT,
	double omegaM,
	double tauR,
	double tauI
	)
{
	AMD a = (AMD) malloc0 (sizeof(amd));
	a->run = run;
	a->buff_size = buff_size;
	a->in_buff = in_buff;
	a->out_buff = out_buff;
	a->mode = mode;
	a->levelfade = levelfade;
	a->sbmode = sbmode;
	a->sample_rate = (double)sample_rate;
	a->fmin = fmin;
	a->fmax = fmax;
	a->zeta = zeta;
	a->omegaA = omegaA;
	a->omegaT = omegaT;
	a->omegaM = omegaM;
	a->tauR = tauR;
	a->tauI = tauI;

	init_amd(a);
	return a;
}

void destroy_amd(AMD a)
{
	_aligned_free (a);
}

static void init_amd(AMD a)
{
	a->omega_min = TWOPI * a->fmin / a->sample_rate;
	a->omega_max = TWOPI * a->fmax / a->sample_rate;
	loop_gains (a->omegaA, a->zeta, a->sample_rate, &a->g1a, &a->g2a);
	loop_gains (a->omegaT, a->zeta, a->sample_rate, &a->g1t, &a->g2t);
	loop_gains (a->omegaM, a->zeta, a->sample_rate, &a->g1m, &a->g2m);
	a->lpm = exp(-TWOPI * SAM_LP_HZ / a->sample_rate);
	a->ldm = exp(-1.0 / (a->sample_rate * SAM_LD_TAU));
	a->cavm = exp(-1.0 / (a->sample_rate * SAM_HOLD_TAU));
	a->hmax = (int)(SAM_HOLD_MAX * a->sample_rate);
	a->dmm = exp(-1.0 / (a->sample_rate * SAM_DRIFT_TAU));
	a->gmin = (int)(SAM_DRIFT_MIN * a->sample_rate);
	a->phs = 0.0;
	a->fil_out = 0.0;
	a->omega = 0.0;
	reset_lock (a);

	a->dc = 0.0;
	a->dc_insert = 0.0;
	a->mtauR = exp(-1.0 / (a->sample_rate * a->tauR));
	a->onem_mtauR = 1.0 - a->mtauR;
	a->mtauI = exp(-1.0 / (a->sample_rate * a->tauI));
	a->onem_mtauI = 1.0 - a->mtauI;

	a->c0[0] = -0.328201924180698;
	a->c0[1] = -0.744171491539427;
    a->c0[2] = -0.923022915444215;
    a->c0[3] = -0.978490468768238;
    a->c0[4] = -0.994128272402075;
    a->c0[5] = -0.998458978159551;
    a->c0[6] = -0.999790306259206;
   
    a->c1[0] = -0.0991227952747244;
    a->c1[1] = -0.565619728761389;
    a->c1[2] = -0.857467122550052;
    a->c1[3] = -0.959123933111275;
    a->c1[4] = -0.988739372718090;
    a->c1[5] = -0.996959189310611;
    a->c1[6] = -0.999282492800792;
}

void flush_amd (AMD a)
{
	a->dc = 0.0;
	a->dc_insert = 0.0;
}

void xamd (AMD a)
{
	int i;
	double audio;
	double vco[2];
	double corr[2];
	double det;
	double m;
	double ai, bi, aq, bq;
	double ai_ps, bi_ps, aq_ps, bq_ps;
	int j, k;
	if (a->run)
	{
		switch (a->mode)
		{

			case 0:
			default:
				{
					for (i = 0; i < a->buff_size; i++)
					{
						audio = sqrt(a->in_buff[2 * i + 0] * a->in_buff[2 * i + 0] + a->in_buff[2 * i + 1] * a->in_buff[2 * i + 1]);
						if (a->levelfade)
						{
							a->dc = a->mtauR * a->dc + a->onem_mtauR * audio;
							a->dc_insert = a->mtauI * a->dc_insert + a->onem_mtauI * audio;
							audio += a->dc_insert - a->dc;
						}
						a->out_buff[2 * i + 0] = audio;
						a->out_buff[2 * i + 1] = audio;
					}
					break;
				}

			case 1:
				{
					for (i = 0; i < a->buff_size; i++)
					{
						vco[0] = cos(a->phs);
						vco[1] = sin(a->phs);

						ai = a->in_buff[2 * i + 0] * vco[0];
						bi = a->in_buff[2 * i + 0] * vco[1];
						aq = a->in_buff[2 * i + 1] * vco[0];
						bq = a->in_buff[2 * i + 1] * vco[1];

						if (a->sbmode != 0)
						{
							a->a[0] = a->dsI;
							a->b[0] = bi;
							a->c[0] = a->dsQ;
							a->d[0] = aq;
							a->dsI = ai;
							a->dsQ = bq;

							for (j = 0; j < STAGES; j++)
							{
								k = 3 * j;
								a->a[k + 3] = a->c0[j] * (a->a[k] - a->a[k + 5]) + a->a[k + 2];
								a->b[k + 3] = a->c1[j] * (a->b[k] - a->b[k + 5]) + a->b[k + 2];
								a->c[k + 3] = a->c0[j] * (a->c[k] - a->c[k + 5]) + a->c[k + 2];
								a->d[k + 3] = a->c1[j] * (a->d[k] - a->d[k + 5]) + a->d[k + 2];
							}
							ai_ps = a->a[OUT_IDX];
							bi_ps = a->b[OUT_IDX];
							bq_ps = a->c[OUT_IDX];
							aq_ps = a->d[OUT_IDX];

							for (j = OUT_IDX + 2; j > 0; j--)
							{
								a->a[j] = a->a[j - 1];
								a->b[j] = a->b[j - 1];
								a->c[j] = a->c[j - 1];
								a->d[j] = a->d[j - 1];
							}
						}

						corr[0] = +ai + bq;
						corr[1] = -bi + aq;

						switch(a->sbmode)
						{
						case 0:
						default:
							{
								audio = corr[0];
								break;
							}
						case 1:
							{
								audio = (ai_ps - bi_ps) + (aq_ps + bq_ps);
								break;
							}
						case 2:
							{
								audio = (ai_ps + bi_ps) - (aq_ps - bq_ps);
								break;
							}
						}

						if (a->levelfade)
						{
							a->dc = a->mtauR * a->dc + a->onem_mtauR * audio;
							a->dc_insert = a->mtauI * a->dc_insert + a->onem_mtauI * corr[0];
							audio += a->dc_insert - a->dc;
						}
						a->out_buff[2 * i + 0] = audio;
						a->out_buff[2 * i + 1] = audio;

						if ((corr[0] == 0.0) && (corr[1] == 0.0)) corr[0] = 1.0;
						det = atan2(corr[1], corr[0]);
						a->lp[0] = a->lpm * a->lp[0] + (1.0 - a->lpm) * corr[0];
						a->lp[1] = a->lpm * a->lp[1] + (1.0 - a->lpm) * corr[1];
						a->lp[2] = a->lpm * a->lp[2] + (1.0 - a->lpm) * a->lp[0];
						a->lp[3] = a->lpm * a->lp[3] + (1.0 - a->lpm) * a->lp[1];
						m = sqrt (a->lp[2] * a->lp[2] + a->lp[3] * a->lp[3]);
						if (a->locked)
						{
							if (m < SAM_HOLD_K * a->cav)
							{
								a->holding = 1;
								det = 0.0;
								if (++a->hcount > a->hmax)
								{
									a->locked = 0;
									a->holding = 0;
									a->hcount = 0;
									a->medium = 0;
									a->dm = 0.0;
									a->ld = 0.0;
									a->g1 = a->g1a;
									a->g2 = a->g2a;
								}
							}
							else
							{
								if (m > 0.0) det = atan2 (a->lp[3], a->lp[2]);
								if (a->holding)
								{
									a->phs += det;
									det = 0.0;
									a->lp[0] = a->lp[2] = m;
									a->lp[1] = a->lp[3] = 0.0;
								}
								a->holding = 0;
								a->hcount = 0;
								a->cav = a->cavm * a->cav + (1.0 - a->cavm) * m;
								a->ld = a->ldm * a->ld + (1.0 - a->ldm) * cos (det);
								a->dm = a->dmm * a->dm + (1.0 - a->dmm) * det;
								if (a->medium)
								{
									if (fabs (a->dm) < SAM_DRIFT_OFF)
									{
										if (++a->gcount > a->gmin)
										{
											a->medium = 0;
											a->g1 = a->g1t;
											a->g2 = a->g2t;
										}
									}
									else
										a->gcount = 0;
								}
								else if (fabs (a->dm) > SAM_DRIFT_ON)
								{
									a->medium = 1;
									a->gcount = 0;
									a->g1 = a->g1m;
									a->g2 = a->g2m;
								}
								if (a->ld < SAM_LD_OFF)
								{
									a->locked = 0;
									a->medium = 0;
									a->dm = 0.0;
									a->g1 = a->g1a;
									a->g2 = a->g2a;
								}
							}
						}
						else
						{
							a->ld = a->ldm * a->ld + (1.0 - a->ldm) * cos (det);
							if (a->ld > SAM_LD_ON)
							{
								a->locked = 1;
								a->g1 = a->g1t;
								a->g2 = a->g2t;
								a->cav = m;
								a->hcount = 0;
							}
						}
						a->omega += a->g2 * det;
						if (a->omega < a->omega_min) a->omega = a->omega_min;
						if (a->omega > a->omega_max) a->omega = a->omega_max;
						a->fil_out = a->g1 * det + a->omega;
						a->phs += a->fil_out;
						while (a->phs >= TWOPI) a->phs -= TWOPI;
						while (a->phs < 0.0) a->phs += TWOPI;
					}
					break;
				}
		}
	}
	else if (a->in_buff != a->out_buff)
		memcpy (a->out_buff, a->in_buff, a->buff_size * sizeof(complex));
}

void setBuffers_amd (AMD a, double* in, double* out)
{
	a->in_buff = in;
	a->out_buff = out;
}

void setSamplerate_amd (AMD a, int rate)
{
	a->sample_rate = rate;
	init_amd(a);
}

void setSize_amd (AMD a, int size)
{
	a->buff_size = size;
}

int getRun_amd (AMD a)
{
	return a->run;
}

void setRun_amd (AMD a, int run)
{
	a->run = run;
}

void setMode_amd (AMD a, int mode)
{
	a->mode = mode;
}

PORT void
SetRXAAMDRun(int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	AMD a = rxa[channel].amd.p;
	if (a->run != run)
	{
		RXAbp1Check (channel, run, getRun_snba (rxa[channel].snba.p), getRun_emnr (rxa[channel].emnr.p), 
			getRun_nnrbypass (rxa[channel].nnrbypass.p), 
			getRun_anf (rxa[channel].anf.p), getRun_anr (rxa[channel].anr.p));
		EnterCriticalSection (&ch[channel].csDSP);
		a->run = run;
		RXAbp1Set (channel);
		LeaveCriticalSection (&ch[channel].csDSP);
	}
}

PORT void
SetRXAAMDSBMode(int channel, int sbmode)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].amd.p->sbmode = sbmode;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT void
SetRXAAMDFadeLevel(int channel, int levelfade)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].amd.p->levelfade = levelfade;
	LeaveCriticalSection (&ch[channel].csDSP);
}