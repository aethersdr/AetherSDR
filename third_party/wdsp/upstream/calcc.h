/*  calcc.h

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2016, 2023, 2026 Warren Pratt, NR0V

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

#ifndef _calcc_h
#define _calcc_h

typedef struct _calcc* CALCC;

extern CALCC create_calcc(int channel, int runcal, int size, int rate, double hw_scale,
	double moxdelay, double loopdelay, int mox);

extern void destroy_calcc (CALCC a);

extern void flush_calcc (CALCC a);

#include "wdsp_platform.h"

extern PORT void pscc (int channel, int size, double* tx, double* rx);

#endif

