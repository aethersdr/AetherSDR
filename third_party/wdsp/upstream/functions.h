/*  functions.h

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

#ifndef _functions_h
#define _functions_h

extern double blackman_harris_4 (double cosphi);
extern double blackman_harris_7 (double cosphi);
extern double hamming (double cosphi);
extern double hann (double cosphi);

extern double bessel_i0 (double x);

extern void cosine_ramp (double* ramp, int n, double lo, int down);

extern int is_finite (double x);
extern int all_finite (int n, const double* x);
extern int is_pow2 (int n);

extern void prng_seed (unsigned long long* state, unsigned long long seed);
extern double prng_uniform (unsigned long long* state);

extern int compare_double (const void* a, const void* b);

extern void run_once (volatile LONG* state, void (*init) (void));

extern fftw_plan wdsp_plan_dft_1d (int n, fftw_complex* in, fftw_complex* out, int sign, unsigned flags);
extern fftw_plan wdsp_plan_dft_r2c_1d (int n, double* in, fftw_complex* out, unsigned flags);
extern fftw_plan wdsp_plan_dft_c2r_1d (int n, fftw_complex* in, double* out, unsigned flags);
extern void wdsp_destroy_plan (fftw_plan p);
extern int wdsp_import_wisdom_from_filename (const char* filename);
extern int wdsp_export_wisdom_to_filename (const char* filename);

#endif
