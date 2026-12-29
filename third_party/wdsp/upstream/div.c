/*  div.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2014, 2026 Warren Pratt, NR0V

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

#define MAX_NR	(8)
#define DIV_LEGACY	(2048)

typedef struct _div
{
	int run;
	int nr;							// number of receivers to mix
	int size;						// size of input/output buffers
	double **in;					// input buffers
	double *out;					// output buffer
	int output;						// which rcvr to output; ==nr for mix
	double *Irotate;
	double *Qrotate;
	double *Icur;
	double *Qcur;
	double *Iauto;
	double *Qauto;
	int primed;
	int anull_id;
	int use_auto;
	CRITICAL_SECTION cs_update;
	double *legacy[MAX_NR + 1];					// legacy buffer
} mdiv, *MDIV;

static int div_nr (int nr)
{
	if (nr < 1) return 1;
	if (nr > MAX_NR) return MAX_NR;
	return nr;
}

static MDIV create_div (int run, int nr, int size, double **in, double *out)
{
	int i;
	MDIV a = (MDIV) malloc0 (sizeof (mdiv));
	a->run = run;
	a->nr = div_nr (nr);
	a->size = size;
	a->out = out;
	a->in = (double **) malloc0 ( MAX_NR * sizeof (double *));
	if (in != 0)
		for (i = 0; i < a->nr; i++) a->in[i] = in[i];
	a->Irotate = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Qrotate = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Icur  = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Qcur  = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Iauto = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Qauto = (double *) malloc0 (MAX_NR * sizeof (double));
	a->primed = 0;
	a->anull_id = -1;
	a->use_auto = 0;
	InitializeCriticalSectionAndSpinCount (&a->cs_update, 2500);
	for (i = 0; i < MAX_NR + 1; i++)
		a->legacy[i] = (double *) malloc0 (DIV_LEGACY * sizeof (complex));
	return a;
}

static void destroy_div (MDIV a)
{
	int i;
	DeleteCriticalSection (&a->cs_update);
	for (i = 0; i < MAX_NR + 1; i++)
		_aligned_free (a->legacy[i]);
	_aligned_free (a->Qauto);
	_aligned_free (a->Iauto);
	_aligned_free (a->Qcur);
	_aligned_free (a->Icur);
	_aligned_free (a->Qrotate);
	_aligned_free (a->Irotate);
	_aligned_free (a->in);
	_aligned_free (a);
}

static void flush_div (MDIV a)
{
	EnterCriticalSection (&a->cs_update);
	a->primed = 0;
	LeaveCriticalSection (&a->cs_update);
}

static void xdiv (MDIV a)
{
	EnterCriticalSection (&a->cs_update);
	if (a->run)
	{
		if (a->output != a->nr)
		{
			int k = (a->output < a->nr) ? a->output : 0;
			if (a->out != a->in[k])
				memcpy (a->out, a->in[k], a->size * sizeof (complex));
			a->primed = 0;
		}
		else
		{
			int i, j;
			double I, Q;
			double *Itgt = a->use_auto ? a->Iauto : a->Irotate;
			double *Qtgt = a->use_auto ? a->Qauto : a->Qrotate;
			if (!a->primed)
			{
				memcpy (a->Icur, Itgt, a->nr * sizeof (double));
				memcpy (a->Qcur, Qtgt, a->nr * sizeof (double));
				a->primed = 1;
			}
			memset (a->out, 0, a->size * sizeof (complex));
			for (i = 0; i < a->nr; i++)
			{
				if (Itgt[i] == a->Icur[i] && Qtgt[i] == a->Qcur[i])
				{
					double Ir = a->Icur[i], Qr = a->Qcur[i];
					for (j = 0; j < a->size; j++)
					{
						I = a->in[i][2 * j + 0];
						Q = a->in[i][2 * j + 1];
						a->out[2 * j + 0] += Ir * I - Qr * Q;
						a->out[2 * j + 1] += Ir * Q + Qr * I;
					}
				}
				else
				{
					double dI = (Itgt[i] - a->Icur[i]) / (double)a->size;
					double dQ = (Qtgt[i] - a->Qcur[i]) / (double)a->size;
					for (j = 0; j < a->size; j++)
					{
						double Ir = a->Icur[i] + (double)(j + 1) * dI;
						double Qr = a->Qcur[i] + (double)(j + 1) * dQ;
						I = a->in[i][2 * j + 0];
						Q = a->in[i][2 * j + 1];
						a->out[2 * j + 0] += Ir * I - Qr * Q;
						a->out[2 * j + 1] += Ir * Q + Qr * I;
					}
					a->Icur[i] = Itgt[i];
					a->Qcur[i] = Qtgt[i];
				}
			}
		}
	}
	else
	{
		if (a->out != a->in[0])
			memcpy (a->out, a->in[0], a->size * sizeof (complex));
		a->primed = 0;
	}
	LeaveCriticalSection (&a->cs_update);
}


#define MAX_EXT_DIVS	(2)
static __declspec (align (16)) MDIV pdiv[MAX_EXT_DIVS];

static MDIV div_ext (int id)
{
	if (id < 0 || id >= MAX_EXT_DIVS) return 0;
	return pdiv[id];
}

PORT
void create_divEXT (int id, int run, int nr, int size)
{
	if (id < 0 || id >= MAX_EXT_DIVS) return;
	if (pdiv[id]) destroy_div (pdiv[id]);
	pdiv[id] = create_div (run, nr, size, 0, 0);
}

PORT
void destroy_divEXT (int id)
{
	MDIV a = div_ext (id);
	if (!a) return;
	destroy_div (a);
	pdiv[id] = 0;
}

PORT
void flush_divEXT (int id)
{
	MDIV a = div_ext (id);
	if (a) flush_div (a);
}

PORT
void xdivEXT (int id, int nsamples, double **in, double *out)
{
	int i;
	MDIV a = div_ext (id);
	if (!a || nsamples < 1) return;
	EnterCriticalSection (&a->cs_update);
	a->size = nsamples;
	a->out = out;
	for (i = 0; i < a->nr; i++) a->in[i] = in[i];
	if (a->anull_id >= 0 && anull_active (a->anull_id, a->nr))
	{
		anull_feed (a->anull_id, a->nr, nsamples, in);
		a->use_auto = anull_weights (a->anull_id, a->nr, a->Iauto, a->Qauto);
	}
	else
		a->use_auto = 0;
	xdiv (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVRun (int id, int run)
{
	MDIV a = div_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->run = run;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVBuffsize (int id, int size)
{
	MDIV a = div_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->size = size;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVNr (int id, int nr)
{
	MDIV a = div_ext (id);
	if (!a || nr < 1 || nr > MAX_NR) return;
	EnterCriticalSection (&a->cs_update);
	a->nr = nr;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVOutput (int id, int output)
{
	MDIV a = div_ext (id);
	if (!a || output < 0 || output > MAX_NR) return;
	EnterCriticalSection (&a->cs_update);
	a->output = output;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVRotate (int id, int nr, double *Irotate, double *Qrotate)
{
	MDIV a = div_ext (id);
	if (!a || nr < 1) return;
	if (nr > MAX_NR) nr = MAX_NR;
	EnterCriticalSection (&a->cs_update);
	memcpy (a->Irotate, Irotate, nr * sizeof (double));
	memcpy (a->Qrotate, Qrotate, nr * sizeof (double));
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVAutoNull (int id, int anull_id)
{
	MDIV a = div_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->anull_id = (anull_id >= 0 && anull_id < MAX_EXT_ANULLS) ? anull_id : -1;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void xdivEXTF (int id, int size, float **input, float *Iout, float *Qout)
{
	int i, j, done, n;
	double *lout;
	MDIV a = div_ext (id);
	if (!a || size < 1) return;
	EnterCriticalSection (&a->cs_update);
	lout = a->legacy[MAX_NR];
	for (done = 0; done < size; done += n)
	{
		n = size - done;
		if (n > DIV_LEGACY) n = DIV_LEGACY;
		a->size = n;
		for (i = 0; i < (a->run ? a->nr : 1); i++)
		{
			for (j = 0; j < n; j++)
			{
				a->legacy[i][2 * j + 0] = (double)input[2 * i + 0][done + j];
				a->legacy[i][2 * j + 1] = (double)input[2 * i + 1][done + j];
			}
			a->in[i] = a->legacy[i];
		}
		a->out = lout;
		xdiv (a);
		for (j = 0; j < n; j++)
		{
			Iout[done + j] = (float)lout[2 * j + 0];
			Qout[done + j] = (float)lout[2 * j + 1];
		}
	}
	LeaveCriticalSection (&a->cs_update);
}