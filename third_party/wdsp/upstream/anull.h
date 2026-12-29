/*  anull.h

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

#ifndef _anull_h
#define _anull_h

#define MAX_EXT_ANULLS		(4)
#define ANULL_MAX_NR		(8)
#define ANULL_INFO_SIZE		(16)

#define ANULL_INFO_STATE		 0
#define ANULL_INFO_COHERENCE	 1
#define ANULL_INFO_DEPTH		 2
#define ANULL_INFO_APPLIED		 3
#define ANULL_INFO_PASSBAND		 4
#define ANULL_INFO_INLIERS		 5
#define ANULL_INFO_DELAY		 6
#define ANULL_INFO_FRAMES		 7
#define ANULL_INFO_DROPPED		 8
#define ANULL_INFO_SYNC			 9
#define ANULL_INFO_MAG			10
#define ANULL_INFO_PHASE		11
#define ANULL_INFO_RESTARTS		12
#define ANULL_INFO_NFFT			13
#define ANULL_INFO_BINWIDTH		14
#define ANULL_INFO_LASTSTEP		15

#define ANULL_STATE_OFF			0
#define ANULL_STATE_ACQUIRING	1
#define ANULL_STATE_NULLING		2
#define ANULL_STATE_LOWCOH		3
#define ANULL_STATE_HELD		4
#define ANULL_STATE_UNACQUIRED	5
#define ANULL_STATE_OBSCURED	6

#define ANULL_MODE_FLOOR		0
#define ANULL_MODE_PASSBAND		1
#define ANULL_MODE_PB_NNR		2

#define ANULL_CMB_INFO_SIZE		(8)

#define ANULL_CMB_STATE			 0
#define ANULL_CMB_SNR_REF		 1
#define ANULL_CMB_SNR_AUX		 2
#define ANULL_CMB_SNR_BASE		 3
#define ANULL_CMB_SNR_CMB		 4
#define ANULL_CMB_GAIN			 5
#define ANULL_CMB_BINS			 6

#define ANULL_CMB_OFF			0
#define ANULL_CMB_WAITING		1
#define ANULL_CMB_BASE			2
#define ANULL_CMB_COMBINING		3

#define ANULL_SRCH_INFO_SIZE	(8)

#define ANULL_SRCH_LOOKS		 0
#define ANULL_SRCH_GROUP		 1
#define ANULL_SRCH_NEEDED		 2
#define ANULL_SRCH_GROUP_COH	 3
#define ANULL_SRCH_BEST_BIN		 4
#define ANULL_SRCH_COHERENT		 5
#define ANULL_SRCH_FREE			 6
#define ANULL_SRCH_PB_BINS		 7

#include "wdsp_platform.h"

extern PORT void create_anullEXT (int id, int run, int nr, int ref, int rate);
extern PORT void destroy_anullEXT (int id);
extern PORT void flush_anullEXT (int id);
extern PORT void xanullEXT (int id, int nsamples, double** in);
extern PORT void SetEXTANULLRun (int id, int run);
extern PORT void SetEXTANULLNr (int id, int nr, int ref);
extern PORT void SetEXTANULLSamplerate (int id, int rate);
extern PORT void SetEXTANULLPassband (int id, double f_low, double f_high);
extern PORT void SetEXTANULLEstBand (int id, double guard, double half_width);
extern PORT void SetEXTANULLTau (int id, double tau);
extern PORT void SetEXTANULLThreshold (int id, double min_coh);
extern PORT void SetEXTANULLHold (int id, int hold);
extern PORT void SetEXTANULLMode (int id, int mode);
extern PORT void SetEXTANULLAcquire (int id);
extern PORT void SetEXTANULLNNRModel (int id, int slot);
extern PORT void SetEXTANULLShift (int id, double fshift);
extern PORT void GetEXTANULLWeights (int id, double* Iw, double* Qw);
extern PORT void GetEXTANULLInfo (int id, double* info);
extern PORT void SetEXTANULLCombine (int id, int combine);
extern PORT void GetEXTANULLCombineInfo (int id, double* info);
extern PORT void GetEXTANULLSearchInfo (int id, double* info);

extern int  anull_active (int id, int nr);
extern void anull_feed (int id, int nr, int nsamples, double** in);
extern int  anull_weights (int id, int nr, double* Iw, double* Qw);

#endif
