---
title: "DSP Noise Mitigation"
slug: "/dsp-noise-mitigation"
description: "AetherSDR gives you two layers of noise mitigation."
status: "Supported"
applies_to: ["All radios (radio-side filters: FlexRadio)"]
---

:::info[Status]

**Status:** Supported · **Applies to:** All radios (radio-side filters: FlexRadio)

:::

AetherSDR gives you two layers of noise mitigation. The **radio-side** filters run inside your FlexRadio. The **client-side** methods run on your computer after the audio arrives: AetherSDR has seven of them — **NR2** (spectral), **RN2** (RNNoise), **NR4** (libspecbleach), **NNR** (WDSP Neural Noise Reduction), **DFNR** (DeepFilterNet3), **BNR** (NVIDIA Maxine, on a local GPU) and **MNR** (macOS). Every client-side method denoises the left and right channels independently, so pans and diversity reception survive it.

The in-app guide **Help → Understanding Noise Cancellation...** covers the same ground for newcomers.

<img src="/img/screens/aetherrx.png" width="720" alt="AetherRX window. The left column lists the receive chain stages AetherNR (selected), Gate, EQ, Compressor, Tube, Exciter and Final Output, each with an enable box, with REC, PLAY, a settings gear and BYPASS at the bottom. The right side shows the noise-reduction method tabs NR2, NR4, MNR, DFNR, RN2, BNR and NNR, the NR2 gain method and noise estimation options, post-processing toggles, mask sliders, and a status line reading METHOD No method running." />

*The AetherRX window: the receive processing chain on the left, the selected stage's settings on the right.*

## Using the radio-side filters (FPGA)

On a FlexRadio these run on the radio's FPGA — zero CPU cost to your PC (the noise blanker on the Hermes-Lite 2 and ANAN-G2 is the exception; see [NB](#nb--noise-blanker)). The DSP tab provides on/off buttons and amount controls. Supported FlexRadio firmware also exposes advanced parameters; opening the tab does not change the radio's settings.

The filters on the VFO flag’s **DSP** tab depend on your radio model and receive mode.

The **NRL**, **NRS** and **ANFL** amount controls show the radio's reported levels. Profile recalls and changes made by another client update the displayed values. AetherSDR accepts the NRS readback without restoring a previously selected amount over it.

### NB — Noise Blanker
Blanks short impulse noise (ignition interference, switching power supplies). Has an adjustable level (0-100) in the DSP side panel.

On the [Hermes-Lite 2](./hermes-lite-2.md) and the [ANAN-G2](./anan-g2.md), AetherSDR runs the noise blanker on the computer, and the NB button cycles **Off → NB → NB2 → Off**; its label shows which blanker is running. NB blanks each impulse to silence. NB2 instead reconstructs the blanked window from the samples either side, which sounds better when the impulse lands on a signal and worse when the noise is dense. While NB2 runs, an **NB2** fill row appears under the DSP buttons: **Zero** (silence, as NB does), **Sample hold**, **Mean hold**, **Hold sample** or **Interpolate**. On other radios the blanker is the radio's own and NB is a plain on/off toggle.

### Resetting radio DSP parameters

In the slice's **DSP** tab, choose a **Parameters:** target and press **Reset**.
Selecting a target does not send a reset. Reset is unavailable when no valid
target is selected. The radio chooses the defaults and reports the resulting
levels; every algorithm's on/off state stays unchanged.
**All** resets every DSP block's parameters, including NB and APF levels.
It does not reset AetherRX processing or WNB.

Parameter reset requires FlexRadio SmartSDR **4.3.16 or later**, a connected
slice owned by this client, and a supported receive mode. It is unavailable
in FM modes. ANF, ANFL and ANFT resets are unavailable in CW, RTTY, DIGU,
DIGL and FreeDV modes. Unsupported reset actions remain visible and dimmed;
the Reset button's tooltip explains the reason.

**All** and **NRS** parameter resets are Basic controls. Individual **NR**,
**ANF**, **NRL**, **ANFL**, **NRF** and **ANFT** resets require the radio to
report Advanced Noise Mitigation entitlement. Retained entitlement works
even when a SmartSDR+ subscription has expired. **NRS** and **NRF** additionally
require a FLEX-8000 or Aurora platform. NRS resets its level only; it has no
advanced parameters.

