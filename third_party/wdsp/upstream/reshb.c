/*  reshb.c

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


#define _CRT_SECURE_NO_WARNINGS
#include "comm.h"

typedef struct _hbres
{
    int N;
    double* h;
    complex_t* ring;
    int ring_ptr;
    complex_t* in;
    complex_t* out;
    int size;
    int L;
    int interp;
} hbres, * HBRES;

struct HBRESdata 
{
    uint32_t run;
    complex_t* in;
    complex_t* out;
    uint32_t insize;
    uint32_t inrate;
    uint32_t outrate;
    uint32_t nStages;
    uint32_t taps[10];
    uint32_t nBuffs;
    uint32_t bsize[10];
    complex_t* buff[10];
    hbres rsmps[10];
    double gain;
    uint32_t outsize;
    RESAMPLE pfb;
};

static double* dcheb_compute(int N, double atten_db)
{
    double* s_dcheb_buf = (double*)malloc0(N * sizeof(double));
    int    order = N - 1;
    double beta = pow(10.0, atten_db / 20.0);
    double x0 = cosh(acosh(beta) / (double)order);
    double* W = (double*)malloc0(N * sizeof(double));
    for (int k = 0; k < N; k++)
    {
        double x = x0 * cos((PI * k) / (double)N);
        if (x > 1.0)
            W[k] = cosh((double)order * acosh(x));
        else if (x < -1.0)
            W[k] = (order % 2 == 0 ? 1.0 : -1.0)
            * cosh((double)order * acosh(-x));
        else
            W[k] = cos((double)order * acos(x));
    }
    int shift = (N + 1) / 2;
    for (int n = 0; n < N; n++)
    {
        double sum = 0.0;
        for (int k = 0; k < N; k++)
            sum += W[k] * cos((2.0 * PI * k * (n + shift)) / (double)N);
        s_dcheb_buf[n] = sum / (double)N;
    }
    int    M = (N - 1) / 2;
    double peak = s_dcheb_buf[M];
    for (int n = 0; n < N; n++)
        s_dcheb_buf[n] /= peak;
    _aligned_free(W);
    return s_dcheb_buf;
}

static void impulse_halfband_dcheb(double* h, int N, double atten_db)
{
    assert(N % 2 == 1);

    double* window = NULL;
    window = dcheb_compute(N, atten_db);

    int    M = (N - 1) / 2;
    double omega_c = PI / 2.0;

    for (int i = 0; i < N; i++)
    {
        int k = i - M;
        if (k == 0)
            h[i] = 0.5;
        else if (abs(k) % 2 == 0)
            h[i] = 0.0;
        else
        {
            double sinc = sin(omega_c * (double)k) / (PI * (double)k);
            h[i] = sinc * window[i];
        }
    }
    _aligned_free(window);
}



static double bh7 (int n, int N) 
{
    const double a0 = 0.27105140069342;
    const double a1 = 0.43329793923448;
    const double a2 = 0.21812299954311;
    const double a3 = 0.06592544638803;
    const double a4 = 0.01081174209837;
    const double a5 = 0.00077658482522;
    const double a6 = 0.00001388721735;
    double arg = (TWOPI * (double)n) / (double)(N - 1);
    double w = a0
        - a1 * cos(arg)
        + a2 * cos(2.0 * arg)
        - a3 * cos(3.0 * arg)
        + a4 * cos(4.0 * arg)
        - a5 * cos(5.0 * arg)
        + a6 * cos(6.0 * arg);
    return w;
}

static void impulse_halfband (double* h, int N)
{
    assert (N % 2 == 1);
    int M = (N - 1) / 2;
    int i = 0, k = 0;
    double sinc = 0.0;
    double omega_c = PI / 2.0;
    for (i = 0; i < N; i++)
    {
        k = i - M;
        if (k == 0)           h[i] = 0.5;
        else if (abs(k) % 2 == 0)  h[i] = 0.0;
        else
        {
            sinc = sin (omega_c * (double)k) / (PI * (double)k);
            h[i] = sinc * bh7 (i, N);
        }
    }
}

static __inline void hb_fold (complex_t* acc, const complex_t* pl, const complex_t* pr,
    const double* ph, int nt, int step)
{
    for (int t = 0; t < nt; t++)
    {
        double hval = ph[-2 * t];
        acc->i += (pl[step * t].i + pr[-step * t].i) * hval;
        acc->q += (pl[step * t].q + pr[-step * t].q) * hval;
    }
}

static void xhbres_dec (HBRES r)
{
    int n_out = 0;
    int L = r->L;
    int center = (r->N - 1) / 2;
    int nt = (center + 1) / 2;
    for (int i = 0; i < r->size; i++)
    {
        r->ring[r->ring_ptr] = r->ring[r->ring_ptr + L] = r->in[i];
        if (i % 2 == 1)
        {
            const complex_t* w = r->ring + r->ring_ptr + L;
            complex_t accum;
            accum.i = w[-center].i * r->h[center];
            accum.q = w[-center].q * r->h[center];
            hb_fold (&accum, w - (center - 1), w - (center + 1), r->h + center - 1, nt, 2);
            r->out[n_out++] = accum;
        }
        if (++r->ring_ptr >= L) r->ring_ptr = 0;
    }
}

static void xhbres_int (HBRES r)
{
    int n_out = 0;
    int L = r->L;
    int M = (r->N - 1) / 2;
    int nt = (M + 1) / 2;
    for (int i = 0; i < r->size; i++)
    {
        r->ring[r->ring_ptr] = r->ring[r->ring_ptr + L] = r->in[i];
        const complex_t* w = r->ring + r->ring_ptr + L;
        complex_t accum = { 0.0, 0.0 };
        hb_fold (&accum, w - (M - 1) / 2, w - (M + 1) / 2, r->h + M - 1, nt, 1);
        r->out[n_out++] = accum;
        r->out[n_out++] = w[-(M - 1) / 2];
        if (++r->ring_ptr >= L) r->ring_ptr = 0;
    }
}

void xHBResampler(HBResampler tData)
{
    if (tData->run)
    {
        for (uint32_t i = 0; i < tData->nStages; i++)
        {
            if (tData->rsmps[i].interp)
                xhbres_int(&(tData->rsmps[i]));
            else
                xhbres_dec(&(tData->rsmps[i]));
        }
        if (tData->gain != 1.0)
        {
            for (uint32_t k = 0; k < tData->outsize; k++)
            {
                tData->out[k].i *= tData->gain;
                tData->out[k].q *= tData->gain;
            }
        }
    }
    else if (tData->pfb)
        xresample(tData->pfb);
    else if (tData->in != tData->out)
        memcpy(tData->out, tData->in, tData->insize * sizeof(complex_t));
}

typedef struct _hbpair
{
    uint32_t inrate;
    uint32_t outrate;
    uint32_t nStages;
    uint32_t taps[7];
} hbpair;

static const hbpair hbpairs[] =
{
    { 6144000,  192000, 5, {  19,  23,  23,  35, 319 } },
    { 6144000,   96000, 6, {  19,  23,  23,  35,  35, 319 } },
    { 6144000,   48000, 7, {  19,  23,  23,  35,  35,  35, 319 } },
    { 3072000,  192000, 4, {  23,  23,  35, 319 } },
    { 3072000,   96000, 5, {  23,  23,  35,  35, 319 } },
    { 3072000,   48000, 6, {  23,  23,  35,  35,  35, 319 } },
    { 1536000,  192000, 3, {  27,  35, 319 } },
    { 1536000,   96000, 4, {  23,  35,  35, 319 } },
    { 1536000,   48000, 5, {  23,  35,  35,  35, 319 } },
    {  768000,  192000, 2, {  35, 319 } },
    {  768000,   96000, 3, {  35,  35, 319 } },
    {  768000,   48000, 4, {  35,  35,  35, 319 } },
    {  384000,  192000, 1, { 319 } },
    {  384000,   96000, 2, {  35, 319 } },
    {  384000,   48000, 3, {  35,  35, 319 } },
    {  192000,   96000, 1, { 319 } },
    {  192000,   48000, 2, {  35, 319 } },
    {   96000,   48000, 1, { 319 } },
    { 6144000,  384000, 4, {  23,  23,  35, 319 } },
    { 3072000,  384000, 3, {  27,  35, 319 } },
    { 1536000,  384000, 2, {  35, 319 } },
    {  768000,  384000, 1, { 319 } },
    {   48000,   96000, 1, { 319 } },
    {   48000,  192000, 2, { 319,  35 } },
    {   48000,  384000, 3, { 319,  35,  35 } },
    {   48000,  768000, 4, { 319,  35,  35,  35 } },
    {   48000, 1536000, 5, { 319,  35,  35,  35,  23 } },
    {   48000, 3072000, 6, { 319,  35,  35,  35,  23,  23 } },
    {   48000, 6144000, 7, { 319,  35,  35,  35,  23,  23,  19 } },
    {   96000,  192000, 1, { 319 } },
    {   96000,  384000, 2, { 319,  35 } },
    {   96000,  768000, 3, { 319,  35,  35 } },
    {   96000, 1536000, 4, { 319,  35,  35,  23 } },
    {   96000, 3072000, 5, { 319,  35,  35,  23,  23 } },
    {   96000, 6144000, 6, { 319,  35,  35,  23,  23,  19 } },
    {  192000,  384000, 1, { 319 } },
    {  192000,  768000, 2, { 319,  35 } },
    {  192000, 1536000, 3, { 319,  35,  27 } },
    {  192000, 3072000, 4, { 319,  35,  23,  23 } },
    {  192000, 6144000, 5, { 319,  35,  23,  23,  19 } },
    {  384000,  768000, 1, { 319 } },
    {  384000, 1536000, 2, { 319,  35 } },
    {  384000, 3072000, 3, { 319,  35,  27 } },
    {  384000, 6144000, 4, { 319,  35,  23,  23 } },
};

static void calc_HBResampler(HBResampler tData)
{
    const hbpair* pair = NULL;
    for (size_t k = 0; k < sizeof(hbpairs) / sizeof(hbpairs[0]); k++)
        if (hbpairs[k].inrate == tData->inrate && hbpairs[k].outrate == tData->outrate)
        {
            pair = &hbpairs[k];
            break;
        }
    if (pair)
    {
        tData->run = 1;
        tData->nStages = pair->nStages;
        for (uint32_t i = 0; i < pair->nStages; i++)
            tData->taps[i] = pair->taps[i];
        tData->nBuffs = pair->nStages - 1;
    }
    else
    {
        tData->run = 0;
        tData->nStages = 0;
        tData->taps[0] = 3;
        tData->nBuffs = 0;
        if (tData->inrate != tData->outrate)
            tData->pfb = create_resample(1, (int)tData->insize, (double*)(void*)tData->in,
                (double*)(void*)tData->out, (int)tData->inrate, (int)tData->outrate, 0.0, 0, tData->gain);
    }
    int interp = tData->outrate > tData->inrate;
    const int WINTYPE = 2;
    tData->outsize = interp ? tData->insize << tData->nStages : tData->insize >> tData->nStages;
    for (uint32_t i = 0; i < tData->nBuffs; i++)
    {
        if (interp)
            tData->bsize[i] = tData->insize << (i + 1);
        else
            tData->bsize[i] = tData->insize >> (i + 1);
    }
    for (uint32_t i = 0; i < tData->nBuffs; i++)
    {
        tData->buff[i] = (complex_t*)malloc0(tData->bsize[i] * sizeof(complex_t));
    }
    for (uint32_t i = 0; i < tData->nStages; i++)
    {
        if (i == 0)
        {
            tData->rsmps[i].in = tData->in;
            tData->rsmps[i].size = tData->insize;
        }
        else
        {
            tData->rsmps[i].in = tData->buff[i - 1];
            tData->rsmps[i].size = tData->bsize[i - 1];
        }
        if (i == tData->nStages - 1)
            tData->rsmps[i].out = tData->out;
        else 
            tData->rsmps[i].out = tData->buff[i];
        tData->rsmps[i].N = tData->taps[i];
        tData->rsmps[i].interp = interp;
        tData->rsmps[i].L = interp ? (tData->rsmps[i].N + 1) / 2 : tData->rsmps[i].N;
        tData->rsmps[i].ring_ptr = 0;
        tData->rsmps[i].ring = (complex_t *)malloc0(2 * tData->rsmps[i].L * sizeof(complex_t));
        tData->rsmps[i].h = (double*)malloc0(tData->rsmps[i].N * sizeof(double));
        if (WINTYPE == 1)
            impulse_halfband(tData->rsmps[i].h, tData->rsmps[i].N);
        else if (WINTYPE == 2)
        {
            double cheb_atten = 140.0;
            impulse_halfband_dcheb(tData->rsmps[i].h, tData->rsmps[i].N, cheb_atten);
        }
        if (interp)
            for (int k = 0; k < tData->rsmps[i].N; k++)
                tData->rsmps[i].h[k] *= 2.0;
    }
}

HBResampler create_HBResampler(uint32_t inrate, uint32_t outrate,
    uint32_t insize, complex_t* in, complex_t* out, double gain)
{
    HBResampler tData = (HBResampler)malloc0(sizeof(struct HBRESdata));
    if (!tData) return NULL;
    tData->inrate = inrate;
    tData->outrate = outrate;
    assert(insize % 2 == 0);
    tData->insize = insize;
    tData->in = in;
    tData->out = out;
    tData->gain = gain;
    calc_HBResampler(tData);
    return tData;
}

static void decalc_HBResampler(HBResampler tData)
{
    for (uint32_t i = 0; i < tData->nStages; i++)
    {
        _aligned_free(tData->rsmps[i].h);
        _aligned_free(tData->rsmps[i].ring);
    }
    for (uint32_t i = 0; i < tData->nBuffs; i++)
    {
        _aligned_free(tData->buff[i]);
    }
    if (tData->pfb)
    {
        destroy_resample(tData->pfb);
        tData->pfb = NULL;
    }
}

void destroy_HBResampler(HBResampler tData)
{
    decalc_HBResampler(tData);
    _aligned_free(tData);
}

void flush_HBResampler(HBResampler tData)
{
    for (uint32_t i = 0; i < tData->nStages; i++)
    {
        memset(tData->rsmps[i].ring, 0, 2 * tData->rsmps[i].L * sizeof(complex_t));
        tData->rsmps[i].ring_ptr = 0;
    }
    for (uint32_t i = 0; i < tData->nBuffs; i++)
    {
        memset(tData->buff[i], 0, tData->bsize[i] * sizeof(complex_t));
    }
    if (tData->pfb)
        flush_resample(tData->pfb);
}

void setBuffers_HBResampler(HBResampler tData, complex_t* in, complex_t* out)
{
    decalc_HBResampler(tData);
    tData->in = in;
    tData->out = out;
    calc_HBResampler(tData);
}

void setSize_HBResampler(HBResampler tData, uint32_t insize)
{
    decalc_HBResampler(tData);
    tData->insize = insize;
    calc_HBResampler(tData);
}

void setInRate_HBResampler(HBResampler tData, int inrate)
{
    decalc_HBResampler(tData);
    tData->inrate = inrate;
    calc_HBResampler(tData);
}

void setOutRate_HBResampler(HBResampler tData, int outrate)
{
    decalc_HBResampler(tData);
    tData->outrate = outrate;
    calc_HBResampler(tData);
}

