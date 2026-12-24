/*  nnr.h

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

#ifndef _nnr_h
#define _nnr_h

typedef struct _nnr* NNR;

extern NNR create_nnr
	(
	int run,						// 0 => bypass, 1 => enable
	int position,					// position in the processing chain
	int size,						// input/output buffer size, complex samples
	double* in_buff,				// pointer to input buffer
	double* out_buff,				// pointer to output buffer
	int rate,						// dsp sample rate, Hz
	double mask_floor,				// minimum mask magnitude, dB (e.g. -20.0)
	int cmode						// I/Q handling; see notes in nnr.c
	);

extern void destroy_nnr (NNR a);

extern void flush_nnr (NNR a);

extern void xnnr (NNR a, int pos);

extern void setBuffers_nnr (NNR a, double* in, double* out);

extern void setSamplerate_nnr (NNR a, int rate);

extern void setSize_nnr (NNR a, int size);

extern int getDelay_nnr (NNR a);

extern int getPosition_nnr(NNR a);

extern void xnnrq (NNR a, BANDPASS bp1, int pos);

extern void setNNRbypassRun(int channel);

// Standalone control surface -- the RXA properties below without the channel.
// Locking is the caller's; see the note in nnr.c.

extern int setModel_nnr (NNR a, int slot);

extern int getModel_nnr (NNR a);

extern void setRun_nnr (NNR a, int run);

extern void setPosition_nnr (NNR a, int position);

extern void setCmode_nnr (NNR a, int cmode);

extern void setMaskFloor_nnr (NNR a, double floor_db);

extern void setTestMode_nnr (NNR a, int mode);

extern void setAlpha_nnr (NNR a, double alpha);

extern void setAlphaKnee_nnr (NNR a, double knee_db);

extern void setTau_nnr (NNR a, double tau);

extern void setMaxGain_nnr (NNR a, double gmax_db);

extern void setSmooth_nnr (NNR a, double att_ms, double rel_ms);


#endif
