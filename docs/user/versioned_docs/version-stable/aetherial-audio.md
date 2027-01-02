---
title: "Aetherial Audio"
slug: "/aetherial-audio"
description: "Aetherial Audio is AetherSDR's client-side audio processing."
---

Aetherial Audio is AetherSDR's client-side audio processing. It runs on your
computer, independent of the radio's own DSP, and comes as two windows:

- **AetherTX** — the transmit voice chain: RN2 noise reduction, tube preamp,
  EQ, multiband, CFC, compressor, exciter, reverb, AetherVoice and a brickwall
  limiter.
  Open it with the **AetherTX** button on the **DSP** tab of the VFO flag, or
  from **Tools → AetherTX...**
- **AetherRX** — the receive chain: [diversity](./diversity-and-esc.md#auto-esc),
  [AGC](./aetherrx-agc.md), noise reduction, gate, EQ, compressor, tube, exciter
  and an output meter. Open it with the **AetherRX** button on the same tab, or
  from **Tools → AetherRX...**

The two chains keep completely separate settings, so you can shape your
microphone for transmit and the band for listening without one disturbing the
other.

> **Upgrading from an older version:**
> - The old *Aetherial Audio Channel Strip* window is gone. Its transmit half
>   is now AetherTX and its receive half is AetherRX.
> - Channel-strip presets are retired. The first time you open the new
>   windows, each saved preset is split once into a TX profile and an RX
>   profile, so nothing is lost.
> - The **LIM** final limiter on the transmit Final Output stage is now a true
>   brickwall with look-ahead, and it is **on by default** at a −0.5 dB ceiling
>   with 1.5 ms of look-ahead. An installation that has saved a LIM setting
>   (by changing anything in Final Output or applying a TX profile) keeps it;
>   one that never did gets the new default. To get the new limiter on an
>   installation saved with LIM off, turn LIM on in Final Output.
> - **BYPASS** is remembered across restarts.
> - AetherTX's **Gate** and **De-esser** are gone. If you had the TX gate on,
>   **RN2** was switched on for you. An old profile that does not set RN2
>   itself sets it to match its gate, on or off. A chain order still at the
>   old default becomes the new one, with **Tube** first; an order you
>   changed keeps its order without either stage. Old gate and de-esser
>   settings are ignored.
> - The compressor's **Drive** and **Phase** are saved in AetherTX profiles.
> - AetherTX's **Compressor** is really off when it is off. Its **Drive**,
>   **Phase** and **Limiter** used to run on. If you used one of them that way,
>   the stage is now on at **Ratio** 1:1, with your Drive as **Makeup**, and
>   sounds as before; an old profile does the same when you load it. The ratio
>   and makeup it had saved are written to the log.

<img src="/img/screens/aethertx.png" width="720" alt="AetherTX window. The left column lists the transmit chain: Tube, EQ, Multiband, CFC, Compressor, Exciter, Reverb, AetherVoice (selected and switched on) and Final Output, with the MIC and TX lamps, REC, PLAY, ON AIR, a settings gear and BYPASS below. The right side shows AetherVoice: the Contest, DX and Rag Chew switch above a dial from Natural to Pile-up, set to 75 percent." />

*The AetherTX window: the transmit processing chain on the left, the selected stage's controls on the right.*

New to AetherTX? The [AetherTX Guide](./aethertx-guide.md) explains each stage in
plain words, with moving pictures. This page is the reference.
Colors named here are those of the AetherSDR 2027 theme.

## Requirements

AetherTX needs a computer microphone. AetherRX has no requirements: it
processes the receive audio the radio already sends you.

AetherTX processes a microphone connected to **this computer**. A mic plugged
into the radio bypasses it. The window shows a notice that names the fix
whenever the audio path is wrong:

- On a FlexRadio, set **Microphone source** to **PC** in the Phone/CW (P/CW)
  applet.
- On a radio that takes its transmit audio over the network (such as a
  networked Icom), turn on **PC Audio** in the title bar.
- On a radio that takes its transmit audio from this computer (such as a
  networked Icom or a Hermes-Lite 2), connect a microphone to the computer
  when the notice says no audio input device was found. Without one,
  AetherTX has no input, and a Hermes-Lite 2 transmits no voice at all.
  CW, TUNE and DAX/TCI are not affected. On a Hermes-Lite 2 (a radio this
  computer modulates), the first voice transmission in that state also shows
  the notice on the panadapter. It does not stop the transmission.

While the path is wrong, AetherTX refuses to open. AetherRX stays available.

DAX/TCI transmit audio (WSJT-X, fldigi and other digital-mode programs) and
RADE digital voice never pass through AetherTX, so their tones reach the radio
unshaped.

## Using the AetherTX and AetherRX windows

AetherTX and AetherRX share one layout:

- **The tab column on the left is the chain.** Each stage has a row with an
  enable checkbox and a drag grip. Tick the box to switch the stage on, and
  drag its grip to change the order the audio meets the stages. To move a
  stage with the keyboard, focus its grip and press **Up** or **Down**. The
  order is saved.
- Click a row to show that stage. Every stage page has the same shape:
  switches along the top, the display under them, and every knob in one row
  at the foot.
- Knobs accept typed values as well as dragging.
- The foot of the tab column holds the live controls: a **REC / PLAY** pair,
  **BYPASS**, and a **Settings** gear for the profile library.
- **The window itself.** Neither window has a title bar. Drag any empty
  part of it to move it, and drag an edge or corner to resize it. Close it
  with the round **✕** in the top-right corner, **Esc**, or **Ctrl+W**
  (**⌘W** on macOS). Each is a window of its own, with its own taskbar entry,
  so you can minimize it from the taskbar or park it on another monitor.
  **View → Frameless Window** does not apply to them. Pressing **Return** in
  a knob's value field only commits the value.
- Both windows open at the same size every time. Where you leave them is
  remembered.

Right-clicking a DSP button elsewhere in the app (for example on the VFO flag)
still opens a quick parameter popup without opening either window.

## Using AetherTX

### Signal path

The transmit voice chain runs at a fixed **48 kHz in floating point**. The
microphone is captured at whatever rate the device negotiates, converted to
float once and brought to 48 kHz. After the chain, a single high-quality
conversion takes it to the radio's 24 kHz transport rate, with dither, before
the one final conversion to 16-bit.

```
PC mic → (RN2) → Tube → EQ → Multiband → CFC → Compressor
       → Exciter → Reverb
       → AetherVoice → Final Output (Quindar, limiter, meters) → radio
```

The seven stages from Tube to Reverb are the reorderable chain; the order above is the
default. An order you saved before Multiband and CFC existed keeps your order,
with those two right after the EQ. **RN2** is not a chain stage: when it is on it always runs first,
ahead of every stage, so the tube and everything after it work on denoised
audio. Its switch is on the **Tube** page. **AetherVoice** is not a chain stage
either: it always runs last before Final Output, so its row has no grip.

AetherTX has no gate or de-esser. RN2 keeps room noise out of your pauses,
with no threshold to set. To tame sibilance, use a gentle EQ cut around
5–7 kHz. AetherRX has its own gate.

### Stages

| Tab | What it does |
|---|---|
| **Tube** | Dynamic tube preamp/saturator. Also holds the **RN2** microphone noise reducer, which runs before it. |
| **EQ** | Parametric EQ with an optional reference target curve. |
| **Multiband** | Four slow compressors side by side, for an even tone, with one **Amount**. Off by default. See [Multiband](#multiband-aethertx). |
| **CFC** | Continuous Frequency Compressor: compression and post-EQ as curves over frequency, for tone. Off by default. See [CFC](#cfc-aethertx). |
| **Compressor** | Compressor with Drive/Phase peak-to-average (PAPR) controls and its own brickwall limiter. |
| **Exciter** | Harmonic exciter. |
| **Reverb** | Freeverb room reverb. Off by default. |
| **AetherVoice** | Makes SSB speech easier to copy through noise at the same peak power. Off by default. See [AetherVoice](#aethervoice-aethertx). |
| **Final Output** | Final limiter (**LIM**), DC block, test tone, Quindar tones, output meters with **HOLD**, and a waveform scope. |

To measure how clean your transmitted signal is while you talk, open
**Tools → TX Linearity...**. See [TX Linearity Check](./tx-linearity-check.md).

### REC / PLAY: the transmit monitor

**REC** records up to 30 seconds of processed transmit audio without keying
the radio. Click it again to stop early; playback then starts by itself.
**PLAY** plays the capture back; click it during playback to cancel. The
receive audio is muted while recording and playing back so you hear only your
own voice.

Use it to tune the chain without putting a signal on the air: record a test
phrase, listen, adjust a stage, record again. A phrase such as "The quick
brown fox jumps over the lazy dog. Five or six big jet planes flew over the
quiet countryside" covers most sounds.

Each recording is also written to `pudu_monitor.wav` in the system temporary
folder, overwritten every time, so you can inspect it in an audio editor.

#### SEND: put the recording on the air

**SEND** transmits the recording once, as AetherTX processed it, and then
unkeys. It always sends AetherTX's version, also with **ON AIR** on. While it
transmits, the button reads **STOP** and the window says **Transmitting a
recording**.

These end it, and it never resumes: **STOP**, **Esc**, switching **MOX** off,
closing AetherTX, losing the connection, or changing the band, the mode or the
transmit slice. Your PTT also ends it: that press only unkeys, and the next one
puts your microphone on the air. PTT at the radio itself does the same on
FlexRadio, and on a Hermes-Lite 2 whose gateware has a PTT input. Other radios
do not report it, so use **STOP** or **Esc** there.

It needs a voice mode, and works where the [voice keyer](./dvk-panel.md) on this
computer does. Only one of the two can transmit at a time.

#### ON AIR: hear what the radio puts out

**ON AIR** records your signal after the radio and amplifier, through the
sampler input. It needs a radio that can hear its own transmitter; see
[TX Linearity Check](./tx-linearity-check.md) for the input.

1. Choose the sampler input in **Tools → TX Linearity...**, if you have not yet.
2. Turn on **ON AIR** and press **REC**. The button shows **KEY UP** when it is
   ready.
3. Transmit and talk. **REC** does not key the radio; click it to cancel.
4. Stop transmitting. The recording plays by itself.

The button names the input it listens to. The transmit antenna, such as **ANT1**,
is the radio alone, and works only on some radios; a coupler behind the amplifier,
such as on **RX_A**, includes the amplifier. [Set up the sampler input](./aethertx-record.md#set-up-the-sampler-input)
shows how.

Both versions of the same words are kept. Turn **ON AIR** off and on, also
during playback, to compare what AetherTX sent with what went out. They play
equally loud. On-air audio passes through a plain receiver without automatic
gain or noise reduction.

It works in SSB, AM, FM and digital modes, not in CW. With a separate sampler
input, receive audio is muted for about a second when you choose it, and while
you transmit. Nothing plays while you transmit. If a message says the sampler
was too strong, reduce its level: the distortion you hear is the receiver's.

The on-air version is also written to `pudu_monitor_on_air.wav`.

### BYPASS

**BYPASS** switches every transmit stage off at once, including RN2 and AetherVoice, so the
microphone reaches the radio unprocessed. Click it again to restore exactly
the stages that were on. It is the quickest A/B test of what the chain is
doing.

### MIC and TX indicators

At the foot of the tab column, **MIC** lights when the PC microphone is
selected and DAX is off, which means the chain really is in the transmit
path. On a Hermes-Lite 2 (a radio this computer modulates), it also needs an
audio input device on this computer. **TX** lights while you are transmitting
on your own slice.

## Using AetherRX

AetherRX processes the audio the radio is already sending you, so there is no
routing to set up. The radio's own AGC, noise blanker and noise reduction run
first; AetherRX adds finishing on top.

### Stages

| Tab | What it does |
|---|---|
| **AetherNR** | The client-side noise-reduction methods (NR2, RN2, NR4, MNR, BNR, DFNR and NNR) with their full settings, and a picture of what they take out. Always first. See [DSP Noise Mitigation](./dsp-noise-mitigation.md). |
| **Gate** | Expander or gate, useful for knocking down hiss between overs. |
| **EQ** | Parametric EQ. The page also draws the slice's receive filter edges; dragging an edge changes the receive filter. |
| **Compressor** | Gentle levelling between loud and quiet stations. |
| **Tube** | Saturation for warmth, in small doses. |
| **Exciter** | Presence and body. |
| **Final Output** | Output trim, **MUTE** and **BOOST**, output meter and waveform scope. Always last. |

Gate, EQ, Compressor, Tube and Exciter are the reorderable chain. There is no
reverb on receive.

### REC / PLAY and TX Playback

AetherRX's **REC / PLAY** pair records and plays back received audio through
the same path as the record and play buttons on the VFO flag.

Right-click **PLAY** for **TX Playback**, which transmits the last client-side
recording on the active slice. Select it again to stop. Playback is capped at
the idle timeout set in the recording settings (**Settings → Radio Setup... → Audio**), and the
transmitter is released if anything refuses or the radio disconnects. It doesn't
transmit while the TX slice is in [RAD2](./rade-digital-voice.md), which sends only
the microphone.

### BYPASS

RX **BYPASS** suppresses every receive stage at once, AetherNR included, so you
hear the radio's audio unprocessed. Click it again to restore whatever was on,
including the noise-reduction method that was running.

### What is useful on receive

- **EQ:** pull harshness out of bright stations, add body to thin ones, tame a
  fatiguing midrange bump over a long contest. Boosting above your receive
  filter is wasted.
- **Gate in Expander mode:** knocks down inter-syllable hiss on a noisy band
  without the pumping of a hard gate.
- **Compressor at a low ratio** (1.5:1 to 2:1, 2–4 dB of reduction): evens out
  strength differences in a pile-up so you are not riding the AF gain.
- **Tube and Exciter:** a little warmth or presence on thin stations. Easy to
  overdo.

What to avoid: heavy compression lifts weak signals and noise along with
strong ones, which is the radio's AGC job; and high tube drive just adds
harmonic mud to a noisy band.

## Using profiles

The **Settings** gear at the foot of each window opens its profile library
(**AetherTX Settings** or **AetherRX Settings**). A profile is the whole chain:
every stage's settings, which stages are on, and their order. An AetherRX
profile also records the active noise-reduction method.

<img src="/img/screens/aetherrx-profiles.png" width="460" alt="AetherRX Profiles dialog. It explains that a profile is the receive chain, every stage's settings, which are on, their order and the noise reduction method, and that loading one leaves the transmit side alone. An empty profile list sits above Save..., Load, Delete, Import... and Export... buttons, with the note No profiles yet, Save... stores the chain you have set up now, and a Close button." />

*The AetherRX Profiles dialog, opened from the gear button at the foot of the stage column.*

| Button | Action |
|---|---|
| **Save…** | Store the chain as it is now under a name (asks before replacing an existing name) |
| **Load** | Apply the selected profile (double-click does the same) |
| **Delete** | Remove the selected profile |
| **Import…** | Read a profile from a JSON file and save it under a name you choose |
| **Export…** | Write the selected profile to a JSON file to share or back up |

Loading a TX profile leaves the receive side alone, and the other way round.

Individual settings live in AetherSDR's settings database; you can inspect
them with **Settings → Settings Browser...** (see [Settings and Backups](./settings-and-backups.md)).

## Reference

The ranges below are the knob ranges in the current windows.

### Gate (AetherRX)

Knocks down hiss between overs. AetherTX has no gate: use **RN2** on the Tube
page.

**Mode:** **Gate** (hard, snaps to 10:1 ratio and −40 dB floor) or
**Expander** (gentle, snaps to 2:1 and −15 dB). Switching mode changes only
ratio and floor; every other knob stays where you put it.

The picture shows the received level of the last 4 seconds (thin) and what the
gate let through (bold); gold is what it held back. The solid line is **Thresh**;
drag it to move it.
The gate closes again below the dashed line. On the right is how loud each input
level comes out.

**Peek:** look-ahead, in steps of Off, 1, 1.5, 3 and 5 ms, so the gate opens
before a transient instead of clipping its start.

| Knob | Range | What it does |
|---|---|---|
| **Thresh** | −80 to 0 dB | Level below which the gate begins to close |
| **Return** | 0 to 20 dB | Hysteresis: opens above Thresh, closes below (Thresh − Return) |
| **Hold** | 0 to 500 ms | Time the gate stays open before release starts |
| **Release** | 5 to 2000 ms | How fast the gate closes after the signal drops |
| **Floor** | −80 to 0 dB | Maximum attenuation the gate applies |
| **Ratio** | 1 to 10 : 1 | Steepness of the expansion |

**Example: hiss between overs.** Start in **Expander**. Set **Thresh** just
above the band noise and below the quietest speech you want to hear, **Release**
about 80 ms, **Floor** −15 dB so the band never goes completely dead, and
**Return** about 3 dB so the gate doesn't flutter near the threshold.

### EQ

A parametric EQ with ten bands by default (high-pass, low shelf, peaking
bands, high shelf and low-pass), each with frequency, gain and Q. Drag band
handles on the response curve, or select a band and type values. Screen
readers announce the band number and parameter for each edit field.

The picture shows what the EQ does to the audio right now. In AetherTX that is
your voice, in AetherRX (**Audio in**, **Audio out**, **RX filter**) the received
audio:

- **EQ curve** is the bright line: above the middle it boosts, below it cuts.
  Each band's part has the color of its dot, its button above and its values
  below.
- **Voice in** (thin) and **Voice out** (bold) are your voice before and after
  the EQ. Where the bold line stands higher, the EQ lifted it.
- **Peaks** is the highest the output has been lately.
- **TX filter** marks the edges of the radio's transmit filter; what lies in the
  darker areas outside is not sent. Drag an edge to change the filter.

A hollow dot is a band that is off; grab it to turn it on. The spectrum rests
when no audio comes, and the picture turns
gray while the EQ is off. It still shows your voice then, as it is, so that you
can look at it before you switch the EQ on.

In AetherRX, the **OUT** strip below the EQ curve displays the post-EQ level,
with its numeric readout at the end of the strip. In AetherTX it also sets the
output gain: the handle is the gain, and the small mark under the strip is 0 dB.

On radios that use your computer for graphic EQ, the **EQ** applet controls
the first eight bands of the corresponding AetherRX or AetherTX EQ. You can
edit those bands or switch the EQ off while disconnected. The change takes
effect on the computer immediately.

Toolbar controls:

<img src="/img/screens/aethertx-eq.png" width="720" alt="AetherTX window with EQ selected in the stage column. Ref, Smoothing, Peak Hold, filter family and Reset controls run along the top, above a row of filter-shape buttons. The main area draws the EQ curve as a bright line with colored dots for its bands: a low cut, a dip at 320 Hz, a boost at 2.4 kHz and a high cut. Behind it are the spectra of the voice before and after, between dashed lines marked TX filter, over a frequency scale from 20 Hz to 20 kHz with the E-SSB, SSB and AM / FM ranges. The bands' frequency, gain and Q are listed beneath, above an output level strip with a gain handle." />

*AetherTX with the EQ stage selected.*

- **Ref:** overlays a reference target curve (dotted): Off, AT&T 1959, Heil DX,
  Astatic D-104, Shure 444 or Heil HC-5. It is a visual guide only; it does
  not change the audio.
- **Smoothing:** fractional-octave smoothing of the analyzer trace (display
  only).
- **Peak Hold:** freezes the analyzer's peak trace at the highest level at each pitch.
  Use it to [find the peaks and holes in your voice](./aethertx-eq.md#find-the-peaks-and-holes-in-your-voice).
- Filter family for the high-pass and low-pass slopes: **Butterworth**,
  **Chebyshev**, **Bessel** or **Elliptic**.
- **Reset** returns every band to its default.

When AetherTX's EQ is in use, leave the radio's own TX EQ flat.

**Example: male voice, dynamic mic.** High-pass at 80 Hz to remove handling
noise; −3 dB around 200 Hz to cut mud; −2 dB around 500 Hz to scoop
boxiness; low-pass at your SSB filter width (about 3 kHz). Then raise **OUT**
until you are as loud as before. Only if it still lacks presence, add +2 dB at
2.5 kHz. For a bright condenser mic, pull back 2–4 kHz and roll off above 4 kHz.

### Multiband (AetherTX)

Splits your voice into four broad parts and evens out each one by itself: a
boomy word no longer pulls the rest of your voice down with it, and a sharp "s"
is held back without dulling the vowels. Multiband ships **off**.

[Compression Explained](./aethertx-compression.md) compares Multiband, CFC, the
Compressor and the radio's **PROC**.

**Multiband is a tone control.** It shapes how your voice sounds. It does not
make you easier to copy in noise: tests of multiband compression on speech found
no reliable gain. If you use [AetherVoice](#aethervoice-aethertx), which is built
for copy, keep Multiband gentle or off.

The picture shows your voice in its four parts, low to high. Blue is how strong
that part is right now. When it rises past the dashed **threshold** line, the
band holds it back: gold comes down from the top, and the number says by how many
dB. Drag a line between two parts to move the crossover, or click its frequency
under the picture and type one (900, 900 Hz and 2.4k all work; Enter sets it,
Esc leaves it as it was). Drag a dashed line to move that band's threshold.

The knobs are laid out as on the Compressor. **Amount**, on the right,
is for all four bands. The other five are for the band you choose with the buttons
under the picture or by clicking its part; a line leads from that button to them. The handle on the
**Out** meter is the output level.

Most operators need one knob, **Amount**. At 0 % your voice passes unchanged, at
50 %, where it starts, loud and soft in each band come about 1 dB closer together,
and at 100 % the bands work at their full settings. The settings it starts with
keep the average loudness and the peaks of ordinary speech about the same, so
turning **Amount** up makes your voice more even, not louder. Quiet sounds and
room noise come up a little, by 1 to 2.5 dB at 50 %.

| Control | Range | What it does |
|---|---|---|
| **Amount** | 0 to 100 % | How much of every band's compression and makeup is applied |
| **Out** handle | −12 to +12 dB | Level after the four bands are put back together |
| **Low / Low-mid** crossover | 80 to 500 Hz | Where the first band ends. Starts at 250 Hz |
| **Low-mid / High-mid** crossover | 400 to 2000 Hz | Starts at 900 Hz |
| **High-mid / High** crossover | 1500 to 5000 Hz | Starts at 2400 Hz, so the top band has work to do in an ordinary SSB filter. Raise it for eSSB |
| **Threshold** (per band) | −60 to 0 dB | The level at which the band starts to compress. Starts at −38, −32, −40 and −46 dB, low to high |
| **Ratio** (per band) | 1:1 to 10:1 | How firmly it holds back what is above. Starts at 3:1 |
| **Attack**, **Release** (per band) | 1 to 200 ms, 20 to 2000 ms | How fast it holds back and lets go. Starts at 30, 20, 12 and 8 ms, and 300, 220, 180 and 140 ms |
| **Makeup** (per band) | −12 to +12 dB | The band's level after compression. Starts at 5.5, 5.5, 6 and 7 dB |
| **Bypass** (per band) | On / Off | Leaves the band as it is |
| **Solo** (per band) | On / Off | For listening only, see below |

A crossover keeps some distance from its neighbors and stops there. The four
bands add up to a flat response while none of them compresses and no makeup is
set, and Multiband adds no delay.

**Solo** lets you hear one band while you set it. AetherTX cannot play your
processed voice live, so press **REC**, talk, and listen with **PLAY**; nothing
is transmitted. While a solo is on, a bright bar over the picture says so and the
parts you don't hear go dark. If you do key up with a solo on, every band goes out
all the same, and the picture says that instead. Solo ends when you leave the
page, and it is never saved.

**Pitfall:** makeup raises room noise along with your voice. Switch RN2 on ahead
of it, and use the Compressor after it lightly, or leave it off.

### CFC (AetherTX)

The Continuous Frequency Compressor from WDSP, the DSP library behind
OpenHPSDR radios. Instead of splitting your voice into a few fixed bands, it
compresses every frequency by its own amount, set by a curve: you can drive the
low end harder without the whole voice ducking, or add presence without making
the lows boom. A second curve, the post-EQ, reshapes the result. CFC ships
**off**.

**CFC is a tone control.** It shapes how your voice sounds. It does not make you
easier to copy in noise: listening models that scored speech with and without it
found no gain, and CFC driven hard made speech harder to understand. If you use
[AetherVoice](#aethervoice-aethertx), which is built for copy, keep CFC gentle or off.

On a Hermes-Lite 2 the radio has its own CFC in **TX proc**. Only one of the two
runs, never both (see [who runs each function](./hermes-lite-2.md)).

The upper picture shows the result, low pitches left and high ones right, from
20 Hz to 20 kHz as on the EQ page:

- **Blue** is your voice going in, **light blue** what comes out, on the same scale.
- The **dashed line** is where holding back starts. What rises over it is held
  back, in **gold**. Under it your voice is only moved up or down, so light blue runs
  beside blue.
- The line on top says the same in numbers: the most being held back right now at
  any pitch, and how far quiet sound between 300 Hz and 3 kHz is moved. With the
  starting settings and a voice that peaks around −9 dB, expect 0 to 4 dB held back.

The two curves below set that. White is **compression** (filled points, 0 to
20 dB): the higher it is at a pitch, the lower the dashed line above, and the more
is held back there. **Pre-comp** brings the whole line down. Light blue is **post-EQ**
(hollow points, −20 to +20 dB, gray and dashed while Post-EQ is off): it turns what
comes out up or down at each pitch, and **Post** does so at every pitch.

- **Drag a point** to move its band in frequency, and that curve up or down.
  A band can't pass its neighbors.
- **Double-click** empty space to add a band (up to ten); **right-click** a point
  and choose **Remove band** to remove one (at least two stay).
- Under the curves, the arrows beside **Band** pick a band, and a line leads from
  it to its three knobs. Click a knob's number to type it exactly. **+** adds a
  band and **−** removes the picked one, so everything here works from the
  keyboard too.

How compression works here: a band's level is gain applied before a ceiling.
Quiet sound at that frequency comes up by the full amount; loud sound is held
at the ceiling, so the louder the input the less it is raised. Between bands,
the curves are straight lines in frequency.

| Control | Range | What it does |
|---|---|---|
| **Compression** (per band) | 0 to 20 dB | Compression at that frequency |
| **Post-EQ** (per band) | −20 to +20 dB | Post-EQ at that frequency, applied after compression when **Post-EQ** is on |
| **Frequency** (per band) | 10 to 9990 Hz | Where the band sits |
| **Pre-comp** | 0 to 36 dB | Compression added at every frequency alike |
| **Post-EQ** | On / Off | Applies the post-EQ curve after the compression. Off, the voice is brighter with the starting settings. Default on |
| **Post** | −40 to +20 dB | Gain after everything else, with Post-EQ on or off |
| **FFT** | 2048 to 16384 | Frequency resolution, and the delay CFC adds (below) |

**FFT size and delay.** CFC analyzes your voice in blocks, and every block costs
delay. **Delay**, over the knob, is what it adds; rest the pointer on it to see
how much longer transmit is held for it when you release PTT:

| FFT size | Adds | Resolves |
|---|---|---|
| 2048 (default) | 43 ms | 23 Hz |
| 4096 | 85 ms | 12 Hz |
| 8192 | 171 ms | 6 Hz |
| 16384 | 341 ms | 3 Hz |

That delay sits between your voice and your RF. So that the end of your last
word still goes out, transmit stays on that much longer when you release PTT
with the PC mic in a voice mode (50 ms at 2048, 90 ms at 4096, 350 ms at 16384;
AetherVoice's 60 ms adds to it). When you press PTT, the first moment is silent
for the same time, and then come your words from the press on: nothing you said
before it is sent. 2048 resolves voice bands well;
go larger only for very narrow, low-frequency shaping. Changing the size while
you talk crossfades to the new size with no gap.

The first time you turn CFC on, it starts from settings tuned on speech:

| | 200 Hz | 600 Hz | 1200 Hz | 2200 Hz | 3500 Hz |
|---|---|---|---|---|---|
| **Compression** | 0 dB | 0 dB | 5 dB | 7 dB | 8 dB |
| **Post-EQ** | +3.5 dB | +3.5 dB | −2 dB | −4.5 dB | −5.5 dB |

with **Pre-comp** 28 dB, **Post-EQ** on and **Post** −29 dB. Pre-comp lifts your
voice to the ceiling, where the compression works, and **Post** takes the lift back
out. They bring loud and soft in the lows and mids about 2 dB closer together at a
normal microphone level, at about the same average loudness. On a very quiet
microphone they hardly act, and on a hot one they hold back more.

If you change **Pre-comp**, move **Post** the other way to keep the loudness.
Double-click a knob to return it to its starting value. A band's three knobs have
one while there are still five bands.

**Setting levels:** use your voice, not the **TONE** button. A steady tone puts
all its power at one frequency, where CFC holds it far down: at the settings
above, a -6 dBFS tone comes out near -28 dBFS. A voice keeps its loudness
within about 3 dB.

**Pitfall:** CFC raises quiet sound, so room noise between words rises with it, by
1 to 2.5 dB with the starting settings and by 3 to 4 dB together with Multiband's.
Switch RN2 on ahead of it, and keep the Compressor after it gentle.

### Compressor

Levels the signal: brings quiet syllables up and holds loud ones back.

On a Hermes-Lite 2, your saved **Compressor** on/off setting stays in effect
when the radio reconnects after you restart AetherSDR.

On a Hermes-Lite 2, **PROC** in the Phone/CW applet switches this compressor,
and its **NOR** / **DX** / **DX+** setting writes the compressor's settings:

| Level | Threshold | Ratio | Makeup |
|---|---|---|---|
| **NOR** | −18 dB | 2.5:1 | +4 dB |
| **DX** | −24 dB | 4:1 | +8 dB |
| **DX+** | −30 dB | 6:1 | +12 dB |

All three set Attack 5 ms, Release 120 ms and Knee 6 dB. A level you choose
while **PROC** is on takes effect at once; one you choose while it is off takes
effect when you turn **PROC** on, also after the radio reconnects. Turning
**PROC** off and on again, or switching the compressor here, keeps your own
settings. A compressor you switch off here while the radio is disconnected stays
off when it reconnects.

If you use **PROC** on a Hermes-Lite 2 and then connect to a FlexRadio or a
transmit-capable Icom, AetherSDR switches off the compressor that **PROC**
controlled. The radio handles speech processing and your compressor settings
stay available. If you enabled the compressor only in AetherTX, it stays on.

<img src="/img/screens/aethertx-compressor.png" width="720" alt="AetherTX window with Compressor selected in the stage column. A Limiter button and a Ceiling slider sit at the top. The compressor's curve fills the center as a line of light, with the gain reduction as a lit wedge above its bend and as a large number, and two bars under the curve, Voice in and Voice out, whose lit loud part is narrower in the lower one. An input meter with the threshold handle is on the left, gain-reduction and output meters are on the right. Six knobs along the bottom read Ratio, Attack, Release, Knee, Drive and Phase." />

*AetherTX with the Compressor stage selected.*

The picture shows what the compressor is doing to your voice, or in AetherRX to
the received audio:

- **The curve** is what comes out for each input level, with makeup, Drive and
  the ceiling included. The bright dot is your voice on it.
- **The wedge** at the bend is the gain reduction in force. Its arcs trail the
  last moments, and the gold one marks the recent peak. The number is the same
  reduction in dB.
- **Voice in** and **Voice out** are how far your voice has reached from quiet to
  loud over the last few seconds. The lit part is louder than the threshold. The
  harder you compress, the narrower it comes out below. A dot in each bar marks
  this moment.
- Drag the **dashed line** to set the threshold and the **ring** on the bend to
  set the ratio (Shift for fine steps). The fader and the **Ratio** knob do the
  same.

It moves only while the stage is on and hears you. Switched off, it turns gray,
and nothing of the stage is in your audio: the limiter, Drive and Phase are off
too.
With the system's reduced-motion setting on, it shows the readings without
trails. A screen reader gets the reduction and the output level in words.

- **Threshold:** the vertical fader on the left, which doubles as the input
  meter, so you can set the threshold against your own voice peaks.
- **Makeup:** drag the handle on the **Out** meter (−12 to +24 dB). It can
  also be adjusted from the keyboard.
- **Limiter / Ceiling:** the compressor's own brickwall peak limiter and its
  ceiling (−24 to 0 dB, default −1 dB). The **Limiter** button glows red while
  it is clamping. This is separate from the **LIM** limiter on Final Output.

| Knob | Range | What it does |
|---|---|---|
| **Ratio** | 1:1 to 20:1 | How hard to compress above the threshold |
| **Attack** | 0.1 to 300 ms | Transient response |
| **Release** | 5 to 2000 ms | Recovery speed |
| **Knee** | 0 to 24 dB | Soft-knee width (0 = hard knee) |
| **Drive** | 0 to +18 dB | AetherTX only. Gain before the threshold so the compressor works harder; makeup follows it, so average power rises with the peaks. Default 0 |
| **Phase** | Off, 1–6 stages | AetherTX only. All-pass phase rotator that evens out lopsided voice peaks before compression, lowering peak-to-average ratio. 4 is the broadcast default. Dimmed while AetherVoice runs, which does this job itself |

Drive and Phase together are the PAPR controls: they raise your average
transmitted power without pushing peaks past the ceiling. They are hidden on
receive.

**Example: broadcast-style SSB.** Threshold about −20 dB, Ratio 4:1, Attack
20 ms (keeps consonants crisp), Release 150 ms, Knee 6 dB, makeup until peaks
sit around −3 dB on the Out meter, Limiter on with the ceiling at −1 dB. Aim
for 3–6 dB of gain reduction on peaks; more than 10 dB is obvious compression
that suits contests better than rag-chews.

### Tube

Analog-style saturation for warmth and harmonic color: the mic preamp, first
in AetherTX's default chain.

Each knob reports its name, value and range to a screen reader. Arrow keys adjust the focused knob, even with keyboard shortcuts on;
hold Shift for finer steps, use Page Up/Page Down for large steps, or use
Home/End for its minimum/maximum. Value
announcements wait until adjustments pause for 250 ms, and unchanged background
polling stays silent.

**RN2** (AetherTX only): the RNNoise microphone denoiser, at the left of the
Tube page's toolbar. It runs ahead of the tube and every other stage, so noise
is removed before anything can amplify it, and it replaces the gate AetherTX
used to have. Voice modes only, saved in the profile, and switched off by
BYPASS.

**Model:** the kind of circuit it follows. None copies one particular tube.

| Model | Circuit | What it adds |
|---|---|---|
| **A** | Push-pull amp: both halves of the wave rounded alike | Odd harmonics only, mostly the 3rd. Full and neutral |
| **B** | Cranked amp: bends sooner, then a flat ceiling | Odd harmonics, the 3rd about 5 dB stronger than in A. Edgy |
| **C** | Single-ended triode: the two halves treated differently | Odd and even harmonics, led by the 2nd. Warmest |

This holds with **Bias** at 0. **Bias** adds even harmonics to A and B, and more of
them to C. Above about 12 dB of **Drive** the three sound more and more alike.

The picture shows what the tube is doing to your voice, or in AetherRX to the
received audio:

- **Input to output:** the tube's curve, bent by the drive in force. The
  glowing points on it are your voice's own samples. Tone is a filter, so it
  moves them off the line.
- **Added harmonics:** what the curve adds to a tone at your voice's level, from the
  2nd harmonic to the 8th. Even ones are light blue, odd ones blue.
- **Voice in** and **Voice out:** the waveform going in, in blue, and coming
  out, in light blue, before **Output**.
- **The number** is the drive in force. **Envelope** moves it with your voice.
  It moves it up to 20 dB, or to where **Drive** stands if that is higher.

| Control | Range | What it does |
|---|---|---|
| **Drive** | 0 to 24 dB | How hard the signal hits the saturator |
| **Tone** | −1 to +1 | Tilt filter: negative darkens, positive brightens |
| **Bias** | 0 to 100 % | Asymmetry of the curve (more even harmonics) |
| **Envelope** | −100 to +100 % | Dynamic drive: negative eases drive on peaks, positive adds to it |
| **Release** | 10 to 500 ms | Envelope-follower release |
| **Output** | −24 to +12 dB | Output gain |
| **Dry/Wet** | 0 to 100 % | Blend of dry and saturated signal (parallel saturation) |

**Example: subtle warmth.** Model A, Drive 6 dB, Tone +0.2, Bias 15 %,
Dry/Wet 40 %, Output about −1 dB to match unity gain.

### Exciter

Adds sparkle at the top and body at the bottom. **Even** generates even
harmonics with asymmetric shaping (warmer); **Odd** generates odd harmonics
with symmetric shaping (edgier).

| Section | Knob | Range | What it does |
|---|---|---|---|
| Low | **Drive** | 0 to 24 dB | Low-frequency enhancement drive |
| Low | **Tune** | 50 to 160 Hz | Low-frequency corner |
| Low | **Mix** | 0 to 100 % | How much low-frequency enhancement is added |
| High | **Tune** | 1 to 10 kHz | High-frequency corner |
| High | **Air** | 0 to 24 dB | Amount of high-frequency harmonic generation |
| High | **Mix** | 0 to 100 % | How much high-frequency enhancement is added |

Your voice (in AetherRX, the received audio) hangs under the line, low tones on the left and high
tones on the right, and what the exciter adds rises over it on the same scale.
The number is the level of what is added, as a percentage of your voice. The
two marks are the **Tune** settings of Body and Clarity; drag them or use the
knobs.

**Pitfall:** stacking the exciter on top of a bright EQ shelf and heavy tube
drive gives a harsh, hyped sound. Pick one place to add brightness.

### Reverb (AetherTX)

Freeverb room reverb. Reverb trades intelligibility for size, so it ships
**off** and suits rag-chew or AM more than DX or contesting.

| Knob | Range | What it does |
|---|---|---|
| **Size** | 0 to 100 % | Room size |
| **Decay** | 0.3 to 5 s | Tail length |
| **Damp** | 0 to 100 % | High-frequency absorption in the tail (higher = warmer) |
| **PreDly** | 0 to 100 ms | Gap before the tail starts |
| **Mix** | 0 to 100 % | Dry/wet blend |

The picture is a look into the room. Your voice lights the opening, and every
sound travels inward from there, wall by wall, until it has faded. The times on
the floor say how long after you spoke. **PreDly** moves the first wall back,
**Size** sets how far apart the walls stand, **Decay** how deep the room is,
**Damp** how fast the light turns dull, and **Mix** how bright it is. The number
is the level of the reverb as a percentage of your voice.

**Example: subtle broadcast space.** Size 35 %, Decay 0.8 s, Damp 70 %,
PreDly 15 ms, Mix 8 %. Keep the reverb last in the chain; a compressor after
it squashes the tail. Pre-delay adds directly to the delay of the wet signal,
which you will notice on quick overs.

### AetherVoice (AetherTX)

Makes your voice easier to copy through noise, at the same peak power. Your
**average** power rises: by 2.4 to 3 dB, measured at the output of an amplifier, so
the whole station runs hotter.
It evens out the parts of speech that carry the words, then lifts the average
level under the same peak. It is meant for SSB. Tick **AetherVoice** in the
stage list to switch it on; it is off until you do.

The switch at the top sets how far down in pitch your voice goes. Each mode also
keeps its own slider position:

| Mode | Sends your voice from | Slider starts at |
|---|---|---|
| **Contest** (default) | 215 Hz with most filters, down to 165 Hz with a 50 Hz low cut | 75 % |
| **DX** | 100 Hz | 60 % |
| **Rag Chew** | 50 Hz | 20 % |

Set the low cut of the radio's transmit filter at or below that figure;
otherwise the filter removes the low end again and your peaks rise a little.
The lower the slider below, the more of the low end you hear.

:::tip
Switch **RN2** on, on the **Tube** page. AetherVoice also lifts room noise while
you pause, most of all in Contest. RN2 takes it out first.
:::

The arc is one slider, from **Natural** (0 %) to **Pile-up** (100 %). Drag it,
turn the mouse wheel over it, or use the arrow, Page and Home/End keys:

| Position | Use it for | What it costs |
|---|---|---|
| Up to 50 % | Good paths | Stays close to your natural voice |
| 50 to 75 % | Everyday use | Keeps most of the gain on weak signals, close to natural on clear ones |
| 75 to 100 % | Pile-ups and weak signals | Sounds hard on a clear signal |

While you speak, the ribbon inside the arc shows what the stage does to your
voice right now: it swells outward where a pitch range is lifted, dips inward
where it is held back, and glows where your voice is. Low pitches are on the
left. The thin outer ring is your signal's peak level against the stage's own
ceiling, and the gold mark its latest peak. The ribbon rests while you are
silent and goes dark while the stage is not in use. If your system asks for
reduced motion, the readings show without trails.

While it is on:

- It limits transmit audio to the range the page shows. The range follows the
  radio's transmit filter and the mode, from 215–2820 Hz with an ordinary SSB
  filter in Contest up to 6 kHz for **eSSB**.
- For eSSB, leave it off, or use **Rag Chew** at 20 % or less. It is made for weak
  signals, and costs you the natural sound that wide SSB is for.
- With a transmit filter above 6.5 kHz, AetherVoice stands by and your audio
  keeps its full width. The page says so. To use it, bring the filter's high cut
  down to 6 kHz.
- If the radio's transmit filter is narrower than the range, the page mentions
  it: the peaks rise a little in such a filter. AetherVoice still works well
  there, and AetherSDR does not change the filter.
- It delays your transmit audio by the figure the page shows, a few hundredths
  of a second. To make up for that, AetherSDR keeps the radio keyed about 60 ms
  longer when you release PTT. It sends nothing you say after the release. When
  you press PTT, nothing you said before is sent either: the first moment is
  silent, for the same delay, and then come your words from the press on. With
  the radio's VOX, which keys on your voice, the first words are sent as before.
  [CFC](#cfc-aethertx)
  adds its own delay to that while it is on. The hold covers only these two
  stages: on a Hermes-Lite 2 the end of your last word can still be cut, with
  them on or off (see
  [Releasing PTT](./hermes-lite-2.md#releasing-ptt)). The longer hold needs the
  **PC** mic and PTT handled by AetherSDR
  (see [TX off delay](./tx-controls.md#tx-off-delay)). With a PTT switch wired to
  the radio, or TCI PTT, hold the key a moment longer yourself.
- It does the job of the Compressor's **Phase** knob, so that knob is dimmed
  meanwhile and keeps its setting. The Compressor itself still runs if you switch it on.
  Start with it off, or with **Drive** at 0, and add it only if you hear a need.
- Leave the radio's own speech processor (**PROC**, or **COMP** on some radios)
  off. It would process your voice a second time, so the page warns you while it
  is on, with a **Turn PROC off** button. AetherSDR never switches PROC by
  itself, and it stays off when you switch the stage off again. On a Hermes-Lite
  2 the page warns about the radio's EQ, LVLR and CFC; switch those in TX proc.
- **AM and FM:** it was designed and tested for SSB. It also runs in AM and FM,
  where its peak limit still holds in the audio sent to the radio, but nobody
  has tuned it for them. FM transmitters usually raise the high pitches
  afterwards, which brings back part of the peaks.
- In a digital or CW mode it stands by, and DAX and TCI audio never reach it.

If the row reads **Not available**, a data file that comes with AetherSDR is
missing or damaged. The page says which. Reinstall AetherSDR.

### Final Output (AetherTX)

The last stage before the radio.

| Control | What it does |
|---|---|
| **LIM** | Final brickwall limiter at the end of the TX chain: no 48 kHz sample leaves the limiter above the ceiling. **On by default**, ceiling −0.5 dB |
| **DC** | 25 Hz high-pass that strips DC offset |
| **TONE** | 1 kHz test tone injected at the head of the chain; right-click for frequency and level |
| **QUIN** | Quindar tones on PTT engage and release; right-click for the editor (below) |
| **Trim** | Output gain, −12 to +12 dB |
| **Look-ahead** | 0 to 5 ms (default 1.5 ms). How far ahead LIM sees a peak coming, so it ramps down in time instead of clamping. It is also the delay LIM adds while it is on; 0 ms is an instant hard limit |
| **HOLD** | When lit, the **PK / RMS / GR / CRST** readouts latch the worst value since you engaged it. Click again to release |

The picture shows the peaks of the last 4 seconds on their way to the radio,
the newest at the right:

- **Ceiling** is the line no peak passes. Drag it, or the handle on the meter
  beside it, from −12 to 0 dB (default −0.5 dB).
- **Voice out**, in light blue, is what leaves for the radio. The closer it stands to
  the line, the more of the ceiling you use.
- **Held back**, in gold above the line, is what came in too loud and was turned
  down. A little on the loudest words is normal; gold on every word means the
  drive is too high.

It rests when no audio comes, and turns gray with LIM off. Trim, DC and the
meters still work then.

The meter shows the output level on the same scale, with a gold mark at the
highest peak of the last 1.5 s. Focus **Limiter ceiling** on it and use the
arrow keys to adjust the ceiling in 0.1 dB steps (Ctrl for 1 dB). **Home**
selects −12 dB and **End** selects 0 dB.

**PK** and **RMS** are the peak and average output level, **GR** is how far LIM
turns the peaks down, and **CRST** is how far the peaks stand over the average.
**OVR** latches red on a clip and clears itself; **LIMIT** lights while the
limiter is clamping, and **Lim** is the share of the last seconds it did. The
waveform scope below shows what you are sending.

LIM holds its own 48 kHz output samples under the ceiling. The conversion to
the radio's 24 kHz rate after it can overshoot that slightly between samples,
and LIM cannot hold the SSB RF envelope, which can rise a few dB above the
highest audio sample.

#### Quindar tones

NASA's Apollo-era voice-loop chirp: a 2525 Hz tone when you key and 2475 Hz
when you unkey. Right-click **QUIN** to set:

- **Style:** Tone (the classic chirp) or Morse (sends "K" and "BK").
- **Level:** −20 to 0 dBFS.
- **Tone:** intro and outro frequency (2400–2700 Hz) and duration
  (100–500 ms).
- **Morse:** speed (20–60 WPM) and pitch (400–1200 Hz).
- **Test intro / Test outro** audition the tone locally without keying.

### Final Output (AetherRX)

Output **Trim** (−12 to +12 dB), **MUTE** and **BOOST**, with a level meter
(the gold mark is the peak) and a waveform scope, so you can match the processed receive path against the
dry one. **Zoom** (1 to 6x) makes the waveform taller, **Window** (1 to 20 s) sets how
much time it shows. Neither changes the sound.

### Starting points by mic and voice

Tune from here; don't just load and transmit. Record yourself with REC/PLAY
after every change.

#### Dynamic broadcast mic (e.g. SM7B), male voice

| Stage | Setting |
|---|---|
| RN2 | On if the room is noisy |
| EQ | HPF 80, −3 @ 200, +3 @ 2k, +1 @ 3.5k, LPF 3.1k |
| Compressor | Ratio 4:1, Attack 25, Release 150, makeup +5, Limiter on at −1 |
| Tube | Model A, Drive 6, Tone +0.2, Dry/Wet 40 % |
| Exciter | Even, low Mix 20 %, high Air 6, high Mix 20 % |
| Reverb | Off, or Size 30 %, Decay 0.7 s, Damp 70 %, PreDly 15 ms, Mix 6 % |

#### Condenser mic, female voice

| Stage | Setting |
|---|---|
| RN2 | On if the room is noisy |
| EQ | HPF 100, −2 @ 400, −2 @ 3k, +2 @ 5k, LPF 3.1k |
| Compressor | Ratio 3:1, Attack 20, Release 120, makeup +4 |
| Tube | Model C, Drive 9, Bias 20 %, Dry/Wet 45 % |
| Exciter | Even, low Mix 15 %, high Mix 10 % |
| Reverb | Off |

#### Contest / DX punch

| Stage | Setting |
|---|---|
| RN2 | On |
| EQ | HPF 200, +2 @ 500, −3 @ 1k, +5 @ 2.5k |
| Compressor | Ratio 8:1, Attack 10, Release 100, makeup +8, Limiter on; try Drive +6 and Phase 4 |
| Tube | Model B, Drive 12, Dry/Wet 60 % |
| Exciter | Odd, high Air 12, high Mix 40 % |
| Reverb | Off |

## Troubleshooting

### You changed a knob and nothing happened

The stage is switched off, the chain is bypassed, or (on AetherTX) the chain
is not in the transmit path.

1. Check that the stage's checkbox is ticked in the tab column.
2. Check that **BYPASS** is not lit.
3. On AetherTX, check that **MIC** is lit. If it is not, fix the audio path as
   described in [Requirements](#requirements).

### AetherTX won't open

The audio path is wrong. The message names the fix.

1. On a FlexRadio, set **Microphone source** to **PC** in the **P/CW** applet.
2. On a radio that takes its transmit audio over the network, turn on
   **PC Audio** in the title bar.
3. If the message says no audio input device was found, connect a
   microphone to this computer.

### The monitor plays silence

**REC** only captures when the PC microphone is selected and DAX is off.

1. Set **Microphone source** to **PC**.
2. Switch DAX off.
3. Check that **MIC** is lit, then press **REC** again.

### Your audio sounds worse, not better

You are probably over-processing.

1. Press **BYPASS** and listen to the dry signal.
2. If the dry signal is fine, switch stages off.
3. Start again with EQ and gentle compression, and add stages one at a time,
   recording with **REC / PLAY** after each change.

### Reordering the chain did nothing audible

Order matters most between dynamics stages: compressor before tube
compresses the dry signal, compressor after tube compresses the saturation
harmonics, and EQ before or after the tube changes what it saturates.

1. Move the compressor, tube or EQ relative to each other.
2. Record with **REC / PLAY** before and after the change, and compare.

### BYPASS didn't restore your previous state

BYPASS restores the stages that were on when you pressed it. A stage you
switched by hand while bypassed counts as a manual change.

1. Release **BYPASS**.
2. Switch the stages you want back on by hand.

## See also

- [TX Controls](./tx-controls.md) — the TX, Phone and P/CW applets around the chain.
- [TX Linearity Check](./tx-linearity-check.md) — how clean your transmitted signal is.
- [RX Controls](./rx-controls.md) — receive controls, squelch and AGC.
- [DSP Noise Mitigation](./dsp-noise-mitigation.md) — the noise-reduction methods on AetherRX's
  AetherNR tab.
- [Audio Settings](./audio-settings.md) — PC audio devices and recording.
- [Settings and Backups](./settings-and-backups.md) — where profiles and settings are stored.
