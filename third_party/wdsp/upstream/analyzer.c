/*  analyzer.c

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

#include "comm.h"

#define dMAX_RMS_FFTS		1048576

typedef struct _dp
{
	int max_size;											// maximum fft size to be used
	int max_stitch;											// max num of sub-spans to be concatenated
	int num_pixout;											// current number of pixel output ports
	int size;												// size of fft input vector
	int out_size;											// current size of fft output vector
	int window_type;										// type of the window function
	int overlap;											// number of samples re-used per fft
	int flip;												// 0 - low-side LO => DON'T flip; 1 - high-side LO => FLIP
	int clip;												// number bins to clip on EACH end of the sub-span
	double fsclipL;											// intervals to clip off lower end of TOTAL SPAN
	double fsclipH;											// intervals to clip off upper end of TOTAL SPAN
	int fscL;												// fsclipL modulo (out_size - 2 * clip)
	int fscH;												// fsclipH modulo (out_size - 2 * clip)
	int begin_ss;											// number of first sub-span NOT completely clipped off
	int end_ss;												// number of last sub-span NOT completely clipped off
	int ss_bins[dMAX_STITCH];								// eliminate()/Celiminate out bins per sub-span
	int num_pixels;											// number of pixels requested
	int num_stitch;											// number results to stitch per frame
	unsigned long long stitch_flag;							// bit ss set: sub-span ss FFT is done
	double pix_per_bin;										// fractional pixels per fft bin
	double det_offset;										// offset needed in detector
	double bin_per_pix;										// fractional and != 1.0/pix_per_bin
	double scale;											// output amplitude scale factor
	double PiAlpha;											// parameter for Kaiser window function

	int cal_set;											// specifies which set of cal data to use
	double f_min;											// freq at first pixel (for cal)
	double f_max;											// freq at last pixel (for cal)
	int cal_changed;										// flag indicates calibration data changed

	double *window;											// window coefficients
	double *result[dMAX_STITCH];							// buffers of elimination results
	dOUTREAL *pixels[dMAX_PIXOUTS][dNUM_PIXEL_BUFFS];		// pointers pixel output buffers
	double *t_pixels[dMAX_PIXOUTS];							// temporary pixel buffer, non-averaged data
	int w_pix_buff[dMAX_PIXOUTS];							// number of pix buff owned by writer
	int r_pix_buff[dMAX_PIXOUTS];							// number of pix buff owned by reader
	int last_pix_buff[dMAX_PIXOUTS];						// number of last pix buff written
	volatile LONG pb_ready[dMAX_PIXOUTS][dNUM_PIXEL_BUFFS];	// 1=fresh data to read
	int num_average[dMAX_PIXOUTS];							// number of spans to average to make pixels
	int avail_frames[dMAX_PIXOUTS];							// pixel frames available to average
	int av_in_idx[dMAX_PIXOUTS];							// in index in averaging pixel ring
	int av_out_idx[dMAX_PIXOUTS];							// out index in averaging pixel ring
	double *av_sum[dMAX_PIXOUTS];							// pointer to sum buffer for averaging
	double *av_ring[dMAX_PIXOUTS];							// window-averaging frames (mode 2)
	double *rms_sum[dMAX_PIXOUTS];							// RMS:  FFT powers summed since last frame
	int rms_n[dMAX_PIXOUTS];								// how many FFTs (the dispatcher's)
	volatile LONG rms_restart[dMAX_PIXOUTS];				// restart frame after getpixels()
	double *av_buff[dMAX_PIXOUTS][dMAX_AVERAGE];			// pixel frame buffers
	double *pre_av_out;
	int av_mode[dMAX_PIXOUTS];
	double av_backmult[dMAX_PIXOUTS];						// multiplier for weighted average
	double *cd;												// calibration buffer
	int n_freqs[dMAX_CAL_SETS];								// num freqs per calibration set
	double *freqs[dMAX_CAL_SETS];							// vectors of calibration frequencies
	double (*ac3[dMAX_CAL_SETS][dMAX_M]);					// amplitude interpolant coefficients
	double (*ac2[dMAX_CAL_SETS][dMAX_M]);
	double (*ac1[dMAX_CAL_SETS][dMAX_M]);
	double (*ac0[dMAX_CAL_SETS][dMAX_M]);

	fftw_plan plan[dMAX_STITCH];							// fftw plans
	double *fft_in[dMAX_STITCH];							// pointers to fftw real input vectors
	fftw_complex *Cfft_in[dMAX_STITCH];						// fftw input vectors
	fftw_complex *fft_out[dMAX_STITCH];						// fftw output vectors
	volatile LONG end_dispatcher;							// set to one=>end dispatcher thread
	volatile LONG dispatcher;							// 1 if dispatcher is alive & active
	HANDLE hReady;											// input ready, or end the dispatcher
	HANDLE hEnded;											// set by the dispatcher as it ends
	volatile LONG demand;									// 1 for frames on demand
	volatile LONG want;										// 1 => console has asked for a frame, getpixels()
	volatile LONG busy;										// 1 while the dispatcher computes a requested frame
	int rd_busy[dMAX_STITCH];								// 1 while dispatcher reads an FFT span
	int rd_begin[dMAX_STITCH];								// where that span begins
	int have_samples[dMAX_STITCH];							// num unused samples still in a buffer
	int type;												// 0 for REAL, 1 for COMPLEX
	int incr;												// size - overlap
	int buff_size;											// data samples per buffer
	dINREAL* I_samples[dMAX_STITCH];						// pointers to input position, I/Q buffers
	dINREAL* Q_samples[dMAX_STITCH];
	int bsize;												// number samples in I_samples[] and Q_samples[]
	int IQout_index[dMAX_STITCH];							// out index of I_samples[ss] and Q_samples[ss]
	int IQin_index[dMAX_STITCH];							// in index of I_samples[ss] and Q_samples[ss]
	volatile LONG buff_ready[dMAX_STITCH];					// 1=>buff ready to read; 0=>needs filling
	int max_writeahead;										// max samples between input & output positions

	volatile LONG snap[dMAX_STITCH];						// set to 1 for snap of raw spectrum data
	HANDLE hSnapEvent[dMAX_STITCH];							// events, set when a snap is complete
	double *snap_buff[dMAX_STITCH];							// pointers to buffers for the snap
	volatile LONG snap_cancel[dMAX_STITCH];					// 1 if DestroyAnalyzer() cancelled snap
	volatile LONG snap_waiters;								// callers waiting for a snapshot

	CRITICAL_SECTION PB_ControlsSection[dMAX_PIXOUTS];
	CRITICAL_SECTION SetAnalyzerSection;
	CRITICAL_SECTION BufferControlSection[dMAX_STITCH];
	CRITICAL_SECTION ResampleSection;

	int det_type[dMAX_PIXOUTS];								// detector type
	double inv_coherent_gain;
	double inherent_power_gain;
	double inv_enb;
	double norm_oneHz;										// dB's to normalize to one Hz bandwidth
	int sample_rate;										// sample rate for normalization calcs
	int normalize[dMAX_PIXOUTS];

	int dmb_run;
	int dmb_ss;
	double dmb_rate;
	double dmb_fLow;
	double dmb_fHigh;
	double dmb_tau;
	int dmb_frame_rate;
	int dmb_begin0;
	int dmb_end0;
	int dmb_begin1;
	int dmb_end1;
	double dmb_decay;
	double dmb_max_dB;
	CRITICAL_SECTION cs_dmb;

}  dp, *DP;

static DP pdisp[dMAX_DISPLAYS];

static DP display_of (int disp)
{
	return (disp >= 0 && disp < dMAX_DISPLAYS) ? pdisp[disp] : NULL;
}

static CRITICAL_SECTION disp_lock[dMAX_DISPLAYS];
static volatile LONG disp_lock_state;

static void init_disp_locks (void)
{
	int i;
	for (i = 0; i < dMAX_DISPLAYS; i++)
		InitializeCriticalSectionAndSpinCount (&disp_lock[i], 0);
}

static void make_disp_locks (void)
{
	run_once (&disp_lock_state, init_disp_locks);
}

static int lock_display (int disp)
{
	make_disp_locks ();
	if (disp < 0 || disp >= dMAX_DISPLAYS) return 0;
	EnterCriticalSection (&disp_lock[disp]);
	return 1;
}

static void unlock_display (int disp, int held)
{
	if (held) LeaveCriticalSection (&disp_lock[disp]);
}

static void new_window(int disp, int type, int size, double PiAlpha)
{
	DP a = pdisp[disp];
	int i;
	double arg0, arg1, cgsum, igsum;
	arg0 = 2.0 * PI / ((double)size - 1.0);
	switch (type)
	{
	case 0:
		for (i = 0; i < size; i++)
			a->window[i] = 1.0;
		break;
	case 1:
		for (i = 0; i < size; i++)
			a->window[i] = blackman_harris_4 (cos (arg0 * (double)i));
		break;
	case 2:
		for (i = 0; i < size; i++)
			a->window[i] = hann (cos((double)i * arg0));
		break;
	case 3:
		for (i = 0; i < size; i++)
		{
			arg1 = arg0 * (double)i;
			a->window[i] = 0.21557895 - 0.41663158 * cos(arg1) + 0.277263158 * cos(2.0 * arg1) - 0.083578947 * cos(3.0 * arg1) + 0.006947368 * cos (4.0 * arg1);
		}
		break;
	case 4:
		for (i = 0; i < size; i++)
			a->window[i] = hamming (cos((double)i * arg0));
		break;
	case 5:
		{
			const double inv_i0_beta = 1.0 / bessel_i0 (PiAlpha);
			const double n1 = (double)(size - 1);
			for (i = 0; i <= (size - 1) / 2; i++)
			{
				const double x = 2.0 * (double)i / n1 - 1.0;
				a->window[i] = a->window[size - 1 - i] = bessel_i0 (PiAlpha * sqrt (1.0 - x * x)) * inv_i0_beta;
			}
			break;
		}
	case 6:
	default:
		for (i = 0; i < size; ++i)
			a->window[i] = blackman_harris_7 (cos (arg0 * (double)i));
		break;
	}
	cgsum = 0.0;
	igsum = 0.0;
	for (i = 0; i < size; i++)
	{
		cgsum += a->window[i];
		igsum += a->window[i] * a->window[i];
	}
	a->inv_coherent_gain = (double)size / cgsum;
	for (i = 0; i < size; i++)
		a->window[i] *= a->inv_coherent_gain;
	a->inherent_power_gain = igsum / (double)size;
	a->inv_enb = 1.0 / (a->inherent_power_gain * a->inv_coherent_gain * a->inv_coherent_gain);
}

static void eliminate(int disp, int ss)
{
	DP a = pdisp[disp];
	int i, k, begin, end, ilim;

	if (ss == a->begin_ss)
		begin = a->fscL + a->clip;
	else
		begin = a->clip;
	if (ss == a->end_ss)
		end = a->out_size - 1 -a->clip - a->fscH;
	else
		end = a->out_size - 1 - a->clip;

	ilim = a->out_size - 1;

	if (a->flip)
		for (i = ilim - begin, k = 0; i > ilim - end; i--, k++)
			(a->result[ss])[k] = (a->fft_out[ss])[i][0] * (a->fft_out[ss])[i][0] + (a->fft_out[ss])[i][1] * (a->fft_out[ss])[i][1];
	else
		for (i = begin, k = 0; i < end; i++, k++)
			(a->result[ss])[k] = (a->fft_out[ss])[i][0] * (a->fft_out[ss])[i][0] + (a->fft_out[ss])[i][1] * (a->fft_out[ss])[i][1];
	a->ss_bins[ss] = k;
}

static void Celiminate(int disp, int ss)
{
	DP a = pdisp[disp];
	int i, k, begin0, end0, begin1, end1, ilim;

	if (ss == a->begin_ss)
	{
		begin0 = a->out_size / 2 + 1 + a->clip + a->fscL;
		if (begin0 > a->out_size)
			begin1 = begin0 - a->out_size;
		else
			begin1 = 0;
	}
	else
	{
		begin0 = a->out_size / 2 + 1 + a->clip;
		begin1 = 0;
	}
	if (ss == a->end_ss)
	{
		end1 = a->out_size / 2 - a->clip - a->fscH;
		if (end1 < 0)
			end0 = a->out_size + end1;
		else
			end0 = a->out_size;
	}
	else
	{
		end0 = a->out_size;
		end1 = a->out_size / 2 - a->clip;
	}

	ilim = a->out_size - 1;

	if (a->flip)
	{
		for (i = ilim - begin0, k = 0; i > ilim - end0; i--, k++)
			(a->result[ss])[k] = (a->fft_out[ss])[i][0] * (a->fft_out[ss])[i][0] + (a->fft_out[ss])[i][1] * (a->fft_out[ss])[i][1];
		for (i = ilim - begin1; i > ilim - end1; i--, k++)
			(a->result[ss])[k] = (a->fft_out[ss])[i][0] * (a->fft_out[ss])[i][0] + (a->fft_out[ss])[i][1] * (a->fft_out[ss])[i][1];
	}
	else
	{
		for (i = begin0, k = 0; i < end0; i++, k++)
			(a->result[ss])[k] = (a->fft_out[ss])[i][0] * (a->fft_out[ss])[i][0] + (a->fft_out[ss])[i][1] * (a->fft_out[ss])[i][1];
		for (i = begin1; i < end1; i++, k++)
			(a->result[ss])[k] = (a->fft_out[ss])[i][0] * (a->fft_out[ss])[i][0] + (a->fft_out[ss])[i][1] * (a->fft_out[ss])[i][1];
	}
	a->ss_bins[ss] = k;
}

static void detector (	int det_type,
				int m,					// number of bins
				int num_pixels,			// number of output pixels
				double pix_per_bin,		// pixels per bin
				double bin_per_pix,		// bins per pixel
				double* bins,			// input buffer
				double* pixels,			// output buffer
				double inv_enb,			// inverse equivalent noise bandwidth
				double fsclipL,
				double fsclipH,
				double det_offset
				)
{
	int i, imin, ilim;
	int pix_count = 0;
	int rose, fell, prev_hidden, next_pix_count, bcount, last_pix_count;
	double prev_maxi, mini, maxi, psum;
	if (pix_per_bin <= 1.0)
	{
		if (fsclipL == floor(fsclipL)) imin = 0;
		else  imin = 1;
		if (fsclipH == floor(fsclipH)) ilim = m;
		else  ilim = m - 1;
		switch (det_type)
		{

		case 0:
			for (i = 0; i < num_pixels; i++)
				pixels[i]   = - 1.0e300;

			for (i = imin; i < ilim; i++)
			{
				pix_count = (int)(det_offset + (double)i * pix_per_bin + 1.0e-06);
				if (pix_count >= num_pixels) pix_count = num_pixels - 1;
				if (bins[i] > pixels[pix_count])
					pixels[pix_count] = bins[i];
			}
			break;

		case 1:
			rose         = 0;
			fell         = 0;
			mini         = + 1.0e300;
			maxi         = - 1.0e300;
			prev_maxi    = - 1.0e300;
			prev_hidden  = 0;

			for (i = imin; i < ilim; i++)
			{
				pix_count = (int)(det_offset + (double)i * pix_per_bin + 1.0e-06);
				if (pix_count >= num_pixels) pix_count = num_pixels - 1;
				next_pix_count = (int)(det_offset + (double)(i + 1) * pix_per_bin + 1.0e-06);
				if (next_pix_count >= num_pixels) next_pix_count = num_pixels - 1;
				if (bins[i] <   mini)     mini = bins[i];
				if (bins[i] >   maxi)     maxi = bins[i];
				if (next_pix_count == pix_count && i < ilim - 1)
				{
					if (bins[i + 1] > bins[i]) rose    = 1;
					if (bins[i + 1] < bins[i]) fell    = 1;
				}
				else
				{
					if (rose && fell)
						if (pix_count & 1)
							pixels[pix_count] = max (prev_maxi, maxi);
						else
							pixels[pix_count] = mini;
					else if ((pix_count & 1) && prev_hidden)
						pixels[pix_count] = max (prev_maxi, maxi);
					else
						pixels[pix_count] = maxi;
					prev_hidden = rose && fell && !(pix_count & 1);
					rose = 0;
					fell = 0;
					prev_maxi = maxi;
					mini = + 1.0e300;
					maxi = - 1.0e300;
				}
			}
			break;

		case 2:
			psum = 0.0;
			bcount = 0;
			for (i = imin; i < ilim; i++)
			{
				last_pix_count = pix_count;
				pix_count = (int)(det_offset + (double)i * pix_per_bin + 1.0e-06);
				if (pix_count >= num_pixels) pix_count = num_pixels - 1;
				if (pix_count == last_pix_count)
				{
					psum += bins[i];
					bcount++;
				}
				else
				{
					pixels[last_pix_count] = psum / (double)bcount * inv_enb;
					psum = bins[i];
					bcount = 1;
				}
				if (i == ilim - 1)
				{
					pixels[pix_count] = psum / (double)bcount * inv_enb;
				}
			}
			break;

		case 3:
			bcount = 0;
			for (i = imin; i < ilim; i++)
			{
				last_pix_count = pix_count;
				pix_count = (int)(det_offset + (double)i * pix_per_bin + 1.0e-06);
				if (pix_count >= num_pixels) pix_count = num_pixels - 1;
				if (pix_count == last_pix_count)
				{
					bcount++;
				}
				else
				{
					pixels[last_pix_count] = bins[i - bcount / 2 - 1] * inv_enb;
					bcount = 1;
				}
				if (i == ilim - 1)
				{
					pixels[pix_count] = bins[i - bcount / 2] * inv_enb;
				}
			}
			break;

		case 4:
			psum = 0.0;
			bcount = 0;
			for (i = imin; i < ilim; i++)
			{
				last_pix_count = pix_count;
				pix_count = (int)(det_offset + (double)i * pix_per_bin + 1.0e-06);
				if (pix_count >= num_pixels) pix_count = num_pixels - 1;
				if (pix_count == last_pix_count)
				{
					psum += bins[i];
					bcount++;
				}
				else
				{
					pixels[last_pix_count] = psum / (double)bcount * inv_enb;
					psum = bins[i];
					bcount = 1;
				}
				if (i == ilim - 1)
				{
					pixels[pix_count] = psum / (double)bcount * inv_enb;
				}
			}
			break;
		}
	}
	else
	{
		double frac;
		double pix_pos = fsclipL - floor(fsclipL);
		int ampl_comp = (det_type == 2) || (det_type == 3) || (det_type == 4);
		for (i = 1; i < m; i++)
		{
			while (pix_pos < ((double)i + 1.0e-06) && pix_count < num_pixels)
			{
				frac = pix_pos - (double)(i - 1);
				pixels[pix_count]   = bins[i - 1] * (1.0 - frac) + bins[i] * frac;
				if (ampl_comp) pixels[pix_count] *= inv_enb;
				pix_count++;
				pix_pos += bin_per_pix;
			}
		}
	}
	
}

static void avenger (  int av_mode,
				int num_pixels,				// number of pixels
				int* avail_frames,			// number of available frames for window averaging
				int num_average,			// number of frames to average within a window
				int* av_in_idx,				// in index for av_buff
				int* av_out_idx,			// out index for av_buff
				double av_backmult,			// multiplier for recursive averaging
				double scale,				// scale factor
				double* t_pixels,			// input buffer
				double* av_sum,				// history buffer for averaging
				double** av_buff,			// frame buffer for window averaging
				double* cd,					// correction factor buffer
				int norm,					// if TRUE, normalize to one Hz bandwidth
				double norm_oneHz,			// normalization factor to add
				dOUTREAL* pixels			// output buffer
	)
{
	int i;
	double factor;
	switch (av_mode)
	{
	case -1:
		{
			for (i = 0; i < num_pixels; i++)
			{
				if (t_pixels[i] > av_sum[i])
					av_sum[i] = t_pixels[i];
				pixels[i] = (dOUTREAL)(10.0 * mlog10(scale * cd[i] * av_sum[i] + 1.0e-60));
			}
			break;
		}
	case 0:
	default:
		{
			for (i = 0; i < num_pixels; i++)
				pixels[i] = (dOUTREAL)(10.0 * mlog10(scale * cd[i] * t_pixels[i] + 1.0e-60));
			break;
		}
	case 1:
		{
			double onem_avb = 1.0 - av_backmult;
			for (i = 0; i < num_pixels; i++)
			{
				av_sum[i] = av_backmult * av_sum[i] + onem_avb * t_pixels[i];
				pixels[i] = (dOUTREAL)(10.0 * mlog10(scale * cd[i] * av_sum[i] + 1.0e-60));
			}
			break;
		}
	case 2:
		{
			if (*avail_frames < num_average)
			{
				factor = scale / (double)++(*avail_frames);
				for (i = 0; i < num_pixels; i++)
				{
					av_sum[i] += t_pixels[i];
					av_buff[*av_in_idx][i] = t_pixels[i];
					pixels[i] = (dOUTREAL)(10.0 * mlog10(cd[i] * av_sum[i] * factor + 1.0e-60));
				}
			}
			else
			{
				factor = scale / (double)(*avail_frames);
				for (i = 0; i < num_pixels; i++)
				{
					av_sum[i] += t_pixels[i] - (av_buff[*av_out_idx])[i];
					av_buff[*av_in_idx][i] = t_pixels[i];
					pixels[i] = (dOUTREAL)(10.0 * mlog10(cd[i] * av_sum[i] * factor + 1.0e-60));
				}
				if (++(*av_out_idx) == dMAX_AVERAGE)
						*av_out_idx = 0;
			}
			if (++(*av_in_idx) == dMAX_AVERAGE)
				*av_in_idx = 0;
			break;
		}
	case 3:
		{
			double onem_avb = 1.0 - av_backmult;
			for (i = 0; i < num_pixels; i++)
			{
				av_sum[i] = av_backmult * av_sum[i] + onem_avb * (10.0 * mlog10(scale * cd[i] * t_pixels[i] + 1e-60));
				pixels[i] = (dOUTREAL)av_sum[i];
			}
			break;
		}
	}
	if (norm)
		for (i = 0; i < num_pixels; i++)
			pixels[i] += (dOUTREAL)norm_oneHz;
}

static void stitch(int disp)
{
	DP a = pdisp[disp];
	int i, j, k, n, m;
	double* ptr;

	m = 0;
	ptr = a->pre_av_out;
	for (n = a->begin_ss; n <= a->end_ss; n++)
	{
		memcpy(ptr, a->result[n], a->ss_bins[n] * sizeof(double));
		ptr += a->ss_bins[n];
		m += a->ss_bins[n];
	}
	for (i = 0; i < a->num_pixout; i++)
	{
		EnterCriticalSection(&a->ResampleSection);
		j = i - 1;
		k = i;
		while (j >= 0 && a->det_type[i] != 4)
		{
			if (a->det_type[i] == a->det_type[j])
				k = j;
			j--;
		}
		if (k == i)
			detector (a->det_type[i], m, a->num_pixels, a->pix_per_bin, a->bin_per_pix, a->pre_av_out, 
				a->t_pixels[i], a->inv_enb, a->fsclipL, a->fsclipH, a->det_offset);
		else
			memcpy (a->t_pixels[i], a->t_pixels[k], a->num_pixels * sizeof (double));
		if (a->det_type[i] == 4)
		{
			int q;
			double inv;
			if (InterlockedBitTestAndReset(&(a->rms_restart[i]), 0) || a->rms_n[i] >= dMAX_RMS_FFTS)
				a->rms_n[i] = 0;
			if (a->rms_n[i] == 0)
				memcpy (a->rms_sum[i], a->t_pixels[i], a->num_pixels * sizeof (double));
			else
				for (q = 0; q < a->num_pixels; q++)
					a->rms_sum[i][q] += a->t_pixels[i][q];
			inv = 1.0 / (double)(++a->rms_n[i]);
			for (q = 0; q < a->num_pixels; q++)
				a->t_pixels[i][q] = a->rms_sum[i][q] * inv;
		}
		avenger (a->av_mode[i], a->num_pixels, &a->avail_frames[i], a->num_average[i], &a->av_in_idx[i], &a->av_out_idx[i],
			a->av_backmult[i], a->scale, a->t_pixels[i], a->av_sum[i], a->av_buff[i], a->cd, a->normalize[i], a->norm_oneHz,
			a->pixels[i][a->w_pix_buff[i]]);
		LeaveCriticalSection(&a->ResampleSection);

		EnterCriticalSection(&a->PB_ControlsSection[i]);
			a->last_pix_buff[i] = a->w_pix_buff[i];	
			while ((a->w_pix_buff[i] = (a->w_pix_buff[i] + 1) % dNUM_PIXEL_BUFFS) == a->r_pix_buff[i]);
		LeaveCriticalSection(&a->PB_ControlsSection[i]);
		InterlockedBitTestAndSet(&(a->pb_ready[i][a->last_pix_buff[i]]), 0);
	}
}

static void release_span (DP a, int ss)
{
	EnterCriticalSection(&(a->BufferControlSection[ss]));
	a->rd_busy[ss] = 0;
	LeaveCriticalSection(&(a->BufferControlSection[ss]));
}

static int ring_overlap (int b1, int n1, int b2, int n2, int ring)
{
	int d12 = b2 - b1, d21 = b1 - b2;
	if (d12 < 0) d12 += ring;
	if (d21 < 0) d21 += ring;
	return d12 < n1 || d21 < n2;
}

static void spectra (int disp, int ss, int idx)
{
	int i;
	DP a = pdisp[disp];

	if ((ss >= a->begin_ss) && (ss <= a->end_ss))
		for (i = 0; i < a->size; i++)
		{
			(a->fft_in[ss])[i] = a->window[i] * (double)((a->I_samples[ss])[idx]);
			if (++idx >= a->bsize)
				idx -= a->bsize;
		}
	release_span (a, ss);
	if ((ss >= a->begin_ss) && (ss <= a->end_ss))
		fftw_execute (a->plan[ss]);

	if (InterlockedBitTestAndReset(&(a->snap[ss]), 0))
	{
		memcpy (a->snap_buff[ss], a->fft_out[ss], a->out_size * sizeof (fftw_complex));
		SetEvent(a->hSnapEvent[ss]);
	}

	if ((ss >= a->begin_ss) && (ss <= a->end_ss))
		eliminate(disp, ss);
}

static void Init_DetectMaxBin(int disp)
{
	DP a = pdisp[disp];
	InitializeCriticalSectionAndSpinCount(&a->cs_dmb, 2500);
	a->dmb_run = 0;
	a->dmb_ss = 0;
	a->dmb_rate = 48000.0;
	a->dmb_fLow = 0.0;
	a->dmb_fHigh = 0.0;
	a->dmb_begin0 = 0;
	a->dmb_end0 = -1;
	a->dmb_begin1 = 0;
	a->dmb_end1 = -1;
	a->dmb_max_dB = -400.0;
}

static void Destroy_DetectMaxBin(int disp)
{
	DP a = pdisp[disp];
	DeleteCriticalSection(&a->cs_dmb);
}

static void calc_dmb(int disp, int size)
{
	DP a = pdisp[disp];
	double bin_spacing, min_freq, max_freq;
	bin_spacing = a->dmb_rate / size;
	min_freq = -a->dmb_rate * (double)((size / 2 - 1)) / (double)size;
	max_freq = -min_freq;
	if (a->dmb_fLow < min_freq) a->dmb_fLow = min_freq;
	if (a->dmb_fLow > max_freq) a->dmb_fLow = max_freq;
	if (a->dmb_fHigh < min_freq) a->dmb_fHigh = min_freq;
	if (a->dmb_fHigh > max_freq) a->dmb_fHigh = max_freq;

	if (a->dmb_fLow < 0.0 && a->dmb_fHigh < 0.0)
	{
		a->dmb_begin0 = size - (int)ceil(-a->dmb_fLow / bin_spacing);
		a->dmb_end0 = size - (int)ceil(-a->dmb_fHigh / bin_spacing);
		a->dmb_begin1 = 0;
		a->dmb_end1 = -1;
	}
	else if (a->dmb_fLow >= 0.0 && a->dmb_fHigh >= 0.0)
	{
		a->dmb_begin0 = (int)round(a->dmb_fLow / bin_spacing);
		a->dmb_end0 = (int)round(a->dmb_fHigh / bin_spacing);
		a->dmb_begin1 = 0;
		a->dmb_end1 = -1;
	}
	else
	{
		a->dmb_begin0 = size - (int)ceil(-a->dmb_fLow / bin_spacing);
		a->dmb_end0 = size - 1;
		a->dmb_begin1 = 0;
		a->dmb_end1 = (int)round(a->dmb_fHigh / bin_spacing);
	}
	a->dmb_decay = exp(-1.0 / (a->dmb_tau * (double)a->dmb_frame_rate));
	a->dmb_max_dB = -400.0;
}


static void an_SetupDetectMaxBin(int run, int disp, int ss, int LO, double rate, 
	double fLow, double fHigh, double tau, int frame_rate)
{
	DP a = display_of (disp);
	if (a == NULL || ss < 0 || ss >= a->max_stitch || LO != 0
		|| !is_finite (rate) || !is_finite (fLow) || !is_finite (fHigh) || !is_finite (tau)) return;
	
	EnterCriticalSection(&a->cs_dmb);
	a->dmb_run = run;
	a->dmb_ss = ss;
	a->dmb_rate = rate;
	a->dmb_fLow = fLow;
	a->dmb_fHigh = fHigh;
	a->dmb_tau = tau;
	a->dmb_frame_rate = frame_rate;

	calc_dmb(disp, a->size);
	LeaveCriticalSection(&a->cs_dmb);
}

PORT
void SetupDetectMaxBin(int run, int disp, int ss, int LO, double rate, 
	double fLow, double fHigh, double tau, int frame_rate)
{
	int held = lock_display (disp);
	an_SetupDetectMaxBin (run, disp, ss, LO, rate, fLow, fHigh, tau, frame_rate);
	unlock_display (disp, held);
}

static void DetectMaxBin(int disp, int ss)
{
	DP a = pdisp[disp];
	int i;
	double mag, dmb_max;
	double dmb_max_dB;
	EnterCriticalSection(&a->cs_dmb);
	if (a->dmb_run && ss == a->dmb_ss)
	{
		fftw_complex* fft_out = a->fft_out[ss];
		dmb_max = 1.0e-60;
		for (i = a->dmb_begin0; i <= a->dmb_end0; i++)
		{
			mag = fft_out[i][0] * fft_out[i][0] + fft_out[i][1] * fft_out[i][1];
			if (mag > dmb_max) dmb_max = mag;
		}
		for (i = a->dmb_begin1; i <= a->dmb_end1; i++)
		{
			mag = fft_out[i][0] * fft_out[i][0] + fft_out[i][1] * fft_out[i][1];
			if (mag > dmb_max) dmb_max = mag;
		}

		a->dmb_max_dB -= fabs((1.0 - a->dmb_decay) * a->dmb_max_dB);
		dmb_max_dB = 10.0 * mlog10(a->scale * dmb_max);
		if (dmb_max_dB > a->dmb_max_dB) a->dmb_max_dB = dmb_max_dB;
	}
	LeaveCriticalSection(&a->cs_dmb);
}

static double an_GetDetectMaxBin(int disp)
{
	DP a = display_of (disp);
	double dmb_max_dB;
	if (a == NULL) return -400.0;
	EnterCriticalSection(&a->cs_dmb);
	dmb_max_dB = a->dmb_max_dB;
	LeaveCriticalSection(&a->cs_dmb);
	return dmb_max_dB;
}

PORT
double GetDetectMaxBin(int disp)
{
	double dmb_max_dB;
	int held = lock_display (disp);
	dmb_max_dB = an_GetDetectMaxBin (disp);
	unlock_display (disp, held);
	return dmb_max_dB;
}

static void Cspectra (int disp, int ss, int idx)
{
	int i;
	DP a = pdisp[disp];
	int trans_size = a->size * sizeof(double);

	if ((ss >= a->begin_ss) && (ss <= a->end_ss))
		for (i = 0; i < a->size; i++)
		{
			(a->Cfft_in[ss])[i][0] = a->window[i] * (double)((a->I_samples[ss])[idx]);
			(a->Cfft_in[ss])[i][1] = a->window[i] * (double)((a->Q_samples[ss])[idx]);
			if (++idx >= a->bsize)
				idx -= a->bsize;
		}
	release_span (a, ss);
	if ((ss >= a->begin_ss) && (ss <= a->end_ss))
	{
		fftw_execute (a->plan[ss]);

		DetectMaxBin(disp, ss);

	}

	if (InterlockedBitTestAndReset(&(a->snap[ss]), 0))
	{
		memcpy((char *)(a->snap_buff[ss]), (char *)(a->fft_out[ss]) + trans_size, trans_size);
		memcpy((char *)(a->snap_buff[ss]) + trans_size, (char *)(a->fft_out[ss]), trans_size);
		SetEvent(a->hSnapEvent[ss]);
	}

	if ((ss >= a->begin_ss) && (ss <= a->end_ss))
		Celiminate(disp, ss);
}

static void interpolate(int disp, int set, double fmin, double fmax, int num_pixels)
{
	DP a = pdisp[disp];
	int i; 
	double f;
	int n = a->n_freqs[set];
	int k;
	int kmin = 0;
	int kmax = n - 1;
	int kdelta;
	double dx;
	double mag;

	if (n < 3)
	{
		for (i = 0; i < num_pixels; i++)
			a->cd[i] = 1.0;
		return;
	}

	for (i = 0; i < num_pixels; i++)
    {
		f = fmin + (double)i * (fmax - fmin) / (double)(num_pixels - 1);
		
		if (f < (a->freqs[set])[0])
            k = 0;
        else if (f > (a->freqs[set])[n - 1])
            k = n - 2;
        else
		{
			kdelta = 1;

			while (f < (a->freqs[set])[kmin])
			{
				kmin = max(0, kmin - kdelta);
				kdelta += kdelta;
			}
			while (f > (a->freqs[set])[kmax])
			{
				kmax = min(n - 1, kmax + kdelta);
				kdelta += kdelta;
			}
			k = (kmin + kmax) / 2;
			while ((kmax - kmin) > 1)
			{
				k = (kmin + kmax) / 2;
				if (f > (a->freqs[set])[k])
					kmin = k;
				else
					kmax = k--;
			}
		}

        dx = f - (a->freqs[set])[k];

        mag = (((a->ac3[set][0])[k] * dx + (a->ac2[set][0])[k]) * dx + (a->ac1[set][0])[k]) * dx + (a->ac0[set][0])[k];
		a->cd[i] = mag * mag;
	}
	return;
}

static int build_interpolants(int disp, int set, int n, int m, double *x, double (*y)[dMAX_M])
{
	DP a = pdisp[disp];
	double dx[dMAX_N];
	double idx[dMAX_N];
	double dmain[dMAX_N];
	double dsub[dMAX_N];
	double dsup[dMAX_N];
	double d[dMAX_N][dMAX_M];
	double S[dMAX_N][dMAX_M];
	double b[dMAX_N];
	double v[dMAX_N][dMAX_M];
	double tmp;
	int i, j;
	if (n < 3) return -1;
    for (i = 0; i < n - 1; i++)
    {
        dx[i] = x[i + 1] - x[i];

        if (dx[i] < 1e-30)
            return -1;
        idx[i] = 1.0 / dx[i];
    }

    for (i = 1; i <= n - 2; i++)
    {
        if (i == 1)
        {
            dsub[i] = 0.0;
            dmain[i] = 3.0 * dx[i - 1] + 2.0 * dx[i];
            dsup[i] = dx[i];
        }
        else if (i == (n - 2))
        {
            dsub[i] = dx[i - 1];
            dmain[i] = 2.0 * dx[i - 1] + 3.0 * dx[i];
            dsup[i] = 0.0;
        }
        else
        {
            dsub[i] = dx[i - 1];
            dmain[i] = 2.0 * (dx[i - 1] + dx[i]);
            dsup[i] = dx[i];
        }
		for (j = 0; j < m; j++)
            d[i][j] = 6.0 * ((y[i + 1][j] - y[i][j]) * idx[i] - (y[i][j] - y[i - 1][j]) * idx[i - 1]);
    }

    b[1] = dmain[1];
    for (j = 0; j < m; j++)
        v[1][j] = d[1][j];

    for (i = 2; i <= n - 2; i++)
    {
        tmp = dsub[i] / b[i - 1];
        b[i] = dmain[i] - tmp * dsup[i - 1];
        for (j = 0; j < m; j++)
            v[i][j] = d[i][j] - tmp * v[i - 1][j];
    }

    for (j = 0; j < m; j++)
        S[n - 2][j] = v[n - 2][j] / b[n - 2];

    for (i = n - 3; i >= 1; i--)
        for (j = 0; j < m; j++)
            S[i][j] = (v[i][j] - dsup[i] * S[i + 1][j]) / b[i];

    for (j = 0; j < m; j++)
    {
        S[0][j] = S[1][j];
        S[n - 1][j] = S[n - 2][j];
    }

    for (i = 0; i < n - 1; i++)
        for (j = 0; j < m; j++)
        {
            (a->ac3[set][j])[i] = (S[i + 1][j] - S[i][j]) / (6.0 * dx[i]);
            (a->ac2[set][j])[i] = 0.5 * S[i][j];
            (a->ac1[set][j])[i] = (y[i + 1][j] - y[i][j]) * idx[i] - (2.0 * dx[i] * S[i][j] + dx[i] * S[i + 1][j]) / 6.0;
            (a->ac0[set][j])[i] = y[i][j];
        }
    return 0;
}

static void __cdecl sendbuf(void *arg)
{
	const int disp = (int)(uintptr_t)arg;
	DP a = pdisp[disp];
	int ss, idx, found;
	wdsp_set_thread_name ("Wdisp", disp);
	flush_to_zero_on ();
	while (!_InterlockedAnd (&a->end_dispatcher, 1))
	{
		found = 0;
		for (ss = 0; ss < a->num_stitch && !_InterlockedAnd (&a->end_dispatcher, 1); ss++)
		{
			if (!(a->stitch_flag & ((uint64_t)1 << ss)) && _InterlockedAnd(&(a->buff_ready[ss]), 1))
			{
				const int demand = (int)_InterlockedAnd(&a->demand, 1);
				if (demand && a->stitch_flag == 0 && !_InterlockedAnd(&a->want, 1))
					continue;
				EnterCriticalSection(&(a->BufferControlSection[ss]));
				if (a->have_samples[ss] < a->size)
				{
					LeaveCriticalSection(&(a->BufferControlSection[ss]));
					continue;
				}
				if (demand && a->stitch_flag == 0)
				{
					InterlockedBitTestAndSet(&a->busy, 0);
					InterlockedBitTestAndReset(&a->want, 0);
				}
				if (demand)
				{
					if ((idx = a->IQin_index[ss] - a->size) < 0)
						idx += a->bsize;
				}
				else
				{
					idx = a->IQout_index[ss];
					if((a->IQout_index[ss] += a->incr) >= a->bsize)
						a->IQout_index[ss] -= a->bsize;
					if ((a->have_samples[ss] -= a->incr) < a->size)
						InterlockedBitTestAndReset(&(a->buff_ready[ss]), 0);
				}
				a->rd_busy[ss] = 1;
				a->rd_begin[ss] = idx;
				LeaveCriticalSection(&(a->BufferControlSection[ss]));

				if (a->type == 0)
					spectra (disp, ss, idx);
				else
					Cspectra (disp, ss, idx);
				a->stitch_flag |= ((uint64_t)1) << ss;
				if (a->stitch_flag == ((((uint64_t)1) << a->num_stitch) - 1))
				{
					stitch(disp);
					a->stitch_flag = 0;
					InterlockedBitTestAndReset(&a->busy, 0);
				}
				found = 1;
			}
		}
		if (!found)
			WaitForSingleObject (a->hReady, INFINITE);
	}
	SetEvent (a->hEnded);
	InterlockedBitTestAndReset(&a->dispatcher, 0);
	_endthread();
}

static void CalcBandwidthNormalization (DP a)
{
	double bin_width;
	if (a->sample_rate <= 0 || a->size <= 0)
	{
		a->norm_oneHz = 0.0;
		return;
	}
	bin_width = (double)a->sample_rate / (double)a->size;
	a->norm_oneHz = 10.0 * mlog10 (1.0 / bin_width);
}

static void stop_display (DP a)
{
	InterlockedBitTestAndSet (&a->end_dispatcher, 0);
	SetEvent (a->hReady);
	while (InterlockedAnd(&a->dispatcher, 1))
		WaitForSingleObject (a->hEnded, 1);
}

static void restart_display (DP a)
{
	InterlockedBitTestAndReset (&a->end_dispatcher, 0);
}

static void restart_pixout (DP a, int p)
{
	int k;
	const double start = (a->av_mode[p] == 1) ? 1.0e-12
					   : (a->av_mode[p] == 3) ? -160.0
					   : 0.0;
	memset (a->t_pixels[p], 0, dMAX_PIXELS * sizeof (double));
	if (a->av_ring[p])
		memset (a->av_ring[p], 0, (size_t)dMAX_AVERAGE * dMAX_PIXELS * sizeof (double));
	for (k = 0; k < dMAX_PIXELS; k++)
		a->av_sum[p][k] = start;
	a->avail_frames[p] = a->av_in_idx[p] = a->av_out_idx[p] = 0;
	a->rms_n[p] = 0;
	EnterCriticalSection (&a->PB_ControlsSection[p]);
	a->w_pix_buff[p] = a->r_pix_buff[p] = a->last_pix_buff[p] = 0;
	for (k = 0; k < dNUM_PIXEL_BUFFS; k++)
		a->pb_ready[p][k] = 0;
	LeaveCriticalSection (&a->PB_ControlsSection[p]);
}

static void restart_input (DP a)
{
	int s;
	a->stitch_flag = 0;
	for (s = 0; s < dMAX_STITCH; s++)
	{
		EnterCriticalSection (&a->BufferControlSection[s]);
		a->buff_ready[s] = 0;
		a->have_samples[s] = a->IQin_index[s] = a->IQout_index[s] = 0;
		a->rd_busy[s] = 0;
		LeaveCriticalSection (&a->BufferControlSection[s]);
	}
	InterlockedExchange (&a->busy, 0);
	InterlockedExchange (&a->want, 1);
}

static void an_ResetPixelBuffers (int disp)
{
	DP a;
	int p;
	if ((a = display_of (disp)) == NULL) return;
	EnterCriticalSection (&a->SetAnalyzerSection);
	stop_display (a);
	EnterCriticalSection (&a->ResampleSection);
	for (p = 0; p < dMAX_PIXOUTS; p++)
		restart_pixout (a, p);
	memset (a->pre_av_out, 0, (size_t)a->max_size * a->max_stitch * sizeof (double));
	LeaveCriticalSection (&a->ResampleSection);
	restart_input (a);
	restart_display (a);
	LeaveCriticalSection (&a->SetAnalyzerSection);
}

PORT
void ResetPixelBuffers (int disp)
{
	int held = lock_display (disp);
	an_ResetPixelBuffers (disp);
	unlock_display (disp, held);
}

enum { INPUT_I_Q, INPUT_QI, INPUT_QI_DOUBLE, INPUT_WRITTEN };

static void put_input (DP a, int disp, int ss, int form, const void *p1, const void *p2)
{
	int i, ready = 0;
	dINREAL *Ipointer;
	dINREAL *Qpointer;
	EnterCriticalSection(&a->SetAnalyzerSection);
	EnterCriticalSection(&(a->BufferControlSection[ss]));
	if (a->rd_busy[ss] && ring_overlap (a->IQin_index[ss], a->buff_size, a->rd_begin[ss], a->size, a->bsize))
	{
		a->have_samples[ss] = 0;
		a->IQout_index[ss] = a->IQin_index[ss];
		InterlockedBitTestAndReset(&(a->buff_ready[ss]), 0);
		LeaveCriticalSection(&(a->BufferControlSection[ss]));
		LeaveCriticalSection(&a->SetAnalyzerSection);
		return;
	}
	Ipointer = &((a->I_samples[ss])[a->IQin_index[ss]]);
	Qpointer = &((a->Q_samples[ss])[a->IQin_index[ss]]);
	switch (form)
	{
	case INPUT_I_Q:
		memcpy(Ipointer, p1, a->buff_size * sizeof(dINREAL));
		memcpy(Qpointer, p2, a->buff_size * sizeof(dINREAL));
		break;
	case INPUT_QI:
		for (i = 0; i < a->buff_size; i++)
		{
			Ipointer[i] = ((const dINREAL *)p1)[2 * i + 1];
			Qpointer[i] = ((const dINREAL *)p1)[2 * i + 0];
		}
		break;
	case INPUT_QI_DOUBLE:
		for (i = 0; i < a->buff_size; i++)
		{
			Ipointer[i] = (dINREAL)((const double *)p1)[2 * i + 1];
			Qpointer[i] = (dINREAL)((const double *)p1)[2 * i + 0];
		}
		break;
	default:
		break;
	}

	if (a->have_samples[ss] > a->max_writeahead)
	{
		if ((a->IQout_index[ss] += a->have_samples[ss] - a->max_writeahead) >= a->bsize)
				a->IQout_index[ss] -= a->bsize;
		a->have_samples[ss] = a->max_writeahead;
	}
	if ((a->have_samples[ss] += a->buff_size) >= a->size)
	{
		InterlockedBitTestAndSet(&(a->buff_ready[ss]), 0);
		ready = 1;
	}
	if((a->IQin_index[ss] += a->buff_size) >= a->bsize)
		a->IQin_index[ss] = 0;
	LeaveCriticalSection(&(a->BufferControlSection[ss]));

	if (!InterlockedAnd(&a->dispatcher, 1))
	{
		InterlockedBitTestAndSet(&a->dispatcher, 0);
		if (_beginthread(sendbuf, 0, (void *)(uintptr_t)disp) == (uintptr_t)-1)
			InterlockedBitTestAndReset(&a->dispatcher, 0);
	}
	if (ready && (!_InterlockedAnd(&a->demand, 1) || _InterlockedAnd(&a->want, 1) || _InterlockedAnd(&a->busy, 1)))
		SetEvent (a->hReady);
	LeaveCriticalSection(&a->SetAnalyzerSection);
}

static int an_SetAnalyzer (	int disp,
					int n_pixout,		// pixel output identifier
					int n_fft,			// num of LO freqs = num of ffts for elimination
					int typ,			// 0 for real (I only); 1 for complex (I & Q)
					int *flp,			// one elt for each LO frequency, 1 if high-side, 0 low-side
					int sz,				// size of the fft, i.e., number of input samples
					int bf_sz,			// number of samples for each OpenBuffer()/CloseBuffer()
					int win_type,		// integer specifying which window function to use
					double pi,			// PiAlpha parameter for Kaiser window
					int ovrlp,			// number of samples each fft re-uses from the previous
					int clp,			// fft output bins to clip from EACH side of each sub-span
					double fscLin,		// number of bins to clip from low end of entire span
					double fscHin,		// number of bins to clip from high end of entire span
					int n_pix,			// n pixel values to return. may be <= or > number of bins
					int n_stch,			// number of sub-spans to concatenate
					int calset,			// identifier of which set of calibration data to use
					double fmin,		// frequency at first pixel value
					double fmax,		// frequency at last pixel value
					int max_w			// most input samples kept ahead of the FFTs
				 )
{
	DP a;
	int i, osz;

	if (disp < 0 || disp >= dMAX_DISPLAYS) return DISPLAY_ERR_NUMBER;
	if ((a = pdisp[disp]) == NULL) return DISPLAY_ERR_NOT_CREATED;
	osz = (typ == 0) ? sz / 2 + 1 : sz;
	if (n_pixout < 1 || n_pixout > dMAX_PIXOUTS
		|| n_fft != 1 || flp == NULL
		|| (typ != 0 && typ != 1)
		|| !is_pow2 (sz) || sz < 16 || sz > a->max_size
		|| bf_sz < 1 || bf_sz > a->bsize || a->bsize % bf_sz != 0
		|| !is_finite (pi) || pi < 0.0 || pi > 100.0
		|| ovrlp < 0 || ovrlp >= sz
		|| clp < 0 || osz - 1 - 2 * clp < 2
		|| n_stch < 1 || n_stch > a->max_stitch
		|| !is_finite (fscLin) || !is_finite (fscHin) || fscLin < 0.0 || fscHin < 0.0
		|| fscLin + fscHin >= (double)(n_stch * (osz - 1 - 2 * clp)) - 1.0
		|| n_pix < 2 || n_pix > dMAX_PIXELS
		|| calset < 0 || calset >= dMAX_CAL_SETS
		|| !is_finite (fmin) || !is_finite (fmax))
		return DISPLAY_ERR_PARAM;

	EnterCriticalSection(&a->SetAnalyzerSection);
	stop_display (a);
	a->num_pixout = n_pixout;
	a->buff_size = bf_sz;
	a->flip = *flp;
	a->overlap = ovrlp;
	a->clip = clp;
	a->fsclipL = fscLin;
	a->fsclipH = fscHin;
	a->num_stitch = n_stch;

	if (sz != a->size || typ != a->type)
	{
		for (i = 0; i < a->max_stitch; i++)
		{
			if (a->plan[i])		wdsp_destroy_plan (a->plan[i]);
			if (typ == 0)
				a->plan[i] = wdsp_plan_dft_r2c_1d (sz, a->fft_in[i], a->fft_out[i], FFTW_PATIENT);
			else
				a->plan[i] = wdsp_plan_dft_1d (sz, a->Cfft_in[i], a->fft_out[i], FFTW_FORWARD, FFTW_PATIENT);
		}
	}
	a->type = typ;

	if (sz != a->size)
	{
		EnterCriticalSection(&a->cs_dmb);
		calc_dmb(disp, sz);
		LeaveCriticalSection(&a->cs_dmb);
	}

	if ((sz != a->size) || (win_type != a->window_type) || (pi != a->PiAlpha))
		new_window(disp, win_type, sz, pi);

	a->size = sz;
	a->window_type = win_type;
	a->PiAlpha = pi;

	{
		const int hi = a->bsize - bf_sz;
		const int lo = (sz < hi) ? sz : hi;
		a->max_writeahead = (max_w < lo) ? lo : ((max_w > hi) ? hi : max_w);
	}
	CalcBandwidthNormalization (a);
	if (((fmin != a->f_min) || (fmax != a->f_max)) && ((fmin == 0.0) && (fmax == 0.0)))
		for (i = 0; i < dMAX_PIXELS; i++)
			a->cd[i] = 1.0;

	if (((fmax != 0.0) || (fmin != 0.0)) && ((n_pix != a->num_pixels) || (fmin != a->f_min) || (fmax != a->f_max) || (calset != a->cal_set) || a->cal_changed))
		interpolate(disp, calset, fmin, fmax, n_pix);

	a->incr = a->size - a->overlap;
	a->f_min = fmin;
	a->f_max = fmax;
	a->cal_set = calset;
	a->cal_changed = 0;

	if (a->type == 0)
	{
		a->out_size = a->size / 2 + 1;
		a->scale = 4.0 / ((double)a->size * (double)a->size);
	}
	else
	{
		a->out_size = a->size;
		a->scale = 1.0 / ((double)a->size * (double)a->size);
	}

	a->begin_ss = 0;
	a->end_ss = a->num_stitch - 1;
	a->fscL = (int)a->fsclipL;
	a->fscH = (int)a->fsclipH;
	while (a->fscL >= (a->out_size - 1 - 2 * a->clip))
	{
		a->fscL -= a->out_size - 1 - 2 * a->clip;
		a->ss_bins[a->begin_ss] = 0;
		a->begin_ss++;
	}
	while (a->fscH >= (a->out_size - 1 - 2 * a->clip))
	{
		a->fscH -= a->out_size - 1 - 2 * a->clip;
		a->ss_bins[a->end_ss] = 0;
		a->end_ss--;
	}

	a->pix_per_bin = (double)n_pix / ((double)(a->num_stitch * (a->out_size - 1 - 2 * a->clip)) - a->fsclipL - a->fsclipH - 1.0);
	a->det_offset = -a->pix_per_bin * (a->fsclipL - floor(a->fsclipL));
	a->bin_per_pix = ((double)(a->num_stitch * (a->out_size - 1 - 2 * a->clip)) - 1.0 - a->fsclipL - a->fsclipH) / ((double)n_pix - 1.0);

	for (i = 0; i < dMAX_PIXOUTS; i++)
		EnterCriticalSection(&a->PB_ControlsSection[i]);
	a->num_pixels = n_pix;
	for (i = 0; i < dMAX_PIXOUTS; i++)
	{
		int j;
		a->w_pix_buff[i] = 0;
		a->r_pix_buff[i] = 0;
		a->last_pix_buff[i] = 0;
		for (j = 0; j < dNUM_PIXEL_BUFFS; j++)
			a->pb_ready[i][j] = 0;
		a->rms_n[i] = 0;
	}
	for (i = dMAX_PIXOUTS - 1; i >= 0; i--)
		LeaveCriticalSection(&a->PB_ControlsSection[i]);

	restart_input (a);
	restart_display (a);
	LeaveCriticalSection(&a->SetAnalyzerSection);
	return DISPLAY_OK;
}

PORT
int SetAnalyzer (int disp, int n_pixout, int n_fft, int typ, int *flp, int sz, int bf_sz, int win_type, double pi,
	int ovrlp, int clp, double fscLin, double fscHin, int n_pix, int n_stch, int calset, double fmin, double fmax, int max_w)
{
	int rtn;
	int held = lock_display (disp);
	rtn = an_SetAnalyzer (disp, n_pixout, n_fft, typ, flp, sz, bf_sz, win_type, pi, ovrlp, clp, fscLin, fscHin, n_pix,
		n_stch, calset, fmin, fmax, max_w);
	unlock_display (disp, held);
	return rtn;
}

static void an_DestroyAnalyzer (int disp);

static void an_XCreateAnalyzer(	int disp,
						int *success,
						int m_size,
						int m_num_fft,
						int m_stitch,
						char *app_data_path
						)
{

	int i, j;
	DP a;
	(void)app_data_path;
	if (disp < 0 || disp >= dMAX_DISPLAYS || !is_pow2 (m_size) || m_size < 16 || m_size > MAX_WISDOM_SIZE
		|| m_num_fft != 1 || m_stitch < 1 || m_stitch > dMAX_STITCH)
	{
		if (success) *success = -1;
		return;
	}
	if (pdisp[disp] != NULL)
		an_DestroyAnalyzer (disp);
	a = (DP) malloc0 (sizeof(dp));
	if (a == NULL)
	{
		if (success) *success = -1;
		return;
	}

	a->max_size = m_size;
	a->max_stitch = m_stitch;

	for (i = 0; i < a->max_stitch; i++)
	{
		a->hSnapEvent[i] = CreateEvent(NULL, FALSE, FALSE, NULL);
		a->snap[i] = 0;
	}
	a->hReady = CreateEvent(NULL, FALSE, FALSE, NULL);
	a->hEnded = CreateEvent(NULL, FALSE, FALSE, NULL);
	InitializeCriticalSectionAndSpinCount(&a->ResampleSection, 0);
	InitializeCriticalSectionAndSpinCount(&a->SetAnalyzerSection, 0);
	for (i = 0; i < dMAX_PIXOUTS; i++)
		InitializeCriticalSectionAndSpinCount(&a->PB_ControlsSection[i], 0);
	for (i = 0; i < dMAX_STITCH; i++)
		InitializeCriticalSectionAndSpinCount(&(a->BufferControlSection[i]), 0);

	a->window = (double*) malloc0 (sizeof(double) * a->max_size);

	for (i = 0; i < a->max_stitch; i++)
	{
		a->result[i] = (double*) malloc0 (sizeof(double) * a->max_size);
		a->plan[i] = 0;
		a->fft_in[i]   = (double*) malloc0 (sizeof(double) * a->max_size);
		a->Cfft_in[i]  = (fftw_complex*) fftw_malloc(sizeof(fftw_complex) * a->max_size);
		a->fft_out[i]  = (fftw_complex*) fftw_malloc(sizeof(fftw_complex) * a->max_size);
	}
	a->pre_av_out = (double*) malloc0 (sizeof(double) * a->max_size * a->max_stitch);
	for (i = 0; i < dMAX_PIXOUTS; i++)
	{
		a->det_type[i] = 0;
		a->av_mode[i] = 0;
		a->num_average[i] = 1;
		a->av_sum[i] = (double*) malloc0 (sizeof(double) * dMAX_PIXELS);
		a->av_ring[i] = NULL;
		for (j = 0; j < dMAX_AVERAGE; j++)
			a->av_buff[i][j] = NULL;
		a->t_pixels[i] = (double*) malloc0 (sizeof(double) * dMAX_PIXELS);
		a->rms_sum[i] = (double*) malloc0 (sizeof(double) * dMAX_PIXELS);
		a->rms_n[i] = 0;
		a->rms_restart[i] = 0;
		for (j = 0; j < dNUM_PIXEL_BUFFS; j++)
			a->pixels[i][j] = (dOUTREAL*) malloc0 (sizeof(dOUTREAL) * dMAX_PIXELS);
	}
	
	a->cd = (double*) malloc0 (sizeof(double) * dMAX_PIXELS);
	for (j = 0; j < dMAX_PIXELS; j++)
		a->cd[j] = 1.0;
	for (i = 0; i < dMAX_CAL_SETS; i++)
	{
		a->freqs[i] = (double*) malloc0 (sizeof(double) * dMAX_N);
		for (j = 0; j < dMAX_M; j++)
		{
			a->ac3[i][j] = (double*) malloc0 (sizeof(double) * dMAX_N);
			a->ac2[i][j] = (double*) malloc0 (sizeof(double) * dMAX_N);
			a->ac1[i][j] = (double*) malloc0 (sizeof(double) * dMAX_N);
			a->ac0[i][j] = (double*) malloc0 (sizeof(double) * dMAX_N);
		}
	}
	
	a->size = -1;
	a->window_type = -1;
	a->num_pixels = -1;
	a->cal_set = -1;
	a->f_min = -1.0;
	a->f_max = -1.0;

	a->bsize = a->max_size * dSAMP_BUFF_MULT;
	for (i = 0; i < a->max_stitch; i++)
	{
		a->I_samples[i] = (dINREAL*) malloc0 (sizeof(dINREAL) * a->bsize);
		a->Q_samples[i] = (dINREAL*) malloc0 (sizeof(dINREAL) * a->bsize);
	}

	pdisp[disp] = a;

	Init_DetectMaxBin(disp);

	if (success) *success = 0;
}

PORT
void XCreateAnalyzer(int disp, int *success, int m_size, int m_num_fft, int m_stitch, char *app_data_path)
{
	int held = lock_display (disp);
	an_XCreateAnalyzer (disp, success, m_size, m_num_fft, m_stitch, app_data_path);
	unlock_display (disp, held);
}

static void an_DestroyAnalyzer(int disp)
{
	DP a;
	int i, j;
	if ((a = display_of (disp)) == NULL) return;

	EnterCriticalSection(&a->SetAnalyzerSection);
	stop_display (a);
	LeaveCriticalSection(&a->SetAnalyzerSection);

	for (i = 0; i < a->max_stitch; i++)
		if (InterlockedBitTestAndReset(&(a->snap[i]), 0))
		{
			InterlockedExchange(&(a->snap_cancel[i]), 1);
			SetEvent(a->hSnapEvent[i]);
		}
	while (InterlockedAnd(&a->snap_waiters, 0x7fffffff))
		Sleep(1);

	for (i = 0; i < a->max_stitch; i++)
	{
		_aligned_free  (a->I_samples[i]);
		_aligned_free  (a->Q_samples[i]);
	}
	
	for (i = 0; i < dMAX_CAL_SETS; i++)
	{
		_aligned_free (a->freqs[i]);
		for (j = 0; j < dMAX_M; j++)
		{
			_aligned_free  (a->ac3[i][j]);
			_aligned_free  (a->ac2[i][j]);
			_aligned_free  (a->ac1[i][j]);
			_aligned_free  (a->ac0[i][j]);
		}
	}
	_aligned_free (a->cd);
	
	for (i = 0; i < dMAX_PIXOUTS; i++)
	{
		for (j = 0; j < dNUM_PIXEL_BUFFS; j++)
			_aligned_free (a->pixels[i][j]);
		_aligned_free  (a->t_pixels[i]);
		_aligned_free  (a->rms_sum[i]);
		if (a->av_ring[i]) _aligned_free (a->av_ring[i]);
		_aligned_free (a->av_sum[i]);
	}
	
	_aligned_free (a->pre_av_out);
	for (i = 0; i < a->max_stitch; i++)
	{
		if (a->plan[i]) wdsp_destroy_plan (a->plan[i]);
		fftw_free (a->Cfft_in[i]);
		_aligned_free (a->fft_in[i]);
		fftw_free (a->fft_out[i]);
	}
	
	for (i = 0; i < a->max_stitch; i++)
		_aligned_free (a->result[i]);
	_aligned_free (a->window);

	for (i = 0; i < dMAX_STITCH; i++)
		DeleteCriticalSection(&(a->BufferControlSection[i]));
	for (i = 0; i < dMAX_PIXOUTS; i++)
		DeleteCriticalSection(&a->PB_ControlsSection[i]);
	DeleteCriticalSection(&a->SetAnalyzerSection);
	DeleteCriticalSection(&a->ResampleSection);

	for (i = 0; i < a->max_stitch; i++)
		CloseHandle(a->hSnapEvent[i]);
	CloseHandle(a->hReady);
	CloseHandle(a->hEnded);

	Destroy_DetectMaxBin(disp);

	_aligned_free (a);
	pdisp[disp] = NULL;
}

PORT   
void DestroyAnalyzer(int disp)
{
	int held = lock_display (disp);
	an_DestroyAnalyzer (disp);
	unlock_display (disp, held);
}

static void an_GetPixels	(	int disp,
					int pixout,
					dOUTREAL *pix,		// output pixel vectors
					int *flag			// 1 if new pixels copied;  0:  try again later
				)
{
	DP a = display_of (disp);
	if (a == NULL || pixout < 0 || pixout >= dMAX_PIXOUTS || pix == NULL || flag == NULL)
	{
		if (flag) *flag = 0;
		return;
	}
	EnterCriticalSection(&a->PB_ControlsSection[pixout]);
	a->r_pix_buff[pixout] = a->last_pix_buff[pixout];
	if (_InterlockedAnd(&(a->pb_ready[pixout][a->r_pix_buff[pixout]]), 1))
	{
		memcpy (pix, a->pixels[pixout][a->r_pix_buff[pixout]], a->num_pixels * sizeof(dOUTREAL));
		*flag = 1;
		InterlockedBitTestAndReset(&(a->pb_ready[pixout][a->r_pix_buff[pixout]]), 0);
		InterlockedBitTestAndSet(&(a->rms_restart[pixout]), 0);
	}
	else
		*flag = 0;
	LeaveCriticalSection(&a->PB_ControlsSection[pixout]);
	if (_InterlockedAnd(&a->demand, 1) && (*flag || !_InterlockedAnd(&a->busy, 1)))
	{
		InterlockedBitTestAndSet(&a->want, 0);
		SetEvent (a->hReady);
	}
}

PORT   
void GetPixels (int disp, int pixout, dOUTREAL *pix, int *flag)
{
	int held = lock_display (disp);
	an_GetPixels (disp, pixout, pix, flag);
	unlock_display (disp, held);
}

static DP snap_request (int disp, int ss, int LO, double *snap_buff, int reset)
{
	DP a = display_of (disp);
	if (a == NULL || ss < 0 || ss >= a->max_stitch || LO != 0 || snap_buff == NULL) return NULL;
	a->snap_buff[ss] = snap_buff;
	InterlockedExchange(&(a->snap_cancel[ss]), 0);
	if (reset) ResetEvent(a->hSnapEvent[ss]);
	InterlockedIncrement(&a->snap_waiters);
	InterlockedBitTestAndSet(&(a->snap[ss]), 0);
	return a;
}

static int snap_done (DP a, int ss)
{
	const int got = !InterlockedAnd(&(a->snap_cancel[ss]), 1);
	InterlockedDecrement(&a->snap_waiters);
	return got;
}

PORT
void SnapSpectrum(	int disp,
					int ss,
					int LO,
					double *snap_buff)
{
	DP a;
	int held = lock_display (disp);
	a = snap_request (disp, ss, LO, snap_buff, 0);
	unlock_display (disp, held);
	if (a == NULL) return;
	WaitForSingleObject(a->hSnapEvent[ss], INFINITE);
	snap_done (a, ss);
}

PORT
void SnapSpectrumTimeout(	int disp,
							int ss,
							int LO,
							double* snap_buff,
							DWORD timeout,
							int* flag)
{
	DP a;
	int held;
	if (flag == NULL) return;
	held = lock_display (disp);
	a = snap_request (disp, ss, LO, snap_buff, 1);
	unlock_display (disp, held);
	if (a == NULL)
	{
		*flag = 0;
		return;
	}
	if (!WaitForSingleObject(a->hSnapEvent[ss], timeout))
		*flag = snap_done (a, ss);
	else
	{
		if (InterlockedBitTestAndReset(&(a->snap[ss]), 0))
		{
			snap_done (a, ss);
			*flag = 0;
		}
		else
		{
			WaitForSingleObject(a->hSnapEvent[ss], INFINITE);
			*flag = snap_done (a, ss);
		}
	}
}

static void an_SetCalibration (	int disp,
						int set_num,				//identifier for this calibration data set
						int n_points,				//number of calibration points in the set
						double (*cal)[dMAX_M+1]		//pointer to the calibration table, first
					)								// column 0 frequency;  others calibration data
{
	DP a = display_of (disp);
	int i, j;
	int k = 0;
	double y [dMAX_N][dMAX_M];

	if (a == NULL || set_num < 0 || set_num >= dMAX_CAL_SETS || n_points < 0 || n_points > dMAX_N || cal == NULL) return;
	qsort (cal, n_points, (dMAX_M+1) * sizeof(double), compare_double);

	for (i = 0; i < n_points; i++)
	{
		if ((i == n_points - 1) || (cal[i][0] != cal[i + 1][0]))
		{
			(a->freqs[set_num])[k] = cal[i][0];
			for (j = 0; j < dMAX_M; j++)
				y[k][j] = cal[i][j + 1];
			k++;
		}
	}

	a->n_freqs[set_num] = k;

	build_interpolants(disp, set_num, a->n_freqs[set_num], dMAX_M, a->freqs[set_num], y);
	a->cal_changed = 1;
}

PORT   
void SetCalibration (int disp, int set_num, int n_points, double (*cal)[dMAX_M+1])
{
	int held = lock_display (disp);
	an_SetCalibration (disp, set_num, n_points, cal);
	unlock_display (disp, held);
}

static void an_OpenBuffer(int disp, int ss, int LO, void **Ipointer, void **Qpointer)
{
	DP a = display_of (disp);
	if (Ipointer == NULL || Qpointer == NULL) return;
	if (a == NULL || ss < 0 || ss >= a->max_stitch || LO != 0)
	{
		*Ipointer = NULL;
		*Qpointer = NULL;
		return;
	}
	EnterCriticalSection(&a->SetAnalyzerSection);
	*Ipointer = &((a->I_samples[ss])[a->IQin_index[ss]]);
	*Qpointer = &((a->Q_samples[ss])[a->IQin_index[ss]]);
	LeaveCriticalSection(&a->SetAnalyzerSection);
}

PORT   
void OpenBuffer(int disp, int ss, int LO, void **Ipointer, void **Qpointer)
{
	int held = lock_display (disp);
	an_OpenBuffer (disp, ss, LO, Ipointer, Qpointer);
	unlock_display (disp, held);
}

static void an_CloseBuffer(int disp, int ss, int LO)
{
	DP a = display_of (disp);
	if (a == NULL || ss < 0 || ss >= a->max_stitch || LO != 0) return;
	put_input (a, disp, ss, INPUT_WRITTEN, NULL, NULL);
}

PORT   
void CloseBuffer(int disp, int ss, int LO)
{
	int held = lock_display (disp);
	an_CloseBuffer (disp, ss, LO);
	unlock_display (disp, held);
}

static void an_Spectrum(int disp, int ss, int LO, dINREAL* pI, dINREAL* pQ)
{
	DP a = display_of (disp);
	if (a == NULL || ss < 0 || ss >= a->max_stitch || LO != 0 || pI == NULL || pQ == NULL) return;
	put_input (a, disp, ss, INPUT_I_Q, pI, pQ);
}

PORT
void Spectrum(int disp, int ss, int LO, dINREAL* pI, dINREAL* pQ)
{
	int held = lock_display (disp);
	an_Spectrum (disp, ss, LO, pI, pQ);
	unlock_display (disp, held);
}

static void an_Spectrum2(int run, int disp, int ss, int LO, dINREAL* pbuff)
{
	DP a = display_of (disp);
	if (a == NULL || ss < 0 || ss >= a->max_stitch || LO != 0 || pbuff == NULL) return;
	if (run)
		put_input (a, disp, ss, INPUT_QI, pbuff, NULL);
}

PORT
void Spectrum2(int run, int disp, int ss, int LO, dINREAL* pbuff)
{
	int held = lock_display (disp);
	an_Spectrum2 (run, disp, ss, LO, pbuff);
	unlock_display (disp, held);
}

static void an_Spectrum0(int run, int disp, int ss, int LO, double* pbuff)
{
	DP a = display_of (disp);
	if (a == NULL || ss < 0 || ss >= a->max_stitch || LO != 0 || pbuff == NULL) return;
	if (run)
		put_input (a, disp, ss, INPUT_QI_DOUBLE, pbuff, NULL);
}

PORT
void Spectrum0(int run, int disp, int ss, int LO, double* pbuff)
{
	int held = lock_display (disp);
	an_Spectrum0 (run, disp, ss, LO, pbuff);
	unlock_display (disp, held);
}

static void an_SetDisplayDetectorMode (int disp, int pixout, int mode)
{
	DP a = display_of (disp);
	if (a == NULL || pixout < 0 || pixout >= dMAX_PIXOUTS || mode < 0 || mode > 4) return;
	if (a->det_type[pixout] != mode)
	{
		EnterCriticalSection (&a->ResampleSection);
		a->det_type[pixout] = mode;
		a->rms_n[pixout] = 0;
		LeaveCriticalSection (&a->ResampleSection);
	}
}

PORT
void SetDisplayDetectorMode (int disp, int pixout, int mode)
{
	int held = lock_display (disp);
	an_SetDisplayDetectorMode (disp, pixout, mode);
	unlock_display (disp, held);
}

static void an_SetDisplayFrameDemand (int disp, int demand)
{
	DP a = display_of (disp);
	if (a == NULL || demand < 0 || demand > 1) return;
	if (demand)
		InterlockedBitTestAndSet (&a->want, 0);
	InterlockedExchange (&a->demand, demand);
	SetEvent (a->hReady);
}

PORT
void SetDisplayFrameDemand (int disp, int demand)
{
	int held = lock_display (disp);
	an_SetDisplayFrameDemand (disp, demand);
	unlock_display (disp, held);
}

static void an_SetDisplayAverageMode (int disp, int pixout, int mode)
{
	int i;
	DP a = display_of (disp);
	if (a == NULL || pixout < 0 || pixout >= dMAX_PIXOUTS || mode < -1 || mode > 3) return;
	if (a->av_mode[pixout] != mode)
	{
		double *ring = NULL;
		if (mode == 2 && a->av_ring[pixout] == NULL
			&& (ring = (double *) malloc0 ((size_t)dMAX_AVERAGE * dMAX_PIXELS * sizeof (double))) == NULL)
			return;
		EnterCriticalSection (&a->ResampleSection);
		if (ring)
		{
			a->av_ring[pixout] = ring;
			for (i = 0; i < dMAX_AVERAGE; i++)
				a->av_buff[pixout][i] = ring + (size_t)i * dMAX_PIXELS;
		}
		a->av_mode[pixout] = mode;
		switch (mode)
		{
		case 1:
			for (i = 0; i < dMAX_PIXELS; i++)
				a->av_sum[pixout][i] = 1.0e-12;
			break;
		case 2:
			memset ((void *)a->av_sum[pixout], 0, sizeof(double) * dMAX_PIXELS);
			a->avail_frames[pixout] = 0;
			a->av_in_idx[pixout] = 0;
			a->av_out_idx[pixout] = 0;
			break;
		case 3:
			for (i = 0; i < dMAX_PIXELS; i++)
				a->av_sum[pixout][i] = -160.0;
			break;
		default:
			memset ((void *)a->av_sum[pixout], 0, sizeof(double) * dMAX_PIXELS);
			break;
		}
		LeaveCriticalSection (&a->ResampleSection);
	}
}

PORT
void SetDisplayAverageMode (int disp, int pixout, int mode)
{
	int held = lock_display (disp);
	an_SetDisplayAverageMode (disp, pixout, mode);
	unlock_display (disp, held);
}

static void an_SetDisplayNumAverage (int disp, int pixout, int num)
{
	DP a = display_of (disp);
	if (a == NULL || pixout < 0 || pixout >= dMAX_PIXOUTS || num < 1 || num > dMAX_AVERAGE) return;
	if (a->num_average[pixout] != num)
	{
		EnterCriticalSection (&a->ResampleSection);
		a->num_average[pixout] = num;
		if (a->av_mode[pixout] == 2)
			memset ((void *)a->av_sum[pixout], 0, sizeof(double) * dMAX_PIXELS);
		a->avail_frames[pixout] = 0;
		a->av_in_idx[pixout] = 0;
		a->av_out_idx[pixout] = 0;
		LeaveCriticalSection (&a->ResampleSection);
	}
}

PORT
void SetDisplayNumAverage (int disp, int pixout, int num)
{
	int held = lock_display (disp);
	an_SetDisplayNumAverage (disp, pixout, num);
	unlock_display (disp, held);
}

static void an_SetDisplayAvBackmult (int disp, int pixout, double mult)
{
	DP a = display_of (disp);
	if (a == NULL || pixout < 0 || pixout >= dMAX_PIXOUTS || !is_finite (mult) || mult < 0.0 || mult > 1.0) return;
	if (a->av_backmult[pixout] != mult)
	{
		EnterCriticalSection (&a->ResampleSection);
		a->av_backmult[pixout] = mult;
		LeaveCriticalSection (&a->ResampleSection);
	}
}

PORT
void SetDisplayAvBackmult (int disp, int pixout, double mult)
{
	int held = lock_display (disp);
	an_SetDisplayAvBackmult (disp, pixout, mult);
	unlock_display (disp, held);
}

static void an_SetDisplaySampleRate (int disp, int rate)
{
	DP a = display_of (disp);
	if (a == NULL || rate <= 0) return;
	if (a->sample_rate != rate)
	{
		EnterCriticalSection (&a->ResampleSection);
		a->sample_rate = rate;
		CalcBandwidthNormalization (a);
		LeaveCriticalSection (&a->ResampleSection);
	}
}

PORT
void SetDisplaySampleRate (int disp, int rate)
{
	int held = lock_display (disp);
	an_SetDisplaySampleRate (disp, rate);
	unlock_display (disp, held);
}

static void an_SetDisplayNormOneHz (int disp, int pixout, int norm)
{
	DP a = display_of (disp);
	if (a == NULL || pixout < 0 || pixout >= dMAX_PIXOUTS) return;
	if (a->normalize[pixout] != norm)
	{
		EnterCriticalSection (&a->ResampleSection);
		a->normalize[pixout] = norm;
		LeaveCriticalSection (&a->ResampleSection);
	}
}

PORT
void SetDisplayNormOneHz (int disp, int pixout, int norm)
{
	int held = lock_display (disp);
	an_SetDisplayNormOneHz (disp, pixout, norm);
	unlock_display (disp, held);
}

static double an_GetDisplayENB (int disp)
{
	DP a = display_of (disp);
	double enb;
	if (a == NULL) return 0.0;
	EnterCriticalSection(&a->SetAnalyzerSection);
	enb = a->inv_enb > 0.0 ? 1.0 / a->inv_enb : 0.0;
	LeaveCriticalSection(&a->SetAnalyzerSection);
	return enb;
}

PORT
double GetDisplayENB (int disp)
{
	double rtn;
	int held = lock_display (disp);
	rtn = an_GetDisplayENB (disp);
	unlock_display (disp, held);
	return rtn;
}
