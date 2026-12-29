/*  comm.h

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2024, 2025, 2026 Warren Pratt, NR0V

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

#include "wdsp_platform.h"
#include WDSP_FFTW3_H

#include "amd.h"
#include "ammod.h"
#include "amsq.h"
#include "analyzer.h"
#include "anf.h"
#include "anr.h"
#include "anull.h"
#include "apfshadow.h"
#include "bandpass.h"
#include "calcc.h"
#include "cblock.h"
#include "cfcomp.h"
#include "cfir.h"
#include "channel.h"
#include "cmath.h"
#include "compress.h"
#include "delay.h"
#include "dexp.h"
#include "div.h"
#include "doublepole.h"
#include "eer.h"
#include "emnr.h"
#include "emph.h"
#include "eq.h"
#include "fcurve.h"
#include "fir.h"
#include "firmin.h"
#include "fmd.h"
#include "fmmod.h"
#include "fmsq.h"
#include "functions.h"
#include "gain.h"
#include "gaussian.h"
#include "gen.h"
#include "icfir.h"
#include "iir.h"
#include "iobuffs.h"
#include "iqc.h"
#include "lmath.h"
#include "main.h"
#include "matchedCW.h"
#include "meter.h"
#include "meterlog10.h"
#include "nbp.h"
#include "nnr.h"
#include "nnrbypass.h"
#include "nob.h"
#include "nobII.h"
#include "nurbs.h"
#include "osctrl.h"
#include "patchpanel.h"
#include "phrot.h"
#include "resample.h"
#include "reshb.h"
#include "rmatch.h"
#include "RXA.h"
#include "sender.h"
#include "shift.h"
#include "siphon.h"
#include "slew.h"
#include "snb.h"
#include "ssql.h"
#include "TXA.h"
#include "utilities.h"
#include "varsamp.h"
#include "wbfm.h"
#include "wcpAGC.h"

#define _Thetis

#define MAX_CHANNELS					32
#define DSP_MULT						2
#define INREAL							float
#define OUTREAL							float

#define dMAX_DISPLAYS					72
#define dMAX_STITCH						4
#define dMAX_NUM_FFT					1
#define dMAX_PIXELS						16384
#define dMAX_AVERAGE					60
#ifdef _Thetis
#define dINREAL							double
#else
#define dINREAL							float
#endif
#define dOUTREAL						float
#define dSAMP_BUFF_MULT					2
#define dNUM_PIXEL_BUFFS				3
#define dMAX_M							1
#define dMAX_N							100
#define dMAX_CAL_SETS					2
#define dMAX_PIXOUTS					4

#define MAX_WISDOM_SIZE                 262144

#define PI								3.1415926535897932
#define TWOPI							6.2831853071795864

typedef double complex[2];
#ifndef M_PI
#  define M_PI 3.14159265358979323846
#endif

