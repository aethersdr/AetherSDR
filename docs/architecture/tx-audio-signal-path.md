# FlexRadio TX Audio Signal Path

Documented from FLEX-8600 firmware v4.1.5 meter definitions.
All meters are source `TX-` unless noted. Units are dBFS unless noted.

For capture-backed 8000/6000-series compression formulas and FPS notes, see
[`flex-meter-learnings.md`](flex-meter-learnings.md).

For the complete current client-side audio ordering, sample formats, DAX/RADE
branches, metering taps, downmixing, and packetization details, see
[AetherSDR Audio Pipeline](audio-pipeline.md). This page focuses on how the
client-shaped PC mic voice stream relates to FlexRadio firmware meters.

## Client-side TX DSP (AetherialAudio, before the radio)

Since v0.8.15 AetherSDR applies its own client-side DSP chain to the
PC mic voice TX stream before VITA/Opus packetization. The radio receives
the already-shaped voice signal and treats it identically to any other
PC-mic input (enters at SC_MIC, meter 26).

Mic hardware remains Int16 at its negotiated device rate. The normal voice
path canonicalizes the selected channel, converts to float once, normalizes to
a fixed 48 kHz processing domain, and remains float through RN2 and the complete
channel strip. A 12%-transition-band SRC then converts 48 kHz to the existing
24 kHz Flex transport rate before linked TPDF dither and the sole Int16
quantization on the Flex path. See `audio-pipeline.md` for measured SRC delay
and the separate HL2/Icom backend seam behavior.

DAX/TCI TX and RADE are intentionally not part of this voice strip.
DAX/TCI bypasses client voice DSP in `AudioEngine::feedDaxTxAudio()`.
RADE branches early from `AudioEngine::onTxAudioReady()` and bypasses
Opus voice TX.

As of v0.8.18 the full **AetherialAudio** chain is in place: seven
ordered stages, drag-to-reorder inside the CHAIN widget, single-click
to bypass, double-click to open the floating editor.

```
PC mic capture (QAudioSource)
  │
  ▼  Int16 at negotiated device rate
Canonical channel selection → float conversion → 48 kHz normalization
  │
  ▼
Optional native-48 kHz RN2 (switch on the Tube page; replaced the TX gate)
  → 48 kHz test tone
  │
  ▼
┌───────────────────────────────────────────────────────────────────┐
│  CHAIN widget — drag-drop ordered 48 kHz float TX DSP pipeline     │
│                                                                     │
│  [TUBE] → [EQ] → [MB] → [CFC] → [COMP] → [PUDU] → [VERB]           │
│                                                                     │
│  ClientTube    — dynamic tube preamp/saturator (3 models)           │
│  ClientEq      — 10-band parametric, 4 filter families, #1660      │
│  ClientMultiband — four-band compressor, no delay (#4836)           │
│  ClientCfc     — WDSP CFC multiband compressor, standalone (#4836)  │
│  ClientComp    — Pro-XL-style compressor + brickwall limiter, #1661 │
│  ClientPudu    — exciter (Aphex-even / Behringer-odd harmonics)     │
│  ClientReverb  — Freeverb (disabled by default)                     │
│                                                                     │
│  Audio thread loads the packed chain order once per block and       │
│  TxVoiceProcessor dispatches each enabled processor directly.       │
└─────────┬──────────────────────────────────────────────────────────┘
          │
          ▼  (meters: per-stage inputPeak/outputPeak/GR, ClientEq FFT
          │   tap, ClientPudu wet RMS, ClientReverb wet RMS)
          │
          ▼
     ClientClarity ("AetherVoice", off by default; docs/architecture/tx-clarity.md)
          │
          ▼
     PC mic gain → Quindar → final limiter → meters/scopes
          │
          ▼
     48-to-24 kHz SRC → linked TPDF dither → Int16 quantization
          │
          ▼
     Opus remote_audio_tx / VITA encode → UDP → radio
```

### Delay these stages add

At 48 kHz, on top of Opus and the network. A stage that is off adds nothing.

