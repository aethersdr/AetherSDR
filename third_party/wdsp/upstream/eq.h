/*  eq.h

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2016, 2026 Warren Pratt, NR0V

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

#ifndef _eqp_h
#define _eqp_h
#include "firmin.h"
#include "nurbs.h"

#define EQ_MAXIMUM_CONTROL_POINTS                                  256
#define EQ_MAXIMUM_COEFFICIENTS                                  16384
#define EQ_MAXIMUM_DEGREE                                           16
#define EQ_MAXIMUM_U_VALUES                                       1024
#define EQ_MAXIMUM_FPTS              (EQ_MAXIMUM_COEFFICIENTS / 2 + 1)

typedef struct _eqimp* EQIMP;

typedef struct _eqp* EQP;

extern EQIMP create_eqimp(int nfreqs, int nc, int wintype, int max_freqs);

extern void destroy_eqimp (EQIMP a);

extern void eq_impulse(EQIMP a, int N, int nfreqs, double* F, double* G,
	double samplerate, double scale, int ctfmode, int wintype, int deg,
	double* impulse);

extern EQP create_eqp (int run, int size, int nc, int mp, double *in, double *out, 
	int nfreqs, double* F, double* G, int ctfmode, int wintype, int samplerate);

extern void destroy_eqp (EQP a);

extern void flush_eqp (EQP a);

extern void xeqp (EQP a);

extern void setBuffers_eqp (EQP a, double* in, double* out);

extern void setSamplerate_eqp (EQP a, int rate);

extern void setSize_eqp (EQP a, int size);

extern int* getRunPtr_eqp (EQP a);

#endif

