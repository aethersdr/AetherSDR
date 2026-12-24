/*  gaussian.h

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2025-2026 Warren Pratt, NR0V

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


#ifndef _gaussian_h
#define _gaussian_h
#include "firmin.h"
typedef struct _gaussian* GAUSSIAN;

extern GAUSSIAN create_gaussian(int run, int position, int size, int nc, double* in, double* out,
	double f_center, double bandwidth, int samplerate, double gain, double nsigma, int mode);

extern void destroy_gaussian(GAUSSIAN a);

extern void flush_gaussian(GAUSSIAN a);

extern void xgaussian(GAUSSIAN a, int pos);

extern void setBuffers_gaussian(GAUSSIAN a, double* in, double* out);

extern void setSamplerate_gaussian(GAUSSIAN a, int rate);

extern void setSize_gaussian(GAUSSIAN a, int size);

extern void setGain_gaussian(GAUSSIAN a, double gain);

#include "wdsp_platform.h"

extern PORT void SetRXAGaussianRun(int channel, int run);

extern PORT void SetRXAGaussianFreqs(int channel, double f_center, double bandwidth);

extern PORT void SetRXAGaussianGain(int channel, double gain);

#endif
