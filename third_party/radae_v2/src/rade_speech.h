/*---------------------------------------------------------------------------*\

  rade_speech.h

  Converts speech to the feature vectors rade_tx() takes and the feature
  vectors rade_rx() returns back to speech, and widens 16 kHz speech to
  48 kHz, without the caller needing Opus. The vocoders librade uses (LPCNet
  analysis, FARGAN synthesis, BBWENet) are built into it from a private copy
  of Opus; their state is kept behind opaque handles so it can change
  between librade releases without callers being rebuilt.

  This header doesn't need rade_api.h, or any Opus header.

  Added in API minor version 5 (rade_version() == 2, rade_version_minor() >= 5).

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

#ifndef __RADE_SPEECH__
#define __RADE_SPEECH__

#include <stdint.h>

/* Same definition as rade_api.h, so the two can be included in either order. */
// AETHER LOCAL DELTA (see AETHER_VENDORING.md) — static-link support on Win32.
// Upstream applies __declspec(dllexport|dllimport) __stdcall unconditionally on
// _WIN32. AetherSDR links RADE statically, where both are wrong: dllimport sends
// the linker looking for a DLL that does not exist, and __stdcall changes the
// calling convention out from under a static call. Neither shows up until the
// link step, where it reads as a mysterious missing symbol. This is NOT a MinGW
// quirk — MSVC, the only toolchain here since MinGW was retired 2026-10-17, has
// exactly the same problem, so the delta stays. Gated on RADE_BUILD_DLL so a DLL
// build still gets upstream behaviour. Same shape as the fix already carried in
// third_party/radae (V1).
//
// v2.0.0 note: rade.map does NOT retire this. That is a GNU ld version script,
// applied only on the `elseif(NOT WIN32)` branch of upstream's src/CMakeLists.txt
// ("Windows needs nothing here", upstream's own comment). It controls which
// symbols leave a shared object on ELF; it says nothing about dllimport or the
// calling convention on a static Windows link.
#if IS_BUILDING_RADE_API
#if defined(_WIN32) && defined(RADE_BUILD_DLL)
#define RADE_EXPORT __declspec(dllexport) __stdcall
#elif defined(_WIN32)
#define RADE_EXPORT  /* static lib — no dllexport/stdcall */
#else
#define RADE_EXPORT __attribute__((visibility("default")))
#endif // _WIN32
#else
#if defined(_WIN32) && defined(RADE_BUILD_DLL)
#define RADE_EXPORT __declspec(dllimport) __stdcall
#elif defined(_WIN32)
#define RADE_EXPORT
#else
#define RADE_EXPORT
#endif // _WIN32
#endif // IS_BUILDING_RADE_API

#ifdef __cplusplus
extern "C" {
#endif

/* Speech going into the encoder and coming out of the decoder is mono, at
   16 kHz, in frames of 10 ms. */
#define RADE_SPEECH_FRAME_SAMPLES 160

/* Floats per 10 ms frame: the vector rade_tx() consumes and rade_rx()
   produces (rade_n_features_in_out() is a whole number of these). */
#define RADE_SPEECH_NB_FEATURES   36

/* Bandwidth expansion: 16 kHz in, 48 kHz out, in frames of 10 or 20 ms. */
#define RADE_BWE_INPUT_SAMPLE_RATE  16000
#define RADE_BWE_OUTPUT_SAMPLE_RATE 48000
#define RADE_BWE_MAX_FRAME_SAMPLES  320
#define RADE_BWE_OUTPUT_PER_INPUT   3

/*
  All handles below are allocated and initialized by their _open() function,
  which isn't real-time safe. Every other function is: none allocates, locks
  or does I/O. A handle may be used from one thread at a time.
*/

/* ---- Speech -> features (LPCNet analysis) ---- */

typedef struct rade_speech_enc rade_speech_enc;

/* Returns NULL if there's no memory. */
RADE_EXPORT rade_speech_enc *rade_speech_enc_open(void);
RADE_EXPORT void rade_speech_enc_close(rade_speech_enc *enc);

/* Returns to the state _open() leaves it in, for the start of a new over. */
RADE_EXPORT void rade_speech_enc_reset(rade_speech_enc *enc);

/* Analyses one frame of speech. */
RADE_EXPORT void rade_speech_enc_frame(rade_speech_enc *enc,
                                       const int16_t pcm[RADE_SPEECH_FRAME_SAMPLES],
                                       float features[RADE_SPEECH_NB_FEATURES]);

/* ---- Features -> speech (FARGAN synthesis) ---- */

typedef struct rade_speech_dec rade_speech_dec;

/* Returns NULL if there's no memory. The synthesizer is primed with silence,
   so the first frame can be synthesized straight away. */
RADE_EXPORT rade_speech_dec *rade_speech_dec_open(void);
RADE_EXPORT void rade_speech_dec_close(rade_speech_dec *dec);

/* Returns to the state _open() leaves it in. */
RADE_EXPORT void rade_speech_dec_reset(rade_speech_dec *dec);

/* Synthesizes one frame of speech, nominally in [-1, 1]. Converting it to
   integer samples (and how to round and clip) is up to the caller. */
RADE_EXPORT void rade_speech_dec_frame(rade_speech_dec *dec,
                                       const float features[RADE_SPEECH_NB_FEATURES],
                                       float pcm[RADE_SPEECH_FRAME_SAMPLES]);

/* ---- Bandwidth expansion, 16 kHz -> 48 kHz (BBWENet) ---- */

typedef struct rade_bwe rade_bwe;

/* Returns NULL if there's no memory, or if this librade was built without
   bandwidth expansion. */
RADE_EXPORT rade_bwe *rade_bwe_open(void);
RADE_EXPORT void rade_bwe_close(rade_bwe *bwe);

/* Returns to the state _open() leaves it in. */
RADE_EXPORT void rade_bwe_reset(rade_bwe *bwe);

/* Expands n_in samples (160 or 320) of 16 kHz speech into
   n_in * RADE_BWE_OUTPUT_PER_INPUT samples at 48 kHz. Returns the number of
   samples written to out, or -1 (writing nothing) if n_in isn't 160 or 320. */
RADE_EXPORT int rade_bwe_process(rade_bwe *bwe, const int16_t *in, int n_in, int16_t *out);

#ifdef __cplusplus
}
#endif

#endif /* __RADE_SPEECH__ */
