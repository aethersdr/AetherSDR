/* aether_cfc.c -- WDSP's CFC (upstream/cfcomp.c) as a standalone block.

cfcomp.c's TXA properties (SetTXACFCOMPprofile, SetTXACFCOMPPrecomp,
SetTXACFCOMPPeqRun, SetTXACFCOMPPrePeq, GetTXACFCOMPDisplayCompression)
reach the object through txa[channel]; AetherSDR patch 28 adds the same
controls on the object itself (see AETHERSDR-PATCHES.md).

This file is part of AetherSDR. GPL-2.0-or-later, as WDSP. */

#include "aether_wdsp_cfc.h"

#include "comm.h"

#include <math.h>

struct AetherCfc {
    CFCOMP cfc;
    double* buffer;
    double* binDb; /* getCompression_cfcomp's per-bin dB */
    double* binPower; /* getInput_cfcomp's */
    int sampleRate;
    int bins;
    int blockSize;
    int fftSize;
};

/* create_txa()'s profile. The caller sets its own straight after. */
static double kDefaultF[5] = {200.0, 1000.0, 2000.0, 3000.0, 4000.0};
static double kDefaultG[5] = {0.0, 5.0, 10.0, 10.0, 5.0};
static double kDefaultE[5] = {7.0, 7.0, 7.0, 7.0, 7.0};

AetherCfc* aether_cfc_create(int fftSize, int blockSize, int sampleRate)
{
    /* cfcomp's overlap is 4, so the frame hop is fftSize / 4. */
    if (fftSize < 64 || (fftSize & (fftSize - 1)) != 0 || blockSize < 1
        || blockSize > fftSize || sampleRate <= 0) {
        return NULL;
    }
    AetherCfc* a = (AetherCfc*)malloc0(sizeof(AetherCfc));
    if (!a) {
        return NULL;
    }
    a->blockSize = blockSize;
    a->fftSize = fftSize;
    a->sampleRate = sampleRate;
    a->buffer = (double*)malloc0((size_t)blockSize * sizeof(complex));
    if (!a->buffer) {
        _aligned_free(a);
        return NULL;
    }
    /* run 1, position 0 and post-EQ off; window, method and the meter time
       constants are create_txa()'s. */
    a->cfc = create_cfcomp(1, 0, 0, blockSize, a->buffer, a->buffer, fftSize, 4,
                           sampleRate, 1, 0, 5, 5, 0.0, 0.0, kDefaultF, kDefaultG,
                           kDefaultF, kDefaultE, 0.25, 0.50);
    if (!a->cfc) {
        _aligned_free(a->buffer);
        _aligned_free(a);
        return NULL;
    }
    a->bins = getMsize_cfcomp(a->cfc);
    a->binDb = (double*)malloc0((size_t)a->bins * sizeof(double));
    a->binPower = (double*)malloc0((size_t)a->bins * sizeof(double));
    if (!a->binDb || !a->binPower) {
        destroy_cfcomp(a->cfc);
        _aligned_free(a->binPower);
        _aligned_free(a->binDb);
        _aligned_free(a->buffer);
        _aligned_free(a);
        return NULL;
    }
    return a;
}

void aether_cfc_destroy(AetherCfc* a)
{
    if (!a) {
        return;
    }
    destroy_cfcomp(a->cfc);
    _aligned_free(a->binPower);
    _aligned_free(a->binDb);
    _aligned_free(a->buffer);
    _aligned_free(a);
}

int aether_cfc_block_size(const AetherCfc* a)
{
    return a ? a->blockSize : 0;
}

int aether_cfc_fft_size(const AetherCfc* a)
{
    return a ? a->fftSize : 0;
}

double* aether_cfc_buffer(AetherCfc* a)
{
    return a ? a->buffer : NULL;
}

void aether_cfc_process(AetherCfc* a)
{
    if (a) {
        xcfcomp(a->cfc, 0);
    }
}

void aether_cfc_flush(AetherCfc* a)
{
    if (a) {
        flush_cfcomp(a->cfc);
        memset(a->buffer, 0, (size_t)a->blockSize * sizeof(complex));
    }
}

