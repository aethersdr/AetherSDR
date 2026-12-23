/*  nob.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2014, 2026 Warren Pratt, NR0V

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

typedef struct _anb
{
	int run;
	int buffsize;					// size of input/output buffer
	double* in;						// input buffer
	double* out;					// output buffer
	int dline_size;					// length of delay line which is 'double dline[length][2]'
	double *dline;					// pointer to delay line
	double samplerate;				// samplerate, used to convert times into sample counts
	double tau;						// transition time, signal<->zero
	double hangtime;				// time to stay at zero after noise is no longer detected
	double advtime;					// deadtime (zero output) in advance of detected noise
	double backtau;					// time constant to average input signal magnitude
	double threshold;				// triggers if (noise > threshold * average_signal_magnitude)
    double *wave;                   // pointer to array holding transition waveform
    int state;                      // state of the state machine
    double avg;                     // average value of the signal magnitude
    int dtime;                      // count when decreasing the signal magnitude
    int htime;                      // count when hanging
    int itime;                      // count when increasing the signal magnitude
    int atime;                      // count at zero before the noise burst (advance count)
    double coef;					// parameter in calculating transition waveform
    int trans_count;                // number of samples to equal 'tau' time
    int hang_count;                 // number of samples to equal 'hangtime' time
    int adv_count;                  // number of samples to equal 'advtime' time
    int in_idx;                     // ring buffer position into which new samples are inserted
    int out_idx;                    // ring buffer position from which delayed samples are pulled
    double power;					// level of increasing signal when a new decrease is started
    int count;						// set each time a noise sample is detected, counts down
    double backmult;				// multiplier for waveform averaging
    double ombackmult;				// multiplier for waveform averaging
	CRITICAL_SECTION cs_update;
	int avg_ok;						// 0 until avg is seeded
} anb, *ANB;

#define MAX_TAU			(0.002)
#define MAX_ADVTIME		(0.002)
#define MAX_SAMPLERATE  (1536000)

static int nb_count (double t, double rate, int max)
{
	double c = t * rate;
	if (!(c > 0.0)) return 0;
	if (c >= (double)max) return max;
	return (int)c;
}

static void calcBlanker (ANB a)
{
    int i;
    a->trans_count = nb_count (a->tau, a->samplerate, (int)(MAX_SAMPLERATE * MAX_TAU));
    if (a->trans_count < 2) a->trans_count = 2;
    a->hang_count = nb_count (a->hangtime, a->samplerate, 1 << 30);
    a->adv_count = nb_count (a->advtime, a->samplerate, (int)(MAX_SAMPLERATE * MAX_ADVTIME));
    a->coef = PI / a->trans_count;
    a->backmult = exp(-1.0 / (a->samplerate * a->backtau));
    a->ombackmult = 1.0 - a->backmult;
    for (i = 0; i <= a->trans_count; i++)
        a->wave[i] = 0.5 * cos(i * a->coef);
}

static void resetBlanker (ANB a)
{
    a->count = 0;
    a->in_idx = a->trans_count + a->adv_count;
    a->out_idx = 0;
    a->state = 0;
    a->power = 1.0;
    a->htime = 0;
    memset(a->dline, 0, a->dline_size * sizeof(complex));
}

static void initBlanker(ANB a)
{
    calcBlanker (a);
    resetBlanker (a);
    a->avg = 1.0;
    a->avg_ok = 0;
}

static void seedAvg (double* in, int size, double* avg, int* avg_ok)
{
	int i, n = 0;
	double m = 0.0, t = 0.0;
	for (i = 0; i < size; i++)
		m += sqrt (in[2 * i + 0] * in[2 * i + 0] + in[2 * i + 1] * in[2 * i + 1]);
	if (size > 0) m /= size;
	for (i = 0; i < size; i++)
	{
		double mag = sqrt (in[2 * i + 0] * in[2 * i + 0] + in[2 * i + 1] * in[2 * i + 1]);
		if (mag <= 3.0 * m) { t += mag; n++; }
	}
	if (n > 0 && t > 0.0)
	{
		*avg = t / n;
		*avg_ok = 1;
	}
}

PORT
ANB create_anb	(
	int run,
	int buffsize,
	double* in,
	double* out,
	double samplerate,
	double tau,
	double hangtime,
	double advtime,
	double backtau,
	double threshold
				)
{
	ANB a;
	a = (ANB) malloc0 (sizeof(anb));
	a->run = run;
	a->buffsize = buffsize > 0 ? buffsize : 0;
	a->in = in;
	a->out = out;
	a->samplerate = (isfinite (samplerate) && samplerate > 0.0) ? samplerate : 48000.0;
	a->tau = isfinite (tau) ? tau : 0.0001;
	a->hangtime = isfinite (hangtime) ? hangtime : 0.0001;
	a->advtime = isfinite (advtime) ? advtime : 0.0001;
	a->backtau = (isfinite (backtau) && backtau > 0.0) ? backtau : 0.05;
	a->threshold = isfinite (threshold) ? threshold : 4.95;
	a->wave = (double *) malloc0 (((int)(MAX_SAMPLERATE * MAX_TAU) + 1) * sizeof(double));
	a->dline_size = (int)((MAX_TAU + MAX_ADVTIME) * MAX_SAMPLERATE) + 1;
	a->dline = (double *) malloc0 (a->dline_size * sizeof(complex));
	InitializeCriticalSectionAndSpinCount (&a->cs_update, 2500);
	initBlanker(a);
	return a;
}

PORT
void destroy_anb (ANB a)
{ 
	DeleteCriticalSection (&a->cs_update);
	_aligned_free (a->dline);
	_aligned_free (a->wave);
	_aligned_free (a);
}

PORT
void flush_anb (ANB a)
{
	EnterCriticalSection (&a->cs_update);
	initBlanker (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void xanb (ANB a)
{
    double scale;
    double mag;
	int i;
	EnterCriticalSection (&a->cs_update);
    if (a->run)
	{
		if (!a->avg_ok)
			seedAvg (a->in, a->buffsize, &a->avg, &a->avg_ok);
		for (i = 0; i < a->buffsize; i++)
		{
			mag = sqrt(a->in[2 * i + 0] * a->in[2 * i + 0] + a->in[2 * i + 1] * a->in[2 * i + 1]);
			a->avg = a->backmult * a->avg + a->ombackmult * mag;
			a->dline[2 * a->in_idx + 0] = a->in[2 * i + 0];
			a->dline[2 * a->in_idx + 1] = a->in[2 * i + 1];
			if (mag > (a->avg * a->threshold))
				a->count = a->trans_count + a->adv_count;

			switch (a->state)
			{
				case 0:
					a->out[2 * i + 0] = a->dline[2 * a->out_idx + 0];
					a->out[2 * i + 1] = a->dline[2 * a->out_idx + 1];
					if (a->count > 0)
					{
						a->state = 1;
						a->dtime = 0;
						a->power = 1.0;
					}
					break;
				case 1:
					scale = a->power * (0.5 + a->wave[a->dtime]);
					a->out[2 * i + 0] = a->dline[2 * a->out_idx + 0] * scale;
					a->out[2 * i + 1] = a->dline[2 * a->out_idx + 1] * scale;
					if (++a->dtime > a->trans_count)
					{
						a->state = 2;
						a->atime = 0;
					}
					break;
				case 2:
					a->out[2 * i + 0] = 0.0;
					a->out[2 * i + 1] = 0.0;
					if (++a->atime > a->adv_count)
					{
						a->state = 3;
						a->htime = 0;
					}
					break;
				case 3:
					if (a->count > 0)
						a->htime = -a->count;
                                
					a->out[2 * i + 0] = 0.0;
					a->out[2 * i + 1] = 0.0;
					if (++a->htime > a->hang_count)
					{
						a->state = 4;
						a->itime = 0;
					}
					break;
				case 4:
					scale = 0.5 - a->wave[a->itime];
					a->out[2 * i + 0] = a->dline[2 * a->out_idx + 0] * scale;
					a->out[2 * i + 1] = a->dline[2 * a->out_idx + 1] * scale;
					if (a->count > 0)
					{
						a->state = 1;
						a->dtime = 0;
						a->power = scale;
					}
					else if (++a->itime > a->trans_count)
						a->state = 0;
					break;
			}
			if (a->count > 0) a->count--;
			if (++a->in_idx == a->dline_size) a->in_idx = 0; 
			if (++a->out_idx == a->dline_size) a->out_idx = 0;
		}
	}
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->buffsize * sizeof (complex));
	LeaveCriticalSection (&a->cs_update);
}

void setBuffers_anb (ANB a, double* in, double* out)
{
	a->in = in;
	a->out = out;
}

void setSamplerate_anb (ANB a, int rate)
{
	if (rate <= 0) return;
	a->samplerate = rate;
	calcBlanker (a);
	resetBlanker (a);
}

void setSize_anb (ANB a, int size)
{
	if (size < 0) return;
	a->buffsize = size;
	resetBlanker (a);
}


PORT
void pSetRCVRANBRun (ANB a, int run)
{
	EnterCriticalSection (&a->cs_update);
	if (run && !a->run)
		initBlanker (a);
	a->run = run;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void pSetRCVRANBBuffsize (ANB a, int size)
{
	if (size < 0) return;
	EnterCriticalSection (&a->cs_update);
	a->buffsize = size;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void pSetRCVRANBSamplerate (ANB a, int rate)
{
	if (rate <= 0) return;
	EnterCriticalSection (&a->cs_update);
	if (a->samplerate != (double) rate)
	{
		a->samplerate = (double) rate;
		calcBlanker (a);
		resetBlanker (a);
	}
	LeaveCriticalSection (&a->cs_update);
}

PORT
void pSetRCVRANBTau (ANB a, double tau)
{
	if (!isfinite (tau)) return;
	EnterCriticalSection (&a->cs_update);
	if (a->tau != tau)
	{
		a->tau = tau;
		calcBlanker (a);
		resetBlanker (a);
	}
	LeaveCriticalSection (&a->cs_update);
}

PORT
void pSetRCVRANBHangtime (ANB a, double time)
{
	if (!isfinite (time)) return;
	EnterCriticalSection (&a->cs_update);
	if (a->hangtime != time)
	{
		a->hangtime = time;
		calcBlanker (a);
	}
	LeaveCriticalSection (&a->cs_update);
}

PORT
void pSetRCVRANBAdvtime (ANB a, double time)
{
	if (!isfinite (time)) return;
	EnterCriticalSection (&a->cs_update);
	if (a->advtime != time)
	{
		a->advtime = time;
		calcBlanker (a);
		resetBlanker (a);
	}
	LeaveCriticalSection (&a->cs_update);
}

PORT
void pSetRCVRANBBacktau (ANB a, double tau)
{
	if (!isfinite (tau) || tau <= 0.0) return;
	EnterCriticalSection (&a->cs_update);
	if (a->backtau != tau)
	{
		a->backtau = tau;
		a->backmult = exp (-1.0 / (a->samplerate * a->backtau));
		a->ombackmult = 1.0 - a->backmult;
	}
	LeaveCriticalSection (&a->cs_update);
}

PORT
void pSetRCVRANBThreshold (ANB a, double thresh)
{
	if (!isfinite (thresh)) return;
	EnterCriticalSection (&a->cs_update);
	a->threshold = thresh;
	LeaveCriticalSection (&a->cs_update);
}

#define MAX_EXT_ANBS	(32)
static __declspec (align (16)) ANB panb[MAX_EXT_ANBS];

static ANB anb_ext (int id)
{
	if (id < 0 || id >= MAX_EXT_ANBS) return 0;
	return panb[id];
}

PORT
void create_anbEXT	(
	int id,
	int run,
	int buffsize,
	double samplerate,
	double tau,
	double hangtime,
	double advtime,
	double backtau,
	double threshold
					)
{
	if (id < 0 || id >= MAX_EXT_ANBS) return;
	if (panb[id]) destroy_anb (panb[id]);
	panb[id] = create_anb (run, buffsize, 0, 0, samplerate, tau, hangtime, advtime, backtau, threshold);
}

PORT
void destroy_anbEXT (int id)
{
	ANB a = anb_ext (id);
	if (!a) return;
	destroy_anb (a);
	panb[id] = 0;
}

PORT
void flush_anbEXT (int id)
{
	ANB a = anb_ext (id);
	if (a) flush_anb (a);
}

PORT
void xanbEXT (int id, double* in, double* out)
{
	ANB a = anb_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->in = in;
	a->out = out;
	xanb (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTANBRun (int id, int run)
{
	ANB a = anb_ext (id);
	if (a) pSetRCVRANBRun (a, run);
}

PORT
void SetEXTANBBuffsize (int id, int size)
{
	ANB a = anb_ext (id);
	if (a) pSetRCVRANBBuffsize (a, size);
}

PORT
void SetEXTANBSamplerate (int id, int rate)
{
	ANB a = anb_ext (id);
	if (a) pSetRCVRANBSamplerate (a, rate);
}

PORT
void SetEXTANBTau (int id, double tau)
{
	ANB a = anb_ext (id);
	if (a) pSetRCVRANBTau (a, tau);
}

PORT
void SetEXTANBHangtime (int id, double time)
{
	ANB a = anb_ext (id);
	if (a) pSetRCVRANBHangtime (a, time);
}

PORT
void SetEXTANBAdvtime (int id, double time)
{
	ANB a = anb_ext (id);
	if (a) pSetRCVRANBAdvtime (a, time);
}

PORT
void SetEXTANBBacktau (int id, double tau)
{
	ANB a = anb_ext (id);
	if (a) pSetRCVRANBBacktau (a, tau);
}

PORT
void SetEXTANBThreshold (int id, double thresh)
{
	ANB a = anb_ext (id);
	if (a) pSetRCVRANBThreshold (a, thresh);
}

