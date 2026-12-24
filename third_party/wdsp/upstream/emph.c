/*  emph.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2014, 2016, 2023, 2026 Warren Pratt, NR0V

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

#include "firmin.h"

typedef struct _emphp
{
	int run;
	int position;
	int size;
	int nc;
	int nc_req;
	int mp;
	double* in;
	double* out;
	int ctype;
	double f_low;
	double f_high;
	double g0;
	double g1;
	double scale;
	double rate;
	int wintype;
	FCIMP pfcimp;
	FIRCORE p;
} emphp, * EMPHP;

EMPHP create_emphp (int run, int position, int size, int nc, int mp, double* in, double* out, 
	int rate, int ctype, double f_low, double f_high)
{
	EMPHP a = (EMPHP) malloc0 (sizeof (emphp));
	a->run = run;
	a->position = position;
	a->size = size;
	a->nc_req = nc;
	a->nc = fir_nc_for_size (a->nc_req, a->size);
	a->mp = mp;
	a->in = in;
	a->out = out;
	a->rate = rate;
	a->ctype = ctype;
	a->f_low = f_low;
	a->f_high = f_high;
	a->wintype = 0;
	a->pfcimp = build_fcimp (a->nc, a->wintype);
	a->g0 = -20.0 * log10(a->f_high / a->f_low);
	a->g1 = 0.0;
	a->scale = 1.0 / (2.0 * a->size);
	exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0, a->g1, a->ctype, a->rate, a->scale, 0);
	a->p = create_fircore (a->size, a->in, a->out, a->nc, a->mp, 4, get_pfcpulse(a->pfcimp));
	return a;
}

void destroy_emphp (EMPHP a)
{
	destroy_fircore (a->p);
	teardown_fcimp (a->pfcimp);
	_aligned_free (a);
}

void flush_emphp (EMPHP a)
{
	flush_fircore (a->p);
}

void xemphp (EMPHP a, int position)
{
	if (a->run && a->position == position)
		xfircore (a->p);
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->size * sizeof (complex));
}

void setBuffers_emphp (EMPHP a, double* in, double* out)
{
	a->in = in;
	a->out = out;
	setBuffers_fircore (a->p, a->in, a->out);
}

void setSamplerate_emphp (EMPHP a, int rate)
{
	a->rate = rate;
	exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0, a->g1, a->ctype, a->rate, a->scale, 0);
	setImpulse_fircore (a->p, get_pfcpulse(a->pfcimp), 1);
}

void setSize_emphp (EMPHP a, int size)
{
	int nc = fir_nc_for_size (a->nc_req, size);
	a->size = size;
	a->scale = 1.0 / (2.0 * a->size);
	if (nc != a->nc)
	{
		a->nc = nc;
		teardown_fcimp (a->pfcimp);
		a->pfcimp = build_fcimp (a->nc, a->wintype);
		exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0, a->g1, a->ctype, a->rate, a->scale, 0);
		setSizeNc_fircore (a->p, a->size, a->nc, get_pfcpulse (a->pfcimp));
	}
	else
	{
		setSize_fircore (a->p, a->size);
		exec_fcimp(a->pfcimp, a->f_low, a->f_high, a->g0, a->g1, a->ctype, a->rate, a->scale, 0);
		setImpulse_fircore(a->p, get_pfcpulse(a->pfcimp), 1);
	}
}

PORT
void SetTXAFMEmphPosition (int channel, int position)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].preemph.p->position = position;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetTXAFMEmphMP (int channel, int mp)
{
	if (!unit_open (channel, 1)) return;
	EMPHP a;
	a = txa[channel].preemph.p;
	if (a->mp != mp)
	{
		a->mp = mp;
		setMp_fircore (a->p, a->mp);
	}
}

PORT
int SetTXAFMEmphNC (int channel, int nc)
{
	int rc;
	EMPHP a;
	if ((rc = check_filter_nc (channel, 1, nc)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csDSP);
	a = txa[channel].preemph.p;
	a->nc_req = nc;
	nc = fir_nc_for_size (a->nc_req, a->size);
	if (a->nc != nc)
	{
		a->nc = nc;
		teardown_fcimp(a->pfcimp);
		a->pfcimp = build_fcimp(a->nc, a->wintype);
		exec_fcimp(a->pfcimp, a->f_low, a->f_high, a->g0, a->g1, a->ctype, a->rate, a->scale, 0);
		setNc_fircore (a->p, a->nc, get_pfcpulse(a->pfcimp));
	}
	LeaveCriticalSection (&ch[channel].csDSP);
	return WDSP_OK;
}

int getNc_emphp (EMPHP a)
{
	return a->nc;
}

PORT
void SetTXAFMPreEmphFreqs (int channel, double low, double high)
{
	if (!unit_open (channel, 1)) return;
	EMPHP a;
	if (!is_finite (low) || !is_finite (high)) return;
	if (!(low > 0.0 && low < high)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	a = txa[channel].preemph.p;
	if (high > 0.5 * a->rate) high = 0.5 * a->rate;
	if (low >= high) { LeaveCriticalSection (&ch[channel].csDSP);  return; }
	if (a->f_low != low || a->f_high != high)
	{
		a->f_low = low;
		a->f_high = high;
		a->g0 = -20.0 * log10(a->f_high / a->f_low);
		a->g1 = 0.0;
		exec_fcimp(a->pfcimp, a->f_low, a->f_high, a->g0, a->g1, a->ctype, a->rate, a->scale, 0);
		setImpulse_fircore (a->p, get_pfcpulse(a->pfcimp), 1);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

void SetTXAFMPreEmphRun(int channel, int run)
{
	EMPHP a = txa[channel].preemph.p;
	a->run = run;
}

