/*  siphon.h

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2024, 2026 Warren Pratt, NR0V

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

#ifndef _siphon_h
#define _siphon_h

typedef struct _siphon* SIPHON;

extern SIPHON create_siphon (int run, int position, int mode, int disp, int insize, double* in, int sipsize, 
	int fftsize, int specmode);

extern void destroy_siphon (SIPHON a);

extern void flush_siphon (SIPHON a);

extern void xsiphon (SIPHON a, int pos);

extern void setBuffers_siphon (SIPHON a, double* in);

extern void setSamplerate_siphon (SIPHON a, int rate);

extern void setSize_siphon (SIPHON a, int size);

#include "wdsp_platform.h"

extern PORT void TXASetSipAllocDisps (int channel, int n_alloc_disps, int* alloc_run, int* alloc_disp);

extern PORT void create_siphonEXT (int id, int run, int insize, int sipsize, int fftsize, int specmode);

extern PORT void destroy_siphonEXT (int id);

extern PORT void xsiphonEXT (int id, double* buff);

extern PORT void SetSiphonInsize (int id, int size);

#endif
