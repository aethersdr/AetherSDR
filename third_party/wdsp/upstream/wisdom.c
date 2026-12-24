/*  wisdom.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013-2026 Warren Pratt, NR0V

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

static char status[128];

PORT
char* wisdom_get_status()
{
	return status;
}

#define WISDOM_SIZES	13
#define WISDOM_PLANS	(4 * WISDOM_SIZES)

static const char* wisdom_kind[4] = { "COMPLEX FORWARD ", "COMPLEX BACKWARD", "REAL    FORWARD ", "REAL    INVERSE " };

static fftw_plan wisdom_plan (int k, int n, double* in, double* out, unsigned flags)
{
	switch (k)
	{
	case 0:  return wdsp_plan_dft_1d (n, (fftw_complex*)in, (fftw_complex*)out, FFTW_FORWARD, flags);
	case 1:  return wdsp_plan_dft_1d (n, (fftw_complex*)in, (fftw_complex*)out, FFTW_BACKWARD, flags);
	case 2:  return wdsp_plan_dft_r2c_1d (n, in, (fftw_complex*)out, flags);
	default: return wdsp_plan_dft_c2r_1d (n, (fftw_complex*)in, out, flags);
	}
}

static void wisdom_plan_index (int p, int* k, int* n)
{
	int complex_part = p < 2 * WISDOM_SIZES;
	int q = complex_part ? p : p - 2 * WISDOM_SIZES;
	*n = 64 << (q / 2);
	*k = (complex_part ? 0 : 2) + (q % 2);
}

PORT
int WDSPwisdom (char* directory)
{
	int wisdom_return = 0;
	fftw_plan tplan;
	FILE *stream;
	double* fftin;
	double* fftout;
	char wisdom_file[1024];
	char missing[WISDOM_PLANS];
	int p, k, n, nmissing = 0, loaded;
	const int maxsize = MAX_WISDOM_SIZE + 1;
	if (directory == NULL) return -1;
	int pathlen = snprintf(wisdom_file, sizeof(wisdom_file), "%s%s", directory, "wdspWisdom01");
	if (pathlen < 0 || (size_t)pathlen >= sizeof(wisdom_file)) return -1;
	loaded = wdsp_import_wisdom_from_filename (wisdom_file);
	fftin =  (double *) malloc0 (maxsize * sizeof (complex));
	fftout = (double *) malloc0 (maxsize * sizeof (complex));
	for (p = 0; p < WISDOM_PLANS; p++)
	{
		wisdom_plan_index (p, &k, &n);
		tplan = loaded ? wisdom_plan (k, n, fftin, fftout, FFTW_PATIENT | FFTW_WISDOM_ONLY) : NULL;
		missing[p] = (tplan == NULL);
		if (tplan) wdsp_destroy_plan (tplan);
		nmissing += missing[p];
	}
	if (nmissing)
	{
		AllocConsole();
	    freopen_s(&stream, "conout$", "w", stdout);
		if (nmissing == WISDOM_PLANS)
		{
			fprintf(stdout, "Optimizing FFT sizes through %d\n\n", MAX_WISDOM_SIZE);
			sprintf(status, "Optimizing FFT sizes through %d", MAX_WISDOM_SIZE);
		}
		else
		{
			fprintf(stdout, "Completing the FFT wisdom:  %d of its %d plans are missing\n\n", nmissing, WISDOM_PLANS);
			sprintf(status, "Completing the FFT wisdom:  %d of %d plans missing", nmissing, WISDOM_PLANS);
		}
		fprintf(stdout, "Please do not close this window until wisdom plans are completed.\n\n");
		for (p = 0; p < WISDOM_PLANS; p++)
		{
			if (!missing[p]) continue;
			wisdom_plan_index (p, &k, &n);
			fprintf(stdout, "Planning %s FFT size %d\n", wisdom_kind[k], n);
			fflush(stdout);
			sprintf(status, "Planning %s FFT size %d\n", wisdom_kind[k], n);
			tplan = wisdom_plan (k, n, fftin, fftout, FFTW_PATIENT);
			fftw_execute (tplan);
			wdsp_destroy_plan (tplan);
		}
		if (wdsp_export_wisdom_to_filename (wisdom_file))
		{
			fprintf(stdout, "\nFFTW planning complete.\n");
			fflush(stdout);
			sprintf(status, "\nFFTW planning complete.\n");
		}
		else
		{
			fprintf(stdout, "\nFFTW planning complete, but the wisdom file could not be written:\n%s\n", wisdom_file);
			fflush(stdout);
			snprintf(status, sizeof (status), "FFTW planning complete;  the wisdom file could not be written");
			dprintf ("WDSPwisdom ():  the wisdom file could not be written:  %s\n", wisdom_file);
		}
		FreeConsole();
		wisdom_return = 1;
	}
	_aligned_free (fftout);
	_aligned_free (fftin);
	return wisdom_return;
}
