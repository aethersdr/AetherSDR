/*  fir.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2016, 2022, 2025, 2026 Warren Pratt, NR0V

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

double* fftcv_mults (int NM, double* c_impulse)
{
	double* mults        = (double *) malloc0 (NM * sizeof (complex));
	double* cfft_impulse = (double *) malloc0 (NM * sizeof (complex));
	fftw_plan ptmp = wdsp_plan_dft_1d (NM, (fftw_complex *) cfft_impulse,
			(fftw_complex *) mults, FFTW_FORWARD, FFTW_PATIENT);
	memset (cfft_impulse, 0, NM * sizeof (complex));
	memcpy (&(cfft_impulse[NM - 2]), c_impulse, (NM / 2 + 1) * sizeof(complex));
	fftw_execute (ptmp);
	wdsp_destroy_plan (ptmp);
	_aligned_free (cfft_impulse);
	return mults;
}

static double* get_fsamp_window(int N, int wintype)
{
	int i;
	double arg0, arg1;
	double* window = (double *) malloc0 (N * sizeof(double));
	switch (wintype)
	{
	case 0:
		arg0 = 2.0 * PI / ((double)N - 1.0);
		for (i = 0; i < N; i++)
		{
			arg1 = cos(arg0 * (double)i);
			window[i] = blackman_harris_4 (arg1);
		}
		break;
	case 1:
		arg0 = 2.0 * PI / ((double)N - 1.0);
		for (i = 0; i < N; ++i)
			window[i] = blackman_harris_7 (cos(arg0 * (double)i));
		break;
	case 2:
	{
		const double beta = 8.0;
		const double inv_I0_beta = 1.0 / bessel_i0 (beta);
		const double N1 = (double)(N - 1);
		for (int n = 0; n < N; n++)
		{
			double x = 2.0 * n / N1 - 1.0;
			double arg = beta * sqrt(1.0 - x * x);
			window[n] = bessel_i0 (arg) * inv_I0_beta;
		}
	}
		break;
	default:
		for (i = 0; i < N; i++)
			window[i] = 1.0;
	}
	return window;
}

double* fir_bandpass (int N, double f_low, double f_high, double samplerate, int wintype, int rtype, double scale)
{
	double *c_impulse = (double *) malloc0 (N * sizeof (complex));
	double ft = (f_high - f_low) / (2.0 * samplerate);
	double ft_rad = TWOPI * ft;
	double w_osc = PI * (f_high + f_low) / samplerate;
	int i, j;
	double m = 0.5 * (double)(N - 1);
	double delta = PI / m;
	double cosphi;
	double posi, posj;
	double sinc, window, coef;

	if (N & 1)
	{
		switch (rtype)
		{
		case 0:
			c_impulse[N >> 1] = scale * 2.0 * ft;
			break;
		case 1:
			c_impulse[N - 1] = scale * 2.0 * ft;
			c_impulse[  N  ] = 0.0;
			break;
		}
	}
	for (i = (N + 1) / 2, j = N / 2 - 1; i < N; i++, j--)
	{
		posi = (double)i - m;
		posj = (double)j - m;
		sinc = sin (ft_rad * posi) / (PI * posi);
		switch (wintype)
		{
		case 0:
			cosphi = cos (delta * i);
			window = blackman_harris_4 (cosphi);
			break;
		case 1:
		default:
			cosphi = cos (delta * i);
			window = blackman_harris_7 (cosphi);
			break;
		}
		coef = scale * sinc * window;
		switch (rtype)
		{
		case 0:
			c_impulse[i] = + coef * cos (posi * w_osc);
			c_impulse[j] = + coef * cos (posj * w_osc);
			break;
		case 1:
			c_impulse[2 * i + 0] = + coef * cos (posi * w_osc);
			c_impulse[2 * i + 1] = - coef * sin (posi * w_osc);
			c_impulse[2 * j + 0] = + coef * cos (posj * w_osc);
			c_impulse[2 * j + 1] = - coef * sin (posj * w_osc);
			break;
		}
	}

	return c_impulse;
}

PORT
void init_impulse_cache (int use)
{
	(void) use;
}

PORT
void use_impulse_cache (int use)
{
	(void) use;
}

PORT
int read_impulse_cache (const char* path)
{
	(void) path;
	return 0;
}

PORT
int save_impulse_cache (const char* path)
{
	(void) path;
	return 0;
}

PORT
void destroy_impulse_cache (void)
{
}

typedef struct _minphase
{
    int N;
    int pfactor;
    int size;
    double inv_size;
    double* firpad;
    double* firfreq;
    double* mag;
    double* ana;
    double* anax;
    double* newfreq;
    double* impulse;
    fftw_plan p_fir;
    fftw_plan p_anafor;
    fftw_plan p_anainv;
    fftw_plan p_imp;
} minphase, *MINPHASE;

MINPHASE create_minphase (int N, int pfactor)
{
    MINPHASE a  = (MINPHASE) malloc0 (sizeof (minphase));
    a->N        = N;
    a->pfactor  = pfactor;
    a->size     = N * pfactor;
    a->inv_size = 1.0 / (double) a->size;

    a->firpad  = (double *) malloc0 (a->size * sizeof (complex));
    a->firfreq = (double *) malloc0 (a->size * sizeof (complex));
    a->mag     = (double *) malloc0 (a->size * sizeof (double));
    a->ana     = (double *) malloc0 (a->size * sizeof (complex));
    a->anax    = (double *) malloc0 (a->size * sizeof (complex));
    a->newfreq = (double *) malloc0 (a->size * sizeof (complex));
    a->impulse = (double *) malloc0 (a->size * sizeof (complex));

    // AetherSDR patches 12 and 14: design scratch is recreated per filter edit.
    // ESTIMATE avoids measured planning; UNALIGNED separates these plans from
    // the aligned DSP plans whose wisdom could change the design's rounding.
    // These plans may reuse their own heuristic wisdom. See AETHERSDR-PATCHES.md.
    a->p_fir    = wdsp_plan_dft_1d (a->size, (fftw_complex *) a->firpad,  (fftw_complex *) a->firfreq, FFTW_FORWARD,  FFTW_ESTIMATE | FFTW_UNALIGNED);
    a->p_anafor = wdsp_plan_dft_1d (a->size, (fftw_complex *) a->ana,     (fftw_complex *) a->anax,    FFTW_FORWARD,  FFTW_ESTIMATE | FFTW_UNALIGNED);
    a->p_anainv = wdsp_plan_dft_1d (a->size, (fftw_complex *) a->anax,    (fftw_complex *) a->ana,     FFTW_BACKWARD, FFTW_ESTIMATE | FFTW_UNALIGNED);
    a->p_imp    = wdsp_plan_dft_1d (a->size, (fftw_complex *) a->newfreq, (fftw_complex *) a->impulse, FFTW_BACKWARD, FFTW_ESTIMATE | FFTW_UNALIGNED);

    memset (a->firpad, 0, a->size * sizeof (complex));
    return a;
}

void destroy_minphase (MINPHASE a)
{
    wdsp_destroy_plan (a->p_imp);
    wdsp_destroy_plan (a->p_anainv);
    wdsp_destroy_plan (a->p_anafor);
    wdsp_destroy_plan (a->p_fir);
    _aligned_free (a->impulse);
    _aligned_free (a->newfreq);
    _aligned_free (a->anax);
    _aligned_free (a->ana);
    _aligned_free (a->mag);
    _aligned_free (a->firfreq);
    _aligned_free (a->firpad);
    _aligned_free (a);
}

void mp_imp_exec (MINPHASE a, double* fir, double* mpfir)
{
    int i, size = a->size, N = a->N;
    double inv_size = a->inv_size;
    double two_inv_size = 2.0 * inv_size;
    double mmax = 0.0, mfloor;
    memcpy (a->firpad, fir, N * sizeof (complex));
    fftw_execute (a->p_fir);
    for (i = 0; i < size; i++)
    {
        double re = a->firfreq[2 * i + 0];
        double im = a->firfreq[2 * i + 1];
        double m  = sqrt (re * re + im * im) * inv_size;
        a->mag[i] = m;
        if (m > mmax) mmax = m;
    }
    mfloor = mmax * 1.0e-8;
    for (i = 0; i < size; i++)
    {
        if (a->mag[i] < mfloor) a->mag[i] = mfloor;
        a->ana[2 * i + 0] = (a->mag[i] > 0.0) ? log (a->mag[i]) : log (1.0e-300);
        a->ana[2 * i + 1] = 0.0;
    }
    fftw_execute (a->p_anafor);
    a->anax[0] *= inv_size;
    a->anax[1] *= inv_size;
    for (i = 1; i < size / 2; i++)
    {
        a->anax[2 * i + 0] *= two_inv_size;
        a->anax[2 * i + 1] *= two_inv_size;
    }
    a->anax[size + 0] *= inv_size;
    a->anax[size + 1] *= inv_size;
    memset (&a->anax[size + 2], 0, (size - 2) * sizeof (double));
    fftw_execute (a->p_anainv);
    for (i = 0; i < size; i++)
    {
        double ph = a->ana[2 * i + 1];
        a->newfreq[2 * i + 0] = + a->mag[i] * cos (ph);
        a->newfreq[2 * i + 1] = - a->mag[i] * sin (ph);
    }
    fftw_execute (a->p_imp);
    memcpy (mpfir,  a->impulse, N * sizeof (complex));
}

typedef struct _fsamp
{
    int N;
    int wintype;
    int nh;
    int even;
    double* cosr;
    double* sinr;
    double* window;
    double* X;
    double* impulse;
    fftw_plan p_c2r;
} fsamp, *FSAMP;

FSAMP create_fsamp (int N, int wintype)
{
    FSAMP a = (FSAMP) malloc0 (sizeof (fsamp));
    a->N       = N;
    a->wintype = wintype;
    a->nh      = N / 2 + 1;
    a->even    = !(N & 1);

    double d     = (double)(N - 1) / 2.0;
    double inv_N = 1.0 / (double) N;

    a->cosr   = (double *) malloc0 (a->nh * sizeof (double));
    a->sinr   = (double *) malloc0 (a->nh * sizeof (double));
    {
        int k;
        for (k = 0; k < a->nh; k++)
        {
            double phs = - TWOPI * d * (double) k / (double) N;
            a->cosr[k] = cos (phs) * inv_N;
            a->sinr[k] = sin (phs) * inv_N;
        }
    }
    a->window  = get_fsamp_window (N, wintype);
    a->X       = (double *) malloc0 (a->nh * sizeof (complex));
    a->impulse = (double *) malloc0 (N      * sizeof (double));
    a->p_c2r = wdsp_plan_dft_c2r_1d (N, (fftw_complex *) a->X, a->impulse, FFTW_PATIENT | FFTW_WISDOM_ONLY);
    if (!a->p_c2r)
        a->p_c2r = wdsp_plan_dft_c2r_1d (N, (fftw_complex *) a->X, a->impulse, FFTW_ESTIMATE);
    return a;
}

void destroy_fsamp (FSAMP a)
{
    wdsp_destroy_plan (a->p_c2r);
    _aligned_free (a->impulse);
    _aligned_free (a->X);
    _aligned_free (a->window);
    _aligned_free (a->sinr);
    _aligned_free (a->cosr);
    _aligned_free (a);
}

void fsamp_exec (FSAMP a, double* A, double* coef, int rtype, double scale)
{
    int k, i, N = a->N, nh = a->nh;
    for (k = 0; k < nh; k++)
    {
        a->X[2 * k + 0] = A[k] * a->cosr[k];
        a->X[2 * k + 1] = A[k] * a->sinr[k];
    }
    if (a->even)
    {
        a->X[2 * (nh - 1) + 0] = 0.0;
        a->X[2 * (nh - 1) + 1] = 0.0;
    }
    fftw_execute (a->p_c2r);
    switch (rtype)
    {
    case 0:
        for (i = 0; i < N; i++)
            coef[i] = scale * a->impulse[i] * a->window[i];
        break;
    case 1:
        for (i = 0; i < N; i++)
        {
            coef[2 * i + 0] = scale * a->impulse[i] * a->window[i];
            coef[2 * i + 1] = 0.0;
        }
        break;
    }
}