### Advanced parameters

Open **DSP** on the VFO flag, then select **Advanced DSP…**. The window shows
the slice, frequency (for example, **14.225.000 MHz**) and mode. Choose **NR**, **NRL**, **NRF**, **ANF**, **ANFL**
or **ANFT**. Opening the window and switching tabs send no commands.

**On radio** shows the last value reported by the radio. Change a value under
**Edit**. The window highlights unsent changes and counts them at the bottom
of the current tab. Type a valid number and click **Apply** on that row.
Clearing a number or entering an incomplete value disables **Apply**.
While the row shows **Waiting…**, the confirmed
value stays visible. If the radio rejects the change or takes too long to
confirm it, check the message below the row. AetherSDR never retries automatically.

**Discard** removes unsent edits on the current tab. **Reset NR**, for example,
asks the radio to restore the NR defaults. NR edits stay visible while the
request is pending. An accepted reset clears those edits. If the reset fails,
check the message and review the edits before trying again. Other filters
stay unchanged. Use the **Parameters:** selector on the VFO for a wider reset.

Switching tabs preserves edits. Applying one row keeps your other edits as long
as their radio values stay the same. A change to a field on the radio cancels
a draft for that field, including an edit still waiting to be sent. Closing
the window or losing access clears unsent edits.

<img src="/img/screens/advanced-dsp.png" width="411" alt="Advanced DSP for slice A. NR Delay is 25 on the radio and 26 in Edit. Only the Delay row has Apply enabled." />

*Compare the current radio value with your edit before pressing Apply.*

| Algorithm | Controls and allowed values |
| --- | --- |
| NR, ANF | **Delay** 1–512 · **Window** 32, 64, 128, 256, 512 · **Inverse SDFT** One, Half, Zero · **Adaptation** Auto, Fast, Slow |
| NRL, ANFL | **Delay** 1–512; **Taps** 1–512; **Leakage** 0–100 |
| ANFT | **Tone min (dB)** −150 to −50; **Tone diff (dB)** 1–60 |
| NRF | **Window** 512, 1024, 2048, 4096, 8192 |

If your radio rejects **512** for the NR or ANF **Window**, try **256** or a
smaller window. The **On radio** column shows the last confirmed value.

FlexRadio does not recommend the **Zero** inverse-SDFT choice. NRS has no
advanced parameters. On SmartSDR 4.3.16+, NRF uses **Window** instead of a level;
the legacy NRF amount slider is disabled with an explanation.

Advanced editing requires SmartSDR **4.3.16 or later**, a current slice owned
by this client, a supported receive mode and radio-confirmed **Advanced Noise
Mitigation** entitlement. Entitlement retained after a SmartSDR+ subscription
expires remains valid. Subscription dates or the presence of parameter status
alone do not grant access. NR, ANF, NRL, ANFL and ANFT are supported on the
FLEX-6000 series, including FLEX-6700, subject to those requirements. NRF
requires FLEX-8000 or Aurora hardware. Advanced controls remain visible and
disabled with the reason when unavailable or waiting for their first report.
FM modes exclude advanced editing; ANF, ANFL and ANFT additionally exclude CW,
RTTY, DIGU, DIGL and FreeDV modes.

Older firmware can report numeric adaptation/inverse-SDFT modes. AetherSDR does
not infer their mapping; advanced editing remains disabled on that firmware.
Ordinary supported on/off and amount controls continue to operate. These
radio-owned parameters are not saved or restored from computer settings.

### NR — Noise Reduction
General-purpose noise reduction. Adjustable level (0-100). Good starting point for noisy bands.

On the [Hermes-Lite 2](./hermes-lite-2.md) and the [ANAN-G2](./anan-g2.md), NR is WDSP's noise reduction, run on the computer inside the receiver's own channel, so TCI programs and decoders get the processed audio too. On the Hermes-Lite 2, **ANF** runs there as well.

### ANF — Auto Notch Filter
Removes a single persistent tone from the passband. Adjustable level (0-100). Best for a dominant interfering carrier.

