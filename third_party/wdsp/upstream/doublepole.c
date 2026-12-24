/*  doublepole.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2025-2026 Warren Pratt, NR0V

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

#include "comm.h"

typedef struct _doublepole
{
	int run;					// 0 - filter is OFF; 1 - filter is ON
	int position;				// position in sequence in which to execute the filter
	int size;					// input/output buffer size
	int nc;						// number of impulse response coefficients
	double* in;					// pointer to input buffer
	double* out;				// pointer to output buffer
	double f_center;			// filter center frequency (Hz)
	double bandwidth;			// filter bandwidth (Hz)
	double samplerate;			// sample_rate (samples/sec)
	double gain;				// gain to be applied to filter output
	double scale;				// internal filter scale factor based upon gain
	int mode;					// Mode to get output:  0 => CWL; 1 => CWU; 2 => CWL + CWU
	FIRCORE p;
} doublepole, *DOUBLEPOLE;

static int calc_dpole_nc (double rate, double bandwidth)
{
	int nc = 0;
	int rate_mult = (int)ceil (rate / 12000.0);
	int bw_mult = 1;
	bandwidth /= 1.7;
	if (bandwidth < 80.0) bw_mult = 2;
	if (bandwidth < 40.0) bw_mult = 4;
	if (bandwidth < 20.0) bw_mult = 8;
	if (bandwidth < 10.0) bw_mult = 16;
	nc = 256 * rate_mult * bw_mult;
	if (nc < 2048) nc = 2048;
	nc--;
	nc |= nc >> 1;
	nc |= nc >> 2;
	nc |= nc >> 4;
	nc |= nc >> 8;
	nc |= nc >> 16;
	nc++;
	if (nc > MAX_WISDOM_SIZE / 4) nc = MAX_WISDOM_SIZE / 4;
	return nc;
}

static double* build_doublepole_1eff (int nc, double rate, double fcenter, double bandwidth, double scale)
{
	double bw = bandwidth / 1.7;
	double alpha = PI * bw / rate;
	double omega = - TWOPI * fcenter / rate;
	double impulse, arg;
	double* c_impulse = (double*) malloc0 (nc * sizeof(complex));
	for (int i = 0; i < nc; i++)
	{
		impulse = scale * alpha * exp (-alpha * (double)i);
		arg = omega * (double)i;
		c_impulse[2 * i + 0] = + impulse * cos (arg);
		c_impulse[2 * i + 1] = - impulse * sin (arg);
	}
	return c_impulse;
}

DOUBLEPOLE create_doublepole (int run, int position, int size, double* in, double* out,
	double f_center, double bandwidth, int samplerate, double gain, int mode)
{
	DOUBLEPOLE a = (DOUBLEPOLE)malloc0 (sizeof(doublepole));
	a->run = run;
	a->position = position;
	a->size = size;
	a->in = in;
	a->out = out;
	a->f_center = f_center;
	a->bandwidth = bandwidth;
	a->samplerate = samplerate;
	a->gain = gain;
	a->scale = a->gain / (double)(2 * a->size);
	a->mode = mode;
	a->nc = calc_dpole_nc (a->samplerate, a->bandwidth);
	if (a->size > a->nc) a->nc = a->size;
	double* impulse = build_doublepole_1eff (a->nc, a->samplerate, a->f_center, a->bandwidth, a->scale);
	a->p = create_fircore (a->size, a->in, a->out, a->nc, 0, 4, impulse);
	_aligned_free (impulse);
	return a;
}

void destroy_doublepole (DOUBLEPOLE a)
{
	destroy_fircore (a->p);
	_aligned_free (a);
}

void flush_doublepole (DOUBLEPOLE a)
{
	flush_fircore (a->p);
}

void xdoublepole (DOUBLEPOLE a, int pos)
{
	if (a->run && a->position == pos)
	{
		if (a->mode == 1)
		{
			for (int i = 0; i < a->size; i++)
				a->in[2 * i + 1] *= -1.0;
		}
		if (a->mode == 2)
		{
			for (int i = 0; i < a->size; i++)
				a->in[2 * i + 1] = a->in[2 * i + 0];
		}
		xfircore (a->p);
	}
	else if (a->out != a->in)
		memcpy (a->out, a->in, a->size * sizeof(complex));
}

void setBuffers_doublepole (DOUBLEPOLE a, double* in, double* out)
{
	a->in = in;
	a->out = out;
	setBuffers_fircore (a->p, a->in, a->out);
}

void setSamplerate_doublepole (DOUBLEPOLE a, int rate)
{
	a->samplerate = rate;
	int nc = a->nc;
	a->nc = calc_dpole_nc (a->samplerate, a->bandwidth);
	if (a->size > a->nc) a->nc = a->size;
	double* impulse = build_doublepole_1eff (a->nc, a->samplerate, a->f_center, a->bandwidth, a->scale);
	if (nc == a->nc) setImpulse_fircore (a->p, impulse, 1);
	else             setNc_fircore (a->p, a->nc, impulse);
	_aligned_free (impulse);
}

void setSize_doublepole (DOUBLEPOLE a, int size)
{
	a->size = size;
	setSize_fircore (a->p, a->size);
	a->scale = a->gain / (double)(2 * a->size);
	int nc = a->nc;
	a->nc = calc_dpole_nc (a->samplerate, a->bandwidth);
	if (a->size > a->nc) a->nc = a->size;
	double* impulse = build_doublepole_1eff (a->nc, a->samplerate, a->f_center, a->bandwidth, a->scale);
	if (nc == a->nc) setImpulse_fircore (a->p, impulse, 1);
	else             setNc_fircore (a->p, a->nc, impulse);
	_aligned_free (impulse);
}

void setGain_doublepole (DOUBLEPOLE a, double gain)
{
	a->gain = gain;
	a->scale = a->gain / (double)(2 * a->size);
	double* impulse = build_doublepole_1eff (a->nc, a->samplerate, a->f_center, a->bandwidth, a->scale);
	setImpulse_fircore (a->p, impulse, 1);
	_aligned_free (impulse);
}

static void CalcDoublepoleFilter (DOUBLEPOLE a, double f_center, double bandwidth, double gain)
{
	if ((a->f_center != f_center) || (a->bandwidth != bandwidth) || (a->gain != gain))
	{
		a->f_center = f_center;
		a->bandwidth = bandwidth;
		a->gain = gain;
		a->scale = a->gain / (double)(2 * a->size);
		int nc = a->nc;
		a->nc = calc_dpole_nc (a->samplerate, a->bandwidth);
		if (a->size > a->nc) a->nc = a->size;
		double* impulse = build_doublepole_1eff (a->nc, a->samplerate, a->f_center, a->bandwidth, a->scale);
		if (nc == a->nc) setImpulse_fircore (a->p, impulse, 1);
		else             setNc_fircore (a->p, a->nc, impulse);
		_aligned_free (impulse);
	}
}

PORT
void SetRXADoublepoleRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	DOUBLEPOLE a = rxa[channel].doublepole.p;
	EnterCriticalSection (&ch[channel].csDSP);
	if (run && !a->run) flush_doublepole (a);
	a->run = run;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXADoublepoleFreqs (int channel, double f_center, double bandwidth)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (f_center) || !is_finite (bandwidth)) return;
	if (!(bandwidth > 0.0)) return;
	DOUBLEPOLE a = rxa[channel].doublepole.p;
	EnterCriticalSection (&ch[channel].csDSP);
	CalcDoublepoleFilter (a, f_center, bandwidth, a->gain);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXADoublepoleGain (int channel, double gain)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (gain)) return;
	DOUBLEPOLE a = rxa[channel].doublepole.p;
	EnterCriticalSection (&ch[channel].csDSP);
	CalcDoublepoleFilter (a, a->f_center, a->bandwidth, gain);
	LeaveCriticalSection (&ch[channel].csDSP);
}
