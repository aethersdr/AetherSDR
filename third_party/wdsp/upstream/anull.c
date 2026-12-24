/*  anull.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2026 Warren Pratt, NR0V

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
#include "nnet.h"

#define ANULL_BIN_HZ		(46.875)
#define ANULL_MIN_NFFT		(256)
#define ANULL_MAX_NFFT		(65536)
#define ANULL_C_INLIER		(3.0)
#define ANULL_TAPER_HZ		(15000.0)
#define ANULL_EDGE			(0.45)
#define ANULL_MIN_FRAMES	(3)
#define ANULL_STEP_DB		(10.0)
#define ANULL_STEP_MIN_DB	(12.0)
#define ANULL_SYNC_STEP		(0.4)
#define ANULL_MIN_INLIERS	(8)
#define ANULL_TRIM			(3.0)
#define ANULL_EST_EVERY		(4)
#define ANULL_FLOOR_FRAC	(0.25)
#define ANULL_FLOOR_COH		(0.5)
#define ANULL_COH_RATIO		(0.5)

#define ANULL_PB_COH		(0.8)
#define ANULL_PB_RADIUS		(0.15)
#define ANULL_PB_KEEP		(0.5)
#define ANULL_PB_RISE		(2.0)
#define ANULL_PB_USUAL_TAU	(2.0)
#define ANULL_PB_CAPTURE	(0.5)
#define ANULL_PB_RECAP_EST	6

#define ANULL_NNR_RATE		16000
#define ANULL_NNR_FLOOR_DB	(-20.0)
#define ANULL_NNR_TRAIN_DB	(-15.0)
#define ANULL_NNR_SKIP_DB	(-9.0)
#define ANULL_NNR_FRESH		(0.2)
#define ANULL_NNR_LP_PASS	(4500.0)
#define ANULL_NNR_LP_STOP	(11500.0)
#define ANULL_NNR_LP_BETA	(8.0)
#define ANULL_NNR_BP_TAPS	255
#define ANULL_CMB_TAU		(0.1)
#define ANULL_CMB_MIN_BINS	4
#define ANULL_CMB_MIN_N		(1.0)
#define ANULL_CMB_MIN_SNR	(0.1)
#define ANULL_CMB_NOISE_A	(6.0)
#define ANULL_CMB_NOISE_B	(30.0)
#define ANULL_CMB_HYST		(0.75)
#define ANULL_CMB_ITER		200
#define ANULL_CMB_TRIM		(3.0)

#define ANULL_PB_NONE		0
#define ANULL_PB_ACQUIRING	1
#define ANULL_PB_ACQUIRED	2

#define ANULL_DEF_GUARD		(1500.0)
#define ANULL_DEF_HALF		(60000.0)
#define ANULL_DEF_TAU		(0.2)
#define ANULL_DEF_MINCOH	(0.25)

#define NAUX				(ANULL_MAX_NR - 1)
#define NU					(2 * NAUX)

typedef struct _anull
{
	volatile long run;
	int nr;										// receivers
	int ref;									// the reference receiver
	int rate;
	double f_low, f_high;						// the wanted passband, Hz from the streams' centre
	double guard, half_width;					// the estimation band
	double tau;									// averaging time constant, seconds
	double min_coh;								// below this coherence, the reference alone
	int hold;									// 1:  freeze the weights in force
	int bins_changed;							// need to re-select bins
	int mode;									// ANULL_MODE_FLOOR, ANULL_MODE_PASSBAND, ANULL_MODE_PB_NNR
	volatile long acquire;						// bit 0: acquire (passband mode)
	double fshift;								// where the passband's audio has 0 Hz
	int nnr_slot;								// the network's model (SetEXTANULLNNRModel ())
	struct _annr* nnr;							// passband mode w/NNR: front end (the worker's)

	int nfft;
	double* win;								// window, nfft
	double* fill[ANULL_MAX_NR];					// frames being filled, complex, nfft each
	double* work[ANULL_MAX_NR];					// frames being processed (the worker's)
	int nfill;									// samples in the frames being filled
	volatile long busy;							// bit 0:  the worker has a frame
	volatile long restart;						// bit 0:  restart the averaging at the next frame

	fftw_plan plan;
	double* fin;								// complex, nfft
	double* X[ANULL_MAX_NR];					// spectra of the current frame, complex, nfft each
	int ntri;									// cross-spectra per bin:  nr (nr + 1) / 2
	int nest;									// estimation bins
	int npb;									// passband bins
	int* bin;									// FFT index of each used bin:  nest estimation, then npb passband
	double* fbin;								// freq of each used bin re the passband's center, Hz
	double* taper;								// the final solve's taper, per estimation bin
	double* nw;									// final solve's weight per bin: taper/reference_power
	double* S;									// averaged cross-spectra, complex, [nfft][ntri]
	int navg;									// frames in the averages since the last restart
	double alpha_min;							// per-frame averaging constant for 'tau'
	double* wk;									// per-bin weights, complex, [nest][nr - 1]
	double* dk;									// per-bin distances, nest
	double* dsort;								// scratch for medians, nest
	unsigned char* inl;							// inlier flags, nest
	unsigned char* cand;						// candidate flags, nest (select_candidates ())
	double* pref;								// each estimation bin's reference power, nest
	int* aux;									// the auxiliary receivers' indices, nr - 1

	double w[2 * NAUX];							// estimated weights, complex, per aux rcvr
	double slope[NAUX];							// phase slope, radians/Hz, per aux rcvr
	double coh, depth, inlier_frac;
	int have_est;
	int bad_frames;								// consecutive frames with null ANULL_STEP_DB worse
	double n_frames, n_sync, n_restarts, last_step;	// counters, published with the results
	int est_count;								// frames since the last estimate
	double good_tau;							// last good estimate's delay (1st auxiliary rcvr), seconds
	int good_valid;								// good_tau is valid:  a flush clears it, a restart doesn't
	int pb_mode;								// mode last used by worker: a change drops acquisition
	int pb_state;								// ANULL_PB_NONE, ANULL_PB_ACQUIRING, ANULL_PB_ACQUIRED
	double pb_nref;								// the interference's usual number of bins
	double pb_pref;								// the passband's usual power (both over ANULL_PB_USUAL_TAU)
	int pb_obscured;							// 1:  covered (the wanted signal is over it):  held
	double pb_recap[2 * NAUX];					// held:  the candidate weights for re-capture
	int pb_recap_n;								// estimates in a row the candidate has stayed put
	double srch[ANULL_SRCH_INFO_SIZE];			// the search's figures (the worker's), published as sinfo
	int combine;								// 1:  combine (SetEXTANULLCombine ())
	double* Sc;									// the passband bins' cross-spectra for the wanted signal
	double* scn;								// frames' worth in each Sc bin, npb
	double* ctr;								// scratch for cmb_floor ()
	double* cmbw;								// scratch (cmb_floor ()): the floor bins' shapes
	double alpha_c;								// per-frame averaging constant for ANULL_CMB_TAU
	double neff_c;								// frames alpha_c is worth:  (2 - alpha_c) / alpha_c
	double cmbB[2 * ANULL_MAX_NR * ANULL_MAX_NR];	// passband:  interference cross-spectra, last good estimate
	int cmbB_n;									// bins in cmbB (0:  none)
	double cmbR[2 * ANULL_MAX_NR * ANULL_MAX_NR];	// the rest of the passband's cross-spectra, at acquisition
	double cmbF[2 * ANULL_MAX_NR * ANULL_MAX_NR];	// floor mode: the noise shape
	int cmbF_n, cmbF_count;						// bins in cmbF (0:  none);  frames until it is found again
	double cmb_u[2 * ANULL_MAX_NR];				// last generalized eigenvector (a warm start)
	int cmb_have_u;								// 1 if cmb_u holds one
	int cmb_on;									// 1 if the combined weights were in force last frame
	double Iprev[ANULL_MAX_NR], Qprev[ANULL_MAX_NR];	// the weights in force at the last frame

	double Iw[ANULL_MAX_NR], Qw[ANULL_MAX_NR];	// weights in force, ref = 1 + j0
	double info[ANULL_INFO_SIZE];
	double cinfo[ANULL_CMB_INFO_SIZE];			// combining's information
	double sinfo[ANULL_SRCH_INFO_SIZE];			// the search's figures, as published (GetEXTANULLSearchInfo ())

	CRITICAL_SECTION cs_update;
	CRITICAL_SECTION cs_feed;
	CRITICAL_SECTION cs_result;
	HANDLE sem[2];								// [0] a frame is ready, [1] exit
	HANDLE hExited;
	int thread_running;
	int id;										// this estimator's id
} anull, *ANULL;

static ANULL pan[MAX_EXT_ANULLS];

static __inline int tri (int i, int j, int nr)
{
	return i * nr - (i * (i - 1)) / 2 + (j - i);
}

static void getS (const double* Sb, int i, int j, int nr, double* re, double* im)
{
	if (i <= j)
	{
		int t = tri (i, j, nr);
		*re = Sb[2 * t + 0];
		*im = Sb[2 * t + 1];
	}
	else
	{
		int t = tri (j, i, nr);
		*re =  Sb[2 * t + 0];
		*im = -Sb[2 * t + 1];
	}
}

static void cmb_addbin (ANULL a, const double* Sb, const double* rot, double tw, double* M)
{
	int nr = a->nr, i, j, m;
	double rr[2 * ANULL_MAX_NR];
	for (i = 0; i < nr; i++) { rr[2 * i + 0] = 1.0; rr[2 * i + 1] = 0.0; }
	if (rot)
		for (m = 0; m < nr - 1; m++)
		{
			rr[2 * a->aux[m] + 0] = rot[2 * m + 0];
			rr[2 * a->aux[m] + 1] = rot[2 * m + 1];
		}
	for (i = 0; i < nr; i++)
		for (j = 0; j < nr; j++)
		{
			double re, im, pr, pi;
			getS (Sb, i, j, nr, &re, &im);
			pr = rr[2 * i + 0] * rr[2 * j + 0] + rr[2 * i + 1] * rr[2 * j + 1];
			pi = rr[2 * i + 1] * rr[2 * j + 0] - rr[2 * i + 0] * rr[2 * j + 1];
			M[2 * (i * nr + j) + 0] += tw * (re * pr - im * pi);
			M[2 * (i * nr + j) + 1] += tw * (re * pi + im * pr);
		}
}

static int choose_nfft (int rate)
{
	double target = (double)rate / ANULL_BIN_HZ;
	int n = ANULL_MIN_NFFT;
	while (n < ANULL_MAX_NFFT && (double)n * 1.41421356 < target) n *= 2;
	return n;
}

static void calc_bins (ANULL a)
{
	int k, n = a->nfft;
	double df = (double)a->rate / (double)n;
	double pb_lo = -a->f_high;
	double pb_hi = -a->f_low;
	double fc = 0.5 * (pb_lo + pb_hi);
	double hpb = 0.5 * (pb_hi - pb_lo);
	double edge = ANULL_EDGE * (double)a->rate;
	int ne = 0, np = 0;
	for (k = 0; k < n; k++)
	{
		double f = (k < n / 2) ? k * df : (k - n) * df;
		double d = fabs (f - fc);
		if (fabs (f) <= edge && d >= hpb + a->guard && d <= a->half_width) ne++;
		if (f >= pb_lo && f <= pb_hi) np++;
	}
	_aligned_free (a->bin);
	_aligned_free (a->fbin);
	_aligned_free (a->taper);
	_aligned_free (a->nw);
	_aligned_free (a->wk);
	_aligned_free (a->dk);
	_aligned_free (a->dsort);
	_aligned_free (a->inl);
	_aligned_free (a->cand);
	_aligned_free (a->pref);
	_aligned_free (a->Sc);
	_aligned_free (a->scn);
	_aligned_free (a->ctr);
	_aligned_free (a->cmbw);
	a->nest = ne;
	a->npb = np;
	a->bin   = (int*) malloc0 ((ne + np + 1) * sizeof (int));
	a->fbin  = (double*) malloc0 ((ne + np + 1) * sizeof (double));
	a->taper = (double*) malloc0 ((ne + 1) * sizeof (double));
	a->nw    = (double*) malloc0 ((ne + np + 1) * sizeof (double));
	a->wk    = (double*) malloc0 ((ne + np + 1) * (a->nr - 1 > 0 ? a->nr - 1 : 1) * sizeof (complex));
	a->dk    = (double*) malloc0 ((ne + np + 1) * sizeof (double));
	a->dsort = (double*) malloc0 ((ne + np + 1) * sizeof (double));
	a->inl   = (unsigned char*) malloc0 ((ne + np + 1) * sizeof (unsigned char));
	a->cand  = (unsigned char*) malloc0 ((ne + np + 1) * sizeof (unsigned char));
	a->pref  = (double*) malloc0 ((ne + np + 1) * sizeof (double));
	a->Sc    = (double*) malloc0 ((np + 1) * a->ntri * sizeof (complex));
	a->scn   = (double*) malloc0 ((np + 1) * sizeof (double));
	a->ctr   = (double*) malloc0 (2 * (ne + np + 1) * sizeof (double));
	a->cmbw  = (double*) malloc0 ((ne + 1) * a->ntri * sizeof (complex));
	ne = 0; np = 0;
	for (k = 0; k < n; k++)
	{
		double f = (k < n / 2) ? k * df : (k - n) * df;
		double d = fabs (f - fc);
		if (fabs (f) <= edge && d >= hpb + a->guard && d <= a->half_width)
		{
			a->bin[ne] = k;
			a->fbin[ne] = f - fc;
			a->taper[ne] = exp (-0.5 * (f - fc) * (f - fc) / (ANULL_TAPER_HZ * ANULL_TAPER_HZ));
			ne++;
		}
	}
	for (k = 0; k < n; k++)
	{
		double f = (k < n / 2) ? k * df : (k - n) * df;
		if (f >= pb_lo && f <= pb_hi)
		{
			a->bin[ne + np] = k;
			a->fbin[ne + np] = f - fc;
			np++;
		}
	}
}

typedef struct _annr
{
	NNET net;
	int nb, N, hop, L;							// the model: bins, STFT size, hop, lookahead (STFT frames)
	int decim;									// rate / ANULL_NNR_RATE
	int ntaps;									// taps of the decimating lowpass (a multiple of decim)
	double* taps;
	double* dl;									// delay line, 2 * ntaps (each sample written twice)
	int pos, ph;								// position, input samples since last output
	double gd;									// the lowpass's delay, input samples
	double* taps2;								// at 16 kHz, a lowpass to the passband half width
	double* dl2;								// its delay line (2 * nt2, complex)
	int pos2;									// its position
	double bw2;									// the half width taps2 was designed for, Hz
	double rin[2], rout[2];						// the rotations' phasors:  the input's, the audio's
	double tin;									// input samples so far (the worker's frames)
	double* abuf;								// the STFT's audio, N
	int nab;									// samples in abuf
	double* win;								// window: sqrt(Hann)
	double* tdin;
	fftw_complex* Xf;
	fftw_plan plan;
	double *xre, *xim, *yre, *yim;
	double* xhist;								// |X| of the last L + 1 STFT frames, nb each
	int nm, mhead, mcount;						// the masks:  a ring of nm STFT frames
	float* mring;								// |Y| / |X| per bin, nb each
	double* mtime;								// each frame's centre, input samples
	int D;										// the averages lag the newest frame by D frames
	int nring, rhead, rcount;					// the frames' spectra:  a ring of D + 1
	double* xring;								// [D + 1][nr][nfft], complex
	double* v;									// delayed frame's weight in the averages, per FFT bin
	double* fresh;								// per FFT bin:  how much is free of wanted signal
	double* mbin;								// scratch:  the mask, dB, per passband bin
	float* mmax;								// scratch:  the masks' maximum over a frame, nb
} annr, *ANNR;

static ANNR annr_create (ANULL a)
{
	ANNR n;
	int k, nb, nrate, N, hop, L;
	double lo, hi, fc, need;
	if (a->rate <= 0 || a->rate % ANULL_NNR_RATE != 0) return 0;
	if (!nnet_probe_slot (a->nnr_slot, &nb, &nrate, &N, &hop, &L, &lo, &hi) || nrate != ANULL_NNR_RATE) return 0;
	n = (ANNR) malloc0 (sizeof (annr));
	n->net = create_nnet_slot (a->nnr_slot, nb, L, ANULL_NNR_FLOOR_DB, (double)nrate / (double)hop, lo, hi);
	if (n->net == 0)
	{
		_aligned_free (n);
		return 0;
	}
	n->nb = nb; n->N = N; n->hop = hop; n->L = L;
	n->decim = a->rate / ANULL_NNR_RATE;
	fc = 0.5 * (ANULL_NNR_LP_PASS + ANULL_NNR_LP_STOP) / (double)a->rate;
	n->ntaps = (int)ceil (72.0 / (2.285 * TWOPI * (ANULL_NNR_LP_STOP - ANULL_NNR_LP_PASS) / (double)a->rate)) + 1;
	n->ntaps = ((n->ntaps + n->decim - 1) / n->decim) * n->decim;
	n->taps = (double*) malloc0 (n->ntaps * sizeof (double));
	{
		double sum = 0.0, c = 0.5 * (double)(n->ntaps - 1);
		for (k = 0; k < n->ntaps; k++)
		{
			double x = (double)k - c, r = x / c;
			double sinc = (x == 0.0) ? 2.0 * fc : sin (TWOPI * fc * x) / (PI * x);
			n->taps[k] = sinc * bessel_i0 (ANULL_NNR_LP_BETA * sqrt (1.0 - r * r)) / bessel_i0 (ANULL_NNR_LP_BETA);
			sum += n->taps[k];
		}
		for (k = 0; k < n->ntaps; k++) n->taps[k] /= sum;
		n->gd = c;
	}
	n->dl = (double*) malloc0 (2 * n->ntaps * sizeof (complex));
	n->taps2 = (double*) malloc0 (ANULL_NNR_BP_TAPS * sizeof (double));
	n->dl2 = (double*) malloc0 (2 * ANULL_NNR_BP_TAPS * sizeof (complex));
	n->bw2 = -1.0;
	n->rin[0] = n->rout[0] = 1.0;
	n->abuf = (double*) malloc0 (N * sizeof (double));
	n->win  = (double*) malloc0 (N * sizeof (double));
	for (k = 0; k < N; k++) n->win[k] = sqrt (hann (cos (TWOPI * (double)k / (double)N)));
	n->tdin = (double*) malloc0 (N * sizeof (double));
	n->Xf = (fftw_complex*) malloc0 ((N / 2 + 1) * sizeof (complex));
	n->plan = wdsp_plan_dft_r2c_1d (N, n->tdin, n->Xf, FFTW_ESTIMATE);
	n->xre = (double*) malloc0 (nb * sizeof (double));
	n->xim = (double*) malloc0 (nb * sizeof (double));
	n->yre = (double*) malloc0 (nb * sizeof (double));
	n->yim = (double*) malloc0 (nb * sizeof (double));
	n->xhist = (double*) malloc0 ((L + 1) * nb * sizeof (double));
	need = (0.5 * hop + 0.5 * N + (double)(L * hop) + 0.5 * (ANULL_NNR_BP_TAPS - 1)) * (double)n->decim + n->gd;
	n->D = (int)ceil (need / (double)a->nfft) + 1;
	n->nm = 4 * (n->D + 2) + 8;
	n->mring = (float*) malloc0 (n->nm * nb * sizeof (float));
	n->mtime = (double*) malloc0 (n->nm * sizeof (double));
	n->nring = n->D + 1;
	n->xring = (double*) malloc0 ((size_t)n->nring * a->nr * a->nfft * sizeof (complex));
	n->v     = (double*) malloc0 (a->nfft * sizeof (double));
	n->fresh = (double*) malloc0 (a->nfft * sizeof (double));
	n->mbin  = (double*) malloc0 (a->nfft * sizeof (double));
	n->mmax  = (float*) malloc0 (nb * sizeof (float));
	return n;
}

static void annr_destroy (ANNR n)
{
	if (n == 0) return;
	destroy_nnet (n->net);
	wdsp_destroy_plan (n->plan);
	_aligned_free (n->taps);
	_aligned_free (n->dl);
	_aligned_free (n->taps2);
	_aligned_free (n->dl2);
	_aligned_free (n->abuf);
	_aligned_free (n->win);
	_aligned_free (n->tdin);
	_aligned_free (n->Xf);
	_aligned_free (n->xre);
	_aligned_free (n->xim);
	_aligned_free (n->yre);
	_aligned_free (n->yim);
	_aligned_free (n->xhist);
	_aligned_free (n->mring);
	_aligned_free (n->mtime);
	_aligned_free (n->xring);
	_aligned_free (n->v);
	_aligned_free (n->fresh);
	_aligned_free (n->mbin);
	_aligned_free (n->mmax);
	_aligned_free (n);
}

static void annr_stft (ANNR n)
{
	int k;
	double tc;
	for (k = 0; k < n->N; k++) n->tdin[k] = n->abuf[k] * n->win[k];
	fftw_execute (n->plan);
	memmove (n->xhist + n->nb, n->xhist, (size_t)n->L * n->nb * sizeof (double));
	for (k = 0; k < n->nb; k++)
	{
		n->xre[k] = n->Xf[k][0];
		n->xim[k] = n->Xf[k][1];
		n->xhist[k] = sqrt (n->xre[k] * n->xre[k] + n->xim[k] * n->xim[k]);
	}
	run_nnet (n->net, n->xre, n->xim, n->yre, n->yim);
	tc = (n->tin - 1.0 - n->gd - 0.5 * (ANULL_NNR_BP_TAPS - 1) * (double)n->decim) - (double)(n->N - 1 - n->N / 2) * (double)n->decim
		 - (double)(n->L * n->hop) * (double)n->decim;
	n->mhead = (n->mhead + 1) % n->nm;
	for (k = 0; k < n->nb; k++)
	{
		double ym = sqrt (n->yre[k] * n->yre[k] + n->yim[k] * n->yim[k]), xm = n->xhist[n->L * n->nb + k];
		n->mring[n->mhead * n->nb + k] = (xm > 0.0) ? (float)(ym / xm) : 0.0f;
	}
	n->mtime[n->mhead] = tc;
	if (n->mcount < n->nm) n->mcount++;
}

static int annr_frame (ANULL a, double f_low, double f_high, double fshift, double** Xd)
{
	ANNR n = a->nnr;
	const double* x = a->work[a->ref];
	double fcw = 0.5 * (f_low + f_high), ac = fcw - fshift;
	double si[2], so[2], fd0, fd1, df = (double)a->rate / (double)a->nfft;
	int k, i, j, u, found = 0;
	si[0] = cos (TWOPI * fcw / (double)a->rate);  si[1] = sin (TWOPI * fcw / (double)a->rate);
	{
		double bw = 0.5 * fabs (f_high - f_low);
		if (fabs (bw - n->bw2) > 0.5)
		{
			double fc = bw / (double)ANULL_NNR_RATE, c = 0.5 * (ANULL_NNR_BP_TAPS - 1), sum = 0.0;
			for (k = 0; k < ANULL_NNR_BP_TAPS; k++)
			{
				double xx = (double)k - c, r = xx / c;
				double sinc = (xx == 0.0) ? 2.0 * fc : sin (TWOPI * fc * xx) / (PI * xx);
				n->taps2[k] = sinc * bessel_i0 (ANULL_NNR_LP_BETA * sqrt (1.0 - r * r)) / bessel_i0 (ANULL_NNR_LP_BETA);
				sum += n->taps2[k];
			}
			for (k = 0; k < ANULL_NNR_BP_TAPS; k++) n->taps2[k] /= sum;
			n->bw2 = bw;
		}
	}
	so[0] = cos (TWOPI * ac / (double)ANULL_NNR_RATE);  so[1] = -sin (TWOPI * ac / (double)ANULL_NNR_RATE);
	for (k = 0; k < a->nfft; k++)
	{
		double I = x[2 * k + 0], Q = x[2 * k + 1], yr, yi, t;
		yr = I * n->rin[0] - Q * n->rin[1];
		yi = I * n->rin[1] + Q * n->rin[0];
		t = n->rin[0] * si[0] - n->rin[1] * si[1];
		n->rin[1] = n->rin[0] * si[1] + n->rin[1] * si[0];
		n->rin[0] = t;
		n->dl[2 * n->pos + 0] = n->dl[2 * (n->pos + n->ntaps) + 0] = yr;
		n->dl[2 * n->pos + 1] = n->dl[2 * (n->pos + n->ntaps) + 1] = yi;
		n->pos = (n->pos + 1) % n->ntaps;
		n->tin += 1.0;
		if (++n->ph >= n->decim)
		{
			double zr = 0.0, zi = 0.0, ar;
			const double* d = n->dl + 2 * n->pos;
			n->ph = 0;
			for (j = 0; j < n->ntaps; j++)
			{
				zr += n->taps[j] * d[2 * j + 0];
				zi += n->taps[j] * d[2 * j + 1];
			}
			n->dl2[2 * n->pos2 + 0] = n->dl2[2 * (n->pos2 + ANULL_NNR_BP_TAPS) + 0] = zr;
			n->dl2[2 * n->pos2 + 1] = n->dl2[2 * (n->pos2 + ANULL_NNR_BP_TAPS) + 1] = zi;
			n->pos2 = (n->pos2 + 1) % ANULL_NNR_BP_TAPS;
			zr = zi = 0.0;
			d = n->dl2 + 2 * n->pos2;
			for (j = 0; j < ANULL_NNR_BP_TAPS; j++)
			{
				zr += n->taps2[j] * d[2 * j + 0];
				zi += n->taps2[j] * d[2 * j + 1];
			}
			ar = zr * n->rout[0] - zi * n->rout[1];
			t = n->rout[0] * so[0] - n->rout[1] * so[1];
			n->rout[1] = n->rout[0] * so[1] + n->rout[1] * so[0];
			n->rout[0] = t;
			n->abuf[n->nab++] = ar;
			if (n->nab == n->N)
			{
				annr_stft (n);
				memmove (n->abuf, n->abuf + n->hop, (n->N - n->hop) * sizeof (double));
				n->nab = n->N - n->hop;
			}
		}
	}
	{
		double m = sqrt (n->rin[0] * n->rin[0] + n->rin[1] * n->rin[1]);
		n->rin[0] /= m;  n->rin[1] /= m;
		m = sqrt (n->rout[0] * n->rout[0] + n->rout[1] * n->rout[1]);
		n->rout[0] /= m;  n->rout[1] /= m;
	}
	n->rhead = (n->rhead + 1) % n->nring;
	for (i = 0; i < a->nr; i++)
		memcpy (n->xring + 2 * ((size_t)n->rhead * a->nr + i) * a->nfft, a->X[i], a->nfft * sizeof (complex));
	if (n->rcount < n->nring) n->rcount++;
	if (n->rcount < n->nring) return 0;
	fd1 = n->tin - (double)n->D * (double)a->nfft;
	fd0 = fd1 - (double)a->nfft;
	for (k = 0; k < n->nb; k++) n->mmax[k] = 0.0f;
	for (j = 0; j < n->mcount; j++)
	{
		int s = (n->mhead - j + n->nm) % n->nm;
		double tc = n->mtime[s], hh = 0.5 * (double)(n->hop * n->decim);
		if (tc >= fd0 - hh && tc < fd1 + hh)
		{
			found = 1;
			for (k = 0; k < n->nb; k++)
				if (n->mring[s * n->nb + k] > n->mmax[k]) n->mmax[k] = n->mring[s * n->nb + k];
		}
	}
	for (k = 0; k < a->nfft; k++) n->v[k] = 1.0;
	for (j = 0; j < a->npb; j++)
	{
		u = a->nest + j;
		if (!found) { n->mbin[j] = 0.0; continue; }
		{
			double f = a->fbin[u] - fcw;
			double af = fabs (-f - fshift) / ((double)ANULL_NNR_RATE / (double)n->N), m;
			if (!(af < (double)(n->nb - 1))) m = n->mmax[n->nb - 1];
			else
			{
				int q = (int)af;
				m = n->mmax[q] + (af - (double)q) * (n->mmax[q + 1] - n->mmax[q]);
			}
			n->mbin[j] = 20.0 * log10 (m > 1.0e-6 ? m : 1.0e-6);
		}
	}
	(void)df;
	for (j = 0; j < a->npb; j++)
	{
		double m = n->mbin[j], w;
		if (j > 0 && n->mbin[j - 1] > m) m = n->mbin[j - 1];
		if (j < a->npb - 1 && n->mbin[j + 1] > m) m = n->mbin[j + 1];
		w = (ANULL_NNR_SKIP_DB - m) / (ANULL_NNR_SKIP_DB - ANULL_NNR_TRAIN_DB);
		if (w < 0.0) w = 0.0;
		if (w > 1.0) w = 1.0;
		n->v[a->bin[a->nest + j]] = w;
	}
	{
		int s = (n->rhead - n->D + n->nring) % n->nring;
		for (i = 0; i < a->nr; i++)
			Xd[i] = n->xring + 2 * ((size_t)s * a->nr + i) * a->nfft;
	}
	return 1;
}

static void calc_anull (ANULL a)
{
	int i, m;
	a->nfft = choose_nfft (a->rate);
	a->ntri = a->nr * (a->nr + 1) / 2;
	a->win = (double*) malloc0 (a->nfft * sizeof (double));
	for (i = 0; i < a->nfft; i++)
		a->win[i] = hann (cos (TWOPI * (double)i / (double)a->nfft));
	for (i = 0; i < a->nr; i++)
	{
		a->fill[i] = (double*) malloc0 (a->nfft * sizeof (complex));
		a->work[i] = (double*) malloc0 (a->nfft * sizeof (complex));
		a->X[i]    = (double*) malloc0 (a->nfft * sizeof (complex));
	}
	a->fin = (double*) malloc0 (a->nfft * sizeof (complex));
	a->plan = wdsp_plan_dft_1d (a->nfft, (fftw_complex*)a->fin, (fftw_complex*)a->X[0], FFTW_FORWARD, FFTW_ESTIMATE);
	a->aux = (int*) malloc0 (ANULL_MAX_NR * sizeof (int));
	for (i = 0, m = 0; i < a->nr; i++)
		if (i != a->ref) a->aux[m++] = i;
	a->alpha_min = (a->rate > 0) ? ((double)a->nfft / (double)a->rate) / a->tau : 1.0;
	if (a->alpha_min > 1.0) a->alpha_min = 1.0;
	a->nfill = 0;
	a->S = (double*) malloc0 (a->nfft * a->ntri * sizeof (complex));
	a->navg = 0;
	a->have_est = 0;
	a->bad_frames = 0;
	a->n_frames = a->n_sync = a->n_restarts = a->last_step = 0.0;
	a->good_valid = 0;
	a->good_tau = 0.0;
	a->bin = 0; a->fbin = 0; a->taper = 0; a->nw = 0; a->wk = 0; a->dk = 0; a->dsort = 0; a->inl = 0; a->cand = 0; a->pref = 0;
	a->Sc = 0; a->scn = 0; a->ctr = 0; a->cmbw = 0;
	calc_bins (a);
	memset (a->w, 0, sizeof (a->w));
	memset (a->slope, 0, sizeof (a->slope));
	a->coh = 0.0;
	a->depth = 0.0;
	a->inlier_frac = 0.0;
	a->bins_changed = 0;
	a->pb_mode = a->mode;
	a->pb_state = ANULL_PB_NONE;
	a->pb_nref = 0.0;
	a->pb_pref = 0.0;
	a->pb_obscured = 0;
	a->pb_recap_n = 0;
	memset (a->srch, 0, sizeof (a->srch));
	memset (a->sinfo, 0, sizeof (a->sinfo));
	a->nnr = (a->mode == ANULL_MODE_PB_NNR && a->nr > 1) ? annr_create (a) : 0;
	for (i = 0; i < ANULL_MAX_NR; i++)
	{
		a->Iw[i] = (i == a->ref) ? 1.0 : 0.0;
		a->Qw[i] = 0.0;
		a->Iprev[i] = a->Iw[i];
		a->Qprev[i] = 0.0;
	}
	a->alpha_c = (a->rate > 0) ? ((double)a->nfft / (double)a->rate) / ANULL_CMB_TAU : 1.0;
	if (a->alpha_c > 1.0) a->alpha_c = 1.0;
	a->neff_c = (2.0 - a->alpha_c) / a->alpha_c;
	a->cmbB_n = 0;
	a->cmbF_n = 0;
	a->cmbF_count = 0;
	a->cmb_have_u = 0;
	a->cmb_on = 0;
	memset (a->cinfo, 0, sizeof (a->cinfo));
	a->cinfo[ANULL_CMB_STATE] = a->combine ? (double)ANULL_CMB_WAITING : (double)ANULL_CMB_OFF;
}

static void decalc_anull (ANULL a)
{
	int i;
	wdsp_destroy_plan (a->plan);
	for (i = 0; i < a->nr; i++)
	{
		_aligned_free (a->fill[i]);
		_aligned_free (a->work[i]);
		_aligned_free (a->X[i]);
		a->fill[i] = a->work[i] = a->X[i] = 0;
	}
	_aligned_free (a->fin);
	_aligned_free (a->win);
	_aligned_free (a->aux);
	_aligned_free (a->bin);
	_aligned_free (a->fbin);
	_aligned_free (a->taper);
	_aligned_free (a->nw);
	_aligned_free (a->S);
	_aligned_free (a->wk);
	_aligned_free (a->dk);
	_aligned_free (a->dsort);
	_aligned_free (a->inl);
	_aligned_free (a->cand);
	_aligned_free (a->pref);
	_aligned_free (a->Sc);
	_aligned_free (a->scn);
	_aligned_free (a->ctr);
	_aligned_free (a->cmbw);
	a->Sc = 0; a->scn = 0; a->ctr = 0; a->cmbw = 0;
	annr_destroy (a->nnr);
	a->nnr = 0;
}

static double anull_select (double* v, int n, int k)
{
	int lo = 0, hi = n - 1;
	while (lo < hi)
	{
		double piv = v[(lo + hi) / 2];
		int i = lo, j = hi;
		while (i <= j)
		{
			while (v[i] < piv) i++;
			while (v[j] > piv) j--;
			if (i <= j)
			{
				double t = v[i]; v[i] = v[j]; v[j] = t;
				i++; j--;
			}
		}
		if (k <= j) hi = j;
		else if (k >= i) lo = i;
		else break;
	}
	return v[k];
}

static double anull_median (double* v, int n)
{
	return anull_select (v, n, n / 2);
}

static int csolve (int n, double* M, double* b, double* x)
{
	int i, j, k, p;
	for (k = 0; k < n; k++)
	{
		double best = -1.0;
		p = k;
		for (i = k; i < n; i++)
		{
			double m = M[2 * (i * n + k) + 0] * M[2 * (i * n + k) + 0] + M[2 * (i * n + k) + 1] * M[2 * (i * n + k) + 1];
			if (m > best) { best = m; p = i; }
		}
		if (best <= 1.0e-300) return 0;
		if (p != k)
		{
			for (j = 0; j < n; j++)
			{
				double tr = M[2 * (k * n + j) + 0], ti = M[2 * (k * n + j) + 1];
				M[2 * (k * n + j) + 0] = M[2 * (p * n + j) + 0];
				M[2 * (k * n + j) + 1] = M[2 * (p * n + j) + 1];
				M[2 * (p * n + j) + 0] = tr;
				M[2 * (p * n + j) + 1] = ti;
			}
			{
				double tr = b[2 * k + 0], ti = b[2 * k + 1];
				b[2 * k + 0] = b[2 * p + 0]; b[2 * k + 1] = b[2 * p + 1];
				b[2 * p + 0] = tr; b[2 * p + 1] = ti;
			}
		}
		for (i = k + 1; i < n; i++)
		{
			double pr = M[2 * (k * n + k) + 0], pi = M[2 * (k * n + k) + 1];
			double qr = M[2 * (i * n + k) + 0], qi = M[2 * (i * n + k) + 1];
			double den = pr * pr + pi * pi;
			double fr = (qr * pr + qi * pi) / den, fi = (qi * pr - qr * pi) / den;
			for (j = k; j < n; j++)
			{
				double mr = M[2 * (k * n + j) + 0], mi = M[2 * (k * n + j) + 1];
				M[2 * (i * n + j) + 0] -= fr * mr - fi * mi;
				M[2 * (i * n + j) + 1] -= fr * mi + fi * mr;
			}
			b[2 * i + 0] -= fr * b[2 * k + 0] - fi * b[2 * k + 1];
			b[2 * i + 1] -= fr * b[2 * k + 1] + fi * b[2 * k + 0];
		}
	}
	for (i = n - 1; i >= 0; i--)
	{
		double sr = b[2 * i + 0], si = b[2 * i + 1];
		double pr, pi, den;
		for (j = i + 1; j < n; j++)
		{
			double mr = M[2 * (i * n + j) + 0], mi = M[2 * (i * n + j) + 1];
			sr -= mr * x[2 * j + 0] - mi * x[2 * j + 1];
			si -= mr * x[2 * j + 1] + mi * x[2 * j + 0];
		}
		pr = M[2 * (i * n + i) + 0]; pi = M[2 * (i * n + i) + 1];
		den = pr * pr + pi * pi;
		x[2 * i + 0] = (sr * pr + si * pi) / den;
		x[2 * i + 1] = (si * pr - sr * pi) / den;
	}
	return 1;
}

static int solve_sums (ANULL a, const double* Sb, const double* rot, double* w)
{
	int na = a->nr - 1, m, n;
	double M[2 * NAUX * NAUX], p[2 * NAUX];
	for (m = 0; m < na; m++)
	{
		double re, im, cr = 1.0, ci = 0.0;
		if (rot) { cr = rot[2 * m + 0]; ci = rot[2 * m + 1]; }
		getS (Sb, a->ref, a->aux[m], a->nr, &re, &im);
		p[2 * m + 0] = -(re * cr + im * ci);
		p[2 * m + 1] = -(im * cr - re * ci);
		for (n = 0; n < na; n++)
		{
			double nr_ = 1.0, ni = 0.0, tr, ti;
			if (rot) { nr_ = rot[2 * n + 0]; ni = rot[2 * n + 1]; }
			getS (Sb, a->aux[n], a->aux[m], a->nr, &re, &im);
			tr = re * nr_ - im * ni; ti = re * ni + im * nr_;
			M[2 * (m * na + n) + 0] = tr * cr + ti * ci;
			M[2 * (m * na + n) + 1] = ti * cr - tr * ci;
		}
	}
	if (na == 1)
	{
		double den = M[0] * M[0] + M[1] * M[1];
		if (den <= 1.0e-300) return 0;
		w[0] = (p[0] * M[0] + p[1] * M[1]) / den;
		w[1] = (p[1] * M[0] - p[0] * M[1]) / den;
		return 1;
	}
	return csolve (na, M, p, w);
}

static void derot (ANULL a, int u, double* rot)
{
	int m;
	for (m = 0; m < a->nr - 1; m++)
	{
		double ph = a->slope[m] * a->fbin[u];
		rot[2 * m + 0] = cos (ph);
		rot[2 * m + 1] = sin (ph);
	}
}

static void geometric_median (ANULL a, double* med, int warm)
{
	int na = a->nr - 1, k, m, it, d2 = 2 * na;
	if (!warm)
		for (m = 0; m < d2; m++)
		{
			int n = 0;
			for (k = 0; k < a->nest; k++)
				if (a->cand[k]) a->dsort[n++] = a->wk[k * d2 + m];
			med[m] = anull_median (a->dsort, n);
		}
	for (it = 0; it < 20; it++)
	{
		double num[2 * NAUX], den = 0.0, change = 0.0, scale = 0.0;
		memset (num, 0, sizeof (num));
		for (k = 0; k < a->nest; k++)
		{
			double d = 0.0, iw;
			if (!a->cand[k]) continue;
			for (m = 0; m < d2; m++)
			{
				double t = a->wk[k * d2 + m] - med[m];
				d += t * t;
			}
			d = sqrt (d) + 1.0e-12;
			iw = 1.0 / d;
			for (m = 0; m < d2; m++) num[m] += a->wk[k * d2 + m] * iw;
			den += iw;
		}
		for (m = 0; m < d2; m++)
		{
			double nm = num[m] / den;
			change += (nm - med[m]) * (nm - med[m]);
			scale += nm * nm;
			med[m] = nm;
		}
		if (change <= 1.0e-14 * (scale + 1.0e-30)) break;
	}
}

static void select_inliers (ANULL a, const double* med)
{
	int na = a->nr - 1, k, m, d2 = 2 * na, n = 0;
	double mad;
	for (k = 0; k < a->nest; k++)
	{
		double d = 0.0;
		for (m = 0; m < d2; m++)
		{
			double t = a->wk[k * d2 + m] - med[m];
			d += t * t;
		}
		a->dk[k] = sqrt (d);
		if (a->cand[k]) a->dsort[n++] = a->dk[k];
	}
	mad = anull_median (a->dsort, n) + 1.0e-300;
	n = 0;
	for (k = 0; k < a->nest; k++)
	{
		a->inl[k] = (a->dk[k] <= ANULL_C_INLIER * mad);
		n += a->inl[k];
	}
	a->inlier_frac = a->nest > 0 ? (double)n / (double)a->nest : 0.0;
}

static void slope_update (ANULL a, const double* med)
{
	int na = a->nr - 1, k, m, d2 = 2 * na;
	for (m = 0; m < na; m++)
	{
		double sxy = 0.0, sxx = 0.0, su = 0.0, sx = 0.0, sy = 0.0, den;
		double mr = med[2 * m + 0], mi = med[2 * m + 1];
		for (k = 0; k < a->nest; k++)
		{
			if (a->inl[k])
			{
				double wr = a->wk[k * d2 + 2 * m + 0], wi = a->wk[k * d2 + 2 * m + 1];
				double ph = atan2 (wi * mr - wr * mi, wr * mr + wi * mi);
				double re, im, u, x = a->fbin[k];
				getS (a->S + 2 * a->bin[k] * a->ntri, a->aux[m], a->aux[m], a->nr, &re, &im);
				u = re;
				sxy += u * x * ph;
				sxx += u * x * x;
				sy += u * ph;
				sx += u * x;
				su += u;
			}
		}
		den = su * sxx - sx * sx;
		if (den > 1.0e-12 * su * sxx) a->slope[m] += (su * sxy - sx * sy) / den;
	}
}

static void perbin_weights (ANULL a)
{
	int na = a->nr - 1, k, m, d2 = 2 * na;
	double rot[2 * NAUX];
	for (k = 0; k < a->nest; k++)
	{
		derot (a, k, rot);
		if (!solve_sums (a, a->S + 2 * a->bin[k] * a->ntri, rot, a->wk + k * d2))
			for (m = 0; m < d2; m++) a->wk[k * d2 + m] = 1.0e30;
	}
}

static void bin_sums (ANULL a, int k, double tw, double* Msum, double* psum, double* rrsum)
{
	int na = a->nr - 1, i, j;
	double rot[2 * NAUX], re, im;
	const double* Sb = a->S + 2 * a->bin[k] * a->ntri;
	derot (a, k, rot);
	getS (Sb, a->ref, a->ref, a->nr, &re, &im);
	*rrsum += tw * re;
	for (i = 0; i < na; i++)
	{
		double cr = rot[2 * i + 0], ci = rot[2 * i + 1];
		getS (Sb, a->ref, a->aux[i], a->nr, &re, &im);
		psum[2 * i + 0] += tw * (re * cr + im * ci);
		psum[2 * i + 1] += tw * (im * cr - re * ci);
		for (j = 0; j < na; j++)
		{
			double nr_ = rot[2 * j + 0], ni = rot[2 * j + 1], tr, ti;
			getS (Sb, a->aux[i], a->aux[j], a->nr, &re, &im);
			tr = re * cr - im * ci; ti = re * ci + im * cr;
			Msum[2 * (i * na + j) + 0] += tw * (tr * nr_ + ti * ni);
			Msum[2 * (i * na + j) + 1] += tw * (ti * nr_ - tr * ni);
		}
	}
}

static double resid_power (int na, const double* w, const double* Msum, const double* psum, double rrsum)
{
	int i, j;
	double Py = rrsum;
	for (i = 0; i < na; i++)
	{
		Py += 2.0 * (w[2 * i + 0] * psum[2 * i + 0] + w[2 * i + 1] * psum[2 * i + 1]);
		for (j = 0; j < na; j++)
		{
			double ar = w[2 * i + 0] * w[2 * j + 0] + w[2 * i + 1] * w[2 * j + 1];
			double ai = w[2 * i + 1] * w[2 * j + 0] - w[2 * i + 0] * w[2 * j + 1];
			Py += ar * Msum[2 * (i * na + j) + 0] - ai * Msum[2 * (i * na + j) + 1];
		}
	}
	return Py;
}

static int final_solve (ANULL a, double* u, double* Pref, double* Py)
{
	int na = a->nr - 1, nu = 2 * na, i, j, q, r, k, n_in = 0;
	double A[2 * NU * NU], b[2 * NU];
	double Msum[2 * NAUX * NAUX], psum[2 * NAUX], rrsum = 0.0;
	memset (A, 0, sizeof (A));
	memset (b, 0, sizeof (b));
	memset (Msum, 0, sizeof (Msum));
	memset (psum, 0, sizeof (psum));
	for (k = 0; k < a->nest; k++)
	{
		double Mk[2 * NAUX * NAUX], pk[2 * NAUX], rr = 0.0, bq[2], tw;
		if (!a->inl[k]) continue;
		memset (Mk, 0, sizeof (Mk));
		memset (pk, 0, sizeof (pk));
		bin_sums (a, k, 1.0, Mk, pk, &rr);
		if (rr <= 0.0) { a->inl[k] = 0; continue; }
		tw = a->nw[k] = a->taper[k] / rr;
		bq[0] = 1.0;
		bq[1] = a->fbin[k] / ANULL_TAPER_HZ;
		for (q = 0; q < 2; q++)
			for (i = 0; i < na; i++)
			{
				int ra = q * na + i;
				b[2 * ra + 0] += tw * bq[q] * pk[2 * i + 0];
				b[2 * ra + 1] += tw * bq[q] * pk[2 * i + 1];
				for (r = 0; r < 2; r++)
					for (j = 0; j < na; j++)
					{
						int cb = r * na + j;
						double f = tw * bq[q] * bq[r];
						A[2 * (ra * nu + cb) + 0] += f * Mk[2 * (j * na + i) + 0];
						A[2 * (ra * nu + cb) + 1] += f * Mk[2 * (j * na + i) + 1];
					}
			}
		for (i = 0; i < 2 * na * na; i++) Msum[i] += tw * Mk[i];
		for (i = 0; i < 2 * na; i++) psum[i] += tw * pk[i];
		rrsum += tw * rr;
		n_in++;
	}
	if (n_in < ANULL_MIN_INLIERS) return 0;
	for (i = 0; i < 2 * nu; i++) b[i] = -b[i];
	if (!csolve (nu, A, b, u)) return 0;
	*Pref = rrsum;
	*Py = resid_power (na, u, Msum, psum, rrsum);
	return n_in;
}

static int trim_inliers (ANULL a, const double* u)
{
	int na = a->nr - 1, k, i, n = 0, kept = 0;
	double med;
	for (k = 0; k < a->nest; k++)
	{
		double Mk[2 * NAUX * NAUX], pk[2 * NAUX], v[2 * NAUX], rr = 0.0, x;
		if (!a->inl[k]) continue;
		memset (Mk, 0, sizeof (Mk));
		memset (pk, 0, sizeof (pk));
		bin_sums (a, k, 1.0, Mk, pk, &rr);
		x = a->fbin[k] / ANULL_TAPER_HZ;
		for (i = 0; i < na; i++)
		{
			v[2 * i + 0] = u[2 * i + 0] + x * u[2 * (na + i) + 0];
			v[2 * i + 1] = u[2 * i + 1] + x * u[2 * (na + i) + 1];
		}
		a->dk[k] = rr > 0.0 ? resid_power (na, v, Mk, pk, rr) / rr : 0.0;
		a->dsort[n++] = a->dk[k];
	}
	if (n == 0) return 0;
	med = anull_median (a->dsort, n);
	for (k = 0; k < a->nest; k++)
		if (a->inl[k] && a->dk[k] <= ANULL_TRIM * med) kept++;
	if (kept < ANULL_MIN_INLIERS || kept == n) return n;
	for (k = 0; k < a->nest; k++)
		if (a->inl[k] && a->dk[k] > ANULL_TRIM * med) a->inl[k] = 0;
	return kept;
}

static void select_candidates (ANULL a)
{
	int na = a->nr - 1, k, i, j, nq = 0, nc = 0, kq;
	double thr;
	for (k = 0; k < a->nest; k++)
	{
		double Mk[2 * NAUX * NAUX], pk[2 * NAUX], M[2 * NAUX * NAUX], p[2 * NAUX], w[2 * NAUX], rr = 0.0, rho = 1.0;
		memset (Mk, 0, sizeof (Mk));
		memset (pk, 0, sizeof (pk));
		bin_sums (a, k, 1.0, Mk, pk, &rr);
		for (i = 0; i < na; i++)
		{
			p[2 * i + 0] = -pk[2 * i + 0];
			p[2 * i + 1] = -pk[2 * i + 1];
			for (j = 0; j < na; j++)
			{
				M[2 * (i * na + j) + 0] = Mk[2 * (j * na + i) + 0];
				M[2 * (i * na + j) + 1] = Mk[2 * (j * na + i) + 1];
			}
		}
		if (rr > 0.0 && csolve (na, M, p, w)) rho = resid_power (na, w, Mk, pk, rr) / rr;
		a->pref[k] = rr;
		a->dk[k] = rho;
		a->dsort[k] = rr;
		a->cand[k] = 1;
	}
	kq = (int)(ANULL_FLOOR_FRAC * (double)a->nest);
	if (kq < ANULL_MIN_INLIERS) kq = ANULL_MIN_INLIERS;
	if (kq > a->nest - 1) kq = a->nest - 1;
	thr = anull_select (a->dsort, a->nest, kq);
	for (k = 0; k < a->nest; k++)
		if (a->pref[k] <= thr)
		{
			nq++;
			if (a->dk[k] <= ANULL_COH_RATIO) nc++;
		}
	if (nc < ANULL_MIN_INLIERS || (double)nc < ANULL_FLOOR_COH * (double)nq) return;
	for (k = 0; k < a->nest; k++)
		a->cand[k] = (a->pref[k] <= thr && a->dk[k] <= ANULL_COH_RATIO);
}

static void estimate (ANULL a)
{
	int na = a->nr - 1, pass, n_all, n_in;
	double med[2 * NAUX], w[2 * NU];
	double Pref = 0.0, Py = 0.0;
	if (a->nest < ANULL_MIN_INLIERS || na < 1) { a->have_est = 0; return; }
	memset (a->slope, 0, sizeof (a->slope));
	select_candidates (a);
	for (pass = 0; pass < 2; pass++)
	{
		perbin_weights (a);
		geometric_median (a, med, pass > 0);
		select_inliers (a, med);
		slope_update (a, med);
	}
	perbin_weights (a);
	geometric_median (a, med, 1);
	select_inliers (a, med);
	if (!(n_all = final_solve (a, w, &Pref, &Py))) { a->have_est = 0; return; }
	n_in = trim_inliers (a, w);
	if (n_in < n_all && !final_solve (a, w, &Pref, &Py)) { a->have_est = 0; return; }
	a->inlier_frac = (double)n_in / (double)a->nest;
	if (Py < 0.0) Py = 0.0;
	memcpy (a->w, w, 2 * na * sizeof (double));
	a->coh = Pref > 0.0 ? 1.0 - Py / Pref : 0.0;
	if (a->coh < 0.0) a->coh = 0.0;
	if (a->coh > 1.0) a->coh = 1.0;
	a->depth = (Py > 0.0 && Pref > 0.0) ? -10.0 * log10 (Py / Pref) : 300.0;
	a->have_est = 1;
	if (a->coh >= 0.5 && a->navg >= ANULL_MIN_FRAMES)
	{
		double tau = a->slope[0] / TWOPI;
		if (a->good_valid)
		{
			double step = (tau - a->good_tau) * (double)a->rate;
			if (fabs (step) >= ANULL_SYNC_STEP)
			{
				a->n_sync += 1.0;
				a->last_step = step;
			}
		}
		a->good_tau = tau;
		a->good_valid = 1;
	}
}

static int pb_median (ANULL a, const double* centre, double radius, double* med)
{
	int na = a->nr - 1, d2 = 2 * na, u, m, it, lo = a->nest, hi = a->nest + a->npb, nc = 0;
	double num[2 * NAUX], den = 0.0;
	if (centre)
	{
		double cn = 0.0;
		for (m = 0; m < d2; m++) cn += centre[m] * centre[m];
		cn = sqrt (cn);
		for (u = lo; u < hi; u++)
			if (a->cand[u])
			{
				double d = 0.0;
				for (m = 0; m < d2; m++)
				{
					double t = a->wk[u * d2 + m] - centre[m];
					d += t * t;
				}
				if (sqrt (d) > radius * cn) a->cand[u] = 0;
			}
	}
	memset (num, 0, sizeof (num));
	for (u = lo; u < hi; u++)
		if (a->cand[u])
		{
			nc++;
			for (m = 0; m < d2; m++) num[m] += a->pref[u] * a->wk[u * d2 + m];
			den += a->pref[u];
		}
	for (m = 0; m < d2; m++) med[m] = den > 0.0 ? num[m] / den : 0.0;
	for (it = 0; it < 20; it++)
	{
		double change = 0.0, scale = 0.0;
		memset (num, 0, sizeof (num));
		den = 0.0;
		for (u = lo; u < hi; u++)
		{
			double d = 0.0, iw;
			if (!a->cand[u]) continue;
			for (m = 0; m < d2; m++)
			{
				double t = a->wk[u * d2 + m] - med[m];
				d += t * t;
			}
			iw = a->pref[u] / (sqrt (d) + 1.0e-12);
			for (m = 0; m < d2; m++) num[m] += a->wk[u * d2 + m] * iw;
			den += iw;
		}
		if (den <= 0.0) break;
		for (m = 0; m < d2; m++)
		{
			double nm = num[m] / den;
			change += (nm - med[m]) * (nm - med[m]);
			scale += nm * nm;
			med[m] = nm;
		}
		if (change <= 1.0e-14 * (scale + 1.0e-30)) break;
	}
	return nc;
}

static void pb_search_figures (ANULL a, int nnr, int have_bins)
{
	int na = a->nr - 1, d2 = 2 * na, lo = a->nest, hi = a->nest + a->npb, u, i, j, m, nc = 0, nfree = 0, n = 0;
	double best = 0.0, gcoh = 0.0;
	if (have_bins)
	{
		for (u = lo; u < hi; u++)
		{
			double cu;
			if (nnr && a->nnr->fresh[a->bin[u]] < ANULL_NNR_FRESH) continue;
			if (a->pref[u] <= 0.0) continue;
			nfree++;
			cu = 1.0 - a->dk[u];
			if (cu > 1.0) cu = 1.0;
			if (cu > best) best = cu;
			nc += a->cand[u];
		}
		if (nc > 0)
		{
			double c[2 * NAUX], cn = 0.0, Msum[2 * NAUX * NAUX], psum[2 * NAUX], M[2 * NAUX * NAUX], p[2 * NAUX], w[2 * NAUX], rrsum = 0.0;
			pb_median (a, 0, 0.0, c);
			for (m = 0; m < d2; m++) cn += c[m] * c[m];
			cn = sqrt (cn);
			memset (Msum, 0, sizeof (Msum));
			memset (psum, 0, sizeof (psum));
			for (u = lo; u < hi; u++)
			{
				double d = 0.0;
				if (!a->cand[u]) continue;
				for (m = 0; m < d2; m++)
				{
					double t = a->wk[u * d2 + m] - c[m];
					d += t * t;
				}
				if (sqrt (d) <= ANULL_PB_RADIUS * cn)
				{
					n++;
					bin_sums (a, u, 1.0, Msum, psum, &rrsum);
				}
			}
			if (n > 0 && rrsum > 0.0)
			{
				for (i = 0; i < na; i++)
				{
					p[2 * i + 0] = -psum[2 * i + 0];
					p[2 * i + 1] = -psum[2 * i + 1];
					for (j = 0; j < na; j++)
					{
						M[2 * (i * na + j) + 0] = Msum[2 * (j * na + i) + 0];
						M[2 * (i * na + j) + 1] = Msum[2 * (j * na + i) + 1];
					}
				}
				if (csolve (na, M, p, w))
				{
					double Py = resid_power (na, w, Msum, psum, rrsum);
					gcoh = 1.0 - Py / rrsum;
					if (gcoh < 0.0) gcoh = 0.0;
					if (gcoh > 1.0) gcoh = 1.0;
				}
			}
		}
	}
	a->srch[ANULL_SRCH_LOOKS] += 1.0;
	a->srch[ANULL_SRCH_GROUP] = (double)n;
	a->srch[ANULL_SRCH_NEEDED] = (double)ANULL_MIN_INLIERS;
	a->srch[ANULL_SRCH_GROUP_COH] = gcoh;
	a->srch[ANULL_SRCH_BEST_BIN] = best;
	a->srch[ANULL_SRCH_COHERENT] = (double)nc;
	a->srch[ANULL_SRCH_FREE] = (double)nfree;
	a->srch[ANULL_SRCH_PB_BINS] = (double)a->npb;
}

#define PB_TRACK		0
#define PB_ACQUIRE		1
#define PB_RECAPTURE	2

static int pb_estimate (ANULL a, int job)
{
	int na = a->nr - 1, d2 = 2 * na, lo = a->nest, hi = a->nest + a->npb, u, i, j, m, nc = 0, n = 0;
	int nnr = (a->pb_mode == ANULL_MODE_PB_NNR && a->nnr != 0);
	double c[2 * NAUX], cn = 0.0, ppb = 0.0;
	memset (a->slope, 0, sizeof (a->slope));
	if (a->npb < ANULL_MIN_INLIERS || na < 1)
	{
		if (job == PB_ACQUIRE) pb_search_figures (a, nnr, 0);
		return 0;
	}
	for (u = lo; u < hi; u++)
	{
		double Mk[2 * NAUX * NAUX], pk[2 * NAUX], M[2 * NAUX * NAUX], p[2 * NAUX], rr = 0.0, rho = 1.0;
		memset (Mk, 0, sizeof (Mk));
		memset (pk, 0, sizeof (pk));
		bin_sums (a, u, 1.0, Mk, pk, &rr);
		for (i = 0; i < na; i++)
		{
			p[2 * i + 0] = -pk[2 * i + 0];
			p[2 * i + 1] = -pk[2 * i + 1];
			for (j = 0; j < na; j++)
			{
				M[2 * (i * na + j) + 0] = Mk[2 * (j * na + i) + 0];
				M[2 * (i * na + j) + 1] = Mk[2 * (j * na + i) + 1];
			}
		}
		if (rr > 0.0 && csolve (na, M, p, a->wk + u * d2))
			rho = resid_power (na, a->wk + u * d2, Mk, pk, rr) / rr;
		else
			for (m = 0; m < d2; m++) a->wk[u * d2 + m] = 1.0e30;
		a->pref[u] = rr;
		a->dk[u] = rho;
		a->cand[u] = (rho <= 1.0 - ANULL_PB_COH);
		if (nnr && a->nnr->fresh[a->bin[u]] < ANULL_NNR_FRESH) a->cand[u] = 0;
		nc += a->cand[u];
		ppb += rr;
	}
	if (job == PB_ACQUIRE) pb_search_figures (a, nnr, 1);
	if (nc < ANULL_MIN_INLIERS || ppb <= 0.0) return 0;
	if (job == PB_ACQUIRE)
		pb_median (a, 0, 0.0, c);
	else if (job == PB_RECAPTURE)
	{
		if (pb_median (a, a->w, ANULL_PB_CAPTURE, c) < ANULL_MIN_INLIERS) return 0;
	}
	else
		memcpy (c, a->w, d2 * sizeof (double));
	for (m = 0; m < d2; m++) cn += c[m] * c[m];
	cn = sqrt (cn);
	for (u = lo; u < hi; u++)
	{
		double d = 0.0;
		for (m = 0; m < d2; m++)
		{
			double t = a->wk[u * d2 + m] - c[m];
			d += t * t;
		}
		a->dsort[u] = sqrt (d);
		if (a->cand[u] && a->dsort[u] <= ANULL_PB_RADIUS * cn) n++;
	}
	if (n < ANULL_MIN_INLIERS) return 0;
	if (!nnr && job != PB_ACQUIRE && ppb > ANULL_PB_RISE * a->pb_pref) return 0;
	if (!nnr && job == PB_TRACK && (double)n < ANULL_PB_KEEP * a->pb_nref) return 0;
	if (job == PB_RECAPTURE)
	{
		double d = 0.0;
		for (m = 0; m < d2; m++) d += (c[m] - a->pb_recap[m]) * (c[m] - a->pb_recap[m]);
		if (a->pb_recap_n > 0 && sqrt (d) <= ANULL_PB_RADIUS * cn)
			a->pb_recap_n++;
		else
			a->pb_recap_n = 1;
		memcpy (a->pb_recap, c, d2 * sizeof (double));
		if (a->pb_recap_n < ANULL_PB_RECAP_EST) return 0;
	}
	{
		double Msum[2 * NAUX * NAUX], psum[2 * NAUX], M[2 * NAUX * NAUX], p[2 * NAUX], w[2 * NAUX], rrsum = 0.0, Py;
		memset (Msum, 0, sizeof (Msum));
		memset (psum, 0, sizeof (psum));
		for (u = lo; u < hi; u++)
			if (a->cand[u] && a->dsort[u] <= ANULL_PB_RADIUS * cn)
				bin_sums (a, u, 1.0, Msum, psum, &rrsum);
		for (i = 0; i < na; i++)
		{
			p[2 * i + 0] = -psum[2 * i + 0];
			p[2 * i + 1] = -psum[2 * i + 1];
			for (j = 0; j < na; j++)
			{
				M[2 * (i * na + j) + 0] = Msum[2 * (j * na + i) + 0];
				M[2 * (i * na + j) + 1] = Msum[2 * (j * na + i) + 1];
			}
		}
		if (rrsum <= 0.0 || !csolve (na, M, p, w)) return 0;
		Py = resid_power (na, w, Msum, psum, rrsum);
		if (Py < 0.0) Py = 0.0;
		for (u = lo; u < hi; u++)
		{
			a->inl[u] = (a->cand[u] && a->dsort[u] <= ANULL_PB_RADIUS * cn);
			a->nw[u] = 1.0;
		}
		memcpy (a->w, w, d2 * sizeof (double));
		a->coh = 1.0 - Py / rrsum;
		if (a->coh < 0.0) a->coh = 0.0;
		if (a->coh > 1.0) a->coh = 1.0;
		a->depth = Py > 0.0 ? -10.0 * log10 (Py / rrsum) : 300.0;
		a->inlier_frac = (double)n / (double)a->npb;
		if (!nnr)
		{
			memset (a->cmbB, 0, sizeof (a->cmbB));
			a->cmbB_n = 0;
			if (job == PB_ACQUIRE) memset (a->cmbR, 0, sizeof (a->cmbR));
			for (u = lo; u < hi; u++)
				if (a->inl[u])
				{
					cmb_addbin (a, a->S + 2 * a->bin[u] * a->ntri, 0, 1.0, a->cmbB);
					a->cmbB_n++;
				}
				else if (job == PB_ACQUIRE)
					cmb_addbin (a, a->S + 2 * a->bin[u] * a->ntri, 0, 1.0, a->cmbR);
		}
		if (job == PB_ACQUIRE)
		{
			a->pb_nref = (double)n;
			a->pb_pref = ppb;
		}
		else
		{
			double b = (double)ANULL_EST_EVERY * (double)a->nfft / ((double)a->rate * ANULL_PB_USUAL_TAU);
			if (job == PB_RECAPTURE) a->pb_nref = (double)n;
			a->pb_nref += ((double)n - a->pb_nref) * b;
			a->pb_pref += (ppb - a->pb_pref) * b;
		}
		a->pb_recap_n = 0;
	}
	return 1;
}

static void pb_step (ANULL a, double alpha_min)
{
	if (a->pb_state == ANULL_PB_ACQUIRING)
	{
		double nd = 1.0 / alpha_min + 0.5;
		int need = (nd < 1.0e9) ? (int)nd : 1000000000;
		if (need < ANULL_MIN_FRAMES) need = ANULL_MIN_FRAMES;
		if (a->navg >= need)
		{
			a->pb_state = pb_estimate (a, PB_ACQUIRE) ? ANULL_PB_ACQUIRED : ANULL_PB_NONE;
			a->pb_obscured = 0;
			a->pb_recap_n = 0;
			a->est_count = 0;
		}
	}
	else if (a->pb_state == ANULL_PB_ACQUIRED && ++a->est_count >= ANULL_EST_EVERY)
	{
		if (a->pb_obscured)
			a->pb_obscured = !pb_estimate (a, PB_RECAPTURE);
		else if (!pb_estimate (a, PB_TRACK))
		{
			a->pb_obscured = 1;
			a->pb_recap_n = 0;
		}
		a->est_count = 0;
	}
	a->have_est = (a->pb_state == ANULL_PB_ACQUIRED);
}

static void pb_step_nnr (ANULL a)
{
	if (a->navg >= ANULL_MIN_FRAMES && ++a->est_count >= ANULL_EST_EVERY)
	{
		a->est_count = 0;
		if (a->pb_state != ANULL_PB_ACQUIRED)
		{
			if (pb_estimate (a, PB_ACQUIRE))
			{
				a->pb_state = ANULL_PB_ACQUIRED;
				a->pb_obscured = 0;
				a->pb_recap_n = 0;
			}
		}
		else if (a->pb_obscured)
			a->pb_obscured = !pb_estimate (a, PB_RECAPTURE);
		else if (!pb_estimate (a, PB_TRACK))
		{
			a->pb_obscured = 1;
			a->pb_recap_n = 0;
		}
	}
	a->have_est = (a->pb_state == ANULL_PB_ACQUIRED);
}

static int cmb_chol (int n, const double* B, double* L)
{
	int i, j, k;
	memset (L, 0, 2 * n * n * sizeof (double));
	for (j = 0; j < n; j++)
	{
		double d = B[2 * (j * n + j)], b0 = d;
		for (k = 0; k < j; k++)
			d -= L[2 * (j * n + k) + 0] * L[2 * (j * n + k) + 0] + L[2 * (j * n + k) + 1] * L[2 * (j * n + k) + 1];
		if (!(b0 > 0.0) || !(d > 1.0e-12 * b0)) return 0;
		d = sqrt (d);
		L[2 * (j * n + j)] = d;
		for (i = j + 1; i < n; i++)
		{
			double sr = B[2 * (i * n + j) + 0], si = B[2 * (i * n + j) + 1];
			for (k = 0; k < j; k++)
			{
				double ar = L[2 * (i * n + k) + 0], ai = L[2 * (i * n + k) + 1];
				double br = L[2 * (j * n + k) + 0], bi = L[2 * (j * n + k) + 1];
				sr -= ar * br + ai * bi;
				si -= ai * br - ar * bi;
			}
			L[2 * (i * n + j) + 0] = sr / d;
			L[2 * (i * n + j) + 1] = si / d;
		}
	}
	return 1;
}

static void cmb_fwd (int n, const double* L, const double* b, double* y)
{
	int i, k;
	for (i = 0; i < n; i++)
	{
		double sr = b[2 * i + 0], si = b[2 * i + 1], d = L[2 * (i * n + i)];
		for (k = 0; k < i; k++)
		{
			double lr = L[2 * (i * n + k) + 0], li = L[2 * (i * n + k) + 1];
			sr -= lr * y[2 * k + 0] - li * y[2 * k + 1];
			si -= lr * y[2 * k + 1] + li * y[2 * k + 0];
		}
		y[2 * i + 0] = sr / d;
		y[2 * i + 1] = si / d;
	}
}

static void cmb_bwd (int n, const double* L, const double* b, double* x)
{
	int i, k;
	for (i = n - 1; i >= 0; i--)
	{
		double sr = b[2 * i + 0], si = b[2 * i + 1], d = L[2 * (i * n + i)];
		for (k = i + 1; k < n; k++)
		{
			double lr = L[2 * (k * n + i) + 0], li = L[2 * (k * n + i) + 1];
			sr -= lr * x[2 * k + 0] + li * x[2 * k + 1];
			si -= lr * x[2 * k + 1] - li * x[2 * k + 0];
		}
		x[2 * i + 0] = sr / d;
		x[2 * i + 1] = si / d;
	}
}

static double cmb_quad (int n, const double* M, const double* u)
{
	int i, j;
	double q = 0.0;
	for (i = 0; i < n; i++)
		for (j = 0; j < n; j++)
		{
			double mr = M[2 * (i * n + j) + 0], mi = M[2 * (i * n + j) + 1];
			double tr = mr * u[2 * j + 0] - mi * u[2 * j + 1], ti = mr * u[2 * j + 1] + mi * u[2 * j + 0];
			q += u[2 * i + 0] * tr + u[2 * i + 1] * ti;
		}
	return q;
}

static int cmb_gev (int n, const double* A, const double* B, const double* u0, double* u, double* lam, double* c)
{
	double L[2 * ANULL_MAX_NR * ANULL_MAX_NR], M[2 * ANULL_MAX_NR * ANULL_MAX_NR], C[2 * ANULL_MAX_NR * ANULL_MAX_NR];
	double col[2 * ANULL_MAX_NR], y[2 * ANULL_MAX_NR], x[2 * ANULL_MAX_NR];
	double tr = 0.0, l = 0.0, lprev = -1.0, nx;
	int i, j, it;
	if (!cmb_chol (n, B, L)) return 0;
	for (j = 0; j < n; j++)
	{
		for (i = 0; i < n; i++) { col[2 * i + 0] = A[2 * (i * n + j) + 0]; col[2 * i + 1] = A[2 * (i * n + j) + 1]; }
		cmb_fwd (n, L, col, y);
		for (i = 0; i < n; i++) { M[2 * (i * n + j) + 0] = y[2 * i + 0]; M[2 * (i * n + j) + 1] = y[2 * i + 1]; }
	}
	for (j = 0; j < n; j++)
	{
		for (i = 0; i < n; i++) { col[2 * i + 0] = M[2 * (j * n + i) + 0]; col[2 * i + 1] = -M[2 * (j * n + i) + 1]; }
		cmb_fwd (n, L, col, y);
		for (i = 0; i < n; i++) { C[2 * (i * n + j) + 0] = y[2 * i + 0]; C[2 * (i * n + j) + 1] = y[2 * i + 1]; }
	}
	for (i = 0; i < n; i++) tr += C[2 * (i * n + i)];
	nx = 0.0;
	if (u0)
	{
		for (i = 0; i < n; i++)
		{
			double sr = 0.0, si = 0.0;
			int k;
			for (k = i; k < n; k++)
			{
				double lr = L[2 * (k * n + i) + 0], li = L[2 * (k * n + i) + 1];
				sr += lr * u0[2 * k + 0] + li * u0[2 * k + 1];
				si += lr * u0[2 * k + 1] - li * u0[2 * k + 0];
			}
			x[2 * i + 0] = sr;
			x[2 * i + 1] = si;
			nx += sr * sr + si * si;
		}
	}
	if (!(nx > 0.0))
	{
		int jm = 0;
		for (j = 1; j < n; j++) if (C[2 * (j * n + j)] > C[2 * (jm * n + jm)]) jm = j;
		for (i = 0; i < n; i++)
		{
			x[2 * i + 0] = C[2 * (i * n + jm) + 0];
			x[2 * i + 1] = C[2 * (i * n + jm) + 1];
			nx += x[2 * i + 0] * x[2 * i + 0] + x[2 * i + 1] * x[2 * i + 1];
		}
		if (!(nx > 0.0)) return 0;
	}
	nx = 1.0 / sqrt (nx);
	for (i = 0; i < 2 * n; i++) x[i] *= nx;
	for (it = 0; it < ANULL_CMB_ITER; it++)
	{
		double ny = 0.0;
		l = 0.0;
		for (i = 0; i < n; i++)
		{
			double sr = 0.0, si = 0.0;
			for (j = 0; j < n; j++)
			{
				double cr = C[2 * (i * n + j) + 0], ci = C[2 * (i * n + j) + 1];
				sr += cr * x[2 * j + 0] - ci * x[2 * j + 1];
				si += cr * x[2 * j + 1] + ci * x[2 * j + 0];
			}
			y[2 * i + 0] = sr;
			y[2 * i + 1] = si;
			l += x[2 * i + 0] * sr + x[2 * i + 1] * si;
			ny += sr * sr + si * si;
		}
		if (!(ny > 0.0)) return 0;
		ny = 1.0 / sqrt (ny);
		for (i = 0; i < 2 * n; i++) x[i] = y[i] * ny;
		if (fabs (l - lprev) <= 1.0e-12 * fabs (l)) break;
		lprev = l;
	}
	*lam = cmb_quad (n, C, x);
	*c = (n > 1) ? (tr - *lam) / (double)(n - 1) : 0.0;
	cmb_bwd (n, L, x, u);
	return (*lam > 0.0 && *c > 0.0);
}

static void cmb_average (ANULL a, double** Xs, double* Sa, double* na, double alpha_lo)
{
	int j, i, k, t;
	for (j = 0; j < a->npb; j++)
	{
		int b = a->bin[a->nest + j];
		double al;
		double* Sb = Sa + 2 * j * a->ntri;
		na[j] += 1.0;
		if (na[j] > 1.0e9) na[j] = 1.0e9;
		al = 1.0 / na[j];
		if (al < alpha_lo) al = alpha_lo;
		for (i = 0, t = 0; i < a->nr; i++)
		{
			double ir = Xs[i][2 * b + 0], ii = Xs[i][2 * b + 1];
			for (k = i; k < a->nr; k++, t++)
			{
				double kr = Xs[k][2 * b + 0], ki = Xs[k][2 * b + 1];
				double zr = ir * kr + ii * ki, zi = ii * kr - ir * ki;
				Sb[2 * t + 0] += al * (zr - Sb[2 * t + 0]);
				Sb[2 * t + 1] += al * (zi - Sb[2 * t + 1]);
			}
		}
	}
}

static int cmb_floor (ANULL a, double* B)
{
	int k, kq, n = 0, nk = 0, nr = a->nr, nt = a->ntri, i, j, t, ne = a->nest, rot_ok = (a->have_est && a->coh >= 0.5);
	double thr, nb[10], dmed, md[2 * ANULL_MAX_NR * (ANULL_MAX_NR + 1) / 2], sum[2 * ANULL_MAX_NR * (ANULL_MAX_NR + 1) / 2];
	double* med = a->ctr + (a->nest + a->npb + 1);
	double* sh = a->cmbw;
	if (ne < ANULL_MIN_INLIERS) return 0;
	for (k = 0; k < ne; k++)
	{
		const double* Sb = a->S + 2 * a->bin[k] * a->ntri;
		double p = 0.0, re, im;
		for (i = 0; i < nr; i++)
		{
			getS (Sb, i, i, nr, &re, &im);
			p += re;
		}
		a->ctr[k] = p;
	}
	for (k = 0; k < ne; k++)
	{
		int d, m = 0;
		for (d = 3; d <= 7; d++)
		{
			if (k - d >= 0) nb[m++] = a->ctr[k - d];
			if (k + d < ne) nb[m++] = a->ctr[k + d];
		}
		med[k] = (m > 0) ? anull_median (nb, m) : a->ctr[k];
		a->dsort[k] = med[k];
	}
	kq = (int)(ANULL_FLOOR_FRAC * (double)ne);
	if (kq < ANULL_MIN_INLIERS) kq = ANULL_MIN_INLIERS;
	if (kq > ne - 1) kq = ne - 1;
	thr = anull_select (a->dsort, ne, kq);
	for (k = 0; k < ne; k++)
	{
		double rot[2 * NAUX], rr[2 * ANULL_MAX_NR];
		const double* Sb;
		double* row;
		if (!(med[k] <= thr) || !(a->ctr[k] > 0.0)) continue;
		Sb = a->S + 2 * a->bin[k] * a->ntri;
		row = sh + 2 * n * nt;
		for (i = 0; i < nr; i++) { rr[2 * i + 0] = 1.0; rr[2 * i + 1] = 0.0; }
		if (rot_ok)
		{
			derot (a, k, rot);
			for (i = 0; i < nr - 1; i++)
			{
				rr[2 * a->aux[i] + 0] = rot[2 * i + 0];
				rr[2 * a->aux[i] + 1] = rot[2 * i + 1];
			}
		}
		for (i = 0, t = 0; i < nr; i++)
			for (j = i; j < nr; j++, t++)
			{
				double re = Sb[2 * t + 0], im = Sb[2 * t + 1];
				double pr = rr[2 * i + 0] * rr[2 * j + 0] + rr[2 * i + 1] * rr[2 * j + 1];
				double pi = rr[2 * i + 1] * rr[2 * j + 0] - rr[2 * i + 0] * rr[2 * j + 1];
				row[2 * t + 0] = (re * pr - im * pi) / a->ctr[k];
				row[2 * t + 1] = (re * pi + im * pr) / a->ctr[k];
			}
		n++;
	}
	if (n < ANULL_MIN_INLIERS) return 0;
	for (t = 0; t < 2 * nt; t++)
	{
		for (k = 0; k < n; k++) a->dsort[k] = sh[2 * k * nt + t];
		md[t] = anull_median (a->dsort, n);
	}
	for (k = 0; k < n; k++)
	{
		double d = 0.0;
		for (i = 0, t = 0; i < nr; i++)
			for (j = i; j < nr; j++, t++)
			{
				double er = sh[2 * (k * nt + t) + 0] - md[2 * t + 0], ei = sh[2 * (k * nt + t) + 1] - md[2 * t + 1];
				d += ((i == j) ? 1.0 : 2.0) * (er * er + ei * ei);
			}
		med[k] = sqrt (d);
		a->dsort[k] = med[k];
	}
	dmed = anull_median (a->dsort, n);
	memset (sum, 0, sizeof (sum));
	for (k = 0; k < n; k++)
		if (med[k] <= ANULL_CMB_TRIM * dmed)
		{
			for (t = 0; t < 2 * nt; t++) sum[t] += sh[2 * k * nt + t];
			nk++;
		}
	if (nk < ANULL_MIN_INLIERS) return 0;
	for (i = 0, t = 0; i < nr; i++)
		for (j = i; j < nr; j++, t++)
		{
			B[2 * (i * nr + j) + 0] = sum[2 * t + 0] / (double)nk;
			B[2 * (i * nr + j) + 1] = (i == j) ? 0.0 : sum[2 * t + 1] / (double)nk;
			B[2 * (j * nr + i) + 0] =  B[2 * (i * nr + j) + 0];
			B[2 * (j * nr + i) + 1] = -B[2 * (i * nr + j) + 1];
		}
	return nk;
}

static double cmb_db (double x)
{
	return (x > 1.0e-6) ? 10.0 * log10 (x) : -60.0;
}

static void cmb_apply (ANULL a, int mode, int combine, int hold, double* Iw, double* Qw, double* ci)
{
	int nr = a->nr, i, j, nb = 0, ok;
	double A[2 * ANULL_MAX_NR * ANULL_MAX_NR], B[2 * ANULL_MAX_NR * ANULL_MAX_NR];
	double u[2 * ANULL_MAX_NR], u0[2 * ANULL_MAX_NR], wI[ANULL_MAX_NR], wQ[ANULL_MAX_NR];
	double neff = 0.0, lam = 0.0, c = 0.0, s_cmb, s_base, thr, qb, qc, g, zr, zi, zm, pm, wm;
	memset (ci, 0, ANULL_CMB_INFO_SIZE * sizeof (double));
	if (!combine)
	{
		ci[ANULL_CMB_STATE] = (double)ANULL_CMB_OFF;
		a->cmb_on = 0;
		return;
	}
	ci[ANULL_CMB_STATE] = (double)ANULL_CMB_WAITING;
	if (mode == ANULL_MODE_FLOOR)
		ok = (a->navg >= ANULL_MIN_FRAMES);
	else if (mode == ANULL_MODE_PASSBAND)
		ok = (a->pb_state == ANULL_PB_ACQUIRED && a->cmbB_n >= ANULL_CMB_MIN_BINS);
	else
		ok = 0;
	if (!ok || nr < 2) { a->cmb_on = 0; return; }
	memset (A, 0, sizeof (A));
	memset (B, 0, sizeof (B));
	for (j = 0; j < a->npb; j++)
	{
		if (a->scn[j] < ANULL_CMB_MIN_N) continue;
		cmb_addbin (a, a->Sc + 2 * j * a->ntri, 0, 1.0, A);
		neff += (a->scn[j] < a->neff_c) ? a->scn[j] : a->neff_c;
		nb++;
	}
	ci[ANULL_CMB_BINS] = (double)nb;
	if (nb < ANULL_CMB_MIN_BINS) { a->cmb_on = 0; return; }
	if (mode == ANULL_MODE_FLOOR)
	{
		if (a->cmbF_n == 0 || --a->cmbF_count <= 0)
		{
			memset (a->cmbF, 0, sizeof (a->cmbF));
			a->cmbF_n = cmb_floor (a, a->cmbF);
			a->cmbF_count = ANULL_EST_EVERY;
		}
		if (a->cmbF_n == 0) { a->cmb_on = 0; return; }
		memcpy (B, a->cmbF, 2 * nr * nr * sizeof (double));
	}
	else if (mode == ANULL_MODE_PASSBAND)
		for (i = 0; i < 2 * nr * nr; i++) B[i] = a->cmbB[i] + a->cmbR[i];
	if (!cmb_gev (nr, A, B, a->cmb_have_u ? a->cmb_u : 0, u, &lam, &c)) { a->cmb_on = 0; return; }
	memcpy (a->cmb_u, u, 2 * nr * sizeof (double));
	a->cmb_have_u = 1;
	for (i = 0; i < nr; i++)
	{
		u0[2 * i + 0] = Iw[i];
		u0[2 * i + 1] = -Qw[i];
	}
	qb = cmb_quad (nr, B, u0);
	s_base = (qb > 0.0) ? cmb_quad (nr, A, u0) / qb / c - 1.0 : 0.0;
	s_cmb = lam / c - 1.0;
	ci[ANULL_CMB_SNR_REF]  = cmb_db (A[2 * (a->ref * nr + a->ref)] / B[2 * (a->ref * nr + a->ref)] / c - 1.0);
	ci[ANULL_CMB_SNR_AUX]  = cmb_db (A[2 * (a->aux[0] * nr + a->aux[0])] / B[2 * (a->aux[0] * nr + a->aux[0])] / c - 1.0);
	ci[ANULL_CMB_SNR_BASE] = cmb_db (s_base);
	ci[ANULL_CMB_SNR_CMB]  = cmb_db (s_cmb);
	thr = ANULL_CMB_NOISE_A / sqrt (neff) + ANULL_CMB_NOISE_B / neff;
	if (a->cmb_on) thr *= ANULL_CMB_HYST;
	if (thr < ANULL_CMB_MIN_SNR) thr = ANULL_CMB_MIN_SNR;
	qc = cmb_quad (nr, B, u);
	if (!(s_cmb >= thr) || !(qb > 0.0) || !(qc > 0.0))
	{
		ci[ANULL_CMB_STATE] = (double)ANULL_CMB_BASE;
		a->cmb_on = 0;
		return;
	}
	g = sqrt (qb / qc);
	for (i = 0; i < nr; i++)
	{
		wI[i] =  g * u[2 * i + 0];
		wQ[i] = -g * u[2 * i + 1];
	}
	zr = zi = pm = wm = 0.0;
	for (i = 0; i < nr; i++)
	{
		zr += a->Iprev[i] * wI[i] + a->Qprev[i] * wQ[i];
		zi += a->Iprev[i] * wQ[i] - a->Qprev[i] * wI[i];
		pm += a->Iprev[i] * a->Iprev[i] + a->Qprev[i] * a->Qprev[i];
		wm += wI[i] * wI[i] + wQ[i] * wQ[i];
	}
	zm = sqrt (zr * zr + zi * zi);
	if (!(zm > 1.0e-9 * sqrt (pm * wm)))
	{
		zr = zi = 0.0;
		for (i = 0; i < nr; i++)
		{
			zr += Iw[i] * wI[i] + Qw[i] * wQ[i];
			zi += Iw[i] * wQ[i] - Qw[i] * wI[i];
		}
		zm = sqrt (zr * zr + zi * zi);
	}
	if (zm > 0.0)
	{
		double cr = zr / zm, cs = -zi / zm;
		for (i = 0; i < nr; i++)
		{
			double tr = wI[i] * cr - wQ[i] * cs;
			wQ[i] = wI[i] * cs + wQ[i] * cr;
			wI[i] = tr;
		}
	}
	ci[ANULL_CMB_STATE] = (double)ANULL_CMB_COMBINING;
	ci[ANULL_CMB_GAIN] = (s_base > 1.0e-6) ? cmb_db (s_cmb) - cmb_db (s_base) : 0.0;
	a->cmb_on = 1;
	if (!hold)
		for (i = 0; i < nr; i++)
		{
			Iw[i] = wI[i];
			Qw[i] = wQ[i];
		}
}

static double frame_depth (ANULL a)
{
	int k, i, na = a->nr - 1;
	double Pr = 0.0, Py = 0.0, rot[2 * NAUX];
	for (k = 0; k < a->nest; k++)
	{
		int b;
		double yr, yi, tw;
		if (!a->inl[k]) continue;
		b = a->bin[k];
		tw = a->nw[k];
		derot (a, k, rot);
		yr = a->X[a->ref][2 * b + 0];
		yi = a->X[a->ref][2 * b + 1];
		Pr += tw * (yr * yr + yi * yi);
		for (i = 0; i < na; i++)
		{
			double xr = a->X[a->aux[i]][2 * b + 0], xi = a->X[a->aux[i]][2 * b + 1];
			double zr = rot[2 * i + 0] * xr - rot[2 * i + 1] * xi, zi = rot[2 * i + 0] * xi + rot[2 * i + 1] * xr;
			yr += a->w[2 * i + 0] * zr - a->w[2 * i + 1] * zi;
			yi += a->w[2 * i + 0] * zi + a->w[2 * i + 1] * zr;
		}
		Py += tw * (yr * yr + yi * yi);
	}
	if (Pr <= 0.0) return 0.0;
	if (Py <= 0.0) return 300.0;
	return -10.0 * log10 (Py / Pr);
}

static double applied_depth (ANULL a, const double* Iw, const double* Qw, int lo, int hi, int inliers_only)
{
	int u, i, j;
	double Pr = 0.0, Py = 0.0;
	for (u = lo; u < hi; u++)
	{
		const double* Sb = a->S + 2 * a->bin[u] * a->ntri;
		double re, im, tw = 1.0, py = 0.0;
		if (inliers_only)
		{
			if (!a->inl[u]) continue;
			tw = a->nw[u];
		}
		getS (Sb, a->ref, a->ref, a->nr, &re, &im);
		Pr += tw * re;
		for (i = 0; i < a->nr; i++)
			for (j = 0; j < a->nr; j++)
			{
				double ar = Iw[i] * Iw[j] + Qw[i] * Qw[j];
				double ai = Qw[i] * Iw[j] - Iw[i] * Qw[j];
				getS (Sb, i, j, a->nr, &re, &im);
				py += ar * re - ai * im;
			}
		Py += tw * py;
	}
	if (Pr <= 0.0) return 0.0;
	if (Py <= 0.0) return -300.0;
	return 10.0 * log10 (Py / Pr);
}

static void process_frame (ANULL a)
{
	int i, k, u;
	double alpha;
	double Iw[ANULL_MAX_NR], Qw[ANULL_MAX_NR];
	double min_coh, alpha_min, f_low, f_high, fshift;
	double ci[ANULL_CMB_INFO_SIZE];
	int hold, state, mode, skip = 0, combine;
	double* Xd[ANULL_MAX_NR];
	EnterCriticalSection (&a->cs_update);
	if (a->bins_changed)
	{
		calc_bins (a);
		a->bins_changed = 0;
		a->have_est = 0;
		a->bad_frames = 0;
		a->est_count = ANULL_EST_EVERY;
		a->cmbB_n = 0;
		a->cmbF_n = 0;
	}
	min_coh = a->min_coh;
	hold = a->hold;
	alpha_min = a->alpha_min;
	mode = a->mode;
	f_low = a->f_low;
	f_high = a->f_high;
	fshift = a->fshift;
	combine = a->combine;
	LeaveCriticalSection (&a->cs_update);
	if (InterlockedBitTestAndReset (&a->restart, 0))
	{
		memset (a->Sc, 0, (a->npb + 1) * a->ntri * sizeof (complex));
		memset (a->scn, 0, (a->npb + 1) * sizeof (double));
		a->cmbB_n = 0;
		a->cmbF_n = 0;
		a->cmb_have_u = 0;
		a->cmb_on = 0;
		a->navg = 0;
		a->have_est = 0;
		a->bad_frames = 0;
		a->good_valid = 0;
		a->n_restarts += 1.0;
		a->pb_state = ANULL_PB_NONE;
		a->pb_obscured = 0;
		memset (a->srch, 0, sizeof (a->srch));
	}
	if (mode != a->pb_mode)
	{
		a->pb_mode = mode;
		a->pb_state = ANULL_PB_NONE;
		a->pb_obscured = 0;
		a->have_est = 0;
		a->bad_frames = 0;
		a->cmbB_n = 0;
		memset (a->srch, 0, sizeof (a->srch));
	}
	if (InterlockedBitTestAndReset (&a->acquire, 0) && mode != ANULL_MODE_FLOOR)
	{
		a->navg = 0;
		a->have_est = 0;
		a->pb_state = (mode == ANULL_MODE_PASSBAND) ? ANULL_PB_ACQUIRING : ANULL_PB_NONE;
		a->pb_obscured = 0;
		a->cmbB_n = 0;
		memset (a->srch, 0, sizeof (a->srch));
	}
	{
		int finite = 1;
		for (i = 0; i < a->nr && finite; i++)
			for (k = 0; k < 2 * a->nfft; k++)
				if (!isfinite (a->work[i][k])) { finite = 0; break; }
		if (!finite)
		{
			EnterCriticalSection (&a->cs_result);
			a->info[ANULL_INFO_DROPPED] += 1.0;
			InterlockedBitTestAndReset (&a->busy, 0);
			LeaveCriticalSection (&a->cs_result);
			return;
		}
	}
	for (i = 0; i < a->nr; i++)
	{
		for (k = 0; k < a->nfft; k++)
		{
			a->fin[2 * k + 0] = a->win[k] * a->work[i][2 * k + 0];
			a->fin[2 * k + 1] = a->win[k] * a->work[i][2 * k + 1];
		}
		fftw_execute_dft (a->plan, (fftw_complex*)a->fin, (fftw_complex*)a->X[i]);
	}
	if (mode == ANULL_MODE_PB_NNR)
		skip = (a->nnr == 0) || !annr_frame (a, f_low, f_high, fshift, Xd);
	if (mode == ANULL_MODE_FLOOR && a->have_est && a->navg >= ANULL_MIN_FRAMES && a->depth >= ANULL_STEP_MIN_DB)
	{
		double fd = frame_depth (a);
		if (fd < a->depth - ANULL_STEP_DB)
			a->bad_frames++;
		else
			a->bad_frames = 0;
		if (a->bad_frames == 1)
		{
			EnterCriticalSection (&a->cs_result);
			a->n_frames += 1.0;
			a->info[ANULL_INFO_FRAMES] = a->n_frames;
			InterlockedBitTestAndReset (&a->busy, 0);
			LeaveCriticalSection (&a->cs_result);
			return;
		}
		if (a->bad_frames >= 2)
		{
			a->navg = 0;
			a->have_est = 0;
			a->bad_frames = 0;
			a->n_restarts += 1.0;
		}
	}
	if (mode == ANULL_MODE_PB_NNR)
	{
		if (!skip)
		{
			ANNR n = a->nnr;
			a->navg++;
			alpha = 1.0 / (double)a->navg;
			if (alpha < alpha_min) alpha = alpha_min;
			for (u = 0; u < a->nfft; u++)
			{
				int j, t = 0;
				double av = alpha * n->v[u];
				double* Sb = a->S + 2 * u * a->ntri;
				for (i = 0; i < a->nr; i++)
				{
					double ir = Xd[i][2 * u + 0], ii = Xd[i][2 * u + 1];
					for (j = i; j < a->nr; j++, t++)
					{
						double jr = Xd[j][2 * u + 0], ji = Xd[j][2 * u + 1];
						double zr = ir * jr + ii * ji, zi = ii * jr - ir * ji;
						Sb[2 * t + 0] += av * (zr - Sb[2 * t + 0]);
						Sb[2 * t + 1] += av * (zi - Sb[2 * t + 1]);
					}
				}
				n->fresh[u] += alpha * (n->v[u] - n->fresh[u]);
			}
			pb_step_nnr (a);
		}
	}
	else
	{
		a->navg++;
		alpha = 1.0 / (double)a->navg;
		if (alpha < alpha_min) alpha = alpha_min;
		for (u = 0; u < a->nfft; u++)
		{
			int b = u, j, t = 0;
			double* Sb = a->S + 2 * u * a->ntri;
			for (i = 0; i < a->nr; i++)
			{
				double ir = a->X[i][2 * b + 0], ii = a->X[i][2 * b + 1];
				for (j = i; j < a->nr; j++, t++)
				{
					double jr = a->X[j][2 * b + 0], ji = a->X[j][2 * b + 1];
					double zr = ir * jr + ii * ji, zi = ii * jr - ir * ji;
					Sb[2 * t + 0] += alpha * (zr - Sb[2 * t + 0]);
					Sb[2 * t + 1] += alpha * (zi - Sb[2 * t + 1]);
				}
			}
		}
		cmb_average (a, a->X, a->Sc, a->scn, a->alpha_c);
		if (mode == ANULL_MODE_PASSBAND)
			pb_step (a, alpha_min);
		else if (!a->have_est || a->navg <= ANULL_MIN_FRAMES || ++a->est_count >= ANULL_EST_EVERY)
		{
			estimate (a);
			a->est_count = 0;
		}
	}
	EnterCriticalSection (&a->cs_result);
	if (hold)
	{
		memcpy (Iw, a->Iw, sizeof (Iw));
		memcpy (Qw, a->Qw, sizeof (Qw));
		state = ANULL_STATE_HELD;
	}
	else
	{
		for (i = 0; i < ANULL_MAX_NR; i++)
		{
			Iw[i] = (i == a->ref) ? 1.0 : 0.0;
			Qw[i] = 0.0;
		}
		if (mode == ANULL_MODE_PB_NNR)
		{
			if (a->pb_state == ANULL_PB_ACQUIRED)
			{
				for (i = 0; i < a->nr - 1; i++)
				{
					Iw[a->aux[i]] = a->w[2 * i + 0];
					Qw[a->aux[i]] = a->w[2 * i + 1];
				}
				state = a->pb_obscured ? ANULL_STATE_OBSCURED : ANULL_STATE_NULLING;
			}
			else
				state = a->nnr ? ANULL_STATE_ACQUIRING : ANULL_STATE_UNACQUIRED;
		}
		else if (mode == ANULL_MODE_PASSBAND)
		{
			if (a->pb_state == ANULL_PB_ACQUIRED)
			{
				for (i = 0; i < a->nr - 1; i++)
				{
					Iw[a->aux[i]] = a->w[2 * i + 0];
					Qw[a->aux[i]] = a->w[2 * i + 1];
				}
				state = a->pb_obscured ? ANULL_STATE_OBSCURED : ANULL_STATE_NULLING;
			}
			else
				state = (a->pb_state == ANULL_PB_ACQUIRING) ? ANULL_STATE_ACQUIRING : ANULL_STATE_UNACQUIRED;
		}
		else if (!a->have_est || a->navg < ANULL_MIN_FRAMES)
			state = ANULL_STATE_ACQUIRING;
		else if (a->coh < min_coh)
			state = ANULL_STATE_LOWCOH;
		else
		{
			for (i = 0; i < a->nr - 1; i++)
			{
				Iw[a->aux[i]] = a->w[2 * i + 0];
				Qw[a->aux[i]] = a->w[2 * i + 1];
			}
			state = ANULL_STATE_NULLING;
		}
	}
	LeaveCriticalSection (&a->cs_result);
	cmb_apply (a, mode, combine, hold, Iw, Qw, ci);
	memcpy (a->Iprev, Iw, sizeof (a->Iprev));
	memcpy (a->Qprev, Qw, sizeof (a->Qprev));
	{
		double info_applied = 0.0, info_pb = 0.0;
		if (a->have_est)
		{
			if (mode != ANULL_MODE_FLOOR)
				info_applied = -applied_depth (a, Iw, Qw, a->nest, a->nest + a->npb, 1);
			else
				info_applied = -applied_depth (a, Iw, Qw, 0, a->nest, 1);
			info_pb = a->npb > 0 ? applied_depth (a, Iw, Qw, a->nest, a->nest + a->npb, 0) : 0.0;
		}
		EnterCriticalSection (&a->cs_result);
		memcpy (a->Iw, Iw, sizeof (Iw));
		memcpy (a->Qw, Qw, sizeof (Qw));
		memcpy (a->cinfo, ci, sizeof (ci));
		a->info[ANULL_INFO_STATE] = (double)state;
		a->info[ANULL_INFO_COHERENCE] = a->have_est ? a->coh : 0.0;
		a->info[ANULL_INFO_DEPTH] = a->have_est ? a->depth : 0.0;
		a->info[ANULL_INFO_APPLIED] = info_applied;
		a->info[ANULL_INFO_PASSBAND] = info_pb;
		a->info[ANULL_INFO_INLIERS] = a->have_est ? a->inlier_frac : 0.0;
		a->n_frames += 1.0;
		a->info[ANULL_INFO_DELAY] = (a->have_est && a->nr > 1) ? a->slope[0] / TWOPI : 0.0;
		a->info[ANULL_INFO_FRAMES] = a->n_frames;
		a->info[ANULL_INFO_SYNC] = a->n_sync;
		a->info[ANULL_INFO_LASTSTEP] = a->last_step;
		a->info[ANULL_INFO_RESTARTS] = a->n_restarts;
		memcpy (a->sinfo, a->srch, sizeof (a->sinfo));
		if (a->nr > 1)
		{
			int r = a->aux[0];
			a->info[ANULL_INFO_MAG] = sqrt (Iw[r] * Iw[r] + Qw[r] * Qw[r]);
			a->info[ANULL_INFO_PHASE] = atan2 (Qw[r], Iw[r]);
		}
		InterlockedBitTestAndReset (&a->busy, 0);
		LeaveCriticalSection (&a->cs_result);
	}
}

static void __cdecl anull_worker (void* arg)
{
	ANULL a = (ANULL)arg;
	flush_to_zero_on ();
	wdsp_set_thread_name ("Wanull", a->id);
	while (1)
	{
		DWORD ws = WaitForMultipleObjects (2, a->sem, FALSE, INFINITE);
		if (ws == WAIT_OBJECT_0 + 0)
			process_frame (a);
		else
			break;
	}
	SetEvent (a->hExited);
	_endthread ();
}

static void start_worker (ANULL a)
{
	a->sem[0] = CreateSemaphore (0, 0, 1, 0);
	a->sem[1] = CreateSemaphore (0, 0, 1, 0);
	a->hExited = CreateEvent (NULL, FALSE, FALSE, NULL);
	a->busy = 0;
	a->thread_running = (_beginthread (anull_worker, 0, (void*)a) != (uintptr_t)-1);
	if (!a->thread_running)
		dprintf ("WDSP:  adaptive null estimator %d:  its worker thread could not be started\n", a->id);
}

static void stop_worker (ANULL a)
{
	if (!a->thread_running) return;
	ReleaseSemaphore (a->sem[1], 1, 0);
	if (WaitForSingleObject (a->hExited, 5000) == WAIT_OBJECT_0)
	{
		CloseHandle (a->sem[0]);
		CloseHandle (a->sem[1]);
		CloseHandle (a->hExited);
	}
	a->thread_running = 0;
}

static void wait_idle (ANULL a)
{
	while (_InterlockedAnd (&a->busy, 1))
		Sleep (1);
}

static void feed (ANULL a, int nr, int nsamples, double** in)
{
	int done = 0, i;
	EnterCriticalSection (&a->cs_feed);
	if (!_InterlockedAnd (&a->run, 1) || (nr > 0 && nr != a->nr))
	{
		LeaveCriticalSection (&a->cs_feed);
		return;
	}
	if (InterlockedBitTestAndReset (&a->restart, 1))
		a->nfill = 0;
	while (done < nsamples)
	{
		int n = a->nfft - a->nfill;
		if (n > nsamples - done) n = nsamples - done;
		for (i = 0; i < a->nr; i++)
			memcpy (a->fill[i] + 2 * a->nfill, in[i] + 2 * done, n * sizeof (complex));
		a->nfill += n;
		done += n;
		if (a->nfill == a->nfft)
		{
			if (a->thread_running && !InterlockedBitTestAndSet (&a->busy, 0))
			{
				for (i = 0; i < a->nr; i++)
				{
					double* t = a->work[i];
					a->work[i] = a->fill[i];
					a->fill[i] = t;
				}
				ReleaseSemaphore (a->sem[0], 1, 0);
			}
			else
			{
				EnterCriticalSection (&a->cs_result);
				a->info[ANULL_INFO_DROPPED] += 1.0;
				LeaveCriticalSection (&a->cs_result);
			}
			a->nfill = 0;
		}
	}
	LeaveCriticalSection (&a->cs_feed);
}

int anull_active (int id, int nr)
{
	ANULL a;
	int same;
	if (id < 0 || id >= MAX_EXT_ANULLS) return 0;
	a = pan[id];
	if (a == 0 || !_InterlockedAnd (&a->run, 1)) return 0;
	EnterCriticalSection (&a->cs_result);
	same = (a->nr == nr);
	LeaveCriticalSection (&a->cs_result);
	return same;
}

void anull_feed (int id, int nr, int nsamples, double** in)
{
	ANULL a;
	if (id < 0 || id >= MAX_EXT_ANULLS) return;
	a = pan[id];
	if (a == 0 || !_InterlockedAnd (&a->run, 1)) return;
	feed (a, nr, nsamples, in);
}

int anull_weights (int id, int nr, double* Iw, double* Qw)
{
	ANULL a;
	int ok;
	if (id < 0 || id >= MAX_EXT_ANULLS) return 0;
	a = pan[id];
	if (a == 0 || !_InterlockedAnd (&a->run, 1)) return 0;
	EnterCriticalSection (&a->cs_result);
	ok = (a->nr == nr);
	if (ok)
	{
		memcpy (Iw, a->Iw, nr * sizeof (double));
		memcpy (Qw, a->Qw, nr * sizeof (double));
	}
	LeaveCriticalSection (&a->cs_result);
	return ok;
}

static ANULL get (int id)
{
	if (id < 0 || id >= MAX_EXT_ANULLS) return 0;
	return pan[id];
}

static void rebuild (ANULL a, int mode, int slot)
{
	EnterCriticalSection (&a->cs_feed);
	wait_idle (a);
	EnterCriticalSection (&a->cs_update);
	EnterCriticalSection (&a->cs_result);
	decalc_anull (a);
	a->mode = mode;
	if (slot >= 0) a->nnr_slot = slot;
	calc_anull (a);
	{
		int i;
		for (i = 0; i < ANULL_INFO_SIZE; i++) a->info[i] = 0.0;
		a->info[ANULL_INFO_NFFT] = (double)a->nfft;
		a->info[ANULL_INFO_BINWIDTH] = (double)a->rate / (double)a->nfft;
	}
	LeaveCriticalSection (&a->cs_result);
	LeaveCriticalSection (&a->cs_update);
	LeaveCriticalSection (&a->cs_feed);
}

static void reconfigure (ANULL a, int nr, int ref, int rate)
{
	EnterCriticalSection (&a->cs_feed);
	wait_idle (a);
	EnterCriticalSection (&a->cs_update);
	EnterCriticalSection (&a->cs_result);
	decalc_anull (a);
	if (a->nr != nr) a->nr = nr;
	a->ref = ref;
	a->rate = rate;
	calc_anull (a);
	{
		int i;
		for (i = 0; i < ANULL_INFO_SIZE; i++) a->info[i] = 0.0;
		a->info[ANULL_INFO_NFFT] = (double)a->nfft;
		a->info[ANULL_INFO_BINWIDTH] = (double)a->rate / (double)a->nfft;
	}
	LeaveCriticalSection (&a->cs_result);
	LeaveCriticalSection (&a->cs_update);
	LeaveCriticalSection (&a->cs_feed);
}

PORT
void create_anullEXT (int id, int run, int nr, int ref, int rate)
{
	ANULL a;
	if (id < 0 || id >= MAX_EXT_ANULLS) return;
	if (pan[id] != 0) destroy_anullEXT (id);
	if (nr < 2) nr = 2;
	if (nr > ANULL_MAX_NR) nr = ANULL_MAX_NR;
	if (ref < 0 || ref >= nr) ref = 0;
	a = (ANULL) malloc0 (sizeof (anull));
	a->id = id;
	a->run = run ? 1 : 0;
	a->nr = nr;
	a->ref = ref;
	a->rate = rate;
	a->f_low = -3000.0;
	a->f_high = 3000.0;
	a->guard = ANULL_DEF_GUARD;
	a->half_width = ANULL_DEF_HALF;
	a->tau = ANULL_DEF_TAU;
	a->min_coh = ANULL_DEF_MINCOH;
	a->hold = 0;
	a->mode = ANULL_MODE_FLOOR;
	a->fshift = 0.0;
	a->nnr_slot = 0;
	a->nnr = 0;
	a->combine = 0;
	InitializeCriticalSectionAndSpinCount (&a->cs_update, 2500);
	InitializeCriticalSectionAndSpinCount (&a->cs_feed, 2500);
	InitializeCriticalSectionAndSpinCount (&a->cs_result, 2500);
	calc_anull (a);
	a->info[ANULL_INFO_NFFT] = (double)a->nfft;
	a->info[ANULL_INFO_BINWIDTH] = (double)a->rate / (double)a->nfft;
	start_worker (a);
	pan[id] = a;
}

PORT
void destroy_anullEXT (int id)
{
	ANULL a = get (id);
	if (a == 0) return;
	pan[id] = 0;
	EnterCriticalSection (&a->cs_feed);
	wait_idle (a);
	LeaveCriticalSection (&a->cs_feed);
	stop_worker (a);
	decalc_anull (a);
	DeleteCriticalSection (&a->cs_result);
	DeleteCriticalSection (&a->cs_feed);
	DeleteCriticalSection (&a->cs_update);
	_aligned_free (a);
}

PORT
void flush_anullEXT (int id)
{
	ANULL a = get (id);
	if (a == 0) return;
	InterlockedBitTestAndSet (&a->restart, 0);
	InterlockedBitTestAndSet (&a->restart, 1);
}

PORT
void xanullEXT (int id, int nsamples, double** in)
{
	ANULL a = get (id);
	if (a == 0 || !_InterlockedAnd (&a->run, 1)) return;
	feed (a, 0, nsamples, in);
}

PORT
void SetEXTANULLRun (int id, int run)
{
	ANULL a = get (id);
	if (a == 0) return;
	int combine;
	EnterCriticalSection (&a->cs_update);
	combine = a->combine;
	if (run && !_InterlockedAnd (&a->run, 1))
	{
		InterlockedBitTestAndSet (&a->restart, 0);
		InterlockedBitTestAndSet (&a->restart, 1);
	}
	InterlockedExchange (&a->run, run ? 1 : 0);
	LeaveCriticalSection (&a->cs_update);
	if (!run)
	{
		int i;
		EnterCriticalSection (&a->cs_feed);
		wait_idle (a);
		LeaveCriticalSection (&a->cs_feed);
		EnterCriticalSection (&a->cs_result);
		for (i = 0; i < ANULL_MAX_NR; i++)
		{
			a->Iw[i] = (i == a->ref) ? 1.0 : 0.0;
			a->Qw[i] = 0.0;
		}
		a->info[ANULL_INFO_STATE] = (double)ANULL_STATE_OFF;
		memset (a->cinfo, 0, sizeof (a->cinfo));
		memset (a->sinfo, 0, sizeof (a->sinfo));
		a->cinfo[ANULL_CMB_STATE] = combine ? (double)ANULL_CMB_WAITING : (double)ANULL_CMB_OFF;
		LeaveCriticalSection (&a->cs_result);
	}
}

PORT
void SetEXTANULLNr (int id, int nr, int ref)
{
	ANULL a = get (id);
	if (a == 0) return;
	if (nr < 2) nr = 2;
	if (nr > ANULL_MAX_NR) nr = ANULL_MAX_NR;
	if (ref < 0 || ref >= nr) ref = 0;
	if (nr != a->nr || ref != a->ref)
		reconfigure (a, nr, ref, a->rate);
}

PORT
void SetEXTANULLSamplerate (int id, int rate)
{
	ANULL a = get (id);
	if (a == 0 || rate <= 0) return;
	if (rate != a->rate)
		reconfigure (a, a->nr, a->ref, rate);
}

PORT
void SetEXTANULLPassband (int id, double f_low, double f_high)
{
	ANULL a = get (id);
	if (a == 0 || !isfinite (f_low) || !isfinite (f_high)) return;
	if (f_high < f_low) { double t = f_low; f_low = f_high; f_high = t; }
	EnterCriticalSection (&a->cs_update);
	if (f_low != a->f_low || f_high != a->f_high)
	{
		a->f_low = f_low;
		a->f_high = f_high;
		a->bins_changed = 1;
	}
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTANULLEstBand (int id, double guard, double half_width)
{
	ANULL a = get (id);
	if (a == 0 || !isfinite (guard) || !isfinite (half_width)) return;
	if (guard < 0.0) guard = 0.0;
	EnterCriticalSection (&a->cs_update);
	if (guard != a->guard || half_width != a->half_width)
	{
		a->guard = guard;
		a->half_width = half_width;
		a->bins_changed = 1;
	}
	LeaveCriticalSection (&a->cs_update);
}

#define ANULL_MIN_TAU		(0.064)

PORT
void SetEXTANULLTau (int id, double tau)
{
	ANULL a = get (id);
	if (a == 0 || !isfinite (tau)) return;
	if (tau < ANULL_MIN_TAU) tau = ANULL_MIN_TAU;
	EnterCriticalSection (&a->cs_update);
	a->tau = tau;
	a->alpha_min = (a->rate > 0) ? ((double)a->nfft / (double)a->rate) / a->tau : 1.0;
	if (a->alpha_min > 1.0) a->alpha_min = 1.0;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTANULLThreshold (int id, double min_coh)
{
	ANULL a = get (id);
	if (a == 0 || !isfinite (min_coh)) return;
	EnterCriticalSection (&a->cs_update);
	a->min_coh = min_coh;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTANULLHold (int id, int hold)
{
	ANULL a = get (id);
	if (a == 0) return;
	EnterCriticalSection (&a->cs_update);
	a->hold = hold;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTANULLMode (int id, int mode)
{
	ANULL a = get (id);
	int nnr_now;
	if (a == 0) return;
	if (mode != ANULL_MODE_PASSBAND && mode != ANULL_MODE_PB_NNR) mode = ANULL_MODE_FLOOR;
	EnterCriticalSection (&a->cs_update);
	nnr_now = (a->mode == ANULL_MODE_PB_NNR);
	if (nnr_now == (mode == ANULL_MODE_PB_NNR)) a->mode = mode;
	LeaveCriticalSection (&a->cs_update);
	if (nnr_now != (mode == ANULL_MODE_PB_NNR)) rebuild (a, mode, -1);
}

PORT
void SetEXTANULLNNRModel (int id, int slot)
{
	ANULL a = get (id);
	int nb, nrate, N, hop, L, change, nnr_now;
	double lo, hi;
	if (a == 0) return;
	if (slot < 0 || slot >= NNET_NSLOTS) return;
	if (!nnet_probe_slot (slot, &nb, &nrate, &N, &hop, &L, &lo, &hi) || nrate != ANULL_NNR_RATE) return;
	EnterCriticalSection (&a->cs_update);
	change = (slot != a->nnr_slot);
	nnr_now = (a->mode == ANULL_MODE_PB_NNR);
	if (change && !nnr_now) a->nnr_slot = slot;
	LeaveCriticalSection (&a->cs_update);
	if (change && nnr_now) rebuild (a, ANULL_MODE_PB_NNR, slot);
}

PORT
void SetEXTANULLShift (int id, double fshift)
{
	ANULL a = get (id);
	if (a == 0 || !isfinite (fshift)) return;
	EnterCriticalSection (&a->cs_update);
	a->fshift = fshift;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTANULLAcquire (int id)
{
	ANULL a = get (id);
	if (a == 0) return;
	InterlockedBitTestAndSet (&a->acquire, 0);
}

PORT
void GetEXTANULLWeights (int id, double* Iw, double* Qw)
{
	ANULL a = get (id);
	int i;
	if (a == 0)
	{
		for (i = 0; i < 2; i++) { Iw[i] = (i == 0) ? 1.0 : 0.0; Qw[i] = 0.0; }
		return;
	}
	EnterCriticalSection (&a->cs_result);
	memcpy (Iw, a->Iw, a->nr * sizeof (double));
	memcpy (Qw, a->Qw, a->nr * sizeof (double));
	LeaveCriticalSection (&a->cs_result);
}

PORT
void SetEXTANULLCombine (int id, int combine)
{
	ANULL a = get (id);
	if (a == 0) return;
	EnterCriticalSection (&a->cs_update);
	a->combine = combine ? 1 : 0;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void GetEXTANULLCombineInfo (int id, double* info)
{
	ANULL a = get (id);
	if (a == 0)
	{
		memset (info, 0, ANULL_CMB_INFO_SIZE * sizeof (double));
		return;
	}
	EnterCriticalSection (&a->cs_result);
	memcpy (info, a->cinfo, ANULL_CMB_INFO_SIZE * sizeof (double));
	LeaveCriticalSection (&a->cs_result);
}

PORT
void GetEXTANULLSearchInfo (int id, double* info)
{
	ANULL a = get (id);
	if (a == 0)
	{
		memset (info, 0, ANULL_SRCH_INFO_SIZE * sizeof (double));
		return;
	}
	EnterCriticalSection (&a->cs_result);
	memcpy (info, a->sinfo, ANULL_SRCH_INFO_SIZE * sizeof (double));
	LeaveCriticalSection (&a->cs_result);
}

PORT
void GetEXTANULLInfo (int id, double* info)
{
	ANULL a = get (id);
	if (a == 0)
	{
		memset (info, 0, ANULL_INFO_SIZE * sizeof (double));
		return;
	}
	EnterCriticalSection (&a->cs_result);
	memcpy (info, a->info, ANULL_INFO_SIZE * sizeof (double));
	LeaveCriticalSection (&a->cs_result);
}