### NRL — Noise Reduction Leaky
**Purpose:** Reduce random band noise and background hiss.

Adaptive time-domain "Leaky LMS" filter that preserves correlated signals (voice, CW) while removing uncorrelated noise. Best for daily operation when signals are buried in static. Avoid when signals are already clean — may introduce slight "watery" audio if unnecessary.

*Available on all Flex Radios with SmartSDR+.*

### ANFL — Adaptive Notch Filter (Leaky)
**Purpose:** Remove steady tones or power-line hum.

An adaptive filter that detects and cancels correlated tone interference. Best for hum, steady carriers, or single persistent tones. Avoid when no hum/tone is present — could partially notch the desired signal.

*Available on all Flex Radios with SmartSDR+.*

### ANFT — Adaptive Notch Filter (FFT)
**Purpose:** Suppress up to five narrowband tones in the passband (≥ –110 dB).

FFT-based spectral notch filter that identifies and removes stable tone noise. Best for power supply hum, transformer buzz, grounding-related tones, or spurs.

*Available on all Flex Radios with SmartSDR+.*

### NRF — Noise Reduction Filter
**Purpose:** Reduce steady background noise using frequency-domain processing.

Spectral subtraction estimates and removes broadband noise from each frequency bin. Best for constant hiss, fan noise, or environmental hum.

*Available on FLEX-8000 (BigBend) and Aurora series only, with SmartSDR+.*

### NRS — Noise Reduction Speech
**Purpose:** Improve speech clarity by lowering noise most aggressively between words.

Spectral subtraction combined with Voice Activity Detection (VAD). Best for SSB/AM voice operation in consistent noise environments.

The **NRS** amount slider ranges from **0 to 50** on SmartSDR **4.3.16 and later**, and **0 to 100** on older firmware. AetherSDR updates the range when the radio identifies its firmware. Unknown firmware uses 0 to 100 until the radio's information reply identifies it. Automatic LAN reconnects retain the selected radio's last known firmware range. Radio-reported levels remain authoritative; a range update does not change the radio's level. If the radio reports a level above the slider's maximum, the numeric readout retains that level; activating the slider's maximum with the mouse or **End** requests the permitted maximum.

*Available on FLEX-8000 (BigBend) and Aurora series only, with SmartSDR+.*

### RNN — Recurrent Neural Network Suppression
**Purpose:** AI-based removal of complex or varying noise while keeping speech natural.

Deep-learning model that separates speech from noise across time and frequency. Best for mixed or changing noise sources — fans, equipment, electrical noise, band noise.

*Available on FLEX-8000 (BigBend) and Aurora series only, with SmartSDR+.*

### APF — Audio Peaking Filter
Narrow bandpass filter centered on the CW pitch frequency. Enhances CW signals by attenuating everything outside the peak. Adjustable level (0-100). Only available in CW mode; the level slider is inactive until APF is engaged.

### WNB — Wideband Noise Blanker
Wideband impulse noise blanker. Controlled via the ANT sub-menu on the left sidebar. Has an adjustable level (0-100) and appears as a "WNB" indicator on the FFT display when active. WNB belongs to the radio: AetherSDR uses whatever state the radio reports on connect and does not replay a saved state of its own.

The **WNB** button uses the theme's enabled-toggle colors when on (green in the bundled themes). The level slider remains adjustable while WNB is off, so you can set the level before enabling it.

When you recall a band-stack bookmark, saved WNB values are applied only if the radio supports them. Unsupported WNB values are skipped without a dropped-command notice.

## Using the client-side methods

> **Important:** the seven client-side methods process audio **on your PC**, not on the radio. They only affect audio played through your computer's speakers or headphones. If you listen through the radio's physical outputs (line out, headphone jack or front speaker), you will **not** hear client-side processing — only the radio's built-in filters (NR, NRS, NRL, RNN and so on) apply there. To benefit from client-side processing, switch to PC audio.

### Where the controls are

All client-side methods live in **AetherRX**, on its **AetherNR** tab. Open it with **Tools → AetherRX...** or the **AetherRX** button on the VFO flag's DSP tab. That button lights up whenever a client NR method is running.

