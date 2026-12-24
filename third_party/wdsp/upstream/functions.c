/*  functions.c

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
#include <float.h>

double blackman_harris_4 (double cosphi)
{
	return		+ 0.21747
		+ cosphi *  ( - 0.45325
		+ cosphi *  ( + 0.28256
		+ cosphi *  ( - 0.04672 )));
}

double blackman_harris_7 (double cosphi)
{
	return		+ 6.3964424114390378e-02
		+ cosphi *  ( - 2.3993864599352804e-01
		+ cosphi *  ( + 3.5015956323820469e-01
		+ cosphi *  ( - 2.4774111897080783e-01
		+ cosphi *  ( + 8.5438256055858031e-02
		+ cosphi *  ( - 1.2320203369293225e-02
		+ cosphi *  ( + 4.3778825791773474e-04 ))))));
}

double hamming (double cosphi)
{
	return 0.54 - 0.46 * cosphi;
}

double hann (double cosphi)
{
	return 0.5 * (1.0 - cosphi);
}

double bessel_i0 (double x)
{
	double sum = 1.0, term = 1.0;
	const double q = 0.25 * x * x;
	int k;
	for (k = 1; k < 1000; k++)
	{
		term *= q / ((double)k * (double)k);
		sum += term;
		if (term < 1.0e-17 * sum) break;
	}
	return sum;
}

void cosine_ramp (double* ramp, int n, double lo, int down)
{
	const double delta = PI / (double)n;
	double theta = 0.0;
	int i;
	if (down)
		for (i = 0; i <= n; i++)
		{
			ramp[i] = lo + (1.0 - lo) * 0.5 * (1.0 + cos (theta));
			theta += delta;
		}
	else
		for (i = 0; i <= n; i++)
		{
			ramp[i] = lo + (1.0 - lo) * 0.5 * (1.0 - cos (theta));
			theta += delta;
		}
}

int is_finite (double x)
{
	return x >= -DBL_MAX && x <= DBL_MAX;
}

int all_finite (int n, const double* x)
{
	int i;
	for (i = 0; i < n; i++)
		if (!is_finite (x[i]))
			return 0;
	return 1;
}

int is_pow2 (int n)
{
	return n > 0 && (n & (n - 1)) == 0;
}

void prng_seed (unsigned long long* state, unsigned long long seed)
{
	unsigned long long z = seed + 0x9E3779B97F4A7C15ULL;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
	z ^= z >> 31;
	*state = z ? z : 0x9E3779B97F4A7C15ULL;
}

double prng_uniform (unsigned long long* state)
{
	unsigned long long x = *state;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	*state = x;
	return (double)((x * 0x2545F4914F6CDD1DULL) >> 11) * (1.0 / 9007199254740992.0);
}

int compare_double (const void* a, const void* b)
{
	if (*(double*)a < *(double*)b)
		return -1;
	else if (*(double*)a == *(double*)b)
		return 0;
	else
		return 1;
}

void run_once (volatile LONG* state, void (*init) (void))
{
	LONG old;
	if (InterlockedAnd (state, 3) == 2) return;
	old = InterlockedExchange (state, 1);
	if (old == 0)
	{
		init ();
		InterlockedExchange (state, 2);
	}
	else if (old == 2)
		InterlockedExchange (state, 2);
	else
		while (InterlockedAnd (state, 3) != 2)
			Sleep (0);
}

static CRITICAL_SECTION planner_lock;
static volatile LONG planner_lock_state;

static void make_planner_lock (void)
{
	InitializeCriticalSectionAndSpinCount (&planner_lock, 2500);
}

static void enter_planner (void)
{
	run_once (&planner_lock_state, make_planner_lock);
	EnterCriticalSection (&planner_lock);
}

static void leave_planner (void)
{
	LeaveCriticalSection (&planner_lock);
}

fftw_plan wdsp_plan_dft_1d (int n, fftw_complex* in, fftw_complex* out, int sign, unsigned flags)
{
	fftw_plan p;
	enter_planner ();
	p = fftw_plan_dft_1d (n, in, out, sign, flags);
	leave_planner ();
	return p;
}

fftw_plan wdsp_plan_dft_r2c_1d (int n, double* in, fftw_complex* out, unsigned flags)
{
	fftw_plan p;
	enter_planner ();
	p = fftw_plan_dft_r2c_1d (n, in, out, flags);
	leave_planner ();
	return p;
}

fftw_plan wdsp_plan_dft_c2r_1d (int n, fftw_complex* in, double* out, unsigned flags)
{
	fftw_plan p;
	enter_planner ();
	p = fftw_plan_dft_c2r_1d (n, in, out, flags);
	leave_planner ();
	return p;
}

void wdsp_destroy_plan (fftw_plan p)
{
	enter_planner ();
	fftw_destroy_plan (p);
	leave_planner ();
}

int wdsp_import_wisdom_from_filename (const char* filename)
{
	int r;
	enter_planner ();
	r = fftw_import_wisdom_from_filename (filename);
	leave_planner ();
	return r;
}

int wdsp_export_wisdom_to_filename (const char* filename)
{
	int r;
	enter_planner ();
	r = fftw_export_wisdom_to_filename (filename);
	leave_planner ();
	return r;
}
