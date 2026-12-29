/*  eq.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2016, 2017, 2025, 2026 Warren Pratt, NR0V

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

typedef struct _eqp
{
	int run;
	int size;
	int nc;
	int mp;
	double* in;
	double* out;
	int nfreqs;
	int max_freqs;
	double* F;
	double* G;
	int ctfmode;
	int wintype;
	double samplerate;
	EQIMP peqimp;
	double* impulse;
	FIRCORE p;
	int deg;
	CRITICAL_SECTION csEQ;
} eqp, *EQP;

static int eq_values_finite (int nfreqs, double* F, double* G)
{
	int i;
	if (!is_finite (G[0]))
		return 0;
	for (i = 1; i <= nfreqs; i++)
		if (!is_finite (F[i]) || !is_finite (G[i]))
			return 0;
	return 1;
}

typedef struct _eqimp
{
	int nfreqs;
	int nc;
	int wintype;
	int max_freqs;
	double* fp;
	double* gp;
	double* A;
	double* sary;
	NURBS pnurbs;
	FSAMP pfsamp;
} eqimp, *EQIMP;

EQIMP create_eqimp(int nfreqs, int nc, int wintype, int max_freqs)
{
	EQIMP a = (EQIMP)malloc0(sizeof(eqimp));
	a->nfreqs = nfreqs;
	a->nc = nc;
	a->wintype = wintype;
	a->max_freqs = max_freqs;
	a->fp = (double*)malloc0((a->max_freqs + 2) * sizeof(double));
	a->gp = (double*)malloc0((a->max_freqs + 2) * sizeof(double));
	a->A  = (double*)malloc0((a->nc / 2 + 1) * sizeof(double));
	a->sary = (double*)malloc0(2 * a->max_freqs * sizeof(double));
	a->pnurbs = create_nurbs(nfreqs - 1, 3, 0, 0, 1024,
		EQ_MAXIMUM_CONTROL_POINTS,
		EQ_MAXIMUM_DEGREE,
		EQ_MAXIMUM_U_VALUES,
		EQ_MAXIMUM_FPTS);
	a->pfsamp = create_fsamp(a->nc, a->wintype);
	return a;
}

void destroy_eqimp(EQIMP a)
{
	destroy_fsamp(a->pfsamp);
	destroy_nurbs(a->pnurbs);
	_aligned_free(a->sary);
	_aligned_free(a->A);
	_aligned_free(a->gp);
	_aligned_free(a->fp);
	_aligned_free(a);
}

static void setWintype_eqimp (EQIMP a, int wintype)
{
	destroy_fsamp (a->pfsamp);
	a->wintype = wintype;
	a->pfsamp  = create_fsamp (a->nc, wintype);
}

static int eq_buildable (EQP a)
{
	NURBS b = a->peqimp->pnurbs;
	return a->deg == 0 || !checkSplineInputs (a->nfreqs, b->p, b->r, b->umethod, b->W);
}

#ifndef M_LN2_10
#define M_LN2_10 3.32192809488736234787
#endif

void eq_impulse (EQIMP a, int N, int nfreqs, double* F, double* G, 
	double samplerate, double scale, int ctfmode, int wintype, int deg, 
	double* impulse)
{
	NURBS pnurbs = a->pnurbs;
	FSAMP pfsamp = a->pfsamp;
	double* fp = a->fp;
	double* gp = a->gp;
	double* A  = a->A;
	double* sary = a->sary;
	double gpreamp, f, frac;
	int i, j, k;
	int mid, low, high;
	fp[0] = 0.0;
	fp[nfreqs + 1] = 1.0;
	gpreamp = G[0];
	for (i = 1; i <= nfreqs; i++)
	{
		fp[i] = 2.0 * F[i] / samplerate;
		if (fp[i] < 0.0) fp[i] = 0.0;
		if (fp[i] > 1.0) fp[i] = 1.0;
		gp[i] = G[i];
	}
	for (i = 1, j = 0; i <= nfreqs; i++, j+=2)
	{
		sary[j + 0] = fp[i];
		sary[j + 1] = gp[i];
	}
	qsort (sary, nfreqs, 2 * sizeof (double), compare_double);
	for (i = 1, j = 0; i <= nfreqs; i++, j+=2)
	{
		fp[i] = sary[j + 0];
		gp[i] = sary[j + 1];
	}
	gp[0] = gp[1];
	gp[nfreqs + 1] = gp[nfreqs];
	mid = N / 2;
	low = (int)(fp[1] * mid);
	high = (int)(fp[nfreqs] * mid + 0.5);
	if (!(N & 1) && low  > mid - 1) low  = mid - 1;
	if (!(N & 1) && high > mid - 1) high = mid - 1;
	if (deg == 0)
	{
		j = 0;
		if (N & 1)
		{
			for (i = 0; i <= mid; i++)
			{
				f = (double)i / (double)mid;
				while (f > fp[j + 1]) j++;
				// AetherSDR patch 26: two points at one frequency (a control
				// point at 0 Hz meets fp[0]) span zero width; take the upper
				// point instead of dividing 0 by 0.
				frac = (fp[j + 1] > fp[j]) ? (f - fp[j]) / (fp[j + 1] - fp[j]) : 1.0;
				A[i] = exp2 (M_LN2_10 * 0.05 * (frac * gp[j + 1] + (1.0 - frac) * gp[j] + gpreamp)) * scale;
			}
		}
		else
		{
			for (i = 0; i < mid; i++)
			{
				f = (double)i / (double)mid;
				while (f > fp[j + 1]) j++;
				// AetherSDR patch 26: two points at one frequency (a control
				// point at 0 Hz meets fp[0]) span zero width; take the upper
				// point instead of dividing 0 by 0.
				frac = (fp[j + 1] > fp[j]) ? (f - fp[j]) / (fp[j + 1] - fp[j]) : 1.0;
				A[i] = exp2 (M_LN2_10 * 0.05 * (frac * gp[j + 1] + (1.0 - frac) * gp[j] + gpreamp)) * scale;
			}
		}
	}
	else
	{
		if (pnurbs != NULL)
		{	
			pnurbs->n = nfreqs - 1;
			pnurbs->p = deg;
			pnurbs->fpts = high - low + 1;
			if (pnurbs->n    >= EQ_MAXIMUM_CONTROL_POINTS  ||
				pnurbs->p    >  EQ_MAXIMUM_DEGREE          ||
				pnurbs->upts >  EQ_MAXIMUM_U_VALUES        ||
				pnurbs->fpts >  EQ_MAXIMUM_FPTS)           return;
			for (i = 0, j = 1; j <= nfreqs; i += 2, j++)
			{
				pnurbs->CP[i + 0] = fp[j];
				pnurbs->CP[i + 1] = gp[j];
			}
			BuildSplineGrid(pnurbs->n, pnurbs->p, pnurbs->r, pnurbs->umethod, pnurbs->U, pnurbs->CP, pnurbs->W, pnurbs->upts,
				pnurbs->Xs, pnurbs->Ys, pnurbs->Uout, pnurbs->fpts,
				(double)low / (double)mid, 1.0 / (double)mid,
				pnurbs->Xf, pnurbs->Yf);
			for (i = low, j = 0; i <= high; i++, j++)
			{
				A[i] = exp2 (M_LN2_10 * 0.05 * (pnurbs->Yf[j] + gpreamp)) * scale;
			}
		}
	}
	switch (ctfmode)
	{
		double lowmag, highmag, flow4, fhigh4;
		case 1:
		{
			double alow  = exp2 (M_LN2_10 * 0.05 * (gp[1] + gpreamp)) * scale;
			double ahigh = exp2 (M_LN2_10 * 0.05 * (gp[nfreqs] + gpreamp)) * scale;
			for (k = 0; k < low; k++)
				A[k] = alow;
			for (k = high + 1; k < ((N & 1) ? mid + 1 : mid); k++)
				A[k] = ahigh;
			break;
		}
		case 0:
		default:
			if (N & 1)
			{
				lowmag = A[low];
				highmag = A[high];
				flow4 = pow ((double)low / (double)mid, 4.0);
				fhigh4 = pow ((double)high / (double)mid, 4.0);
				k = low;
				while (--k >= 0)
				{
					f = (double)k / (double)mid;
					lowmag *= (f * f * f * f) / flow4;
					if (lowmag < 1.0e-100) lowmag = 1.0e-100;
					A[k] = lowmag;
				}
				k = high;
				while (++k <= mid)
				{
					f = (double)k / (double)mid;
					highmag *= fhigh4 / (f * f * f * f);
					if (highmag < 1.0e-100) highmag = 1.0e-100;
					A[k] = highmag;
				}
			}
			else
			{
				lowmag = A[low];
				highmag = A[high];
				flow4 = pow ((double)low / (double)mid, 4.0);
				fhigh4 = pow ((double)high / (double)mid, 4.0);
				k = low;
				while (--k >= 0)
				{
					f = (double)k / (double)mid;
					lowmag *= (f * f * f * f) / flow4;
					if (lowmag < 1.0e-100) lowmag = 1.0e-100;
					A[k] = lowmag;
				}
				k = high;
				while (++k < mid)
				{
					f = (double)k / (double)mid;
					highmag *= fhigh4 / (f * f * f * f);
					if (highmag < 1.0e-100) highmag = 1.0e-100;
					A[k] = highmag;
				}
			}
			break;
	}
	fsamp_exec (pfsamp, A, impulse, 1, 1.0);
	return;
}


EQP create_eqp (int run, int size, int nc, int mp, double *in, double *out, 
	int nfreqs, double* F, double* G, int ctfmode, int wintype, int samplerate)
{
	EQP a = (EQP) malloc0 (sizeof (eqp));
	a->run = run;
	a->size = size;
	a->nc = nc;
	a->mp = mp;
	a->in = in;
	a->out = out;
	a->nfreqs = nfreqs;
	a->max_freqs = EQ_MAXIMUM_CONTROL_POINTS;
	a->F = (double *) malloc0 ((a->max_freqs + 1) * sizeof (double));
	a->G = (double *) malloc0 ((a->max_freqs + 1) * sizeof (double));
	memcpy (a->F, F, (nfreqs + 1) * sizeof (double));
	memcpy (a->G, G, (nfreqs + 1) * sizeof (double));
	a->ctfmode = ctfmode;
	a->wintype = wintype;
	a->samplerate = (double)samplerate;
	a->deg = 0;
	InitializeCriticalSection (&a->csEQ);
	a->peqimp = create_eqimp(a->nfreqs, a->nc, a->wintype, a->max_freqs);
	a->impulse = (double*) malloc0 (a->nc * sizeof (complex));
	eq_impulse (a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate, 
		1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, 
		a->impulse);
	a->p = create_fircore (a->size, a->in, a->out, a->nc, a->mp, 4, a->impulse);
	return a;
}

void destroy_eqp (EQP a)
{
	destroy_fircore (a->p);
	_aligned_free (a->impulse);
	destroy_eqimp(a->peqimp);
	DeleteCriticalSection (&a->csEQ);
	if (a->G) _aligned_free (a->G);
	if (a->F) _aligned_free (a->F);
	_aligned_free (a);
}

void flush_eqp (EQP a)
{
	flush_fircore (a->p);
}

void xeqp (EQP a)
{
	if (a->run)
		xfircore (a->p);
	else
		memcpy (a->out, a->in, a->size * sizeof (complex));
}

void setBuffers_eqp (EQP a, double* in, double* out)
{
	EnterCriticalSection (&a->csEQ);
	a->in = in;
	a->out = out;
	setBuffers_fircore (a->p, a->in, a->out);
	LeaveCriticalSection (&a->csEQ);
}

void setSamplerate_eqp (EQP a, int rate)
{
	EnterCriticalSection (&a->csEQ);
	a->samplerate = rate;
	eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
		1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, 
		a->impulse);
	setImpulse_fircore (a->p, a->impulse, 1);
	LeaveCriticalSection (&a->csEQ);
}

void setSize_eqp (EQP a, int size)
{
	EnterCriticalSection (&a->csEQ);
	a->size = size;
	setSize_fircore (a->p, a->size);
	eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
		1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, 
		a->impulse);
	setImpulse_fircore (a->p, a->impulse, 1);
	LeaveCriticalSection (&a->csEQ);
}

int* getRunPtr_eqp (EQP a)
{
	return &a->run;
}

PORT
void SetRXAEQRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	rxa[channel].eqp.p->run = run;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXAEQNC (int channel, int nc)
{
	return;
}

PORT
void SetRXAEQMP (int channel, int mp)
{
	return;
}

PORT
void SetRXAEQProfile (int channel, int nfreqs, double* F, double* G)
{
	if (!unit_open (channel, 0)) return;
	EQP a = rxa[channel].eqp.p;
	if (nfreqs < 2 || nfreqs > a->max_freqs || F == 0 || G == 0)
		return;
	if (!eq_values_finite (nfreqs, F, G))
		return;
	EnterCriticalSection (&a->csEQ);
	a->nfreqs = nfreqs;
	memcpy (a->F, F, (nfreqs + 1) * sizeof (double));
	memcpy (a->G, G, (nfreqs + 1) * sizeof (double));
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetRXAEQCtfmode (int channel, int mode)
{
	if (!unit_open (channel, 0)) return;
	EQP a = rxa[channel].eqp.p;
	EnterCriticalSection (&a->csEQ);
	a->ctfmode = mode;
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetRXAEQWintype (int channel, int wintype)
{
	if (!unit_open (channel, 0)) return;
	EQP a = rxa[channel].eqp.p;
	EnterCriticalSection (&ch[channel].csDSP);
	EnterCriticalSection (&a->csEQ);
	a->wintype = wintype;
	setWintype_eqimp (a->peqimp, wintype);
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXAGrphEQ (int channel, int *rxeq)
{
	if (!unit_open (channel, 0)) return;
	EQP a = rxa[channel].eqp.p;
	EnterCriticalSection (&a->csEQ);
	a->nfreqs = 4;
	a->F[1] =  150.0;
	a->F[2] =  400.0;
	a->F[3] = 1500.0;
	a->F[4] = 6000.0;
	a->G[0] = (double)rxeq[0];
	a->G[1] = (double)rxeq[1];
	a->G[2] = (double)rxeq[1];
	a->G[3] = (double)rxeq[2];
	a->G[4] = (double)rxeq[3];
	a->ctfmode = 0;
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetRXAGrphEQ10 (int channel, int *rxeq)
{
	if (!unit_open (channel, 0)) return;
	int i;
	EQP a = rxa[channel].eqp.p;
	EnterCriticalSection (&a->csEQ);
	a->nfreqs = 10;
	a->F[1]  =    32.0;
	a->F[2]  =    63.0;
	a->F[3]  =   125.0;
	a->F[4]  =   250.0;
	a->F[5]  =   500.0;
	a->F[6]  =  1000.0;
	a->F[7]  =  2000.0;
	a->F[8]  =  4000.0;
	a->F[9]  =  8000.0;
	a->F[10] = 16000.0;
	for (i = 0; i <= a->nfreqs; i++)
		a->G[i] = (double)rxeq[i];
	a->ctfmode = 0;
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetRXAEQCurve (int channel, int deg, int r, int umethod)
{
	if (!unit_open (channel, 0)) return;
	EQP a = rxa[channel].eqp.p;
	NURBS b = a->peqimp->pnurbs;
	EnterCriticalSection (&a->csEQ);
	a->deg = deg;
	b->p = deg;
	b->r = r;
	if (umethod == 0 || umethod == 1) b->umethod = umethod;
	else b->umethod = 0;
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetRXAEQWeights (int channel, int nfreq, double* weights)
{
	if (!unit_open (channel, 0)) return;
	EQP a = rxa[channel].eqp.p;
	NURBS b = a->peqimp->pnurbs;
	if (nfreq < 0 || nfreq > b->max_cp || weights == 0)
		return;
	if (checkSplineWeights (nfreq, weights))
		return;
	EnterCriticalSection (&a->csEQ);
	for (int i = 0; i < nfreq; i++)
		b->W[i] = weights[i];
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void GetRXAEQDraw (int channel, double* X, double* Y)
{
	if (!unit_open (channel, 0)) return;
	EQP a = rxa[channel].eqp.p;
	NURBS b = a->peqimp->pnurbs;
	EnterCriticalSection (&a->csEQ);
	memcpy (X, b->Xs, b->upts * sizeof(double));
	memcpy (Y, b->Ys, b->upts * sizeof(double));
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetTXAEQRun (int channel, int run)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].eqp.p->run = run;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetTXAEQNC (int channel, int nc)
{
	return;
}

PORT
void SetTXAEQMP (int channel, int mp)
{
	return;
}

PORT
void SetTXAEQProfile (int channel, int nfreqs, double* F, double* G)
{
	if (!unit_open (channel, 1)) return;
	EQP a = txa[channel].eqp.p;
	if (nfreqs < 2 || nfreqs > a->max_freqs || F == 0 || G == 0)
		return;
	if (!eq_values_finite (nfreqs, F, G))
		return;
	EnterCriticalSection (&a->csEQ);
	a->nfreqs = nfreqs;
	memcpy (a->F, F, (nfreqs + 1) * sizeof (double));
	memcpy (a->G, G, (nfreqs + 1) * sizeof (double));
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetTXAEQCtfmode (int channel, int mode)
{
	if (!unit_open (channel, 1)) return;
	EQP a = txa[channel].eqp.p;
	EnterCriticalSection (&a->csEQ);
	a->ctfmode = mode;
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetTXAEQWintype (int channel, int wintype)
{
	if (!unit_open (channel, 1)) return;
	EQP a = txa[channel].eqp.p;
	EnterCriticalSection (&ch[channel].csDSP);
	EnterCriticalSection (&a->csEQ);
	a->wintype = wintype;
	setWintype_eqimp (a->peqimp, wintype);
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetTXAGrphEQ (int channel, int *txeq)
{
	if (!unit_open (channel, 1)) return;
	EQP a = txa[channel].eqp.p;
	EnterCriticalSection (&a->csEQ);
	a->nfreqs = 4;
	a->F[1] =  150.0;
	a->F[2] =  400.0;
	a->F[3] = 1500.0;
	a->F[4] = 6000.0;
	a->G[0] = (double)txeq[0];
	a->G[1] = (double)txeq[1];
	a->G[2] = (double)txeq[1];
	a->G[3] = (double)txeq[2];
	a->G[4] = (double)txeq[3];
	a->ctfmode = 0;
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetTXAGrphEQ10 (int channel, int *txeq)
{
	if (!unit_open (channel, 1)) return;
	int i;
	EQP a = txa[channel].eqp.p;
	EnterCriticalSection (&a->csEQ);
	a->nfreqs = 10;
	a->F[1]  =    32.0;
	a->F[2]  =    63.0;
	a->F[3]  =   125.0;
	a->F[4]  =   250.0;
	a->F[5]  =   500.0;
	a->F[6]  =  1000.0;
	a->F[7]  =  2000.0;
	a->F[8]  =  4000.0;
	a->F[9]  =  8000.0;
	a->F[10] = 16000.0;
	for (i = 0; i <= a->nfreqs; i++)
		a->G[i] = (double)txeq[i];
	a->ctfmode = 0;
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetTXAEQCurve (int channel, int deg, int r, int umethod)
{
	if (!unit_open (channel, 1)) return;
	EQP a = txa[channel].eqp.p;
	NURBS b = a->peqimp->pnurbs;
	EnterCriticalSection (&a->csEQ);
	a->deg = deg;
	b->p = deg;
	b->r = r;
	if (umethod == 0 || umethod == 1) b->umethod = umethod;
	else b->umethod = 0;
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void SetTXAEQWeights (int channel, int nfreq, double* weights)
{
	if (!unit_open (channel, 1)) return;
	EQP a = txa[channel].eqp.p;
	NURBS b = a->peqimp->pnurbs;
	if (nfreq < 0 || nfreq > b->max_cp || weights == 0)
		return;
	if (checkSplineWeights (nfreq, weights))
		return;
	EnterCriticalSection (&a->csEQ);
	for (int i = 0; i < nfreq; i++)
		b->W[i] = weights[i];
	if (eq_buildable (a))
	{
		eq_impulse(a->peqimp, a->nc, a->nfreqs, a->F, a->G, a->samplerate,
			1.0 / (2.0 * a->size), a->ctfmode, a->wintype, a->deg, a->impulse);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	LeaveCriticalSection (&a->csEQ);
}

PORT
void GetTXAEQDraw (int channel, double* X, double* Y)
{
	if (!unit_open (channel, 1)) return;
	EQP a = txa[channel].eqp.p;
	NURBS b = a->peqimp->pnurbs;
	EnterCriticalSection (&a->csEQ);
	memcpy(X, b->Xs, b->upts * sizeof(double));
	memcpy(Y, b->Ys, b->upts * sizeof(double));
	LeaveCriticalSection (&a->csEQ);
}