- The **method row** picks one of NR2, NR4, MNR, DFNR, RN2, BNR or NNR; the page below it holds that method's settings. Methods that are not available on your computer or in your build are disabled with a tooltip explaining why.
- A status strip shows the active method and its key setting.
- **BYPASS**, at the foot of the AetherRX window beside the settings gear, suppresses every receive stage at once, AetherNR included. Click it again to restore what was on. Use it to A/B processed and unprocessed audio.
- The **NR Cycle** action (Off → NR → NR2 → NR4 → DFNR) can be bound to a key under **Settings → Configure Shortcuts...** or to a MIDI control. Where the radio offers no NR of its own in the slice's mode, it skips that step and goes straight to NR2.
- Every individual radio-side (**NR**, **NRL**, **NRS**, **RNN**, **NRF**) and client-side (**NR2**, **RN2**, **NR4**, **DFNR**, **NNR**, **MNR**, **BNR**) noise reduction method also has an unbound toggle action in **Settings → Configure Shortcuts...** (under **DSP**) and in **MIDI Mapping** (under **RX**). Actions that are unavailable for your current platform, build, radio or mode announce a refusal in the status bar instead of silently doing nothing.
- AetherRX profiles save the active NR method together with the rest of the receive chain. See [Aetherial Audio](./aetherial-audio.md).

### Rules that apply to all seven

- **One at a time.** Selecting any client method turns off the one that was running. Any client method can be stacked with any radio-side filter.
- **Automatic mode protection.** The client methods run automatically in USB, LSB, DSB, AM, AME, SAM, FM, NFM, FMN, WFM and WBFM (where supported by your radio). An audible slice in any other mode switches the selected method off, including CW, RTTY, DIGU/DIGL, Flex D-STAR (DSTR), FM data (DFM), FreeDV and DRM. The selected method returns when every audible slice is compatible. The method button and status strip show whether it is running. Muted, zero-volume and parked slices do not trigger this rule. Explicitly selecting a method while restricted overrides the automatic rule until the mix becomes compatible again. NNR is the exception when every audible slice is CW: it keeps running on its CW-trained models. If voice and CW slices are audible together it switches off like the others, because the radio sends one mixed stream and one model cannot serve both. For noise help in CW, use NNR or the radio's NR and ANF.
- **Stereo.** Each method runs one instance per audio channel, so a hard pan lands instantly and diversity keeps each antenna in its own ear.

### NR2 — Spectral Noise Reduction
**Purpose:** Advanced noise reduction using the Ephraim-Malah MMSE Log-Spectral Amplitude estimator, derived from Warren Pratt NR0V's WDSP library.

*Contributed by @EI6JGB*

NR2 estimates the noise floor in each frequency bin and applies a spectral gain that suppresses noise while preserving speech. It excels at steady noise — constant hiss or hum — and gives you the most knobs of any method.

**Settings** (AetherNR → NR2):
- **Gain method** — Linear, Log, **Gamma** (default) or Trained
- **Noise estimation** — **OSMS** (default), MMSE or NSTAT (for noise that changes quickly)
- **Reduction** (0.50–2.00), **Naturalness** (residual noise floor, 0–0.15), **Smoothing** (0.50–0.98) and **Threshold** (speech detector, 0.05–0.50)
- **AE Filter (artifact elimination)** — smooths ringing and musical artifacts
- **Noise fill (psychoacoustic)** — off by default. Mixes a little shaped noise back into the gaps between syllables so the result sounds less "dead"; **Fill level**, **Fill character** and **Fill bandwidth** shape it.

NR2 keeps its noise estimate across a transmission, so it does not have to re-converge every time you unkey.

The first time you enable NR2, AetherSDR optimizes its FFT plans. See [NR2 Noise Reduction](./nr2-noise-reduction.md).

### RN2 — Neural Noise Suppression (RNNoise)
**Purpose:** AI-based removal of complex or varying noise using the Xiph RNNoise recurrent neural network.

