/*---------------------------------------------------------------------------*\

  rade_speech.c

  The vocoders behind rade_speech.h, wrapped around librade's private copy
  of Opus.

\*---------------------------------------------------------------------------*/

/*
  Copyright (C) 2026 Mooneer Salem

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions
  are met:

  - Redistributions of source code must retain the above copyright
  notice, this list of conditions and the following disclaimer.

  - Redistributions in binary form must reproduce the above copyright
  notice, this list of conditions and the following disclaimer in the
  documentation and/or other materials provided with the distribution.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
  ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
  A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR
  CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
  EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
  PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
  PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
  LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
  NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
  SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

*/

#include "config.h"

#include <stdlib.h>
#include <string.h>

#include "rade_speech.h"

#include "arch.h"
#include "cpu_support.h"
#include "lpcnet.h"
#include "fargan.h"
#ifdef ENABLE_OSCE_BWE
#include "osce.h"
#endif

/* The public sizes are promises to callers; hold the vocoders to them. */
#if RADE_SPEECH_FRAME_SAMPLES != LPCNET_FRAME_SIZE
#error "RADE_SPEECH_FRAME_SAMPLES doesn't match the LPCNet frame size"
#endif
#if RADE_SPEECH_NB_FEATURES != NB_TOTAL_FEATURES
#error "RADE_SPEECH_NB_FEATURES doesn't match the LPCNet feature vector"
#endif
#if RADE_SPEECH_FRAME_SAMPLES != FARGAN_FRAME_SIZE
#error "RADE_SPEECH_FRAME_SAMPLES doesn't match the FARGAN frame size"
#endif

/* ---- Speech -> features ---- */

struct rade_speech_enc {
    LPCNetEncState *st;
    int arch;
};

rade_speech_enc *rade_speech_enc_open(void)
{
    rade_speech_enc *enc = (rade_speech_enc *)calloc(1, sizeof(*enc));
    if (enc == NULL) return NULL;

    enc->st = lpcnet_encoder_create();
    if (enc->st == NULL)
    {
        free(enc);
        return NULL;
    }
    enc->arch = opus_select_arch();
    return enc;
}

void rade_speech_enc_close(rade_speech_enc *enc)
{
    if (enc == NULL) return;
    lpcnet_encoder_destroy(enc->st);
    free(enc);
}

void rade_speech_enc_reset(rade_speech_enc *enc)
{
    lpcnet_encoder_init(enc->st);
}

void rade_speech_enc_frame(rade_speech_enc *enc,
                           const int16_t pcm[RADE_SPEECH_FRAME_SAMPLES],
                           float features[RADE_SPEECH_NB_FEATURES])
{
    lpcnet_compute_single_frame_features(enc->st, pcm, features, enc->arch);
}

/* ---- Features -> speech ---- */

struct rade_speech_dec {
    FARGANState st;
};

/* FARGAN needs FARGAN_CONT_SAMPLES of speech, and the features for the frames
   around them, before it can synthesize. A decoder starts from silence, as
   freedv-gui's always has. */
static void rade_speech_dec_prime(rade_speech_dec *dec)
{
    float pcm0[FARGAN_CONT_SAMPLES] = {0};
    float features0[5 * NB_TOTAL_FEATURES] = {0};

    fargan_init(&dec->st);
    fargan_cont(&dec->st, pcm0, features0);
}

rade_speech_dec *rade_speech_dec_open(void)
{
    rade_speech_dec *dec = (rade_speech_dec *)calloc(1, sizeof(*dec));
    if (dec == NULL) return NULL;

    rade_speech_dec_prime(dec);
    return dec;
}

void rade_speech_dec_close(rade_speech_dec *dec)
{
    free(dec);
}

void rade_speech_dec_reset(rade_speech_dec *dec)
{
    rade_speech_dec_prime(dec);
}

void rade_speech_dec_frame(rade_speech_dec *dec,
                           const float features[RADE_SPEECH_NB_FEATURES],
                           float pcm[RADE_SPEECH_FRAME_SAMPLES])
{
    fargan_synthesize(&dec->st, pcm, features);
}

/* ---- Bandwidth expansion ---- */

#ifdef ENABLE_OSCE_BWE

struct rade_bwe {
    OSCEModel model;
    silk_OSCE_BWE_struct st;
    int arch;
};

rade_bwe *rade_bwe_open(void)
{
    rade_bwe *bwe = (rade_bwe *)calloc(1, sizeof(*bwe));
    if (bwe == NULL) return NULL;

    bwe->arch = opus_select_arch();

    /* The weights are built in, so this only sets up the model's layers
       (no allocation, nothing to fail on). It's done once: the model has no
       state of its own, so resetting needs only the BWE state below. */
    osce_load_models(&bwe->model, NULL, bwe->arch);
    osce_bwe_reset(&bwe->st);
    return bwe;
}

void rade_bwe_close(rade_bwe *bwe)
{
    free(bwe);
}

void rade_bwe_reset(rade_bwe *bwe)
{
    osce_bwe_reset(&bwe->st);
}

int rade_bwe_process(rade_bwe *bwe, const int16_t *in, int n_in, int16_t *out)
{
    /* osce_bwe() only asserts this, and assertions are compiled out of
       release builds. */
    if (n_in != 160 && n_in != 320) return -1;

    /* osce_bwe() only reads its input; it isn't declared const. */
    osce_bwe(&bwe->model, &bwe->st, out, (opus_int16 *)in, n_in, bwe->arch);
    return n_in * RADE_BWE_OUTPUT_PER_INPUT;
}

#else /* ENABLE_OSCE_BWE */

rade_bwe *rade_bwe_open(void) { return NULL; }
void rade_bwe_close(rade_bwe *bwe) { (void)bwe; }
void rade_bwe_reset(rade_bwe *bwe) { (void)bwe; }
int rade_bwe_process(rade_bwe *bwe, const int16_t *in, int n_in, int16_t *out)
{
    (void)bwe; (void)in; (void)n_in; (void)out;
    return -1;
}

#endif /* ENABLE_OSCE_BWE */
