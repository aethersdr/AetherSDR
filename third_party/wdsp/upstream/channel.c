/*  channel.c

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

#include "comm.h"

struct _ch ch[MAX_CHANNELS];

static void start_thread (int channel)
{
	InterlockedBitTestAndSet (&ch[channel].main_alive, 0);
	if (_beginthread (wdspmain, 0, (void *)(uintptr_t)channel) == (uintptr_t)-1)
	{
		InterlockedBitTestAndReset (&ch[channel].main_alive, 0);
		SetEvent (ch[channel].iob.p->Evt_MainExited);
		InterlockedBitTestAndSet (&ch[channel].thread_failed, 0);
		dprintf ("WDSP:  channel %d:  its DSP thread could not be started\n", channel);
	}
}

static void pre_main_build (int channel)
{
	if (ch[channel].in_rate  >= ch[channel].dsp_rate)
		ch[channel].dsp_insize  = ch[channel].dsp_size * (ch[channel].in_rate  / ch[channel].dsp_rate);
	else
		ch[channel].dsp_insize  = ch[channel].dsp_size / (ch[channel].dsp_rate /  ch[channel].in_rate);

	if (ch[channel].out_rate >= ch[channel].dsp_rate)
		ch[channel].dsp_outsize = ch[channel].dsp_size * (ch[channel].out_rate / ch[channel].dsp_rate);
	else
		ch[channel].dsp_outsize = ch[channel].dsp_size / (ch[channel].dsp_rate / ch[channel].out_rate);

	if (ch[channel].in_rate  >= ch[channel].out_rate)
		ch[channel].out_size    = ch[channel].in_size  / (ch[channel].in_rate  / ch[channel].out_rate);
	else
		ch[channel].out_size    = ch[channel].in_size  * (ch[channel].out_rate /  ch[channel].in_rate);

	InterlockedBitTestAndReset (&ch[channel].flushflag, 0);
	InterlockedExchange (&ch[channel].thread_failed, 0);
	create_iobuffs (channel);
}

static void pre_main_destroy (int channel);
static void post_main_destroy (int channel);

static void post_main_build (int channel)
{
	InterlockedBitTestAndSet (&ch[channel].run, 0);
	start_thread (channel);
	if (ch[channel].state == 1)
	 	InterlockedBitTestAndSet (&ch[channel].exchange, 0);
}

static void build_channel (int channel)
{
	pre_main_build (channel);
	create_main (channel);
	post_main_build (channel);
}

static int check_channel (int channel, int want_open)
{
	if (channel < 0 || channel >= MAX_CHANNELS)
		return WDSP_ERR_CHANNEL;
	if (want_open && !ch[channel].open)
		return WDSP_ERR_NOT_OPEN;
	if (!want_open && ch[channel].open)
		return WDSP_ERR_OPEN;
	return WDSP_OK;
}

static int check_type (int type)
{
	return (type == 0 || type == 1) ? WDSP_OK : WDSP_ERR_TYPE;
}

static int check_time (double time)
{
	return (time >= 0.0 && time <= 10.0) ? WDSP_OK : WDSP_ERR_PARAM;
}

static int whole_multiple (int a, int b)
{
	return (a >= b) ? (a % b == 0) : (b % a == 0);
}

static int derived_size (int size, int from_rate, int to_rate, long long* result)
{
	if (to_rate >= from_rate)
	{
		*result = (long long)size * (to_rate / from_rate);
		return 1;
	}
	*result = size / (from_rate / to_rate);
	return (size % (from_rate / to_rate)) == 0;
}

static long long max_ll (long long a, long long b)
{
	return (a > b) ? a : b;
}

static int check_config (int in_size, int dsp_size, int in_rate, int dsp_rate, int out_rate, int depth)
{
	const long long max_size = 1 << 24;
	long long dsp_insize, dsp_outsize, out_size, ring, zeros;
	if (in_size <= 0 || dsp_size <= 0)
		return WDSP_ERR_SIZE;
	if (in_rate <= 0 || dsp_rate <= 0 || out_rate <= 0)
		return WDSP_ERR_RATE;
	if (!is_pow2 (dsp_size) || dsp_size > WDSP_MAX_DSP_SIZE)
		return WDSP_ERR_SIZE;
	if (!whole_multiple (in_rate, dsp_rate) || !whole_multiple (out_rate, dsp_rate) || !whole_multiple (in_rate, out_rate))
		return WDSP_ERR_RATE;
	if (!derived_size (dsp_size, dsp_rate, in_rate,  &dsp_insize)
	 || !derived_size (dsp_size, dsp_rate, out_rate, &dsp_outsize)
	 || !derived_size (in_size,  in_rate,  out_rate, &out_size))
		return WDSP_ERR_SIZE;
	if (in_size > max_size || dsp_size > max_size || dsp_insize > max_size || dsp_outsize > max_size || out_size > max_size)
		return WDSP_ERR_SIZE;
	if (dsp_insize < 2 || dsp_outsize < 2 || out_size < 1 || (dsp_insize & 1) || (dsp_outsize & 1))
		return WDSP_ERR_SIZE;
	ring = depth * max_ll (in_size, dsp_insize);
	if (ring % in_size || ring % dsp_insize)
		return WDSP_ERR_SIZE;
	ring  = depth * max_ll (out_size, dsp_outsize);
	zeros = (depth - 1) * max_ll (out_size, dsp_outsize);
	if (ring % out_size || ring % dsp_outsize || zeros % dsp_outsize)
		return WDSP_ERR_SIZE;
	return WDSP_OK;
}

int check_filter_nc (int channel, int type, int nc)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if (ch[channel].type != type)
		return WDSP_ERR_TYPE;
	if (!is_pow2 (nc) || nc > WDSP_MAX_NC)
		return WDSP_ERR_PARAM;
	return WDSP_OK;
}

int unit_open (int channel, int type)
{
	return channel >= 0 && channel < MAX_CHANNELS && ch[channel].open && ch[channel].type == type;
}

static int open_channel (int channel, int in_size, int dsp_size, int input_samplerate, int dsp_rate, int output_samplerate, 
	int type, int state, double tdelayup, double tslewup, double tdelaydown, double tslewdown, int bfo, int exchangeDepth)
{
	int rc;
	if ((rc = check_channel (channel, 0)) != WDSP_OK)
		return rc;
	if ((rc = check_type (type)) != WDSP_OK)
		return rc;
	if ((rc = check_config (in_size, dsp_size, input_samplerate, dsp_rate, output_samplerate, exchangeDepth)) != WDSP_OK)
		return rc;
	if ((state != 0 && state != 1) || check_time (tdelayup) || check_time (tslewup) || check_time (tdelaydown) || check_time (tslewdown))
		return WDSP_ERR_PARAM;
	ch[channel].exchangeDepth = exchangeDepth;		// AetherSDR patch 20
	ch[channel].in_size = in_size;
	ch[channel].dsp_size = dsp_size;
	ch[channel].in_rate = input_samplerate;
	ch[channel].dsp_rate = dsp_rate;
	ch[channel].out_rate = output_samplerate;
	ch[channel].type = type;
	ch[channel].state = state;
	ch[channel].tdelayup = tdelayup;
	ch[channel].tslewup = tslewup;
	ch[channel].tdelaydown = tdelaydown;
	ch[channel].tslewdown = tslewdown;
	ch[channel].bfo = bfo;
	InterlockedBitTestAndReset (&ch[channel].exchange, 0);
	InitializeCriticalSectionAndSpinCount ( &ch[channel].csDSP, 2500 );
	InitializeCriticalSectionAndSpinCount ( &ch[channel].csEXCH,  2500 );
	build_channel (channel);
	if (_InterlockedAnd (&ch[channel].thread_failed, 3))
	{
		pre_main_destroy (channel);
		destroy_main (channel);
		post_main_destroy (channel);
		DeleteCriticalSection ( &ch[channel].csEXCH  );
		DeleteCriticalSection ( &ch[channel].csDSP );
		return WDSP_ERR_THREAD;
	}
	if (ch[channel].state)
	{
		InterlockedBitTestAndSet (&ch[channel].iob.p->slew.upflag, 0);
		InterlockedBitTestAndSet (&ch[channel].iob.ch_upslew, 0);
		InterlockedBitTestAndReset (&ch[channel].iob.p->exec_bypass, 0);
		InterlockedBitTestAndSet (&ch[channel].exchange, 0);
	}
	ch[channel].open = 1;
	return WDSP_OK;
}

PORT
int OpenChannel (int channel, int in_size, int dsp_size, int input_samplerate, int dsp_rate, int output_samplerate, 
	int type, int state, double tdelayup, double tslewup, double tdelaydown, double tslewdown, int bfo)
{
	// AetherSDR patch 20: every ordinary open selects DSP_MULT explicitly, so a
	// slot reused after a deeper WFM channel does not keep that depth.
	return open_channel (channel, in_size, dsp_size, input_samplerate, dsp_rate, output_samplerate,
		type, state, tdelayup, tslewup, tdelaydown, tslewdown, bfo, DSP_MULT);
}

// AetherSDR patch 20: OpenChannel() with a prepared exchange-ring depth of 2..8
// slots. The depth is refused before anything changes; every other argument has
// OpenChannel()'s contract and return codes.
PORT
int OpenChannelWithExchangeDepth (int channel, int in_size, int dsp_size, int input_samplerate, int dsp_rate, int output_samplerate,
	int type, int state, double tdelayup, double tslewup, double tdelaydown, double tslewdown, int bfo, int exchangeDepth)
{
	if (exchangeDepth < 2 || exchangeDepth > 8)
		return WDSP_ERR_PARAM;
	return open_channel (channel, in_size, dsp_size, input_samplerate, dsp_rate, output_samplerate,
		type, state, tdelayup, tslewup, tdelaydown, tslewdown, bfo, exchangeDepth);
}

static void pre_main_destroy (int channel)
{
	IOB a = ch[channel].iob.p;
	InterlockedBitTestAndReset (&ch[channel].exchange, 0);
	InterlockedBitTestAndReset (&ch[channel].run, 0);
	InterlockedBitTestAndSet (&a->exec_bypass, 0);
	ReleaseSemaphore (a->Sem_BuffReady, 1, 0);
	const double end = wdsp_seconds () + 1.0;
	while (WaitForSingleObject (a->Evt_MainExited, 1) != WAIT_OBJECT_0 && wdsp_seconds () < end)
	{
		ReleaseSemaphore (a->Sem_BuffReady, 1, 0);
	}
	if (a->flush_running)
	{
		InterlockedBitTestAndSet (&a->flush_bypass, 0);
		ReleaseSemaphore (a->Sem_Flush, 1, 0);
		WaitForSingleObject (a->Evt_FlushExited, INFINITE);
	}
}

static void post_main_destroy (int channel)
{
	destroy_iobuffs (channel);
}

PORT
int CloseChannel (int channel)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	ch[channel].open = 0;
	InterlockedBitTestAndReset (&ch[channel].exchange, 0);
	EnterCriticalSection (&ch[channel].csEXCH);
	LeaveCriticalSection (&ch[channel].csEXCH);
	pre_main_destroy (channel);
	destroy_main (channel);
	post_main_destroy (channel);
	DeleteCriticalSection ( &ch[channel].csEXCH  );
	DeleteCriticalSection ( &ch[channel].csDSP );
	return WDSP_OK;
}

void flushChannel (void* p)
{
	int channel = (int)(uintptr_t)p;
	IOB a = ch[channel].iob.p;
	wdsp_set_thread_name ("Wflush", channel);
	while (!InterlockedAnd(&a->flush_bypass, 0xffffffff))
	{
		WaitForSingleObject(a->Sem_Flush, INFINITE);
		if (!InterlockedAnd(&a->flush_bypass, 0xffffffff))
		{
			EnterCriticalSection(&ch[channel].csDSP);
			EnterCriticalSection(&ch[channel].csEXCH);
			flush_iobuffs(channel);
			InterlockedBitTestAndSet(&a->exec_bypass, 0);
			flush_main(channel);
			LeaveCriticalSection(&ch[channel].csEXCH);
			LeaveCriticalSection(&ch[channel].csDSP);
			InterlockedBitTestAndReset(&ch[channel].flushflag, 0);
			SetEvent (a->Evt_Flushed);
		}
	}
	InterlockedBitTestAndReset(&a->flush_bypass, 0);
	SetEvent (a->Evt_FlushExited);
}

static int end_rebuild (int channel, int oldstate)
{
	if (_InterlockedAnd (&ch[channel].thread_failed, 3))
		return WDSP_ERR_THREAD;
	SetChannelState (channel, oldstate, 0);
	return WDSP_OK;
}

static int threads_failed (int channel)
{
	return _InterlockedAnd (&ch[channel].thread_failed, 3) != 0;
}

PORT
int SetType (int channel, int type)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_type (type)) != WDSP_OK)
		return rc;
	if (type != ch[channel].type || threads_failed (channel))
	{
		int oldstate = SetChannelState (channel, 0, 1);
		pre_main_destroy (channel);
		destroy_main (channel);
		post_main_destroy (channel);
		ch[channel].type = type;
		build_channel (channel);
		return end_rebuild (channel, oldstate);
	}
	return WDSP_OK;
}

PORT
int SetInputBuffsize (int channel, int in_size)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_config (in_size, ch[channel].dsp_size, ch[channel].in_rate, ch[channel].dsp_rate, ch[channel].out_rate, ch[channel].exchangeDepth)) != WDSP_OK)
		return rc;
	if (in_size != ch[channel].in_size || threads_failed (channel))
	{
		int oldstate = SetChannelState (channel, 0, 1);
		pre_main_destroy (channel);
		post_main_destroy (channel);
		ch[channel].in_size = in_size;
		pre_main_build (channel);
		post_main_build (channel);
		return end_rebuild (channel, oldstate);
	}
	return WDSP_OK;
}

PORT
int SetDSPBuffsize (int channel, int dsp_size)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_config (ch[channel].in_size, dsp_size, ch[channel].in_rate, ch[channel].dsp_rate, ch[channel].out_rate, ch[channel].exchangeDepth)) != WDSP_OK)
		return rc;
	if (dsp_size != ch[channel].dsp_size || threads_failed (channel))
	{
		int oldstate = SetChannelState (channel, 0, 1);
		pre_main_destroy (channel);
		post_main_destroy (channel);
		ch[channel].dsp_size = dsp_size;
		pre_main_build (channel);
		setDSPBuffsize_main (channel);
		post_main_build (channel);
		return end_rebuild (channel, oldstate);
	}
	return WDSP_OK;
}

PORT
int SetInputSamplerate (int channel, int in_rate)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_config (ch[channel].in_size, ch[channel].dsp_size, in_rate, ch[channel].dsp_rate, ch[channel].out_rate, ch[channel].exchangeDepth)) != WDSP_OK)
		return rc;
	if (in_rate != ch[channel].in_rate || threads_failed (channel))
	{
		int oldstate = SetChannelState (channel, 0, 1);
		pre_main_destroy (channel);
		post_main_destroy (channel);
		ch[channel].in_rate = in_rate;
		pre_main_build (channel);
		setInputSamplerate_main (channel);
		post_main_build (channel);
		return end_rebuild (channel, oldstate);
	}
	return WDSP_OK;
}

PORT
int SetDSPSamplerate (int channel, int dsp_rate)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_config (ch[channel].in_size, ch[channel].dsp_size, ch[channel].in_rate, dsp_rate, ch[channel].out_rate, ch[channel].exchangeDepth)) != WDSP_OK)
		return rc;
	if (dsp_rate != ch[channel].dsp_rate || threads_failed (channel))
	{
		int oldstate = SetChannelState (channel, 0, 1);
		pre_main_destroy (channel);
		post_main_destroy (channel);
		ch[channel].dsp_rate = dsp_rate;
		pre_main_build (channel);
		setDSPSamplerate_main (channel);
		post_main_build (channel);
		return end_rebuild (channel, oldstate);
	}
	return WDSP_OK;
}

PORT
int SetOutputSamplerate (int channel, int out_rate)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_config (ch[channel].in_size, ch[channel].dsp_size, ch[channel].in_rate, ch[channel].dsp_rate, out_rate, ch[channel].exchangeDepth)) != WDSP_OK)
		return rc;
	if (out_rate != ch[channel].out_rate || threads_failed (channel))
	{
		int oldstate = SetChannelState (channel, 0, 1);
		pre_main_destroy (channel);
		post_main_destroy (channel);
		ch[channel].out_rate = out_rate;
		pre_main_build (channel);
		setOutputSamplerate_main (channel);
		post_main_build (channel);
		return end_rebuild (channel, oldstate);
	}
	return WDSP_OK;
}

PORT
int SetAllRates (int channel, int in_rate, int dsp_rate, int out_rate)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_config (ch[channel].in_size, ch[channel].dsp_size, in_rate, dsp_rate, out_rate, ch[channel].exchangeDepth)) != WDSP_OK)
		return rc;
	if ((in_rate != ch[channel].in_rate) || (dsp_rate != ch[channel].dsp_rate) || (out_rate != ch[channel].out_rate)
		|| threads_failed (channel))
	{
		int oldstate = SetChannelState (channel, 0, 1);
		pre_main_destroy (channel);
		post_main_destroy (channel);
		ch[channel].in_rate  = in_rate;
		ch[channel].dsp_rate = dsp_rate;
		ch[channel].out_rate = out_rate;
		pre_main_build (channel);
		setInputSamplerate_main (channel);
		setDSPSamplerate_main (channel);
		setOutputSamplerate_main (channel);
		post_main_build (channel);
		return end_rebuild (channel, oldstate);
	}
	return WDSP_OK;
}

PORT
int SetChannelSizesAndRates (int channel, int in_size, int dsp_size, int in_rate, int dsp_rate, int out_rate)
{
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_config (in_size, dsp_size, in_rate, dsp_rate, out_rate, ch[channel].exchangeDepth)) != WDSP_OK)
		return rc;
	if ((in_size != ch[channel].in_size) || (dsp_size != ch[channel].dsp_size) || (in_rate != ch[channel].in_rate)
		|| (dsp_rate != ch[channel].dsp_rate) || (out_rate != ch[channel].out_rate) || threads_failed (channel))
	{
		int new_dsp_size = (dsp_size != ch[channel].dsp_size);
		int new_in_rate  = (in_rate  != ch[channel].in_rate);
		int new_dsp_rate = (dsp_rate != ch[channel].dsp_rate);
		int new_out_rate = (out_rate != ch[channel].out_rate);
		int oldstate = SetChannelState (channel, 0, 1);
		pre_main_destroy (channel);
		post_main_destroy (channel);
		ch[channel].in_size  = in_size;
		ch[channel].dsp_size = dsp_size;
		ch[channel].in_rate  = in_rate;
		ch[channel].dsp_rate = dsp_rate;
		ch[channel].out_rate = out_rate;
		pre_main_build (channel);
		if (new_dsp_size)
			setDSPBuffsize_main (channel);
		if (new_in_rate)
			setInputSamplerate_main (channel);
		if (new_dsp_rate)
			setDSPSamplerate_main (channel);
		if (new_out_rate)
			setOutputSamplerate_main (channel);
		post_main_build (channel);
		return end_rebuild (channel, oldstate);
	}
	return WDSP_OK;
}

static int wait_flushflag (int channel, double seconds)
{
	IOB a = ch[channel].iob.p;
	const double end = wdsp_seconds () + seconds;
	while (_InterlockedAnd (&ch[channel].flushflag, 1))
	{
		double left = end - wdsp_seconds ();
		if (left <= 0.0)
			return 0;
		WaitForSingleObject (a->Evt_Flushed, (DWORD)(1000.0 * left) + 1);
	}
	return 1;
}

// AetherSDR patch 7: see SetChannelState() case 1. Ends a turn-off whose ramp
// the host has not clocked out by doing here what flushChannel() would do once
// the ramp completed, with the same locks in the same order. The caller must
// guarantee no fexchange* call is in progress or starts during this:
// flush_iobuffs() recreates Sem_OutReady, which a blocking fexchange* may be
// waiting on.
static void end_pending_turnoff (int channel)
{
	IOB a = ch[channel].iob.p;
	EnterCriticalSection (&ch[channel].csDSP);
	EnterCriticalSection (&ch[channel].csEXCH);
	if (_InterlockedAnd (&a->slew.downflag, 1))
	{
		InterlockedBitTestAndReset (&ch[channel].exchange, 0);
		flush_iobuffs (channel);
		InterlockedBitTestAndSet (&a->exec_bypass, 0);
		flush_main (channel);
		InterlockedBitTestAndReset (&ch[channel].flushflag, 0);
	}
	LeaveCriticalSection (&ch[channel].csEXCH);
	LeaveCriticalSection (&ch[channel].csDSP);
}

static void wait_turnoff (int channel)
{
	IOB a = ch[channel].iob.p;
	if (!wait_flushflag (channel, 0.100))
	{
		InterlockedBitTestAndReset (&ch[channel].exchange, 0);
		EnterCriticalSection (&ch[channel].csEXCH);
		if (_InterlockedAnd (&a->slew.downflag, 1))
		{
			InterlockedBitTestAndReset (&a->slew.downflag, 0);
			ReleaseSemaphore (a->Sem_Flush, 1, 0);
		}
		LeaveCriticalSection (&ch[channel].csEXCH);
		if (!wait_flushflag (channel, 1.000))
			InterlockedBitTestAndReset (&ch[channel].flushflag, 0);
	}
}

PORT
int SetChannelState (int channel, int state, int dmode)
{
	IOB a;
	int prior_state, rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if (state != 0 && state != 1)
		return WDSP_ERR_PARAM;
	if (state == 1 && _InterlockedAnd (&ch[channel].thread_failed, 3))
		return WDSP_ERR_THREAD;
	a = ch[channel].iob.p;
	prior_state = ch[channel].state;
	if (ch[channel].state != state)
	{
		ch[channel].state = state;
		switch (ch[channel].state)
		{
		case 0:
			InterlockedBitTestAndSet (&a->slew.downflag, 0);
			InterlockedBitTestAndSet (&ch[channel].flushflag, 0);
			if (dmode)
				wait_turnoff (channel);
			break;
		case 1:
			// AetherSDR patches 7 and 8: a start first settles any turn-off.
			// A ramp the host has not clocked out (downflag still set) is
			// ended and flushed here rather than waited for: a host that
			// stopped with dmode 0 and is not clocking would otherwise pay
			// wait_turnoff()'s 100 ms timeout on every restart. The flush is
			// the one the timeout would do, so no pre-stop audio plays after
			// the start. Nothing released Sem_Flush for that ramp (only its
			// completion does), so the flush thread is idle and flushflag is
			// cleared too. A ramp that already completed has released the
			// flush thread, and wait_turnoff() waits for that flush on
			// Evt_Flushed. The host must not be clocking this channel during
			// the call (see end_pending_turnoff()).
			end_pending_turnoff (channel);
			wait_turnoff (channel);
			InterlockedBitTestAndSet (&a->slew.upflag, 0);
			InterlockedBitTestAndSet (&ch[channel].iob.ch_upslew, 0);
			InterlockedBitTestAndReset (&a->exec_bypass, 0);
			InterlockedBitTestAndSet (&ch[channel].exchange, 0);
			break;
		}
	}
	else if (state == 0 && dmode)
	{
		// AetherSDR patch 23: already off. Wait only for a turn-off whose ramp
		// has completed (exchange clear, flushflag set); its flush needs only
		// the flush thread. A ramp still pending advances only when the host
		// clocks fexchange*, which a host inside RXASetNC/TXASetNC/
		// SetDSPBuffsize/SetDSPSamplerate or CloseChannel cannot do, so it is
		// left pending; the next start ends and flushes it (patch 7).
		if (!_InterlockedAnd (&ch[channel].exchange, 1))
			wait_turnoff (channel);
	}
	return prior_state;
}

PORT
int SetChannelTDelayUp (int channel, double time)
{
	IOB a;
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_time (time)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csEXCH);
	a = ch[channel].iob.p;
	ch[channel].tdelayup = time;
	update_slews (a);
	LeaveCriticalSection (&ch[channel].csEXCH);
	return WDSP_OK;
}

PORT
int SetChannelTSlewUp (int channel, double time)
{
	IOB a;
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_time (time)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csEXCH);
	a = ch[channel].iob.p;
	ch[channel].tslewup = time;
	update_slews (a);
	LeaveCriticalSection (&ch[channel].csEXCH);
	return WDSP_OK;
}

PORT
int SetChannelTDelayDown (int channel, double time)
{
	IOB a;
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_time (time)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csEXCH);
	a = ch[channel].iob.p;
	ch[channel].tdelaydown = time;
	update_slews (a);
	LeaveCriticalSection (&ch[channel].csEXCH);
	return WDSP_OK;
}

PORT
int SetChannelTSlewDown (int channel, double time)
{
	IOB a;
	int rc;
	if ((rc = check_channel (channel, 1)) != WDSP_OK)
		return rc;
	if ((rc = check_time (time)) != WDSP_OK)
		return rc;
	EnterCriticalSection (&ch[channel].csEXCH);
	a = ch[channel].iob.p;
	ch[channel].tslewdown = time;
	update_slews (a);
	LeaveCriticalSection (&ch[channel].csEXCH);
	return WDSP_OK;
}
// AetherSDR patch 11 (#5747): discard everything queued in a TX channel and
// leave it stopped, for a host that stops clocking audio on unkey. A stop's
// down-ramp needs further fexchange* calls, so SetChannelState(ch, 0, 0) cannot
// flush such a channel. Takes csDSP then csEXCH, as flushChannel() does; refuses
// an RX channel and a flush already requested, whose thread would otherwise race
// a later restart. Returns 1 when it discarded, 0 when it refused.
PORT
int DiscardTXAChannelData (int channel)
{
	IOB a;
	int discarded = 0;
	if (!unit_open (channel, 1))
		return 0;
	a = ch[channel].iob.p;
	EnterCriticalSection (&ch[channel].csDSP);
	EnterCriticalSection (&ch[channel].csEXCH);
	if (!_InterlockedAnd (&ch[channel].flushflag, 1))
	{
		InterlockedBitTestAndReset (&ch[channel].exchange, 0);
		InterlockedBitTestAndSet (&a->exec_bypass, 0);
		ch[channel].state = 0;
		flush_iobuffs (channel);
		flush_main (channel);
		discarded = 1;
	}
	LeaveCriticalSection (&ch[channel].csEXCH);
	LeaveCriticalSection (&ch[channel].csDSP);
	return discarded;
}