int aether_cfc_set_profile(AetherCfc* a, int count, const double* hz,
                           const double* compDb, const double* eqDb)
{
    /* setProfile_cfcomp ignores what it cannot use; say so here. cfcomp
       holds up to 256 frequencies (create_cfcomp's max_freqs). */
    if (!a || !hz || !compDb || !eqDb || count < 1 || count > 256) {
        return 0;
    }
    for (int i = 0; i < count; i++) {
        if (!isfinite(hz[i]) || !isfinite(compDb[i]) || !isfinite(eqDb[i])) {
            return 0;
        }
    }
    /* It copies the arrays and never writes through them. */
    setProfile_cfcomp(a->cfc, count, (double*)hz, (double*)compDb, (double*)eqDb);
    return 1;
}

void aether_cfc_set_precomp_db(AetherCfc* a, double db)
{
    if (a) {
        setPrecomp_cfcomp(a->cfc, db);
    }
}

void aether_cfc_set_post_eq(AetherCfc* a, int enabled)
{
    if (a) {
        setPeqRun_cfcomp(a->cfc, enabled ? 1 : 0);
    }
}

void aether_cfc_set_post_gain_db(AetherCfc* a, double db)
{
    if (a) {
        setPrePeq_cfcomp(a->cfc, db);
    }
}

/* Sampling one bin per point misses a tone between points, so each point
   shows the most compression across the bins nearest it, as 2.2.0's
   GetTXACFCOMPDisplayCompression does for its 1025 points. */
int aether_cfc_compression_db(AetherCfc* a, float* out, int points)
{
    if (!a || !out || points < 2 || !getCompression_cfcomp(a->cfc, a->binDb, a->bins)) {
        return 0;
    }
    const long long lastBin = a->bins - 1;
    for (int i = 0; i < points; i++) {
        /* Bins nearer this point than its neighbours. */
        int from = (int)(((2LL * i - 1) * lastBin) / (2LL * (points - 1)));
        int to = (int)(((2LL * i + 1) * lastBin) / (2LL * (points - 1)));
        if (from < 0) {
            from = 0;
        }
        if (to > lastBin) {
            to = (int)lastBin;
        }
        double most = 0.0;
        for (int j = from; j <= to; j++) {
            if (a->binDb[j] > most) {
                most = a->binDb[j];
            }
        }
        out[i] = (float)most;
    }
    return 1;
}

int aether_cfc_live_bands(AetherCfc* a, double lowHz, double highHz, float* inputDb,
                          float* compressionDb, int points)
{
    if (!a || !inputDb || !compressionDb || points < 2 || !(lowHz > 0.0) || !(highHz > lowHz)
        || !getInput_cfcomp(a->cfc, a->binPower, a->bins)) {
        return 0;
    }
    const double binHz = (double)a->sampleRate / a->fftSize;
    const double step = pow(highHz / lowHz, 1.0 / (points - 1));
    const double half = sqrt(step);
    double centerHz = lowHz;
    for (int i = 0; i < points; i++, centerHz *= step) {
        const double center = centerHz / binHz;
        if (center > a->bins - 1) {
            inputDb[i] = -120.0f;
            compressionDb[i] = 0.0f;
            continue;
        }
        /* The bins nearer this point than its neighbors. */
        const int from = (int)ceil(center / half);
        int to = (int)floor(center * half);
        if (to < from) {
            /* None: between two bins. */
            const int below = (int)center;
            const double part = center - below;
            const double lowDb = 10.0 * log10(fmax(a->binPower[below], 1e-12));
            const double highDb = 10.0 * log10(fmax(a->binPower[below + 1], 1e-12));
            inputDb[i] = (float)(lowDb + part * (highDb - lowDb));
            compressionDb[i] =
                (float)fmax(a->binDb[below] + part * (a->binDb[below + 1] - a->binDb[below]), 0.0);
            continue;
        }
        if (to > a->bins - 1) {
            to = a->bins - 1;
        }
        double power = 1e-12;
        double most = 0.0;
        for (int j = from; j <= to; j++) {
            if (a->binPower[j] > power) {
                power = a->binPower[j];
            }
            if (a->binDb[j] > most) {
                most = a->binDb[j];
            }
        }
        inputDb[i] = (float)(10.0 * log10(power));
        compressionDb[i] = (float)most;
    }
    return 1;
}