Unlike the radio's RNN (which runs on BigBend/Aurora FPGAs), RN2 runs on your PC's CPU and works with any radio. It handles non-stationary noise that statistical methods struggle with — fans cycling, changing band noise — and costs almost no CPU.

**Settings:**
- **Noise Floor** — 0–50 %, **default 0 %**. How much of the original signal RN2 leaves under the denoised audio. At 0 % RN2 suppresses fully and goes silent between phrases; 10–20 % leaves a steady, quiet noise floor so the band still sounds live.

**When to use:** quick cleanup with no setup; SSB voice in noisy conditions; FLEX-6000 radios without radio-side RNN. If it clips very weak signals, try DFNR or NR2.

RN2 is also available on the transmit side, in AetherTX's Gate toolbar; the Noise Floor setting affects receive only.

### NR4 — SpecBleach Spectral Denoiser
**Purpose:** Advanced spectral noise reduction with psychoacoustic masking and a learned noise profile.

NR4 is powered by Luciano Dato's open-source `libspecbleach` library. It spends about one second learning a noise profile (passing audio through untouched meanwhile), then uses spectral masking to suppress the noise without the "musical" artifacts classical spectral subtraction can produce.

**Settings:** Reduction Amount (0–40 dB), Smoothing, Whitening, Adaptive Noise, Noise Estimation method (SPP-MMSE, Brandt or Martin), Masking Depth and Suppression Strength.

**When to use:** a high, constant noise floor (switch-mode supplies, plasma TVs, broadband RFI). A moderate Reduction Amount (15–20 dB) often sounds more natural than NR2 at the same depth.

**Build requirement:** NR4 needs `libspecbleach` at build time (on Windows that means `clang-cl` from LLVM). If your build doesn't include it, NR4 is disabled with a tooltip explaining why.

### NNR — WDSP Neural Noise Reduction
**Purpose:** Neural noise reduction trained specifically on off-air HF — over a hundred noise recordings from real receivers, with speech passed through an SSB transmit chain before mixing.

NNR comes from the WDSP library. Its voice models treat a steady carrier as noise and remove it, so when every audible slice is CW it switches to the CW-trained models.

**Settings:**
- **Strength** — how far NNR may attenuate each frequency bin. The marker on the slider shows the default; lower settings leave more real band noise in place, which often sounds more natural.
- **Model** — **Standard** (the default, about 13 % of one CPU core) or **Premium** (measurably better at poor signal-to-noise, about twice the CPU; not suitable for a Raspberry Pi). When every audible slice is CW, NNR uses the matching CW-trained model instead, with no setting to change, and unlike the other client-side methods it stays on. A muted or zero-volume slice does not count. With voice and CW slices audible together, NNR switches off until one of them is muted or changes mode. KiwiSDR receive audio has its own NNR, which follows the mode of the slice each receiver is assigned to.
- **Advanced** — Alpha, Knee, Tau, Max gain, Attack and Release. WDSP leaves these undocumented; the defaults are a good place to stay.

**Tips:**
- NNR runs after the AGC. Set the AGC threshold (AGC-T) as far above the noise floor as is practical — an AGC riding the noise floor moves the level faster than NNR's own level tracker can follow, and the result can sound worse than no noise reduction at all.
- NNR adds about 192 ms of latency.
- It also works on [KiwiSDR and Web-888](./kiwisdr-and-web-888.md) receive audio.
- NNR uses about 8.8 MB of memory per receive channel, whether or not it is switched on.

### DFNR — DeepFilterNet3 AI Noise Reduction
**Purpose:** Best all-around AI noise reduction, running entirely on your CPU.

DFNR uses Hendrik Schröter's DeepFilterNet3 model, designed for real-time speech enhancement. It adds about 10 ms of latency and needs no special hardware; the model is bundled.

**Settings:**
- **Attenuation Limit** — 0–100 dB. 0 is passthrough. Try 20–30 dB for weak signals, 40–60 dB for casual listening, 80–100 dB for strong signals in heavy noise.
- **Post-Filter Beta** — 0–0.30. Leave at 0 for the cleanest sound; 0.05–0.15 for a little extra cleanup.

**When to use:** the best default if you don't have an NVIDIA RTX GPU, and on macOS. Start at Attenuation Limit 40 dB and Post-Filter Beta 0.

