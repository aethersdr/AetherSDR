# AetherSDR Roadmap

Live tracking lives in [GitHub Issues](https://github.com/aethersdr/AetherSDR/issues)
and the per-cycle milestone view. This file is a human-readable snapshot
of what the project lead and core contributors are working on — updated
as direction changes.

For *what shipped*, see [`CHANGELOG.md`](CHANGELOG.md).

## Current cycle: post-v26.12.4

### In flight

- **aetherd — vendor-neutral radio backend** — extracting an
  `IRadioBackend` seam (`RadioCapabilities` + typed status/command deltas)
  so radio-family logic lives behind a stable interface instead of being
  woven through `RadioModel`. FlexBackend owns the Flex wire objects
  and threads, and the Panadapter / Slice / Meter / Transmit / Amp / Tuner
  status+command paths decode behind the seam (RFC steps 2.1–2.4). The seam
  now carries **six** backends — `FlexBackend`, `HL2Backend`, `IcomCIV`,
  `AnanBackend`, `RtlSdrBackend`, and the synthetic `SimBackend` — which is what
  took it from a design to a proven interface. Bringing a third vendor up on it in v26.8.2 was also the seam's
  best audit to date: it surfaced a meter path that ignored its own unit,
  receive-DSP controls with no verb behind them, and a capability conflating
  "the host modulates" with "TX audio leaves through the seam". The versioned protocol (RFC step 3+) has
  since landed in increments: v26.9.3 added **Stage 3** capability-qualified
  local receive control (mode, filter, audio gain and mute, panadapter center
  and bandwidth) with bounded read-only telemetry, and opened **Stage 4** with
  an engine-local `TxCoordinator` for primary desktop transmit intent. The
  daemon stays observe-only unless `--allow-local-control` is passed. v26.9.4
  continued Stage 4: desktop TX producer ownership survives queued work, and
  **credential-bound TX grants** bind independent clients to actors on the
  `TxCoordinator` behind `--allow-local-tx` and a native-vault credential
  authority that fails closed, with a qualified software-PTT handoff for Flex
  radios on SmartSDR TCP API 1.4 over LAN. Startup remains disarmed. v26.9.5
  began the physical relocation: the Flex wire classes now live in
  `src/core/backends/flex/`, and `RadioConnection` no longer includes the
  simulator. The seam's probe table is generated from `IRadioBackend.h`, so a
  declared signal cannot go unprobed. v26.10.1 moved the slice receive
  controls behind the seam (M4): frequency, mode, filter, AGC, AF gain,
  mute and balance, NB, NR, ANF, manual notch, APF, squelch, RX antenna and
  slice lock travel as typed backend requests, receive contracts are seeded
  across the families, and with the GUI callers rerouted the raw Flex command
  count above the seam fell from 413 to 369. v26.10.2 kept the new per-radio
  differences in declared capability records rather than family checks — a
  line-out control record, client-persisted FFT FPS and dBm range — and carried
  WDSP's second noise blanker as a typed blanker kind on the receive route.
  v26.10.3 moved the remaining slice/transmit model controls, Radio Setup, TX
  Band, transverter and USB configuration, and profile/memory operations onto
  typed requests, with original-session and owner fencing. v26.10.4 moved
  spots, physical outputs, pan zoom and RX antenna, tuning step and net
  corrections (raw Flex commands above the seam 215 → 192), then slice
  lifecycle, split routing, TX-slice assignment and full duplex, then
  panadapter/waterfall lifecycle and every existing display control. v26.11.2
  moved CW and CWX, radio administration (Remote On, multiFLEX and reboot)
  with CW receive auto-tune, and band-stack recall with the CAT tuning step,
  and aetherd now constructs only the Hermes-Lite 2's receive side and finds one
  at a given address. v26.11.3 put every Flex wire line through one fenced
  status ingress and moved Flex slice, panadapter/waterfall, radio/client,
  setup, spectrum and telemetry status behind typed observations, along with
  session initialization, NetCW and local PTT, audio/DAX/IQ, waveform and file
  transfer, and TUNE/DVK/NAVTEX controls; aetherd gained receive-only remote
  clients over wss/tailnet with scoped credentials and pairing (slice 1), ANAN
  G2 receive control on a headless engine, and a graceful stop that releases
  the radio. v26.11.4 let a headless aetherd reach the HL2's receive DSP and
  RF gain, made the signal release family-neutral and extended EB3 over
  `src/aetherd`. v26.12.1 let a desktop pair with a receive-only remote aetherd
  engine for tuning and receive controls, and gave the Flex backend its own LAN
  connection lifecycle and command/reply handling. v26.12.3 carries the radio's
  advanced Flex DSP parameters as a typed backend request
  (`requestDspParameter`) and declares the HL2's split on a new receiver in the
  pan-lifecycle record rather than a family check. v26.12.4 moved SmartLink
  accounts and Flex WAN sessions into the engine, so `aetherd` can connect to a
  saved SmartLink radio chosen at startup; froze radio-family checks above the
  seam in Static checks; and added a spectrum buffer and a proposed binary frame
  for the data plane, which nothing uses yet. These are
  scoped M4 increments, not completion of the daemon or the thin UI. Remaining:
  per-client propagation, transmit for SmartLink and the other families,
  transmit audio transport, and a replacement thin UI client — UI code still
  consumes models directly, and that remains correct until that client exists.
- **Icom networked radios — the IC-705 and IC-7300MK2 are supported; other models experimental** — `IcomCIV` speaks CI-V inside the RS-BA1
  UDP transport, brought up in v26.8.2 against a live **IC-705** (RX, scope,
  transmit, and FT8 both decoding and spotting on PSK Reporter) and an
  **IC-7300** (RX, scope and stability; transmit unverified). Only the IC-705
  and IC-7300MK2 are `verified` against their own CI-V guides. An unknown model
  gets no scope and no transmit rather than optimistic defaults. v26.8.3 gave
  the backend a **command plane**: every meter read, control write,
  reconciliation poll and PTT transition goes through one CI-V scheduler with
  explicit priorities, coalescing and stale-reply rejection — written because a
  delayed PTT-OFF reply arriving after a newer PTT-ON was cutting transmit
  audio. It also completed the **IC-7300MK2** control surface (18
  operator-visible defects), fixed the **RS-BA1 lease renewal** that froze the
  panadapter at the 255→256 sequence boundary, made **DATA mode** actually reach
  the radio for DIGU/DIGL and DFM, and replaced the hardcoded `0xA4` connect
  address with a broadcast `19 00` query. **WSPR** transmits (20 PSK Reporter
  reception reports on the air), **PC Audio** switches the model-specific DATA OFF
  modulation input, and the built-in CW decoder opens on normalized `CWU`.
  The app recognizes the IC-705 and IC-7300MK2 as supported radios after CI-V
  identification. v26.10.1 applied TUNE power live while TUNE is
  keyed, kept an RF power change made during TUNE, stopped VOX, the monitor,
  the speech processor, CW speed and break-in raising a false drop notice, and
  corrected the IC-9700, IC-7610 and IC-785x to advertise the one panadapter
  the backend implements. v26.10.2 fixed four IC-7300MK2 control defects that
  each had a passing backend test — COMP read back on the radio's 0–10,
  squelch on at threshold 0, the preamp/ATT interlock shown at once, and the SQL
  line drawn on a measured scale — and gave `radiocert` stages that catch each
  class on any radio publishing the control. v26.10.4 runs the IC-7300MK2,
  IC-705 and IC-9700 scope in SCROLL-F, so the panadapter scrolls and tunes in
  place as on a Flex, with Center and Fixed on an Icom-only Scope row; it also
  bounded the IC-705 preamp ladder above 74.8 MHz and reconnects when the radio
  releases the current media streams. v26.11.3 added experimental IC-7610,
  IC-7760 and IC-7851 support through one shared MAIN/SUB control, scope and
  audio path (hardware evidence from an IC-7851, receive only; IC-7610 and
  IC-7760 still to be confirmed), and native Band and Segment Zoom on
  scope-capable models. v26.11.4 gives the IC-9700 its own mode list, read
  from its own CI-V guide. v26.12.1 made the IC-705 Supported and began
  receive-only IC-7110 work. v26.12.2 gave MAIN and SUB their own antenna ports
  and FIL widths on the dual-receiver models, a separate Enter standby on
  Disconnect on the IC-705 and IC-7300MK2, and receive-only transverters on
  single-receiver models. v26.12.3 offers CW text (CWK) on the IC-7610,
  IC-7760, IC-7850/7851, IC-9700, IC-7300 and IC-905 profiles (not yet keyed on
  the air), asks for the controls an operator sees first at connect, and keeps
  the IC-9700's SUB scope on its own band. v26.12.4 runs the network session on its
  own thread with paced CI-V reads, keeps a radio's host name across address
  changes, shows a repeater duplex left on outside FM, adds Enter standby on
  Disconnect on the IC-9700 and reads the IC-7851's memories. Remaining: transmit confirmation on additional Icom
  models, the per-model SET-menu item numbers the MOD Input check needs, audio
  gain/mute/pan, an automation verb making the modulation
  sources assertable without parsing Radio Health text, and the once-a-second
  FT8 transmit dropout still under investigation.
- **ANAN-G2 — experimental, receive-only** — openHPSDR Protocol 2 discovery
  with a single receive path, spectrum and audio, live tuning and zoom, arrived
  in v26.9.2. v26.9.3 removed the session rebuild behind a zoom change — `p2app`
  services DDC-Specific packets in a continuous loop and its "something changed"
  hook is empty, so a rate change is just a resend — and taught the wire layer
  multi-DDC encode with per-sender-port demux, because the DDC I&Q packet
  carries no index field. v26.9.4 shipped DDC0 droop-correction defaults
  derived from the Saturn gateware — the CIC and 1024-tap FIR are fully
  specified in the FPGA sources, so an unswept radio gets a corrected FFT on
  first connect, with the in-app calibration still available — cropped the
  panadapter's true edge instead of fading it, and gave the radio back its
  noise-floor auto-adjust. v26.9.5 computed the panadapter with WDSP's display
  analyzer, so no IQ is discarded between frames and FFT AVG drives it, at one
  point per screen pixel; published the S-meter; ran WDSP's noise blanker from
  the NB button; and drove the ADC step attenuator from RF Gain. v26.10.1
  applied the receiver's AF gain, mute and balance and sent receive audio to
  the G2's own speaker and headphone jack. v26.10.2 restored frequency, mode,
  tuning step, output level and dBm range per radio, widened AGC-T to
  −20…120 dB with a working AGC-off gain, published link telemetry and the
  supply voltage, and added WDSP's second noise blanker. v26.10.3 moved the seven
  front-end options to Radio Setup → Radio and added discovery per distinct
  attached IPv4 subnet. v26.10.4 delivered receive band-pass
  filters that can follow the tuned frequency and a speaker amplifier that mutes on its
  own, and discovery logs its bind and send failures. v26.11.2 runs the
  receiver on DDC2, leaving DDC0 and DDC1 free, and keeps the AGC per radio.
  v26.11.3 gave each receiver its own state record, ahead of a second
  receiver, and let a headless aetherd tune the G2 over its measured 10 kHz to
  61.43 MHz span with mode, filter, AGC threshold, noise blanker, noise
  reduction, RIT, the step attenuator as RF gain and the radio's own speaker.
  v26.11.4 bounds FM receive audio with WDSP's FM limiter. v26.12.1 added the
  second receiver, RX2 on DDC3 with its own slice and panadapter, opened and
  closed without rebuilding the session. Remaining is transmit.
- **RTL-SDR — experimental, receive-only** — `librtlsdr` discovery with one
  panadapter and one host-demodulated slice (AM, FM, SSB, CW) on builds carrying
  the libraries, from v26.9.2. v26.9.3 added a bounded receiver lifecycle
  foundation and device-identity persistence, plus a `SharedCapturePolicy` that
  requires every receiver's complete guarded passband to fit the shared capture
  before a tune, filter, mode or rate change is admitted. That policy is written
  and tested but not yet wired to a live backend. v26.9.4 landed
  rate-aware QSO recording and WAV playback, and TCI
  receive audio that preserves the producer's 24/48 kHz rate and stereo.
  v26.9.5 landed A5: CW, RTTY and AetherClock decode the selected slice's typed
  PCM. v26.10.1 landed M1: receive changes publish only after the dongle's
  readback and DSP adoption, capture browsing parks receivers outside the
  usable capture and resumes them, zoom uses a continuous 65,536-point FFT, and
  FM/FM-N gain symmetric filters and squelch. v26.10.2 added WFM stereo, live
  PPM adjustment and multi-receiver delivery — per-receiver squelch, relative
  meters, APRS on the selected receiver and receive DAX/TCI feeds — and every
  official package now bundles the backend. v26.10.3 adds SSB/CW and AM/SAM
  reception with accepted filter/DSP state and selected-receiver CW/Copy Assist
  audio. v26.12.4 restores a saved capture at no more than 2.4 MS/s.
  The normal launch still opens one receiver. Remaining: production multi-receiver capacity qualification.
- **Workspace canvas — experimental** — landed complete in v26.8.3,
  all seven phases: pans and applets as freely placed, resizable, layered items
  on a canvas that can span several top-level windows, with named workspaces,
  full-recall switching and radio-profile bindings. It is **off by default**, and
  an install that never enables it never gains a settings key. Remaining before
  the experimental label can come off: live cross-window drag (deferred this
  cycle due to cross-top-level reparenting crash risks, so
  moves go through one deliberate menu path for now), and field time on real
  stations against the Classic shell.
- **Hermes-Lite 2 — supported in the desktop application** — the backend arrived
  experimental in v26.7.4 and grew most of the way to parity in v26.8.1: four
  independent receivers, the SSB voice chain, CW/RTTY decoding and the QSO
  recorder, AX.25 packet with an on-air-proven mailbox, band switching with
  hardware filters and preamp, host-side memory channels, per-MAC operating-state
  restore with per-band drive/LNA memory, live connection health and a Radio
  Health dialog. v26.8.2 added **manual notch filters** and **manual frequency
  calibration**, DC-blocked the AM/SAM audio, and unfroze the first connect.
  v26.8.3 gave it a working **NB** button (WDSP's impulse blanker on the raw IQ,
  the only place it can run on this radio), a **real BFO** so a CW passband
  straddles the marker instead of sitting where a USB filter would, **AGC mode
  and threshold that survive a restart**, and a **TX ALC that no longer
  normalises away a TCI/DAX client's own level control**. Its meter surface is
  now certified against physical hardware. v26.9.4 was the largest step since
  v26.8.1: the **transmit chain moved to WDSP's TXA modulator** and it is the
  default, after ON8ST keyed it into a dummy load and onto an antenna; the ALC
  only ever reduces and the Mic Level slider is the transmit level; the modes
  the phasing modulator could not transmit in are declared, so AM no longer
  keys suppressed-carrier SSB; the **dBm reference is derived** (+3 dBm full
  scale at 0 dB LNA gain); the **S-meter reads WDSP's average** rather than a
  decaying peak-hold that read the noise floor 11–14 dB high; the wideband
  bandscope (endpoint 4) is decoded with an on-demand converter view; automatic
  RF gain drives on measured headroom (shipped off until the LNA
  default reconciles with the arming baseline); and pan-bandwidth chains are
  built off the I/O thread, so a zoom no longer stalls EP2 and silences the
  radio. v26.9.5 ran the RX bandpass at **minimum phase outside CW**, cutting
  receive latency by 84 ms (44 ms back after an unmute instead of 128 ms);
  deferred the unmute past the T/R turnaround so the PA's own carrier no longer
  reaches the demodulator; let the operator declare the board variant (bare
  HL2, AK4951 companion, SquareSDR 2); routed the second receiver's S-meter to
  its slice; and made the client re-ask a silent radio to stream before declaring
  the link down. v26.10.1 filled most of the remaining control gaps: receive
  squelch per mode family referred to the LNA, the CW audio peaking filter, a
  working AGC-off level with DIGU/DIGL opening AGC-off, RIT and XIT per
  receiver, FFT AVG computed backend-side, Black Level and NB Blank on its
  absolute-dB rows, client-side spots, the CL1 external 10 MHz reference, and
  automatic RF gain armable across the native −12…+48 dB range on the
  bandscope law. Every control it cannot serve now refuses aloud. v26.10.2 made
  the client its memory — TUNE power per band, FFT AVG, receivers B–D with each
  receiver's setpoints, manual notches, FFT FPS and the dBm range survive a
  restart — brought receive audio out of WDSP at unity (12 dB quieter), sent CW
  at the TUNE carrier level, ramped the TX ALC gain inside each block and
  discovered the radio on every local interface. v26.10.3 enables AM, DSB and
  simplex FM/NFM through TXA, retains graphic EQ across restarts, makes Show TX
  in Waterfall client-owned on HL2, and observes hardware PTT without keying
  the host. v26.10.4 reads the N2ADR IO board's status registers over the
  I2C read path, and v26.11.1 runs the receive filter in DSB, CW, CWL and FM.
  v26.11.2 dims and refuses the controls it cannot serve (MON, VOX, Two Tone,
  supply voltage) on every route, keys only inside a running session, primes
  the transmit IQ queue so an over no longer drops to keyed zeros, and reads
  the gateware as major.minor. v26.11.3 offers ANT or RF1 (PA off) for
  transmit and says "not measured" on RF1's gauges, halves the TX DSP block,
  fixes keying refusals after an over, keeps restart state per mode and per
  receiver, and names SQUARE SDR 2 and SQUARE 3. v26.11.4 adds PureSignal
  adaptive predistortion, caps keyed receive gain at +8 dB with PureSignal off,
  removes the pan's DC with a running estimate, adds noise reduction and auto
  notch, keys host modulation from the radio's own PTT, reads PA current and
  the IO board status, and streams receiver IQ to TCI clients. Keyed rendering and hardware-PTT validation remain outstanding.
  v26.12.1 landed host CW edges at the intended EP2 sample, refused TX mode,
  filter and slice changes while keyed, and set the TX ALC target to 0.95;
  v26.12.2 let PROC drive the shared transmit compressor. v26.12.3 runs WDSP's
  phase rotator, EQ, leveler, CFC and compressor in the modulator, off by
  default with one owner per function against AetherTX; makes the
  MIC slider the PC mic gain, 0–100 %, as on a Flex; programs the AK4951
  gateware's sidetone and keyer; arms automatic RF gain on a profile with
  nothing stored; opens a second receiver for SPLIT; and makes TXA the only
  modulator. v26.12.4 offers the AK4951 board's microphone as a transmit source,
  sends the CW delay to its keyer as the hang time (neither keyed on hardware
  yet), and adds a per-radio receive level calibration.
  **The Hermes-Lite 2 is now Supported**:
  board id 6 over Ethernet / openHPSDR Protocol 1, gateware 74, in the desktop
  application. aetherd, other gateware, other boards and the wider Hermes-Lite
  family keep their current status. Windows is not certified until a
  Windows `radiocert` run is posted on [#5678](https://github.com/aethersdr/AetherSDR/issues/5678). Field time follows the
  label: at least 20 h on the air on a released build, from at least two
  stations (one not ON8ST's), over at least two weeks, with no open
  supported-model bug, each station posting hours, modes, OS, version,
  gateware and board on [#5678](https://github.com/aethersdr/AetherSDR/issues/5678). Remaining work is the rest of
  panadapter/waterfall parity with the Flex path. Two known costs are on the record rather than hidden: CW
  keeps linear phase, at 4096 taps (85 ms onset) until a notch or a narrow
  passband needs 8192, and the 0.6–1.1 s pan-bandwidth rebuild is off the audio
  path but still a wait.
- **AetherSDR style guide — the visual canon** — the canon is written down in
  `docs/style/aethersdr-style-guide.md` with its own `color.canon.*` tokens,
  and v26.10.2 moved the first surfaces onto it: the About window, AetherRX,
  AetherTX, AetherModem, AetherMap, AetherGPS, Connect to Radio, AGC-T
  Calibration, the DVK panel and the panadapter header, through `CanonWindow`
  and the new in-window `CanonSurface` classes. v26.10.3 adds SpotHub, Radio
  Setup and AetherControl to the migrated workspaces, and v26.10.4 the multiFLEX
  Dashboard, TX Band Settings, Icom RC-28 Button Mapping, NR2's FFTW Wisdom
  window and the CTR2 window's message boxes. v26.11.1 adds Callsign Lookup,
  FreeDV Reporter, Net Scheduler and Memory Channels as workspaces, and MQTT
  Settings, Keyboard Shortcuts, Ulanzi Dial — Control Mapping and the Reset
  Settings confirmation as dialogs, and v26.11.2 Theme Editor, Support &
  Diagnostics and the Help guides, and v26.11.3 Runtime Monitor, What's New,
  Radio Health, Profile Manager, Import/Export Profiles, MIDI Controller
  Mapping and Settings Browser. Remaining: the other surfaces,
  one PR at a time, then a single flip of the base tokens to canon values.
- **AppSettings nested-JSON refactor** — ~460 flat call sites today;
  the new pattern is one nested-JSON value per feature (Principle V).
  The storage layer moved to SQLite and the scoped feature-document store,
  BandStack and memory-bank fold-ins, and the Settings Browser all shipped in
  v26.8.1. New radio-scoped configuration lands as
  versioned feature documents in `radio_settings`; the remaining work is
  migrating the legacy flat keys feature-by-feature.
- **Flathub submission** — the AppStream metainfo and manpage landed in
  v26.6.4; the actual Flathub PR + manifest is the remaining step.

### Queued (next cycle)

- **Unified client-side voice keyer** — local
  per-client recordings, quick-access CQ/Call, external and controller control,
  and radio/local routing. Phase 1 shipped in v26.10.3: twelve local slots,
  recording, preview/import/export, F1–F12 playback and Local/Radio routing.
  Repeat/CQ automation, permanent CQ/Call chrome and external-control
  extensions remain; the umbrella is not declared complete.
- **Extended region band plans** — DXCC entities outside IARU R1/R2/R3.

### Open RFCs and feature requests

Individual RFCs, bugs, and community feature requests are tracked live in
[GitHub Issues](https://github.com/aethersdr/AetherSDR/issues) rather than
duplicated in this file so lists do not go stale:

- **Approved RFCs (open):** [`label:"RFC Approved"`](https://github.com/aethersdr/AetherSDR/issues?q=is%3Aopen+label%3A%22RFC+Approved%22) — approved under the [RFC process](GOVERNANCE.md#rfc-process) for implementation.
- **Open RFCs (awaiting decision):** [`label:rfc`](https://github.com/aethersdr/AetherSDR/issues?q=is%3Aopen+label%3Arfc) — proposals waiting on a maintainer decision.
- **Community feature requests:** [`label:"New Feature"`](https://github.com/aethersdr/AetherSDR/issues?q=is%3Aopen+label%3A%22New+Feature%22) — 👍 an issue to signal demand.

### Recently shipped

Highlights from the current cycle (v26.12.x). Earlier releases and the
complete list are in [`CHANGELOG.md`](CHANGELOG.md).

- **AetherModem packet** — stronger 1200 and 300 baud decoding with frame
  repair, steadier connected links and a direct-typing ANSI-BBS Terminal
  (v26.12.4).
- **Screen-reader and keyboard access** — live gauge and scope values, spoken
  tuner, amplifier and antenna switch status, and 22 4O3A shortcuts (v26.12.4).
- **LP-500 and LP-700 wattmeters** — power, SWR, range and channel over USB
  (v26.12.4).
- **SmartLink in the engine** — the desktop and aetherd share one path for
  accounts, certificates and remote sessions (v26.12.4).
- **Hermes-Lite 2 microphone and meter** — the AK4951 board's microphone as a
  transmit source, and a receive level calibration (v26.12.4).
- **GCC 16 builds** — CI, both AppImages and source builds with GNU compilers
  use GCC 16; the x86_64 AppImage still runs on Ubuntu 22.04 (v26.12.4).
- **Advanced DSP for FlexRadio** — the radio's own NR, NRL, NRF, ANF, ANFL and
  ANFT parameters in one window, on SmartSDR 4.3.16 or later (v26.12.3).
- **RTTY tuning indicator** — the VFO flag shows each tone against its line
  (v26.12.3).
- **Hermes-Lite 2 voice stages** — WDSP's phase rotator, EQ, leveler, CFC and
  compressor in the modulator, off by default, with a MIC slider that works as
  a Flex's PC mic gain (v26.12.3).
- **TCI over the CTR2's USB cable** — a USB controller reaches whichever radio
  AetherSDR is connected to (v26.12.3).
- **Memory channels and net reminders through Orbit** — list, create, edit and
  delete them from an assistant or the automation CLI (v26.12.3).
- **CW zero-beat indicator** — the active VFO flag shows which way to tune to center a CW signal (v26.12.2).
- **Networked Icom transverters** — single-receiver models can tune receive-only transverters in RF frequencies (v26.12.2).
- **Amplifier controls** — the main-panel KPA500 indicator switches Operate and Standby, and the RF-KIT panel shows tuner state and faults (v26.12.2).
- **AetherFT8** — an experimental receive-only decoder runs on a FlexRadio
  and feeds decoded stations to SpotHub and the panadapter (v26.12.1).
- **Icom IC-705** — promoted to Supported in the networked Icom chooser
  (v26.12.1).
- **Station antenna switching** — RX ANT and TX ANT menus can select ports
  on external switches, starting with the microHAM Trio (v26.12.1).
- **Panadapter Lock view** — hold the displayed frequency range while
  tuning (v26.12.1).
- **Receive-only remote aetherd engines** — a desktop can discover and pair
  with a remote engine over the LAN (v26.12.1).

#### November highlights

- **PureSignal on the Hermes-Lite 2** — WDSP's adaptive predistortion, with an
  applet and a warning when the feedback attenuation runs out (v26.11.4).
- **A host transmit time-out** — on by default at 180 s, it bounds this
  station's transmissions, whatever keyed them, and latches until every input
  lets go (v26.11.4).
- **WSJT-X Rx/Tx markers** — each WSJT-X instance's receive and transmit
  offsets as live brackets on the panadapter and waterfall (v26.11.4).
- **Copy Assist live preview** — provisional text while the model decodes
  (v26.11.4).
- **TCI IQ from the HL2 and an AetherSDR extension set** — opt-in controls for
  RF gain, antennas, span, the TX passband and HL2 hardware (v26.11.4).
- **Radio connection workspace** — Locations, operator profiles and SmartLink
  accounts in one workspace, two recent-radio shortcuts with a drawer for the
  rest, and a confirmed handoff between radios (v26.11.3).
- **Keyboard and MIDI actions from one registry** — dozens of new slice,
  panadapter, memory, antenna, filter and transmit actions on a key or MIDI
  control, without moving a saved binding (v26.11.3).
- **The Hermes-Lite 2 is Supported** in the desktop application, board id 6 on
  gateware 74, with ANT or RF1 transmit output (v26.11.3).
- **IC-7610, IC-7760 and IC-7851** — experimental shared dual-receiver support
  (v26.11.3).
- **AetherTX leads with Tube** — the TX gate and de-esser retired, RN2 on the
  Tube page, and a look-ahead brickwall limiter on by default (v26.11.3).
- **Updates from updates.aethersdr.com** — the updater reads manifest-v2 and
  accepts payloads from the project's own server (v26.11.3).
- **AetherWSPR** — a receive-only WSPR receiver that runs on the radio, with
  spots in SpotHub, on the panadapter and on AetherMap, and optional WSPRnet
  upload; Remote Access shim 0.5.2 carries it to a remote AetherSDR (v26.11.2).
- **NTP time sources** — the radio's SmartSDR 4.3.16 NTP sources, managed from
  Radio Setup → Radio → Time on FLEX-8000, Aurora, ML and CL radios (v26.11.2).
- **OTRSP and TCI Line Out** — two-slice RX focus and TX selection for contest
  loggers, Line Out recording for TCI clients, and more TCI replies in 2.1's
  units (v26.11.2).
- **Hermes-Lite 2 controls that refuse instead of pretending** — MON, VOX, Two
  Tone and supply telemetry dimmed with a reason on every route, and keying
  only inside a running session (v26.11.2).
- **Install update on Windows, macOS and Linux** — the Updates window downloads
  the newest release and swaps it in as AetherSDR exits, with Restart to update,
  rollback and signed release tarballs; Linux installs through
  `AetherSDR --install` or Install for updates (v26.11.1).
- **Remote Access on FLEX-6000 radios, with QR sign-in** — scan a code to put
  the radio on a tailnet, the FLEX-6000 as a legacy waveform (not yet run end to
  end from AetherSDR), and Update for an older install (v26.11.1).
- **Container environments and radio health tools** — edit a SmartSDR 4.3
  container's variables and recreate it, and see the radio's free storage,
  memory and CPU in the Waveforms window (v26.11.1).
- **AetherLab** — an experimental vector network analyzer workspace for the
  RigExpert Stick Pro (v26.11.1).
- **Eight more canon windows and TCI 2.1** — Callsign Lookup, FreeDV Reporter,
  Net Scheduler, Memory Channels and four dialogs on the canon; TCI sample
  types, squelch in dB, split, RIT/XIT and AGC events (v26.11.1).

## How to influence the roadmap

- **Open an issue** with the feature-request template if you want
  something specific. The AetherClaude orchestrator triages it within
  minutes.
- **Open a PR** if you've already built it — see
  [`CONTRIBUTING.md`](CONTRIBUTING.md). Most cleanup-class work
  AetherClaude can do autonomously; novel features benefit from a
  design discussion in the issue first.
- **Sponsor a feature** — email the project lead at
  `kk7gwy@aethersdr.com`. Sponsored work jumps the queue while
  remaining open-source.

This roadmap is intentionally short. Long roadmaps don't ship.
