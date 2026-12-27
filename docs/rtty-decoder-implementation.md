# RTTY Decoder Implementation Notes

**Branch:** `feat/1392-add-rtty-decoder`  
**PR:** https://github.com/aethersdr/AetherSDR/pull/3336  
**Issue:** #1392

---

## Architecture

The decoder follows the same pattern as `CwDecoder`:

- `src/core/RttyDecoder.h` / `.cpp` — DSP and Baudot decode, worker thread
- `src/models/RttyRxModel.h` / `.cpp` — the facade the GUI holds: selects one `RttyRxBackend` and hands it Mark, Shift, Baud and REV (#7680)
- `src/core/FldigiRttyDemod.h` / `.cpp` — fldigi 4.2.13's RTTY receive path, ported (sources in the header, credit in `THIRD_PARTY_LICENSES`)
- `src/models/FldigiRttyRxBackend.h` / `.cpp` — runs it on its own worker thread, resampling 24 kHz to fldigi's 8 kHz
- `src/core/DeepRttyEngine.h` / `.cpp` — e04/DeepRTTY's streaming receiver, ported; the ONNX parts compile out without ONNX Runtime
- `src/models/DeepRttyRxBackend.h` / `.cpp` — downloads and checks the model, moves the slice's tones to the model's 800 Hz at 3200 Hz, runs the engine on its own worker thread
- `src/gui/PanadapterApplet` — RTTY panel UI, shown/hidden automatically on mode change
- `src/gui/MainWindow` — audio feed, routing, start/stop lifecycle

---

## DSP Algorithm (AetherSDR decoder)

**Signal chain (per sample at 24 kHz):**

1. Stereo float32 → mono (downmix in `feedAudio`)
2. Two 2nd-order biquad bandpass filters — at Mark and at Mark + Shift, bandwidth = 3× baud. RTTY-mode audio is lower sideband, so the panadapter's lower line arrives Shift above Mark
3. Per-filter envelope: `env += alpha * (|out| - env)` where `alpha = 1 - exp(-baud / (sampleRate * 0.3))`
4. Schmitt trigger: 10% hysteresis band around the mark/space decision boundary. REV swaps which tone is read as mark; it moves no filter
5. Falling-edge start-bit detection (mark → space transition)
6. Bit clock set to fire 1.5 bit periods after start edge; 25% correction on each subsequent transition
7. Stop-bit validation — characters with a space-tone stop bit are discarded
8. Baudot/ITA2 decode, LTRS/FIGS shift tracking

**Key constants:**
- `tau = 0.3/baud` — crossover in ~0.2 bit periods; fast enough for bit sync, slow enough to reject carrier ripple
- `hysteresis = 0.10` (10%) — prevents chattering at the mark/space boundary
- Filter BW = `3 × baud` — proven working at 45.45, 50, and 75 baud

---

## UI Panel

Appears automatically when the active slice enters RTTY mode, unless the
operator has turned the decoder off (the persisted enable flag, default on,
#5353); hides on exit. DIGL does not open it — DIGL also carries PSK31, FT8,
SSTV and other modes.

| Control | Options |
|---|---|
| Mark freq | 500, 850, 915, 1000, 1275, 1700, **2125**, 2210 Hz |
| Shift | 45, 50, 75, 85, 100, **170**, 182, 200, 240, 425, 450, 500, 850 Hz |
| Baud | **45.45**, 50, 75, 100, 110, 150, 300 |
| REV | Swap mark and space, for a station sending mark on the lower RF tone (default off) |
| Decoder | **AetherSDR** (`aethersdr`), fldigi (`fldigi`), DeepRTTY (`deeprtty`, builds with ONNX Runtime) |
| ⚙ | fldigi's eight receive settings (squelch starts on at 5.0), or DeepRTTY's decode interval (1 s) and unshift on space; shown only for a decoder with settings of its own |
| Sens | 0–100 display squelch (#5028): drops decoded characters below a confidence threshold (0 = show everything, the default; 23 hides the red letters, 45 the orange ones too, 78 keeps only the green ones). Mapping in `src/gui/RttyDecoderSensitivity.h` |

Stats bar updates ~2×/second: a 15-segment level bar, then `NdB LOCKED` or `NdB UNLOCK`, all from the average character score (#7422)

Baud persists to AppSettings as a flat key name (grandfathered —
see bug #4 below); Mark and Shift are the slice's `rtty_mark` and `rtty_shift`
and the client does not store them; Sens and REV persist in one nested JSON object under the root key
`RttyDecoder` per Constitution Principle V, with the selected decoder (`backend`),
the other decoders' Sens (`sensitivityByBackend`) and their own settings (`optionsByBackend`, only the ones
changed from the decoder's defaults, so a later default still reaches the operator). The old flat key `RttyDecoderReverse`
meant a filter position, not a swap, and is not read (#7408).

---

## fldigi decoder

The character score, level, SNR and LOCKED use the AetherSDR decoder's method (#7422)
on fldigi's own mark and space filters. A letter's score uses the 0.4 bit centered on the
point where fldigi reads each bit; LOCKED, level and SNR use the 0.4 bit ending there, a
stricter reading: with the wrong REV, gibberish rarely locks.

The decoder differs from fldigi in two places: tones up to 3900 Hz are decoded where the
slice puts them (fldigi stops its cursor at 3000 Hz), and switching AFC off returns the
filters to Mark. As in fldigi, AFC runs on noise while squelch is off, so it can drift.
The squelch metric is fldigi's too: it can fall below the level on a strong station, sooner at
higher speeds, with quiet audio or a very clean signal. fldigi calls its upper filter mark; the
slice's mark is the lower audio tone unless REV is on, so the backend exchanges fldigi's
mark-only and space-only settings to match.

`rtty_replay` (`tools/rtty_replay.cpp`, not built by default) runs a recording through
any of the decoders: `cmake --build build --target rtty_replay`, then
`build/rtty_replay --backend fldigi --mark 2125 <recording.wav>`.

---

## DeepRTTY decoder

- **Model:** `model.onnx` of e04/DeepRTTY at commit `9cc243b7`, 45.45 Bd and 170 Hz shift only. `CwModelAssets` fetches it from that commit and checks size and SHA-256. Its window (6 s), FFT (256) and 25 bins are compiled into `DeepRttyEngine`, so a new model changes the engine and the pin together. `AETHER_DEEPRTTY_MODEL_DIR` points at a folder that already holds the file.
- **Delay:** a 6 s window is decoded every interval and overlapping windows are merged. The first text comes one window plus one interval after a start; every retune, and every change of Mark, Shift, Baud, REV or interval, is a start. After that the median delay is 2.1, 3.5 and 6.6 s at 1, 2 and 4 s.
- **Character score:** the lower of the model's probability for the character and for the last LTRS, FIGS or unshifting space before it, on the pane's 0.5 to 1.0 scale.
- **Level and LOCKED:** the mean score of the last ten characters, the LTRS a pausing station sends included, LOCKED above 0.93, cleared one interval plus 1.5 s after the last character. There is no SNR, so the pane shows the delay instead.
- **Tests:** `rtty_decoder_pcm_test deeprtty` needs the pinned model in `AETHER_DEEPRTTY_MODEL_DIR` and skips without it; it never downloads.

---

## Mark and Shift come from the slice

The decoder uses `SliceModel::rttyMark()` and `SliceModel::rttyShift()`. A
choice in the pane's Mark or Shift combo is sent to the slice
(`setRttyMark()` / `setRttyShift()`). The slice's `rttyMarkChanged` and
`rttyShiftChanged` run `refreshRttyDecodeState()`, which hands the values to
the decoder and shows them in the combos, so a change on the VFO's DSP tab
reaches the decoder while it runs. A value off a preset list gets its own
entry.

---

## Bugs Found and Fixed During Development

### 1. CR/LF not rendered
`\r` and `\n` passed through `insertHtml()` are treated as collapsed whitespace in HTML.  
**Fix:** `\r` → discard (no-op), `\n` → `<br>`. Standard RTTY CR+LF pairs produce one line break.

### 2. Spaces not rendered
Space characters in HTML `<span>` elements are collapsed.  
**Fix:** Escape spaces as `&nbsp;` before `insertHtml`.

### 3. Panel didn't appear on mode change
`refreshRttyDecodeState` was only wired to the active-slice-change path, not the mode-change handler that fires when the user switches an already-active slice to RTTY.  
**Fix:** Added `refreshRttyDecodeState()` call alongside `refreshCwDecodeState()` in all three relevant sites.

### 4. Settings not persisted — REV reset every launch
`AppSettings` validates XML element names before writing and silently drops any key containing `/`. All four RTTY keys used `"RttyDecoder/Foo"` form, so nothing was ever written to disk.  
**Fix:** Flattened to `RttyDecoderMarkHz`, `RttyDecoderShiftHz`, `RttyDecoderBaud`, `RttyDecoderReverse`.

### 5. Auto mark didn't track live radio changes
`rttyMarkChanged` / `diglOffsetChanged` updated the spectrum overlay but not the decoder.  
**Fix:** Wire both signals to call `refreshRttyDecodeState()` when the active slice changes.

### 6. Decoder started with no applet
`refreshRttyDecodeState` could call `start()` before `m_rttyDecoderApplet` was set, using stale default params.  
**Fix:** Guard — return early if `m_rttyDecoderApplet` is null.

### 7. FIGS shift state clobbered on param change
Changing baud/mark reset `figsMode` to LTRS mid-stream.  
**Fix:** Preserve `figsMode` across param changes; only reset filter and clock state.

---

## Tested Against

- 2125/2295 Hz audio, 45.45 baud, REV off (mark on the higher RF tone)
- 2125/2295 Hz audio, 45.45 baud, REV on (mark on the lower RF tone)
- 50 baud synthetic signal
