/*  utilities.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2019, 2024, 2026 Warren Pratt, NR0V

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

#define _CRT_SECURE_NO_WARNINGS
#include "comm.h"

typedef struct _bfcu
{
	int id;
	int min_size;
	int max_size;
	double rate;
	double corner;
	int points;
	double* dataset[16];
	int i_lower_corner;
	int i_upper_corner;
}bfcu, * BFCU;

PORT
void *malloc0 (int size)
{
	int alignment = 16;
	void* p = _aligned_malloc (size, alignment);
	if (p != 0) memset (p, 0, size);
	return p;
}

PORT void
*NewCriticalSection()
{
	LPCRITICAL_SECTION cs_ptr;
	cs_ptr = (LPCRITICAL_SECTION)calloc (1,sizeof (CRITICAL_SECTION));
	return (void *)cs_ptr;
}

PORT void
DestroyCriticalSection (LPCRITICAL_SECTION cs_ptr)
{
	free ((char *)cs_ptr);
}


void print_impulse (const char* filename, int N, double* impulse, int rtype, int pr_mode)
{
	int i;
	FILE* file;
	if (pr_mode == 0)
		file = fopen (filename, "w");
	else
		file = fopen (filename, "a");
	if (file)
	{
		if (rtype == 0)
			for (i = 0; i < N; i++)
				fprintf(file, "%.17e\n", impulse[i]);
		else
			for (i = 0; i < N; i++)
				fprintf(file, "%.17e\t%.17e\n", impulse[2 * i + 0], impulse[2 * i + 1]);
		fprintf(file, "\n\n\n\n");
		fflush(file);
		fclose(file);
	}
}

void print_peak_val (const char* filename, int N, double* buff, double thresh)
{
	int i;
	static unsigned int seqnum;
	double peak = 0.0;
	FILE* file;
	for (i = 0; i < N; i++)
		if (buff[i] > peak) peak = buff[i];
	if (peak >= thresh)
	{
		if ((file = fopen(filename, "a")) != NULL)
		{
			fprintf(file, "%d\t\t%.17e\n", seqnum, peak);
			fflush(file);
			fclose(file);
		}
	}
	seqnum++;
}

void print_peak_env (const char* filename, int N, double* buff, double thresh)
{
	int i;
	static unsigned int seqnum;
	double peak = 0.0;
	double new_peak;
	FILE* file;
	for (i = 0; i < N; i++)
	{
		new_peak = sqrt (buff[2 * i + 0] * buff[2 * i + 0] + buff[2 * i + 1] * buff[2 * i + 1]);
		if (new_peak > peak) peak = new_peak;
	}
	if (peak >= thresh)
	{
		if ((file = fopen(filename, "a")) != NULL)
		{
			fprintf(file, "%d\t\t%.17e\n", seqnum, peak);
			fflush(file);
			fclose(file);
		}
	}
	seqnum++;
}

void print_peak_env_f2 (const char* filename, int N, float* Ibuff, float* Qbuff)
{
	int i;
	double peak = 0.0;
	double new_peak;
	FILE* file;
	if ((file = fopen(filename, "a")) != NULL)
	{
		for (i = 0; i < N; i++)
		{
			new_peak = sqrt (Ibuff[i] * Ibuff[i] + Qbuff[i] * Qbuff[i]);
			if (new_peak > peak) peak = new_peak;
		}
		fprintf(file, "%.17e\n", peak);
		fflush(file);
		fclose(file);
	}
}

void print_iqc_values (const char* filename, int state, double env_in, double I, double Q, double ym, double yc, double ys, double thresh)
{
	static unsigned int seqnum;
	double env_out;
	FILE* file;
	env_out = sqrt (I * I + Q * Q);
	if (env_out > thresh)
	{
		if ((file = fopen(filename, "a")) != NULL)
		{
			if (seqnum == 0)
				fprintf(file, "seqnum\tstate\tenv_in\t\tenv_out\t\tym\t\tyc\t\tys\n");
			fprintf(file, "%d\t%d\t%f\t%f\t%f\t%f\t%f\n", seqnum, state, env_in, env_out, ym, yc, ys);
			fflush(file);
			fclose(file);
			seqnum++;
		}
	}
}

PORT
void print_buffer_parameters (const char* filename, int channel)
{
	IOB a = ch[channel].iob.p;
	FILE* file;
	if ((file = fopen(filename, "a")) != NULL)
	{
		fprintf(file, "channel            = %d\n", channel);
		fprintf(file, "in_size            = %d\n", a->in_size);
		fprintf(file, "r1_outsize         = %d\n", a->r1_outsize);
		fprintf(file, "r1_size            = %d\n", a->r1_size);
		fprintf(file, "r2_size            = %d\n", a->r2_size);
		fprintf(file, "out_size           = %d\n", a->out_size);
		fprintf(file, "r2_insize          = %d\n", a->r2_insize);
		fprintf(file, "r1_active_buffsize = %d\n", a->r1_active_buffsize);
		fprintf(file, "f2_active_buffsize = %d\n", a->r2_active_buffsize);
		fprintf(file, "r1_inidx           = %d\n", a->r1_inidx);
		fprintf(file, "r1_outidx          = %d\n", a->r1_outidx);
		fprintf(file, "r1_unqueuedsamps   = %d\n", a->r1_unqueuedsamps);
		fprintf(file, "r2_inidx           = %d\n", a->r2_inidx);
		fprintf(file, "r2_outidx          = %d\n", a->r2_outidx);
		fprintf(file, "r2_havesamps       = %d\n", a->r2_havesamps);
		fprintf(file, "in_rate            = %d\n", ch[channel].in_rate);
		fprintf(file, "dsp_rate           = %d\n", ch[channel].dsp_rate);
		fprintf(file, "out_rate           = %d\n", ch[channel].out_rate);
		fprintf(file, "\n");
		fflush(file);
		fclose(file);
	}
}

void print_meter (const char* filename, double* meter, int enum_av, int enum_pk, int enum_gain)
{
	FILE* file;
	if ((file = fopen(filename, "a")) != NULL)
	{
		if (enum_gain >= 0)
			fprintf(file, "%.4e\t%.4e\t%.4e\n", meter[enum_av], meter[enum_pk], meter[enum_gain]);
		else
			fprintf(file, "%.4e\t%.4e\n", meter[enum_av], meter[enum_pk]);
		fflush(file);
		fclose(file);
	}
}

void print_message (const char* filename, const char* message, int p0, int p1, int p2)
{
	FILE* file;
	if ((file = fopen(filename, "a")) != NULL)
	{
		const char* msg = message;
		fprintf(file, "%s     %d     %d     %d\n", msg, p0, p1, p2);
		fflush(file);
		fclose(file);
	}
}

void print_window_gain (const char* filename, int wintype, double inv_coherent_gain, double inherent_power_gain)
{
	FILE* file;
	if ((file = fopen(filename, "a")) != NULL)
	{
		double enb = inherent_power_gain * inv_coherent_gain * inv_coherent_gain;
		switch (wintype)
		{
		case 0:
			fprintf(file, "Rectangular             %.4f\t%.4f\t%.4f\n", inv_coherent_gain, inherent_power_gain, enb);
			break;
		case 1:
			fprintf(file, "Blackman-Harris 4-term  %.4f\t%.4f\t%.4f\n", inv_coherent_gain, inherent_power_gain, enb);
			break;
		case 2:
			fprintf(file, "Hann                    %.4f\t%.4f\t%.4f\n", inv_coherent_gain, inherent_power_gain, enb);
			break;
		case 3:
			fprintf(file, "Flat Top                %.4f\t%.4f\t%.4f\n", inv_coherent_gain, inherent_power_gain, enb);
			break;
		case 4:
			fprintf(file, "Hamming                 %.4f\t%.4f\t%.4f\n", inv_coherent_gain, inherent_power_gain, enb);
			break;
		case 5:
			fprintf(file, "Kaiser                  %.4f\t%.4f\t%.4f\n", inv_coherent_gain, inherent_power_gain, enb);
			break;
		case 6:
			fprintf(file, "Blackman-Harris 7-term  %.4f\t%.4f\t%.4f\n", inv_coherent_gain, inherent_power_gain, enb);
			break;
		default:
			fprintf(file, "Specified Window Type is Invalid\n");
			break;
		}
		fflush(file);
		fclose(file);
	}
}

void print_deviation (const char* filename, double dpmax, double rate)
{
	FILE* file;
	if ((file = fopen(filename, "a")) != NULL)
	{
		double peak = dpmax * rate / TWOPI;
		fprintf(file, "Peak Dev = %.4f\n", peak);
		fflush(file);
		fclose(file);
	}
}

static int audiocount = 0;
static int* data = 0;
static int ready = 0;
static int done = 0;

static void WriteAudioFile(void* arg)
{
	byte* dat = (byte *)arg;
	FILE* file;
	if ((file = fopen("AudioFile", "wb")) != NULL)
	{
		fwrite((void*)dat, sizeof(int), audiocount, file);
		fflush(file);
		fclose(file);
	}
	_aligned_free(data);
	data = 0;
	_endthread();
}

void WriteAudioWDSP (double seconds, int rate, int size, double* indata, int mode, double gain)
{
	static int n;
	int i;
	const double conv = 2147483647.0 * gain;
	if (!ready)
	{
		if (mode != 3)
			n = (int)(seconds * rate);
		else
			n = 2 * (int)(seconds * rate);
		ready = 1;
	}
	if (!data) data = (int*)malloc0(n * sizeof(int));
	for (i = 0; i < size; i++)
	{
		if (audiocount < n)
		{
			switch (mode)
			{
			case 0:
				data[audiocount++] = (int)(conv * indata[2 * i + 0]);
				break;
			case 1:
				data[audiocount++] = (int)(conv * indata[2 * i + 1]);
				break;
			case 2:
				data[audiocount++] = (int)(conv * sqrt(indata[2 * i + 0] * indata[2 * i + 0] + indata[2 * i + 1] * indata[2 * i + 1]));
				break;
			case 3:
				data[audiocount++] = (int)(conv * indata[2 * i + 0]);
				data[audiocount++] = (int)(conv * indata[2 * i + 1]);
				break;
			case 4:
				data[audiocount++] = (int)(conv * indata[i]);
				break;
			default:
				data[audiocount++] = 0;
				break;
			}
		}
	}
	if ((audiocount == n) && !done)
	{
		done = 1;
		if (_beginthread(WriteAudioFile, 0, (void *)data) == (uintptr_t)-1)
			dprintf ("WDSP:  WriteAudioWDSP ():  the thread that writes the file could not be started\n");
	}
}

static void WriteScaledAudioFile (void* arg)
{
	typedef struct
	{
		int n;
		double* ddata;
	} *dstr;
	dstr dstruct = (dstr)arg;

	FILE* file;
	int i;
	double max = 0.0;
	double abs_val;
	const double conv = 2147483647.0;
	int *idata = (int *) malloc0 (dstruct->n * sizeof (int));

	for (i = 0; i < dstruct->n; i++)
	{
		abs_val = fabs (dstruct->ddata[i]);
		if (abs_val > max)
			max = abs_val;
	}
	for (i = 0; i < dstruct->n; i++)
		idata[i] = dstruct->ddata[i] >= 0.0 ? (int)floor(conv * dstruct->ddata[i] / max + 0.5) : (int)ceil(conv * dstruct->ddata[i] / max - 0.5);
	if ((file = fopen("AudioFile", "wb")) != NULL)
	{
		fwrite(idata, sizeof(int), dstruct->n, file);
		fflush(file);
		fclose(file);
	}
	_aligned_free (dstruct->ddata);
	_aligned_free (dstruct);
	_aligned_free (idata);
	_endthread();
}

void WriteScaledAudio (
	double seconds,			// number of seconds of audio to record
	int rate,				// sample rate
	int size,				// incoming buffer size
	double* indata )		// pointer to incoming data buffer
{
	static int ready;
	typedef struct
	{
		int n;
		double* ddata;
	} dstr, *DSTR;
	static DSTR dstruct;

	static int count, complete;
	int i;
	
	if (!ready)
	{
		dstruct = (DSTR) malloc0 (sizeof (dstr));
		dstruct->n = 2 * (int)(seconds * rate);
		dstruct->ddata = (double *) malloc0 (dstruct->n * sizeof (double));
		ready = 1;
	}
	for (i = 0; i < size; i++)
	{
		if (count < dstruct->n)
		{
			dstruct->ddata[count++] = indata[2 * i + 0];
			dstruct->ddata[count++] = indata[2 * i + 1];
		}
	}
	if ((count >= dstruct->n) && !complete)
	{
		complete = 1;
		if (_beginthread (WriteScaledAudioFile, 0, (void *)dstruct) == (uintptr_t)-1)
			dprintf ("WDSP:  WriteScaledAudio ():  the thread that writes the file could not be started\n");
	}
}

#define MAX_BFCUS		(4)
#define BFCU_NSIZES		(8)

static double* model_bandpass(int nc, double f_low, double f_high, double rate, int wtype, int points)
{
	double* h = fir_bandpass(nc, f_low, f_high, rate, wtype, 1, 1.0 / (double)nc);
	double* in = (double*)malloc0(points * sizeof(complex));
	double* out = (double*)malloc0(points * sizeof(complex));
	fftw_plan p = wdsp_plan_dft_1d (points, (fftw_complex*)in, (fftw_complex*)out, FFTW_FORWARD, FFTW_ESTIMATE);
	memcpy(in, h, nc * sizeof(complex));
	fftw_execute(p);
	wdsp_destroy_plan (p);
	double* mag = (double*)malloc0(points * sizeof(double));
	double mult = 1.0/sqrt(out[0] * out[0] + out[1] * out[1]);
	for (int i = 0; i < points; i++)
	{
		mag[i] = mult * sqrt(out[2 * i + 0] * out[2 * i + 0] + out[2 * i + 1] * out[2 * i + 1]);
		if (mag[i] > 1.0e-300)
			mag[i] = 20.0 * log10(mag[i]);
		else
			mag[i] = -200.0;
	}
	double* magrev = (double*)malloc0(points * sizeof(double));
	memcpy(magrev, &mag[points / 2], points / 2 * sizeof(double));
	memcpy(&magrev[points / 2], mag, points / 2 * sizeof(double));
	_aligned_free(mag);
	_aligned_free(out);
	_aligned_free(in);
	_aligned_free(h);
	return magrev;
}

static BFCU pbfcu[MAX_BFCUS];

static BFCU bfcu_ext (int id)
{
	if (id < 0 || id >= MAX_BFCUS) return 0;
	return pbfcu[id];
}

static int bfcu_nsizes (int min_size, int max_size)
{
	long long nc = min_size;
	int k = 0;
	while (nc < max_size && k < BFCU_NSIZES) { nc *= 2; k++; }
	return (nc == max_size && k < BFCU_NSIZES) ? k + 1 : 0;
}

static void free_bfcu (BFCU a)
{
	int k, n = bfcu_nsizes (a->min_size, a->max_size);
	for (k = 0; k < n; k++)
	{
		_aligned_free(a->dataset[2 * k + 0]);
		_aligned_free(a->dataset[2 * k + 1]);
	}
	_aligned_free(a);
}

PORT
int create_bfcu(int id, int min_size, int max_size, double rate, double corner, int points)
{
	int nsizes, k, i_wtype;
	int i_corner_offset;
	if (id < 0 || id >= MAX_BFCUS) return -1;
	if (min_size < 1 || max_size < min_size) return -1;
	nsizes = bfcu_nsizes (min_size, max_size);
	if (nsizes == 0) return -1;
	if (max_size > points) return -1;
	if (points % 2 != 0) return -1;
	if (!(rate > 0.0) || !(corner > 0.0) || !(corner <= 0.5 * rate)) return -1;
	if (pbfcu[id]) { free_bfcu (pbfcu[id]); pbfcu[id] = 0; }
	BFCU a = (BFCU)malloc0(sizeof(bfcu));
	a->id = id;
	a->min_size = min_size;
	a->max_size = max_size;
	a->rate = rate;
	a->corner = corner;
	a->points = points;
	for (k = 0; k < nsizes; k++)
	{
		int nc = min_size << k;
		for (i_wtype = 0; i_wtype < 2; i_wtype++)
			a->dataset[2 * k + i_wtype] = model_bandpass(nc, -a->corner, +a->corner, a->rate, i_wtype, a->points);
	}
	i_corner_offset = (int)round(a->corner / a->rate * a->points);
	a->i_lower_corner = (a->points / 2) - i_corner_offset;
	a->i_upper_corner = (a->points / 2) + i_corner_offset;
	pbfcu[a->id] = a;
	return 0;
}

PORT
void destroy_bfcu(int id)
{
	BFCU a = bfcu_ext (id);
	if (!a) return;
	free_bfcu (a);
	pbfcu[id] = 0;
}

PORT
void getFilterCorners(int id, int* lower_index, int* upper_index)
{
	BFCU a = bfcu_ext (id);
	if (!a) return;
	*lower_index = a->i_lower_corner;
	*upper_index = a->i_upper_corner;
}

PORT 
void getFilterCurve(int id, int size, int w_type, int index_low, int index_high, double* segment)
{
	BFCU a = bfcu_ext (id);
	int k, nc, j;
	long long n, i;
	double* d;
	if (!a || !segment || (w_type != 0 && w_type != 1) || index_high < index_low) return;
	for (k = 0, nc = a->min_size; nc < size && nc < a->max_size; k++) nc *= 2;
	if (nc != size) return;
	d = a->dataset[2 * k + w_type];
	n = (long long)index_high - (long long)index_low + 1;
	j = index_low % a->points;
	if (j < 0) j += a->points;
	for (i = 0; i < n; i++)
	{
		segment[i] = d[j];
		if (++j == a->points) j = 0;
	}
}


#include <stdarg.h>
void dprintf(const char* format, ...) 
{
	char buffer[512];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	OutputDebugStringA(buffer);
}

char* uint32_to_bitstr(uint32_t n, char* buf) 
{
	int char_idx = 0;
	buf[char_idx++] = '0';
	buf[char_idx++] = 'b';
	buf[char_idx++] = ' ';

	for (int i = 31; i >= 0; i--) 
	{
		buf[char_idx++] = ((n >> i) & 1) ? '1' : '0';

		if (i > 0 && i % 4 == 0) 
		{
			buf[char_idx++] = ' ';
		}
	}
	buf[char_idx] = '\0';
	return buf;
}
