/*  compress.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2011, 2013, 2017, 2026 Warren Pratt, NR0V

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

This software is based upon the algorithm described by Peter Martinez, G3PLX,
in the January 2010 issue of RadCom magazine.

*/

#include "comm.h"

typedef struct _compressor
{
	int run;
	int buffsize;
	double *inbuff;
	double *outbuff;
	double gain;
	// AetherSDR patch 25: act as at unity gain without the clip (no gain, no
	// clip) while run stays 1, so bp1 stays in the chain. create_compressor's
	// malloc0 starts it at 0.
	int bypass;
} compressor, *COMPRESSOR;

COMPRESSOR create_compressor (
				int run,
				int buffsize,
				double* inbuff,
				double* outbuff,
				double gain )
{
	COMPRESSOR a;
	a = (COMPRESSOR) malloc0 (sizeof (compressor));
	a->run = run;
	a->inbuff = inbuff;
	a->outbuff = outbuff;
	a->buffsize = buffsize;
	a->gain = gain;
	return a;
}

void destroy_compressor (COMPRESSOR a)
{
	_aligned_free (a);
}

void flush_compressor (COMPRESSOR a)
{

}

void xcompressor (COMPRESSOR a)
{
	int i;
	double mag;
	// AetherSDR patch 25: bypassed, it does what it does at unity gain below
	// its clip (keeps the real part, zeroes Q for bp1 to restore), whatever
	// the gain and the level; bp1 still runs.
	if (a->run && a->bypass)
		for (i = 0; i < a->buffsize; i++)
		{
			a->outbuff[2 * i + 0] = a->inbuff[2 * i + 0];
			a->outbuff[2 * i + 1] = 0.0;
		}
	else if (a->run)
		for (i = 0; i < a->buffsize; i++)
		{
			mag = sqrt(a->inbuff[2 * i + 0] * a->inbuff[2 * i + 0] + a->inbuff[2 * i + 1] * a->inbuff[2 * i + 1]);
			if (a->gain * mag > 1.0)
				a->outbuff[2 * i + 0] = a->inbuff[2 * i + 0] / mag;
			else
				a->outbuff[2 * i + 0] = a->inbuff[2 * i + 0] * a->gain;
			a->outbuff[2 * i + 1] = 0.0;
		}
	else if (a->inbuff != a->outbuff)
		memcpy(a->outbuff, a->inbuff, a->buffsize * sizeof (complex));
}

void setBuffers_compressor (COMPRESSOR a, double* in, double* out)
{
	a->inbuff = in;
	a->outbuff = out;
}

void setSamplerate_compressor (COMPRESSOR a, int rate)
{

}

void setSize_compressor (COMPRESSOR a, int size)
{
	a->buffsize = size;
}

int getRun_compressor (COMPRESSOR a)
{
	return a->run;
}

int* getRunPtr_compressor (COMPRESSOR a)
{
	return &a->run;
}

// AetherSDR patch 30: the clip drive on the object, for a standalone
// compressor (RFC #4836). The body of SetTXACompressorGain below without
// unit_open(), the txa[channel] lookup and the csDSP section, which
// tools/check_wdsp_patch_twins.py checks; locking is the caller's.
void setGain_compressor (COMPRESSOR a, double gain)
{
	if (!is_finite (gain)) return;
	if (gain < -60.0) gain = -60.0;
	if (gain >  60.0) gain =  60.0;
	a->gain = pow (10.0, gain / 20.0);
}

PORT void
SetTXACompressorRun (int channel, int run)
{
	if (!unit_open (channel, 1)) return;
	if (txa[channel].compressor.p->run != run)
	{
		EnterCriticalSection (&ch[channel].csDSP);
		txa[channel].compressor.p->run = run;
		TXASetupBPFilters (channel);
		LeaveCriticalSection (&ch[channel].csDSP);
	}
}

PORT void
SetTXACompressorGain (int channel, double gain)
{
	if (!unit_open (channel, 1)) return;
	if (!is_finite (gain)) return;
	if (gain < -60.0) gain = -60.0;
	if (gain >  60.0) gain =  60.0;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].compressor.p->gain = pow (10.0, gain / 20.0);
	LeaveCriticalSection (&ch[channel].csDSP);
}

// AetherSDR patch 25: no redesign, unlike SetTXACompressorRun: bp1 keeps
// running, so the chain's delay and passband do not change.
PORT void
SetTXACompressorBypass (int channel, int bypass)
{
	if (!unit_open (channel, 1)) return;
	EnterCriticalSection (&ch[channel].csDSP);
	txa[channel].compressor.p->bypass = bypass ? 1 : 0;
	LeaveCriticalSection (&ch[channel].csDSP);
}