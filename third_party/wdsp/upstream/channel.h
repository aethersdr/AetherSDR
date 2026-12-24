/*  channel.h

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

#ifndef _setupchannel_h
#define _setupchannel_h
#include "comm.h"

struct _ch
{
	int type;
	int open;					// 1 while the channel is open
	volatile long run;			// when 1, thread loops; when 0, thread terminates
	volatile long exchange;		// when 1, fexchange() operates; when 0, it just returns
	int in_rate;				// input samplerate
	int out_rate;				// output samplerate
	int in_size;				// input buffsize (complex samples) in a fexchange() operation
	int dsp_rate;				// sample rate for mainstream dsp processing
	int dsp_size;				// number samples per buffer thru dsp blocks
	int dsp_insize;				// size (complex samples) of the output of the r1 (input) buffer
	int dsp_outsize;			// size (complex samples) of the input of the r2 (output) buffer
	int out_size;				// output buffsize (complex samples) in a fexchange() operation
	CRITICAL_SECTION csDSP;		// used to block dsp while parameters are updated or buffers flushed
	CRITICAL_SECTION csEXCH;	// block for fexchange() when updating parms or flushing
	int state;					// 0 for channel OFF; 1 for channel ON
	double tdelayup;
	double tslewup;
	double tdelaydown;
	double tslewdown;
	int bfo;					// 'block_for_output', block fexchange until output is available
	volatile long flushflag;
	volatile long main_alive;	// 1 while the main dsp thread (wdspmain) is running
	struct	//io buffers
	{
		IOB p;					// the channel's io buffers
		volatile long ch_upslew;
	} iob;
	volatile long thread_failed;	// bit 0:  DSP thread failed;  bit 1:  flush thread
	int exchangeDepth;			// AetherSDR patch 20: prepared ring slots; OpenChannel() sets DSP_MULT
};

extern struct _ch ch[];

#include "wdsp_platform.h"

enum wdspChannelError
{
	WDSP_OK				=  0,
	WDSP_ERR_CHANNEL	= -1,		// the channel number is not 0 to MAX_CHANNELS - 1 (31)
	WDSP_ERR_NOT_OPEN	= -2,		// the channel is not open
	WDSP_ERR_OPEN		= -3,		// OpenChannel ():  the channel is already open
	WDSP_ERR_TYPE		= -4,		// type is not 0 (RXA) or 1 (TXA), or call to wrong type
	WDSP_ERR_SIZE		= -5,		// in_size or dsp_size breaks the rules
	WDSP_ERR_RATE		= -6,		// the sample rates break the rules
	WDSP_ERR_PARAM		= -7,		// bad state, time or filter length
	WDSP_ERR_THREAD		= -8		// the channel's DSP thread or flush thread could not be started
};

#define WDSP_MAX_DSP_SIZE	16384
#define WDSP_MAX_NC			16384

#define WDSP_DEFAULT_NC		2048

extern int check_filter_nc (int channel, int type, int nc);

extern int unit_open (int channel, int type);

PORT int OpenChannel (int channel, int in_size, int dsp_size, int input_samplerate, int dsp_rate, int output_samplerate, int type, int state, double tdelayup, double tslewup, double tdelaydown, double tslewdown, int bfo);

// AetherSDR patch 20: OpenChannel() with 2..8 exchange-ring slots instead of DSP_MULT.
PORT int OpenChannelWithExchangeDepth (int channel, int in_size, int dsp_size, int input_samplerate, int dsp_rate, int output_samplerate, int type, int state, double tdelayup, double tslewup, double tdelaydown, double tslewdown, int bfo, int exchangeDepth);

PORT int CloseChannel (int channel);

extern void flushChannel (void* p);

PORT int SetType (int channel, int type);

PORT int SetInputBuffsize (int channel, int in_size);

PORT int SetDSPBuffsize (int channel, int dsp_size);

PORT int SetInputSamplerate  (int channel, int samplerate);

PORT int SetDSPSamplerate (int channel, int samplerate);

PORT int SetOutputSamplerate (int channel, int samplerate);

PORT int SetAllRates (int channel, int in_rate, int dsp_rate, int out_rate);

PORT int SetChannelSizesAndRates (int channel, int in_size, int dsp_size, int in_rate, int dsp_rate, int out_rate);

PORT int SetChannelState (int channel, int state, int dmode);

PORT int SetChannelTDelayUp (int channel, double time);

PORT int SetChannelTSlewUp (int channel, double time);

PORT int SetChannelTDelayDown (int channel, double time);

PORT int SetChannelTSlewDown (int channel, double time);

#endif