### BNR — NVIDIA Maxine Background Noise Removal
**Purpose:** Large-scale AI noise removal on your local NVIDIA GPU.

BNR runs the NVIDIA Maxine Audio Effects denoiser **in-process** on an NVIDIA GeForce RTX 40-series or later GPU under **Linux or Windows** — no Docker, no container. The NVIDIA runtime (about 1 GB) downloads once on first use, and a one-time NVIDIA license dialog appears the first time you enable it.

**Settings:** **Intensity** 0–100 (0 is passthrough).

Not available on macOS or without a supported NVIDIA GPU — use DFNR there. See [BNR GPU Noise Removal](./bnr-gpu-noise-removal.md) for setup and troubleshooting.

### MNR — Apple MMSE-Wiener (macOS only)
**Purpose:** macOS-native spectral noise reduction using Apple's vDSP / Accelerate framework.

MNR tracks steady background noise with smoothed minimum statistics and applies a Wiener mask. It costs almost nothing on Apple Silicon. At full Strength it attenuates stationary noise by about 24.4 dB.

**Settings:** **Strength** 0–100 % (default 100 %). Selecting MNR in the method row is the only on/off switch; there is no separate enable checkbox.

On non-macOS builds MNR is disabled with an explanatory tooltip.

## Choosing a method

- Only enable a filter when its target noise type is present
- Some filters can be used together, but excessive stacking may change audio tone or introduce artifacts
- As a rule of thumb:
  - **NRL** → Random noise, background hiss
  - **ANFL / ANFT** → Tones, hum, spurs
  - **NRF / NRS / RNN** → Voice clarity enhancement (BigBend/Aurora only)
  - **NR2** → Steady hiss on a quiet band, fine-grained tunables
  - **RN2** → Voice in noise with zero setup
  - **NR4** → Stubborn broadband noise (RFI, switch-mode supplies); needs a moment of pure noise to learn
  - **NNR** → HF band noise on voice, with the AGC threshold set well above the noise floor
  - **DFNR** → Best all-around AI denoising on CPU, no GPU needed (recommended default)
  - **BNR** → Maximum noise removal on an NVIDIA RTX GPU (Linux/Windows)
  - **MNR** → macOS users wanting a native one-knob option
  - **NB / WNB** → Impulse noise (ignition, switching)
  - **APF** → CW signal peaking (CW mode only)
- If you stack radio-side NR with a client method, keep the radio-side level light and let the client method do the heavy lifting.

## Reference

### Quick reference

| Feature | Full Name | Target Noise | Runs On |
|---------|-----------|-------------|---------|
| **NB** | Noise Blanker | Impulse noise (ignition, switching) | All radios |
| **NR** | Noise Reduction | General broadband noise | All radios |
| **NR2** | Spectral Noise Reduction | Steady noise, weak signals | Client (CPU) |
| **RN2** | Neural Noise Suppression (RNNoise) | Complex/varying noise, zero setup | Client (CPU) |
| **NR4** | SpecBleach Spectral Denoiser | Stubborn broadband noise | Client (CPU) |
| **NNR** | WDSP Neural Noise Reduction | HF band noise (trained on off-air recordings) | Client (CPU) |
| **DFNR** | DeepFilterNet3 AI | Best all-around AI denoising | Client (CPU) |
| **BNR** | NVIDIA Maxine background noise removal | All noise types (large-scale AI) | Client (NVIDIA GPU, Linux/Windows) |
| **MNR** | Apple MMSE-Wiener | Steady background noise | Client (CPU, macOS only) |
| **ANF** | Auto Notch Filter | Single persistent tone | All radios |
| **NRL** | Noise Reduction Leaky | Random band noise, background hiss | All radios, SmartSDR+ |
| **NRS** | Noise Reduction Speech | Background noise during voice | BigBend + Aurora, SmartSDR+ |
| **RNN** | Recurrent Neural Network | Complex/varying noise (AI-based) | BigBend + Aurora, SmartSDR+ |
| **NRF** | Noise Reduction Filter | Steady broadband noise | BigBend + Aurora, SmartSDR+ |
| **ANFL** | Adaptive Notch Filter (Leaky) | Steady tones, power-line hum | All radios, SmartSDR+ |
| **ANFT** | Adaptive Notch Filter (FFT) | Multiple narrowband tones (up to 5) | All radios, SmartSDR+ |
| **APF** | Audio Peaking Filter | CW signal enhancement | All radios (CW mode only) |
| **WNB** | Wideband Noise Blanker | Wideband impulse noise | All radios |

