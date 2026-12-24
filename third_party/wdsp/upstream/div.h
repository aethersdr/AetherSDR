/*  div.h

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2014, 2026 Warren Pratt, NR0V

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

#ifndef _div_h
#define _div_h

typedef struct _div* MDIV;

#include "wdsp_platform.h"

extern PORT void xdivEXT (int id, int nsamples, double **in, double *out);

extern PORT void create_divEXT (int id, int run, int nr, int size);

extern PORT void destroy_divEXT (int id);

#endif