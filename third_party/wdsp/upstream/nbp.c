/*  nbp.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2015, 2016, 2026 Warren Pratt, NR0V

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

typedef struct _notchdb
{
	int master_run;
	double tunefreq;
	double shift;
	int nn;
	int* active;
	double* fcenter;
	double* fwidth;
	double* nlow;
	double* nhigh;
	int maxnotches;
} notchdb, *NOTCHDB;

typedef struct _nbp
{
	int run;				// run the filter
	int fnfrun;				// use the notches
	int position;			// position in processing pipeline
	int size;				// buffer size
	int nc;					// number of filter coefficients
	int nc_req;				// number of coefficients asked for
	int mp;					// minimum phase flag
	double* in;				// input buffer
	double* out;			// output buffer
	double flow;			// low bandpass cutoff freq
	double fhigh;			// high bandpass cutoff freq
	double* impulse;		// filter impulse response
	double rate;			// sample rate
	int wintype;			// filter window type
	double gain;			// filter gain
	int autoincr;			// auto-increment notch width
	int maxpb;				// maximum number of passbands
	NOTCHDB* ptraddr;		// ptr to addr of notch-database data structure
	double* bplow;			// array of passband lows
	double* bphigh;			// array of passband highs
	int numpb;				// number of passbands
	FIRCORE p;
	int havnotch;
	int hadnotch;
} nbp, *NBP;

NOTCHDB create_notchdb (int master_run, int maxnotches)
{
	NOTCHDB a = (NOTCHDB) malloc0 (sizeof (notchdb));
	a->master_run = master_run;
	a->maxnotches = maxnotches;
	a->nn = 0;
	a->fcenter = (double *) malloc0 (a->maxnotches * sizeof (double));
	a->fwidth  = (double *) malloc0 (a->maxnotches * sizeof (double));
	a->nlow    = (double *) malloc0 (a->maxnotches * sizeof (double));
	a->nhigh   = (double *) malloc0 (a->maxnotches * sizeof (double));
	a->active  = (int    *) malloc0 (a->maxnotches * sizeof (int   ));
	return a;
}

void destroy_notchdb (NOTCHDB b)
{
	_aligned_free (b->active);
	_aligned_free (b->nhigh);
	_aligned_free (b->nlow);
	_aligned_free (b->fwidth);
	_aligned_free (b->fcenter);
	_aligned_free (b);
}

static double* fir_mbandpass (int N, int nbp, double* flow, double* fhigh, double rate, double scale, int wintype)
{
	int i, k;
	double* impulse = (double *) malloc0 (N * sizeof (complex));
	double* imp;
	for (k = 0; k < nbp; k++)
	{
		imp = fir_bandpass (N, flow[k], fhigh[k], rate, wintype, 1, scale);
		for (i = 0; i < N; i++)
		{
			impulse[2 * i + 0] += imp[2 * i + 0];
			impulse[2 * i + 1] += imp[2 * i + 1];
		}
		_aligned_free (imp);
	}
	return impulse;
}

static double min_notch_width (NBP a)
{
	double min_width;
	switch (a->wintype)
	{
	case 0:
		min_width = 1600.0 * 256.0 / a->nc * (a->rate / 48000);
		break;
	case 1:
		min_width = 2200.0 * 256.0 / a->nc * (a->rate / 48000);
		break;
	default:
		min_width = 2200.0 * 256.0 / a->nc * (a->rate / 48000);
		break;
	}
	return min_width;
}

static int make_nbp (int nn, int* active, double* center, double* width, double* nlow, double* nhigh, 
	double minwidth, int autoincr, double flow, double fhigh, double* bplow, double* bphigh, int* havnotch)
{
	int nbp;
	int nnbp, adds;
	int i, k;
	double nl, nh;
	int* del;
	if (fhigh > flow)
	{
		bplow[0]  = flow;
		bphigh[0] = fhigh;
		nbp = 1;
	}
	else
	{
		nbp = 0;
		return nbp;
	}
	del = (int *) malloc0 ((nn + 1) * sizeof (int));
	*havnotch = 0;
	for (k = 0; k < nn; k++)
	{
		if (autoincr && width[k] < minwidth)
		{
			nl = center[k] - 0.5 * minwidth;
			nh = center[k] + 0.5 * minwidth;
		}
		else
		{
			nl = nlow[k];
			nh = nhigh[k];
		}
		if (active[k] && (nh > flow && nl < fhigh))
		{
			*havnotch = 1;
			adds = 0;
			for (i = 0; i < nbp; i++)
			{
				if (nh > bplow[i] && nl < bphigh[i])
				{
					if (nl <= bplow[i] && nh >= bphigh[i])
					{
						del[i] = 1;
					}
					else if (nl > bplow[i] && nh < bphigh[i])
					{
						
						bplow[nbp + adds] = nh;
						bphigh[nbp + adds] = bphigh[i];
						bphigh[i] = nl;
						adds++;
					}
					else if (nl <= bplow[i] && nh > bplow[i])	
					{
						bplow[i] = nh;
					}
					else if (nl < bphigh[i] && nh >= bphigh[i])
					{
						bphigh[i] = nl;
					}
				}
			}
			nbp += adds;
			for (i = 0, nnbp = 0; i < nbp; i++)
			{
				if (del[i])
					del[i] = 0;
				else
				{
					bplow[nnbp]  = bplow[i];
					bphigh[nnbp] = bphigh[i];
					nnbp++;
				}
			}
			nbp = nnbp;
		}
	}
	_aligned_free (del);
	return nbp;
}

static void calc_nbp_lightweight (NBP a)
{
	int i;
	double fl, fh;
	double offset;
	NOTCHDB b = *a->ptraddr;
	lock_fircore (a->p);
	if (a->fnfrun)
	{
		offset = b->tunefreq + b->shift;
		fl = a->flow  + offset;
		fh = a->fhigh + offset;
		a->numpb = make_nbp (b->nn, b->active, b->fcenter, b->fwidth, b->nlow, b->nhigh, 
			min_notch_width (a), a->autoincr, fl, fh, a->bplow, a->bphigh, &a->havnotch);
		if (a->hadnotch || a->havnotch)
		{
			for (i = 0; i < a->numpb; i++)
			{
				a->bplow[i]  -=	offset;
				a->bphigh[i] -= offset;
			}
			a->impulse = fir_mbandpass (a->nc, a->numpb, a->bplow, a->bphigh,
				a->rate, a->gain / (double)(2 * a->size), a->wintype);
			setImpulse_fircore (a->p, a->impulse, 1);
			_aligned_free(a->impulse);
		}
		a->hadnotch = a->havnotch;
	}
	else
		a->hadnotch = 1;
	unlock_fircore (a->p);
}

static void calc_nbp_impulse (NBP a)
{
	int i;
	double fl, fh;
	double offset;
	NOTCHDB b = *a->ptraddr;
	if (a->fnfrun)
	{
		offset = b->tunefreq + b->shift;
		fl = a->flow  + offset;
		fh = a->fhigh + offset;
		a->numpb = make_nbp (b->nn, b->active, b->fcenter, b->fwidth, b->nlow, b->nhigh, 
			min_notch_width (a), a->autoincr, fl, fh, a->bplow, a->bphigh, &a->havnotch);
		for (i = 0; i < a->numpb; i++)
		{
			a->bplow[i]  -=	offset;
			a->bphigh[i] -= offset;
		}
		a->impulse = fir_mbandpass (a->nc, a->numpb, a->bplow, a->bphigh,
			a->rate, a->gain / (double)(2 * a->size), a->wintype);
	}
	else
	{
		a->impulse = fir_bandpass(a->nc, a->flow, a->fhigh, a->rate, a->wintype, 1, a->gain / (double)(2 * a->size));
	}
}

NBP create_nbp(int run, int fnfrun, int position, int size, int nc, int mp, double* in, double* out, 
	double flow, double fhigh, int rate, int wintype, double gain, int autoincr, int maxpb, NOTCHDB* ptraddr)
{
	NBP a = (NBP) malloc0 (sizeof (nbp));
	a->run = run;
	a->fnfrun = fnfrun;
	a->position = position;
	a->size = size;
	a->nc_req = nc;
	a->nc = fir_nc_for_size (a->nc_req, a->size);
	a->mp = mp;
	a->rate = (double)rate;
	a->wintype = wintype;
	a->gain = gain;
	a->in = in;
	a->out = out;
	a->autoincr = autoincr;
	a->flow = flow;
	a->fhigh = fhigh;
	a->maxpb = maxpb;
	a->ptraddr = ptraddr;
	a->bplow   = (double *) malloc0 (a->maxpb * sizeof (double));
	a->bphigh  = (double *) malloc0 (a->maxpb * sizeof (double));
	calc_nbp_impulse (a);
	a->p = create_fircore (a->size, a->in, a->out, a->nc, a->mp, 16, a->impulse);
	_aligned_free(a->impulse);
	return a;
}

void destroy_nbp (NBP a)
{
	destroy_fircore (a->p);
	_aligned_free (a->bphigh);
	_aligned_free (a->bplow);
	_aligned_free (a);
}

void flush_nbp (NBP a)
{
	flush_fircore (a->p);
}

void xnbp (NBP a, int pos)
{
	if (a->run && pos == a->position)
		xfircore (a->p);
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->size * sizeof (complex));
}

void setBuffers_nbp (NBP a, double* in, double* out)
{
	a->in = in;
	a->out = out;
	setBuffers_fircore (a->p, a->in, a->out);
}

void setSamplerate_nbp (NBP a, int rate)
{
	lock_fircore (a->p);
	a->rate = rate;
	calc_nbp_impulse (a);
	setImpulse_fircore (a->p, a->impulse, 1);
	_aligned_free (a->impulse);
	unlock_fircore (a->p);
}

void setSize_nbp (NBP a, int size)
{
	int nc;
	lock_fircore (a->p);
	nc = fir_nc_for_size (a->nc_req, size);
	a->size = size;
	if (nc != a->nc)
	{
		a->nc = nc;
		calc_nbp_impulse (a);
		setSizeNc_fircore (a->p, a->size, a->nc, a->impulse);
	}
	else
	{
		setSize_fircore (a->p, a->size);
		calc_nbp_impulse (a);
		setImpulse_fircore (a->p, a->impulse, 1);
	}
	_aligned_free (a->impulse);
	unlock_fircore (a->p);
}

void setNc_nbp (NBP a, int nc)
{
	int nc_use;
	lock_fircore (a->p);
	nc_use = fir_nc_for_size (nc, a->size);
	a->nc_req = nc;
	if (nc_use != a->nc)
	{
		a->nc = nc_use;
		calc_nbp_impulse (a);
		setNc_fircore (a->p, a->nc, a->impulse);
		_aligned_free (a->impulse);
	}
	unlock_fircore (a->p);
}

void setMp_nbp (NBP a, int mp)
{
	lock_fircore (a->p);
	a->mp = mp;
	setMp_fircore (a->p, a->mp);
	unlock_fircore (a->p);
}

int getMasterRun_notchdb (NOTCHDB a)
{
	return a->master_run;
}

void setRun_nbp (NBP a, int run)
{
	a->run = run;
}

double getFlow_nbp (NBP a)
{
	return a->flow;
}

double getFhigh_nbp (NBP a)
{
	return a->fhigh;
}

void setFnfrun_nbp (NBP a, int fnfrun)
{
	a->fnfrun = fnfrun;
}

void setFlow_nbp (NBP a, double flow)
{
	a->flow = flow;
}

void setFhigh_nbp (NBP a, double fhigh)
{
	a->fhigh = fhigh;
}

void setWintype_nbp (NBP a, int wintype)
{
	a->wintype = wintype;
}

void setGain_nbp (NBP a, double gain)
{
	a->gain = gain;
}

void setAutoincr_nbp (NBP a, int autoincr)
{
	a->autoincr = autoincr;
}

void setImpulse_nbp (NBP a, int update)
{
	lock_fircore (a->p);
	calc_nbp_impulse (a);
	setImpulse_fircore (a->p, a->impulse, update);
	_aligned_free (a->impulse);
	unlock_fircore (a->p);
}

void lock_nbp (NBP a)
{
	lock_fircore (a->p);
}

void unlock_nbp (NBP a)
{
	unlock_fircore (a->p);
}

void setUpdate_nbp (NBP a)
{
	setUpdate_fircore (a->p);
}

static void lock_notchdb (int channel)
{
	lock_nbp (rxa[channel].nbp0.p);
	lock_nbp (getNbp_bpsnba (rxa[channel].bpsnba.p));
}

static void unlock_notchdb (int channel)
{
	unlock_nbp (getNbp_bpsnba (rxa[channel].bpsnba.p));
	unlock_nbp (rxa[channel].nbp0.p);
}

static void UpdateNBPFiltersLightWeight (int channel)
{
	calc_nbp_lightweight (rxa[channel].nbp0.p);
	calc_nbp_lightweight (getNbp_bpsnba (rxa[channel].bpsnba.p));
}

static void UpdateNBPFilters(int channel)
{
	NBP a = rxa[channel].nbp0.p;
	BPSNBA b = rxa[channel].bpsnba.p;
	if (a->fnfrun)
		setImpulse_nbp (a, 1);
	if (getNbp_bpsnba (b)->fnfrun)
	{
		recalc_bpsnba_filter (b, 1);
	}
}

PORT
int RXANBPAddNotch (int channel, int notch, double fcenter, double fwidth, int active)
{
	if (!unit_open (channel, 0)) return -1;
	if (!is_finite (fcenter) || !is_finite (fwidth)) return -1;
	NOTCHDB b;
	int i, j;
	int rval;
	b = rxa[channel].ndb.p;
	lock_notchdb (channel);
	if (notch >= 0 && notch <= b->nn && b->nn < b->maxnotches)
	{
		b->nn++;
		for (i = b->nn - 2, j = b->nn - 1; i >= notch; i--, j--)
		{
			b->fcenter[j] = b->fcenter[i];
			b->fwidth[j] = b->fwidth[i];
			b->nlow[j] = b->nlow[i];
			b->nhigh[j] = b->nhigh[i];
			b->active[j] = b->active[i];
		}
		b->fcenter[notch] = fcenter;
		b->fwidth[notch] = fwidth;
		b->nlow[notch] = fcenter - 0.5 * fwidth;
		b->nhigh[notch] = fcenter + 0.5 * fwidth;
		b->active[notch] = active;
		UpdateNBPFilters (channel);
		rval = 0;
	}
	else
		rval = -1;
	unlock_notchdb (channel);
	return rval;
}

PORT
int RXANBPGetNotch (int channel, int notch, double* fcenter, double* fwidth, int* active)
{
	if (!unit_open (channel, 0)) return -1;
	NOTCHDB a;
	int rval;
	lock_nbp (rxa[channel].nbp0.p);
	a = rxa[channel].ndb.p;
	if (notch >= 0 && notch < a->nn)
	{
		*fcenter = a->fcenter[notch];
		*fwidth = a->fwidth[notch];
		*active = a->active[notch];
		rval = 0;
	}
	else
	{
		*fcenter = -1.0;
		*fwidth = 0.0;
		*active = -1;
		rval = -1;
	}
	unlock_nbp (rxa[channel].nbp0.p);
	return rval;
}

PORT
int RXANBPDeleteNotch (int channel, int notch)
{
	if (!unit_open (channel, 0)) return -1;
	int i, j;
	int rval;
	NOTCHDB a;
	a = rxa[channel].ndb.p;
	lock_notchdb (channel);
	if (notch >= 0 && notch < a->nn)
	{
		a->nn--;
		for (i = notch, j = notch + 1; i < a->nn; i++, j++)
		{
			a->fcenter[i] = a->fcenter[j];
			a->fwidth[i] = a->fwidth[j];
			a->nlow[i] = a->nlow[j];
			a->nhigh[i] = a->nhigh[j];
			a->active[i] = a->active[j];
		}
		UpdateNBPFilters (channel);
		rval = 0;
	}
	else
		rval = -1;
	unlock_notchdb (channel);
	return rval;
}

PORT
int RXANBPEditNotch (int channel, int notch, double fcenter, double fwidth, int active)
{
	if (!unit_open (channel, 0)) return -1;
	if (!is_finite (fcenter) || !is_finite (fwidth)) return -1;
	NOTCHDB a;
	int rval;
	a = rxa[channel].ndb.p;
	lock_notchdb (channel);
	if (notch >= 0 && notch < a->nn)
	{
		a->fcenter[notch] = fcenter;
		a->fwidth[notch] = fwidth;
		a->nlow[notch] = fcenter - 0.5 * fwidth;
		a->nhigh[notch] = fcenter + 0.5 * fwidth;
		a->active[notch] = active;
		UpdateNBPFilters (channel);
		rval = 0;
	}
	else
		rval = -1;
	unlock_notchdb (channel);
	return rval;
}

PORT
void RXANBPGetNumNotches (int channel, int* nnotches)
{
	if (!unit_open (channel, 0)) return;
	NOTCHDB a;
	lock_nbp (rxa[channel].nbp0.p);
	a = rxa[channel].ndb.p;
	*nnotches = a->nn;
	unlock_nbp (rxa[channel].nbp0.p);
}

PORT
void RXANBPSetTuneFrequency (int channel, double tunefreq)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (tunefreq)) return;
	NOTCHDB a;
	a = rxa[channel].ndb.p;
	lock_notchdb (channel);
	if (tunefreq != a->tunefreq)
	{
		a->tunefreq = tunefreq;
		UpdateNBPFiltersLightWeight (channel);
	}
	unlock_notchdb (channel);
}

PORT
void RXANBPSetShiftFrequency (int channel, double shift)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (shift)) return;
	NOTCHDB a;
	a = rxa[channel].ndb.p;
	lock_notchdb (channel);
	if (shift != a->shift)
	{
		a->shift = shift;
		UpdateNBPFiltersLightWeight (channel);
	}
	unlock_notchdb (channel);
}

PORT
void RXANBPSetNotchesRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	NOTCHDB a = rxa[channel].ndb.p; 
	NBP b = rxa[channel].nbp0.p;
	if ( run != a->master_run)
	{
		lock_notchdb (channel);
		a->master_run = run;
		b->fnfrun = a->master_run;
		unlock_notchdb (channel);
		RXAbpsnbaCheck (channel, rxa[channel].mode, run);
		setImpulse_nbp (b, 0);
		EnterCriticalSection (&ch[channel].csDSP);
		RXAbpsnbaSet (channel);
		setUpdate_fircore (b->p);
		LeaveCriticalSection (&ch[channel].csDSP);
	}
}

PORT
void RXANBPSetRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	NBP a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].nbp0.p;
	a->run = run;
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void RXANBPSetFreqs (int channel, double flow, double fhigh)
{
	if (!unit_open (channel, 0)) return;
	NBP a;
	a = rxa[channel].nbp0.p;
	if (!is_finite (flow) || !is_finite (fhigh)) return;
	lock_nbp (a);
	{
		double nyq = 0.5 * a->rate;
		if (flow  < -nyq) flow  = -nyq;
		if (flow  > nyq) flow  = nyq;
		if (fhigh < -nyq) fhigh = -nyq;
		if (fhigh > nyq) fhigh = nyq;
	}
	if ((flow != a->flow) || (fhigh != a->fhigh))
	{
		a->flow = flow;
		a->fhigh = fhigh;
		setImpulse_nbp (a, 1);
	}
	unlock_nbp (a);
}

PORT
void RXANBPSetWindow (int channel, int wintype)
{
	if (!unit_open (channel, 0)) return;
	NBP a;
	BPSNBA b;
	a = rxa[channel].nbp0.p;
	b = rxa[channel].bpsnba.p;
	lock_nbp (a);
	if ((a->wintype != wintype))
	{
		a->wintype = wintype;
		setImpulse_nbp (a, 1);
	}
	unlock_nbp (a);
	if ((getWintype_bpsnba (b) != wintype))
	{
		setWintype_bpsnba (b, wintype);
		recalc_bpsnba_filter (b, 1);
	}
}

PORT
int RXANBPSetNC (int channel, int nc)
{
	int rc;
	NBP a;
	if ((rc = check_filter_nc (channel, 0, nc)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].nbp0.p;
	setNc_nbp (a, nc);
	LeaveCriticalSection (&ch[channel].csDSP);
	return WDSP_OK;
}

int getNc_nbp (NBP a)
{
	return a->nc;
}

PORT
void RXANBPSetMP (int channel, int mp)
{
	if (!unit_open (channel, 0)) return;
	NBP a;
	a = rxa[channel].nbp0.p;
	if (a->mp != mp)
	{
		setMp_nbp (a, mp);
	}
}

PORT
void RXANBPGetMinNotchWidth (int channel, double* minwidth)
{
	if (!unit_open (channel, 0)) return;
	NBP a;
	a = rxa[channel].nbp0.p;
	lock_nbp (a);
	*minwidth = min_notch_width (a);
	unlock_nbp (a);
}

PORT
void RXANBPSetAutoIncrease (int channel, int autoincr)
{
	if (!unit_open (channel, 0)) return;
	NBP a;
	BPSNBA b;
	a = rxa[channel].nbp0.p;
	b = rxa[channel].bpsnba.p;
	lock_nbp (a);
	if ((a->autoincr != autoincr))
	{
		a->autoincr = autoincr;
		setImpulse_nbp (a, 1);
	}
	unlock_nbp (a);
	if ((getAutoincr_bpsnba (b) != autoincr))
	{
		setAutoincr_bpsnba (b, autoincr);
		recalc_bpsnba_filter (b, 1);
	}
}