"All radios", "BigBend" and "Aurora" in this table refer to FlexRadio models. "SmartSDR+" filters are dimmed, with the reason, when the radio reports it is not licensed for them.

### Mode-dependent availability

The seven client-side methods automatically switch off when an audible slice uses a mode outside the compatible mode list above. This also protects new digital waveform modes. The radio-side filters shown in each mode are:

| Mode | Radio-side filters shown | Hidden |
|------|-----------|--------|
| **USB/LSB** | NR, NB, ANF, NRL, NRS, RNN, NRF, ANFL, ANFT | APF |
| **CW** | NR, NB, APF, NRL, NRS, NRF | ANF, RNN, ANFL, ANFT |
| **RTTY** | NR, NB, NRL, NRS, RNN, NRF | ANF, ANFL, ANFT |
| **DIGU/DIGL** | NR, NB, NRL, NRS, RNN, NRF | ANF, ANFL, ANFT |
| **FM/NFM** | Hidden (OPT tab replaces DSP) | All |

## Known issues

- NR2 can sound scratchy or produce clicks and artifacts on voice ([#632](https://github.com/aethersdr/AetherSDR/issues/632)).
- NNR's **Premium** model makes receive audio choppy and broken up; the **Standard** model does not ([#5989](https://github.com/aethersdr/AetherSDR/issues/5989)).
- DFNR can switch itself back on in every profile after you turn it off and save the profile ([#4018](https://github.com/aethersdr/AetherSDR/issues/4018)).

## Troubleshooting

### Client-side noise reduction makes no difference

You are listening through the radio's own outputs (line out, headphone jack or front speaker). Client-side methods only process audio played on your computer.

1. Switch to PC audio.
2. If you must listen on the radio's outputs, use the radio-side filters (NR, NRS, NRL, RNN and so on) instead.

### A client-side method turns itself off, or its button is unavailable

The client-side methods automatically switch off for audible CW, digital and unrecognized modes. NNR is the exception when every audible slice is CW: it stays on and uses its CW-trained models. A voice and CW mix still switches it off. Muting that slice or returning it to a compatible mode restores the selected method. A method can also be disabled because your computer or build doesn't support it; its tooltip says why.

1. Switch back to a compatible mode (listed above) to make the methods available again.
2. In CW, use NNR, or the radio's NR and ANF.
3. If the method is disabled in a voice mode, hover over it in the AetherNR method row and read the tooltip. For BNR see [BNR GPU Noise Removal](./bnr-gpu-noise-removal.md); NR4 needs a build with `libspecbleach`; MNR is macOS only.

### NNR sounds worse than no noise reduction

The AGC is riding the noise floor. NNR runs after the AGC, and an AGC on the noise floor moves the level faster than NNR's level tracker can follow.

1. Raise the AGC threshold (AGC-T) as far above the noise floor as is practical.
2. Lower NNR's **Strength** if the result still sounds unnatural.

### Audio sounds watery or changes tone

Too many filters are stacked, or a filter is on with no matching noise present.

1. Turn off filters whose target noise isn't present (see [Choosing a method](#choosing-a-method)).
2. If you stack radio-side NR with a client method, keep the radio-side level light.
3. Use **BYPASS** in AetherRX to compare processed and unprocessed audio.

## See also

- [NR2 Noise Reduction](./nr2-noise-reduction.md)
- [BNR GPU Noise Removal](./bnr-gpu-noise-removal.md)
- [Aetherial Audio](./aetherial-audio.md)
- [RX Controls](./rx-controls.md)
- [Copy Assist](./copy-assist.md) transcribes the audio after client noise reduction, so cleaner audio also means a cleaner transcript.
