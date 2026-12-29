/*  cfir.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2014, 2016, 2021, 2026 Warren Pratt, NR0V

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
#define _CRT_SECURE_NO_DEPRECATE
#include "comm.h"

#include "firmin.h"

typedef struct _cfirimp
{
	int nc;
	int wintype;
	double* A;
	double* xistion;
	double* impulse;
	FSAMP pfsamp;
} cfirimp, * CFIRIMP;

typedef struct _cfir
{
	int run;
	int size;
	int nc;
	int nc_req;
	int mp;
	double* in;
	double* out;
	int runrate;
	int cicrate;
	int DD;
	int R;
	int Pairs;
	double cutoff;
	double scale;
	int xtype;
	double xbw;
	int wintype;
	CFIRIMP pcfirimp;
	FIRCORE p;
} cfir, * CFIR;

static void cfir_impulse(CFIRIMP a, int N, int DD, int R, int Pairs, double runrate, double cicrate,
	double cutoff, int xtype, double xbw, int rtype, double scale, int wintype);

static CFIRIMP build_cfir_impulse(int nc, int wintype)
{
	CFIRIMP s = (CFIRIMP)malloc0(sizeof(cfirimp));
	s->nc = nc;
	s->wintype = wintype;
	s->A       = (double*)malloc0 (nc * sizeof(double));
	s->xistion = (double*)malloc0 (nc * sizeof(double));
	s->impulse = (double*)malloc0 (nc * sizeof(complex));
	s->pfsamp = create_fsamp (s->nc, s->wintype);
	return s;
}

static void teardown_cfir_impulse(CFIRIMP s)
{
	destroy_fsamp(s->pfsamp);
	_aligned_free(s->impulse);
	_aligned_free(s->xistion);
	_aligned_free(s->A);
	_aligned_free(s);
}

static void calc_cfir (CFIR a)
{
	a->pcfirimp = build_cfir_impulse(a->nc, a->wintype);
	a->scale = 1.0 / (double)(2 * a->size);
	cfir_impulse (a->pcfirimp, a->nc, a->DD, a->R, a->Pairs, a->runrate, a->cicrate, 
		a->cutoff, a->xtype, a->xbw, 1, a->scale, a->wintype);
	a->p = create_fircore (a->size, a->in, a->out, a->nc, a->mp, 16, a->pcfirimp->impulse);
}

static void decalc_cfir (CFIR a)
{
	destroy_fircore (a->p);
	teardown_cfir_impulse(a->pcfirimp);
}

CFIR create_cfir (int run, int size, int nc, int mp, double* in, double* out, int runrate, int cicrate, 
	int DD, int R, int Pairs, double cutoff, int xtype, double xbw, int wintype)
{
	CFIR a = (CFIR) malloc0 (sizeof (cfir));
	a->run = run;
	a->size = size;
	a->nc_req = nc;
	a->nc = fir_nc_for_size (a->nc_req, a->size);
	a->mp = mp;
	a->in = in;
	a->out = out;
	a->runrate = runrate;
	a->cicrate = cicrate;
	a->DD = DD;
	a->R = R;
	a->Pairs = Pairs;
	a->cutoff = cutoff;
	a->xtype = xtype;
	a->xbw = xbw;
	a->wintype = wintype;
	calc_cfir (a);
	return a;
}

void destroy_cfir (CFIR a)
{
	decalc_cfir (a);
	_aligned_free (a);
}

void flush_cfir (CFIR a)
{
	flush_fircore (a->p);
}

void xcfir (CFIR a)
{
	if (a->run)
		xfircore (a->p);
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->size * sizeof (complex));
}

void setBuffers_cfir (CFIR a, double* in, double* out)
{
	decalc_cfir (a);
	a->in = in;
	a->out = out;
	calc_cfir (a);
}

void setSamplerate_cfir (CFIR a, int rate)
{
	decalc_cfir (a);
	a->runrate = rate;
	calc_cfir (a);
}

void setSize_cfir (CFIR a, int size)
{
	decalc_cfir (a);
	a->size = size;
	a->nc = fir_nc_for_size (a->nc_req, a->size);
	calc_cfir (a);
}

void setOutRate_cfir (CFIR a, int rate)
{
	decalc_cfir (a);
	a->cicrate = rate;
	calc_cfir (a);
}

static void cfir_impulse (CFIRIMP a, int N, int DD, int R, int Pairs, double runrate, double cicrate, 
	double cutoff, int xtype, double xbw, int rtype, double scale, int wintype)
{
	int i, j;
	double tmp, local_scale, ri, fn, mag = 1.0;
	double ft = cutoff / cicrate;
	int u_samps = (N + 1) / 2;
	int c_samps = (int)(cutoff / runrate * N) + (N + 1) / 2 - N / 2;
	int x_samps = (int)(xbw / runrate * N);
	double offset = 0.5 - 0.5 * (double)((N + 1) / 2 - N / 2);
	double delta = PI / (double)x_samps;
	double L = cicrate / runrate;
	double phs = 0.0;
	for (i = 0; i <= x_samps; i++)
	{
		a->xistion[i] = 0.5 * (cos (phs) + 1.0);
		phs += delta;
	}
	if ((tmp = DD * R * sin (PI * ft / R) / sin (PI * DD * ft)) < 0.0)
		tmp = -tmp;
	local_scale = scale / pow (tmp, Pairs);
	if (xtype == 0)
	{
		for (i = 0, ri = offset; i < u_samps; i++, ri += 1.0)
		{
			fn = ri / (L * (double)N);
			if (fn <= ft)
			{
				if (fn == 0.0) tmp = 1.0;
				else if ((tmp = DD * R * sin (PI * fn / R) / sin (PI * DD * fn)) < 0.0)
					tmp = -tmp;
				mag = pow (tmp, Pairs) * local_scale;
			}
			else
				mag *= (ft * ft * ft * ft) / (fn * fn * fn * fn);
			a->A[i] = mag;
		}
	}
	else if (xtype == 1)
	{
		for (i = 0, ri = offset; i < u_samps; i++, ri += 1.0)
		{
			fn = ri / (L *(double)N);
			if (i < c_samps)
			{
				if (fn == 0.0) tmp = 1.0;
				else if ((tmp = DD * R * sin (PI * fn / R) / sin (PI * DD * fn)) < 0.0)
					tmp = -tmp;
				mag = pow (tmp, Pairs) * local_scale;
				a->A[i] = mag;
			}
			else if ( i >= c_samps && i <= c_samps + x_samps)
				a->A[i] = mag * a->xistion[i - c_samps];
			else
				a->A[i] = 0.0;
		}
	}
	else if (xtype == 2)
	{
		for (i = 0, ri = offset; i < u_samps; i++, ri += 1.0)
		{
			fn = ri / (L * (double)N);
			if (fn <= ft)
			{
				if (fn == 0.0) tmp = 1.0;
				else if ((tmp = DD * R * sin(PI * fn / R) / sin(PI * DD * fn)) < 0.0)
					tmp = -tmp;
				mag = pow (tmp, Pairs) * local_scale;
			}
			else
				mag = 0.0;
			a->A[i] = mag;
		}
	}
	if (N & 1)
		for (i = u_samps, j = 2; i < N; i++, j++)
			a->A[i] = a->A[u_samps - j];
	else
		for (i = u_samps, j = 1; i < N; i++, j++)
			a->A[i] = a->A[u_samps - j];
	fsamp_exec (a->pfsamp, a->A, a->impulse, rtype, 1.0);
}

PORT
void SetTXACFIRRun (int channel, int run)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection(&ch[channel].csDSP);
	txa[channel].cfir.p->run = run;
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
int SetTXACFIRNC(int channel, int nc)
{
	int rc;
	CFIR a;
	if ((rc = check_filter_nc (channel, 1, nc)) != WDSP_OK)
		return rc;
	EnterCriticalSection(&ch[channel].csDSP);
	a = txa[channel].cfir.p;
	a->nc_req = nc;
	nc = fir_nc_for_size (a->nc_req, a->size);
	if (a->nc != nc)
	{
		a->nc = nc;
		decalc_cfir(a);
		calc_cfir(a);
	}
	LeaveCriticalSection(&ch[channel].csDSP);
	return WDSP_OK;
}

int getNc_cfir (CFIR a)
{
	return a->nc;
}

PORT
void SetTXACFIRCurve(int channel, int DD, int R, int Pairs, int runrate, int cicrate,
	double cutoff, int xtype, double xbw)
{
	if (!unit_open (channel, 1)) return;
	if (!is_finite (cutoff) || !is_finite (xbw))
		return;
	CFIR a = txa[channel].cfir.p;
	CFIRIMP b = a->pcfirimp;
	EnterCriticalSection(&ch[channel].csDSP);
	a->DD = DD;
	a->R = R;
	a->Pairs = Pairs;
	a->runrate = runrate;
	a->cicrate = cicrate;
	a->cutoff = cutoff;
	a->xtype = xtype;
	a->xbw = xbw;
	cfir_impulse (b, a->nc, a->DD, a->R, a->Pairs, a->runrate, a->cicrate,
		a->cutoff, a->xtype, a->xbw, 1, a->scale, a->wintype);
	setImpulse_fircore(a->p, b->impulse, 1);
	LeaveCriticalSection(&ch[channel].csDSP);
}