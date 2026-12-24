/*  analyzer.h

This file is part of a program that implements a Spectrum Analyzer
used in conjunction with software-defined-radio hardware.

Copyright (C) 2012, 2013, 2014, 2016, 2023, 2025, 2026 Warren Pratt, NR0V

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
#ifndef _analyzer_h
#define _analyzer_h
#include "comm.h"

typedef struct _dp* DP;

enum displayDetectorMode		// SetDisplayDetectorMode (int disp, int pixout, int mode)
{
	DETECTOR_MODE_PEAK         =  0,	// positive peak
	DETECTOR_MODE_ROSENFELL    =  1,	// Rosenfell
	DETECTOR_MODE_AVERAGE      =  2,	// average, adjusted for ENB
	DETECTOR_MODE_SAMPLE       =  3,	// sample, adjusted likewise
	DETECTOR_MODE_RMS          =  4	// RMS across pixel bins and frame of FFTs
};

enum displayAverageMode			// SetDisplayAverageMode (int disp, int pixout, int mode)
{
	AVERAGE_MODE_PEAK_HOLD     = -1,	// peak hold
	AVERAGE_MODE_NONE          =  0,	// no averaging
	AVERAGE_MODE_RECURSIVE     =  1,	// weighted (recursive) averaging of linear data
	AVERAGE_MODE_TIME_WINDOW   =  2,	// averaging of linear data over a time window
	AVERAGE_MODE_LOG_RECURSIVE =  3	// weighted averaging of log data
};

enum displayError				// SetAnalyzer (int disp, ...)
{
	DISPLAY_OK                 =  0,
	DISPLAY_ERR_NUMBER         = -1,	// the display number is not 0 to dMAX_DISPLAYS - 1 (71)
	DISPLAY_ERR_NOT_CREATED    = -2,	// display not created or destroyed
	DISPLAY_ERR_PARAM          = -7	// a value is outside its range
};

#include "wdsp_platform.h"

extern PORT
void XCreateAnalyzer (	int disp,
						int *success,	// 0 if allocated, <0 if allocation failed
						int m_size,		//maximum fft size to be used
						int m_LO,		// maximum number of LO positions per subspan
						int m_stitch,	//maximum number of subspans to be concatenated
						char *app_data_path
					 );

extern PORT   
void DestroyAnalyzer(int disp);

extern PORT
void Spectrum(int disp, int ss, int LO, dINREAL* pI, dINREAL* pQ);

extern PORT
void Spectrum2(int run, int disp, int ss, int LO, dINREAL* pbuff);

extern PORT
void Spectrum0(int run, int disp, int ss, int LO, double* pbuff);

#endif