| Stage | Delay |
|---|---|
| Tube, EQ, Multiband, Compressor, Exciter, Reverb | none |
| CFC, 2048-point (the default and smallest) | 42.7 ms |
| CFC, 16384-point (the largest) | 341.3 ms |
| AetherVoice | 55.9 ms |
| Final Output's limiter, 1.5 ms look-ahead (on by default) | 1.5 ms |
| **All on, CFC at its default** | **100.1 ms** |

The CFC's delay is its FFT length: a shorter one has bins too wide to tell voice
bands apart. While the CFC or AetherVoice is on, releasing PTT holds the
transmitter for that delay so the last syllable goes out.

The Multiband's defaults even out each band by about 0.8 to 1.6 dB at Amount
50 %, with loudness and peaks unchanged on average over the same 24 development
voices as below. They lift quiet sounds and room noise by 1 to 2.5 dB, 3 to 4 dB
together with the CFC's.

The CFC starts from its own profile, not WDSP's `create_txa()` one. That one
never reached the ceiling at any microphone level tried, so it did not compress:
it was a treble boost of up to 9.6 dB with peaks 6 dB higher. The default
Pre-comp of 28 dB brings ordinary speech to the ceiling, and a Post gain of
-29 dB takes the lift back out; unlike in WDSP, Post works with the post-EQ off
too. On 24 development voices it brought
loud and soft in the lows and mids about 2 dB closer at a normal level, with
loudness -0.2 dB and peaks -0.5 dB on average. It hardly acts on a very quiet
microphone and holds back more on a hot one, and it lifts quiet sounds and room
noise by 1 to 2.5 dB.

The chain is bypassed entirely on the DAX/TCI TX path so digital-mode
tones (WSJT-X, fldigi) reach the radio unshaped. PC mic voice TX runs
through the full chain.

Post-encoding, the radio sees this stream as any other PC-mic source
and runs it through the firmware TX chain below.

## Firmware Signal Flow

