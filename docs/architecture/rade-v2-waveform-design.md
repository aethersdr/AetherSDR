# RADE V2 as a client-hosted Flex waveform

> **Status:** RFC #8112, approved with conditions on 2026-12-22, with two corrections accepted on 2026-12-29. This is the design for its
> implementation PR, #8146, ready for review since 2026-12-29. The RFC's own text stays as it was approved; changes since then are in its
> comments and here.
> **Radio under test:** FLEX-8400. Registration, slice mode and the receive stream were
> re-confirmed on firmware 4.3.19.42208. Earlier measurements in §8 and §10 were taken on
> 4.2.20.41343 and are labelled with it. The sources for the protocol are in §4.
>
> **Related documents:** `digital-voice-thumbdv-waveform.md` (D-STAR, the closest existing
> waveform), `aetherd-iradiobackend-design.md` (the backend seam), `docs/agents/backends.md`
> (backend rules and the conformance checklist).
>
> **How to read section references.** Code comments cite this document by section number and by
> constraint ID (`§7.1 T9`, `§10.3`, `§7.1b`). Those numbers are stable. Where a section was
> withdrawn, its number is kept with a one-line note so that no citation dangles.

## 1. Summary

Add **RADE V2**, FreeDV's second-generation neural digital voice mode, to AetherSDR as a real
radio mode, `RAD2`. On a Flex radio over a LAN connection, `FlexBackend` registers a waveform
through the Flex Waveform API. The radio then lists `RAD2` in each slice's mode list, sends a
`RAD2` slice's passband to AetherSDR, plays the decoded speech AetherSDR returns through the
slice's normal audio, and clocks transmit audio from AetherSDR when the operator keys.

The codec is FreeDV's `rade_c` v2.0.0, vendored and built in-tree with no network access at
build time. The callsign channel is FreeDV's own implementation from `freedv-backend`. Everything
is behind `ENABLE_RADE_V2`. The implementation PR turns it on by default, which turns V1 off in
every build: the hard cut from V1 to V2 (§6 decision 6).

The scope is Flex only, as V1 was. The work is layered so that the codec and the
`RAD2` controller know nothing about Flex, and the backend seam they use is not RADE-specific. A
second backend could host `RAD2` by implementing that seam, with no change to the codec.

## 2. Goals and non-goals

**Goals**
- Talk to RADE V2 stations from AetherSDR with no other application running.
- Work on Flex 6000 and 8000 class radios alike: the waveform runs on the PC, not in a container
  on the radio.
- Decoded audio at full bandwidth, at least as good as V1.
- **No slice muting, no mode the radio does not know about, and no second audio path.** These are
  the three things wrong with V1's integration (§3.1).
- Keep the radio protocol below `IRadioBackend` and the codec above it.
- Leave RADE V1 unmodified until it is removed. V2 replaces V1, as it does in FreeDV 3.0.0 (§6
  decision 6, §14).

**Non-goals for this work**
- Backends other than Flex. None can carry voice TX on a per-slice port today (§12).
- `aetherd` and the headless engine.
- SmartLink. A deliberate trade-off against V1, which does run over SmartLink. A VPN to the
  radio's network gives remote stations a LAN connection (§6 decision 11). AetherSDR's own
  in-radio Tailscale service is not such a VPN and does not carry `RAD2` today (§16 Q15).
- FreeDV's on-radio `freedv-flex` container. It is FreeDV's product and coexists with this work.
- Shipping V1 and V2 together. V2 replaces V1 (§16 Q9).

## 3. Background

### 3.1 How RADE V1 worked, and why V2 does not copy it

RADE V1, removed when V2 replaced it (§14), was not a radio mode. Activating it set the slice to
`DIGU` or `DIGL`, **muted the slice**, took the slice's audio from DAX, decoded it in `RADEEngine`, and
played the result through a dedicated buffer mixed into the speaker output. That had three costs, all
seen on hardware:

- **Two modes at once.** The radio, other clients and anything that read the slice saw `DIGU`.
  AetherSDR showed RADE.
- **A muted slice.** The slice mute is a radio-side, shared, persisted control. V1 saved and
  restored it across about six exit paths, and a missed restore left the slice muted for every
  client.
- **A second audio path.** A private buffer, resampler and mix branch in the audio hot path. The
  slice's own volume and mute did not govern it, and other clients heard only modem tone.

These are structural to tapping a mode the radio does not know about. V2 was therefore built as a
new engine and a new mode, not as a change to V1.

### 3.2 What changed in RADE V2

From FreeDV's v2.0.0 release notes, checked against the vendored source:

- A much narrower signal: 99 % of the power within about 820 Hz, against about 2000 Hz for V1.
- About 2 dB better at low SNR than V1, and a lower peak-to-average power ratio (3.5 dB).
- Frames of 40 ms. There are no pilot or sync symbols: equalisation, timing and frequency offset
  are learnt by the network from the speech data.
- **The callsign is streamed during the over**, one BPSK bit per 40 ms step (about 25 bit/s), not
  sent once at the end as in V1 (§9.2).
- **An end-of-over (EOO) frame still exists.** It is a fixed 960-sample waveform, 120 ms at 8 kHz,
  that the far end detects by correlation. It carries no data. It matters for PTT (§7.1 T3, T9).
- The receiver detects a mistuned signal and reports which way to tune.

V1 and V2 do not decode each other.

### 3.3 Upstream status

- **Codec:** `freedv/rade_c`, tag `v2.0.0` (`9d7a950d`, 2026-12-17), API version 2.5. FreeDV now
  calls V1 and V2 **stable waveforms**: any change to the waveform or the model ships as a new
  mode, not as an update to an existing one. That freezes the formats; it does not keep V1 in
  the applications. `rade_c` still implements both, and opens V1 unless `RADE_MODE_V2` is set.
- **FreeDV 3.0.0 is a hard cut from V1 to V2.** Its release notes: "Remove RADEV1 in favour of
  RADEV2" (freedv-gui #1664), and "Legacy FreeDV modes (700D/700E/1600) have been removed due to
  low use, as has RADEV1 in favour of RADEV2. FreeDV 2.4.x is still available if one wishes to
  operate these modes." The plan was stated in freedv-gui #1392 (2026-06-12):
  "'Start Modem' will only start RADEV2 with no ability to override." No release ships both. The C port began as `drowe67/radae_nopy` branch
  `dr-radev2`, which is frozen at the commit `rade_c`'s history starts from.
- **Callsign channel:** `freedv/freedv-backend`, tag `v2.0.0` (`43761e38`, 2026-12-21).
- **FreeDV 3.0:** `freedv-gui` `v3.0.0` (2026-12-22) builds `freedv-backend` `v2.0.0`, which builds
  `rade_c` `v2.0.0`. That is the configuration AetherSDR has to interoperate with.
- **Sideband:** FreeDV recommends upper sideband on all bands for V2, and allows LSB where
  regulations require it.

## 4. Protocol authority (Constitution Principle I)

- **Flex Waveform API, `waveform create` / `set` / `remove`:** FlexRadio's public `waveform-sdk`
  (LGPL-3.0, read and not linked), FlexRadio's waveform glue in `third_party/smartsdr-dsp` (read for
  the protocol, not linked), and our own wire captures on a FLEX-8400 (§8, §10). **FlexLib is not a
  source for these commands:** neither the project's canonical 4.3.16.42034 nor 4.3.19.42208 sends
  them. FlexLib handles waveforms installed on the radio, not ones a client registers.
  Every wire-level constraint in §7.1 cites the measurement in §10 that established it.
- **Slices, filters, mode lists and VITA-49:** FlexLib 4.3.16.42034, the canonical version.
- **RADE codec:** `freedv/rade_c` `v2.0.0`, BSD-2-Clause, vendored with provenance.
- **Callsign framing:** `freedv/freedv-backend`, BSD-2-Clause, `docs/reporting-protocol.md` §1.

No code from `smartsdr-dsp` or from any binary is used (Principle IV, §11).

## 5. Architecture overview

```
 Flex radio                       AetherSDR
 ┌───────────┐  waveform create / set / remove (TCP, FlexBackend's own connection)
 │           │ ◄──────────────────────────────────────────┐
 │ RAD2      │  rx_stream_in: slice passband, 24 kHz       │
 │ slice     │  complex float32, VITA-49 (UDP)       ┌─────┴──────────────────┐
 │           │ ────────────────────────────────────► │ FlexBackend            │
 │           │  decoded speech  (UDP, on the inbound │  FlexWaveformTransport │  below the seam
 │           │ ◄──── stream id, see §7.1 E1) ─────── │  (provider + stream)   │
 │           │  tx_stream_in: radio's TX clock       └─────┬──────────────────┘
 │           │ ────────────────────────────────────►       │ IRadioBackend: requestWaveformSession,
 │           │  modulated audio for TX                     │ submitWaveformAudio, waveformSessionEvent,
 │           │ ◄──────────────────────────────────────     │ waveformRxBlock, waveformTxClock
 └───────────┘                                       ┌─────┴──────────────────┐
       │ slice audio, as for any mode                │ RadeV2Controller        │  RAD2 lifecycle,
       ▼                                             │  (TxCoordinator producer)│  TX over and tail
  speaker, other clients, DAX                        ├─────────────────────────┤
                                                     │ RADEV2Engine            │  codec only
                                                     └─────────────────────────┘
```

Three properties carry the design:

1. **The radio diverts the `RAD2` slice's passband to the waveform**, so the modem signal never
   reaches the monitor mix. There is nothing to mute (§7.1 X4, X5).
2. **Decoded speech goes back to the radio** on the waveform's return path, and reaches the
   operator through the slice's normal audio. Slice volume, mute, DAX and other clients behave as
   for any mode (§9.1).
3. **Everything Flex-specific is below the seam** in `FlexBackend`. The codec and the controller
   above it see only typed requests, events and sample blocks (§7.2).

## 6. Design decisions

Each decision cites the measurement or source that settles it.

1. **In-process, not a separate program.** RADE is pure software. D-STAR uses a helper because it
   drives ThumbDV/AMBE hardware; RADE has no such reason, and a separate program would sit outside
   `IRadioBackend` and duplicate it.
2. **A Flex waveform, not a DAX tap.** A registered waveform makes `RAD2` a real mode, which removes
   the mute, the second mode and the second audio path by construction. A GUI client's own
   connection can register a waveform (§8).
3. **Decoded speech returns to the radio; it is not rendered locally.** The return path is flat to
   at least 8 kHz and is not shaped by the registered RX filter (§10.7). It adds about 16 ms
   on-site and about 22 ms over a VPN (§10.8), plus a 60 ms prebuffer (E6), small next to RADE's
   own framing. Local rendering would be the second audio path again (§9.1). Doing both is
   rejected: the radio would play our decoded audio back to us, and only a global mute could stop
   it. On-air use did show audible problems on the return path; both had a fix on that path
   (§10.22), so the decision stands.
4. **A PC-side waveform, not an on-radio container.** It works on 6000 and 8000 class radios
   alike. On-radio containers are 8000-class only and are FreeDV's to ship.
5. **`RAD2` is registered through `DigitalVoiceModeRegistry`**, as D-STAR is, so claiming, releasing
   and restoring the mode is owned in one place and cannot strand a slice (§7.1 G5). Any number of
   digital-voice modes can be registered at once, so `RAD2`, registered from connect to disconnect,
   does not block D-STAR. One slice in total can be in a digital-voice mode at a time (§16 Q13).
6. **V2 replaces V1, as in FreeDV 3.0.0.** V1 and V2 cannot be linked into one binary (§11), so a
   build could only have one or the other. The implementation PR makes the cut by turning
   `ENABLE_RADE_V2` on by default, **and deletes V1's code in the same PR, in its own commits** (RFC
   #8112 ruling), so unbuilt V1 code never lands on `main` (§14). Operators who need
   V1 stay on the last release that has it, as FreeDV points V1 users to 2.4.x.
7. **The codec and the transport meet at a typed seam on `IRadioBackend`**: `WaveformSpec`,
   `WaveformSessionRequest`, `WaveformSessionEvent`, `WaveformRxBlock` and three signals. The seam
   says nothing about RADE (§7.2).
8. **Clean-room in Principle IV's sense.** The provider is written from the public
   `waveform-sdk`, FlexRadio's published waveform glue and observed wire behaviour (§4). Nothing is
   derived from a binary, and no GPL-3.0 `smartsdr-dsp` code is linked (§11).
9. **`RAD2` registers on `DIGU`, with an RX filter of 800–2200 Hz, upper sideband on every band.**
   The modem occupies about 1000–1940 Hz and band-limits its own input, so the radio's filter is
   deliberately wider than the modem: narrowing it makes the reported SNR read high without
   improving decode. DIGU follows FreeDV's stated V2 policy (freedv-gui #1397) and D-STAR's own
   choice of the data variant of its family. Derivation in §10.1.
10. **`FlexBackend` hosts the waveform.** It owns the provider, the UDP stream and the transport,
    because they are Flex wire protocol and the backend rules keep wire text below the seam. The
    codec, its constants and the `RAD2` lifecycle stay above it (§7.2).
11. **LAN only, by choice.** `RAD2` is offered on a LAN connection, which includes a VPN to the
    radio's network: a Tailscale subnet router, WireGuard and similar VPNs give a remote station a LAN-like
    connection, and §10.8 measured the return path over one. It is not offered over SmartLink.
    V1 did run over SmartLink, because it rode DAX, so this is a trade-off, made deliberately:
    - **The waveform provider is the point of this design.** Hosting `RAD2` through the radio's
      waveform API removes V1's DAX hooks and clutter: the muted slice, the DAX TX stream, the PTT
      intercept layers, and decoded audio outside the radio's own path (§3.1). The interface that
      results is cleaner and is the standard one the radio offers for waveforms.
    - **The waveform path appears problematic over SmartLink.** Measured: the radio accepts the
      registration and offers `RAD2`, but no waveform data reached a SmartLink client (§16 Q12).
      Carrying V2 over DAX on SmartLink would bring back exactly the hooks this design removes.
    - **SmartLink users have other routes to RADE V2:** a VPN to the radio's network, the FreeDV
      application, and FreeDV's on-radio `freedv-flex` container.

    `FlexBackend` declares `RadioCapabilities::waveformHost` only when not in WAN mode, so `RAD2` is
    never offered over SmartLink. It is still offered through AetherSDR's in-radio Tailscale
    service, where it does not work (§16 Q15).

## 7. Components and placement

All new code is behind `ENABLE_RADE_V2`, except the backend seam and the Flex
transport, which are built in every configuration so that they and their tests stay compiled.

| Component | Location | Role |
|---|---|---|
| `WaveformSpec`, `WaveformSessionRequest`, `WaveformSessionEvent`, `WaveformRxBlock` | `src/core/backends/WaveformSession.h` | The typed seam. `WaveformSpec::valid()` limits every field to what the radio's command grammar accepts |
| `IRadioBackend::requestWaveformSession` / `submitWaveformAudio` and three signals | `src/core/backends/IRadioBackend.h` | Open, close, BeginTx, EndTx, TailComplete, CancelTx; receive blocks out; audio in; the radio's TX clock out |
| `RadioCapabilities::waveformHost` | `src/core/backends/RadioCapabilities.h` | Optional record. Engaged means the backend accepts `requestWaveformSession`. Flex engages it on LAN only |
| `FlexWaveformProvider` | `src/core/backends/flex/` | Control plane: `waveform create / set / remove` on `FlexBackend`'s command connection |
| `FlexWaveformStream` | `src/core/backends/flex/` | Data plane: UDP socket, VITA-49 framing, the X2 conjugation, source-address filter. Separate from the provider because the port is bound before registration (R1) |
| `FlexWaveformTransport` | `src/core/backends/flex/` | Owns the two above and the TX clock, including the synthesized clock for the EOO tail (T3) |
| `FlexWaveformSessionControls` | `src/core/backends/flex/` | `FlexBackend`'s implementation of the seam |
| `RADEV2Engine` | `src/core/` | Codec only, on a worker thread. Uses `rade_api.h` and `rade_speech.h`, nothing from Opus directly |
| `RadeV2Controller` | `src/core/` | The `RAD2` lifecycle: registration, slice claim, the TX over, the held unkey. A `TxCoordinator` producer. V2-only |
| `RAD2` mode | `DigitalVoiceModeRegistry` | `DigitalVoiceModeId::RadeV2`: radio mode `RAD2`, underlying `DIGU`, no `DIGL` variant |
| GUI | `src/gui/MainWindow_DigitalModes.cpp` | Connects the controller's sync, SNR and frequency-offset signals to the VFO and the RADE applet. Holds no protocol state |
| Codec | `third_party/radae_v2` | `freedv/rade_c` `v2.0.0` |
| Callsign channel | `third_party/radae_v2_text` | `freedv/freedv-backend`, LDPC(112,56) framing (§9.2) |

`RadeV2Controller` registers the waveform when the radio connects (`connectionStateChanged`) and
the backend declares `waveformHost`. It never registers on mode selection (R9).

**Registration order, checked in the source.** Registration hangs off `connectionStateChanged`, not
`capabilitiesChanged`. On Flex that is safe: `FlexBackend::connectRadio()` settles WAN mode before
it connects, and `RadioModel::backendCapabilities()` reads the backend's capabilities live, so
`waveformHost` is already declared when `connectionStateChanged(true)` fires. A backend that learns
its capabilities after connecting would also need the `capabilitiesChanged` edge.

## 7.1 Implementation constraints

Each constraint was measured on hardware or read from the vendored source; the evidence column
says which. They are collected here so that an implementer does not have to reconstruct them from
§10.

**🔇 marks a silent failure**: the command is accepted, or the code compiles and runs, and the
result is wrong with nothing reporting it. Review cannot catch these: nothing about `imag = b` says
it should be `-b`. A new test is only added for a fault that would stop an operator from using
AetherSDR normally (`AGENTS.md`, "When to add a test"), so not every 🔇 row has one. §13 lists those that do.

> **The pattern behind several rows.** R3, R4, N3 and E1 share a shape: **the radio replies with
> code 0 to commands it does not honour.** A reply code means the command was accepted, never that
> it took effect. Code that sets something and relies on it should read it back. Where that is
> impossible, as with `tx_filter`, the setting must not be offered as though it works.

### Registration and control plane

| # | Constraint | If violated | Evidence |
|---|---|---|---|
| R1 | Order: `waveform create`, then `set tx=1`, then the filters, then **`udpport` last** | the radio can send before the socket exists | §10.5 |
| R2 | Each filter field is its **own** command; they do not combine on one line | rejected | §10 |
| R3 | 🔇 `rx_filter` is **latched at registration, and applied when a slice changes to the mode**. Set it before the slice enters the mode; to change it, register again. 🔇 A slice **created** in `RAD2` (session start) gets 0–3000 Hz instead, so the controller sets the registered edges itself | a live `set` returns code 0 and does nothing; a slice restored in `RAD2` runs on the wrong filter | §10.3 |
| R4 | 🔇 `tx_filter` is **accepted and ignored**. It is not sent, and not offered as a control | two registrations 1400 Hz apart gave identical curves | §10.10 |
| R5 | 🔇 Filter edges for the USB/DIGU family are **one-sided** (`if (low<0) low=0`). D-STAR's negative `low_cut` is an FM-family idiom | copying it clamps to 0 and widens the filter | §10 |
| R6 | 🔇 Stream ids are **reused** across create/remove. Never use one as a session identity | stale-id bugs after re-registration | §10.2 |
| R7 | `waveform create` returns **six** streams, including the `byte_stream` pair | reading four misses the local data channel | §8 |
| R8 | Registration needs **no slice and no panadapter** | — | §10.2 |
| R9 | 🔇 **Register on connect, never on mode selection.** The radio lists `RAD2` in `mode_list` only once registered | registering from the mode-change path deadlocks: the mode never appears, so it is never picked, so registration never runs | §10.12 |
| R10 | 🔇 **Every registration has its own name, of at most 19 characters.** `waveform set` and `waveform remove` act on the first waveform with the name, whoever made it | with a shared name, our `udpport` moves the other program's data to us. A longer name is cut, cannot be removed by its full name, and outlives its connection | §9.7, §10.28 |
| R11 | 🔇 **One program provides `RAD2` on a radio.** The radio accepts a second registration but sends all the mode's data to the first, so the second program withdraws | the second never receives, and its own `RAD2` slices are mixed into the first one's data | §9.7, §10.28 |

### Receive data plane

