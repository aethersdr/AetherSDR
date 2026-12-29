/*  iobuffs.h

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2026 Warren Pratt, NR0V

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

#ifndef _iobuffs_h
#define _iobuffs_h
#include "comm.h"
typedef struct _iobf
{
	int   channel;
	int   in_size;								// num of input samples in a fexchange call
	int   out_size;								// number of output samples in a fexchange()
	int   r1_outsize;							// number of samples taken out for processing
	int   r2_insize;							// number of processed samples returned to the output-ring
	int   r1_size;								// size of a single maximum sized transfer
	int   r2_size;								// size of a single maximum sized transfer
	int   r1_active_buffsize;					// size of input pseudo-ring (in complex samples)
	int   r2_active_buffsize;					// size of output pseudo-ring (in complex samples)
	
	double* r1_baseptr;							// pointer to input pseudo-ring
	int   r1_inidx;								// index of COMPLEX samples in the buffer
	int   r1_outidx;							// index of COMPLEX samples in the buffer
	int   r1_unqueuedsamps;						// num input samples not yet queued/released for execution

	double* r2_baseptr;							// pointer to output pseudo-ring
	int   r2_inidx;								// index of COMPLEX samples in the buffer
	int   r2_outidx;							// index of COMPLEX samples in the buffer
	int   r2_havesamps;							// number of processed samples in output pseudo-ring
	int   r2_unqueuedsamps;						// num of output samples not yet queued/released for output
	int   r1_pending;							// input samples not yet taken
	int   r1_buffs;								// buffers counted, not yet processed
	CRITICAL_SECTION r2_ControlSection;			// guards r2_havesamps, r1_pending, r1_buffs

	int bfo;									// block_for_output, wait until output is available
	HANDLE Sem_OutReady;						// count = number of buffers ready for output
	HANDLE Sem_BuffReady;						// count = number of buffers queued to process
	volatile long exec_bypass;
	volatile long flush_bypass;
	HANDLE Sem_Flush;
	struct
	{
		int ustate;
		int dstate;
		int ucount;
		int dcount;
		int ndelup;
		int ntup;
		double* cup;
		int ndeldown;
		int ntdown;
		double* cdown;
		volatile long upflag;
		volatile long downflag;
	} slew;
	HANDLE Evt_Flushed;							// set by flush thread when it clears 'flushflag'
	HANDLE Evt_FlushExited;						// set by flush thread as its last act
	HANDLE Evt_MainExited;						// set by DSP thread as its last act
	int flush_running;							// 1=>flush thread started; 0 couldn't be
} iob, *IOB;

extern void create_slews (IOB a);

extern void destroy_slews (IOB a);

extern void flush_slews (IOB a);

extern void update_slews (IOB a);

extern void create_iobuffs (int channel);

extern void destroy_iobuffs (int channel);

extern void flush_iobuffs (int channel);

#include "wdsp_platform.h"

enum wdspExchangeError
{
	WDSP_EXCH_OK		=  0,
	WDSP_EXCH_OVERRUN	= -1,		// this input overwrote input the DSP thread had not yet taken
	WDSP_EXCH_NO_OUTPUT	= -2,		// bfo = 0:  no output was ready;  zeros were returned
	WDSP_EXCH_BOTH		= -3,		// both
	WDSP_EXCH_CHANNEL	= -4		// illegal channel number: nothing exchanged
};

PORT
void fexchange0 (int channel, double* in, double* out, int* error);	

PORT
extern void fexchange2 (int channel, INREAL *Iin, INREAL *Qin, OUTREAL *Iout, OUTREAL *Qout, int* error);

extern int dexchange (int channel, double* in, double* out);

// AetherSDR patch 15
PORT int GetChannelOutputReady (int channel);

#endif