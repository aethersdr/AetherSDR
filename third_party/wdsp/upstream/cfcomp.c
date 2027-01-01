/*  cfcomp.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2017, 2021, 2026 Warren Pratt, NR0V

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

typedef struct _cfcomp
{
	int run;
	int position;
	int bsize;
	double* in;
	double* out;
	int fsize;
	int ovrlp;
	int incr;
	double* window;
	int iasize;
	double* inaccum;
	double* forfftin;
	double* forfftout;
	int msize;
	double* cmask;
	double* mask;
	int mask_ready;
	double* cfc_gain;
	double* revfftin;
	double* revfftout;
	double** save;
	int oasize;
	double* outaccum;
	double rate;
	int wintype;
	double pregain;
	double postgain;
	int nsamps;
	int iainidx;
	int iaoutidx;
	int init_oainidx;
	int oainidx;
	int oaoutidx;
	int saveidx;
	fftw_plan Rfor;
	fftw_plan Rrev;

	int comp_method;
	int max_freqs;
	int nfreqsG;
	int nfreqsE;
	double* Fg;
	double* Fe;
	double* G;
	double* E;
	double* fpG;
	double* fpE;
	double* gp;
	double* ep;
	double* comp;
	double precomp;
	double precomplin;
	double* peq;
	int peq_run;
	double prepeq;
	double prepeqlin;
	double winfudge;
	double* saryG;
	double* saryE;

	double gain;
	double mtau;
	double mmult;
	double dtau;
	double dmult;
	double* delta;

	int gdeg;
	int edeg;
	NURBS png;
	NURBS pne;

}cfcomp, *CFCOMP;

static void calc_cfcwindow (CFCOMP a)
{
	int i;
	double arg0, arg1, cgsum, igsum, coherent_gain, inherent_power_gain, wmult;
	switch (a->wintype)
	{
	case 0:
		arg0 = 2.0 * PI / (double)a->fsize;
		cgsum = 0.0;
		igsum = 0.0;
		for (i = 0; i < a->fsize; i++)
		{
			a->window[i] = sqrt (hamming (cos((double)i * arg0)));
			cgsum += a->window[i];
			igsum += a->window[i] * a->window[i];
		}
		coherent_gain = cgsum / (double)a->fsize;
		inherent_power_gain = igsum / (double)a->fsize;
		wmult = 1.0 / sqrt (inherent_power_gain);
		for (i = 0; i < a->fsize; i++)
			a->window[i] *= wmult;
		a->winfudge = sqrt (1.0 / coherent_gain);
		break;
	case 1:
		arg0 = 2.0 * PI / (double)a->fsize;
		cgsum = 0.0;
		igsum = 0.0;
		for (i = 0; i < a->fsize; i++)
		{
			arg1 = cos(arg0 * (double)i);
			a->window[i] = sqrt (blackman_harris_4 (arg1));
			cgsum += a->window[i];
			igsum += a->window[i] * a->window[i];
		}
		coherent_gain = cgsum / (double)a->fsize;
		inherent_power_gain = igsum / (double)a->fsize;
		wmult = 1.0 / sqrt (inherent_power_gain);
		for (i = 0; i < a->fsize; i++)
			a->window[i] *= wmult;
		a->winfudge = sqrt (1.0 / coherent_gain);
		break;
	}
}

#ifndef M_LN2_10
#define M_LN2_10 3.32192809488736234787
#endif

static void calc_compG (CFCOMP a)
{
	int i, j;
	double f, frac, fincr, fmax;
	NURBS bg = a->png;
	a->precomplin = pow (10.0, 0.05 * a->precomp);
	fmax = 0.5 * a->rate;
	for (i = 0; i < a->nfreqsG; i++)
	{
		a->Fg[i] = max (a->Fg[i], 0.0);
		a->Fg[i] = min (a->Fg[i], fmax);
		a->G[i] = max (a->G[i], 0.0);
	}
	for (i = 0; i < a->nfreqsG; i++)
	{
		a->saryG[2 * i + 0] = a->Fg[i];
		a->saryG[2 * i + 1] = a->G[i];
	}
	qsort (a->saryG, a->nfreqsG, 2 * sizeof (double), compare_double);
	for (i = 0; i < a->nfreqsG; i++)
	{
		a->Fg[i] = a->saryG[2 * i + 0];
		a->G[i]  = a->saryG[2 * i + 1];
	}
	a->fpG[0] = 0.0;
	a->fpG[a->nfreqsG + 1] = fmax;
	a->gp[0] = a->G[0];
	a->gp[a->nfreqsG + 1] = a->G[a->nfreqsG - 1];
	for (i = 0, j = 1; i < a->nfreqsG; i++, j++)
	{
		a->fpG[j] = a->Fg[i];
		a->gp[j] = a->G[i];
	}
	fincr = a->rate / (double)a->fsize;
	if (a->gdeg == 0)
	{
		for (i = 0, j = 0; i < a->msize; i++)
		{
			f = fincr * (double)i;
			while (f >= a->fpG[j + 1] && j < a->nfreqsG) j++;
			frac = (a->fpG[j + 1] > a->fpG[j]) ? (f - a->fpG[j]) / (a->fpG[j + 1] - a->fpG[j]) : 0.0;
			a->comp[i] = exp2(M_LN2_10 * 0.05 * (frac * a->gp[j + 1] + (1.0 - frac) * a->gp[j]));
			a->cfc_gain[i] = a->precomplin * a->comp[i];
		}
	}
	else
	{
		int low = 0, high = 0;
		double g_low  = exp2(M_LN2_10 * 0.05 * a->gp[0]);
		double g_high = exp2(M_LN2_10 * 0.05 * a->gp[a->nfreqsG + 1]);
		i = 0;
		f = 0.0;
		while (f <= a->fpG[1])
		{
			a->comp[i] = g_low;
			a->cfc_gain[i] = a->precomplin * a->comp[i];
			f += fincr;
			low = ++i;
		}
		i = a->msize - 1;
		f = a->fpG[a->nfreqsG + 1];
		while (f >= a->fpG[a->nfreqsG])
		{
			a->comp[i] = g_high;
			a->cfc_gain[i] = a->precomplin * a->comp[i];
			f -= fincr;
			high = --i;
		}
		bg->fpts = high - low + 1;
		bg->n = a->nfreqsG - 1;
		bg->p = a->gdeg;
		if (bg->n >= bg->max_cp || bg->p > bg->max_p ||
			bg->upts > bg->max_upts || bg->fpts > bg->max_fpts) return;
		for (i = 0, j = 1; j <= a->nfreqsG; i += 2, j++)
		{
			bg->CP[i + 0] = a->fpG[j];
			bg->CP[i + 1] = a->gp[j];
		}
		BuildSplineGrid (bg->n, bg->p, bg->r, bg->umethod, bg->U, bg->CP, bg->W, bg->upts,
			bg->Xs, bg->Ys, bg->Uout, bg->fpts, fincr * (double)low, fincr, bg->Xf, bg->Yf);
		for (i = low, j = 0; i <= high; i++, j++)
		{
			a->comp[i] = exp2(M_LN2_10 * 0.05 * bg->Yf[j]);
			a->cfc_gain[i] = a->precomplin * a->comp[i];
		}
	}
}

static void calc_compE(CFCOMP a)
{
	int i, j;
	double f, frac, fincr, fmax;
	NURBS be = a->pne;
	a->prepeqlin = pow(10.0, 0.05 * a->prepeq);
	fmax = 0.5 * a->rate;
	for (i = 0; i < a->nfreqsE; i++)
	{
		a->Fe[i] = max(a->Fe[i], 0.0);
		a->Fe[i] = min(a->Fe[i], fmax);
	}
	for (i = 0; i < a->nfreqsE; i++)
	{
		a->saryE[2 * i + 0] = a->Fe[i];
		a->saryE[2 * i + 1] = a->E[i];
	}
	qsort(a->saryE, a->nfreqsE, 2 * sizeof(double), compare_double);
	for (i = 0; i < a->nfreqsE; i++)
	{
		a->Fe[i] = a->saryE[2 * i + 0];
		a->E[i]  = a->saryE[2 * i + 1];
	}
	a->fpE[0] = 0.0;
	a->fpE[a->nfreqsE + 1] = fmax;
	a->ep[0] = a->E[0];
	a->ep[a->nfreqsE + 1] = a->E[a->nfreqsE - 1];
	for (i = 0, j = 1; i < a->nfreqsE; i++, j++)
	{
		a->fpE[j] = a->Fe[i];
		a->ep[j] = a->E[i];
	}
	fincr = a->rate / (double)a->fsize;
	if (a->edeg == 0)
	{
		for (i = 0, j = 0; i < a->msize; i++)
		{
			f = fincr * (double)i;
			while (f >= a->fpE[j + 1] && j < a->nfreqsE) j++;
			frac = (a->fpE[j + 1] > a->fpE[j]) ? (f - a->fpE[j]) / (a->fpE[j + 1] - a->fpE[j]) : 0.0;
			a->peq[i] = exp2(M_LN2_10 * 0.05 * (frac * a->ep[j + 1] + (1.0 - frac) * a->ep[j]));
		}
	}
	else
	{
		int low = 0, high = 0;
		double e_low = exp2(M_LN2_10 * 0.05 * a->ep[0]);
		double e_high = exp2(M_LN2_10 * 0.05 * a->ep[a->nfreqsE + 1]);
		i = 0;
		f = 0.0;
		while (f <= a->fpE[1])
		{
			a->peq[i] = e_low;
			f += fincr;
			low = ++i;
		}
		i = a->msize - 1;
		f = a->fpE[a->nfreqsE + 1];
		while (f >= a->fpE[a->nfreqsE])
		{
			a->peq[i] = e_high;
			f -= fincr;
			high = --i;
		}
		be->fpts = high - low + 1;
		be->n = a->nfreqsE - 1;
		be->p = a->edeg;
		if (be->n >= be->max_cp || be->p > be->max_p ||
			be->upts > be->max_upts || be->fpts > be->max_fpts) return;
		for (i = 0, j = 1; j <= a->nfreqsE; i += 2, j++)
		{
			be->CP[i + 0] = a->fpE[j];
			be->CP[i + 1] = a->ep[j];
		}
		BuildSplineGrid (be->n, be->p, be->r, be->umethod, be->U, be->CP, be->W, be->upts,
			be->Xs, be->Ys, be->Uout, be->fpts, fincr * (double)low, fincr, be->Xf, be->Yf);
		for (i = low, j = 0; i <= high; i++, j++)
		{
			a->peq[i] = exp2(M_LN2_10 * 0.05 * be->Yf[j]);
		}
	}
}


static void calc_cfcomp(CFCOMP a)
{
	int i;
	a->incr = a->fsize / a->ovrlp;
	if (a->fsize > a->bsize && a->bsize <= a->incr)
		a->iasize = a->fsize;
	else
		a->iasize = a->bsize + a->fsize - a->incr;
	a->iainidx = 0;
	a->iaoutidx = 0;
	if (a->fsize > a->bsize)
	{
		if (a->bsize > a->incr)  a->oasize = a->bsize;
		else					 a->oasize = a->incr;
		a->oainidx = (a->fsize - a->bsize - a->incr) % a->oasize;
	}
	else
	{
		a->oasize = a->bsize;
		a->oainidx = a->fsize - a->incr;
	}
	a->init_oainidx = a->oainidx;
	a->oaoutidx = 0;
	a->msize = a->fsize / 2 + 1;
	a->window    = (double *)malloc0 (a->fsize  * sizeof(double));
	a->inaccum   = (double *)malloc0 (a->iasize * sizeof(double));
	a->forfftin  = (double *)malloc0 (a->fsize  * sizeof(double));
	a->forfftout = (double *)malloc0 (a->msize  * sizeof(complex));
	a->cmask     = (double *)malloc0 (a->msize  * sizeof(double));
	a->mask      = (double *)malloc0 (a->msize  * sizeof(double));
	a->cfc_gain  = (double *)malloc0 (a->msize  * sizeof(double));
	a->revfftin  = (double *)malloc0 (a->msize  * sizeof(complex));
	a->revfftout = (double *)malloc0 (a->fsize  * sizeof(double));
	a->save      = (double **)malloc0(a->ovrlp  * sizeof(double *));
	for (i = 0; i < a->ovrlp; i++)
		a->save[i] = (double *)malloc0(a->fsize * sizeof(double));
	a->outaccum = (double *)malloc0(a->oasize * sizeof(double));
	a->nsamps = 0;
	a->saveidx = 0;
	a->Rfor = wdsp_plan_dft_r2c_1d (a->fsize, a->forfftin, (fftw_complex *)a->forfftout, FFTW_ESTIMATE);
	a->Rrev = wdsp_plan_dft_c2r_1d (a->fsize, (fftw_complex *)a->revfftin, a->revfftout, FFTW_ESTIMATE);
	calc_cfcwindow(a);

	a->pregain  = (2.0 * a->winfudge) / (double)a->fsize;
	a->postgain = 0.5 / ((double)a->ovrlp * a->winfudge);

	a->fpG = (double *) malloc0 ((a->max_freqs + 2) * sizeof (double));
	a->fpE = (double *) malloc0 ((a->max_freqs + 2) * sizeof(double));
	a->gp  = (double *) malloc0 ((a->max_freqs + 2) * sizeof (double));
	a->ep  = (double *) malloc0 ((a->max_freqs + 2) * sizeof (double));
	a->comp = (double *) malloc0 (a->msize * sizeof (double));
	a->peq  = (double *) malloc0 (a->msize * sizeof (double));
	calc_compG (a);
	calc_compE (a);

	a->gain = 0.0;
	a->mmult = exp (-(double)a->fsize / (a->rate * a->ovrlp * a->mtau));
	a->dmult = exp (-(double)a->fsize / (a->rate * a->ovrlp * a->dtau));

	a->delta         = (double*)malloc0 (a->msize * sizeof(double));
}

static void decalc_cfcomp(CFCOMP a)
{
	int i;
	_aligned_free (a->delta);
	_aligned_free (a->peq);
	_aligned_free (a->comp);
	_aligned_free (a->ep);
	_aligned_free (a->gp);
	_aligned_free (a->fpE);
	_aligned_free (a->fpG);

	wdsp_destroy_plan (a->Rrev);
	wdsp_destroy_plan (a->Rfor);
	_aligned_free(a->outaccum);
	for (i = 0; i < a->ovrlp; i++)
		_aligned_free(a->save[i]);
	_aligned_free(a->save);
	_aligned_free(a->revfftout);
	_aligned_free(a->revfftin);
	_aligned_free(a->cfc_gain);
	_aligned_free(a->mask);
	_aligned_free(a->cmask);
	_aligned_free(a->forfftout);
	_aligned_free(a->forfftin);
	_aligned_free(a->inaccum);
	_aligned_free(a->window);
}

CFCOMP create_cfcomp(int run, int position, int peq_run, int size, double* in, double* out, int fsize, int ovrlp,
	int rate, int wintype, int comp_method, int nfreqsG, int nfreqsE, double precomp, double prepeq,
	double* Fg, double* G, double* Fe, double* E, double mtau, double dtau)
{
	CFCOMP a = (CFCOMP) malloc0 (sizeof (cfcomp));
	
	a->run = run;
	a->position = position;
	a->peq_run = peq_run;
	a->bsize = size;
	a->in = in;
	a->out = out;
	a->fsize = fsize;
	a->ovrlp = ovrlp;
	a->rate = rate;
	a->wintype = wintype;
	a->comp_method = comp_method;
	a->max_freqs = 256;
	a->nfreqsG = nfreqsG;
	a->nfreqsE = nfreqsE;
	a->precomp = precomp;
	a->prepeq = prepeq;
	a->mtau = mtau;
	a->dtau = dtau;
	a->Fg = (double *)malloc0 (a->max_freqs * sizeof (double));
	a->Fe = (double *)malloc0 (a->max_freqs * sizeof (double));
	a->G  = (double *)malloc0 (a->max_freqs * sizeof (double));
	a->E  = (double *)malloc0 (a->max_freqs * sizeof (double));
	a->saryG = (double*)malloc0 (2 * a->max_freqs * sizeof (double));
	a->saryE = (double*)malloc0 (2 * a->max_freqs * sizeof (double));
	memcpy (a->Fg, Fg, a->nfreqsG * sizeof (double));
	memcpy (a->Fe, Fe, a->nfreqsE * sizeof(double));
	memcpy (a->G,  G,  a->nfreqsG * sizeof (double));
	memcpy (a->E,  E,  a->nfreqsE * sizeof (double));
	a->gdeg = 0;
	a->edeg = 0;
	a->png = create_nurbs (nfreqsG - 1, 3, 0, 0, 1024,
		EQ_MAXIMUM_CONTROL_POINTS,
		EQ_MAXIMUM_DEGREE,
		EQ_MAXIMUM_U_VALUES,
		EQ_MAXIMUM_FPTS);
	a->pne = create_nurbs (nfreqsE - 1, 3, 0, 0, 1024,
		EQ_MAXIMUM_CONTROL_POINTS,
		EQ_MAXIMUM_DEGREE,
		EQ_MAXIMUM_U_VALUES,
		EQ_MAXIMUM_FPTS);
	calc_cfcomp (a);
	return a;
}

void flush_cfcomp (CFCOMP a)
{
	int i;
	memset (a->inaccum, 0, a->iasize * sizeof (double));
	for (i = 0; i < a->ovrlp; i++)
		memset (a->save[i], 0, a->fsize * sizeof (double));
	memset (a->outaccum, 0, a->oasize * sizeof (double));
	a->nsamps   = 0;
	a->iainidx  = 0;
	a->iaoutidx = 0;
	a->oainidx  = a->init_oainidx;
	a->oaoutidx = 0;
	a->saveidx  = 0;
	a->gain = 0.0;
	memset(a->delta, 0, a->msize * sizeof(double));
}

void destroy_cfcomp (CFCOMP a)
{
	decalc_cfcomp (a);
	destroy_nurbs (a->pne);
	destroy_nurbs (a->png);
	_aligned_free (a->saryE);
	_aligned_free (a->saryG);
	_aligned_free (a->E);
	_aligned_free (a->G);
	_aligned_free (a->Fe);
	_aligned_free (a->Fg);
	_aligned_free (a);
}


static void calc_mask (CFCOMP a)
{
	int i;
	double comp, mask, delta;
	switch (a->comp_method)
	{
	case 0:
		{
			double mag, test, peak = 0.0;
			for (i = 0; i < a->msize; i++)
			{
				mag = sqrt (a->forfftout[2 * i + 0] * a->forfftout[2 * i + 0] 
					      + a->forfftout[2 * i + 1] * a->forfftout[2 * i + 1]);
				comp = a->cfc_gain[i];
				test = comp * mag;
				if (test > 1.0)
					mask = 1.0 / mag;
				else
					mask = comp;
				a->cmask[i] = mask;
				if (test > peak) peak = test;

				delta = a->cfc_gain[i] - a->cmask[i];
				if (delta > a->delta[i]) a->delta[i] = delta;
				else a->delta[i] *= a->dmult;
			}
			if (peak > a->gain) a->gain = peak;
			else a->gain = a->mmult * a->gain;
			break;
		}
	}
	if (a->peq_run)
	{
		for (i = 0; i < a->msize; i++)
		{
			a->mask[i] = a->cmask[i] * a->prepeqlin * a->peq[i];
		}
	}
	else
		memcpy (a->mask, a->cmask, a->msize * sizeof (double));
	a->mask_ready = 1;
}

void xcfcomp (CFCOMP a, int pos)
{
	if (a->run && pos == a->position)
	{
		int i, j, k, sbuff, sbegin;
		for (i = 0; i < 2 * a->bsize; i += 2)
		{
			a->inaccum[a->iainidx] = a->in[i];
			a->iainidx = (a->iainidx + 1) % a->iasize;
		}
		a->nsamps += a->bsize;
		while (a->nsamps >= a->fsize)
		{
			for (i = 0, j = a->iaoutidx; i < a->fsize; i++, j = (j + 1) % a->iasize)
				a->forfftin[i] = a->pregain * a->window[i] * a->inaccum[j];
			a->iaoutidx = (a->iaoutidx + a->incr) % a->iasize;
			a->nsamps -= a->incr;
			fftw_execute (a->Rfor);
			calc_mask(a);
			for (i = 0; i < a->msize; i++)
			{
				a->revfftin[2 * i + 0] = a->mask[i] * a->forfftout[2 * i + 0];
				a->revfftin[2 * i + 1] = a->mask[i] * a->forfftout[2 * i + 1];
			}
			fftw_execute (a->Rrev);
			for (i = 0; i < a->fsize; i++)
				a->save[a->saveidx][i] = a->postgain * a->window[i] * a->revfftout[i];
			for (i = a->ovrlp; i > 0; i--)
			{
				sbuff = (a->saveidx + i) % a->ovrlp;
				sbegin = a->incr * (a->ovrlp - i);
				for (j = sbegin, k = a->oainidx; j < a->incr + sbegin; j++, k = (k + 1) % a->oasize)
				{
					if ( i == a->ovrlp)
						a->outaccum[k]  = a->save[sbuff][j];
					else
						a->outaccum[k] += a->save[sbuff][j];
				}
			}
			a->saveidx = (a->saveidx + 1) % a->ovrlp;
			a->oainidx = (a->oainidx + a->incr) % a->oasize;
		}
		for (i = 0; i < a->bsize; i++)
		{
			a->out[2 * i + 0] = a->outaccum[a->oaoutidx];
			a->out[2 * i + 1] = 0.0;
			a->oaoutidx = (a->oaoutidx + 1) % a->oasize;
		}
	}
	else if (a->out != a->in)
		memcpy (a->out, a->in, a->bsize * sizeof (complex));
}

void setBuffers_cfcomp (CFCOMP a, double* in, double* out)
{
	a->in = in;
	a->out = out;
}

void setSamplerate_cfcomp (CFCOMP a, int rate)
{
	decalc_cfcomp (a);
	a->rate = rate;
	calc_cfcomp (a);
}

void setSize_cfcomp (CFCOMP a, int size)
{
	decalc_cfcomp (a);
	a->bsize = size;
	calc_cfcomp (a);
}

int* getRunPtr_cfcomp (CFCOMP a)
{
	return &a->run;
}

double* getGainPtr_cfcomp (CFCOMP a)
{
	return &a->gain;
}

// AetherSDR patch 28: object-scoped CFC controls for a standalone block
// (RFC #4836). Each setter's body is its TXA property's body below without
// unit_open(), the txa[channel] lookup and the csDSP section, which
// tools/check_wdsp_patch_twins.py checks; locking is the caller's.

void setProfile_cfcomp (CFCOMP a, int nfreqs, double* F, double* G, double *E)
{
	if (nfreqs < 1 || nfreqs > a->max_freqs || F == 0 || G == 0 || E == 0
		|| !all_finite (nfreqs, F) || !all_finite (nfreqs, G) || !all_finite (nfreqs, E))
	{
		return;
	}
	a->nfreqsG = nfreqs;
	a->nfreqsE = nfreqs;
	memcpy (a->Fg, F, a->nfreqsG * sizeof (double));
	memcpy (a->Fe, F, a->nfreqsE * sizeof (double));
	memcpy (a->G,  G, a->nfreqsG * sizeof (double));
	memcpy (a->E,  E, a->nfreqsE * sizeof (double));
	calc_compG(a);
	calc_compE(a);
}

void setPrecomp_cfcomp (CFCOMP a, double precomp)
{
	if (!all_finite (1, &precomp)) return;
	if (precomp < -60.0) precomp = -60.0;
	if (precomp >  60.0) precomp =  60.0;
	if (a->precomp != precomp)
	{
		a->precomp = precomp;
		a->precomplin = pow (10.0, 0.05 * a->precomp);
		for (int i = 0; i < a->msize; i++)
		{
			a->cfc_gain[i] = a->precomplin * a->comp[i];
		}
	}
}

void setPeqRun_cfcomp (CFCOMP a, int run)
{
	if (a->peq_run != run)
	{
		a->peq_run = run;
	}
}

void setPrePeq_cfcomp (CFCOMP a, double prepeq)
{
	if (!all_finite (1, &prepeq)) return;
	if (prepeq < -60.0) prepeq = -60.0;
	if (prepeq >  60.0) prepeq =  60.0;
	a->prepeq = prepeq;
	a->prepeqlin = pow (10.0, 0.05 * a->prepeq);
}

// Host readouts, with no TXA twin.
int getMsize_cfcomp (CFCOMP a)
{
	return a->msize;
}

// The compression GetTXACFCOMPDisplayCompression shows, in dB, for every one
// of the msize bins. Returns 0 and writes nothing until a new mask is ready,
// or if n < msize.
int getCompression_cfcomp (CFCOMP a, double* comp_db, int n)
{
	if (!a->mask_ready || n < a->msize) return 0;
	for (int i = 0; i < a->msize; i++)
	{
		double gain = a->cfc_gain[i];
		double delta = a->delta[i];
		if (delta <= 0.0 || gain <= 0.0)
			comp_db[i] = 0.0;
		else
		{
			double denom = gain - delta;
			comp_db[i] = (denom <= 1e-20) ? 40.0 : 20.0 * mlog10 (gain / denom);
		}
	}
	a->mask_ready = 0;
	return 1;
}

// The last frame's input as calc_mask sees it, |bin| squared, for every one of
// the msize bins: 1.0 is the level that a 0 dB gain is limited to. Returns 0
// and writes nothing if n < msize.
int getInput_cfcomp (CFCOMP a, double* power, int n)
{
	if (n < a->msize) return 0;
	for (int i = 0; i < a->msize; i++)
		power[i] = a->forfftout[2 * i + 0] * a->forfftout[2 * i + 0]
		         + a->forfftout[2 * i + 1] * a->forfftout[2 * i + 1];
	return 1;
}

PORT
void SetTXACFCOMPRun (int channel, int run)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	if (a->run != run)
	{
		EnterCriticalSection (&ch[channel].csDSP);
		a->run = run;
		LeaveCriticalSection (&ch[channel].csDSP);
	}
}

PORT 
void SetTXACFCOMPPosition (int channel, int pos)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	if (a->position != pos)
	{
		EnterCriticalSection (&ch[channel].csDSP);
		a->position = pos;
		LeaveCriticalSection (&ch[channel].csDSP);
	}
}

PORT
int SetTXACFCOMPFFTSize (int channel, int fsize)
{
	int rc;
	if ((rc = check_filter_nc (channel, 1, fsize)) != WDSP_OK)
		return rc;
	if (fsize < 2048)
		return WDSP_ERR_PARAM;
	CFCOMP a = txa[channel].cfcomp.p;
	EnterCriticalSection (&ch[channel].csDSP);
	if (a->fsize != fsize)
	{
		decalc_cfcomp (a);
		a->fsize = fsize;
		calc_cfcomp (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
	return WDSP_OK;
}

PORT
void SetTXACFCOMPprofile (int channel, int nfreqs, double* F, double* G, double *E)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	EnterCriticalSection (&ch[channel].csDSP);
	if (nfreqs < 1 || nfreqs > a->max_freqs || F == 0 || G == 0 || E == 0
		|| !all_finite (nfreqs, F) || !all_finite (nfreqs, G) || !all_finite (nfreqs, E))
	{
		LeaveCriticalSection (&ch[channel].csDSP);
		return;
	}
	a->nfreqsG = nfreqs;
	a->nfreqsE = nfreqs;
	memcpy (a->Fg, F, a->nfreqsG * sizeof (double));
	memcpy (a->Fe, F, a->nfreqsE * sizeof (double));
	memcpy (a->G,  G, a->nfreqsG * sizeof (double));
	memcpy (a->E,  E, a->nfreqsE * sizeof (double));
	calc_compG(a);
	calc_compE(a);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetTXACFCOMPGprofile(int channel, int nfreqs, double* F, double* G)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	EnterCriticalSection(&ch[channel].csDSP);
	if (nfreqs < 1 || nfreqs > a->max_freqs || F == 0 || G == 0
		|| !all_finite (nfreqs, F) || !all_finite (nfreqs, G))
	{
		LeaveCriticalSection (&ch[channel].csDSP);
		return;
	}
	a->nfreqsG = nfreqs;
	memcpy(a->Fg, F, a->nfreqsG * sizeof(double));
	memcpy(a->G,  G, a->nfreqsG * sizeof(double));
	calc_compG(a);
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
void SetTXACFCOMPEprofile(int channel, int nfreqs, double* F, double* E)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	EnterCriticalSection(&ch[channel].csDSP);
	if (nfreqs < 1 || nfreqs > a->max_freqs || F == 0 || E == 0
		|| !all_finite (nfreqs, F) || !all_finite (nfreqs, E))
	{
		LeaveCriticalSection (&ch[channel].csDSP);
		return;
	}
	a->nfreqsE = nfreqs;
	memcpy(a->Fe, F, a->nfreqsE * sizeof(double));
	memcpy(a->E,  E, a->nfreqsE * sizeof(double));
	calc_compE(a);
	LeaveCriticalSection(&ch[channel].csDSP);
}


PORT
void SetTXACFCOMPPrecomp (int channel, double precomp)
{
	if (!unit_open (channel, 1)) return;
	if (!all_finite (1, &precomp)) return;
	if (precomp < -60.0) precomp = -60.0;
	if (precomp >  60.0) precomp =  60.0;
	CFCOMP a = txa[channel].cfcomp.p;
	if (a->precomp != precomp)
	{
		EnterCriticalSection (&ch[channel].csDSP);
		a->precomp = precomp;
		a->precomplin = pow (10.0, 0.05 * a->precomp);
		for (int i = 0; i < a->msize; i++)
		{
			a->cfc_gain[i] = a->precomplin * a->comp[i];
		}
		LeaveCriticalSection (&ch[channel].csDSP);
	}
}

PORT
void SetTXACFCOMPPeqRun (int channel, int run)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	if (a->peq_run != run)
	{
		EnterCriticalSection (&ch[channel].csDSP);
		a->peq_run = run;
		LeaveCriticalSection (&ch[channel].csDSP);
	}
}

PORT
void SetTXACFCOMPPrePeq (int channel, double prepeq)
{
	if (!unit_open (channel, 1)) return;
	if (!all_finite (1, &prepeq)) return;
	if (prepeq < -60.0) prepeq = -60.0;
	if (prepeq >  60.0) prepeq =  60.0;
	CFCOMP a = txa[channel].cfcomp.p;
	EnterCriticalSection (&ch[channel].csDSP);
	a->prepeq = prepeq;
	a->prepeqlin = pow (10.0, 0.05 * a->prepeq);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void GetTXACFCOMPDisplayCompression(int channel, double* comp_values, int* ready)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	double gsel[1025], dsel[1025];
	EnterCriticalSection(&ch[channel].csDSP);
	if ((*ready = a->mask_ready) != 0)
	{
		int step = (a->msize - 1) / 1024;
		if (step < 1) step = 1;
		for (int i = 0; i < 1025; i++)
		{
			int j0 = i * step - step / 2, j1 = j0 + step - 1;
			if (j0 < 0) j0 = 0;
			if (j1 > a->msize - 1) j1 = a->msize - 1;
			if (j0 > j1) j0 = j1;
			double best = -1.0;
			gsel[i] = a->cfc_gain[j0];
			dsel[i] = a->delta[j0];
			for (int j = j0; j <= j1; j++)
			{
				double g = a->cfc_gain[j], d = a->delta[j];
				double r = (d > 0.0 && g > 0.0) ? d / g : 0.0;
				if (r > best) { best = r; gsel[i] = g; dsel[i] = d; }
			}
		}
		a->mask_ready = 0;
	}
	LeaveCriticalSection(&ch[channel].csDSP);
	if (*ready)
	{
		for (int i = 0; i < 1025; i++)
		{
			double gain = gsel[i];
			double delta = dsel[i];
			if (delta <= 0.0 || gain <= 0.0)
			{
				comp_values[i] = 0.0;
			}
			else
			{
				double denom = gain - delta;
				if (denom <= 1e-20)
				{
					comp_values[i] = 40.0;
				}
				else
				{
					comp_values[i] = 20.0 * mlog10(gain / denom);
				}
			}
		}
	}
}

PORT
void SetTXACFCOMPCompCurve (int channel, int deg, int r, int umethod)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	NURBS b = a->png;
	EnterCriticalSection (&ch[channel].csDSP);
	a->gdeg = deg;
	b->p = deg;
	b->r = r;
	if (umethod == 1) b->umethod = umethod;
	else b->umethod = 0;
	if (!checkSplineInputs (a->nfreqsG, b->p, b->r, b->umethod, b->W))
	{
		calc_compG (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetTXACFCOMPCompWeights (int channel, int nfreq, double* weights)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	NURBS b = a->png;
	if (nfreq < 0 || nfreq > b->max_cp || weights == 0)
		return;
	if (checkSplineWeights (nfreq, weights))
		return;
	EnterCriticalSection (&ch[channel].csDSP);
	for (int i = 0; i < nfreq; i++)
		b->W[i] = weights[i];
	if (!checkSplineInputs (a->nfreqsG, b->p, b->r, b->umethod, b->W))
	{
		calc_compG (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void GetTXACFCOMPCompDraw (int channel, double* X, double* Y)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	NURBS b = a->png;
	EnterCriticalSection (&ch[channel].csDSP);
	memcpy(X, b->Xs, b->upts * sizeof(double));
	memcpy(Y, b->Ys, b->upts * sizeof(double));
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetTXACFCOMPPeqCurve (int channel, int deg, int r, int umethod)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	NURBS b = a->pne;
	EnterCriticalSection (&ch[channel].csDSP);
	a->edeg = deg;
	b->p = deg;
	b->r = r;
	if (umethod == 1) b->umethod = umethod;
	else b->umethod = 0;
	if (!checkSplineInputs (a->nfreqsE, b->p, b->r, b->umethod, b->W))
	{
		calc_compE (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetTXACFCOMPPeqWeights (int channel, int nfreq, double* weights)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	NURBS b = a->pne;
	if (nfreq < 0 || nfreq > b->max_cp || weights == 0)
		return;
	if (checkSplineWeights (nfreq, weights))
		return;
	EnterCriticalSection (&ch[channel].csDSP);
	for (int i = 0; i < nfreq; i++)
		b->W[i] = weights[i];
	if (!checkSplineInputs (a->nfreqsE, b->p, b->r, b->umethod, b->W))
	{
		calc_compE (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void GetTXACFCOMPPeqDraw (int channel, double* X, double* Y)
{
	if (!unit_open (channel, 1)) return;
	CFCOMP a = txa[channel].cfcomp.p;
	NURBS b = a->pne;
	EnterCriticalSection (&ch[channel].csDSP);
	memcpy (X, b->Xs, b->upts * sizeof(double));
	memcpy (Y, b->Ys, b->upts * sizeof(double));
	LeaveCriticalSection (&ch[channel].csDSP);
}