| # | Constraint | If violated | Evidence |
|---|---|---|---|
| X1 | `rx_stream_in` is **24 kHz complex float32, big-endian, 128 samples per packet** | — | §8, §10.3; re-confirmed on 4.3.19.42208 |
| X2 | 🔇 **Inbound I/Q is conjugate: negate the imaginary part** (`A − jB`) | audio never decodes, but the receiver **still acquires and reports sync**; only the SNR shows it (§7.1b) | §10.3, §7.1b |
| X3 | Discard the first second before measuring rate (the start-up burst reads about 28 kHz) | wrong rate | §10.3 |
| X4 | **No muting.** `audio_mute=0` with the slice in the waveform mode | — | §10.3 |
| X5 | A waveform-mode slice contributes **nothing** to the monitor until we send audio back | — | §10.6 |
| X6 | 🔇 **The library's RX AGC is on by default.** A path that must have no AGC (the level 1 loss test above all) calls `rade_rx_set_agc(r, 0)` explicitly | the test's "no AGC" declaration is false, with no change in the loss figure to show it | §10.21 |
| X7 | *Retired: never a hazard on the V2 path.* `rade_c#26` reported `rade_rx()` unsafe with a NULL `eoo_out`, which is what `RadeAPIUse.md` tells V2 callers to pass. The V2 branch of `rade_rx()` does not touch `eoo_out` in any version we vendored (`c8a3dc15`, `79e3374f`, `v2.0.0`); `79e3374f` also made `has_eoo_out` optional. Our three call sites pass a real `has_eoo_out` | — | `rade_api.c:216` |
| X8 | *Retired at `79e3374f` (`rade_c` PR #32).* A single NaN or Inf sample used to stop the V2 receiver for good. `rade_rx_v2.c` now replaces non-finite input before it reaches the AGC and filters | — | `rade_rx_v2.c:535` |
| X9 | 🔇 **A lost receive packet is replaced with silence of the same length**, 1 to 12 packets by the 4-bit count. A count that is 13 to 15 ahead is taken as a packet that came late or twice, and is dropped. After 500 ms without packets the count is forgotten | the receiver keeps time by counting samples, so one missing packet costs it its sync and the callsign collected so far | §10.36, `flex_waveform_transport_test` |
| X10 | **The waveform socket asks for a 1 MiB receive buffer.** The system may grant less | the Windows default holds about a third of a second, so a longer main-thread stall loses packets: receive audio (X9) and the radio's requests for transmit audio | §10.36 |

### Emit (both directions)

| # | Constraint | If violated | Evidence |
|---|---|---|---|
| E1 | 🔇 **Send on the INBOUND stream id** (`rx_stream_in_id`, `tx_stream_in_id`). The `*_out` ids are ignored, measured at exactly zero twice | silence, no error anywhere | §10.6, §10.9 |
| E2 | 🔇 **Outbound is stereo audio, not I/Q.** Duplicate mono into both slots and do **not** conjugate | conjugating inverts the sideband: every meter looks normal and nobody decodes it | §10.5, §10.11 |
| E3 | 🔇 The packet count is a **per-stream** 4-bit counter starting at 0 | a shared counter breaks as soon as two streams run | §10.5 |
| E4 | Header `IF_DATA_WITH_STREAM_ID \| CLASS_ID \| TSI_UTC \| TSF_REAL_TIME \| (count<<16) \| (7+n*2)`; `class_id_h=0x001C2D`, `class_id_l=0x534C03E3`; UTC seconds plus fractional **picoseconds**; to the radio's port 4991 | rejected or ignored | §10.5 |
| E5 | **Receive audio: pauses go back as true zero.** Decoded audio that stays under −80 dBFS for about 20 ms is faded to zero (`FlexWaveformSilenceGate`) | the codec's residue comes back as noise between words, close to speech level | §10.22 |
| E6 | **Receive audio: one packet out per `rx_stream_in` packet**, from a 60 ms prebuffer, silence when there is nothing to play (`FlexWaveformRxPacer`) | the codec's bursts of 7 or 8 packets leave holes and timing slips in the playback | §10.22 |

### Transmit

| # | Constraint | If violated | Evidence |
|---|---|---|---|
| T1 | 🔇 The TX pump is **driven by the radio's `tx_stream_in` packets**. There is no free-running clock | emitting stops when the radio stops | §10.5 |
| T2 | `tx_stream_in` does **not** flow before PTT. The radio starts and stops the pump | — | §10.6 |
| T3 | 🔇 **The EOO tail needs a clock after the operator unkeys.** While PTT is held for the tail, the radio stays keyed and its own `tx_stream_in` drives it. If the radio stops sending while the tail is still owed, T1 and T2 mean nothing drives it, so the transport synthesizes ticks, but only once the radio has been quiet for 40 ms: a synthesized tick beside a late real one would clock the tail out too fast | the far end misses end-of-over; a test that only checks PTT duration passes | §10.5, §9.2 |
| T4 | The radio **holds TX through an underrun**: power sags, the carrier stays | — | §10.9 |
| T5 | The TX path is **linear, with no ALC and no compression** acting on the signal | — | §10.15, §10.17 |
| T6 | *Retired.* `rade_c` applies its own 300–2700 Hz TX band-pass to data and EOO, on by default, because the model was trained with it. The radio's global TX filter (`lo=100 hi=2900`) still brackets the modem. Nothing is left for the provider to do | — | §10.21, §10.10 |
| T7 | **Upper sideband is correct.** `DIGU` puts our audio above the dial; nothing is conjugated on TX | — | §10.11 |
| T8 | `TX_FAULT`, `TIMEOUT` and `STUCK_INPUT` all mean cancel, and need an explicit cancel path (`WaveformSessionRequest::CancelTx`) | no recovery | §10.5 |
| T9 | 🔇 **The 8→24 kHz TX resampler holds the end of the EOO in its filter memory.** Use `ReqTransBand=45` (8.6 ms latency, not the default's 297 ms), `flush()` the resampler at end of over, and keep the T3 drain running for at least `latencySamples()` more | the far end never sees end-of-over; nothing errors | §7.1a, `rade_v2_engine_test` |
| T10 | 🔇 **Only the captured `TransmitModel::PttRelease` completes a held unkey.** There is no fallback to a bare `setTransmit(false)` | the release carries that over's cancellation fence. A bare `setTransmit(false)` can drop a **newer** over that began while the tail drained | `TransmitModel.h` |
| T11 | 🔇 **The deadline that ends the tail must not restart on the radio's ticks**, and one deadline must cover a codec that never reports its tail queued. When it passes, nothing more is answered and the queue is dropped (§9) | the radio keeps ticking while PTT is held, so a restarted timeout never expires and the transmitter stays keyed | §9, §10.33, `flex_waveform_transport_test`, `rade_v2_controller_test` |
| T12 | 🔇 **The mic tap, the held unkey and the start of an over follow the TX slice**, not the `RAD2` slice's existence. If transmit moves away while an unkey is held, the unkey is released | keying another slice loses its microphone audio and has its unkey delayed | `rade_v2_controller_test` |
| T13 | 🔇 **The unkey is held for the tail only when PTT is released through `TransmitModel`'s PTT-off hook.** If transmit ends any other way with an over open, or `RAD2` is left, the over is cancelled at once: no tail, nothing held. A TX inhibit lets go of a held unkey, and a release made while inhibited is not held (Principle VI; condition of RFC #8112) | an interlock or a stop waits on a codec, or a late release reaches the next over | §9, `rade_v2_controller_test` |
| T14 | 🔇 **`TUNE` and ATU keying start no over** | the over answers the radio's packets into the tune, and the radio stays in `UNKEY_REQUESTED` after it (T16): 7.86 s seen once, 12 ms with the fix | §10.24, `rade_v2_controller_test` |
| T15 | 🔇 **"Not `TRANSMITTING`" is not the end of an over.** As an over starts, the radio can report `TRANSMITTING`, `PTT_REQUESTED`, `TRANSMITTING` (seen once, within 6 ms) | a real over is cancelled as it begins | §10.24, `rade_v2_controller_test` |
| T16 | 🔇 **Stop answering `tx_stream_in` as soon as the radio reports `UNKEY_REQUESTED`.** A report that can still belong to an over that ended less than 1 s ago does not end the new one; if the radio then stays in `UNKEY_REQUESTED`, we unkey after about 1 s | RF stays up after an unkey from the radio's side, 10.2 s in the worst case measured. Or, after a very short over, its late reports end the next one | §10.24, `rade_v2_controller_test` |
| T17 | 🔇 **Silence put in mid-over must last whole 40 ms modem frames.** The far end finds frames by their timing | every later frame is out of step, and a few milliseconds of late microphone audio can cost the far end seconds of speech; levels look normal | §10.27, §10.34, `rade_v2_engine_test` |
| T18 | 🔇 **An over that the radio asks no audio for is ended after 1 s**, with a message. Keying again during the tail starts the check again, and a tune only pauses it. **The same check unkeys when the radio transmits on the `RAD2` slice with no over open** | the carrier is up with nothing on it until the operator unkeys | §9.7, §10.28 |
| T19 | 🔇 **80 ms of silence goes out ahead of each over's first answer**, for the radio to hold in reserve. The transport counts what the radio should still hold, and only tops it up to 80 ms: keyed again before the radio has played out the last reserve, it gets less | without it, an answer that comes late, because the main thread was busy, leaves a silence of whole ticks, and the far end loses sync (T17). Our own hole count does not show it. Sent whole each time, it adds 80 ms of delay per quick re-key | §10.32, `flex_waveform_transport_test` |
| T20 | 🔇 **After a stall, as many of the oldest answers are dropped as the radio has already replaced with silence.** Not during the tail, which goes out whole | the radio plays late packets too, so the rest of the over, and any stop, is later by the length of the stall | §9, §10.36, `flex_waveform_transport_test` |
| T21 | **At most 200 ms of modulated speech, 5 modem frames, waits in the codec.** Speech beyond that is left out in whole frames, before it is modulated | late microphone audio or lost requests pile up ahead of the end-of-over, which then misses the 500 ms deadline and is cut (T11) | §10.36, `rade_v2_engine_test` |
| T22 | 🔇 **Audio that is not the microphone is refused in `RAD2`** before anything is keyed: `RadioModel::micOnlyModeRefusal()`. Only while this program provides the mode | the room's microphone goes on the air in place of a recording or packet | §9, `rade_v2_controller_test` |
| T23 | 🔇 **`RAD2` never takes over a transmission that is already on the air.** When the TX slice moves here, or this slice enters the mode, transmit is stopped, with a message. PTT pressed after `RAD2` was asked for, before the radio transmits, starts an over as usual | the radio asks for our audio and puts out almost no power, so an over is lost without a sign | §9, §10.36, `rade_v2_controller_test` |
| T24 | 🔇 **`RAD2` is in the band-edge check**, as upper sideband | the operator gets no warning that the transmit filter reaches past the band edge, as V1 gave because it ran in `DIGU` or `DIGL` | `rade_v2_controller_test` |
| T25 | 🔇 **PTT pressed while the radio still reports `UNKEY_REQUESTED` is held until `READY`, `RECEIVE` or `TRANSMITTING`.** What would refuse a new key is checked again before it goes out. After about 1 s without such a report, transmit is stopped | keyed at once, the radio stays in `UNKEY_REQUESTED` while we answer it (T16), and the new over can't be told from the last one | §9, §10.36, `rade_v2_controller_test` |

### Mode identity and GUI

| # | Constraint | If violated | Evidence |
|---|---|---|---|
| G1 | 🔇 `RAD2` is in the squelch-disabled family, at **both** sites | squelch arms and gates decode | §10.4 |
| G2 | `RAD2` is not `isVoice`, so the adaptive notch stays hidden | the notch eats OFDM carriers | §10.4 |
| G3 | 🔇 `RAD2` is in the DIGU-offset family | a width preset falls through to `lo=95; hi=width` and cuts off the top of the modem. The family is not enough by itself: `RAD2` also has its own widths and limits | §10.3, §10.4 |
| G4 | `digu_offset` is the **centre a width preset is built around**, not a passband shift, and does not move RF placement | — | §10.3, §10.11 |
| G5 | 🔇 **`DigitalVoiceModeRegistry::activateMode()` is called when the waveform registers.** The registry separately refuses slice claims for a mode that is not running | `SliceModel::setMode()` returns early: the combo shows `RAD2`, the slice stays in USB, and keying sends nothing. One warning line is the only trace | §10.12 |

### Persistence

Derived from the settings-store design (RFC #4603), not measured. All three lead to the G5 state
or one like it, silently.

| # | Constraint | If violated | Evidence |
|---|---|---|---|
| S1 | 🔇 **Restored operating state never carries `RAD2` as a mode.** `RestoredRadioState::mode` reaches the backend before `connectRadio()`, so before any waveform is registered | the G5 state. Restore the underlying mode and let mode selection re-derive `RAD2`, or defer the mode until registration | §9.5 |
| S2 | 🔇 **A recalled memory carrying `RAD2` is re-derived through the registry**, not written to the slice. The bank stores a mode string (`radio_settings (local, '', MemoryBank)`) | the G5 state by a second route | §9.5 |
| S3 | 🔇 Any future `RAD2` persistence is a **versioned `radio_settings` document with a checked `setFeature()` result**, never a flat `AppSettings` key | a refused write that the UI paints over: it looks saved and is not | §9.4 |

### Callsign data channel

Read from the vendored C and checked independently.

| # | Constraint | If violated | Evidence |
|---|---|---|---|
| D1 | 🔇 **The TX data symbol is sticky, not a queue.** One float, initialised to `-1.0f`, re-read every step until changed | never calling the setter sends a continuous run of `-1`; there is no queue to starve, so nothing reports an empty channel | `rade_tx_v2.c` |
| D2 | 🔇 Read `rade_rx_get_data_symbol()` **only when `rade_rx()` returned > 0**, once per successful step | stale repeats desynchronise the bit stream, which looks like broken framing | `rade_api.h` |
| D3 | The data symbol rides as the **21st input feature** through the network, and RX recovers it as a **soft** value from the decoder's output. Its magnitude is a usable per-bit confidence | — | `rade_tx_v2.c`, `rade_rx_v2.c` |
| D4 | Exactly **25 bit/s**: one symbol per step, 4 frames of 10 ms | — | `rade_v2_constants.h` |

D3 does **not** mean the callsign degrades with the voice. Voice was measured fully intelligible
on a path where the data channel was failing (§10.18), and FreeDV's framing gets its margin from
FEC plus combining across repeats: decode of a one-block callsign at ≥ 90 % moves from about
−1 dB to about −6 dB SNR on AWGN, and from +2 dB to about −4.8 dB on a multipath-poor channel.
On a clean bench through the codec, a callsign decodes with coded BER 0.000 while raw BER
against the un-derotated reference is 0.491, so the FEC is doing real work (from a test since removed, §13).

### Environment

| # | Constraint | Evidence |
|---|---|---|
| N1 | Teardown is clean on `waveform remove`, on disconnect, **and on an abrupt kill**: the slice reverts and nothing is left behind. The exception is a name longer than 19 characters (R10) | §10.3, §10.28 |
| N2 | 🔇 Select slices by **`client_handle`**, never by position: another client's slice can sort first | §10.8 |
| N3 | 🔇 `slice tune` outside the panadapter's span returns code 0 and does nothing; move the pan first | §10.9 |

## 7.1a T9 in detail: the resampler holds the EOO

V1's 8→24 kHz TX upsampler was deliberately loosened to `ReqTransBand=45`, because with the
default transition band the filter could not clear inside V1's 60 ms post-EOO silence and the far
end's detection metric fell below threshold. V2 needs the same and more.

Measured through `Resampler::latencySamples()`:

| 8000 → 24000 | latency (input samples) | time |
|---|---|---|
| default band | 2376 | **297.0 ms** |
| `ReqTransBand=45` | 69 | **8.6 ms** |

A 297 ms filter against a 120 ms EOO smears it across nearly three times its length, and the far
end detects the EOO by correlating against its known shape. Being pilotless does not help: the
problem is filter latency, not modulation.

The T3 drain does not fix this. T3 keeps the tail clocked after the operator unkeys; it does nothing
for samples still inside our own resampler. A tail can be clocked out perfectly and still arrive
truncated. So `RADEV2Engine`:

1. builds the V2 TX upsampler with `ReqTransBand=45`;
2. calls `flush()` at end of over, which pushes `latencySamples()` of zeros through so the signal
   in flight comes out first. `flush()` is **terminal**: afterwards `process()` refuses until
   `reset()`, so audio cannot be spliced behind the flush;
3. sizes the drain as EOO plus `latencySamples()`.

Measured through it, the queued tail is 3087 samples at 24 kHz, **128.6 ms**: 2880 samples of EOO
and 207 of flushed resampler memory.

## 7.1b X2 in detail: a conjugation error does not look like one

The same `rade_tx()` output was pushed through `RADEV2Engine` three ways on the bench
(by a test since removed, §13): clean, noise-free, upsampled 8→24 kHz as the radio delivers it.

| Input | acquires? | feature frames | SNR estimate |
|---|---|---|---|
| `A − jB` (correct, §10.3) | yes | 128 | **+24.0 dB** |
| `A + jB` (conjugated) | **yes** | **165** | **−4.7 dB** |
| `A + j0` (imaginary dropped) | yes | 128 | +23.7 dB |

- **Sync does not check sideband sense.** V2 acquires on the cyclic-prefix autocorrelation, whose
  detector uses magnitude. Conjugating the input leaves the magnitude unchanged and flips only the
  frequency-offset estimate, which the tracker absorbs. A silent `RAD2` with sync lit and frames
  counting is exactly what a sideband error looks like. **SNR is the tell**, by about 29 dB, which
  is why the UI shows SNR beside sync.
- **The damage comes from the wrong sign, not from a missing sign.** Dropping the imaginary part
  cost 0.3 dB on this noise-free bench; inverting it cost about 29 dB. The 0.3 dB is not an on-air
  figure: with noise or a signal in the mirrored band the gap would widen, and the radio hands us
  both components anyway.
- **So this cannot be guarded by asserting sync.** `flex_waveform_stream_test` checks the sign where
  packets are read, and `rade_v2_engine_test` requires more than 10 dB SNR when it decodes the correct
  signal, which catches a sign error made after that point. An imaginary part dropped inside
  the engine would still pass: it costs only 0.3 dB on the bench.

## 7.2 Ownership: `FlexBackend` hosts the waveform; RADE stays above the seam

**`FlexBackend` owns the Flex waveform provider, its UDP stream and the transport.** They are Flex
wire protocol, and `docs/agents/backends.md` requires wire code to live behind the seam with a
typed request in front of it. `FlexBackend` does not know what it is hosting: it receives a
`WaveformSpec` and exchanges sample blocks. The codec, its constants and the `RAD2` lifecycle live
above the seam in `RadeV2Controller` and `RADEV2Engine`.

`IRadioBackend` is a radio abstraction with several implementors. RADE is a codec. If a backend
knew about RADE, every backend added after it would inherit the question "and does this one do
RADE?", which is not a question about radios. The seam answers a radio question instead: "can
this radio host a client waveform?"

**The rule, in two parts:**

- **No file under `src/core/backends/` refers to RADE in code**, strings included, so the backend's log
  categories are `aether.flex.waveform`, `.rx` and `.tx`. `docs/agents/backends.md` has the general
  rule. A check of our own enforced this until it was removed with the other tests (§13); now it
  rests on review.
- **Nothing above the seam includes the Flex waveform classes.** They are tagged `vendor(flex)` in
  the touchpoint manifest, and the engine-boundary check enforces it.

**Why the reply body matters.** `waveform create` returns the stream ids in its reply body (R7),
and nothing else reports them. The provider therefore needs a command path that returns the body.
Inside `FlexBackend` it uses the backend's own reply-capable command path, so no reply body has to
cross the seam: the controller sees only `Opened`, `Failed` and the other typed events.

### 7.2a Gating: a declared capability, not a family test

`RAD2` is offered only when the backend declares `RadioCapabilities::waveformHost`. Nothing asks
whether the radio is a Flex: no family test, no cast to a concrete backend, as
`RadioCapabilities.h` and the #5554 notice require.

- **It is not `hasWaveforms`.** That field means the radio accepts *installable* waveform
  packages, and it drives the Waveforms menu. Hosting a waveform from this connection is a
  different, connection-scoped thing.
- **It is a record, not a boolean**: `WaveformHost{maxSessions}`, engaged or absent. The capability
  freeze forbids new booleans, and a record carries the one parameter a second host would need.
- **It has verbs behind it**: `requestWaveformSession` and `submitWaveformAudio`. A backend that
  does not declare it returns `Unsupported` from both.
- **Flex declares it on LAN only** (§6 decision 11).

## 8. Feasibility evidence (FLEX-8400, fw 4.2.20.41343)

Before any of this was built, four questions were settled on hardware. The probes are kept in
`tools/` as dev-only scripts, not built or shipped. They are records of what was measured, not
maintained reference implementations; where a probe's own conclusion was later corrected, its
header says so, and this document is what to believe.

| Finding | Probe |
|---|---|
| A GUI client can register a waveform on its own connection | `tools/flex_waveform_phase0_oq1_probe.py` |
| `rx_stream_in` format | `tools/flex_waveform_phase0_rxformat_probe.py` |
| `underlying_mode` acceptance (§10.2) | `tools/flex_waveform_probe.py` |
| Data plane, no mute, conjugate I/Q (§10.3) | `tools/flex_waveform_dataplane_probe.py` |
| TX tiers, return-path bandwidth and latency, sideband (§10.6–§10.11) | `tools/flex_waveform_tier1_probe.py`, `_tier2_probe.py`, `_return_bandwidth_probe.py`, `_return_latency_probe.py`, `_sideband_probe.py` |

- **In-process registration works.** A connection that has done `client gui` and `client station`
  ran `waveform create … mode=RAD2 …` on its own command connection and got reply code 0. No
  second socket and no helper program are needed. The radio then adds `RAD2` to each slice's
  `mode_list`.
- **`waveform create` returns six streams**: `tx_stream_in/out`, `rx_stream_in/out`, and a
  `byte_stream_in/out` pair (R7).
- **`rx_stream_in` is VITA-49 IF data with stream id**, FlexRadio OUI `0x1c2d`, class `0x534C03E3`,
  128 complex float32 samples per 1024-byte big-endian packet, about 24 001 Hz in steady state.
  That is the same rate and format as V1's audio, so the transport costs no fidelity.
- `tools/flex_waveform_phase0_roundtrip_probe.py` also measured a ~2.8 kHz cap on the return path.
  That measurement sent audio on `rx_stream_out_id`, which the radio ignores (E1), and is
  **withdrawn**; §10.7 measured the real return path flat to at least 8 kHz.

## 9. Data flow

**Starting.** The codec follows the slice's mode, whatever set it. It starts when a slice changes to
`RAD2`, and also when a slice arrives already in it, at session start or after a reconnect, because
the radio then reports no change of mode. Session start is confirmed on the radio; reconnect is from
reading the code only. If the codec can't start, the slice goes back to its earlier mode, or to `DIGU` if
that is not known, and the status bar says so (§9.7). A build with `ENABLE_RADE_V2` on but without the
codec's source doesn't register `RAD2` at all.

**Receive.** The radio sends a `RAD2` slice's passband on `rx_stream_in` (24 kHz complex float32).
`FlexWaveformStream` drops datagrams not from the connected radio, checks the VITA-49 header and
length, puts silence in place of lost packets (X9), negates the imaginary part (X2), and `FlexBackend` emits `waveformRxBlock`. The controller
passes the block to `RADEV2Engine`, which resamples to 8 kHz, runs `rade_rx()`, synthesizes
speech with `rade_speech_dec_*`, and returns 24 kHz audio. The controller sends it back with
`submitWaveformAudio(name, Receive, …)`. In the backend, `FlexWaveformTransport` turns the pauses
into true silence (E5), queues the audio, and sends one packet on `rx_stream_in_id` (E1) for each
packet the radio sends on that stream (E6). The operator hears it through the slice's audio. The callsign channel is read on every successful
`rade_rx()` step (D2). Decoded audio still waiting after 500 ms without receive packets is dropped: it is
from before a transmission, or from the slice's last time in `RAD2`.

**Transmit.** When the operator keys, `RadeV2Controller` (a `TxCoordinator` producer) takes the
microphone, and the backend reports `TxStateChanged(Voice)`. Each `waveformTxClock(samples)` tick
is the radio asking for audio. The engine encodes with `rade_speech_enc_*` and `rade_tx()`, setting
one callsign bit per step (D1), upsamples 8→24 kHz, and the controller submits the result with
`submitWaveformAudio(name, Transmit, …)`. The backend sends it as stereo audio on
`tx_stream_in_id` (E1, E2).

**Only the microphone** (T22). These bring audio of their own, which `RAD2` would replace with the room, so
they are refused with "RAD2 sends only the microphone. To send other audio, choose another mode.": TX
Playback, AetherModem, the WSPR beacon, the radio's own voice keyer and NAVTEX. TCI clients
that name their own audio were already refused (§10.4). The first three are refused by the source that keys,
in `RadioModel::setTransmitImpl()`, so anything added later that keys as DAX or WSPR is covered too.

**Transmit that is already on** (T23) when the TX slice moves to the `RAD2` slice, or that slice enters
`RAD2`, is stopped, whatever keyed it, and the status bar says to key again (§9.7). When the TX slice
moves, the radio may end the transmission first, and then there is no message (§10.36). `TUNE` and the ATU are
left alone (T14). Only PTT that the radio
has not acted on yet starts an over: it was pressed after `RAD2` was asked for, and the radio gets the two in
that order.

**Keying again right after an over** (T25). The radio reports `UNKEY_REQUESTED` for about 80 ms while it plays
out the reserve. PTT pressed in that time is held in `RadioModel`, and the over begins with the radio's next
`READY`, `RECEIVE` or `TRANSMITTING`. A release, a stop, a TX inhibit, leaving `RAD2`, a band edge or another
client taking the transmitter ends the wait without keying.

**When a thread stalls,** the radio plays its reserve and then silence, and still plays every packet that
comes late. So the transport counts the packets the radio should hold. Requests that found none left were
filled with silence, and as many of the oldest answers are dropped when they come (T20). The far end hears a
gap as long as the stall was past the reserve, with the modem's timing kept, and the rest of the over is not
delayed. The transport drops these, not the codec: the codec has to be asked for every packet the radio
wanted, or its queue would grow by the ones it was not.

**End of over.** When the operator unkeys, `TransmitModel`'s PTT-off hook hands the release to the
controller instead of dropping the carrier. The controller sends `EndTx`; the engine generates the
EOO, flushes the upsampler (T9), and sends `TailComplete` once the last sample is queued. PTT is
still held, so the radio is still keyed and its own clock normally drives the tail. If the radio
goes quiet for 40 ms, the backend synthesizes the ticks instead (`synthesized=true`, T3). If the radio had
not stopped and its requests were only waiting for a busy main thread, each one that a synthesized tick has
already served is skipped, so the tail is not clocked out twice as fast. When the
tail is out the backend emits `ReadyToUnkey`, and the controller completes the captured release
(T10).

**A forced unkey sends no tail** (T13). An interlock, stop, emergency stop, time-out, producer abort
or lost connection cancels the over at once, whether or not an unkey was already held. A TX inhibit
does not unkey by itself: mid-over it takes transmit off the slice, and an unkey already held, or
asked for while inhibited, completes at once.

- **An unkey from the radio's side** ends the over the same way: PTT released at a microphone or
  footswitch plugged into the radio, or another client ending transmit. The controller cancels when
  the radio reports `UNKEY_REQUESTED` (T16), so no end-of-over is sent. It does not wait for transmit
  to be reported off, because the radio keeps RF up until we stop answering its packets (§10.24).
- **Two paths in shared code** used the ordinary release, so the hold applied to them. Both now abort,
  each with a test:
  - the voice keyer, when it has keyed the radio but gets no permission to send audio
    (`VoiceKeyerTxRoute::keyOn()`);
  - a TCI client that is keyed, sends `trx:true` again, and disconnects before that repeat is
    handled (`TciServer::retireTrxRequest()`). A repeat retired while its client is still connected
    keeps the ordinary release.

  Neither has been run on a radio.

**Leaving `RAD2` mid-over** (another mode, the slice removed, a disconnect) cancels the over at the host, whether or
not an unkey was held, so no end-of-over goes out. Until `2b90d14a2` only a held unkey did that. Otherwise the
transport stayed open and still owed its 80 ms reserve, which could go into a later tune. A held unkey is
released at once. If the operator is still holding PTT, the radio stays keyed in the new mode. When another client takes
`RAD2`, we unkey.

**On leaving, the codec gets 750 ms to stop.** The window can't unkey during that wait. If the codec has not
stopped by then, the controller stops our own transmit, whichever slice it is on, and goes on without the
codec. That covers a USB over on another slice, `TUNE`, CW and the voice keyer too. It leaves the transmitter
alone only when the radio reports another client transmitting. Until `4df69a0dd` it unkeyed only for a `RAD2`
over. This is tested as far as the backend (`leavingRad2WithAStalledCodecUnkeys`), for a `RAD2` over and with
transmit moved to another slice. Only the first has been tried on a radio.

**A codec that never stops is left behind.** Until `717110c1b` the wait had no limit, so such a codec froze
the app for good. Its thread can't be destroyed while it runs, so it is detached, and deletes itself if it
ever ends. No second codec is started before then: a slice that enters `RAD2` leaves it again, with the message
in §9.7. `aCodecThatNeverStopsIsLeftBehind` covers this without a radio.

**The microphone context belongs to the audio thread.** The controller revokes it only through a call queued
to that thread, when an over ends. Between `2b90d14a2` and `2be578767`, leaving `RAD2` also cleared it directly from
the main thread, which raced the audio thread. ON8ST found it in review.

**On the radio, 2026-12-29** (FLEX-8400, firmware 4.3.19, 1 W on 50.200 MHz, build of `22dd095ad`), one run of each,
timed from the mode change:

- With the codec thread frozen for about 2.5 s and PTT still held, the radio reported `UNKEY_REQUESTED` and `READY` at
  765 ms, while the app was still blocked. The app was blocked for 2.55 s in all.
- With a healthy codec and PTT still held, the radio stayed `TRANSMITTING` in the new mode until PTT was released.
- Back in `RAD2`, an ordinary over ended normally, with the radio `READY` 321 ms after the release, and `TUNE` stopped
  200 ms after its own stop.

Keying again during the tail was not repeated on this build. The 2.55 s is from before the change above: the
app now goes on after 750 ms.

**`TUNE` and the ATU start no over** (T14). They key the radio's own carrier, so there is nothing for
`RAD2` to send. PTT still starts one, even while a tune status is late to clear.

**Two deadlines release PTT if the tail never finishes** (T11):

- **500 ms in the transport**, from the moment the codec reports its tail queued. Nothing restarts
  it.
- **750 ms in the controller**, from the moment the unkey is held. It covers a codec that stalls
  before it reports anything, when the transport's deadline has not started.

Both are covered by tests.

**When the 500 ms deadline passes, the over is cut.** The transport sends the unkey and answers no more of
the radio's packets, and the controller has the codec drop what is still queued. The radio can then
return to receive at once (§10.24). The cost is the end-of-over and any speech queued ahead of it, which
are not sent. The 80 ms the radio holds in reserve (T19) should still play out; that is from the code, not
measured. On the radio, the deadline has only been seen to pass with artificial microphone stalls of 800 ms and more
(§10.27). Since `717110c1b` the codec holds back at most 200 ms of speech (T21), so a late microphone alone should
no longer make it pass: by the figures in the code, the rest of the over and the end-of-over then take at most
about 410 ms.

Until `8404f53aa` the engine went on answering until its queue was empty, so power stayed up for more
than a second after the unkey.

The 750 ms deadline has been tested on a radio, with the codec thread frozen on purpose (§10.33).

**A stalled codec cannot send an old over's audio in the next one.** The operator can key again while the
codec still holds the end of the last over. Overs are numbered, and the controller drops transmit audio and
tail reports until the codec has begun the current one (`a82fbb9f8`).

**Transmit on another slice.** The controller takes the microphone and holds the unkey only while
the `RAD2` slice is the TX slice (T12). Otherwise the slice goes on receiving and the other slice
transmits as usual. Entering `RAD2` never moves transmit, however the slice got there; to transmit
`RAD2`, the operator makes its slice the TX slice (§16 Q14). While `RAD2` has the microphone, the
P/CW mic slider and level gauge are the PC microphone's, whatever source the radio has selected;
when transmit moves away, both go back to the selected source.

### 9.1 Receive audio: the waveform return path

Decided on measurement. The two options:

| | **A: render locally** | **B: return to the radio** (chosen) |
|---|---|---|
| Fidelity | full | equal: flat to at least 8 kHz (§10.7) |
| Other clients hear the slice | no | yes |
| Added latency | none from the radio | about 16 ms on-site, about 22 ms over a VPN (§10.8), plus a 60 ms prebuffer (E6) |
| Slice volume and mute work | no: needs its own plumbing | yes |
| A second audio path | **yes** | no |

**B was chosen because A is the second audio path** this design exists to remove: a private
decode, buffer and mix alongside the radio's real path, with its own volume handling and a slice
whose controls do nothing. With fidelity equal and the added latency small beside RADE's own
framing, nothing argues for A.

**A and B together are rejected.** The monitor audio is mixed by the radio, and a client cannot
subtract one slice from it, so audio returned to the radio would come back to us on top of the
local render. The only way to stop that is `audio_mute`, which is shared and would also silence
the slice for the other clients B serves. This double-back was observed directly: injected audio
came back in our own monitor (§10.6).

**The return path did show audible problems on air:** noise between words, and holes in the audio.
Both had causes we could remove before sending (E5, E6, §10.22), so B stands. One consequence is
worth knowing: the radio processes audio we return, so a level that is inaudible when sent is not
necessarily inaudible when played.

### 9.2 Callsign and text

V2 streams the callsign in the modem's own data channel: one soft BPSK symbol per `rade_tx()`
step, about 25 bit/s (D1–D4). That is the only path to the far station's decoder. The Flex
`byte_stream` pair is a separate, local channel between radio and client, and carries nothing
over the air.

**Framing: FreeDV's, vendored unmodified.** `rade_api.h` offers only the raw symbol, with no
framing, sync, FEC or CRC. The framing on top is FreeDV's, from `freedv/freedv-backend`
(`third_party/radae_v2_text`), specified in that repository's `docs/reporting-protocol.md` §1.
Using FreeDV's code rather than reimplementing it is what makes the callsign interoperate with
freedv-gui 3.0.

| | FreeDV's framing |
|---|---|
| FEC | LDPC(112,56), code `HRA_56_56` |
| Sync | none: all 112 rotations are tried; a codeword is accepted when it converges in ≤ 10 iterations, passes CRC and is the unique winner |
| Integrity | CRC-8, poly `0x1D`, over the characters and the framing bits |
| Payload (56 bits) | CRC-8 (8), last-block flag (1), block index (2), 8 characters base-38 (42), reserved (3) |
| Alphabet | 38 symbols: null, `0-9`, `A-Z`, `/`. No space, no hyphen |
| Length | 1 to 4 blocks, at most 32 characters, reassembled in any order |
| Interleave | `(37·i) mod 112` |
| One block on air | 112 bits, 4.48 s |

The receiver sums soft symbols across repeats of the message, with 0.7× decay so a changed
callsign ages out (the gains are in §7.1, under D3). Its LDPC code is the same code V1 already
uses: the dense matrix upstream stores has the same data half as V1's sparse `HRA_56_56.c`, and
its other columns are the accumulator V1's sparse form leaves implicit.

**Integration rules:**

- `rade_text_rx_reset()` **must** be called when reception breaks: the position within the TX cycle
  is unknown afterwards, and the next station may be a different one. `RADEV2Engine` calls it on
  start, on sync loss, and on the first receive block after our own over, because sync need not drop
  across an over. The combining skip in `v2.0.0` makes this matter more (§10.21).
- There is **no TX-side reset.** The block cycle runs continuously and is restarted only by
  `rade_text_generate_tx_string()`. Keying does not restart it, as in freedv-gui, because a
  receiver that joins mid-over depends on back-to-back copies.
- `textDecoded()` reports confidence 1.0. Upstream calls back only for a codeword that converged,
  passed CRC and won its sweep, so no soft measure is left to report, and an invented one would be
  worse. The raw `dataSymbolReceived(float)` signal is kept for diagnosing framing problems.
- Any validation of the operator's callsign must use the 38-symbol alphabet and the 32-character
  limit.

**The EOO.** `rade_tx_eoo()` works for V2; `rade_n_eoo_bits()` returns 0 for V2 because V2's EOO
carries no data. The tail measures 128.6 ms through our TX chain (§7.1a).

**The Flex `byte_stream` pair** is not used. The decoded callsign reaches our UI through Qt
signals. Publishing it to other clients, or accepting text from them, is a possible later
addition.

### 9.3 FreeDV Reporter

RADE V1 reported to the public FreeDV Reporter map (`FreeDvClient`, PR #2173). **V2 reports in the
implementation PR.** V2 replaces V1 there (§6 decision 6), so leaving it out would take reporting
away from every RADE operator, and nothing now blocks it:

| Earlier blocker | Now |
|---|---|
| A trustworthy far-end callsign | Met. A decoded callsign is an LDPC codeword that converged, passed CRC-8 and won its sweep, stronger evidence than V1's EOO CRC |
| An agreed mode string | Met. freedv-backend `v2.0.0` `docs/reporting-protocol.md` lists `"RADEV2"` as a valid mode. `FreeDvClient` already takes the mode and sideband as parameters (`setReportingMode()`) |
| FreeDV discouraging on-air V2 use | Gone. V2 is released, FreeDV calls it stable, and freedv-gui 3.0.0 reports it |

**What V2 reports, and how it differs from V1:**

- **Mode `"RADEV2"`**, set through `setReportingMode()` when `RAD2` starts reporting.
- **Only a whole callsign.** V2's text channel carries free text, not just a callsign. A received
  text is reported only if all of it is a callsign in amateur format, the rule freedv-gui 3.0.0
  applies (`Callsign::IsValid`, PR #1670) and the server enforces (freedv-backend#91). Matching a
  callsign-shaped part of the text once reported "109HA2376" as "109HA". Text that fails is shown
  in the applet and not reported. The rule is not proof: one false callsign passed it on air
  (§10.23).
- **Drop V1's EOO trigger.** V1 reports immediately when the EOO callsign decodes, because sync
  drops soon after. V2's EOO carries no data and its callsign repeats through the over. V2 reports
  immediately on a new callsign, or on the first decode after a frequency change or after sync is
  gained, and the existing 1 s report carries it after that. The known callsign is dropped on a
  retune, on sync loss and on keying, so it is never attached to another frequency or station.
- **The 1 s report needs only sync, as in V1 and freedv-gui 3.0.0.** It goes out about once a second with
  an empty callsign until one decodes. An earlier version waited for a decoded callsign, and weak
  stations that were being received never showed as heard. **The cost is accepted:** a conjugated or
  mistuned V2 signal acquires and stays acquired (§7.1b, §10.13), so it is reported too, as it is by
  freedv-gui. An SNR floor would not prevent that: across seven off-air recordings, mean SNR on
  frequency went as low as 3.3 dB and mistuned as high as 10.6 dB.
- **Two guards keep false reports out.** Nothing is reported as received while the radio transmits, also for
  `TUNE` or an over on another slice, when the receiver gets no audio and its sync can stay up. Full duplex is
  the exception: there, only our own `RAD2` over stops the reports. A callsign or SNR that
  arrives just after keying is dropped too. After a retune or our own over, reports wait for
  a fresh SNR estimate, because the server files a report under our latest frequency.
- **`freq_change` carries `sideband`**, as protocol version 2 requires. `RAD2` is upper sideband in
  this PR, so the value is `"USB"` until LSB lands (§16 Q10). V1 sends it empty, meaning unknown.
- **Opt-in, as for V1**, through the same setting.
- **Reuse the rest:** station presence, `tx_report`, the tune/ATU guard from #2173, and the
  refusal to start with an empty callsign or grid.
- If several slices could report, `RAD2` joins the existing priority order rather than getting a
  path of its own.

### 9.4 Persistence: `RAD2` stores nothing

`RAD2` keeps **no persistent client-side state**: no `AppSettings`, no `QSettings`, no
`settingsScope()`, no SQLite, in any file this work adds. The waveform is registered again on
every connect (R9) and the codec is rebuilt on every activation, so nothing would be worth
keeping across a restart. Stated here because, since RFC #4603, the absence of state could
otherwise look like an oversight.

If `RAD2` ever needs persistent state, it is a versioned JSON document in `radio_settings`,
addressed through `RadioModel::settingsScope()`; writers read the exact row (`featureExact()`);
the `setFeature()` result is checked (S3); and it is never a flat `AppSettings` key.

**The one settings read is the callsign**, shared with V1 and FreeDV Reporter:

```
FreeDvUseRadioCallsign == "True" && radio callsign non-empty
    ? radio callsign          // radio-authoritative (Constitution II, III)
    : FreeDvMyCallsign        // the operator's saved fallback
```

It is an app-scoped operator preference, not a credential and not radio-scoped. **`RAD2` must not
grow its own callsign key**: two sources for one value is how the modem and the Reporter would
come to disagree about who is transmitting.

### 9.5 Settings authority: `clientSettingsDomains`

`RadioCapabilities::clientSettingsDomains` is empty for Flex, so `RadioStateMemory` captures and
restores nothing for a `RAD2` session. S1 and S2 (§7.1) apply to whoever changes that:

- **S1:** restored state reaches the backend before `connectRadio()`, so before registration. A
  restored `"RAD2"` lands in the G5 state. Restore the underlying mode and let mode selection
  re-derive `RAD2`, or defer the mode until registration completes.
- **S2:** the memory bank is one shared document at `radio_settings (local, '', MemoryBank)`.
  Recalling a memory saved with `RAD2` before the waveform registers applies its frequency and leaves
  the mode alone, so the slice is not stranded (§10.12). Its storage is inspectable (Settings Browser,
  `AetherSDR --config`).

No V2 file includes `sqlite3.h`; `third_party/sqlite/README.md` owns that rule.

### 9.6 When no data arrives

A radio can register the waveform and send its data where we cannot hear it: the in-radio Tailscale
service (§16 Q15), or a firewall or VPN that does not pass the waveform's own UDP port. The radio
reports nothing, and the slice is only silent, as on a quiet band.

While the codec runs, `RadeV2Controller` checks each 5 s window for waveform packets. After a window
with none, the status bar says `RAD2` isn't receiving and why it may be:

- normally, that a firewall, a VPN or another program providing `RAD2` may be the cause;
- over the in-radio Tailscale service, that the service doesn't carry `RAD2`.

The message clears when data arrives or the slice leaves `RAD2`. It never replaces another status
message, and it is offered again after each further empty window. A window in which the radio
transmitted, for any client, is not judged, because the radio sends no receive data then.

**On a FLEX-8400, receive only:** it appeared 8–9 s after data stopped and cleared about 1.4 s after
data returned. It did not appear in normal reception, on a muted slice, in USB, or after two 3 s USB
overs on another slice (§10.31). The Tailscale wording is tested only without a radio, and so is the
transmit rule with longer overs.

### 9.7 One program provides `RAD2` on a radio

The radio lets several programs register the same mode, but only the first gets its data (R11). It
refuses nothing and does not say who owns a waveform. The one sign is the slice's `mode_list`, which
has `RAD2` once per registration. `FlexWaveformProvider` decides from that count:

- **After registering, two entries:** another program was there first. Ours is withdrawn, the
  controller moves our own slices out of `RAD2`, to their earlier mode or to `DIGU` if it is not known,
  and the status bar says why. If an over is running, it is ended.
- **One entry for 1.5 s:** we provide `RAD2` and keep it. A program that comes later withdraws.

The list is not checked before registering, because the radio does not update it after a remove, so
an old entry can still be in it.

**Waiting.** A program that withdrew registers again within 2 s of the mode leaving the list. It has to
be a new registration: one made in second place gets no data even after the first has gone. Two
programs that start together can both withdraw, so each also tries again up to three times, after a
random 2 to 14 s. Such an attempt is announced only once it has succeeded.

**Why it retries even when the other program was there first.** The radio reports only a count. A
program that sees two entries cannot tell "I came second" from "we started together", so it retries in
both cases. Against a program that already has `RAD2`, the three retries change nothing. Registering and
removing a waveform during that program's over did not disturb it (§10.28).

**The slice does not return to `RAD2` by itself.** A program that withdrew has moved its slice out, also
when both started together and it then wins a retry. The operator selects `RAD2` again.

**What the status bar says:**

| When | Message |
|---|---|
| On withdrawing, and each time a slice is refused `RAD2` while waiting | RAD2 is in use by another program on this radio. It becomes available here when that program disconnects. |
| On taking over | RAD2 is available. |
| An over was ended because the radio asked for no audio (T18) | RAD2 stopped transmitting: the radio isn't asking for audio. Another program on this radio may be providing RAD2. Reconnect to try again. |
| Transmit was already on when `RAD2` got it (T23) | Transmit stopped: RAD2 can't take over a transmission that is already on. Key again to transmit. |
| The codec could not start, or an earlier one never stopped (§9) | RAD2 could not start, so the slice left it. Restart AetherSDR if this happens again. |
| The radio refused the registration | RAD2 is not available: the radio did not accept it (*reason*). Reconnect to try again. |

A refused registration is not retried: a name in use is not refused, so there is nothing to wait for.

**On the seam** this is one event, `WaveformSessionEvent::Kind::Yielded`. The session stays open and
waits, and `Opened` follows if the other program leaves. A new name for each registration comes from
`RadeV2Controller::waveformSpec()`: `AetherRADEv2-` and five random hex digits. The provider refuses a
name longer than the radio stores.

**Limits:**

- Another program can still put its own slice in the `RAD2` we provide. Its receive audio is then
  mixed into ours. AetherSDR moves its own slices out, but cannot stop another program.
- Test builds from before this change share one name and still break each other.
- From reading the code, not seen:
  - **With no slice on the radio, the count cannot be read.** A program that registered then has not
    secured `RAD2` until a slice has existed for 1.5 s. If another joins before that, both withdraw and
    retry. A retry that succeeds with no slice present is announced only 1.5 s after a slice appears.
  - If both withdraw on the first attempt and on all three retries, neither has `RAD2` until the radio
    reports the mode gone.
- Not tested: D-STAR's helper running beside `RAD2`. We have no ThumbDV to test it with.

## 10. The waveform provider protocol: measurements

What follows is the measured record behind §7.1. Each subsection gives the setup, the result
and the constraint it established. Subsection numbers are stable; two were withdrawn and keep a
one-line note. Unless stated otherwise, measurements were on a FLEX-8400 at firmware 4.2.20.41343
with AetherSDR as the only client.

**The command sequence** (as sent today; R1, R2, R4):

```
waveform create name=<X> mode=RAD2 underlying_mode=DIGU version=<v>
        → tx/rx_stream_in, tx/rx_stream_out, byte_stream_in/out (six ids, R7)
waveform set <X> tx=1
waveform set <X> rx_filter low_cut=800       one field per command (R2)
waveform set <X> rx_filter high_cut=2200
waveform set <X> rx_filter depth=256
waveform set <X> udpport=<P>                 last (R1)
```

`<X>` is a new name for each registration (R10). Early runs used one fixed name and sent
`waveform remove <X>` first.

`tx_filter` is not sent: the radio ignores it (R4, §10.10). One field per command follows
FlexRadio's own waveform glue (`third_party/smartsdr-dsp/SmartSDR_Interface/digital_voice_mode_registry.c`,
read for the protocol, not linked).

**Filter edge units (R5).** D-STAR registers `rx_filter low_cut=-3500 high_cut=3500`. That is not
a different convention but a different mode family: FlexLib clamps `FM`, `DFM`, `DSTR`, `AM`,
`SAM` and `AME` symmetrically about the carrier, and clamps `USB`, `DIGU` and `FDV` one-sided with
`if (low < 0) low = 0` (`FlexLib/Slice.cs`). D-STAR's signs on a DIGU waveform would clamp
`low_cut` to 0 and silently widen the filter.

**Data plane.** VITA-49 IF data over UDP, 24 kHz complex float32, big-endian. Outbound goes to the
radio's port 4991; inbound arrives at the registered `udpport`.

### 10.1 `RAD2` registration parameters

Derived from the V2 OFDM source. V1 is the wrong model for any of this: its modem is wider and
carries pilots.

| Quantity | Value | Source |
|---|---|---|
| Sample rate | 8000 Hz | `rade_dsp.h` |
| Carriers / M / Ncp / Ns | 14 / 128 / 32 / 2 | `rade_v2_ofdm.h` |
| Carrier spacing Fs/M | 62.5 Hz | computed |
| Occupied carriers | 1062.5–1875.0 Hz (indices 17–30) | `rade_v2_ofdm.c` |
| Centroid | **1468.75 Hz** | `rade_rx_v2.c` |
| Null-to-null occupancy | about 1000–1937.5 Hz | derived |
| The modem's own RX band-pass | 975 Hz wide at 1468.75 Hz, so 981–1956 Hz | `rade_rx_v2.c` |
| Frequency acquisition range | ±31.25 Hz | `rade_rx_v2.c` |

The modem is centred at 1468.75 Hz, not 1500 Hz: the carrier layout puts the span half a carrier
spacing low. 1500 Hz is still the right dial convention; 1468.75 Hz is the right centre for a
filter.

**RX filter: 800–2200 Hz.** That leaves about 180 Hz of guard below the modem's own band-pass and
about 245 Hz above, far beyond the ±31.25 Hz the receiver can acquire over.

**Do not narrow it for SNR.** The modem already band-passes its input inside `rade_rx()`, so a
narrower radio filter adds nothing. Worse, the SNR estimate adds `10·log10(3000 / B_bpf)` ≈
4.88 dB on the assumption that broadband noise reaches the modem; remove that noise upstream and
the SNR shown to the operator reads high. A moderate filter is justified by AGC and ADC headroom
and adjacent-signal rejection, not by modem SNR.

**Transmit is different.** The original V2 transmit chain had no filtering or symbol shaping, so
its spectrum had unsuppressed sinc sidelobes. `rade_c` now applies a 300–2700 Hz TX band-pass to
data and EOO, on by default, because the model was trained with it (`rade_tx_v2.c`, `bpf_en`). The
waveform's own `tx_filter` is ignored by the radio (§10.10), and the radio's global TX filter
(`lo=100 hi=2900`) still brackets the modem. Nothing is left for the provider to do (T6).

**Sideband: `DIGU` on every band, no `DIGL` variant.**

- **`DIGU` rather than `USB`**, as D-STAR registers `DFM` rather than `FM`: the data variant of the
  family, with squelch off, DVK excluded and no voice processing assumed on transmit. V1 already
  sets DIGU/DIGL for the same reason.
- **`DIGU` carries the dial convention.** `digu_offset` defaults to 1500 Hz, RADE's nominal centre,
  so the VFO reads the centre of the signal as other RADE stations report it. More importantly,
  `digu_offset` is the centre a width-specified filter is built around (§10.3 item 7). The client
  applies that by slice mode string, so `underlying_mode=DIGU` does not give it to `RAD2`; `RAD2`
  has to be in the DIGU-offset family (G3). Registration is unaffected, because an explicit
  `low_cut`/`high_cut` pair never goes through the width arithmetic.
- **Upper sideband on all bands** is FreeDV's stated V2 policy: freedv-gui #1397 and the `rade_c`
  v2.0.0 release notes. FreeDV allows LSB where regulations require it (§16 Q10). `DIGL` is
  accepted by the radio (§10.2), so adding it would be a descriptor change.

### 10.2 `underlying_mode` acceptance

Registration only, on a GUI-bound command connection. **No slice and no panadapter are needed to
register** (R8), so this ran alongside another connected client.

| `underlying_mode` | Result |
|---|---|
| `USB` | accepted (code 0) |
| `DIGU` | accepted (code 0) |
| `DIGL` | accepted (code 0) |

A code 0 reply shows the command was accepted, not that DIGU semantics apply to the waveform's
audio. §10.3 and §10.11 confirm that they do.

**Stream ids are reused (R6).** All three registrations returned the same six ids. Ids are freed
on `waveform remove` and issued again, so a stream id is not unique across a create/remove cycle
and must not identify a session.

### 10.3 Receive data plane

A slice in the waveform mode (`underlying_mode=DIGU`), `rx_stream_in` captured and analysed. RX
only. Probe: `tools/flex_waveform_dataplane_probe.py`.

1. **No mute (X4).** With the slice in the waveform mode, `audio_mute=0`. The radio diverts the
   modem audio to the waveform without the client muting anything.
2. **`rx_filter` is honoured, but latched at registration and mode entry (R3).**

   | `high_cut` at registration | measured −6 dB edge |
   |---|---|
   | 1500 | about 1500 Hz |
   | 2200 | 2203 Hz |
   | 3200 | 3205 Hz |

   `waveform set <X> rx_filter high_cut=…` sent while the slice is already in the mode returns
   code 0 and changes nothing: a live sweep of 1200, 2200 and 3200 Hz left the edge at the
   registered 3200 Hz each time.
3. **The registered filter becomes the slice's filter when the slice changes to the mode.** Slice
   status moved from `filter=100/2800` (USB) to the registered values.

   **A slice the radio creates already in `RAD2` does not get it.** It gets 0–3000 Hz, on 4 of 4
   session starts (2026-12-23). When `RAD2` starts on a slice with exactly 0–3000 Hz, the
   controller sets the registered edges; any other filter is left alone. Confirmed on the radio. An
   operator's own choice of exactly 0–3000 Hz cannot be told apart and is replaced too.
4. **800–2200 Hz is validated.** Relative to in-band: −32 dB at 750 Hz, −0.2 dB at 1000 Hz, flat
   1000–2000 Hz, −30 dB at 2250 Hz, −72 dB at 2500 Hz. The modem's occupancy passes unclipped.
5. **`rx_stream_in` is a complex I/Q pair in conjugate form (X2).** The two float32 components have
   equal RMS and near-zero correlation, and the spectrum of `A + jB` is one-sided at negative
   frequencies (the positive side measured 77 dB and 133 dB down across runs). The usual
   positive-frequency analytic signal is therefore `A − jB`. `rade_rx()` takes complex input, so
   no Hilbert transform is needed, but the imaginary part must be negated. Re-check the sign if a
   `DIGL` variant is ever added.
6. **24 kHz in steady state** (24 031 and 24 043 Hz measured). The first second reads about
   28 kHz and must be discarded before measuring (X3).
7. **`digu_offset` is the centre a width-specified filter is built around (G4):**

   ```
   lo = digu_offset - width/2
   hi = digu_offset + width/2          (RxApplet, width < 3000)
   ```

   A 1500 Hz-wide preset with `digu_offset = 1500` gives 750–2250 Hz. Two routes agree: an
   operator-run check through the automation bridge with a slice in a registered waveform mode
   (screenshots not preserved), and the arithmetic in the source, which reproduces 750–2250
   exactly. Items 2–4 registered explicit edge pairs, so this arithmetic never applied to them.

   **`RAD2` adds two limits** (`ModeFilters::edgesForWidth()`), because the modem's place in the audio
   is fixed. Below 3 kHz, a width under 1400 Hz becomes 1400, and the centre moves with `digu_offset`
   only as far as the passband still contains 800–2200 Hz. At the default offset, 1400 Hz gives
   exactly 800–2200. From 3 kHz up, the passband starts at 95 Hz, as in `DIGU`. The widths offered are
   1.4, 1.6, 1.8, 2.0, 2.4, 3.0, 4.0 and 6.0 kHz; the RX applet shows the first six. Edges dragged by
   hand, or saved as an explicit low and high pair, are not limited.

**Teardown is clean (N1).** On `waveform remove`, client disconnect **or an abrupt kill**, the
slice went back to its previous mode every time.

**Slices.** The radio restores a pan and slice for each GUI client on connect; that slice follows
the client's handle and disappears when the client drops. The probes use it rather than creating
their own: creating a pan and slice beside it once returned `0x50000003`, for a reason not
established.

### 10.4 What a stock client shows for a waveform mode

With a waveform registered and a slice set to it, an unmodified AetherSDR 26.7.3, with no `RAD2`
code at all, was watched rendering the slice.

**The mode problem is fixed by the waveform itself.** The stock client showed the waveform's mode
(not `underlying_mode`) in the mode field and dropdown, drew the registered RX filter as a
one-sided upper-sideband passband, and reported `audioMute = false`. Nothing had to be built for
that.

**Mode-family behaviour is not inherited.** AetherSDR classifies mode families by comparing the
slice's mode string, and `RAD2` matched none of them. Four defects followed:

| # | Defect | Consequence | Constraint |
|---|---|---|---|
| 1 | Squelch arms | squelch on an OFDM modem gates decode. Two separate sites decide it | G1 |
| 2 | Auto-notch offered | `RAD2` fell through to `isVoice`, so the adaptive notches were shown; a notch on OFDM removes carriers | G2 |
| 3 | DIGU offset control missing, and width presets cut the modem | a width preset fell through to `lo = 95; hi = width` | G3 |
| 4 | `rfGain` reset on mode entry | cause not established; `rfGain` is per pan, not keyed on slice mode, so it does not share the cause of 1–3 | open |

**Defect 3 breaks decode.** `digu_offset` is the centre a width preset is built around (§10.3
item 7), and that arithmetic is keyed on the mode string:

| Slice mode | Operator picks a 1500 Hz preset | Covers the modem's 1000–1937.5 Hz? |
|---|---|---|
| `DIGU` (offset 1500) | 750–2250 | yes |
| `RAD2` (fallthrough) | 95–1500 | **no**: everything above 1500 Hz is cut |

The slice would stop decoding after the operator touched the filter, with no error.

The family alone was not enough. `RAD2` then offered the `DIGU` widths, most of them narrower than the
signal, and a changed `digu_offset` could move even a wide enough one off it. `RAD2` now has its own
widths and limits (§10.3 item 7).

**Status.** Defects 1–3 are fixed: `RAD2` is a `DigitalVoiceModeRegistry` descriptor with
underlying mode `DIGU`, and the classification sites go through `src/gui/ModeFamily.h`, whose
digital-voice half reads the descriptor's underlying mode instead of a literal list.
`rade_v2_mode_identity_test` guards defects 1 and 2, and `mode_filter_presets_test` the widths that fix
defect 3. **Defect 4 is open and
undiagnosed.** Re-observe it before designing anything. It did not happen on 2026-12-29: the RF gain was 24 dB
before and after entering `RAD2`, looked at once.

**Other programs and memories** compare the mode string too, so `RAD2` has its own entries:

| Interface | `RAD2` reads as | When that value is set on a `RAD2` slice |
|---|---|---|
| TCI | `digu` | stays in `RAD2` |
| rigctld | `PKTUSB` | stays in `RAD2` |
| Kenwood CAT | `9` | stays in `RAD2` |
| Flex CAT (`ZZ`) | `20` | stays in `RAD2` |

- **The same name coming back changes nothing.** A client often sets the mode it was just told. TCI ended `RAD2` on
  that until `717110c1b`, which also changed it for `FDVU` (`digu`) and `FDVL` (`digl`). To leave `RAD2` from such a
  client, set a mode with another name.
- **Filters.** A width set through rigctld is centred on 1500 Hz and is never narrower than
  800–2200 Hz. TCI and the other CAT dialects set edges directly, and those are not limited.
- **Memories** can store `RAD2`, and the editor lists it. One created through the automation bridge
  without filter edges gets 800–2200 Hz.
- **Keying from TCI.** `RAD2` sends only the PC microphone, so the source a client names decides:
  - **A plain `trx`** keys it like the operator's own PTT, with the end-of-over. Audio the client sends
    unasked is dropped.
  - **A `trx` naming `tci` or `dax`** asks to send the client's own audio, and is refused before anything
    is keyed or a DAX transmit stream is created. Keying with the microphone instead would put the room
    on the air for a client that asked for something else. The status bar says: "*client* didn't
    transmit: RAD2 sends your PC microphone, not a program's audio. Use another mode, such as DIGU, for
    that program."
  - **The reply is the receiver's actual state**, because TCI has none for a refusal: `trx:N,false`, or
    `trx:N,true` if the operator is already on the air there. That over is not disturbed.
  - **From a client that already keyed `RAD2` with a plain `trx`**, the same request is a repeat. The over
    carries on with the microphone, and there is no message.
  - A key-up that had to wait is judged by the mode it would transmit in. The rule does not apply while
    another program provides `RAD2`.

### 10.5 The TX contract, read from the vendored waveform code

Most of the transmit contract can be read without keying, because a transmitting waveform
implementation is already in the tree. These are wire-observable facts (layout, constants, order,
cadence). FlexRadio's files (`vita_output.c`, `sched_waveform.c`, `hal_listener.c`) are read, not
copied. Where these facts overlap with captures (§8, §10.3) they agree.

1. **Outbound framing (E4):**

   | Field | Value |
   |---|---|
   | Header | `IF_DATA_WITH_STREAM_ID \| CLASS_ID_PRESENT \| TSI_UTC \| TSF_REAL_TIME \| (packet_count << 16) \| (7 + samples*2)` |
   | `class_id_h` | `0x001C2D` (FlexRadio OUI) |
   | `class_id_l` | `0x534C03E3`: slice audio, 24 kHz, 32-bit, stereo, IEEE-754 |
   | Timestamp | UTC seconds plus fractional picoseconds |
   | Payload | big-endian float pairs, 8 bytes a sample, 128 samples a packet |
   | Destination | the radio's port 4991 |

2. **The packet count is per stream (E3):** 4 bits, from 0 for a newly seen stream, wrapping at 16.
3. **Outbound pairs are stereo audio, not I/Q (E2).** D-STAR writes the same mono sample to both
   slots, for decoded speech and for its modulated passband, and the class id says stereo. D-STAR
   works on air, so the radio cannot be reading the pair as I/Q. The TX path therefore sends a
   real passband signal in both slots, and the radio's DIGU stage upconverts it. The asymmetry
   with §10.3 is expected: `rx_stream_in` is the demodulator's complex baseband; the outbound
   streams are audio.
4. **TX cadence follows inbound `tx_stream_in` (T1).** The scheduler is purely reactive; there is
   no transmit clock of its own. When the radio stops sending `tx_stream_in` at unkey, the pump
   stops and anything still queued is lost. D-STAR solved this by synthesizing buffers stamped
   with `tx_stream_in_id` during its drain. V2 needs the same for its EOO (T3).
5. **Which stream id to send on** was settled by measurement: the inbound one (§10.6).
6. **Registration order (R1):** `tx=1` first, then the filters, then `udpport`.
7. **Faults (T8):** `TX_FAULT`, `TIMEOUT` and `STUCK_INPUT` all mean cancel, so the provider needs
   a cancel path.

### 10.6 TX without RF

Questions that need the radio but not a transmitter. Probe: `tools/flex_waveform_tier1_probe.py`.
It never keys; `tx=1` and the TX-slice designation are restored on teardown.

**Positive control.** With the slice in ordinary `USB`, the `remote_audio_rx` monitor carried
audio (RMS 2.7e-02). Without that, a null result below would only show a misconfigured monitor.

**A waveform slice contributes nothing to the monitor (X5).** With nothing injected, the monitor
carried exactly zero (RMS 0 over 376 packets).

**T1: the radio uses the INBOUND stream id; the `*_out` ids are ignored (E1).**

| Pass | Send on | Tone | Monitor RMS | Result |
|---|---|---|---|---|
| 1 | `rx_stream_out_id` | 1200 Hz | **0** | nothing |
| 2 | `rx_stream_in_id` | 1700 Hz | 4.20e-02 | **used** |
| 3 | `rx_stream_out_id` | 900 Hz | **0** | nothing |

Pass 3 repeats pass 1 after pass 2 proved the path live, so the null is not warm-up. Repeated with
`underlying_mode=USB`, with the same result. This matches D-STAR, which sends on the inbound id and
never reads the `*_out` ids. The same pass also showed the double-back in §9.1: audio sent to the
radio came back in our own monitor.

This is also why §8's ~2.8 kHz "cap" is withdrawn: that probe sent on `rx_stream_out_id`. The
monitor audio it measured was most likely the slice's ordinary SSB audio; the stock SSB filter
(`filter=100/2800`) matches its −6 dB at about 2800 Hz exactly. That explanation is likely but not
proven.

**T2: `tx_filter` accepts everything.** `low_cut` of −3500, −1, 0 and 300, `high_cut` of 2400 and
4800, and `depth=256` all returned code 0. Whether any of it is applied needs the transmitter
(§10.10: it is not).

**T3: `tx_stream_in` does not flow before PTT (T2).** No packets on the TX stream over 6 s unkeyed,
while `rx_stream_in` delivered 1125 over the same window. So the radio both starts and stops the
TX pump, and once it has unkeyed, synthesized ticks are the only way the EOO tail gets out.

**Design consequence: `tx_stream_in` is the clock, `AudioEngine` is the audio.** The transport
takes only a sample count from each inbound TX packet and never reads the payload. Keyed, the
stream was measured flowing but carrying silence (§10.9). That says nothing about whether it can
carry the radio's own microphone: the source was set to PC with no PC audio, so silence was expected
either way. This design does not depend on the answer (§16 Q16).

### 10.7 The return path is not band-limited

Probe: `tools/flex_waveform_return_bandwidth_probe.py`. A 100 Hz to 11 kHz log sweep sent on
`rx_stream_in_id`, captured at the same time from `remote_audio_rx` (uncompressed), with three
registered RX filters.

Response in dB, relative to each trace's own 300–2000 Hz level:

| Hz | `[800, 2200]` | `[100, 2800]` | `[0, 8000]` |
|---|---|---|---|
| 1000 | −0.1 | +0.2 | −1.5 |
| 2000 | −4.8 | −3.2 | −2.2 |
| 2800 | −5.9 | −4.7 | −3.8 |
| 4000 | −5.4 | −8.0 | −7.7 |
| 6000 | −7.3 | −10.0 | −9.0 |
| 8000 | −10.1 | −8.3 | −9.5 |

1. **There is no band limit.** The response is about 10 dB down at 8 kHz with no knee, and that is
   the sweep, not the channel: a log sweep falls 3 dB per octave, so a flat path reads −12 dB from
   500 Hz to 8 kHz. The path is flat to within the method's noise.
2. **The registered RX filter does not shape the return.** The three curves agree within scatter,
   although the slice's filter followed each registration. The filter applies to the modem audio
   going to the waveform, not to the audio coming back, so a filter sized for the modem cannot
   harm the returned speech.

The probe's printed "−6 dB edges" are an artefact of a first-crossing heuristic on a gently
sloping trace and are not filter edges.

Measured on a LAN with `compression=none`. A client on a WAN link gets Opus on its monitor stream;
that case is excluded here and by §6 decision 11.

### 10.8 Return-path latency

Probe: `tools/flex_waveform_return_latency_probe.py`. A steady 24 kHz stream of silence sent on
`rx_stream_in_id`, with 40 ms tone bursts in it. Each burst was timestamped as its packet left the
socket and again when it appeared in `remote_audio_rx`. The monitor is silent in the waveform
mode, so onsets are unambiguous.

| burst | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|---|
| ms | 22.7 | 22.1 | 25.5 | 35.5 | 45.6 | 43.5 | 46.7 | 46.2 |

**The round trip is about 22 ms.** Take the minimum, not the median: the upward drift is the probe's
own clock. It paced packets off a local timer at exactly 128/24000 s, and about 24 ms of growth
over 7.4 s is a 0.3 % clock mismatch accumulating in the radio's buffer. The provider clocks its
output off the radio's own packets and does not drift. Resolution is one packet, 5.33 ms.

**Where the 22 ms goes.** The measuring station reached the radio over a WireGuard VPN, which the
radio treats as LAN (uncompressed). Network round trip measured separately: minimum 5 ms, average
7 ms.

| component | ms |
|---|---|
| measured round trip (minimum) | about 22 |
| network round trip | about 6 |
| **radio-side buffering, mixing and packetisation** | **about 16** |

So an operator on the radio's LAN sees about 16 ms, and a VPN operator on a short path about 22 ms.

**Select slices by `client_handle` (N2).** The radio lists every slice in use. With a second client
connected, a probe that picked slices by position drove the other client's slice and produced
plausible, meaningless figures, including a negative latency. The probes now select by the
connection's own client handle and refuse to run without a slice of their own.

### 10.9 Live TX at 1 W

50.340 MHz, 1 W indicated into a 6 m antenna, about 76 s keyed in bursts under 5 s, the station
identified in CW, the operator supervising. Probe: `tools/flex_waveform_tier2_probe.py`. Results are
from the radio's own telemetry.

**A. The waveform TX path works, on the inbound stream id (E1).** Audio on `tx_stream_in_id`
produced RF, the interlock reported `TRANSMITTING`, and forward power followed drive.

**B. Power transfer is linear.** A 1500 Hz tone, drive 0.05 to 1.00:

| drive step | expected dB | observed dB |
|---|---|---|
| 0.05 → 0.10 | +6.02 | +0.50 |
| 0.10 → 0.20 | +6.02 | +1.70 |
| 0.20 → 0.35 | +4.86 | +2.90 |
| **0.35 → 0.50** | **+3.10** | **+2.70** |
| **0.50 → 0.70** | **+2.92** | **+2.90** |
| **0.70 → 1.00** | **+3.10** | **+3.40** |

Above drive 0.35 the transfer is linear within 0.4 dB. The low points sit on the forward-power
meter's floor (about 11 dBm on a 100 W coupler) and measure the instrument. The top step
over-performs, which rules out compression (that sags at the top). This run was into a 2.4:1
mismatch with the ATU bypassed; §10.10 repeats it matched.

The ALC and COMPPEAK meters were also at their idle values throughout, but those meters sit
upstream of where waveform audio enters the TX chain and cannot see it (§10.15). The absence of
ALC action is established in §10.15 and §10.17, not here.

**D. `tx_stream_in` flows only while keyed (T2).** 441 packets keyed, none unkeyed (§10.6). Its
peak sample was 0.0000 (microphone input set to PC, no PC audio), so it carried silence (§10.6
design consequence).

**E. The radio holds TX through an underrun (T4).** Stopping the stream for 1.5 s while keyed left
the interlock in `TRANSMITTING`; forward power sagged from 22.0 to 15.3 dBm and recovered on resume.
The carrier is kept, but the tail still has to be fed to be sent (T3).

**`slice tune` outside the pan's span returns code 0 and does nothing (N3).** Move the pan first.

### 10.10 `tx_filter` is ignored; linearity confirmed with a matched antenna

A second keyed run, about 48 s, ATU engaged.

**Linearity under a good match:**

| drive | forward dBm | watts | SWR |
|---|---|---|---|
| 0.35 | 18.9 | 0.077 | 1.00 |
| 0.50 | 21.9 | 0.153 | 1.00 |
| 0.70 | 24.9 | 0.308 | 1.00 |
| 1.00 | 28.3 | 0.680 | 1.53 |

Worst step error above 0.35: 0.35 dB. No top-end sag. Linear mismatched and matched, so foldback
does not explain anything.

**The waveform's `tx_filter` is accepted and ignored (R4).** A constant-amplitude swept tone under
two registrations, in forward dBm:

| Hz | `tx_filter [800, 2200]` | `tx_filter [300, 3600]` |
|---|---|---|
| 500 | 22.2 | 22.4 |
| 1000 | 21.9 | 21.9 |
| 1500 | 21.9 | 21.9 |
| 2000 | 22.2 | 22.3 |
| 2400 | 22.5 | 22.5 |
| 3000 | 14.6 | 14.5 |
| 3500 | 11.7 | 11.7 |

Registrations 500 Hz apart on the low edge and 1400 Hz on the high edge differ by at most 0.1 dB.

**A filter does act: the radio's global TX filter.** Both curves fall above 2400 Hz, and the
transmit status shows `lo=100 hi=2900`. That filter is shared by every mode and is not ours to set
per waveform. The modem's 1000–1937.5 Hz passes it flat. Out-of-band suppression of the modem's
own sidelobes is therefore the TX chain's job, and `rade_c` now does it (T6, §10.21).

### 10.11 Sideband sense: upper sideband, no TX conjugation

§10.5 read from D-STAR's code that outbound streams are stereo audio, so there is no conjugate
convention to get wrong on transmit. This measures it.

**Instrument.** The radio can draw its own transmitted signal on the panadapter
(`transmit set show_tx_in_waterfall=1`), which is in the RF domain. The FFT bins were read
numerically at a 20 kHz span over 1024 bins, 19.5 Hz a bin. Probe:
`tools/flex_waveform_sideband_probe.py`. This 8400 blanks RX while transmitting, so what the pan
shows during TX is generated by the radio, not received. The same tone went through the same path
under two underlying modes, so the control shares every code path with the test:

| pass | predicted | measured | error |
|---|---|---|---|
| `DIGU`, 1000 Hz | +1000 Hz | **+987 Hz** | 13 Hz |
| `DIGU`, 2000 Hz | +2000 Hz | **+1984 Hz** | 16 Hz |
| `DIGL`, 1000 Hz | −1000 Hz | **−1007 Hz** | 7 Hz |

Every error is within one bin. Moving the tone 1000 Hz moved the peak 997 Hz, so the axis is a real
frequency mapping; `DIGU` and `DIGL` landed on opposite sides of the dial, so the display is
sideband-aware.

**Result (T7, E2): `DIGU` puts our audio above the dial. Upper sideband is correct, and nothing is
conjugated on transmit.** The asymmetry is now measured on both sides: inbound `rx_stream_in` is
conjugate I/Q and needs its imaginary part negated (§10.3); outbound is audio and must not be
touched.

**`digu_offset` does not move RF placement (G4).** A 1000 Hz tone landed at +987 Hz and a 2000 Hz
tone at +1984 Hz, at the audio frequency with no 1500 Hz shift.

Not measured, and not blocking: sidelobe levels (computable from the samples we generate), IMD, and
EVM (covered by a real V2 station decoding us).

### 10.12 First bring-up on air (2026-07-29)

The first launch of the wired-up client against the radio (FLEX-8400, then on fw 4.2.20.41343).
Both defects were in the activation path, not in the waveform protocol.

**`mode_list` refreshes on an open slice.** With the waveform registered at connect, `RAD2` appeared
in the mode list of an existing slice at once. Registration alone publishes the mode.

**Defect 1: registering on mode-select is a deadlock (R9).** The first wiring registered the
waveform when the slice mode became `RAD2`, but the radio only offers `RAD2` after registration. The
mode never appeared, and nothing logged a reason. Registration belongs to the connection (R8); §10.2
had already registered a waveform with no slice in existence.

> **Do not "fix" the early registration.** The connect edge we register on
> (`RadioModel::connectionStateChanged(true)`) fires before the `client gui` handshake completes.
> Registration works there, on air. If a strict link ever rejects the early `waveform create`, retry
> on the capability edge (§7.2a). Do not move registration behind mode selection.

**Defect 2: the registry gate (G5).** Selecting `RAD2` then did nothing, with one log line:

```
WRN default: SliceModel: digital-voice mode rejected: The requested digital-voice mode is not running
```

`SliceModel::setMode()` resolves `RAD2` through `DigitalVoiceModeRegistry`. `transferSlice()` refuses
until `activateMode()` has run, and `setMode()` then returns early: no `slice set mode=` and no
`modeChanged()`. The mode combo still showed `RAD2` while the slice stayed in USB, which points at
the wrong subsystem. The fix calls `activateMode()` when the session opens (it cannot be refused:
another registered digital-voice mode does not block it), as D-STAR does when its
helper starts. Guarded by `rade_v2_mode_identity_test::aSliceCannotClaimRad2UntilTheModeIsRunning`.

**`RAD2` on a slice before we register.** Two routes put it there, and neither may strand the slice:

- **The radio reports it.** The radio can restore a slice in `RAD2` at connect, and another client can
  provide the mode. `SliceModel` used to refuse the claim and command the slice back to its old mode.
  The report now stands (Principle II), without a claim. When our registration completes, slices
  already in `RAD2` are claimed: the first starts the codec, and a second returns to the mode it had.
  While another program provides `RAD2`, a slice of ours that is reported in it is moved out instead
  (§9.7), because its receive audio would go to that program. D-STAR still corrects the mode when its
  helper is stopped. Unit-tested only.
- **A memory is recalled** (S2). What happens depends on whose memory it is:

  | Memory | `RAD2` registered | Not registered | Evidence |
  |---|---|---|---|
  | The radio's own | `RAD2`, the memory's frequency, 800–2200 Hz | the radio puts the slice in `DIGU`, where it stays after registration | FLEX-8400 |
  | AetherSDR's own bank (#4590) | `RAD2` at the memory's frequency | the frequency is applied and the mode is unchanged; not claimed later | unit test |

### 10.13 TX validated off-air (2026-07-29, websdr, 14.192 MHz)

Two AetherSDR RAD2 overs, recorded by a third-party websdr at 8 kHz and decoded offline with
`rade_v2_decode_wav`. Both decode, and each end-of-over frame is detected exactly once.

| | recording A | recording B |
|---|---|---|
| duration | 14.02 s | 12.91 s |
| first sync | 3.04 s | 2.80 s |
| synced blocks / frames decoded | 394 / 200 | 354 / 178 |
| **end-of-over detected** | **1, at 11.12 s** | **1, at 9.98 s** |
| SNR peak / mean | 17.7 / 12.3 dB | 17.7 / 12.0 dB |
| frequency offset | +9.8 Hz | +9.7 Hz |

**T9 is confirmed on air.** The EOO detector correlates against a template (`rade_rx_v2.c`), so a
smeared or truncated tail would not be found. It survived the 8→24 kHz resampler, the terminal
`flush()`, the transport's drain clock, the radio, the path and the websdr. While synced, frame
recovery is essentially total: 200 × 40 ms = 8.0 s of an 8.08 s sync window. The +9.8 Hz is the
websdr's tuning and costs nothing; removing it leaves SNR unchanged.

**Sync dropped and re-acquired 2–3 times per over.** Not diagnosed from these recordings; §10.20
later found the cause of the receive-side failures.

**Field corroboration of §7.1b.** Offsetting the input −140 to −30 Hz produced *more* synced blocks
(489 against 394) while SNR fell from 12.3 to about 7 dB and EOO detection vanished. A high sync
count is not evidence of a decode.

### 10.14 Inline data channel on a real path (2026-08-02), evidence withdrawn

This reanalysed the §10.13 recordings for the callsign symbol stream, found a 32-bit period, and
inferred a symbol error rate of 15–16 %, which argued for soft accumulation across repetitions.

**Its evidence is void.** §10.18 showed the receive-side figures could not be trusted, and §10.20
found why: the receive input was 15–24 dB below the level `rade_rx()` needs. Every off-air
data-channel figure taken before the §10.20 fix measures that defect, not the channel. Nothing in
§9.2 was changed on the strength of this section, and nothing should be.

Kept from it: turn on the `aether.radev2.text` and `aether.radev2.codec` log categories on any OTA run, so that
what was transmitted is observed rather than inferred. The callsigns sent and received are in the first.

### 10.15 The radio's TX chain, read on meters that can see us (2026-08-03)

20 m, 63 W, RAD2 with speech, about 10 s keyed, every TX meter sampled at about 3.7 Hz through the
automation bridge.

| stage (meter) | reading | |
|---|---|---|
| `CODEC`, `TXAGC`, `SC_MIC`, `AFTEREQ`, `SC_FILT_1`, `ALC` | −150.0 | microphone chain, which RAD2 never enters |
| `COMPPEAK` | 0.0 | sentinel, see below |
| **`RM_TX_AGC`** | **−4.1** | **our audio enters here** |
| `SC_FILT_2` | −6.2 | −2.1 dB, constant: fixed filter loss |
| `TX_AGC`, `B4RAMP`, `AFRAMP`, `POST_P` | −6.2 | track each other exactly |
| `ATTN_FPGA` | −7.0 | when not 0.0 |
| `FWDPWR` | 48.2 dBm | about 63 W |

1. **Waveform audio enters at `RM_TX_AGC`**, after the microphone chain, ALC and speech processor.
   That is why the ALC and COMPPEAK readings in §10.9 were meaningless.
2. **Injection to `POST_P` is flat within about 0.5 dB.**
3. **Nothing pumps:** `RM_TX_AGC` −3.8 to −4.8 and `FWDPWR` 47.6 to 48.6 dBm over ten seconds. The
   meters are smoothed at 3.7 Hz, so this rules out slow gain control, not millisecond limiting.

**A bit-exact 0.0 on these meters is a sentinel, not full scale.** `ATTN_FPGA` read 0.0 in 27 of 57
samples at idle, with nothing transmitting. `has_value` is `true` and `age_ms` normal on those
samples, so neither field filters them. Discard exact 0.0 on any meter (§10.17 found the same on
`COMPPEAK`).

### 10.16 The receiving websdr's AGC was an impairment (2026-08-03)

| | transmitted envelope | received envelope | implied channel gain |
|---|---|---|---|
| receiver AGC on | sd 0.57 dB | sd 2.90 dB | range **−14.5 to +1.7 dB** |
| receiver RF gain fixed | sd 0.57 dB | sd 2.32 dB | range −6.2 to +3.5 dB |

A 13 dB, 600 ms collapse existed only in the received copy and went away with the receiver's gain
fixed. Two method warnings, each of which first produced a wrong answer:

- A correlation normalised per window cannot see gain changes slower than the window: it reported
  ρ = 0.987 across a 13 dB dip. Measure the envelope.
- The TX tap keeps only the last over. Match durations and timestamps before comparing a tap with a
  capture.

### 10.17 The TX path is linear: two-point measurement (2026-08-03)

Two overs, at unity and at −10 dBFS (`AETHER_RADE_V2_TX_PEAK_DBFS`), 14.192 MHz, RF power 100, about
13 s each. A linear path moves every stage by exactly 10 dB.

| stage | unity | −10 dBFS | delta |
|---|---|---|---|
| `RM_TX_AGC` | −4.0 | −14.2 | −10.2 |
| `SC_FILT_2` … `POST_P` | −6.2 | −16.3 | −10.1 |
| `ATTN_FPGA` | −7.1 | −16.7 | −9.5 |
| **`FWDPWR`** | **47.5 dBm (56 W)** | **37.1 dBm (5.1 W)** | **−10.4** |

**The radio does not compress, limit or clip RAD2 audio at unity.** The taps show the knob was a pure
scalar: PAPR 5.85 and 5.82 dB, nothing over full scale.

**The FT8 "−10 dBFS" habit does not apply.** It exists because soundcard audio feeds the microphone
input, ahead of the ALC. RAD2 enters after it (§10.15), so there is no ALC to back off from.
Transmitting at unity is correct; backing off only radiates less. Scope: one radio, one band, one
drive setting.

### 10.18 Receive-side failures that looked like the channel (2026-08-03), premise superseded

An 18 s over captured on the websdr, with the `tx4` tap as ground truth. The tap decodes `"NF0T"` ×6.
The capture gave zero CRC-valid frames, a BER of 50.9 % that did not change with deliberate symbol
slips, and mean soft magnitude about 0.3 against 0.999 on the tap. Bench impairments (AWGN to
2.3 dB, frequency offset, Opus at 8 kbit/s, flat and selective fading) all left soft magnitude at
0.67 or above. No single impairment reproduced it.

**The clue was read the wrong way.** Two captures agreed to 0.03 in soft magnitude while differing
by 8 dB in SNR and 12 dB in level. That pointed to something fixed in the receive chain. §10.20 found
it: our own receive input level. This section's conclusions about the websdr, the codec and the
framing are void. Two things stand:

- **Voice and data do not degrade together (§7.1 D3).** Voice was intelligible while the data
  channel carried nothing.
- **Do not redesign the framing on off-air BER** taken before the §10.20 fix.

### 10.19 Withdrawn

Reported that the received OFDM carrier structure collapsed in flight. **Wrong: the analysis measured
carrier contrast at nominal frequencies on a capture 17 Hz off, which sampled the gaps between
carriers.** With the offset applied, received contrast was within 0.9 dB of transmitted. The radio's
own FFT of its own transmission (via `txwaterfall`) matched ours within 1.1 dB at the same bin width.
The radio transmits our signal faithfully. Kept as a number so citations resolve.

### 10.19a Withdrawn

The original text of §10.19, superseded by its retraction and then by §10.20. The two per-over
counters it added stay in the code and are logged per over: `txUnderruns` (8 of 1823 ticks, which
retired the padding hypothesis) and the stream's `emitFailed` (0). That underrun figure included the
silence before the first modem frame, which is now counted separately (§10.26). Since `4b9f28d4d`
`txUnderruns` counts 40 ms holes, not ticks (§10.27).

### 10.20 Root cause: `rade_rx()` needs its input near full scale (2026-08-03)

**An integration defect on our side.** Taking 12 s of a local X6100 capture (correlation 0.987 with
what we sent, matched-filter SNR +5 to +16 dB) and changing only its amplitude:

| frequency offset | peak level | callsign frames |
|---|---|---|
| intact (−16.9 Hz) | −23.3 dBFS | 0 |
| intact | **−0.9 dBFS** | **4 × "NF0T"** |
| removed | −23.6 dBFS | 0 |
| removed | **−0.9 dBFS** | **4 × "NF0T"** |

**Amplitude alone decides it.** The threshold lies between −11.6 and −5.6 dBFS peak. Sync (586
blocks) and the SNR estimate (15.1 dB) were identical at every level, so the modem-domain indicators
stay healthy while the autoencoder, a neural network fed 23 dB below its training level, returns
wrong features. Voice failed for the same reason.

The engine passed received I/Q to `rade_rx()` with no level normalisation. Every bench test had
passed because each added impairments to a full-scale tap: the one variable that mattered was the
one held constant.

> **How this was nearly missed.** An early test "proved" the receiver scale-invariant: it scaled
> int16 samples through `np.clip` on a file already at −14.8 dBFS, so +18 dB just clipped the signal.
> Scale in float. What found the cause was a 2×2 of offset × amplitude on one aligned span, after
> eight single-variable eliminations had each missed it.

### 10.20a Receive AGC, superseded by the library's

Our fix was `src/core/RadeV2RxAgc.h`, a per-block RMS normaliser with the reference receiver's
constants (`radae_v2.py`, `_compute_gain`: target −3 dB, gain clipped to ±20 dB). Without hand
scaling it took the X6100 capture from 0 to 5 callsign frames and one websdr capture from 0 to 1,
with no regression on the tap.

**That header is deleted.** Upstream moved an AGC into the library, on by default, and then replaced
the memoryless form with a persistent IIR power estimate (§10.21). Two cascaded normalisers would
move the operating point, so ours went. The X6100 capture (18.4 s at −23.6 dBFS peak, with matching
`tx5`/`tx6` taps) remains the regression fixture for this defect.

### 10.20b Live-path confirmation (2026-08-03)

The X6100 capture that decoded to nothing before the fix was replayed over the air from the X6100,
and AetherSDR decoded it live in `RAD2` with good voice. That exercises the shipping receive path
end to end. It does not re-test the low-level case, since the Flex delivers its own level.

The telemetry gap this test exposed is closed. Sync, SNR, frequency offset and decoded callsign now
reach the VFO indicator and the RADE applet (`MainWindow_DigitalModes.cpp:427-447`). FreeDV Reporter
is connected too (§9.3).

### 10.21 The vendored library: `rade_c` v2.0.0

`third_party/radae_v2` is `freedv/rade_c` at tag **`v2.0.0`** (`9d7a950d`, 2026-12-17), API 2.5.
It reached there through three re-vendors: `c8a3dc15` (2026-10-10), `79e3374f` (2026-12-13) and
`v2.0.0` (2026-12-20, a fast-forward of 18 commits). freedv-backend's `v2.0.0` tag, which
freedv-gui 3.0.0 builds, pins the same `rade_c` tag, so we compile what FreeDV ships.
`AETHER_VENDORING.md` in that directory is the full record; this section keeps what the design
depends on.

**Local deltas are measured, not recalled.** `scripts/setup/rade-v2-vendor-delta.py` compares the
tree with an upstream tarball. Run it against the old pin before copying and the new pin after; a
dropped delta is otherwise invisible. At `v2.0.0`:

| scope | deleted | added | modified |
|---|---|---|---|
| `src/` | 16 (test and tool programs) | **0** | 2 (`rade_api.h`, `rade_speech.h`) |
| `cmake/` | 1 | 1 (`PatchOpusForV2.cmake`) | 0 |
| root files | 0 | 0 | 0 |

- **The Win32 export delta now applies to two headers.** v2.0.0 split the public API into
  `rade_api.h` and a new `rade_speech.h`, each with the same `_WIN32` block. Patching only the first
  leaves every `rade_speech_*` symbol `dllimport __stdcall`, which fails only at the MSVC link.
  Upstream's new `rade.map` is an ELF version script and does not retire the delta.
- **Opus is the 1.6.1 release, vendored** (`third_party/opus-rade`): the release and SHA-256 that
  upstream's build downloads, but built offline (§11). `PatchOpusForV2.cmake` stays, because Opus
  1.6.1 still needs the buffer-size change.
- **Normalise line endings on the way in.** Upstream ships `rade_ofdm.c/h` with CRLF. The delta
  script ignores line endings by design, so only `git diff --stat` shows the churn.
- **The CPU-dispatch defect** (§11) was in our build, not in the vendored source.

**Behaviour changes since the original vendor, each of which can move decode results:**

| change | where it came in | consequence |
|---|---|---|
| receive AGC in the library, on by default, IIR power estimate | `c8a3dc15` | our AGC deleted (§10.20a); the Level 1 loopback calls `rade_rx_set_agc(rx, 0)` so its "no AGC" declaration is enforced |
| TX SSB band-pass 300–2700 Hz, on by default | `c8a3dc15` | retires T6; measured to help slightly; the T9 tail is unchanged at 3087 samples |
| `timing_adj` enabled (was dead code), `limit_pitch` clamp | `c8a3dc15` | decode behaviour changes; re-measure, do not tune |
| `rade_get_stats()` (sync, timing, frequency offset, AGC gain, SNR) | `c8a3dc15` | the supported source for §7.1b's SNR-beside-sync |
| `rade_mistune()`, non-finite input guard, `rade_clock_offset_ppm()` | `79e3374f` | the NaN guard retires X8 |
| `has_eoo_out` may be NULL | `79e3374f` | X7 retired: the V2 branch never touched `eoo_out` in any version we vendored |
| opaque `struct rade`; `rade_speech.h` | `v2.0.0` | nothing of ours dereferenced the context. `RADEV2Engine` moved off Opus's private headers to `rade_speech.h`, as freedv-backend did |
| speech encoder runs Opus's selected `arch` instead of `arch=0` | `v2.0.0` | on x86-64, feature extraction now takes the same SIMD path as upstream; it can move features in the low bits. ARM builds run it scalar, unmeasured (§11) |

**Level 1 has not been re-measured since `c8a3dc15`**, where it was **0.080** (threshold 0.0902;
2487 steps, 1237 decoded, 2473 synced, SNR 19.3 dB), unchanged with the library AGC on or with our
TX chain inserted. At v2.0.0 only the codec loopback test was re-run: 225 synced, 113 decoded, SNR
24.3 dB, unchanged. The `arch` change above is reason enough to re-run Level 1 before the
verification submission.

> **Method note from the AGC work.** Attenuating the input WAV by 20–30 dB did not test the AGC: it
> degraded the speech, while the AGC acts on modem samples whose level the modulator sets. The
> library's `gain` statistic answered in one run (1.0000 with AGC off; 0.96–1.09 with it on).

**Upstream items once open on this pin, now closed:** `rade_c#26` (the NaN stop, fixed as above; its NULL
`eoo_out` case never reached the V2 branch), `rade_c#24` (macOS build), and `drowe67/radae#81` (EOO tuning, closed
2026-11-25). The T9 tail figure no longer waits on an open threshold change.

**The text framer is a separate tree.** `rade_c` has no `rade_text` implementation; v2.0.0's
`rade_v2_text_test.c` tests the raw symbol transport with a throwaway framer. The callsign framer is
`third_party/radae_v2_text`, from `freedv/freedv-backend` (formerly `tmiw/freedv-backend`) at tag
**`v2.0.0`** (`43761e38`, 2026-12-21). Compared with our previous pin, `e78628c5`, it changes, in
what we compile:

- one decode-behaviour change in `rade_text.cpp`: a second `rx_cycle_blocks` skip, in the
  block-combining loop. The previous pin already had the first, in slip tracking. Both act only on
  text over eight characters, which takes two or more blocks. Measured below;
- per-block BER debug statistics;
- a deleted copy constructor;
- in `util/audio_spin_mutex.h`, `std::atomic<bool> flag = ATOMIC_FLAG_INIT` becomes
  `std::atomic<bool> locked_{false}`. `ATOMIC_FLAG_INIT` is specified for `std::atomic_flag`, so its
  use here is unguaranteed by the standard. It initialises to false on every toolchain we ship
  (MSVC expands it to `{}`, libstdc++ to `{ 0 }`), so this is portability, not a live defect;
- otherwise comments.

The LDPC code, interleaver and encoder are byte-identical, so the bump does not change what goes on
the air.

**The combining skip, measured** on a bench that feeds symbols straight to `rade_text`, with no
codec and no radio: old pin against new on the same noise, 8 runs of 2 minutes per case, messages of
1, 2 and 3 blocks at 20, −3 and −5 dB. Both decode the same copies in the same median time and none
wrong; at −5 dB neither decodes anything. The gain is CPU:

| at 20 dB | combined evaluations | µs per symbol |
|---|---|---|
| `KH6/NF0T/P` (2 blocks) | 76652 → 36550 | 475 → 197 |
| a 3-block message | — | 526 → 141 |

A one-block callsign never skips. **The skip makes the receive reset matter more.** When a one-block
station follows a two-block one at −4 dB, the old code without a reset decoded the new station in 4
of 8 runs and `v2.0.0` in 1 of 8. With the reset, both decoded it in 3 of 8. The sample is small, but
it is why the reset sites in §9.2 are required.

### 10.22 Receive audio on air: noise in pauses, and bursts (2026-12-22)

Live RADE V2 stations on the FLEX-8400 had noise between words that freedv-gui does not have. The
audio we sent and the radio's playback of it were recorded and compared.

- **The noise is our own codec residue, made louder in the radio.** The residue is near −100 dBFS
  when sent. About 200 ms into a pause the radio's playback of it rises by about 64 dB, close to
  the level of the speech. **The slice AGC is the likely cause; it was not isolated.**
- **Bursts left holes.** The codec decodes a block at a time, and its audio went back 7 or 8 packets
  at once. The playback had small holes and timing slips. D-STAR and FreeDV's own Flex waveform send
  one packet per packet received.

The fixes are E5 and E6. Zero stays zero at any gain, so E5 does not depend on what raises it.

| Radio playback | Before | After |
|---|---|---|
| Median level in pauses over 250 ms | −39 dBFS | complete silence |
| Speech level | −34 dBFS | −32 dBFS |

The operator judged the result much better by ear. **Limits:** "after" is a development build with
the same fix plus test tools. The feature branch's own build has since received stations on air
(§10.23), but that audio was not measured.

**One weak sync discarded 0.38 s of audio, because the decoder had made too much.** V2 sends
each 40 ms of speech as a pair of 20 ms symbols, one even and one odd. The vendored receiver
(`update_frame_sync_decode()` in `rade_rx_v2.c`) keeps a running score for each parity and decodes a
symbol when its own parity leads. On a weak signal the scores are close, the lead swaps, and both
symbols of a pair can be decoded, each giving a full 40 ms block. More audio then comes out than time
has passed, the queue passes its 250 ms limit, and E6 discards the oldest.

- **In the recording,** blocks came about every 20 ms instead of every 40. Radio packets kept
  arriving normally, at most about 19 ms apart in the second before the first cut. The queue was cut
  twice, by 4,576 and 4,608 samples: 383 ms.
- **The recorded signal, decoded again:** that sync lasted 1.78 s at a median SNR estimate of −8 dB, and
  gave 54 blocks where 44.5 fit, 380 ms too much.
- **Control:** an 83 s sync at +4 dB in the same recording has no doubled block. Several other weak
  syncs have smaller surpluses, 20 to 140 ms.

So this was neither a pacing fault nor a main-thread stall, and playback stayed in real time. The cut
takes the oldest audio, not the wrongly decoded blocks, so some good blocks may have gone too; the
audio in that sync was already poor. We change nothing: the decision is upstream's code. How
FreeDV's own program handles the surplus was not checked.

**A main-thread stall does lose receive audio.** The transport and its queue run on the main thread.
Simulated with the real `FlexWaveformRxPacer`, not measured on a radio:

- Up to 250 ms, no decoded audio is discarded, but part of the stall goes back as silence: 117 ms for
  a 200 ms stall.
- Longer stalls discard most of their length: 220 ms of 300, 420 of 600, 820 of 950.

No loss from this has been seen on the air. The app logs a stall only when two 250 ms heartbeats are
more than 600 ms apart, so a shorter one can lose audio without being logged. Moving the transport and
its queue to their own thread would remove the limit; that is later work, not part of this PR. On
transmit, the same thread caused real silences on the air, now covered by a reserve (§10.32).

### 10.23 First net on air (2026-12-22)

A FreeDV net on 7.1785 MHz: FLEX-8400, a Windows build of the feature branch with the forced-unkey
and Reporter changes (§9), one 51.5 s over. Taken from the app's logs and FreeDV Reporter except
where noted.

| Question | Result |
|---|---|
| Is our callsign decoded? | Yes. 16 stations sent 346 reports carrying it, the first 8.8 s after key-down. The best station's SNR was 10 dB median, 16 dB peak |
| Does the callsign interoperate with freedv-gui 3.0.0? | Yes, both ways, with one station that Reporter listed as `FreeDV 3.0.0` on a connection open since before the net. We decoded its callsign and it decoded ours |
| Does the end of the over work here? | Yes. The tail completed before unkey, and the radio was ready 37 ms after the transmit-off command. No failed sends |
| Is the receive stream sound? | 14 of 10,726 packets (0.1 %) had a gap |
| Is the voice understood? | By the operator's account: net control answered points made in the over. Not logged, no signal report, and that station's software was not recorded |

**Not shown:** whether the far end detected our end-of-over, and a voice contact both ways with a
station known to run freedv-gui 3.0.0.

**One false callsign** passed both the text channel's CRC and the callsign rule during another
station's over, and we reported it four times. freedv-gui uses the same text code and the same rule.

### 10.24 Return to receive after an unkey (2026-12-22 and 23)

**The radio stays in `UNKEY_REQUESTED`, with RF up, for as long as its transmit packets are
answered.** Measured on the FLEX-8400 (4.3.19.42208) at 5 W on 50.200 MHz, from the first
`UNKEY_REQUESTED` to `READY`. The radio repeats its status about 400 ms later, so a script that
restarts on each report reads that much short.

| How transmit ended | Time |
|---|---|
| Unkey from the radio's side, before the fix, ten overs | 278, 82, 2551, 686, 10 228, 678, 1317, 4057, 548, 127 ms, with RF up throughout |
| The same, after the fix (T16), ten overs | 13–53 ms; last RF reading 0.07–0.13 s after the unkey |
| An over with its end-of-over tail | 8–68 ms |
| Forced stops of our own: the TX-indicator stop, the automation bridge's watchdog | 14–41 ms |
| The radio's own time-out (`TIMEOUT` to `READY`) | 1–3 ms |
| ATU tune in `RAD2`, before T14 | 7.86 s |
| ATU tune, and `TUNE`, after T14 | 12 ms each |

The 10.2 s over ended only when our own `xmit 0` stopped the packets.

**With the 80 ms reserve, stops take about 60 ms longer.** After we stop answering, the radio still plays
what it holds (T19). The table above is from before the reserve. On 2026-12-27, on `45519d6ab`, at 1 W, two
3 s overs of each kind:

| How transmit ended | `READY` after `UNKEY_REQUESTED` | Last RF reading |
|---|---|---|
| Unkey from the radio's side | 96 and 88 ms | 181 and 133 ms after the stop |
| Our own stop, from the TX indicator | 79 and 73 ms | 157 and 124 ms after the stop |
| An over with its end-of-over tail | 79 and 83 ms | 344 and 391 ms after the PTT release, tail included |

The power reading refreshes only every 60 to 80 ms, so the RF times can be off by that much. The watchdog
and an interlock were not repeated with the reserve.

The tune rows of the first table, and some of its overs with a tail, were taken on other bands and power levels.

**Limits.** The radio-side unkey was made with `xmit 0` from a second connection. A PTT released at
the radio itself is covered by a unit test only. One 4.5 s case remains unexplained: an over
cancelled as it began, on a development build that was not kept. Keying again while the radio
still reports `UNKEY_REQUESTED` holds it there for as long as it is answered (§10.36), which may be the same
thing, but that case was not looked into again.

### 10.25 First two-way contact with freedv-gui 3.0.0, and first Linux run on air (2026-12-24)

One station running FreeDV GUI 3.0.0, on 14.236 MHz, 17:16 to 17:21 UTC: FLEX-8400, a Linux build of the feature branch
(Debian 13, GCC 16.2) from before V1 was removed. Four overs from us, of 6.4, 38.2, 25.1 and 8.8 s,
alternated with three from the other station. Taken from the app's logs and FreeDV Reporter except
where noted. The other station's software is from our operator: it had left FreeDV Reporter before
its version was looked up, and AetherSDR does not log the versions Reporter sends.

| Question | Result |
|---|---|
| Is voice good both ways? | Yes, by both operators' accounts; not logged. The other operator reported no issues with our over. Ours heard their audio as perfect, with no AGC pops: a listening result for §10.22, not a measurement |
| How strong were we there? | By the other operator's own reading, +15 dB at first, fading to 0, then 10. Both operators put that down to fading. The Reporter figures below do not show the +15 or the 10 |
| Are callsigns decoded both ways? | Yes. The other station decoded ours in two of our four overs: 34 reports, SNR 0 dB median, 4 dB best. We decoded theirs in all three of its overs |
| Who else decoded us? | 19 stations sent 735 reports |
| Does the end of the over work here? | Yes, in all four overs. The tail completed before unkey, and the radio was ready 12–24 ms after the transmit-off command. No failed sends |

**Not shown:** whether the far end detected our end-of-over. FreeDV Reporter gives an indirect hint. A
receiver that detects the end-of-over goes idle at once. One that misses it holds sync for about 1.5 s
more, while its SNR estimate can fall into the noise. After our 25.1 s over, 9 stations stopped
reporting us with a normal SNR and 4 with a collapsing one, the contact station among those 4. Two could
not be judged. The 38.2 s over showed a similar but less clear split. That fits most stations detecting
it, but it is weak evidence: a fade looks the same, stations report only about once a second, there was no
control, and no station's modem state was visible.

### 10.26 Radio check after the V1 deletion (2026-12-24)

A Windows build of the code with V1 deleted, on a FLEX-8400. The deletion changed the shared receive
mixer and the transmit gates, and this is also the first run of the codec thread at the stream threads'
quality-of-service class.

**Receive**, from 6 s recordings of the speaker output:

- USB and CW are continuous, at the correct rate, with no gaps and no new buffer underruns.
- In `RAD2` the codec starts, the filter is 800–2200 Hz, and the output is true silence with no V2
  signal. Decoding a V2 signal was not tested then; it was later (§10.30).

**Transmit**, `RAD2` on 50.200 MHz, 5 W set, peak 3.8–4.1 W:

- **As the only client**, five overs of 3 to 10 s. The end-of-over completed before unkey every time,
  with no failed sends, and the radio was ready 15–42 ms after the transmit-off command.
- **With a second client joining or leaving**, two more overs took 610 and 255 ms. In the first, the
  radio took 600 ms to answer the command while it cleaned up after the client that left. The
  second may be the delay measured in §10.28. This was not planned, and nothing about `RAD2` was checked on the other
  client. The two-client test came later (§10.28).
- **Transmit underruns:** 6 to 8 per over, whether it lasted 3 or 10 s. Located and fixed the same
  day in `00ecd3223`, with a unit test clocked the way the radio clocks us:
  - **Cause.** Most were not holes: they were the silent ticks before the first modem frame was ready.
    One was real, about 120 ms into the over. The codec delivers 960 samples every 40 ms and the
    radio takes 128 every 5.33 ms, which is 7.5 ticks per frame. Sent as soon as it was queued, the
    first frame left no margin: at 117.33 ms the queue would hold exactly one tick's worth. The first
    frame out of the upsampler is 958 samples, not 960, so that tick was 2 samples short. That hole is
    under 0.1 ms. The larger problem was the missing margin: in the test, microphone audio 15 ms late
    cut three or four more ticks short.
  - **Fix.** The first frame waits after it is queued: first six ticks (32 ms), now nine (48 ms), for
    the Linux microphone blocks below. The logged lead-in is longer, because it also counts the time
    to produce that frame. The signal and its tail are 48 ms later. An over released before the wait
    ends sends its tail at once. Lead-in and holes are counted separately, and the log has one line
    per over, with a warning if the over had no microphone audio. A hole here is a tick cut short;
    since `4b9f28d4d` it is a whole 40 ms frame (§10.27).
  - **Microphone blocks on Linux** (PipeWire 1.4.2, six USB inputs, Qt 6.12): 21.33 ms on every input.
    One read came about 24 ms late while the machine was compiling. When another program records from
    the same microphone and asks for more, blocks become 42.67 ms. Neither size divides into 40 ms, so
    both use up part of the wait.
  - **First lateness that leaves a hole**, in 5 s simulated overs, tried in 5 ms steps up to 25 ms:

    | block | 32 ms wait | 48 ms wait (used) | 64 ms wait |
    |---|---|---|---|
    | 10 and 20 ms | none | none | none |
    | 21.33 ms | 15 ms | none | none |
    | 42.67 ms | 0 ms | 10 ms | 25 ms |

    64 ms was not chosen because it delays every over further.
  - **Limits.** The wait covers normal use, not a heavily overloaded machine (see the Linux overs
    below). With 42.67 ms blocks, 10 ms of lateness still leaves a hole. Bluetooth microphones,
    built-in laptop microphones and a real PulseAudio daemon have not been measured. Slow clock drift
    over an over of several minutes is not covered.
  - **On the radio, from Windows** (same radio and firmware, sole client, 50.200 MHz, 5 W set):

    | wait | over | ticks sent | holes | lead-in ticks | send failures | peak forward power |
    |---|---|---|---|---|---|---|
    | 32 ms | 3 s | 606 | 0 | 11 | 0 | 3.89 W |
    | 32 ms | 10 s | 1919 | 0 | 12 | 0 | 3.85 W |
    | 32 ms | 3 s | 607 | 0 | 12 | 0 | 4.02 W |
    | 48 ms | 3 s | 617 | 0 | 15 | 0 | 3.66 W |
    | 48 ms | 10 s | 1929 | 0 | 14 | 0 | 3.89 W |
    | 48 ms | 3 s | 610 | 0 | 15 | 0 | 3.71 W |

    From the codec ending the over to `xmit 0` took about 180 ms with no wait, 205 to 225 ms with
    32 ms, and 234 to 248 ms with 48 ms. With 48 ms the radio was ready 15 to 42 ms after `xmit 0`.
  - **On the radio, from Linux**, with the 48 ms wait (Debian 13, PipeWire 1.4.2, a USB microphone; same
    radio, firmware and settings):

    | over | microphone blocks | machine | ticks sent | holes | lead-in ticks | end of over to `xmit 0` | ready after `xmit 0` | peak forward power |
    |---|---|---|---|---|---|---|---|---|
    | 3 s | 21.33 ms | idle | 611 | 0 | 16 | 236 ms | 12 ms | 3.57 W |
    | 10 s | 21.33 ms | idle | 1923 | 0 | 16 | 246 ms | 12 ms | 3.81 W |
    | 3 s | 21.33 ms | idle | 609 | 0 | 14 | 226 ms | 13 ms | 3.76 W |
    | 10 s | 42.67 ms | idle, second program recording | 1916 | 0 | 9 | 215 ms | 12 ms | 3.73 W |
    | 10 s | 21.33 ms | full parallel build running | 1924 | **3** | 15 | 303 ms | 35 ms | 3.91 W |

    No sends failed. For the first three overs the block size was read just after them, not during. In
    the 42.67 ms over the latest read was 1.4 ms late. During the build, 128 of 656 reads were over
    15 ms late, 22 over 25 ms, and the latest 41.4 ms. Those timings come from a separate program
    reading the same microphone. Late audio fits the three holes but is not proved to be the only
    cause, since the app's own threads were short of CPU too. The last two rows are one over each.
    The three holes were ticks, up to 16 ms in total, sent before the change in §10.27. They may have
    cost a receiver seconds of speech, not 16 ms.
  - **What these overs do not show.** The hole count is the engine's own, and no second receiver decoded
    any of them. A second receiver later found silences that this count misses (§10.32).

### 10.27 Decoding our signal from recordings, and late microphone audio (2026-12-24 to 26)

**The decoding used no radio.** The engine's transmit output was recorded, steady simulated noise was
added, and the result was decoded with two FreeDV receivers: the C one we vendor, and the Python one
(`drowe67/radae` main, `d0ab89580`, model `250725`).

**On-time microphone audio**, eight voices at 30 dB SNR:

- Each over synced once and held. The end-of-over was found in 8 of 8, and the callsign decoded. Two
  overs back to back both decoded.
- FreeDV's feature loss on the Python receiver (lower is better) was 0.128 for FreeDV's own Python
  transmitter, 0.141 for ours, and 0.150 for ours with microphone blocks 25 ms late. The differences
  are within run-to-run variation.
- **Controls:** with the end-of-over removed, it was found in 0 of 8. With a hole every 200 ms, the
  callsign and the end-of-over were lost.

**End-of-over never seen**, C receiver, 240 runs each:

| Transmitter | 0 dB SNR, no callsign | 0 dB SNR, with callsign | 6 dB SNR |
|---|---|---|---|
| ours | 27 | 29 | 0 |
| FreeDV's C | 29 | 28 | 0 |
| FreeDV's Python | 6 | not run | 0 |

Ours matches FreeDV's C transmitter. Why the C and Python transmitters differ was not investigated.

**Late microphone audio.** When the transmit queue ran dry mid-over, the engine used to send silence
one 5.33 ms tick at a time. The receiver finds each 40 ms modem frame by its timing, so a hole of any
other length put every later frame out of step. Since `4b9f28d4d` the engine sends a whole 40 ms frame
of silence (T17). If the over ends during it, the rest still goes out first, so the over ends up to
40 ms later. Extra bad speech against an over with no late audio, mean of six voices at 30 dB SNR:

| Microphone | Before | After |
|---|---|---|
| 70 ms pause | 398 ms | 17 ms |
| 85 ms pause | 3700 ms | 17 ms |
| 45 ms late for a short spell every 3 s | 3365 ms | 12 ms |
| 120 ms pause | 238 ms | 28 ms |
| 400 ms pause | 575 ms | 403 ms |

- The figures are from the C receiver; the Python one is within 20 ms. "Bad speech" is our own
  measure: 10 ms frames whose FreeDV feature loss is over 2.
- At 400 ms, one voice accounts for most of the figure after the change (1860 ms; the other five are
  50 to 250). That was not looked into.
- The callsign decoded in every run after the change. Before it, in 2 of 6 with the 85 ms pause and
  1 of 6 with the late spells.

**Limits.** The noise was steady: no fading, no radio or air path, and nobody listened to the result.
The lateness was added by us; its real counterpart is the over in §10.26 where 3 of 1924 ticks ran dry
during a build. A receiver has since stayed in step across such holes from the radio (§10.34). No hole
from genuinely late audio has been sent since the change.

**A long microphone stall makes the over end late.** Audio held up in a stall stays queued when it
arrives, ahead of the end-of-over. Tried on the FLEX-8400 (4.3.19, 5 W, 50.200 MHz) by holding back real
microphone audio in a scratch build, with the unkey from the app 1.7 to 2.2 s after the stall. **Before `8404f53aa`:**

| Stall | Overs | `READY` after `xmit 0` | Forward power |
|---|---|---|---|
| 800 ms | 3 | 510 to 517 ms | dropped 1.1 s after the unkey, in the one over logged |
| 1300 ms | 1 | 1034 ms | still up 1.55 s after the unkey |

- **Why.** The transport's 500 ms deadline passed and `xmit 0` went out, but the radio stayed keyed in
  `UNKEY_REQUESTED` and went on taking our audio until the queue was empty (T11, §9). So the
  end-of-over was sent, late.
- **Since `8404f53aa`** (2026-12-27, same radio and settings, one client), nothing is answered after the
  deadline:

  | Stall | Overs | `READY` after `xmit 0` | Forward power gone, after the unkey |
  |---|---|---|---|
  | 800 ms | 2 | 35 and 40 ms | about 0.6 to 0.7 s |
  | 1300 ms | 2 | 25 and 34 ms | about 0.6 s |
  | none (3 s and 8 s overs, and 2 short overs right after a stalled one) | 4 | 14 to 53 ms | not noted |

  The old code, run again the same day with a 1300 ms stall, took 1019 ms. In all four stalled overs
  the end-of-over and the speech queued ahead of it were not sent. The overs without a stall had no gaps
  and a full end-of-over.
- **40 ms holes on the air.** The engine filled each stall with them: 19 per over for 800 ms and 32
  for 1300 ms. No sends failed, and each over carried on afterwards.
- **The stalls were artificial.** The latest real microphone read measured was 41 ms late, on Linux
  during a full build (§10.26). No second receiver decoded these overs.
- **Not tested:** the same stall with PTT ended from the radio's side.

### 10.28 Two programs on one radio (2026-12-26 and 27)

FLEX-8400, fw 4.3.19.42208, with a Windows and a Linux computer.

**Before the fix, a second AetherSDR broke `RAD2` for both.** Every copy registered the same name:

- The radio accepted the duplicate `waveform create`. The second copy's `udpport` was applied to the
  first copy's waveform, so the first copy's data went to the second computer.
- The first copy's next six 10 s overs carried 0.01 W apart from the end-of-over, and nothing warned the
  operator. That went on after the second copy had left, until the first reconnected.
- With different names the first copy kept its data, and the second received nothing.
- A slice that the second copy put in `RAD2` was mixed into the first copy's data: 375 packets/s
  instead of 188.
- The radio updates `mode_list` after a create and when a client leaves, but not after a remove.
- It stores 19 characters of a name. A longer one was cut, could not be removed by its full name, and
  stayed registered after its client had left.

**With the fix (§9.7):**

- **In nine 10 s overs at 5 W, our transmit queue never ran dry**, by the engine's own count (§10.32). Windows provided `RAD2`. The Linux
  computer was connected throughout, joined and withdrew (twice), left, or was killed. In one case it ran
  an older build that sat in `RAD2` and left mid-over.
- **Taking over:** Linux had `RAD2` 2.3 s after Windows had left. After the provider was killed instead,
  the waiting copy had it 3.8 s later (one run, receive only, two copies on one Windows computer). A
  killed program closes its connection at once; a lost network does not and was not tested. In an
  earlier test the radio dropped a frozen client after about 15 s. The killed copy, started again,
  waited, and got `RAD2` with receive data once the other had left.
- **Starting together**, two rounds: both withdrew within about 2.5 s, and exactly one then got `RAD2` on
  a retry. Nobody had it for 3.1 s and 5.6 s.
- **An over with no audio requests** was ended 1.06 s after the key command (peak 0.03 W). A second
  connection had moved the requests away by setting our waveform's `udpport`. The next over, with the
  port put back, was normal.

**Any client that connects or disconnects during a `RAD2` over disturbs it**, whether or not it uses `RAD2`. The
radio is slower to return to receive, and forward power dips. In ten further 4 s overs, two for each
case:

| During the over | `xmit 0` to ready | Lowest forward power |
|---|---|---|
| nothing | 22 and 31 ms | 2.6–3.3 W |
| `RAD2` registered | 50 and 47 ms | 2.6–3.3 W |
| `RAD2` removed | 30 and 17 ms | 2.6–3.3 W |
| a client connects, no waveform | 314 and 257 ms | 1.4–2.1 W |
| a client disconnects, no waveform | 291 and 240 ms | 1.4–2.1 W |

The nine overs agree: 241 to 272 ms in the five where a client joined, left or was killed, and 35 to
43 ms in the other four. This may explain the 255 ms in §10.26, but not the 610 ms.

**What this does not show.** A short pause in the signal is likely when a client connects or leaves,
but the signal was not recorded and no second receiver decoded it. Whether other modes are disturbed in
the same way was not tested.

### 10.29 DAX and TCI on a `RAD2` slice (2026-12-27)

FLEX-8400, fw 4.3.19.42208. Receive was measured on the code of `6833d4b5b`.

**The radio's DAX stream carries what the waveform returns, not the band.** Measured with a test client
that returned 1000 and 1700 Hz tones, with the speaker stream as the control. When nothing is returned,
the stream is digital silence at the normal packet rate.

**Slice mute and volume do not change it.** They change only the speaker audio.

**In AetherSDR**, a TCI client gets silence in `RAD2` while nothing is decoded, and band noise in
`DIGU`. TCI reports `digu`. On this build a client that set `digu` moved the slice out of `RAD2`; it no longer
does (§10.4).

**What this does not show.** Decoded speech has not been heard over TCI, because no station could be
decoded during the test. AetherSDR's DAX devices on macOS and Linux use the same radio stream but were
not tested themselves.

**Transmit from a TCI client** (50.200 MHz, 5 W set, normal peak 3.7 W):

| Request | Before `5a54e9af6` | After |
|---|---|---|
| plain `trx` | microphone sent, end-of-over sent | unchanged |
| `trx` naming `tci`, with audio | keyed with no speech (peak 0.44 W) and no end-of-over | refused, not keyed, 0.00 W |
| `trx` naming `tci`, no audio sent | microphone sent, no end-of-over | refused, not keyed, 0.00 W |
| `trx` naming `dax` | not measured | refused, not keyed, 0.00 W |

A `tci` or `dax` request during the operator's over, or during the client's own plain over, left that over
without gaps and with its end-of-over. A normal key afterwards was normal. A client's own audio in
`DIGU` still transmitted. What a key asks for is fixed when it goes down, so a repeat naming `tci` cannot turn
a plain over into one with the client's audio. The `DIGU` run was on the build just before the reply for a receiver already on the
air was added.

### 10.30 Receiving on air after the V1 deletion (2026-12-27)

About 37 minutes on 14.236 MHz, FLEX-8400, receive only, with the operator listening. The app was built
from `5a54e9af6`.

- **Callsigns decoded from four stations**, 153 decodes in all, from the log.
- **Sync held through long overs**: the two longest were 86 s and 83 s.
- **By the operator's ear and eye**, speech, text and the end of each over were normal. The app does not
  log a received end-of-over. In the log, sync ended 21 of 54 times while the signal was still at 5 dB or
  more, which fits an end-of-over but does not prove it.

**Not explained:**

- A few stations had digital noise between syllables. The operator thinks it came from the sending end.
  No audio was recorded, so this was not checked.
- One station's callsign was reported by ten other listeners and never decoded here. Lost packets could do
  that, because each one costs the sync and restarts the callsign (§10.36). Nothing shows that it happened.

**Main-thread stalls** (§10.22). After startup the app logged three: 694 ms at 12:35:57, 956 ms at 12:40:08
and 607 ms at 12:40:44. No `RAD2` signal was in sync at any of them, so they cost no speech. None was
logged from the next sync, at 12:41:13, to the end of the session, when nearly all the overs were
received. From the Windows event logs, the second was most likely the screen switching off, and the third
probably the PC waking from standby. The first is not explained.

Decoded speech over TCI or DAX was not part of this session (§10.29).

### 10.31 TCI clients, and transmitting beside `RAD2` (2026-12-27)

Head `80aa3a4e7`, FLEX-8400 on 4.3.19, 50.200 MHz, 5 W set, highest reading 5.42 W. WSJT-X 3.0.0, MSHV
2.76.2 and NF0T-Logger. The digital programs ran in `DIGU`, not `RAD2`. JTDX was not tested; MSHV took its
place (§13 item 18).

| Test | Result |
|---|---|
| `RAD2` over rigctld, Kenwood CAT, Flex CAT and TCI, the filter presets and a radio memory; no transmit | 13 of 13 checks pass. All six presets keep 1000–1940 Hz inside the filter, and a radio memory saved in `RAD2` recalls correctly |
| WSJT-X alone, then MSHV alone | both connect, receive audio, follow the app's frequency and transmit. WSJT-X also sets the app's frequency |
| WSJT-X on TCI receiver 0 and MSHV on receiver 1, with the logger connected, keyed in turn, 4 rounds | the right receiver transmitted every time, and AetherSDR sent no unrequested split or second-VFO message |
| The same without the logger, 3 rounds, with the raw TCI log saved | the right receiver transmitted all six times. No `split_enable` and no second-VFO message from the first key to the kill |
| Program killed while transmitting | `READY` 105 ms after WSJT-X was killed and 42 ms after MSHV; 50 ms after MSHV in the repeat. The remaining clients stayed connected |
| USB overs on slice B while slice A receives in `RAD2` (T12) | two 3 s overs; `READY` 4 ms after `xmit 0` in both. `RAD2` kept its frequency, mode and filter, and no false no-data message appeared (§9.6) |
| Voice keyer, local recording, on a USB slice beside `RAD2` | a full play ended by itself, `READY` 16 ms after `xmit 0`. A play stopped partway: about 120 ms |

**A split message after a disconnect, on purpose.** 0.45 s after MSHV, on TCI receiver 1, was killed,
AetherSDR sent `split_enable:0,true` and `vfo:0,1`. #8213 was about the same pair, sent while another
receiver transmitted; this branch includes its fix (#8214). By reading the code, this case is intended:
receiver 0 reports split when it shares a panadapter with the transmit slice and no client claims that
slice, as `docs/user/docs/tci-server.md` says. Both slices were on one panadapter, MSHV's disconnect ended
its claim, and `TciServer` checks again 450 ms after a disconnect. This PR does not change that code, and
the case was not repeated on plain `main`.

**WSJT-X handles it.** In the first run only the logger and a test listener were still connected. In the
repeat, WSJT-X was on receiver 0 with its split mode at None. AetherSDR sent the pair again, 0.45 s after
the disconnect. WSJT-X answered `split_enable:0,false` within about 1 ms, stayed connected and showed no
error. It then followed the app's frequency to 50.205 MHz and back, and transmitted twice more on
receiver 0.

**The voice keyer is not available in `RAD2`.** It plays only when the transmit slice is in an analog voice
mode (`isVoiceTransmitMode()`), so it is grayed out. By reading the code, allowing the mode would not be
enough: the keyer sends its audio over DAX TX, which `RAD2` does not use. Playing recordings over `RAD2`
would be a later feature.

**Limits:**

- In the first run, MSHV transmitted only about 0.2 W, from its own audio level. Setting the app's frequency from MSHV, and
  the frequency or mode from the logger, were not tried. The logger cannot transmit.
- The USB overs were in a quiet room (0.03 W peak), so they test the switching, not speech. No `RAD2`
  station was on the air. Decoding straight after such an over was tested later (§10.32).
- Changing `digu_offset` was not tried.
- The message after a disconnect was tried on a digital program once: WSJT-X, split mode None. Its Rig and
  Fake It modes, and MSHV or JTDX as the program left connected, were not tried.
- The raw TCI log of the first run was overwritten, so its split-message results rest on notes. The
  3-round repeat has its raw log.

### 10.32 Both ways with freedv-gui 3.0.0 on the bench (2026-12-27)

FLEX-8400 on 50.200 MHz, the code of `80aa3a4e7`. The other station was a Xiegu X6100 driven by freedv-gui
3.0.0. The transmitter was on a dummy load and heard by leakage, so there was no fading and no real path.

**We transmit** (1 W set), freedv-gui receives:

| End of the over | Overs | Result |
|---|---|---|
| Normal | 4 | the end-of-over was detected in all 4; sync dropped within about 0.2 s of the unkey |
| Forced stop, which sends no end-of-over (control) | 3 | sync held for about 2 s in all 3 |

FreeDV's reference decoder gave the same result for all 7.

**Fault found: short silences in our transmitted signal.** All 7 overs had 1 to 4 of them, each 1
to 6 whole ticks of 5.33 ms (5 to 32 ms), mostly in the first 3 s. They add up to 32 to 48 ms in each of
the six 7.5 s overs, and about 11 ms in the 4 s one, about the same for normal ends and forced stops. They
shift the modem timing (T17). freedv-gui and the reference decoder both lost sync briefly in the same 6
overs; both used the X6100's audio, so that is one receive path, not two. The radio's own two-tone test
over the same path had none in 3 runs. Our log says "without a gap": the engine did not run dry, and its
count (§10.26, §10.28) cannot see this fault.

**Cause, measured:** the app answers the radio's packets from its main thread. When that thread was busy,
for up to 30 ms, our answers fell 10 to 49 ms behind the radio's clock, which itself held to about 6 ms.
The radio plays silence in place of a packet that has not arrived.

**Fix:** 15 packets of silence, 80 ms, go out ahead of the first answer of each over (T19). Compared in 21
overs of 7.5 s over the same path, 1 W set, with the reserve switched on and off between overs of one
build:

| | No reserve | Reserve |
|---|---|---|
| Overs | 10 | 11 (4 at 53 ms, 7 at 80 ms) |
| Timing jump or sync loss in mid-over, reference decoder | 8 | 0 |
| Sync light dropped in mid-over, freedv-gui | 6 | 0 |
| `READY` after `xmit 0` | 19 to 40 ms | 74 to 94 ms at 80 ms |
| Mean SNR with good reception | 12.0 and 13.2 dB | 17.2 to 17.5 dB |

**Limits of that comparison:**

- 16 of the 21 overs were received 13 to 18 dB weaker than in the first run, because the X6100's preamp was
  off. The end-of-over was found in only 1 of those 16, equally rarely with and without the reserve. With
  the preamp on it was found in 5 of 5: 3 with 80 ms and 2 without.
- **Those 15 misses are not fully explained.** The mean SNR per over was 2.5 to 8.5 dB, and in steady
  simulated noise at 6 dB the end-of-over was missed in 0 of 240 (§10.27). In 6 of the overs that missed
  it, the decoder's smoothed measure was traced: it peaked where the signal ended, at 0.66 to 0.74, just under
  its threshold of 0.75. So in those the end-of-over was sent and narrowly missed. The other 9
  were not traced. The X6100's audio with its preamp off is not steady noise. Why it does worse at the
  same SNR was not looked into.
- The switch and the timing log were then removed. The final code (`45519d6ab`) has been on the air for six
  3 s overs (§10.24), without a second receiver.
- The two-tone test was not repeated. The overs without the reserve are the control.
- An answer more than 80 ms late would still leave a silence. That is reasoning, not a test: the latest
  one seen was 49 ms behind. Until `717110c1b` it would also have delayed the rest of the over (T20).

**freedv-gui transmits** (0.5 W set), we receive in `RAD2`:

- **Ends released by the operator:** 11 of 11 detected. In 3 of them we had transmitted during the over
  (below); there the only evidence is that sync dropped while the SNR was good. The reference decoder
  found the end-of-over in all 5 overs with a raw recording.
- **Two more overs were cut off at about 10 s** on the transmitting side, cause unknown. We held sync for
  about 2 s after both. That fits an end-of-over that was never sent, but there is no recording to show it.
- **Sync** was not lost in mid-over, apart from the three overs we transmitted during.
- **Callsign:** decoded in all 9 uninterrupted overs longer than 6 s, and not in one of 1.4 s. It did not
  decode in the three overs we transmitted during, where each uninterrupted stretch was about 3 to 5 s.
- **Receiving again after transmitting on another slice** (T12): a USB slice was keyed for 2 s in mid-over,
  with almost no RF. In 3 of 3, decoded audio was back within about 0.1 s of the unkey.
- **Decoded speech came out over TCI** (§10.29). Nobody has judged how it sounds.

**A false sync after the end of an over, from the sending side.** After 3 of the 11 detected ends, AetherSDR
synced again about 0.3 to 0.5 s later, for about 1.6 s. In the two cases with recorded audio, it played
sound at speech level. The five raw recordings show why:

- **The sending station repeats a piece of the over.** After all 5 ends, the signal drops by about 14 dB, 50 to
  70 ms after the detected end. Then a second signal climbs back to about the over's level within about
  250 ms, and stops. It is the same 40 ms of the over again and again: it matches the over at 0.97 to 0.99,
  always at about 0.216 s before the detected end.
- **It can pass the receiver's signal test**, because it is a piece of real RADE signal. The receiver's average
  peaks at 0.33 to 0.43, and it syncs when that stays above 0.38 for 5 symbols, so it syncs only sometimes:
  in 2 of 160 runs of the reference decoder, both on one recording at a tenth of its level.
- **Once synced, the receiver holds for 75 symbols, 1.5 s, without a signal.** That fits the 1.6 s heard.
- **Control:** in 5 recordings of AetherSDR's own overs with a detected end there is no such tail. The average
  peaks at 0.18 to 0.22 and nothing syncs again.

**Not shown:** what repeats the piece (freedv-gui 3.0.0, Windows audio or the X6100's USB audio), and whether
other stations do it. There is no raw recording of the 3 live cases, so the link to them is inferred from
the same setup, timing and duration.

**Decided: no code change in this PR; it is a known effect.** A guard would have to ignore new signals for
about 0.5 s after each over, which could clip the start of a quick reply.

### 10.33 The 750 ms unkey deadline on a radio (2026-12-27)

FLEX-8400 on 4.3.19, 1 W on 50.200 MHz, Windows build of `94b8c4e8d`, one client. The app was not modified: a
script suspended only the codec thread (`RADEV2Engine`) just before the PTT release, and resumed it after
the time shown. Eight overs: the seven in the table, and one keyed while the codec was still frozen. Times
are ms after the PTT release.

| Over | Thread frozen | `UNKEY_REQUESTED` | `READY` | Last power reading above 10% of peak |
|---|---|---|---|---|
| Control | 0 | 253 | 324 | 412 |
| Control | 0 | 240 | 322 | 384 |
| Control, the last over | 0 | 242 | 321 | 357 |
| Below the deadline | 402 | 411 | 656 | 711 |
| Above it | 1502 | 754 | 762 | 815 |
| Above it | 1510 | 757 | 768 | 814 |
| Above it, then keyed again | 2314 | 746 | 758 | 834 |

- **The deadline ended the over in all three overs frozen past 750 ms**, and the app logged its warning in
  those three only. The radio was ready 8 to 12 ms after the unkey command.
- **Those three sent no end-of-over.** The codec made it only after it woke, when transmit was already off.
- **Keyed again while the codec was still frozen**, 1127 ms after the release: the codec woke about 1.2 s into
  the new over and reported the old tail, and that did not end the new over. It was still transmitting
  3.0 s after its key-on, and ended normally with its own tail (`UNKEY_REQUESTED` 259 ms and `READY` 586 ms
  after its release).
- **Fault found there: the old over's audio went into the new one.** From the code and the app's log, not measured
  off the air: on waking, the codec handed over the last speech and the end-of-over of the old over, and
  the transport accepted them, because it was already sending the new one. A receiver can take that
  end-of-over as the new over ending. Fixed in `a82fbb9f8` (§9). The stalled-codec case in
  `rade_v2_controller_test` fails without the fix and passes with it.
- **Frozen for 402 ms**, the codec caught up at once and reported its tail queued and complete within about 1 ms.
  The radio took 245 ms from `UNKEY_REQUESTED` to `READY`, against 71 to 82 ms in the controls. That fits it
  playing out what it held: its reserve was gone, and the whole tail arrived at once.

**Again with the fix, 2026-12-29**, on the build of `057f35678`, same radio, power and frequency. Twice, the codec
thread was frozen for 2.3 s at the end of an over, and PTT was keyed again about 1.15 s after the release:

- The deadline ended the first over both times, with `READY` 796 and 764 ms after the release.
- The old over's late tail did not end the second over. It was keyed until its own release, about 3 s in, and
  finished with its own end-of-over.
- **The radio was slow to leave those two second overs:** `READY` came 0.37 and 1.07 s after our `xmit 0`,
  against 0.09 s in a control. Audio that queued up during the freeze would explain the 1.07 s: the codec
  was still frozen for about the first 1.15 s of the over, and answered the requests from that time on top. It
  does not explain why the other took only 0.37 s. Such a queue is dropped since `717110c1b` (T20, §10.36).
- **Not checked:** whether any of the first over's audio was in the second one's signal. Nothing received or
  recorded it. That the audio is dropped rests on the controller test.
- Two ordinary overs had `READY` 315 and 317 ms after the release.

**Limits.** The freeze is artificial. In the first test, the 402 ms and keyed-again cases are one over each. No second receiver
listened, so nobody checked whether the end-of-over was intact after the 402 ms freeze, or what the
keyed-again over sent before and just after the codec woke. The power reading refreshes only every 60 to
80 ms.

### 10.34 A receiver stays in step across 40 ms holes (2026-12-29)

FLEX-8400 on 4.3.19, 1 W on 50.200 MHz, Windows build with the same source as `294f098e7`. An X6100 with
freedv-gui 3.0.0 received, by leakage. The app was not modified: a script suspended the `AudioEngine` thread for
0.1 or 0.2 s, 3.5 s into the over, so the microphone audio came late. Eight overs of 8.5 s: five with holes and
three controls. FreeDV's reference decoder ran on the recordings.

| Thread suspended | Holes, by the engine's count | Silence in the recording | Sync lost at the hole | End-of-over | Callsign |
|---|---|---|---|---|---|
| 0.1 s | 1 | 38.4 ms | no | detected | not decoded |
| 0.2 s | 4 | 158.7 ms | no | detected | not decoded |
| 0.1 s | 2 | 78.2 ms | no | detected | not decoded |
| 0.2 s | 4 | 158.9 ms | no | detected | not decoded |
| 0.1 s | 1 | 38.8 ms | no | detected | not decoded |

- **The receiver stayed in step in all five.** The recordings show no jump in the modem's timing, and
  freedv-gui's own sync indicator stayed on through every hole.
- **The timing check can see a wrong length.** On three clean recordings with a silence inserted, it found a
  jump in 0 of 6 for whole 40 ms frames, and in 6 of 6 for 16 and 85 ms. Loss of sync alone showed only 5 of
  those 6.
- **The callsign is not settled here.** It decoded in 3 of 3 controls and in none of the five overs with a hole.
  The hole came about 5 s before the end, and a first decode takes about 5 s, so these overs are too short
  to show whether it recovers. In the recordings of §10.27 it decoded in every run with whole-frame holes.
- **One control lost its last 0.6 s and its end-of-over**, with no hole by the engine's count. The log shows
  132 refused packet sends over 0.5 s, while packets from the radio kept arriving. The computer was on Wi-Fi. A
  network stall is likely, not proven.

**Limits.** The stall is artificial. There was one receive path, without fading, and nobody judged the sound.

### 10.35 Reports from other operators' radios (2026-12-28 and 29)

From the comments on PR #8146. We have not seen their logs.

- **FLEX-6300 (4.3.19) and FLEX-6700 (4.3.16)**, Windows build of `294f098e7`, 3 to 4 W into a dummy load, each
  radio hearing the other by leakage. Both registered `RAD2`, received its data and transmitted: 8 overs of
  4 to 22 s and 10 of 2 to 95 s, without gaps by the engine's count. Each decoded the other's speech and
  callsign. Back to receive took 74 to 100 ms and 72 to 85 ms. The FLEX-6300 also decoded a station off the air.
- **Two radios about 37 Hz apart did not sync**, with a strong signal and no hint why. That is outside the
  receiver's ±31.25 Hz. After both were calibrated against WWV, they synced on the same dial frequency. The
  user guide now says what to do.
- **FLEX-8600 (4.3.19), PTT released at the radio (T16):** a hardware PTT (`source=RCA`). In seven overs,
  `UNKEY_REQUESTED` to `READY` took 56 to 95 ms, from the radio's status; RF was not measured. The build was
  the operator's own, with this branch at `308bb915e` merged in, before the 80 ms reserve (T19), and it
  sends the radio's own microphone instead of the PC's (§16 Q16). The operator also had two two-way contacts on 20 m.

### 10.36 Faults found by going through the whole PR (2026-12-29)

Every event was walked against every state on `b4511f57b`, by two reviews that worked apart. `717110c1b` fixes
what follows. The figures come from the code itself, driven by test programs on Windows, before the fixes.
The radio check of the fixes is at the end.

**One lost receive packet costs the sync.** The receiver ran on a signal at 8 dB SNR, with one packet taken out
at six different places:

| | Sync | SNR reading |
|---|---|---|
| Packet missing | lost in 6 of 6, about 0.7 s later, for 0.10 s | down to about −4 dB for 0.7 s |
| Packet replaced with 128 samples of silence | kept in 6 of 6 | never below 9 dB |

Losing sync also starts the callsign again, which takes about 4.5 s. Nobody listened to the speech.

**The socket's default buffer** held 63 packets of this size on Windows, 336 ms, measured with a plain socket
outside the app. The app has logged main-thread stalls of 0.6 to 0.96 s (§10.30).

**The end of an over, when the codec's queue has grown.** Time from the unkey until the last of a 5 s over had
been handed out. The transport cuts it at 500 ms:

| Microphone audio late by | Time | | Radio requests lost | Time |
|---|---|---|---|---|
| 0 | 208 ms | | 0 | 208 ms |
| 100 ms | 251 ms | | 10 | 256 ms |
| 200 ms | 368 ms | | 30 | 363 ms |
| 300 ms | 448 ms | | 50 | 469 ms |
| 400 ms | **571 ms** | | 60 | **523 ms** |
| 1000 ms | **1168 ms** | | 100 | **736 ms** |

**Stalls.** With the codec held up for 200 requests, it answered all 200 afterwards, about 1.07 s of audio on
top of what the radio had already filled with silence. With the main thread held up for 200 ms during a tail,
the codec was asked for 76 packets where 39 were due.

**Keyed with no over.** With transmit moved to the `RAD2` slice, or `RAD2` selected, during an over, the
transmitter was still keyed 2.5 s later, no over had started, and nothing in the app would have ended it.
`717110c1b` started an over there, which the radio check below showed to be no use.

**Old receive audio.** After leaving `RAD2` and coming back, 213 ms from before was played.

**The fixes on a radio, 2026-12-29.** FLEX-8400, 50.200 MHz, 5 W set and about 3 W measured, 11 transmissions, on
`717110c1b`. No receiver checked any of them, so they show what the radio did, not whether a station could
decode it.

| Check | Result |
|---|---|
| Ordinary overs, 2 | no gaps |
| App frozen for 403 ms and for 901 ms in one over | 217 packets, 1.16 s, dropped as late. `UNKEY_REQUESTED` 0.23 s after the release, as on an ordinary over, so no delay had built up. No receive packets missing |
| TX Playback in `RAD2` | refused, never keyed |
| PTT again 21 and 40 ms after `UNKEY_REQUESTED` | **fault, 2 of 2:** the radio stayed in `UNKEY_REQUESTED` at about 2.9 W, until our own check unkeyed it about 1.4 s later. `READY` came 83 to 85 ms after that |
| PTT again 80 ms after it, just after `READY` | an ordinary over, 1 of 1 |
| `RAD2` selected while transmitting in USB | **fault, 1 try:** the radio asked for audio and we sent 536 packets without a gap, at 0.01 to 0.02 W |

- **Keying again too soon.** This fits T16: we answered the radio, and that kept it where it was. The over was
  probably on the air with its audio, and our check cut it off. The app's log said that the radio had asked for
  no audio, but in this state the check counts a miss even when it has. The requests in that time were not
  counted.
- **Both faults are fixed in `9929f86b6`, by not getting there:** T25 holds the key, and T23 stops the
  transmission.

**The two later fixes on a radio, 2026-12-30.** The same radio, frequency and power setting, 8 transmissions in one
run, on `9929f86b6`. Times come from a second connection that watched the radio's transmit state. Again, no
receiver checked any of them.

| Check | Result |
|---|---|
| PTT again 11 and 40 ms after `UNKEY_REQUESTED` (T25) | held, 2 of 2. `READY` came 66 and 87 ms after `UNKEY_REQUESTED`, and the radio transmitted again about 45 ms later. The second overs sent 454 and 461 packets without a gap, at 1.0 to 2.9 W, and ended normally |
| `RAD2` selected while transmitting in USB (T23), 1 try | we stopped it and showed the message. `UNKEY_REQUESTED` came about 35 ms after the change. The first PTT after that was refused, see below. The next gave an ordinary over, 2.70 W |
| TX slice moved from a USB slice to a `RAD2` slice while transmitting, 1 try | **the radio ended the transmission itself**, 42 ms after the command. We sent no stop and showed no message. The next `RAD2` over was ordinary, 2.82 W |

- **T23 is not shown to work when the TX slice moves.** The radio got there first, so our stop had nothing to do. The
  unit test covers it.
- **The refused PTT** was logged as "preceding terminal writer still entered". Plain `main` does the
  same to the first PTT after a click on the TX indicator stops an over (seen in USB, 2026-12-23). It is not
  changed here.
- **Not tried:** leaving `RAD2` with live microphone audio on these builds, and other radios or firmware.

## 11. Fidelity and licensing

**Fidelity.** The waveform transport is 24 kHz complex float32, the same as V1's internal audio
(§8). The return path is flat to at least 8 kHz and is not shaped by the registered RX filter
(§10.7). Decoded speech therefore reaches the operator at full bandwidth through the slice's own
audio.

**Licensing.** AetherSDR is GPLv3. Every vendored tree this work adds is BSD, which is compatible.

| Tree | Upstream | Pin | Licence | Local changes |
|---|---|---|---|---|
| `third_party/radae_v2` | `freedv/rade_c` | `v2.0.0` = `9d7a950d` | BSD-2-Clause | Win32 `RADE_EXPORT` gate in `rade_api.h` and `rade_speech.h`, so that a static link works on Windows |
| `third_party/radae_v2_text` | `freedv/freedv-backend` | `v2.0.0` = `43761e38` | BSD-2-Clause | none in the ten vendored files; a ~50-line `util/logging/ulog.h` shim sits beside them |
| `third_party/opus-rade` | Opus release tarball, shared with SmartLink audio | `1.6.1` | BSD-3-Clause | none in the archive; `PatchOpusForV2.cmake` raises `MAX_CONV_INPUTS_ALL` to 2048 at build time |

- **`radae_v2`'s export gate.** `rade.map` is an ELF version script and does nothing for Windows
  `dllimport` or a static link, so the `_WIN32` gate is still needed, now in two headers.
- **`radae_v2_text` mirrors upstream's directory layout**, so `rade_text.cpp`'s
  `#include "../util/logging/ulog.h"` finds the shim with no edit to vendored source. The shim maps
  upstream's two logging macros onto the `aether.radev2.text` Qt category instead of vendoring a
  logging framework for eight call sites.
- **The ten files taken from freedv-backend are byte-identical to `v2.0.0`** (compared by git blob
  hash). All are BSD-2-Clause: `util/freedv_sanitizers.h`, which carried a GPL notice at the previous
  pin, was relicensed upstream.
- **Opus.** AetherSDR vendors the unmodified Opus 1.6.1 release, checks its SHA-256 at build time
  and downloads nothing. It is the release `rade_c` v2.0.0 is built with. The codec needs only the
  buffer-size change above, and the patch script stops the build unless it finds exactly one
  definition. It replaced an older Opus snapshot for upkeep, not for audio: the networks we compile
  are the same in both, and seven off-air recordings and one receive capture decode to
  byte-identical features and speech. SmartLink's Opus packets are also byte-identical over 20 s of
  audio. That comparison ran on Windows/MSVC only. Linux builds with 1.6.1 and passes the V2
  tests. macOS builds with it, but no `RAD2` test has run there (§17).
- **The Flex provider** is written from the public `waveform-sdk` (LGPL-3.0, read and not linked),
  FlexRadio's published waveform glue, read for the protocol (§4), and observed wire behaviour. No
  code from `smartsdr-dsp` or from any binary is used (Principle IV). Each tree's `AETHER_VENDORING.md`
  records provenance, and `THIRD_PARTY_LICENSES` covers the codec, the KISS FFT inside it and the text
  channel.

**V1 and V2 cannot be linked together.** Both trees define `rade_open`, `rade_tx`, `rade_rx` and
the `rade_text_*` callsign functions, so linking both was a duplicate-symbol error. Deleting V1
(§14) ended that. `ENABLE_RADE_V2` is now the only option that decides whether RADE is built, and
`-DENABLE_RADE_V2=OFF` means a build with no RADE. `ENABLE_RADE`, `RADE_WAV_TAP` and `RADE_TAP_DIR` no
longer exist; configure says so once to a build directory that still has them, then drops them.
A build that passes `-DENABLE_RADE=OFF` with V2 on gets a configure warning, because it is about to build RADE.

**CPU dispatch.** Every V2 `rade_c` source does `#include "config.h"` unconditionally. Early
in development that include found Mosquitto's `config.h`, so the V2 sources compiled without Opus's
dispatch settings and ran the scalar code for the encoder, the decoder and feature extraction.
The build now puts Opus's own build directory and x86 dispatch settings on those sources only,
leaving the vendored files untouched. Verified on MSVC and GCC 16 against the previous commit:
`opus_select_arch` is now an external reference to libopus's dispatcher, and a build with
`ENABLE_MQTT=OFF` succeeds where it used to fail on the missing `config.h`. A configure-time
check compares the settings we pass with Opus's cache and reports what it compared. ARM builds
get no dispatch settings and use the scalar path, unmeasured. A two-architecture macOS build with
V2 stops at configure with an explanation, because one compile cannot use two `config.h` files.

## 12. Other backends

The seam is the extension point. A backend becomes a waveform host by:

1. declaring `RadioCapabilities::waveformHost`;
2. implementing `requestWaveformSession` and `submitWaveformAudio`;
3. emitting `waveformSessionEvent`, `waveformRxBlock` and `waveformTxClock`.

Nothing in the codec or the controller changes. `RadeV2Controller` builds its `WaveformSpec` from
the `RAD2` descriptor, and the spec describes the mode in radio terms (radio mode, underlying
mode, RX filter, transmit or not), not in RADE terms.

No other backend can do this today. Hosting a voice waveform needs a per-slice passband in and
audio out, plus a transmit clock. Flex provides that through the Waveform API. Host-DSP backends
have their own receive audio path (`sliceAudioFrameReady`), but none of them yet transmits voice.
So no speculative multi-backend framework is built: the seam stays typed and RADE-free, and a
second host is added when a backend has the hardware path.

This is also why §7.2 matters. A second host is a new implementation of two calls, not an edit to
a radio driver that already knows about RADE.

## 13. Testing

**Automated tests.** Each guards a named constraint and was checked by mutation where marked.

| Test | Guards |
|---|---|
| `flex_waveform_stream_test` | X2 and E2, which are opposites: inbound negates Q; outbound is stereo audio, not I/Q. E3 (per-stream count), E4 (header), malformed and short datagrams. Opens no socket |
| `flex_waveform_transport_test` | Opens no socket: packets go in through `FlexWaveformStream::ingest()` and out to a sink. E1 (only inbound ids wired); T1–T3 (the radio's clock drives ticks; the tail is emitted after inbound stops); the 500 ms deadline, also while the radio keeps ticking, and nothing answered or sent after it (T11); the 80 ms reserve, only after the radio asks, and not added again by a quick re-key (T19); a stall costs only what the radio filled with silence (T20), and in the tail nothing is asked for twice (T3); failed sends; a lost receive packet becomes silence (X9); cancel; a TX clock from another host is ignored; one packet out per packet in, with bursts kept whole (E6), and the silence gate leaves speech alone (E5) |
| `flex_waveform_session_test` | The wire sequence through `FlexBackend`'s seam, where the backend binds its own UDP port; the refusals that keep a malformed spec off the wire; a refused registration, and a retry after it; a mode another client provides is left to it, tried again, and taken over when that client leaves (R11); the count of offers read from before the create reply; the first provider stays; the waveform is closed before a disconnect is reported; a backend destroyed with a session open |
| `rade_v2_engine_test` | The codec core: transmit audio paced by the radio's clock; a tail that carries the end-of-over and the resampler's memory (T9) and is reported only once it has gone out; a second over, and a cancelled one; the signal the radio sends decodes to speech, above 10 dB SNR, so a conjugated input fails (X2); overs with no holes when microphone audio is up to 25 ms late in blocks of 5 to 40 ms, and up to 5 ms late in 42.7 ms blocks (§10.26). When a pause of 80 to 130 ms does leave holes, they are whole 40 ms frames and the rest of the over is unchanged, sample for sample (T17). After 2 s of speech at once, what is left with the end-of-over is under 450 ms (T21) |
| `rade_v2_seam_test` | Opens no socket. It has no `RadeV2Controller`: the test connects the engine to the transport the way `RadeV2Controller::activate()` does. Microphone audio crosses the thread boundary to the wire; the tail is emitted before the transmitter is released; the unkey is not announced while the tail is queued |
| `rade_v2_controller_test` | T11 and T12 on a real `RadioModel`: the unkey waits for the tail; a stalled codec still unkeys, also when `RAD2` is left; another TX slice is left alone; transmit moving away, or leaving `RAD2`, releases a held unkey; entering `RAD2` does not take transmit; when `RAD2` takes the microphone and gives it back; `RAD2` registers while D-STAR runs. T13: seven forced-unkey paths (interlock, inhibit, disconnect, time-out, stop, emergency stop, producer abort), each mid-over and with the unkey already held, and keying again straight after an interlock. T14, T15 and T16. S2, and a slice already in `RAD2` when registration completes. A new name for every registration (R10), leaving `RAD2` when another program provides it (R11), and an over the radio asks no audio for (T18). Late reports from a short over, and a slow amplifier, do not end the next one (T16); PTT pressed while the radio unkeys waits, and what ends the wait (T25); transmit already on is stopped (T23); a recording or WSPR is refused, or stopped if it is moved onto `RAD2` (T22); the band edge (T24); a codec that never stops (§9) |
| `rade_v2_mode_identity_test` | G1 and G2, that `RAD2` is offered in a build without D-STAR's helper, and G5: a slice cannot claim `RAD2` until the mode is running |
| `mode_filter_presets_test` | `RAD2` widths and their limits (§10.3 item 7) |
| `cat_freedv_mode_tokens_test`, `memory_field_values_test`, `slice_model_letter_test` | `RAD2` in the CAT, TCI and memory mode tables (§10.4) |
| `tci_server_review_test` | A TCI key naming the client's own audio is refused on a `RAD2` slice, in eight cases (§10.4). It fails with the refusal switched off. A repeated key naming `tci` leaves the client's own plain over running |
| `tx_operation_integration_test`, `voice_keyer_tx_route_test` | The TCI and voice keyer unkeys that must not wait (§9) |
| `rade_phase_renorm_test` | Neither the band-pass filter nor the V2 receiver lets its phase drift in amplitude (§14) |

**Removed on 2026-12-29** (`ce3c46703`). `AGENTS.md` now asks for a new test only where the fault would stop
an operator from using AetherSDR normally (#8229). Six of this feature's test files and 42 cases in the
others went. The full Linux suite ran with them in at `d6d3356ae`, and none of them was among its three
failures (§17). These no longer have an automated test:

- that `RAD2` is not offered over SmartLink (§6 decision 11);
- what FreeDV Reporter is sent, and when (§9.3);
- the callsign from end to end, D1, D2, and the text reset (§9.2);
- that the imaginary part of received I/Q is not dropped inside the engine (§7.1b);
- the messages for no data, a refused registration and `RAD2` in use elsewhere (§9.6, §9.7);
- two programs that both withdrew (R11);
- R1, R3 for a slice created in `RAD2`, R7, and the 19-character limit in R10;
- a second slice already in `RAD2` when registration completes;
- the default filter of a `RAD2` memory;
- the bench WAV taps, and that no backend refers to RADE (§7.2).

Also not covered, before or since: T10 as the controller uses it (a newer over keyed while an older tail drains; `PttRelease` itself is covered by the transmit tests), and S1.

`rade_v2_loopback` (225 frames synced, 113 decoded, 24.3 dB) and `rade_v2_decode_wav` are bench
tools. The loopback figure is a pass/fail check: it is too coarse to show low-order numeric
changes, and it is not evidence for or against a build change.

**On hardware (FLEX-8400).** The fixes of `717110c1b` were checked separately (§10.36). So were
the two of `9929f86b6`, except our own stop when the TX slice moves.

- Done on 4.3.19.42208, no RF: registration, `RAD2` in `mode_list`, slice mode and filter, TX slice
  mode, receive stream. Coexists with an installed `freedv-flex` container.
- Done during development on 4.2.20.41343: the return path's bandwidth and latency; TX linearity at
  1 W and at 63 W; sideband sense; `tx_filter` ignored; transmission validated off air (§10).
- Done on air, 2026-12-22: a FreeDV net, with the callsign decoded both ways (§10.23).
- Done on air, 2026-12-24: a voice contact both ways with freedv-gui 3.0.0, from Linux (§10.25).
- Done after the V1 deletion, 2026-12-24, from Windows: receive in USB, CW and `RAD2`, and seven `RAD2`
  overs (§10.26). Decoding a V2 signal has been repeated since, from recordings (§10.27) and off
  the air (§10.30).

**Owed before the PR leaves draft:**

1. **Interop with freedv-gui 3.0.0.** Voice and callsign are done both ways on the air (§10.23, §10.25),
   and each end detects the other's end-of-over, on the bench (§10.32). Still open from that test:
   - **the short silences in our transmitted signal** are fixed (T19) and measured again, and stops were
     timed with the fix (§10.24);
   - **the false sync after the end of an over**, which plays about 1.6 s of sound. It comes from the sending
     side, which repeats a piece of the over. Decided: it stays as a known effect, with no code change in
     this PR (§10.32).
2. **Done:** two clients on one radio, including one that joins, leaves or is killed during an over
   (§10.28). It found a fault that broke `RAD2` for both, now fixed (§9.7).
3. **Done:** recalling a `RAD2` memory before registration (S2), tested for AetherSDR's own bank and
   tried on a radio for the radio's own memories (§10.12).
4. **macOS beyond a build** (§17). The app builds with V2 on for Apple Silicon. No `RAD2` test has run
   there and nobody has started the app on a Mac; the app has also been built once for Intel, in the DMG workflow at `057f35678`. We have no Mac, so
   running it has to come from someone else. Linux has been built only with GCC.
5. **The transmit changes on a radio.** T25 is done, and T23 for `RAD2` selected while transmitting. When
   the TX slice moved, the radio stopped by itself, so our stop there has not been seen on a radio (§10.36).
   Still open: an unkey from the radio's side after a long microphone
   stall (§10.27). Keying again while the codec is stalled was
   tried with the fix of `a82fbb9f8`, but nobody received the signal (§10.33). PTT released at the radio itself (T16) was tested by another
   operator with a hardware PTT (§10.35), and by us with `xmit 0` from a second connection (§10.24). Done
   on the radio: an ordinary end of over
   (§10.23), forced and radio-side unkeys (§10.24), transmitting on another slice while `RAD2` receives
   (T12, §10.31), the 500 ms deadline passing, before and after the fix that ends the over there (§10.27),
   the 750 ms deadline (T11, §10.33), and a receiver staying in step across 40 ms holes (T17, §10.34).
6. **The GUI paths, which have no automated test.** Tried on the FLEX-8400 on 2026-12-29, receive only, on
   the build of `057f35678`, driven through the automation bridge:
   - **Display for the radio's own FreeDV waveform** (`FDVU`/`FDVL`), alone and with `RAD2` on another slice:
     each VFO flag shows its own label, and the applet goes back to FreeDV when `RAD2` stops. Seen without
     sync only, because no signal for that waveform was on the air.
   - **Double-clicking a station in FreeDV Reporter, and clicking a FreeDV spot** (a test spot): with SpotHub's
     **Auto** on, each tunes and selects `RAD2`; with it off, each only tunes.
   - **A VFO quick-mode button** set to `RAD2`: selects it, also after USB, and the right button is lit.
   - **The P/CW mic slider** with `RAD2` on the TX slice: it moves, and the radio's own mic level stays put.
   - **The P/CW level gauge in `RAD2`**, in receive, with the radio's level meter during receive turned on: it
     follows the operator's voice.

   Not tested, and not holding the PR:
   - **The `global.rade` MIDI action**, which selects `RAD2` on the TX slice, or on the active slice while a
     SPLIT badge shows, and, turned off, returns the slice to its earlier mode. Not run, for lack of a
     MIDI input. Turning it on calls `selectRad2()`, as the Reporter and spot clicks do; turning it off has not
     been run at all.
7. **FreeDV Reporter on air** as `RADEV2` (§9.3): our station's transmit state shown, and a received
   station reported before its callsign decodes. Reports with a callsign are done, both ways
   (§10.23).
8. **Done:** the 0.4 s of receive audio dropped on one weak sync is explained (§10.22). The decoder
   made more audio than the time allowed; no code change.
9. **Done:** a `RAD2` screenshot in the user guide: the VFO flag in sync with a station on 20 m.
10. **The no-data message (§9.6), the part still open:** its Tailscale wording, and overs longer
    than two of 3 s, on a radio. The message itself is done, and tried on a radio in receive.
11. **DAX and TCI on a `RAD2` slice** (§16 Q8): measured (§10.29) and in the user guide. Not covered:
    speech from a real station over TCI, and AetherSDR's own DAX devices on macOS and Linux.
12. **Done:** `RAD2` in the CAT and TCI mode tables (§10.4), a radio memory and the filter presets
    (§10.3 item 7), on a radio (§10.31). Not tried: a changed `digu_offset`.
13. **Done:** V2 with `AETHER_SHARED_CORE=ON`, built and tested by hand on Linux (§17). The scheduled
    sanitizer jobs use that combination, with sanitizers on, which has not been tried. They do not run on
    PRs.
14. **Done:** macOS built again after the V1 deletion, in CI with V2 on (§17).
15. **Installer, AppImage and DMG sizes** (§17). Done for Windows and Linux, as estimates from the packed
    program files. **Intel DMG:** the growth is measured, and the DMG size is
    estimated from it, because the workflow makes a DMG only on `main` and release tags. `AetherSDR.app`,
    compressed in 256 KiB blocks with zlib, is 138.1 MB at `057f35678` and 128.1 MB on `main` at `ab266b57b`:
    10.0 MB (7.8%) more, all of it in the main executable. With `main`'s finished DMG at 129.7 MB, that makes
    about 139.7 MB. That `main` is four commits older than the one merged here, so a little of the difference may
    not be `RAD2`. **Apple Silicon:** the DMG is not
    measured, and the PR is not held for it. GitHub's hosted macOS runners have been short since 2026-11-02
    (`macos-runner-retry.yml`), and jobs often fail several times before they get one. In the CI
    runs of 28 and 29 December, 93 of 195 `check-macos` attempts never got a runner. The DMG job
    was tried once and never got one, and another try could not be relied on. We expect about 10 MB more, an
    estimate, because nearly all of the growth is the V2 model weights. The app itself builds for Apple Silicon
    in CI. The RFC
    also lists Flatpak, but this repository has no Flatpak build to measure.
16. **Done:** the voice keyer and TCI disconnect unkeys abort instead of waiting (§9), each with a test.
    On a radio, the TCI one was tried in `DIGU` only (§10.31), where there is no end-of-over to wait for.
17. **Done:** the `docs/agents/backends.md` checklist, on the merge base (`8e1505013`) and the head
    (`20c9f05de`), 2026-12-26. No gate finding was added or removed in any file, and no baseline or
    checker was changed. The gates were run again on the two-program fix (`318d58872`), which adds an
    event to the seam, with the same findings, and with `main` merged in (`94b8c4e8d` and `057f35678`), with no
    new finding.
    The new `gui/` includes are justified in the PR body. Run it again if the seam or those includes
    change before the merge.
18. **Done:** a TCI regression test with real clients, for #8213 (§10.31): WSJT-X 3.0.0, MSHV 2.76.2
    and NF0T-Logger, on two receivers, in the modes those programs use, including the forced unkey
    when a keyed client's connection drops (§9). MSHV takes the place of JTDX, which #8213 names and we
    could not get a working download of. We consider that adequate to validate TCI. Anyone who wants to
    test JTDX as well is welcome to.
    Using these programs on a `RAD2` slice is not part of it: `RAD2` sends only the PC microphone (§10.4).

**Not planned by us:** D-STAR's helper beside `RAD2` (§9.7), which needs a ThumbDV.

## 14. Rollout

1. **Done:** development on the fork, rebased on current `main`; the backend refactor; the rade_c
   v2.0.0 re-vendor; the CPU-dispatch fix; the text channel at freedv-backend `v2.0.0`, so that
   everything after it, the on-air interop test included, runs on FreeDV's released callsign code;
   Windows and Linux builds with V2 on, on Opus 1.6.1 (§17).
2. **Done: RFC #8112**, approved with conditions on 2026-12-22.
3. **The implementation PR makes the cut, opened as a draft.** `ENABLE_RADE_V2` defaults ON,
   so every existing CI and packaging job builds V2.
   The PR also replaces the RADE V1 user documentation with `RAD2`'s, and reports `RAD2` to FreeDV
   Reporter (§9.3).
4. **Done: the same PR deletes V1's code, in its own commits**, so it can be reviewed apart from the
   new code: `RADEEngine`, `third_party/radae`, V1's DAX tap, its slice muting and PTT intercept layers,
   and the V1-only UI paths. Three things outlived it:
   - **The Opus recipe**, now `third_party/opus-rade/cmake/BuildOpus.cmake`. SmartLink's compressed
     audio uses Opus too.
   - **`rade_phase_renorm_test`**, ported to V2. It checks that neither the band-pass filter
     (`rade_bpf.c`) nor the V2 receiver (`rade_rx_v2.c`) lets its phase drift in amplitude.
   - **`AudioEngine`'s path for decoded audio:** `feedDecodedSpeech()`, its buffer, its left and right
     resamplers and its share of the speaker mixer. V1 added it to play decoded speech. The PR first deleted
     it. Then C-QUAM AM stereo (#8048) was merged to `main`, and it plays through the same path, so the path
     came back when `main` was merged in.
     - It is `main`'s current version, which resamples left and right separately, with its tests. The
       buffer and resamplers are renamed from `m_radeRx…` to `m_decodedRx…`.
     - **`RAD2` does not use it.** Its receive audio goes back to the radio and returns as the slice's own
       audio (§9.1).
     - On `main`, C-QUAM and RADE refuse to run together, because both use this buffer. `RAD2` does not, so
       both refusals are gone, and leaving `RAD2` does not empty the buffer.
     - **Receive check on the FLEX-8400, 2026-12-27**, on the build with `main` merged in, 4 to 5 s captures
       at the speaker mix. USB, CW and AM were continuous. C-QUAM on a 10 MHz AM station played with no
       silent stretch, alone and with a second slice in `RAD2`, at the same level, and kept playing when
       that slice left `RAD2`.
     - **Not shown:** `RAD2` decoding a signal beside C-QUAM, because no `RAD2` station was on the air; and
       stereo separation, because the AM station is mono (`audio_engine_rates_test` covers it).
     - **Underruns when C-QUAM is switched on are not from this PR.** The app's counter rises by 8 and 10 on
       plain `main` (`045bb866f`) and by 9 and 11 on the merged build, in two alternating runs of each, all
       in about the first 0.5 s. In every other phase it did not rise, including a second slice entering
       and leaving `RAD2`. The cause in #8048 was not traced.

   `AudioEngine::setRadeMode()` also keeps its V1 name, but `RAD2` uses it, to route the microphone.
5. **Workflow changes.**
   - `system-libs-canary.yml` gets `-DENABLE_RADE_V2=OFF` and nothing else. Approved. Without it the
     job would build vendored V2.
   - `codeql.yml` on `main` builds `rade_demod_wav` by name, a V1 tool that no longer exists. The branch
     drops that target and lists the two V2 offline tools instead. Approved on #8112 on 2026-12-29. CodeQL
     does not run on PRs, so the PR's own checks would not show the breakage.
   - **Left alone, because any other workflow change needs its own OK:** `system-libs-canary.yml` still passes `-DENABLE_RADE=OFF`, which
     now does nothing, and a comment in `sanitizers.yml` names the Opus recipe's old path. Neither
     breaks a job.
6. **Before it leaves draft:** the items owed in §13.
7. **Follow-ups, each its own PR:** `RAD2` through the in-radio Tailscale service (§16 Q15); LSB if
   operators need it (§16 Q10).

After the cut, AetherSDR has no RADE over SmartLink (§6 decision 11).

No CHANGELOG entry (release prep writes those). The RADE user page,
`docs/user/docs/rade-digital-voice.md`, describes `RAD2`.

### 14.1 Later improvement: `RAD2` on more than one slice

Recorded for later. It is not part of RFC #8112 or of the implementation PR, and neither depends on
it. The goal is some form of virtual mapping, so that several slices, and possibly several waveform
registrations, can run RADE V2 at once. The RFC ruling is one digital-voice slice in total
(§16 Q13), so this would be its own proposal.

**Measured** (FLEX-8400, fw 4.3.19.42208, receive only):
- The radio accepts several registrations, but a second one gets no receive data. That held when it
  had its own name and its own mode, in both orders, and when one program registered both.
- A second registration still gets nothing after the first program has left. A new one made then works.
- Two slices in `RAD2` both go to the first registration, on one stream id: 375 packets/s instead
  of 188.
- `waveform set` acts on the first waveform with the given name. Several registrations would
  therefore each need their own name, but that alone is not enough: a second one with its own name
  still got no data.

**Two approaches:**
- **Several registrations, each mapped to a slice.** Needs the reason why the second gets no data.
- **One registration, with AetherSDR separating the slices.** Needs something in the packets that
  identifies the slice, and a way to return each slice's decoded audio to that slice.

**Not known:**
- Whether the second registration's missing data is a firmware limit or comes from how we
  register. FreeDV's `freedv-flex` container offers two modes, `FDVU` and `FDVL`, on the same radio,
  and `RAD2` works beside it, so the radio can hold several. Whether both of its modes get data has
  not been tested.
- Whether the packet headers tell the slices apart. Nobody has looked. **Suggested first step:** a
  short receive-only capture with two slices in `RAD2`.

**In AetherSDR:** `DigitalVoiceModeRegistry` holds one slice claim and `RadeV2Controller` runs one
codec, so both would have to become per slice. Only one slice transmits at a time, so transmit
needs less. The rule that a second program withdraws (§9.7) would need another look if several
registrations turn out to work.

## 15. Alternatives considered

- **Tap DAX, as V1 did.** Rejected: it needs the slice muted, a second audio path, and a mode the
  radio does not know about (§3.1).
- **Render decoded speech locally.** Rejected: it is the second audio path, slice controls would not
  govern it, and other clients would hear nothing. Its one advantage, a believed bandwidth cap on
  the return path, does not exist (§10.7). Doing both is rejected separately (§9.1).
- **A separate daemon, as D-STAR uses.** Rejected: D-STAR's helper exists for ThumbDV/AMBE hardware,
  and a daemon would sit outside `IRadioBackend`.
- **Leave `FlexBackend` untouched and run the waveform from `MainWindow`.** The earlier design.
  Rejected: it put a radio protocol's lifecycle and raw wire text above the seam, which the
  backend rules and the #5554 notice forbid.
- **A RADE-specific backend interface** (`requestRadeSession` and the like). Rejected: it would
  teach every backend about RADE (§7.2). The generic waveform seam costs nothing extra.
- **A multi-backend voice framework now.** Rejected: no second backend can host voice yet (§12).
- **Link the shared `librade`** (option B in #6058). Rejected for now: upstream installs it only as
  a shared library, so the AppImage, DMG and Windows installer would each have to bundle it.
- **Download Opus 1.6.1 as upstream does.** Rejected: AetherSDR builds offline, so the same release
  is vendored instead (§11).
- **Use FreeDV's on-radio `freedv-flex` container.** Not an AetherSDR feature: it is FreeDV's,
  8000-class only, and coexists with this work.
- **Modify V1 to carry V2.** Rejected: the waveforms, models and callsign channels all differ.
- **Ship V1 and V2 together for a transition period.** Rejected. FreeDV did not: 3.0.0 is a hard
  cut (§3.3). The two trees collide at link time (§11), so coexistence would mean renaming one
  side, and keeping V1 keeps every DAX hook this design removes.

## 16. Open questions

Numbered as cited from the code; closed questions keep their numbers.

1. **Receive audio path.** Closed: the return path (§9.1).
2. **Callsign framing.** Closed: FreeDV's LDPC(112,56), vendored (§9.2).
3. **Registration parameters.** Closed: `DIGU`, upper sideband on every band, RX filter 800–2200 Hz
   (§10.1).
4. **TX contract.** Closed for everything the radio's telemetry can show: emit on the inbound id,
   radio-clocked, with a synthesized clock for the tail if the radio stops, linear, upper sideband, `tx_filter` ignored (§10.5–§10.11).
   It was answered in two tiers, as the probes name them: Tier 1 without a transmitter
   (`flex_waveform_tier1_probe.py`, §10.6) and Tier 2 keyed at low power
   (`flex_waveform_tier2_probe.py`, §10.9–§10.11).
5. **A per-slice audio port on `IRadioBackend`.** Closed: the waveform seam is that port for
   hosted waveforms (§12).
6. **Two clients on one radio.** Closed: one program provides `RAD2`, and a later one withdraws, says
   why, and takes over when the first disconnects (§9.7, measured in §10.28). The RFC said that
   connecting never takes `RAD2` from another client, and that a refused registration is retried.
   Measured, both were wrong: the shared name did take it, and the radio does not refuse a name in
   use. Accepted on #8112 on 2026-12-29, without a control to take `RAD2` over: disconnecting the first
   client is enough.
7. **FreeDV Reporter.** Closed: the implementation PR reports `RAD2`, since V2 replaces V1 (§9.3). Reporting
   on sync, with an empty callsign until one decodes, was accepted on #8112 on 2026-12-29.
8. **DAX and TCI on a `RAD2` slice.** The RFC ruling wants this measured before the PR leaves draft, with
   the result in the user guide.
   - **Receive: measured with test tones.** The radio's DAX stream carries the audio returned to the
     radio, not the band, and a TCI client gets silence while nothing is decoded (§10.29). Speech from a
     real station has not been checked yet.
   - **Transmit: closed.** A plain `trx` sends the PC microphone. A `trx` naming the client's own audio is
     refused (§10.4).
9. **V1 and V2 in one build.** Closed: not planned. V2 replaces V1, following FreeDV 3.0.0. The
   implementation PR makes the cut and deletes V1's code (§6 decision 6, §14).
10. **LSB.** FreeDV allows LSB where regulations require it. This work registers on `DIGU` only. A
    second registration on `DIGL` is possible but would add a second mode to the list. Closed: wait
    for an operator who needs it (RFC ruling).
11. **Opus interop.** Closed. AetherSDR and FreeDV build the same Opus release (§11), and voice works
    both ways on air with freedv-gui 3.0.0 (§10.25).
12. **SmartLink.** Closed: not supported, by choice (§6 decision 11). The evidence for that
    choice, measured 2026-12-22 on the FLEX-8400 (fw 4.3.19.42208) with a test build that lifted the
    gate and connected over SmartLink through a full-tunnel VPN, receive only:
    - Every registration command was accepted, including `waveform set … udpport=` (the radio
      rejects `client udpport` on the same connection). `RAD2` appeared in the mode list, and the
      slice went to `RAD2`.
    - **No waveform data reached the client.** The waveform socket received nothing. The
      SmartLink-registered socket carried the panadapter, waterfall, meters and slice audio, but no
      packet with the waveform's stream id. The radio does not route waveform streams over
      SmartLink's UDP registration.
    - Our side had a second gap: the waveform code takes the radio's address from the LAN
      connection, which is empty on SmartLink. It would need fixing if SmartLink were ever
      revisited, for example if Flex routed waveform streams over the WAN registration.

13. **`RAD2` on one slice and D-STAR on another.** Closed: one digital-voice slice in total (RFC
    ruling), as the D-STAR user guide already says. Both can be registered. Whether the radio allows both
    modes at once has not been tested.
14. **Should entering `RAD2` take transmit?** Closed: no, by any route, including FreeDV Reporter
    and spot clicks. No other mode does, and taking it stopped the operator from receiving `RAD2` on
    one slice while transmitting on another.
15. **`RAD2` through AetherSDR's in-radio Tailscale service.** **Known limitation, to be handled
    separately from the implementation PR.** From reading
    `tools/flex-tailnet-shim/relay.go`, not measured: it does not work, although `RAD2` is offered,
    because the client sees an ordinary LAN session. The relay carries one UDP port per client.
    - It rewrites `client udpport N` to its own port. `waveform set … udpport=N` passes through
      unchanged, so the radio sends waveform data to a port on the relay's address where nothing listens.
    - It drops datagrams from any client port other than the registered one, so audio sent from the
      waveform socket does not reach the radio.

    A VPN that routes to the radio's own network, such as a Tailscale subnet router or WireGuard at
    the station, has no such relay (§10.8 was measured over WireGuard). The limitation is solvable:
    the relay can be taught to carry a waveform's port as it does the client's. That is a change to the
    service, not to RADE. Until then the user guide states the limitation, and the status bar says so
    when no data arrives (§9.6).
16. **The radio's own microphone inputs.** **Open, a possible follow-up.** `RAD2` transmits only the PC
    microphone. The D-STAR waveform encodes the speech it receives on `tx_stream_in`, so a microphone
    on the radio may be usable the same way. Not measured: our one keyed capture had the source set to
    PC (§10.6). Settle by capturing `tx_stream_in` while keyed with a radio input selected.
17. **Does an over that ends without its tail hold the radio out of receive?** Closed: no. What holds it
    is answering its transmit packets after `UNKEY_REQUESTED` (§10.24, T16). Forced stops of our own
    return to receive in 14–41 ms with no tail.

## 17. Cross-platform impact

The code is not platform-specific. It is radio-specific by design: hosting a waveform is a Flex
feature (§7.2a). Nothing in the engine, the controller, the seam or the transport uses platform
APIs beyond Qt networking. The platform risk is in toolchains: the vendored C and C++, and the
Opus patch, compiled by each platform's compiler and linker.

`OFF` used to build V1. Since V1 was deleted (§14), it is a build with no RADE.

| Platform | `ENABLE_RADE_V2=ON` | `ENABLE_RADE_V2=OFF` |
|---|---|---|
| Windows, MSVC | since the deletion: the app builds and 57 of 57 selected tests pass; with `main` merged in, 39 of 39 selected test runs pass at `94b8c4e8d`, and 71 of 73 at `057f35678` (below) | since the deletion: the app builds and 48 of 48 selected tests pass, with a prebuilt Opus supplied; at `6833d4b5b`, 111 of 113 (below) |
| Linux, GCC 16 | since the deletion: everything builds; full suite, 1,252 of 1,265 pass, 10 skipped, 3 fail; the same again at `d70616ae7`, `20c9f05de` and `318d58872`; at `0b72751ed`, 1,256 of 1,270 pass, 11 skipped, the same 3 fail; at `45519d6ab`, the app builds and the 5 related tests run pass; at `477576ce4`, with `main` merged in, 1,266 of 1,280 pass, 11 skipped, the same 3 fail; at `057f35678`, 1,276 of 1,290 pass, 11 skipped, 3 fail (below); the same at `d6d3356ae` | since the deletion, with the system Opus 1.5.2: the app, `aetherd` and the tests build; full suite, 1,246 of 1,259 pass, 10 skipped, the same 3 fail; at `477576ce4`, the app builds and 31 of 31 selected tests pass; at `057f35678` and `d6d3356ae`, 33 of 33 |
| macOS, Apple Clang | since the deletion: the app builds in CI for Apple Silicon, last at `057f35678`; no `RAD2` test run and the app not started. Intel: the app was built once, at the same commit. The Apple Silicon DMG was not built, because no runner was free (§13 item 15) | never built without RADE. No macOS job covers it (the only `OFF` job is the Linux system-libraries canary) |

- **After the V1 deletion, Windows, 2026-12-24.** "Selected" means the RADE, waveform, audio, DAX,
  transmit and Reporter tests, not the full suite. Each of the deletion's commits builds the app and
  `aetherd`, with V2 on and off. With V2 off and no Opus supplied, the app builds with a warning and has
  no compressed audio over SmartLink, because the V2 build is what builds Opus there.
- **After the V1 deletion, Linux, 2026-12-24** (Debian 13, GCC 16.2, Qt 6.12). The three failures are
  `theme_editor_dialog_test`, `pgxl_panel_test` and `vfo_frequency_size_test`. They fail the same way on
  plain `main` on that machine, and pass on Windows. CI's Linux and Windows jobs also pass.
- **At `057f35678`, 2026-12-29**, with `main` at `d3dfd75d8` and the late-audio fix (§9) merged in:
  - Linux's three failures are `theme_editor_dialog_test`, `vfo_frequency_size_test` and
    `radio_setup_operations_test`. All three also fail on plain `main` at `d3dfd75d8`. The last is new since
    the run before.
  - Windows has two failures. `freedv_reporter_message_test` fails as below. It was not run again on this
    `main`, but the test and the window's code are the same there. `radio_setup_operations_test` fails in the
    same three cases as on Linux; plain `main` was not run on Windows for it.
  - `rade_v2_controller_test` passed 20 of 20 times on Linux with every processor core busy.
- **After the review of PR #8146, 2026-12-29:**
  - Linux at `d6d3356ae`: the full suite gives the same totals and the same three failures as at
    `057f35678`, and `rade_v2_controller_test` again passed 20 of 20 times under load. The nine tests the fixes
    affect also pass with the address, leak and undefined-behaviour sanitizers.
  - macOS: the app builds in CI for Apple Silicon at `b4511f57b`, twice, on GitHub's runner and on the project's
    backup Mac. By 2026-12-30, `717110c1b` and `9929f86b6` had not been built there.
  - Windows at `ce3c46703`, after the tests were trimmed (§13): the app builds, and the seven remaining
    test files plus `stored_control_routing_test` pass, 8 of 8.
- **After the fixes of §10.36, at `9929f86b6`.** `main` at `4d4944cd8` was merged after these runs, in `e2967d584`,
  and they were not repeated on it:
  - Linux (Debian 13, GCC 16.2, Qt 6.12): with V2 on, 1,272 of 1,285 pass, 11 skipped, 2 fail; with V2 off, 1,267 of
    1,280 pass, 11 skipped, the same 2 fail. They are `theme_editor_dialog_test` and `vfo_frequency_size_test`, which
    also fail on plain `main`. The six `RAD2` test programs pass under the address and undefined-behaviour
    sanitizers, and in 120 of 120 repeated runs, 60 of them under load. Under the thread sanitizer,
    `rade_v2_seam_test` misses its time limits in two cases, as before these fixes, and the other five pass. Its
    reports were compared with the last run's by the code involved, not each read; the four that were new are
    not real races.
  - Windows: the same six programs pass, 156 of 156 by Qt's count. The full suite and V2 off were not run.
- **V2 off again, Windows, at `6833d4b5b`:** of the two failures, `freedv_reporter_message_test` also
  fails on plain `main` (below). `voice_keyer_radio_test` failed on a file another test had left in a
  voice keyer slot, and passes with the file removed.
- **`AETHER_SHARED_CORE=ON` with V2 on**, Linux, by hand: it builds, and 56 of 56 RADE, waveform, D-STAR,
  FreeDV, DAX transmit and voice keyer tests pass. The app was not built, and no sanitizer was used.
- **Before the deletion, 2026-12-22, on the branch rebased onto `main`:** Linux (GCC 16.2, Qt 6.12), 23 of
  23 selected tests with V2 on, and a clean build of every target with V2 off; Windows (MSVC,
  Qt 6.12), 17 of 18, plus the backend boundary check. The Windows failure is
  `freedv_reporter_message_test`, which finds a window button too narrow on Qt's offscreen platform
  and passes that check on the normal one. It fails the same way on plain `main`, unless
  `QT_QPA_FONTDIR` is set.
- **After the receive-audio fix (§10.22)**, later the same day, only the related tests were run: 7
  test programs pass on Windows and 6 on Linux, and the app builds on both.
- **CI builds V2 by default** (§14). On PR #8146's first run, 2026-12-23, the Linux and Windows jobs
  passed. The macOS job got no runner and never started; `macos-gate` still shows green in that case,
  so check `check-macos` itself. On the next commit it ran and passed (AppleClang 17, macOS 15), and
  it passed again after the V1 deletion, last on `057f35678` (2026-12-29), where the Linux and Windows
  jobs passed too. That job builds the app and runs no `RAD2` test.
- **macOS is still the least tested.** Upstream `rade_c`'s own three-platform CI caught an Apple-linker-only
  failure in its build files (`--whole-archive`, `freedv/rade_c#24`, since fixed). AetherSDR does
  not use those build files, and the app links on Apple Silicon. The shipped
  DMGs are built per architecture on native runners, which the CPU-dispatch gating handles; a
  two-architecture V2 build is refused at configure (§11).
- **ARM** (Apple Silicon, Linux aarch64) compiles the codec on the scalar path. Safe, slower,
  unmeasured. With V2 on by default this ships to ARM users, so measure its CPU load there before
  release.
- **Byte order.** The VITA-49 code byte-swaps a big-endian wire format. Every supported target is
  little-endian, so that code has only run one way.
- **`PatchOpusForV2.cmake`** is a CMake string replacement, not a `patch` or `sh` call, so it needs
  no POSIX tools.
- **Package size.** A V2 build carries both sets of model weights, because `rade_c` implements V1 and
  V2 and picks one at run time: about 9.1 MB for V1 and 11.8 MB for V2 as linked, in AetherSDR and
  in `aetherd`, which links the same core library. `main` already ships the V1 weights, so the growth
  is mainly the V2 ones.
  - **Windows:** `AetherSDR.exe` is 212.4 MB, against 199.1 MB on `main` (built 2026-12-23): 13.3 MB
    more, or 9.9 MB compressed, with LZMA2 or deflate. Against v26.12.4 that is about 8% on the
    installer (130.4 MB) and 6% on the portable zip (170.5 MB). This is an estimate from the compressed
    program file; no installer was built.
  - **Linux:** fresh builds with the AppImage workflow's flags (GCC 16.2, stripped), `main` at
    `7d2e49334` against the PR at `4c5239297`. Only the programs were packed, not a full AppImage, so the
    differences count, not the totals:

    | MB | `main` | V2 on | V2 off | V2 on, against `main` |
    |---|---|---|---|---|
    | AetherSDR | 170.98 | 181.85 | 156.04 | +10.88 |
    | `aetherd` | 90.63 | 101.52 | 75.75 | +10.90 |
    | squashfs (AppImage), AetherSDR | 78.34 | 88.16 | 65.45 | +9.82 |
    | squashfs (AppImage), both | 132.69 | 152.36 | 106.87 | +19.68 |
    | `.tar.zst`, AetherSDR | 68.87 | 78.74 | 55.97 | +9.87 |
    | `.tar.zst`, both | 120.22 | 139.91 | 94.40 | +19.69 |

    Against v26.12.4, that is about 6% on the x86_64 AppImage (160.8 MB) and 9% on the aarch64 one
    (209.5 MB), which also ships `aetherd`. The aarch64 figure is estimated from x86_64 builds. Of
    AetherSDR's growth, 10.73 MB is constant data, where the weights are.
  - **V2 off** is about 14.9 MB smaller than `main` per program, uncompressed, because it has no V1
    weights either.
  - **macOS:** not measured.
- **Numeric equivalence.** Upstream's `win_loss_check.sh` compares the loss figure across platforms.
  Copying that pattern would be a stronger cross-platform statement than "it compiled".

## 18. References

- `docs/architecture/digital-voice-thumbdv-waveform.md`: D-STAR, the closest existing waveform.
- `docs/architecture/aetherd-iradiobackend-design.md`: the backend seam.
- `docs/agents/backends.md`: backend rules, the #5554 notice, the conformance checklist.
- `src/core/backends/WaveformSession.h`, `IRadioBackend.h`, `RadioCapabilities.h`: the seam.
- `third_party/radae_v2/AETHER_VENDORING.md`, `third_party/radae_v2_text/AETHER_VENDORING.md`:
  provenance, local changes, re-vendor procedure.
- `freedv/rade_c` `v2.0.0`: `RadeAPIUse.md`, `rade_api.h`, `rade_speech.h`.
- `freedv/freedv-backend` `v2.0.0`: `docs/reporting-protocol.md` (callsign framing, Reporter modes).
- FreeDV-036, *RADE Introduction and Operator Guide*; FreeDV-060, *RADE V2 Test Report*.
- FlexRadio `waveform-sdk`: the waveform commands. FlexLib 4.3.16.42034: slices, filters and VITA-49.
- Issues: #6058 (implementing RADE V2), #5554 (backend architecture review), #4603 (settings
  store), #2173 (FreeDV Reporter).