```
PC Mic Audio (Opus via remote_audio_tx) — arrives with client-side
                                          voice DSP already applied
  │
  ▼
┌─────────────────────────────┐
│  Opus Decode                │
│  (radio firmware)           │
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  SC_MIC (meter 26)          │  ◄── "Signal strength of MIC output"
│  src=TX-, unit=dBFS         │      PC audio enters TX chain here
│  fps=10                     │
└─────────┬───────────────────┘
          │
          │   Hardware Mic (BAL/LINE/ACC)
          │     │
          │     ▼
          │   ┌───────────────────────┐
          │   │  CODEC ADC            │
          │   │  MICPEAK (meter 1)    │  ◄── "Signal strength of MIC output in CODEC"
          │   │    src=COD-, fps=40   │      Peak, hardware mic only
          │   │  MIC (meter 2)        │  ◄── "Average Signal strength of MIC output in CODEC"
          │   │    src=COD-, fps=20   │      Average, hardware mic only
          │   └───────┬───────────────┘
          │           │
          ▼           ▼
┌─────────────────────────────┐
│  Mic Level + Mic Boost      │  ◄── "transmit set mic_level=XX"
│  (radio-side gain)          │      "transmit set mic_boost=X"
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  CODEC (meter 24)           │  ◄── "Signal strength of CODEC output"
│  src=TX-, fps=10            │      Combined output after mic gain
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  TX AGC (input)             │
│  TXAGC (meter 25)           │  ◄── "Signal strength post AGC/FIXED GAIN"
│  src=TX-, fps=10            │
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  Equalizer (8-band)         │  ◄── "eq txsc" command
│  AFTEREQ (meter 27)         │  ◄── "Signal strength after the EQ"
│  src=TX-, fps=20            │      Post-EQ diagnostic tap
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  Speech Processor           │  ◄── "transmit set speech_processor_enable/level"
│  (Compander + Clipper)      │
│  COMPPEAK (meter 28)        │  ◄── "Signal strength before CLIPPER (Compression)"
│  src=TX-, fps=20            │      Compression gauge input
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  TX Filter 1                │  ◄── "transmit set lo=XX hi=XX"
│  SC_FILT_1 (meter 29)       │  ◄── "Signal strength after Filter 1"
│  src=TX-, fps=20            │
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  SW ALC (SSB Peak)          │
│  ALC (meter 30)             │  ◄── "Signal strength after SW ALC (SSB Peak)"
│  src=TX-, fps=10            │      Used for P/CW applet ALC indicator
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  RM TX AGC                  │  ◄── Remote TX AGC (PC audio level normalization?)
│  RM_TX_AGC (meter 31)       │  ◄── "Signal strength after RM TX AGC"
│  src=TX-, fps=10            │
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  TX Filter 2                │
│  SC_FILT_2 (meter 32)       │  ◄── "Signal strength after Filter 2"
│  src=TX-, fps=10            │
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  TX AGC (final)             │
│  TX_AGC (meter 33)          │  ◄── "Signal strength after TX AGC"
│  src=TX-, fps=10            │
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  Ramp (key shaping)         │  ◄── CW/digital key envelope
│  B4RAMP (meter 34)          │  ◄── "Signal strength before the ramp"
│  src=TX-, fps=10            │
│  AFRAMP (meter 35)          │  ◄── "Signal strength after the ramp"
│  src=TX-, fps=10            │
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  Power Control / Atten      │  ◄── "transmit set rfpower=XX"
│  POST_P (meter 36)          │  ◄── "After all processing, before power attenuation"
│  src=TX-, fps=10            │
│  ATTN_FPGA (meter 37)       │  ◄── "After Fine Tune, HW ALC, SWR Foldback (FPGA)"
│  src=TX-, fps=10            │
└─────────┬───────────────────┘
          │
          ▼
┌─────────────────────────────┐
│  PA (Power Amplifier)       │
│  FWDPWR (meter 8)           │  ◄── "RF Power Forward" (dBm → watts)
│  src=TX-, fps=20            │
│  REFPWR (meter 9)           │  ◄── "RF Power Reflected" (dBm)
│  src=TX-, fps=20            │
│  SWR (meter 10)             │  ◄── "RF SWR"
│  src=TX-, fps=20            │
│  PATEMP (meter 11)          │  ◄── "PA Temperature" (degC)
│  src=TX-, fps=0             │
│  HWALC (meter 3)            │  ◄── "Voltage at Hardware ALC RCA Plug" (dBFS)
│  src=TX-, fps=20            │      Permanently 0 without an external HWALC
│  ALC   (meter 33)           │      connection.  Telemetry-only consumer.
│  src=TX-, fps=20            │  ◄── "Post-software-ALC SSB peak" (dBFS).
│                             │      Drives the Phone + CW panel ALC gauges.
└─────────┬───────────────────┘
          │
          ▼
        ANT1/ANT2 → Antenna (or external amplifier/tuner)
```

## Meter Summary Table

| ID | Source | Name | Unit | FPS | Description | Used in AetherSDR |
|----|--------|------|------|-----|-------------|-------------------|
| 1 | COD- | MICPEAK | dBFS | 40 | Hardware mic peak level | P/CW mic gauge (BAL/LINE/ACC) |
| 2 | COD- | MIC | dBFS | 20 | Hardware mic average level | P/CW mic gauge (BAL/LINE/ACC) |
| 3 | TX- | HWALC | dBFS | 20 | External HWALC RCA voltage (zero without external connection) | SliceTroubleshootingDialog telemetry only |
| 33 | TX- | ALC | dBFS | 20 | Post-software-ALC SSB peak | P/CW ALC gauge (Phone + CW panels, mirrored) |
| 8 | TX- | FWDPWR | dBm | 20 | Forward power | TX applet, S-Meter power, Tuner |
| 9 | TX- | REFPWR | dBm | 20 | Reflected power | Cross-needle meter |
| 10 | TX- | SWR | SWR | 20 | Standing wave ratio | TX applet, Tuner |
| 11 | TX- | PATEMP | degC | 0 | PA temperature | Status bar |
| 24 | TX- | CODEC | dBFS | 10 | CODEC output (post mic gain) | — |
| 25 | TX- | TXAGC | dBFS | 10 | Post AGC/fixed gain | — |
| 26 | TX- | SC_MIC | dBFS | 10 | MIC output (PC audio entry point) | P/CW mic gauge (PC mic); diagnostics |
| 27 | TX- | AFTEREQ | dBFS | 20 | Post equalizer / processor input tap | Diagnostics |
| 28 | TX- | COMPPEAK | dB | 20 | Radio-provided compression amount | P/CW compression gauge |
| 29 | TX- | SC_FILT_1 | dBFS | 20 | Post TX filter 1 | — |
| 30 | TX- | ALC | dBFS | 10 | Post SW ALC (SSB peak) | P/CW ALC indicator |
| 31 | TX- | RM_TX_AGC | dBFS | 10 | Post remote TX AGC | — |
| 32 | TX- | SC_FILT_2 | dBFS | 10 | Post TX filter 2 | — |
| 33 | TX- | TX_AGC | dBFS | 10 | Post final TX AGC | — |
| 34 | TX- | B4RAMP | dBFS | 10 | Before key ramp | — |
| 35 | TX- | AFRAMP | dBFS | 10 | After key ramp | — |
| 36 | TX- | POST_P | dBFS | 10 | Post all processing, pre power control | — |
| 37 | TX- | ATTN_FPGA | dBFS | 10 | Post FPGA attenuation | — |

