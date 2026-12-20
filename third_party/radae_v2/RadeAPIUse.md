# RADE API Usage

This document describes the public C API of the Radio Autoencoder (RADE)
library, declared in two headers:

- [src/rade_api.h](src/rade_api.h), the modem. It exposes a single context
  that contains one transmitter (Tx) and one receiver (Rx), and supports both
  RADE V1 and RADE V2 via the `RADE_MODE_V2` flag.
- [src/rade_speech.h](src/rade_speech.h), the vocoders that turn speech into
  the features the modem carries and back, and widen 16 kHz speech to 48 kHz
  (see [Speech and features](#speech-and-features-rade_speechh)).

Both are installed in `<includedir>/rade` and need no other header: the
vocoders come from a copy of Opus linked privately into librade, so callers
don't need Opus. librade exports only the functions these headers declare.

All functions are declared `extern "C"` so the library can be used from both C
and C++. On Windows the symbols are exported/imported via `__declspec` and use
the `__stdcall` calling convention (handled automatically by the
`RADE_EXPORT` macro).

---

## Concepts and conventions

- **Complex samples** — IQ samples are passed as arrays of `RADE_COMP`, a
  single-precision complex type:

  ```c
  typedef struct {
    float real;
    float imag;
  } RADE_COMP;
  ```

- **Sample rates** — two fixed rates are defined:

  | Macro | Value | Meaning |
  | --- | --- | --- |
  | `RADE_MODEM_SAMPLE_RATE` | 8000 | modem (IQ) waveform sample rate |
  | `RADE_SPEECH_SAMPLE_RATE` | 16000 | speech sample rate |

- **Features** — the API operates on FARGAN vocoder *feature* vectors rather
  than speech audio. `rade_tx()` accepts features and produces modem IQ samples;
  `rade_rx()` accepts modem IQ samples and produces features. The caller
  converts speech to features (Tx) and synthesises speech from features (Rx)
  with the functions in `rade_speech.h`. A frame of features is
  `RADE_SPEECH_NB_FEATURES` (36) floats for 10 ms of speech, and
  `rade_n_features_in_out()` is a whole number of frames.

- **Soft-decision bits** — aux text channel bits (V1 EOO bits, V2 BPSK data
  symbols) are represented as floats in `+1.0` / `-1.0` form (i.e. *not* `1`/`0`).

- **Single context** — this version supports a single `struct rade` context,
  with exactly one Tx and one Rx inside it.

---

## Scaling to 16 bits

`RADE_COMP`/feature values are nominal `+/-1.0` peak float — but *nominal*
only: the signal occasionally exceeds `1.0` (RADE V2's target RMS is `~0.707`
at `~3dB` PAPR, so brief peaks above `1.0` are expected, not a bug). Scaling
naively by `32768.0` when converting to/from 16-bit PCM (WAV files, sound
cards, most radio audio interfaces) leaves no headroom for those peaks and
will clip them. `rade_tx_wav.c` instead defines:

```c
#define TX_SCALE 16384.0f   /* nominal 1.0 -> 16384, 6dB of headroom to 32767 */
```

On the Rx side, the scale factor depends on what you're feeding `rade_rx()`:

- **Genuine complex IQ** (both real and imaginary from the Tx side survived
  the channel) — use the algebraic inverse, `1.0f / TX_SCALE` (`~6.10E-5`).
- **Real-only signal** (e.g. a real SSB radio's mono audio output, with the
  imaginary/quadrature component unavailable or reconstructed some other
  way) — typically needs roughly double the canonical inverse (`~1.22E-4`),
  since only half of the complex signal's dynamic range is present in a
  real-valued capture. The exact factor depends on how you reconstruct IQ
  from the real signal (e.g. a Hilbert transform may have its own inherent
  gain) — verify empirically for your specific method rather than assuming
  this number applies unchanged.

Either way, don't chase exact calibration: [`rade_rx_set_agc()`](#v2-input-agc)
(on by default for V2) corrects residual level mismatches at the Rx input
within `+/-20dB` (`0.1x`-`10x`), so landing in the right ballpark is
sufficient. `1.22E-4` is the real-signal value already validated against real
hardware-in-the-loop (OTC) testing in `ota_test.sh`/`rx2.py`.

---

## Initialization and lifecycle

### `void rade_initialize(void)`

Must be called **before any other RADE function**. Initializes internal
library state.

### `void rade_finalize(void)`

Call when finished with RADE to release library-level resources.

### `struct rade *rade_open(char model_file[], int flags)`

Creates and returns a RADE context. `model_file` is used for user supplied models, set to "" for normal use (built-in weights). `flags` is a bitwise OR of:

| Flag | Value | Meaning |
| --- | --- | --- |
| `RADE_USE_C_ENCODER` | `0x1` | use the C encoder implementation |
| `RADE_USE_C_DECODER` | `0x2` | use the C decoder implementation |
| `RADE_FOFF_TEST` | `0x4` | frequency-offset test mode (developers only) |
| `RADE_VERBOSE_0` | `0x8` | quiet — suppress all per-frame status output |
| `RADE_MODE_V2` | `0x10` | select RADE V2 (default is V1) |
| `RADE_VERBOSE_TERSE` | `0x20` | terse per-frame status (state, sig, f_off, snr, eoo) |
| `RADE_VERBOSE_FULL` | `0x40` | full per-frame status (all diagnostic fields) |

Returns a pointer to a `struct rade` context, used in all subsequent calls.

### `void rade_close(struct rade *r)`

Closes and frees a context previously returned by `rade_open()`.

### `int rade_version(void)`

Returns the major API version — incremented on breaking changes.

### `int rade_version_minor(void)`

Returns the minor API version — incremented on non-breaking additions.

### The `struct rade` context

`rade_api.h` only declares `struct rade`; its layout belongs to the library,
changes between releases, and isn't part of the API or ABI. Use it only
through the pointer `rade_open()` returns. Neither public header (`rade_api.h`,
`rade_speech.h`) needs Opus or any of rade's internal headers.

---

## Sizing helpers

Use these to size the arrays you pass to the Tx/Rx functions. They depend on
the context configuration, so call them after `rade_open()`.

| Function | Returns |
| --- | --- |
| `int rade_n_tx_out(struct rade *r)` | number of `RADE_COMP` samples produced per `rade_tx()` call |
| `int rade_n_tx_eoo_out(struct rade *r)` | number of `RADE_COMP` samples produced by `rade_tx_eoo()` — V1 only |
| `int rade_nin_max(struct rade *r)` | maximum number of input samples ever required by `rade_rx()` (use for buffer allocation) |
| `int rade_n_features_in_out(struct rade *r)` | number of feature floats per Tx input frame / Rx output frame |
| `int rade_n_eoo_bits(struct rade *r)` | number of EOO soft-decision bits — V1 only |

---

## Transmit (Tx)

### `int rade_tx(struct rade *r, RADE_COMP tx_out[], float features_in[])`

Encodes one frame of input `features_in[]` into modem IQ samples written to
`tx_out[]`.

- `features_in[]` must hold `rade_n_features_in_out(r)` floats.
- `tx_out[]` must have room for `rade_n_tx_out(r)` `RADE_COMP` samples.
- Returns the number of `RADE_COMP` samples written to `tx_out[]`.

> Note: the API operates on feature vectors. Convert speech to features with
> `rade_speech_enc_frame()`, and features back to speech with
> `rade_speech_dec_frame()` (see [Speech and features](#speech-and-features-rade_speechh)).

### `void rade_tx_set_eoo_bits(struct rade *r, float eoo_bits[])` — V1 only (aux text channel)

Sets the EOO bits to be embedded in the End-of-Over frame. `eoo_bits[]` must
contain `rade_n_eoo_bits(r)` floats in `+1.0` / `-1.0` form (not `1`/`0`).
Text encoding (callsign, grid square, etc.) is the responsibility of the caller's
text stack above this API.

### `int rade_tx_eoo(struct rade *r, RADE_COMP tx_eoo_out[])` — V1 only (aux text channel)

Generates the final End-of-Over frame at the end of an over. `tx_eoo_out[]`
must have room for `rade_n_tx_eoo_out(r)` `RADE_COMP` samples. Returns the
number of `RADE_COMP` samples written.

### V2: BPSK data symbol

#### `void rade_tx_set_data_symbol(struct rade *r, float symbol)`

Sets the BPSK data symbol to be transmitted in the next modem frame.
`symbol` must be `+1.0` or `-1.0`. Call this before each `rade_tx()` to
stream one bit per frame (~25 bits/s auxiliary channel).

---

## Receive (Rx)

### `int rade_nin(struct rade *r)`

Returns the number of input IQ samples to place into `rx_in[]` for the **next**
call to `rade_rx()`. This value can vary between calls (timing tracking), so
call `rade_nin()` before every `rade_rx()` call. Size your `rx_in[]` buffer
using `rade_nin_max()`.

### `int rade_rx(struct rade *r, float features_out[], int *has_eoo_out, float eoo_out[], RADE_COMP rx_in[])`

Processes `rade_nin(r)` input IQ samples from `rx_in[]`.

- `features_out[]`: receives decoded feature floats; size it with
  `rade_n_features_in_out(r)`.
- `has_eoo_out`: set to 1 when an End-of-Over was detected in this call, otherwise 0.
  V1: `eoo_out[]` then contains valid EOO soft-decision bits (aux text channel).
  V2: end of over only (V2 has no EOO data). May be `NULL` if not needed.
- `eoo_out[]`: V1 only (aux text channel) — receives EOO soft-decision bits from
  the QPSK symbols in `...IQIQI...` order; size it with `rade_n_eoo_bits(r)`.
  Pass `NULL` for V2.
- `rx_in[]`: input IQ samples (`rade_nin(r)` of them). V2: a block containing NaN,
  Inf or absurdly large samples is discarded (treated as silence, a short dropout),
  so the receiver keeps working.

Returns non-zero if `features_out[]` contains valid output; the returned value
is the number of feature samples written to `features_out[]`.

### `int rade_sync(struct rade *r)`

Returns non-zero when the receiver is currently in sync.

### `float rade_freq_offset(struct rade *r)`

Returns the current frequency offset of the received signal. Valid only when
`rade_sync(r) != 0`.

### `float rade_snrdB_3k_est(struct rade *r)`

Returns the current SNR estimate in dB (3 kHz noise bandwidth) of the received
signal as a float. Valid only when `rade_sync(r) != 0`.

### `float rade_clock_offset_ppm(struct rade *r)`

V2 only: returns the Tx/Rx sample clock offset in ppm estimated by the
receiver's timing loop, positive when the Rx sample clock is faster than the
Tx. Updated while `rade_sync(r) != 0` and takes about 30 seconds to settle
after acquisition (accuracy of a few ppm at high SNR, about +/-10 ppm at low
SNR on fading channels). The value is held after sync is lost (e.g. at the end
of an over) so it can be read afterwards, and is reset on the next acquisition.

V2 is specified for no significant loss at +/-125 ppm, and will sync and
decode (with some loss) up to +/-250 ppm, where the estimate saturates. An
offset beyond +/-125 ppm usually indicates out of spec sound card or radio
hardware, and is a useful thing to display to users. Note the estimate is the
combined offset of both stations. Returns 0 for V1.

### `int rade_mistune(struct rade *r)`

V2 only: tuning indicator, intended for a "tune up/down" style display.

The V2 receiver can only correct frequency offsets within +/-31.25 Hz (half the
62.5 Hz carrier spacing). A larger offset would make the receiver sync with
every carrier shifted by one and play garbled speech, so offsets from
+/-31.25 Hz up to about +/-94 Hz are detected and the receiver does not sync.
While this is happening `rade_mistune()` returns:

| Value | Meaning |
| --- | --- |
| `+1` | received signal is too high in (audio) frequency |
| `-1` | received signal is too low in (audio) frequency |
| `0`  | no indication: no signal, in sync, or not enough evidence yet |

An indication typically appears about 1.5 s after the signal starts (longer on
slow fades), and is held for about 2 s after the last failed sync attempt.
Once the operator has tuned the signal back within range the receiver syncs
normally and the indication clears. For an SSB radio on USB, an audio
frequency that is too high is corrected by tuning the receiver up; on LSB by
tuning down. Offsets of two or more carriers (beyond about +/-94 Hz) are not
detected. Returns 0 for V1. Added in API minor version 4.

### `void rade_set_disable_unsync(struct rade *r, float seconds)`

Test mode: disables the unsync mechanism for the given number of seconds
(`0` = disabled, i.e. normal unsync behavior).

### V2: BPSK data symbol

#### `float rade_rx_get_data_symbol(struct rade *r)`

Returns the soft-decision BPSK data symbol received in the last modem frame.
Valid after `rade_rx()` returns a value greater than zero. Positive values
indicate a `+1` bit, negative values indicate a `-1` bit.

### V2: input AGC

#### `void rade_rx_set_agc(struct rade *r, int enable)`

Enables/disables the Rx input AGC — **on by default**. AGC normalises the RMS
level of incoming `rx_in[]` samples to compensate for Tx/Rx gain-staging
mismatches; without it, decode quality is sensitive to input level (see
[Scaling to 16 bits](#scaling-to-16-bits)). Effective correction range is
`+/-20dB` around the nominal Rx level of `1.0` — pass `enable = 0` to disable
(e.g. to characterise raw level sensitivity), `1` to re-enable.

---

## Speech and features (`rade_speech.h`)

Added in API minor version 5 (`rade_version() == 2`, `rade_version_minor() >= 5`).
This header doesn't need `rade_api.h`; include it on its own or alongside it.

| Macro | Value | Meaning |
| --- | --- | --- |
| `RADE_SPEECH_FRAME_SAMPLES` | 160 | samples in a frame of speech (10 ms at 16 kHz) |
| `RADE_SPEECH_NB_FEATURES` | 36 | floats in a frame of features |
| `RADE_BWE_INPUT_SAMPLE_RATE` | 16000 | bandwidth expansion input rate |
| `RADE_BWE_OUTPUT_SAMPLE_RATE` | 48000 | bandwidth expansion output rate |
| `RADE_BWE_MAX_FRAME_SAMPLES` | 320 | largest input frame for bandwidth expansion (20 ms) |
| `RADE_BWE_OUTPUT_PER_INPUT` | 3 | output samples per input sample |

There are three kinds of handle, each opaque, with the same four calls:

| Handle | Does | Open / close / reset | Per frame |
| --- | --- | --- | --- |
| `rade_speech_enc` | speech → features (LPCNet analysis) | `rade_speech_enc_open/close/reset` | `rade_speech_enc_frame` |
| `rade_speech_dec` | features → speech (FARGAN synthesis) | `rade_speech_dec_open/close/reset` | `rade_speech_dec_frame` |
| `rade_bwe` | 16 kHz → 48 kHz (BBWENet) | `rade_bwe_open/close/reset` | `rade_bwe_process` |

- **Real time:** `_open()` allocates and sets up the handle, so call it ahead
  of time. Every other call is real-time safe: none allocates, locks or does
  I/O.
- **Threads:** a handle may be used from one thread at a time. Separate
  handles are independent.
- **Reset:** `_reset()` returns a handle to the state `_open()` left it in,
  e.g. at the start of each over, without allocating.
- **`_close()`** accepts `NULL`.

### `rade_speech_enc *rade_speech_enc_open(void)`

Returns an encoder, or `NULL` if there's no memory.

### `void rade_speech_enc_frame(rade_speech_enc *enc, const int16_t pcm[160], float features[36])`

Analyses one frame of 16 kHz mono speech into one frame of features. Fill
`rade_n_features_in_out(r) / RADE_SPEECH_NB_FEATURES` frames, one after
another, before each `rade_tx()`.

### `rade_speech_dec *rade_speech_dec_open(void)`

Returns a decoder, or `NULL` if there's no memory. FARGAN needs some past
speech before it can synthesise; the decoder is primed with silence, so the
first frame can be synthesised straight away. `rade_speech_dec_reset()`
primes it again.

### `void rade_speech_dec_frame(rade_speech_dec *dec, const float features[36], float pcm[160])`

Synthesises one frame of 16 kHz speech from one frame of features, such as
each `RADE_SPEECH_NB_FEATURES` floats `rade_rx()` returns. The output is
nominally in `[-1, 1]`; converting it to integers (scaling, rounding and
clipping) is up to the caller.

### `rade_bwe *rade_bwe_open(void)`

Returns a bandwidth expander, or `NULL` if there's no memory or this librade
was built without bandwidth expansion (Opus's OSCE). Treat `NULL` as "play the
16 kHz speech as it is".

### `int rade_bwe_process(rade_bwe *bwe, const int16_t *in, int n_in, int16_t *out)`

Widens `n_in` samples of 16 kHz speech (160 or 320, i.e. 10 or 20 ms) into
`n_in * RADE_BWE_OUTPUT_PER_INPUT` samples at 48 kHz in `out[]`, and returns
that count. Returns -1 and writes nothing if `n_in` is any other length.

### Example: speech in, speech out

```c
#include "rade_api.h"
#include "rade_speech.h"

rade_speech_enc *enc = rade_speech_enc_open();
rade_speech_dec *dec = rade_speech_dec_open();
rade_bwe        *bwe = rade_bwe_open();          /* NULL: no bandwidth expansion */

int frames = rade_n_features_in_out(r) / RADE_SPEECH_NB_FEATURES;

/* Tx: frames x 10 ms of speech -> one rade_tx() */
for (int f = 0; f < frames; f++) {
    int16_t pcm[RADE_SPEECH_FRAME_SAMPLES];
    read_speech_16k(pcm, RADE_SPEECH_FRAME_SAMPLES);
    rade_speech_enc_frame(enc, pcm, &features_in[f * RADE_SPEECH_NB_FEATURES]);
}
rade_tx(r, tx_out, features_in);

/* Rx: each frame rade_rx() returns -> 10 ms of speech */
int nout = rade_rx(r, features_out, &has_eoo, NULL, rx_in);
for (int i = 0; i < nout; i += RADE_SPEECH_NB_FEATURES) {
    float   speech[RADE_SPEECH_FRAME_SAMPLES];
    int16_t pcm[RADE_SPEECH_FRAME_SAMPLES];
    rade_speech_dec_frame(dec, &features_out[i], speech);
    for (int j = 0; j < RADE_SPEECH_FRAME_SAMPLES; j++) {
        float v = speech[j] * 32767.0f;
        pcm[j] = (int16_t)(v > 32767.0f ? 32767.0f : v < -32767.0f ? -32767.0f : v);
    }
    if (bwe) {
        int16_t wide[RADE_SPEECH_FRAME_SAMPLES * RADE_BWE_OUTPUT_PER_INPUT];
        int n = rade_bwe_process(bwe, pcm, RADE_SPEECH_FRAME_SAMPLES, wide);
        play_speech_48k(wide, n);
    } else {
        play_speech_16k(pcm, RADE_SPEECH_FRAME_SAMPLES);
    }
}

/* At the start of each over */
rade_speech_enc_reset(enc);
rade_speech_dec_reset(dec);
if (bwe) rade_bwe_reset(bwe);

/* When done */
rade_bwe_close(bwe);
rade_speech_dec_close(dec);
rade_speech_enc_close(enc);
```

---

## Typical usage

### RADE V1 transmit loop

```c
rade_initialize();
struct rade *r = rade_open("", RADE_VERBOSE_0);

int n_features = rade_n_features_in_out(r);
int n_tx       = rade_n_tx_out(r);

float     features_in[n_features];
RADE_COMP tx_out[n_tx];

/* optional: set EOO bits from your text stack before the end of over */
/* rade_tx_set_eoo_bits(r, eoo_bits); */

while (have_more_speech()) {
    fill_features(features_in);                  /* rade_speech_enc_frame() per 10 ms */
    int nout = rade_tx(r, tx_out, features_in);
    send_iq(tx_out, nout);                       /* to the radio */
}

/* optional: transmit End-of-Over frame (aux text channel) */
/* RADE_COMP eoo_out[rade_n_tx_eoo_out(r)];
   int neoo = rade_tx_eoo(r, eoo_out);
   send_iq(eoo_out, neoo); */

rade_close(r);
rade_finalize();
```

### RADE V1 receive loop

```c
rade_initialize();
struct rade *r = rade_open("", RADE_VERBOSE_0);

int n_features = rade_n_features_in_out(r);
int n_eoo      = rade_n_eoo_bits(r);

RADE_COMP rx_in[rade_nin_max(r)];
float     features_out[n_features];
float     eoo_out[n_eoo];

for (;;) {
    int nin = rade_nin(r);                       /* call before every rade_rx() */
    read_iq(rx_in, nin);                         /* from the radio */

    int has_eoo = 0;
    int nout = rade_rx(r, features_out, &has_eoo, eoo_out, rx_in);

    if (nout) {
        write_to_fargan(features_out, nout);     /* rade_speech_dec_frame() per 36 floats */
    }
    if (has_eoo) {
        /* end of over — pass eoo_out[] to your text stack for decoding */
    }

    if (rade_sync(r)) {
        float foff = rade_freq_offset(r);
        float snr  = rade_snrdB_3k_est(r);
        (void)foff; (void)snr;
    }
}

rade_close(r);
rade_finalize();
```

### RADE V2 transmit loop

```c
rade_initialize();
struct rade *r = rade_open("", RADE_MODE_V2 | RADE_VERBOSE_0);

int n_features = rade_n_features_in_out(r);
int n_tx       = rade_n_tx_out(r);

float     features_in[n_features];
RADE_COMP tx_out[n_tx];

int bit_index = 0;
/* user-supplied 25 bits/s text encoded as BPSK bit stream */
float data_bits[] = { 1.0f, -1.0f, 1.0f, /* ... */ }; 

while (have_more_speech()) {
    rade_tx_set_data_symbol(r, data_bits[bit_index++ % n_bits]);
    fill_features(features_in);                  /* rade_speech_enc_frame() per 10 ms */
    int nout = rade_tx(r, tx_out, features_in);
    send_iq(tx_out, nout);
}

RADE_COMP eoo_out[rade_n_tx_eoo_out(r)];
rade_tx_eoo(r, eoo_out);
send_iq(eoo_out, rade_n_tx_eoo_out(r));

rade_close(r);
rade_finalize();
```

### RADE V2 receive loop

```c
rade_initialize();
struct rade *r = rade_open("", RADE_MODE_V2 | RADE_VERBOSE_0);

int n_features = rade_n_features_in_out(r);
RADE_COMP rx_in[rade_nin_max(r)];
float     features_out[n_features];

for (;;) {
    int nin = rade_nin(r);
    read_iq(rx_in, nin);

    int has_eoo = 0;
    int nout = rade_rx(r, features_out, &has_eoo, NULL, rx_in);

    if (nout) {
        write_to_fargan(features_out, nout);     /* rade_speech_dec_frame() per 36 floats */
        float sym = rade_rx_get_data_symbol(r);  /* +ve = 1, -ve = 0 */
        process_data_bit(sym > 0.0f ? 1 : 0);    /* user-supplied BPSK bit stream decoder */
    }
    if (has_eoo) { /* end of over */ }
    show_tuning_arrow(rade_mistune(r));          /* +1 too high, -1 too low, 0 none */
}

rade_close(r);
rade_finalize();
```

---

## Function quick reference

| Function | Purpose |
| --- | --- |
| `rade_initialize` | initialize library (call first) |
| `rade_finalize` | tear down library (call last) |
| `rade_open` | create a Tx/Rx context (V1 or V2 via flags) |
| `rade_close` | destroy a context |
| `rade_version` | query major API version (breaking changes) |
| `rade_version_minor` | query minor API version (non-breaking additions) |
| `rade_n_tx_out` | Tx output samples per frame |
| `rade_n_tx_eoo_out` | Tx EOO output samples — V1 only |
| `rade_nin_max` | max Rx input samples (buffer sizing) |
| `rade_n_features_in_out` | feature floats per frame |
| `rade_n_eoo_bits` | number of EOO bits — V1 only |
| `rade_tx` | encode features → IQ samples |
| `rade_tx_set_eoo_bits` | V1 (aux text channel): set EOO bits |
| `rade_tx_eoo` | V1 (aux text channel): generate End-of-Over frame |
| `rade_tx_set_data_symbol` | V2 (aux text channel): set BPSK data symbol for next frame |
| `rade_nin` | input samples needed for next `rade_rx` |
| `rade_rx` | decode IQ samples → features (+ EOO on V1) |
| `rade_rx_get_data_symbol` | V2 (aux text channel): get received BPSK data symbol |
| `rade_sync` | is the Rx in sync? |
| `rade_freq_offset` | current Rx frequency offset |
| `rade_snrdB_3k_est` | current Rx SNR estimate (dB, float) |
| `rade_clock_offset_ppm` | V2: Tx/Rx sample clock offset estimate (ppm) |
| `rade_mistune` | V2: tuning indicator, signal too high (+1) or low (-1) in frequency |
| `rade_set_disable_unsync` | test mode: disable unsync |
| `rade_rx_set_agc` | V2: enable/disable Rx input AGC (on by default) |
| `rade_speech_enc_open` / `_close` / `_reset` | speech → features encoder handle |
| `rade_speech_enc_frame` | 10 ms of 16 kHz speech → one frame of features |
| `rade_speech_dec_open` / `_close` / `_reset` | features → speech decoder handle |
| `rade_speech_dec_frame` | one frame of features → 10 ms of 16 kHz speech |
| `rade_bwe_open` / `_close` / `_reset` | 16 → 48 kHz bandwidth expander handle (`NULL` if not built in) |
| `rade_bwe_process` | 10 or 20 ms at 16 kHz → 48 kHz |
