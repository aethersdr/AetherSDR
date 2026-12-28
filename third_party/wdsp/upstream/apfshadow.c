/*  apfshadow.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2025, 2026 Warren Pratt, NR0V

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

typedef struct _apfshadow
{
	int selection;
	int run;
	double f_center;
	double bandwidth;
	double gain;
} apfshadow, *APFSHADOW;

APFSHADOW create_apfshadow (int selection, int run, double f_center, double bandwidth, double gain)
{
	APFSHADOW a = (APFSHADOW)malloc0 (sizeof (apfshadow));
	a->selection = selection;
	a->run = run;
	a->f_center = f_center;
	a->bandwidth = bandwidth;
	a->gain = gain;
	return a;
}

void destroy_apfshadow (APFSHADOW a)
{
	_aligned_free (a);
}

PORT
void SetRXASPCWSelection (int channel, int selection)
{
	if (!unit_open (channel, 0)) return;
	if (selection < 0 || selection > 3) return;
	APFSHADOW a = rxa[channel].apfshadow.p;
	EnterCriticalSection (&ch[channel].csDSP);
	if (a->selection != selection)
	{
		a->selection = selection;
		switch (a->selection)
		{
		case 0:
			SetRXAMatchedRun (channel, 0);
			SetRXAGaussianRun (channel, 0);
			SetRXABiQuadRun (channel, 0);
			SetRXADoublepoleFreqs (channel, a->f_center, a->bandwidth);
			SetRXADoublepoleGain (channel, a->gain);
			SetRXADoublepoleRun (channel, a->run);
			break;
		case 1:
			SetRXADoublepoleRun (channel, 0);
			SetRXAGaussianRun (channel, 0);
			SetRXABiQuadRun (channel, 0);
			SetRXAMatchedFreqs (channel, a->f_center, a->bandwidth);
			SetRXAMatchedGain (channel, sqrt (2.0) * a->gain);
			SetRXAMatchedRun (channel, a->run);
			break;
		case 2:
			SetRXADoublepoleRun (channel, 0);
			SetRXAMatchedRun (channel, 0);
			SetRXABiQuadRun (channel, 0);
			SetRXAGaussianFreqs (channel, a->f_center, a->bandwidth);
			SetRXAGaussianGain (channel, sqrt (2.0) * a->gain);
			SetRXAGaussianRun (channel, a->run);
			break;
		case 3:
			SetRXADoublepoleRun (channel, 0);
			SetRXAMatchedRun (channel, 0);
			SetRXAGaussianRun (channel, 0);
			SetRXABiQuadFreq (channel, a->f_center);
			SetRXABiQuadBandwidth (channel, a->bandwidth);
			SetRXABiQuadGain (channel, a->gain);
			SetRXABiQuadRun (channel, a->run);
			break;
		default:
			break;
		}
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXASPCWRun (int channel, int run)
{
	if (!unit_open (channel, 0)) return;
	APFSHADOW a = rxa[channel].apfshadow.p;
	EnterCriticalSection (&ch[channel].csDSP);
	a->run = run;
	switch (a->selection)
	{
	case 0:
		SetRXADoublepoleRun (channel, a->run);
		break;
	case 1:
		SetRXAMatchedRun (channel, a->run);
		break;
	case 2:
		SetRXAGaussianRun (channel, a->run);
		break;
	case 3:
		SetRXABiQuadRun (channel, a->run);
		break;
	default:
		break;
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXASPCWFreq (int channel, double f_center)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (f_center)) return;
	APFSHADOW a = rxa[channel].apfshadow.p;
	EnterCriticalSection (&ch[channel].csDSP);
	a->f_center = f_center;
	switch (a->selection)
	{
	case 0:
		SetRXADoublepoleFreqs (channel, a->f_center, a->bandwidth);
		break;
	case 1:
		SetRXAMatchedFreqs (channel, a->f_center, a->bandwidth);
		break;
	case 2:
		SetRXAGaussianFreqs (channel, a->f_center, a->bandwidth);
		break;
	case 3:
		SetRXABiQuadFreq (channel, a->f_center);
		break;
	default:
		break;
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXASPCWBandwidth (int channel, double bandwidth)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (bandwidth)) return;
	if (!(bandwidth > 0.0)) return;
	APFSHADOW a = rxa[channel].apfshadow.p;
	EnterCriticalSection (&ch[channel].csDSP);
	a->bandwidth = bandwidth;
	switch (a->selection)
	{
	case 0:
		SetRXADoublepoleFreqs (channel, a->f_center, a->bandwidth);
		break;
	case 1:
		SetRXAMatchedFreqs (channel, a->f_center, a->bandwidth);
		break;
	case 2:
		SetRXAGaussianFreqs (channel, a->f_center, a->bandwidth);
		break;
	case 3:
		SetRXABiQuadBandwidth (channel, a->bandwidth);
		break;
	default:
		break;
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXASPCWGain (int channel, double gain)
{
	if (!unit_open (channel, 0)) return;
	if (!is_finite (gain)) return;
	APFSHADOW a = rxa[channel].apfshadow.p;
	EnterCriticalSection (&ch[channel].csDSP);
	a->gain = gain;
	switch (a->selection)
	{
	case 0:
		SetRXADoublepoleGain (channel, a->gain);
		break;
	case 1:
		SetRXAMatchedGain (channel, sqrt(2.0) * a->gain);
		break;
	case 2:
		SetRXAGaussianGain (channel, sqrt(2.0) * a->gain);
		break;
	case 3:
		SetRXABiQuadGain (channel, a->gain);
		break;
	default:
		break;
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