## Notes

- **PC mic path**: Audio enters at SC_MIC (meter 26), bypassing the CODEC ADC entirely.
  The COD- meters (MICPEAK/MIC) only respond to hardware mic inputs.
- **mic_level**: Radio-side gain applied after CODEC/SC_MIC, before TXAGC. Affects both
  hardware and PC mic paths.
- **met_in_rx=1**: Tells the radio to report level meter data from incoming
  `remote_audio_tx` while receiving. AetherSDR still creates `remote_audio_tx`
  for remote mic audio transport, but startup must not force this setting on;
  the radio/profile-owned value should drive the P/CW receive-meter gate.
- **Meter IDs are dynamic**: The radio assigns meter IDs on connection. The IDs shown
  here are from one session — match by name, not by ID.
- **Multi-slice TX chains**: Radios can expose one TX waveform meter block per
  active slice. AetherSDR resolves compression meters through the active TX
  slice. FLEX-6600 captures expose distinct TX waveform `sourceIndex` values,
  while FLEX-8000 captures can repeat `TX- num=0` blocks after each `SLC`
  slice block. In both cases the active slice selects the matching `COMPPEAK`
  meter directly. The code derives the active TX source or implicit slice
  context first, then looks up the manifest ID for that slice;
  it never assumes fixed IDs like `22/23`.
- **Compression meter input**: AetherSDR uses the radio-provided active-slice
  `COMPPEAK` meter directly across model families. `MeterModel` clamps it to
  `0..25 dB` as a radio-provided compression amount; the Phone/CW and TX
  S-meter gauge faces display that amount as `0..-25 dB`. If active-slice
  `COMPPEAK` is missing or has not produced data, `MeterModel` marks the
  compression value unavailable and emits `0 dB` to preserve the existing gauge
  presentation; it does not fall back to local PC mic level, `AFTEREQ`,
  `SC_MIC`, or `CODEC`.
- **P/CW level display**: The Phone/CW level meter UI and smoothing are
  unchanged by direct `COMPPEAK` compression handling. `AFTEREQ` and `SC_MIC`
  remain TX audio-path context, not compression inputs.
- **Unit conversion**: dBm meters (FWDPWR) need watts = 10^(dBm/10)/1000.
  SWR is raw. degC/degF use raw/64.0f. Volts/Amps use raw/1024.0f.

## Agent Notes: 10 MHz TXO Calibration

This is not part of the TX audio chain, but it is a related FlexRadio protocol
lesson from issues #1237/#2095 and belongs somewhere agents will check before
guessing at radio commands.

- **Do not use `radio calibrate`** for the Radio Setup → RX frequency-offset
  Start button. FLEX-6600 firmware v4.1.5 rejects it with `0x50000016`
  (`unknown command`).
- **Do not hide calibration when GPSDO is present**. SmartSDR/Mac still exposes
  the frequency-offset controls with a GPSDO installed. Let the operator choose
  the oscillator/reference source (`TCXO`, `GPSDO`, `External`, or `Auto`) rather
  than deciding that calibration is unnecessary.
- **Use the SmartSDR/FlexLib command sequence**:
  1. `radio set cal_freq=<MHz>`
  2. `radio set freq_error_ppb=0`
  3. `radio pll_start`
- **Second source verification**: the reporter's SmartSDR TCP capture showed
  `radio set freq_error_ppb=0` followed by `radio pll_start`, with the radio
  broadcasting `pll_done=0` while running and `pll_done=1 freq_error_ppb=<value>`
  when complete. The official FlexLib API v2.10.1 source confirms the same
  command: `Radio.StartOffsetEnabled=false` sends `radio pll_start`, while
  `CalFreq`, `FreqErrorPPB`, and `pll_done` are parsed as radio status fields.
- **Completion signal**: track `radio` status messages containing `pll_done`.
  `pll_done=0` means calibration has started/in progress. `pll_done=1` means the
  Start button can be re-enabled; if `freq_error_ppb` is present on that status,
  it is the completed calibration result to show/log.
- **Event-order gotcha**: resetting `freq_error_ppb` can produce stale
  `pll_done=1` status before the new `radio pll_start` run has actually reported
  `pll_done=0`. Do not treat `pll_done=1` as completion for the active button
  press until `pll_done=0` has been observed for that run; otherwise the UI can
  complete on the previous/zeroed value and then get stuck showing
  `Calibrating...` when the delayed command response arrives.
- **Timeout gotcha**: make timeout callbacks run-specific. A prior run's
  20-second timer can fire after that run completed and during a later
  calibration. If the callback only checks a shared `active` flag, it can mark
  the newer run as `No response` before the radio's real `pll_done=1` result
  arrives.
- **Debug workflow**: ask reporters to enable protocol logging and capture the
  full lifecycle, not just TX/RX command lines:
  `QT_LOGGING_RULES="aether.protocol.debug=true" ./AetherSDR`. Useful breadcrumbs
  are request, `pll_start` response code/body, every `pll_done` transition,
  final `freq_error_ppb`, and timeout if `pll_done=1` never arrives.
- **Capture gotcha**: Flex command traffic is TCP, normally port 4992. UDP ports
  4993/4994 are VITA/discovery/data and will not contain the command stream.
  If a Wireshark file has no TCP stream, it cannot prove which command SmartSDR
  sent.

## Future: TX Audio Path Meter Panel

A dedicated panel showing all TX-chain meters as a vertical stack of horizontal
bars would let users visualize the impact of each processing stage:

```
SC_MIC    ████████████░░░░░░░░░░  -12 dBFS   (mic input)
CODEC     █████████████░░░░░░░░░  -10 dBFS   (post mic gain)
TXAGC     █████████████░░░░░░░░░  -10 dBFS   (post AGC)
AFTEREQ   ████████████░░░░░░░░░░  -12 dBFS   (post EQ)
COMPPEAK  ██████████████░░░░░░░░   -8 dBFS   (pre-clipper)
SC_FILT_1 ████████████░░░░░░░░░░  -12 dBFS   (post filter 1)
ALC       ███████████░░░░░░░░░░░  -14 dBFS   (post SW ALC)
POST_P    █████████░░░░░░░░░░░░░  -18 dBFS   (final output)
FWDPWR    ████████████████░░░░░░   85 W       (RF power)
```

This would be invaluable for diagnosing TX audio issues — you can immediately
see where in the chain the signal is being attenuated or clipped.

## Backend capability changes (#5164)

`MainWindow::applyTxAudioCapabilities` follows `RadioModel::capabilitiesChanged`,
which includes connection, disconnection, and late model identification. It
queues `AudioEngine::applyBackendAudioCapabilities` onto the audio thread so
stream checks and starts are ordered. `takesTxAudioOverSeam && canTransmit`
enables the PCM route only while connected; capability withdrawal disables it
and stops seam-owned capture. Repeated notifications do not restart an open
capture or RX sink. Flex stream lifecycle remains driven by its stream events.
Client PC Audio state is reported to Icom for advice, never written to the
radio's persistent modulation-input settings during identification.
