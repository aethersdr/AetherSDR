# RadioCapabilities — field map

Every field in [`src/core/backends/RadioCapabilities.h`](../../src/core/backends/RadioCapabilities.h):
what each backend declares, and where — if anywhere — the value is actually
read.

Keep this table current when you add a field. A capability that no consumer
reads looks identical, from the backend side, to one that works.

**Legend** — ✅ true · ❌ false · — not set, inherits the struct default
(`false` / `0` / empty).

## The rule this struct exists to enforce

Clients render against what the radio **reports**. No call site asks "is this a
Flex" — no `caps.family` test, no `dynamic_cast<FlexBackend*>`. This is the
structural replacement for the model-impersonation anti-pattern (aetherd RFC §1),
and the header comment on the struct is the normative statement of it.

Two rules that fall out of that, both of which have already caused bugs:

1. **Fields default to `false`. Set every field explicitly in every backend.**
   A backend that omits a field does not inherit something sensible — it
   silently declares the feature absent. When `hasTuner` was added this nearly
   shipped as a Flex regression; FlexBackend escaped only because it happened to
   set it by hand.
2. **Restore the permissive value on disconnect** — `!connected || caps.hasX`.
   With no radio attached there is nothing to be honest about, and a control
   that stays hidden after unplugging reads as a fault.

See [`HERMES.md`](../HERMES.md) §18 for the worked narrative, including the
traps and why the DAX crash guard is deliberately *not* the DAX capability.

## Local slice frequency control

`sliceFrequencyControl` is read by `ModelSliceFrequencyTarget` for admission
and `RadioResourceAdapter` for explicit command-domain/provenance observations.
It does not alter the existing GUI tuning range or desktop commands. Unlike
the permissive UI disconnect convention above, local protocol mutations always
require a live eligible slice; zero bounds or unknown authority fail closed.

| Backend | Authority | Inclusive command domain (Hz) | Additional gate |
|---|---|---|---|
| Flex | radio | 0 / 0 (unknown) | Unavailable; no guessed legacy/transverter bounds |
| HL2 | engine | 100,000–38,400,000 | TX-enabled sessions need normalized idle readback, currently absent |
| Sim | engine | 1–1,000,000,000,000 | Explicit simulator API domain, not RF coverage |
| Icom | radio | Profile `tuningMinHz` / `tuningMaxHz` | Declared band union and confirmed idle; no current daemon catalogue connection |
| ANAN | engine | 10,000–61,430,000 | Measured G2 (gateware 27) tuning span, not sensitivity; below `phaseWord()`'s alias at 61.44 MHz; the pan follows every tune (one DDC, centered on the slice); no TX capability |
| RTL-SDR | engine | 24,000–1,766,000,000 | Backend/build availability; no TX capability |

The default struct declares unknown authority and zero bounds. Every backend
sets all three fields explicitly. Engine authority means backend-owned receive
configuration, not physical acknowledgement or DSP convergence. For full
semantics see [local frequency control](../aetherd-local-slice-frequency-control.md).

## Wired and consumed

### Desktop Radio Setup controls

`radioSetupControl` is an optional field-set record for implemented desktop
configuration operations. Flex declares the fields backed by `requestRadioSetup`;
ANAN declares its implemented lineout gain/mute only. Other backends leave it
absent. `RadioModel::requestRadioSetup` checks it at action
time, and Radio Setup uses it for timing and maximum-power availability. Station
identity and the explicitly client-owned TX-waterfall preference retain their
local consumers. This record adds no daemon methods, remote permissions or
`welcome` fields. Calibration acceptance and radio-confirmed completion remain
distinct; unsupported vendor operations return refusal, not local success.
Saving client-owned station identity locally does not require dispatching a
radio copy.

| Record | Flex | HL2 | Sim | Icom | ANAN | RTL-SDR | Consumers |
|---|---|---|---|---|---|---|---|
| `radioSetupControl` | All implemented `RadioSetupRequest` fields, including physical outputs | absent | absent | absent | Lineout gain/mute | absent | `RadioModel::requestRadioSetup` admission; Radio Setup timing and maximum-power availability; existing output setters and controller requests |
| `spotControl` | Add, remove, clear, trigger | absent | absent | absent | absent | absent | `RadioModel::requestSpot` and its session/epoch-fenced queue; local/passive, TCI and memory routes remain separate |
| `waveformControl` | Restart, uninstall, remove container | absent | absent | absent | absent | absent | Typed waveform intent; backend encodes the command; completion is not a status observation |
| `fileTransferControl` | Firmware, legacy waveform, profiles, DVK; Docker on WFP-capable hardware | absent | absent | absent | absent | absent | `RadioModel::beginFileTransfer` reserves the original session and peer; typed backend negotiation; queued-write cancellation and deadlines |
| `cwReceiveControl` | Once, Start, Stop | absent | absent | absent | absent | absent | `RadioModel::requestCwAutoTune`; owned, current slice and SmartSDR+ eligibility for starts; existing-loop Stop remains available for cleanup |
| `panControl` | Band zoom, segment zoom, receive antenna | absent | absent | absent | absent | absent | `RadioModel::requestPanControl`, exact pan identity and the existing zoom availability gate |
| `slicePresetControl` | Step, repeater offset, tone mode/value | absent | absent | absent | absent | absent | `RadioModel::requestSlicePreset`; absent fields remain unchanged. Client-owned step still applies locally where no command plane exists |

### Radio administration and CW receive auto-tune

Radio administration uses typed `RemoteOnEnabled` and `MultiFlexEnabled` setup
fields and the existing `canReboot` capability paired with `requestRadioReboot`.
Settings require an initial radio observation. Requested values and CW loop
intent are separate from confirmed radio state; ACK does not fabricate status.
Administration writes carry a bounded operation guard and the original transport
generation across the LAN queue or WAN writer. Reconnect, owner retirement and
superseding edits cancel pending work. Reboot recovery is bounded to the original
radio. None of these controls extends daemon RPC permissions or permits TX.

### Radio automatic AGC threshold

`autoAgcThresholdControl` declares the implemented `requestSliceAgcThresholdMode`
verb and its required license feature. Flex declares it only for a fully parsed
SmartSDR version of 4.3.16 or later, with `requiredLicenseFeature=auto_agc_t`.
Other backends leave it absent and refuse the verb. `RadioModel` admits a
request only for the current connected slice with confirmed mode status and
an explicitly enabled entitlement. The RX applet consumes the same admission
reason through its control availability registry; absent data leaves it dimmed.
This desktop capability adds no daemon method or persistence ownership.

### AGC gain scale

`agcGainScale` declares the gain the AGC-T knob (0..100) sets:
`offsetDb + dbPerStep * knob`, as the AGC's maximum gain and, with AGC off, as
its fixed gain. The AGC-T tooltips in the RX applet and on the slice flag
(`gui/AgcGainText.h`) print that gain. ANAN declares −20 + 1.4·knob dB, the
scale `AnanBackend::agcKnobDb()` gives its WDSP AGC. Every other backend
leaves it absent, and the tooltips print the knob position with "dB" as
before. KiwiSDR's replacement receiver is excluded: its slider is in dB
already.

### Panadapter noise floor range

`noiseFloorRangeControl` declares `PanControlField::NoiseFloorRange` on the
existing `requestPanControl` verb, and the license the radio must report.
Flex declares it only for a fully parsed SmartSDR version of 4.3.16 or later on
a BigBend (FLEX-8000/Aurora) platform, with `requiredLicenseFeature=noise_floor`.
Other backends leave it absent, and `RadioModel::requestPanControl` refuses the
field. `RadioModel::panNoiseFloorRangeUnavailableReason()` is the one admission
rule: the Display panel's **NF Range** slider dims with that reason, and also
while the pan has not reported `noise_floor_range`. The radio owns the value;
nothing is persisted on the client.

### Broadcast FM receiver controls

| Record | Flex | HL2 | Sim | Icom | ANAN | RTL-SDR | Consumers |
|---|---|---|---|---|---|---|---|
| `broadcastFmReceive` | absent | absent | absent | absent | absent | de-emphasis 50/75 µs, force Mono, measured reception diagnostics | `WfmApplet` availability; `RadioModel::dispatchSliceWfm` validates the capability and routes `requestSliceWfm`, with explicit refusal reporting |

### DSP parameter reset

| Record | Flex | HL2 | Sim | Icom | ANAN | RTL-SDR | Consumers |
|---|---|---|---|---|---|---|---|
| `dspParameterReset` | Known hardware on numeric firmware 4.3.16+: target whitelist, applicable modes and unknown/denied/granted advanced entitlement | absent | absent | absent | absent | absent | `RadioModel` validates exact slice/session ownership and observed mode before `requestDspParameterReset`; `VfoWidget` dims unavailable targets and Reset with reasons |

Absence refuses reset. All and supported NRS are Basic operations; individual
advanced targets require explicitly granted entitlement. This record grants no
host DSP, daemon or TX operation. See [DSP parameter reset](../dsp-parameter-reset-protocol.md)
for protocol evidence and the conservative entitlement mapping.

### Local receive-control records

The optional `receiveModeControl`, `receiveFilterControl`, `receiveAudioControl`,
`receivePanCenterControl`, and `receivePanBandwidthControl` records are read by
`ModelReceiveControlTarget` at action time and by `RadioResourceAdapter` for
versioned metadata/observation provenance. All six backends declare each record
explicitly. They do not migrate legacy command routes. `receiveFilterControl` also
reaches the desktop through `ModeFilters` (`RxApplet`, `VfoWidget`): which FM rows
are declared decides whether the FM width presets show and whether the passband
widget is enabled or replaced by the "Filter unavailable" placeholder, and a
declared row range-checks saved presets for its mode.
`receivePanRfGainControl` gates `panadapter.setRfGain` and `radioSpeakerControl`
gates `radioSession.setRadioSpeaker` the same way; ANAN declares both and the HL2
declares the first. `receiveDspControl`
gates `slice.setAgcThreshold`, `slice.setNoiseBlanker`, `slice.setNoiseReduction`
and `slice.setRit` per observed mode, but only with a known authority, which ANAN
and the HL2 set: RTL's record keeps an unknown authority and stays GUI gating. On the
desktop the record decides which DSP buttons the VFO shows, per declared feature.
Null or unknown authority fails closed. Their full per-backend support matrix,
range contracts, TX-idle restrictions and remaining no-op/coupling limitations
are in [local receive control](../aetherd-local-receive-control.md#qualified-backend-surface).
`control_receive_test` pins declarations and action-time admission; the optional
RTL declaration check runs only when the RTL backend is built.

### Pan display and lifecycle requests

`panDisplayControl` lists the `PanDisplayField`s a backend implements, plus which
geometry components (center, span) it can change. `panLifecycleControl` lists the
pan actions it implements and whether creation is `Native` (published before the
call returns) or `Answered` (the reply names the ID; publication follows), and
`txPanCloseWhileKeyed`: `Refused` means closing the pan that hosts the TX slice
while transmitting is refused, so `RadioModel::removePanadapter()` refuses it with
the transmit-change Notice before `panAboutToRemove`, and callers keep their own
state for the pan (center lock, TCI's created VFO-B pan).
`splitOnNewReceiver`: `Supported` means SPLIT may open a second receiver on its
own pan and move TX to it; only `Hl2Backend` declares it. Both records are
desktop request records: `RadioModel::requestPanDisplay()`, `requestPanCreation()`,
`removePanadapter()`, `resyncDisplayInventory()` and the RF gain range query refuse
anything undeclared. They do not widen the daemon capability catalogue.

| Backend | `panDisplayControl` fields | Span | `panLifecycleControl` |
|---|---|---|---|
| Flex | geometry, band, level range, pixels, average, FPS, weighted average, RF gain, WNB + level, loops A/B, noise-floor position + enable, waterfall rate/color gain/black level/auto-black/defaults | ✅ | Answered: create, remove, inventory refresh, RF gain info |
| HL2 | geometry, RF gain, FPS, average, weighted average | ✅ | Native: create, remove; TX pan close while keyed: Refused; split on a new receiver: Supported |
| ANAN | geometry, RF gain, FPS, average, weighted average, spectrum points | ✅ | Native: create, remove (RX2; RX1's pan refuses removal) |
| RTL | geometry, RF gain, FPS, average, weighted average | ✅ | absent |
| Icom | geometry, RF gain | ✅ | absent |
| Demo | geometry | ❌ center only | Answered: create, remove |

A declared record without span (`!PanDisplayControl::declaresSpan()`, today the
Demo) dims every pane's −/+ pair with its reason, and the other zoom routes send
no span request (`MainWindow::panSpanFixedByBackend()`, `PanSpanControlGate.h`).
An absent record dims nothing. `pan_dimension_routing_test` builds each family's
real record; `pan_control_routing_test` pins the Flex encoder and fences.

### Audio stream and radio graphic EQ requests

`audioStreamControl` lists the `AudioStreamKind`s a backend can create and remove
through `RadioModel::requestAudioStream()` (and, for IQ, re-rate).
`radioGraphicEqControl` lists the radio-side graphic EQ paths `requestGraphicEq()`
may write. Both are desktop request records: an undeclared kind or path is
refused, and with no radio EQ record the graphic EQ stays host-side
(`LocalOnly`). Neither widens the daemon capability catalogue.

| Backend | `audioStreamControl` | `radioGraphicEqControl` |
|---|---|---|
| Flex | remote RX, remote TX, DAX RX, DAX TX, IQ | RX, TX |
| HL2 | absent | absent |
| ANAN | absent | absent |
| RTL | absent | absent |
| Icom | absent | absent |
| Demo | absent | absent |

`audio_control_routing_test` pins the Flex encoder and the native refusals.

### Session bootstrap and client management requests

`sessionControl` lists the `SessionControlField`s a backend can send through
`RadioModel::requestSessionControl()`: GUI registration, subscriptions, startup
radio information and slice enumeration, UDP-port registration, keepalive/ping
and targeted client disconnection. Requests are tied to the session and
transport generation that issued them; an undeclared field is refused. It does
not widen the daemon capability catalogue.

| Backend | `sessionControl` |
|---|---|
| Flex | every field |
| HL2 | absent |
| ANAN | absent |
| RTL | absent |
| Icom | absent |
| Demo | absent |

`session_control_test` pins the Flex encoder, the fences and the
unsupported-backend refusal.

### Native receive audio export

`receiveAudioExport` describes the typed pre-monitor `sliceAudioFrameReady`
formats and independent receiver capacity. RTL declares 24/48 kHz and, when its
Digital decoder is built, 44.1 kHz. The other backends explicitly leave it absent.
`DaxReceiveModel` admits only declared rates and live TCI receiver bindings;
MainWindow offers the existing DAX audio bridge separately from radio-side DAX
selectors and IQ. This record grants no TX or headless-control permission.
Native DAX currently requires the optional WebSockets build component for the
shared receiver map, but neither a listening TCI server nor an attached TCI
client. Builds without it retain their existing Flex bridge and do not offer
native DAX. See [native DAX receive routing](../native-dax-receive.md).

### Receive audio playout

`receiveAudioPlayout` gives the host playback prefill and queue cap the
backend wants for the primary receive PCM queue. `MainWindow` hands it to
`AudioEngine::setReceiveJitterBuffer()` on each capability change and clears it
on disconnect. Icom sets 200 ms prefill and a 400 ms cap whenever an RS-BA1 LAN
receive session is active (mono and stereo models alike); every other backend,
and Icom while disconnected, explicitly leaves it absent, so no extra prefill or
cap applies. It is serialized in the daemon catalogue as timing metadata only.

| Backend | Value |
|---|---|
| Flex | absent |
| HL2 | absent |
| ANAN | absent |
| RTL | absent |
| Icom | 200/400 ms with active LAN receive session; absent when disconnected |
| Demo | absent |

### Native squelch

`squelchLevelScale` adds `automaticInEngine` for backend-owned Auto SQL, dispatched
through `requestSliceSquelch` with an Automatic intent. RTL alone sets it; other
families retain manual dispatch and their existing client Auto behavior. RTL
sets `spectrumComparable=false` because its 2048-bin detector and pan display
have different measurement bandwidths, so no display SQL line or display-driven
Auto loop is used. The manual threshold uses dBFS/2048-bin.

`squelchLevelScale` with `modesExclusive` set is the receiver's own squelch:
SQL exists in its `modes` and nowhere else. RTL declares FM/FM-N and owns
manual/Auto state in its accepted receiver configuration (`RtlSlices`);
`RxApplet` and `VfoWidget` keep unsupported modes dimmed with reasons. The
existing `requestSliceSquelch` path carries both manual and Automatic requests
through the confirmed transaction. Other families leave `modesExclusive` and
`automaticInEngine` false, preserving the #2504 mode rule and radio-owned state.
`controlUnavailableModes` lists modes where the manual control, display Auto,
threshold line and floor line are unavailable, independently of the level-to-axis
mapping. Flex declares DIGU/DIGL, RTTY, NT, DFM and CW/CWU/CWL. RADE uses its
underlying DIGU/DIGL mode. An empty list retains the existing mode policy,
including native mode-independent manual SQL on supported Icom profiles.
DFM is excluded because digital voice gates on synchronization, rather than
an analog audio threshold.

The record grants no headless squelch verb or calibrated-power claim.

### Receive capture placement

`receiveCapturePlacement` is an optional desktop feature record with its minimum
carrier-to-converter-DC separation in Hz. RTL declares 48 kHz only for accepted
FM/FM-N receivers. `ReceiveCaptureAction` consumes the live record through the
availability registry; `RadioModel::requestReceiveCaptureRecenter` rechecks it,
connection and pan ownership before the neutral `recenterReceiveCapture` verb.
The backend validates the whole receiver set and preserves every absolute RF.
Absence leaves the action dimmed on a connected backend. No headless placement
method or grant is added. Confirmed desktop frequency entry separately uses
`requestReceiveTune` to admit receiver and display intent together; unsupported
backends default to refusal. See [the runtime contract](../rtl-m1-runtime.md).

### Wideband converter view

`widebandConverterView` is the optional record for *"this radio can deliver the
raw output of its converter, before the DDC, across the whole first Nyquist
zone"*. It carries the converter's sample rate, the record length, and the
extension namespace and verb that deliver ONE record on request — so the
consumer never names a family.

| Backend | Declares | Why |
|---|---|---|
| HL2 | ✅ **while connected** | openHPSDR protocol 1 endpoint `0x04`, 76.8 MHz / 2048 samples, verb `hl2` / `bandscope.frame`. Only while connected: the verb raises the run byte's `wide_spectrum` bit at a radio that is already streaming, and `MetisClient` refuses it otherwise |
| ANAN | — | Protocol 2. The specification is *believed* to carry a wideband stream and the hardware shares the HL2's lineage, but `P2Protocol.h` defines no such endpoint and nobody here has measured one. Absence means **not implemented**, not "cannot" |
| Flex | — | Structural: the radio computes the panadapter and sends the result, so there is no raw converter stream on the host to build a wideband view from |
| Icom / RTL / Sim | — | No such stream |

Read by `BandscopeDialog` (the Tools ▸ Wideband Bandscope window) and by nothing
else. **The record is what gates the menu entry** — not `family == "hl2"`, which
is the construct `docs/HERMES.md` §"For coding agents" forbids above the seam
and whose sanctioned alternative is exactly this.

**The levels the window draws are on the same scale as the `ADC peak
(uncalibrated pre-DDC dBFS)` health row**, which is a true time-domain peak of
the same block. `BandscopeDialog` adds `ClientEqFftAnalyzer::
coherentGainCorrectionDb()` to every bin before drawing, because the analyzer's
own normalisation is the unwindowed one and leaves its bins 6.02 dB low — a
detail the EQ editor never had to care about and this window cannot avoid, since
comparing against the converter's clip threshold is the whole point of it. The
two readouts agree for a single carrier; a broadband signal spreads its energy
over bins, so the peak *bin* sits below the peak *sample* by however wide the
signal is. Both are uncalibrated, and neither has been checked against a
converter driven to a known level.

`wideband_converter_view_test` pins the record's contents, its absence while
disconnected, and that it names a verb the backend answers. Connected publication
remains a hardware-verification gap. `bandscope_analyzer_test` pins the analyzer's
dB scale and correction; `bandscope_trace_render_test` feeds known records through
the production dialog and checks its displayed peak level and frequency.

### Firmware update source

`firmwareUpdateSource` is the optional record for *"this radio's firmware version
can be compared against a list its vendor publishes"*. It carries the
release-notes URL template and **the newest published release for each major
line**, which the backend fetches and caches itself — so the status bar can say a
radio is behind without naming a family.

**Per line, not one "latest".** A vendor can offer several lines for download at
once — FlexRadio currently lists 2.10.1, 3.10.15 and three v4 releases — and a
radio belongs to exactly one of them. A consumer compares against the entry whose
major matches the radio's own reported version, and shows nothing when that line
is absent. Reducing the list to a single maximum tells an operator on v3 they are
behind a v4 release and links release notes for a line they are not on.

**Not the radio's licensed version.** A radio's license fields cannot stand in
for this. Measured on a FLEX-6500 running 4.2.20.41343: the discovery broadcast
reported `max_licensed_version=v1` and the connected `license` status
`highest_major_version=v1`, both *below* the firmware actually running, while
FlexRadio's own SmartLink record for the same radio said `v3`. The line a radio
is running is observable and self-consistent; what it is licensed for is not.

Presence currently also means *"compare me against the SmartSDR software page"*,
because that is the only published list AetherSDR reads. A backend from another
vendor must not simply declare a template: it needs its own lookup, and this
record then needs a field naming which list it belongs to. The Flex declaration
is unconditional across models, which assumes every Flex reports a version on
the SmartSDR line. Installer payload routing is separate: Microburst/DeepEddy
use `FLEX-6x00`, BigBend uses the MSI's `FLEX-9600` entry, and DragonFire
(RT-2122) has no verified public-installer mapping. No commercial radio has
been checked against the index.

| Backend | Declares | Why |
|---|---|---|
| Flex | ✅ always; `publishedReleases` empty until the lookup answers | Reports a SmartSDR version, and SmartSDR releases are listed in FlexRadio's REST software index. The lookup runs on connecting to a Flex, over LAN or SmartLink, so a station that never reaches a Flex never contacts the vendor. A successful answer is cached for a day; a failed one starts no window, so the next connect asks again |
| HL2 / ANAN | — | Reports a gateware number, which no published list covers. Measuring one against a SmartSDR version would read as catastrophically out of date |
| Icom | — | Reports no firmware version to compare |
| RTL / Sim | — | No published firmware list is read |

Absence means **nobody has said**: it is not a claim that the radio's firmware is
current, nor that it cannot be checked. A radio whose backend declares nothing
draws its version row exactly as it always has.

### Board identity

`boardIdentity` is the optional record for *"the backend knows which board this
is"*: a stable lowercase `board` id and the `gatewareMajor` it runs, both derived
below the seam (#7311). The support tier reads it
(`ExperimentalRadioSupport.h`, `isSupportedHl2Identity`), never
`RadioInfo::versionLabel`, which is display text and may be reworded or
translated without changing any tier.

| Backend | Declares | Why |
|---|---|---|
| HL2 | ✅ **while connected**: `board` from `hl2::boardIdFor(boardForGatewareMinor(minor))` (`"hl2"`, `"square-sdr-2"`, `"square-3"`), `gatewareMajor` from the discovery version (`"74.3"` → 74; absent when not reported) | Supported means `board == "hl2"` and `gatewareMajor == 74`; anything else, or no record, stays experimental |
| Flex / Icom / ANAN / RTL / Sim | — | No tier reads a board identity; Icom's tier reads the CI-V-derived `model` |

| Field | Flex | HL2 | Sim | Read at | Effect |
|---|:--:|:--:|:--:|---|---|
| `canCreateSlices` | ✅ | ❌ | ❌ | `RadioModel::createSlice`, GUI split entry | Admission to independent slice creation on an existing pan, combined with live-session identity, capacity and backend dispatch. Transient split creation additionally requires TX support and an answered create identity; a dispatch alone grants no cleanup receipt. Paired/fixed receiver topologies keep their own pan/receiver lifecycle. Icom, ANAN and RTL declare false; Demo has no independent creation or TX. Do not gate +PAN on this field. |
| `family` | `"flex"` | `"hl2"` | `"sim"` | `MainWindow::rfGainSettingsKey` | Scopes the persisted RF-gain key per family |
| `model` | from provider | `"Hermes-Lite 2"` | `"AetherSDR Demo"` | `FlexBackend::capabilities` | Key into the ModelCapabilities table |
| `manufacturer` | `"FlexRadio"` | `"Hermes-Lite"` | `"AetherSDR"` | `MainWindow::refreshRadioIdentityLabels` | Status-bar make row ABOVE the model, shown only when the model string does not already carry the brand (`FLEX-8400M` does, `IC-705` does not). Display only — nothing branches on it. Icom: `"Icom"` |
| `tuningMinHz` / `tuningMaxHz` | — (0/0) | 0.1–38.4 MHz | — (0/0) | `MainWindow_Wiring.cpp`, `applyTuningRangeToOverlayMenu` | Refuses band buttons the receiver cannot reach. 0/0 means unconstrained |
| `declaredBandRanges` | — (empty) | — (empty) | — (empty) | `SpectrumOverlayMenu::setDeclaredBands` | Optional canonical-name + native coverage list used for backend-authoritative band labels. Icom publishes the IC-9700's three discontinuous deck ranges; empty keeps canonical labels and existing Flex/HL2/Sim presentation |
| `canTransmit` | ✅ | `m_txAllowed` | ❌ | `RadioModel::setTransmit`, MOX/TUNE key guards | **TX safety gate.** Fail-closed: false denies any keying intent |
| `independentTxAntenna` | absent | ✅ | absent | `RigctlProtocol::cmdSetAnt`, `RadioModel::recallBandStack`, `TxApplet` gauges | Optional record (#4954): the TX antenna moves only on an explicit TX antenna choice. Engaged, hamlib `set_ant` writes the RX antenna only and a band-stack recall leaves the TX antenna. HL2 engages it for its ANT / RF1 transmit output; absent keeps both writing it. Its `unmeteredOutputs` lists TX antenna tokens with no forward-power detector (HL2: `RF1`); with the TX slice on one, `TxApplet` dims its power and SWR gauges and labels them "not measured" with the reason (`txOutputIsMetered`, `src/gui/TxOutputMetering.h`) |
| `receiveOnlyModes` | — (empty) | SAM · WBFM · WFM · DRM (default TXA build); plus AM · DSB · FM · NFM with `-DAETHER_HL2_TX_TXA=OFF` | — (empty) | `RadioModel::refuseKeyInReceiveOnlyMode` (MOX / TUNE / CW-key / `setTransmit`) | Modes the radio **demodulates but will not transmit in**, in the neutral vocabulary. Empty = transmits in everything it receives. Refusing here (not in the backend) is what rolls back `TransmitModel`'s optimistic MOX/TUNE state — a backend cannot reach `TransmitModel`, so a refusal made down there leaves the TX indicator lit and TUNE latched. Icom: `["WFM"]` on the IC-705, which receives 76–108 MHz broadcast and does not transmit there (#5040). HL2: the list depends on the modulator `AETHER_HL2_TX_TXA` selects at build time. The default WDSP TXA build modulates AM, DSB, FM and NFM — a symmetric `bp0` (`Hl2TxDsp::txaPassband`), CTCSS forced off, explicit AM carrier 0.5 and FM deviation 5000 Hz — and `hl2_txdsp_test` reads carrier-plus-sidebands, suppressed carrier and constant-envelope FM off the emitted IQ. SAM stays (a receive detector; TXA would send plain AM), WBFM/WFM stay (WDSP TX defines no WBFM mode, `WdspChannel::validateConfig`), DRM stays (no encoder). The phasing build (`OFF`) reads the stored mode only through `isLowerSideband()`, so every mode on the longer list would go on the air as USB announcing nothing, and that build keeps all eight. Both spellings of each alias are listed because the guard is a membership test on the string the slice holds, not alias normalisation — `Hl2Backend::setSliceMode` and `applyRestoredState` both canonicalise now, so an HL2 slice should only ever hold the offered spelling, and the alias entries are kept because a list that is only correct while every writer stays canonical is the wrong kind of correct. **Note what a non-empty list costs:** `beginLocalTxActivity` runs this guard for EVERY `TxActivity`, so it withdraws TUNE in those modes as well as MOX and CW keying, even where the tune carrier itself would be clean |
| `hostModulates` | — (❌) | ✅ | — (❌) | `TciServer`, `MainWindow_Session` | Mic source collapses to PC; PC-audio lock. **Not the same question as `takesTxAudioOverSeam`** — see below |
| `takesTxAudioOverSeam` | ❌ | ✅ | ❌ | `MainWindow_Session` (capture, TX stream, PC-audio lock), `AudioEngine::setHostModulation`, `RadioModel::ensureDaxTxStream` | Whether transmit audio leaves through `submitTxAudio` rather than a DAX/VITA-49 stream. Icom: ✅ |
| `hasRadioPttReadback` | ❌ | ❌ | ❌ | `RadioModel::publishCommandedBackendTransmitEdge`, `Ax25HfPacketDecodeDialog::beginTransmitWhenReady` | The backend's `transmitChanged` / `keyingStateConfirmed` carry the **radio's own** PTT readback and `setKeying()` is intent only. True suppresses RadioModel's command-edge fallback, and makes AetherModem wait for `radioTransmittingChanged` / `radioTransmitConfirmed` (or an already-keyed radio) before releasing sample zero. Flex: ❌ because its interlock edge is decoded inside RadioModel, not through the seam. Icom: ✅ (decoded CI-V `1C 00`, #5311) |
| `radioPttObservation` | absent | ✅ | absent | `RadioModel::applyBackendTransmitDelta`, `RadioModel::publishCommandedBackendTransmitEdge` | Optional record (#5998): `transmitChanged` also carries keying the radio did by itself, which `setKeying()` never commanded. The backend keys nothing from it. It is ORed into `mox` and also published on its own as `TransmitDelta::radioPtt`. RadioModel keeps the command-edge fallback and ORs the two, so a host unkey does not clear a PTT the radio still reports. Because a host-modulated radio sends silence unless the host keys too, `RadioModel::followRadioPtt` answers a `radioPtt` edge outside CW with a host key through the gated producer path (`PttSource::Footswitch`), and releases only the key it took. HL2: EP6 `ptt_resp` (`cw_on \| ext_ptt`), which host MOX never raises, so `hasRadioPttReadback` stays false. Icom, ANAN, RTL: absent |
| `txSliceControl` | absent | Refused | absent | `RadioModel::keyedTxSliceChangeRefused` → `TciServer` | Optional record: `changeWhileKeyed` says how `requestTxSlice()` treats moving transmit to another slice while keyed. `Refused`: the backend refuses it with `RadioControlReply::kRefusedWhileKeyed` (#7553), and TCI asks `keyedTxSliceChangeRefused()` before its route teardown moves TX back (#7589); a `split:false` is deferred while keyed and owes the finish from the refusal. Absent reads as Allowed |
| `hasSelectableMicInputs` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi` → `PhoneCwApplet::setSelectableMicInputs` | The MIC/BAL/LINE/ACC/PC list. False collapses it to PC and adopts that into TransmitModel. Icom: ❌ (the radio picks its own input) |
| `hasDownwardExpander` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi` → `PhoneApplet::setDexpVisible`; `AutomationServer` transmit snapshot | The radio has an authoritative DEXP/downward-expander command and read-back path. False hides the complete row and omits `dexp`/`dexpLevel` from automation state. Icom: ❌ until a model profile evidences and implements that full path; the IC-9700 does not borrow Flex's compander surface |
| `rxFilterWidthsHz` | empty | empty | empty | `MainWindow::applyCapabilitiesToUi` → `RxApplet::setRadioFilterWidths` **and** `VfoWidget::setRadioFilterWidths` | The RX filter widths a radio can actually reach, **narrowest first**. **Empty = continuous or unknown**, and the operator's configurable list stays in force. Icom publishes the selected slot's actual 1A 03 width plus factory defaults for the two unselected slots that CI-V cannot read, and republishes on mode, slot, or width changes. Both filter surfaces read it — the VFO grid did not, which is how the two disagreed about what the radio could do |
| `rxFilterControl` | empty | empty | empty | `MainWindow::applyCapabilitiesToUi` → `RxApplet::setRadioFilterControl` **and** `VfoWidget::setRadioFilterControl` | Stable radio-owned preset identity plus the mode's continuous width limits. Icom publishes FIL1/FIL2/FIL3 in radio order; changing the selected slot's 1A 03 width updates its tooltip/passband content without renaming or reordering the button. An empty preset list preserves the legacy width-only behavior for every other family |
| `sliceFilterControls` | empty | empty | empty | `VfoWidget::setRadioFilterControl` via `filterControlForSlice(id)`, and `RadioModel::radioFilterControl(id)` for preset selection and automation snapshots | IC-7610, IC-7760 and IC-7851 publish MAIN (slice 0) and SUB (slice 1) using each receiver's mode, DATA setting, FIL slot and addressed IF width. A slice without an entry uses `rxFilterControl`. The RX applet reads that shared field, which follows the focused receiver. |
| `hasTxFilterControls` | ✅ | ✅ | ❌ | `MainWindow::applyCapabilitiesToUi` → `PhoneApplet::setTxFilterControlsAvailable` | Independent TX low/high cutoff controls. Icom: true only for model profiles with a verified low/high edge register; false hides the complete row (including IC-9700, whose documented SSB TX bandwidth is WIDE/MID/NAR rather than independent cutoffs) |
| `txFilterLowEdgesHz` / `txFilterHighEdgesHz` | empty | empty | empty | `MainWindow::applyCapabilitiesToUi` → `PhoneApplet::setTxFilterEdges` | The discrete TX passband edges a radio can actually reach, ascending. **Empty = continuous or unknown**. Icom publishes per-model tables only where the model's own CI-V guide defines the WIDE/MID/NAR/SSB-D settings; the Phone applet steps through those values and rejects an exact typed value outside the list |
| `clientTransverters` | ❌ | ❌ | ❌ | `RadioModel::usesClientTransverters` → the `ClientTransverterSet` seam; `RadioSetupDialog` Transverters page; `MainWindow` band buttons | Optional record (`ClientTransverterSupport`, no fields), engaged when the radio keeps no transverter list and the backend is qualified for client-held ones (#6472). RadioModel translates RF↔IF for slice tunes, pan centres and the headless control targets, so the backend stays IF-native. Receive-only: `refuseKeyInReceiveOnlyMode()` refuses key-on while one is active. Icom: ✅ on single-receiver models only; the active transverter is one model-wide state, so RadioModel also ignores the record on a backend with more than one slice. Flex: ❌, its radio-held `xvtr` objects stay authoritative. HL2, ANAN: ❌ until each is shown working |
| `canReboot` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Shows the Reboot row and enables its button only while connected. Icom: ❌. The IC-705 and IC-7300MK2 offer guarded standby through explicit Disconnect. |
| `hasRadioDialLock` | ❌ | ❌ | ❌ | `RadioModel` → every `SliceModel` lock surface | Radio-authoritative global dial lock. Icom: ✅ for the profiled IC-705, IC-7300MK2, and IC-9700 `16 50` paths; front-panel/readback state fans out to RX Controls and every slice VFO |
| `hasRemoteOnControl` | ✅ | ❌ | ❌ | `RadioSetupDialog`, `RadioModel::setRemoteOnEnabled` | Shows the Remote On row and permits the corresponding radio command. Icom: ❌. |
| `canUpgradeFirmware` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Shows the Firmware Update group and its experimental-warning notice. Icom: ❌. |
| `hasSmartLink` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Shows the SmartLink certificate-management page while connected; disconnected Settings remains permissive so certificate recovery is always reachable. |
| `hasLicenseInfo` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Shows SmartSDR entitlement and licensed-version information. |
| `hasClientNetworkConfig` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Enables DHCP/static-IP writes. Unsupported backends retain a visibly disabled read-only group. |
| `hasFlexControlIntegration` | ✅ | ❌ | ❌ | `MainWindow`, `RadioSetupDialog` | Gates AetherControl, FlexControl, and their Settings deep links without branching on backend family. |
| `hasAudioCompression` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Shows the selectable SmartLink radio-audio compression group. |
| `hasSharpFilters` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Shows the radio-side sharp/low-latency filter settings page. |
| `usesVita49Transport` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Declares the family's VITA-49 transport and shows its receive-socket buffer and Network MTU controls. The MTU remains locally persisted and is sent to Flex as `client set enforce_network_mtu=1 network_mtu=…`; Icom, HL2, and Sim do not use this transport path. |
| `hasNetworkConfigurationReadback` | ✅ | ❌ | ❌ | `IcomCivBackend`, `RadioSetupDialog` | Declares that the backend can read radio-authoritative network information and gates the Network identity group. Icom is profile-driven: IC-9700 uses documented `1A 05 0139–0141` plus Network Name `0144`; IC-7300MK2 uses `0102–0104` plus `0107`; IC-705 is ❌ because its CI-V guide does not expose these WLAN settings. Network Name has dedicated session-owned model state and does not overwrite the operator-facing radio nickname. |
| `hasPrivateIpConnectionPolicy` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Shows the SmartSDR `enforce_private_ip_connections` control. Icom: ❌; having a command plane does not imply support for this Flex command. |
| `hasTuner` | ✅ | ❌ | per profile | `TransmitModel::setHasTuner` → `TxApplet` | Shared ATU matching control and Success/Byp indicators remain visible on every radio. False renders them dimmed/unavailable; true permits grey inactive or enabled active state. Icom opts in the evidenced IC-705, IC-7300MK2, IC-7300, IC-7610, and IC-785x tuner paths; IC-9700, IC-905, and unidentified models fail closed. ANAN-G2 explicitly reports false because it has no internal ATU. |
| `hasTunerMemories` | ✅ | ❌ | ❌ | `TransmitModel::setHasTunerMemories` → `TxApplet` | Independent availability for the shared MEM control, Mem indicator, and memory-only ATU menu actions. This is Flex's radio-side memory recall/database contract; an Icom `1C 01` matching path does not imply it. False keeps those shared surfaces visible but dimmed. ANAN-G2 explicitly reports false. |
| `transmitDriveControl` | `Radio` | `Radio` | `Engine` | `MainWindow::refreshRadioStateDriveAuthority` → `aethersdr/radio/state` `drive_confirmed` (#5518) | WHO OWNS the drive value `TransmitModel::rfPower()` carries. Optional record (#5262 M2), three states. `Authority::Radio` — parsed back off the wire, so confirmed radio state: Flex reads `transmit rfpower=` off status, Icom reads the CI-V level `kRfPower`. `Authority::Engine` — the host owns the register and `rfPower()` is operator intent: HL2's `setTxPower()` records the request before the transmit gate and `applyDrive()` pins the register at 0 while TX is blocked, so `rfPower()` can read 100 with no RF out; ANAN is host-modulated the same way. **Absent** — no transmitter at all, so no drive to own: Sim and RTL, which populate no `TransmitDelta::rfPower` and publish no `drive_confirmed`. Absence is the default, so a backend that says nothing claims nothing. Published ANDed with `TransmitModel::rfPowerIsFromRadio()`, so the flag describes the value in that message rather than the backend in general (Principle II). Field `tunePowerAppliesLive` (HL2, Icom): `RadioModel` routes typed `TunePower` requests with a carrier-ownership context. Each backend returns `LocalOnly` for a deferred setpoint, admits a live update only through its existing TX-operation gate, and refuses unqualified carriers; the receipt determines the unsupported-control notice. False elsewhere, where the stored TUNE setpoint reaches the backend at key-down |
| `forwardPowerRequiresSmoothing` | ✅ | ✅ | ❌ | `TxApplet::updateMeters` | Applies the established client-side PEP response only when the backend's forward-power samples require it. Icom: ✅ for native-watt profiles; ❌ for the IC-9700's already-indicated relative Po samples. The default is ❌ and every backend declares the choice explicitly |
| `nrsLevelControl` | engaged | — | — | `RadioModel::publishCapabilities` and slice creation/reclaim → `SliceModel::setNrsLevel`, `VfoWidget::setDspLevelTarget` | Existing desktop NRS request bound: 0..50 for fully identified firmware 4.3.16+, otherwise 0..100. Absence and disconnect preserve 0..100. Firmware/range updates leave radio readback unchanged and send no request; the Flex encoder also enforces the bound. No new daemon method. |
| `hasExtendedDsp` | from table | ❌ | ❌ | `RadioModel::hasExtendedDspFilters()` | NRS / RNN / NRF buttons |
| `hasProfiles` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi` | PROF applet, Profiles menu, Profile Manager, Import/Export |
| `cwProfileControl` | engaged on firmware 4.3.16+ | absent | absent | `RadioModel::requestProfile`, `RadioModel::refreshCwProfilesIfSupported`, `ProfileManagerDialog` via `ControlAvailabilityRegistry` | Optional record (#6668): the radio stores named CW profiles (`profile cw info/load/create/delete/reset`). Gates `ProfileRequest::Kind::Cw` and the Profile Manager CW tab; requires `hasProfiles` |
| `hasDaxStreams` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi` | DAX + DAX-IQ applets, Autostart DAX |
| `daxIqSampleRates` | model table | empty | empty | `RadioModel` → `DaxIqModel`, `DaxIqApplet`, `TciServer` | Discrete supported DAX IQ rates in Hz. Flex publishes 24/48/96 kHz, plus 192 kHz where its model table permits; an unidentified model has an empty list. Empty prevents IQ creation and rate commands. Saved 192 kHz intent uses 96 kHz on limited models without replacing the saved preference. TCI retains valid pre-identification negotiation and reconciles it when capabilities arrive. Icom, ANAN and RTL also leave this list empty. |
| `hasRadioSideDsp` | ✅ | ❌ | ❌ | `RadioModel::hasRadioSideDsp()` | NR/NB/ANF/NRL/ANFL/ANFT, the APD row, the WNB row |
| `hasLmsNoiseFilters` | ✅ | ❌ | ❌ | `RadioModel::hasLmsNoiseFilters()` → `VfoWidget::setHasLmsNoiseFilters` | NRL / ANFL / ANFT alone — the WDSP LMS/FFT family, a THIRD tier under `hasRadioSideDsp`. Icom: ❌ (it has NR, NB and both notches, and no register these three could reach). Keeps `hasRadioSideDsp`'s permissive-on-disconnect rule |
| `hasAudioPeakingFilter` | ✅ | ✅ | ❌ | `RadioModel::hasAudioPeakingFilter()` → `PhoneCwApplet::setHasAudioPeakingFilter` | CW audio peaking filter on the P/CW CW face. Flex: the radio's own APF (`slice set <n> apf=`/`apf_level=`). HL2: **THIS HOST** runs it — WDSP's SPCW double-pole, centred on the CW pitch and in circuit only in CW, reached through `IRadioBackend::setSliceApf`; the HL2 has no firmware DSP (`hasRadioSideDsp` ❌), so like `hasHostNoiseBlanker` this is an exception to that tier, not a tier under it. Icom: ❌ (declares `hasRadioSideDsp` for NR/NB/notch and has no APF register). The P/CW gate reads this flag alone. Permissive on disconnect so a Flex unplug does not blink the row |
| `hasManualNotch` | ❌ | ❌ | ❌ | `RadioModel::hasManualNotch()` → `VfoWidget::setHasManualNotch` | The MN button and the shared level slider re-targeted to notch POSITION. Icom: ✅ (`16 48` enable, `14 0D` position, `16 57` width). **Not** permissive on disconnect — a new button must not appear on a radio that has not claimed it. Distinct from the TNFs, which are pinned to absolute frequencies, and from the auto notch, which finds its own tone |
| `speechProcessorControl` | `PROC`, `2` | absent | absent | `RadioModel::publishCapabilities`, `MainWindow::applyCapabilitiesToUi`, the `speechProcessorCommandIssued` seam connection, `transmitCommandDeliveredThroughSeam` | Optional record (#6086): the radio has its own speech processor — Flex by its command plane, otherwise `IRadioBackend::setSpeechProcessor` must apply it, and only then is that setter called. `levelMaximum` is the level shape (NOR/DX/DX+ `0..2`, or an evidenced continuous range) and `label` the radio-native name. **Absent** presents `PROC` `0..2`, the same face as disconnected. Icom declares it on transmitting models from the profile: the IC-9700 publishes `COMP` `0..100`, the IC-7300MK2 and IC-705 `COMP` `0..10` (IC-705 from its guide, not yet validated live), the others `PROC` `0..2`; the unidentified receive-only fallback declares none. HL2 and ANAN declare none. The HL2's PROC is this host's ClientComp (`MainWindow::applySpeechProcessorToClientComp`), so without a command plane `speech_processor_*` is treated as delivered when the record is present **or** `hostModulates && canTransmit`. ANAN sets `hostModulates` but `canTransmit` is false, so nothing serves its PROC and the drop notice stands. A future host-side PROC uses that arm, not the record |
| `voxControl` | ✅ `hasDelay` | absent | absent | `MainWindow::applyCapabilitiesToUi` (`hasDelay`), the `voxCommandIssued` seam connection, `transmitCommandDeliveredThroughSeam` | Optional record (#6086), replacing `hasVoxDelay`: the radio has its own VOX — Flex by its command plane, otherwise `IRadioBackend::setVox` must apply enable and level. `hasDelay` says the hang time is applied too; false dims the VOX delay control and keeps the `vox_delay` drop notice. Icom: present on transmitting models with `hasDelay` false (`setVox` ignores the delay). RTL, ANAN and the unidentified Icom declare none |
| `txMonitorControl` | ✅ | absent | absent | the `monitorCommandIssued` seam connection, `transmitCommandDeliveredThroughSeam` | Optional record (#6086): the radio has its own SSB transmit monitor — Flex by its command plane, otherwise `IRadioBackend::setTxMonitor` must apply MON and its gain (`mon`, `mon_gain_sb`). Icom: present on transmitting models. CW monitor gain and pan have no seam setter and keep their notice everywhere |
| `lineoutControl` | ✅ | absent | absent | `RadioModel::requestRadioSetup`, `lineoutControlsAvailable` (title-bar speaker, Radio Setup Line Out row) | Optional record: the radio has its own line out. Flex encodes mixer commands below the seam. ANAN declares gain/mute setup fields and applies its native `setLineoutGain` / `setLineoutMute` verbs (speaker silence and host-side scaling). HL2, Icom, RTL and Sim declare no lineout: unsupported physical-output requests refuse explicitly. PC audio remains separate; native lineout support alone does not reroute the MIDI Master knob. |
| `txWaterfallClientFlag` (record) | absent | **engaged**, `clientPersistsFlag` ✅ | absent | `RadioModel::requestLocalShowTxInWaterfall` and `RadioModel::restoreClientShowTxInWaterfall` → `RadioCapabilities::clientPersistsShowTxInWaterfall()` | Who owns "Show TX in Waterfall" (`TransmitModel::showTxInWaterfall()`) on a radio that neither stores nor echoes it. Engaged with `clientPersistsFlag` true makes the client the owner: Radio Setup and the bridge's `txwaterfall` use `requestRadioSetup` to update the transmit model locally, the value is written per radio to `ClientDisplay.showTxInWaterfall`, and it is restored on connect. **HL2 only** (no register, no echo, stores nothing itself). Flex: absent, the radio stores and echoes the flag through its implemented setup request. Icom, ANAN, RTL and Sim: absent, no owner declared; setup and bridge requests refuse without sending or storing the value. Engaging another family is that family's declaration to make |
| `hasTransmitFrequencyCheck` | ❌ | ❌ | ❌ | `VfoWidget` and `RxApplet` through `RadioModel` | Replaces persistent REV with momentary XFC on verified radios. Icom: ✅ for IC-705 and IC-9700 (`1C 02`); radio readback/polling owns the visual state, and release always sends OFF |
| `fmTonePresentation` | Legacy | **Hidden** | Legacy | `VfoWidget`, `RxApplet` | Icom is model-profile driven: IC-705 and IC-9700 expose their documented extended CTCSS/DTCS surface; basic repeater models retain Legacy; unattested models hide tone controls. **HL2 is Hidden**: Legacy fills the tone-mode combo from `legacyFmToneModes()`, i.e. it OFFERS `ctcss_tx`, and this backend exposes no tone-encode verb — `Hl2Backend` overrides none of `setSliceFmToneMode`/`setSliceFmToneValue`/`setSliceFmToneRxValue`/`setSliceFmDtcs`, which are empty virtuals in `IRadioBackend`. The ground that holds in BOTH build configurations is that no verb is behind the control: in the default TXA build FM keys, and TXA's own CTCSS encoder (on by default in `create_txa`) is forced off by `WdspChannel::open()` rather than wired to these controls; in the phasing build (`-DAETHER_HL2_TX_TXA=OFF`) FM and NFM are on `receiveOnlyModes` and cannot key at all. Receive is untouched; what is withdrawn is a transmit-side control |
| `fmToneModes` | empty | empty | empty | `VfoWidget`, `RxApplet` | Authoritative selectable access-mode vocabulary. IC-705 and IC-9700 publish all eight states documented for each model at `16 5D`; IC-7300MK2 retains its narrower activated path |
| `fmDtcsCodes` | empty | empty | empty | `VfoWidget`, `RxApplet` | Authoritative operator-intent vocabulary for the DTCS selector. Every backend declares empty explicitly; the activated IC-705 and IC-9700 extended profiles publish the standard 104-code set. Empty means no DTCS control, never an invented default |
| `hasHostNoiseBlanker` | ❌ | ✅ | ❌ | `RadioModel::hasHostNoiseBlanker()` → `VfoWidget::setHasHostNoiseBlanker` | **THIS HOST** blanks impulse noise in the radio's IQ (WDSP ANB, ahead of the demodulator). OR'd with `hasRadioSideDsp` at the NB button, so a direct-sampling radio gets NB without claiming firmware DSP it does not have — the same exception the manual notch makes. Requires an IQ path this host demodulates: a backend fed finished audio has nothing to blank. Icom: ❌ (the radio's own blanker, under `hasRadioSideDsp`). ANAN: ✅ — the same WDSP ANB, in `AnanRxDsp`. **Not** permissive on disconnect — it can only ADD the button |
| `hasAutoRfGain` | ❌ | ✅ | ❌ | `RadioModel::hasAutoRfGain()` → `SpectrumOverlayMenu::setAutoRfGainAvailable`, and `IRadioBackend::setAutoRfGain` | The backend drives its own **receive RF gain** from an ADC-overload observation, and offers an on/off switch for it. NOT the audio AGC: this is gain ahead of every DDC, driven by converter saturation across the whole receive span, which an audio meter in one slice cannot see. HL2: ✅ — one AD9866 behind every DDC, and its overload flag rides the EP6 C&C bytes. **Off by default** — RFC #5535 approved it armed, but the shipped LNA default of +20 dB sits one dB above the baseline the loop will arm from, so default-on would refuse on every fresh connect; it waits on a trustworthy gain axis at that default. Arming in the default `bandscope` law starts the wideband gate — about 0.11 Mbit/s on the same 100BASE-T link the EP6 receivers share, which is the sort of thing this table is read for. The flag itself says only that the switch exists. **Not** permissive on disconnect — it can only ADD the Auto checkbox beside the ANT panel's RF Gain slider. Also reachable headlessly as `pan autorfgain on\|off`, because that checkbox lives in a popup the bridge's `invoke` refuses to drive while hidden |
| `hasDdcPanEdgeRolloff` | ❌ | ❌ | ❌ | `MainWindow::onConnectionStateChanged()` → `SpectrumWidget::setPanEdgeTaperEnabled()` | Real, bench-measured attenuation baked into the sampled data itself toward the extreme edges of the panadapter bandwidth — not a display artifact. True only for ANAN-G2, the first (and so far only) DDC-based backend; Flex/HL2/Sim report false since none of their receive chains have this shape. A capability flag rather than a family-string check, so a future DDC backend gets the same display-only edge crop automatically. Icom: ❌ (CI-V ships finished audio, not a decimated IQ stream with an edge to taper) |
| `panViewHold` (record) | **1.0** | **0.8** | **1.0** | `MainWindow::viewLockHoldFraction()` → `MainWindow::syncViewLockAvailability()` (`SpectrumWidget::setViewHoldFraction()` / `setViewLockAvailable()`), `MainWindow::setViewLockForPan()` | How much of the published pan span stays still while a slice tunes inside it: the window Lock view (`gui/PanViewLockPolicy.h`) can promise. `holdableSpanFraction` narrows the drag clamp, click snapping and the on-screen test to that central part; a partial window also loses a 2 Hz guard at each edge (`kHoldEdgeGuardMhz`) so rounding cannot cross the radio's own recenter test. **Absent refuses** — the button is dimmed with the reason and a lock request is turned down. HL2 declares `kUsablePassbandFraction` because `setSliceFrequency()` recenters the NCO once dial+RIT is past it; with RIT on, the held range is effectively smaller by the RIT offset. ANAN: absent — `emitPanState()` publishes center = slice. Icom: **1.0** where the scope offers SCROLL-F and Fixed (SCROLL-F pages only once the VFO is off screen), absent on the Center-only IC-7300; whether each pan holds *now* is live, on `IRadioBackend::panViewHoldChanged` → `PanadapterModel::viewHolds()` (false in Center and SCROLL-C), so a mode change costs no capability republish and two scopes are judged separately. A front-panel dial move into the outer 10% is still followed (`onScopeVfoMoved`). RTL: absent — no static fraction fits: the default full-width view has one legal center, so a slice tuned past it drags the capture, and in AM/CW the capture jumps off DC even for an on-screen tune. aetherd (remote engine): absent — whether the pan follows a tune is the engine's radio's business and v1 carries no record of it. **Permissive on disconnect** (treated as 1.0) |
| `backendPanAveraging` (record) | absent | **10 ms** | absent | `MainWindow::onConnectionStateChanged()` → `SpectrumWidget::setClientFftSmoothingEnabled()` | The backend already averages the panadapter per the operator's FFT AVG before the frame leaves it, so the widget skips its fixed client-side EMA (`SMOOTH_ALPHA`) instead of averaging twice. Engaged by ANAN (WDSP's display analyzer, `AnanPanAnalyzer`) and HL2 (`Hl2Spectrum`'s time-constant average, power domain unless the weighted toggle selects log-recursive); `msPerAverageStep` is what one FFT AVG step means (10 ms on both). Engaged by RTL too (`SpectrumTemporalAverage` in its acquisition-owned accumulator, 10 ms per step). `clientPersistsAveraging` makes the client the persistence owner for FFT AVG and Wt Avg (per-radio `ClientDisplay.fftAverages`); ✅ for RTL and HL2, false for ANAN. `averageDescription` / `weightedDescription` replace the controls' default wording where the backend's units or weighted semantics differ; RTL supplies both, others leave them empty. Icom: absent |
| `panFrameRateShaping` (record) | absent | **engaged**, `clientPersistsFrameRate` ✅ | absent | `MainWindow::clientPersistsFftFps()` → `RadioCapabilities::clientPersistsPanFrameRate()`, from `scheduleClientFftFpsSave` and `wirePanDisplayStatus` | Who keeps a pan's FFT frame rate (Display ▸ FFT FPS) where this engine paces the frames. Engaged with `clientPersistsFrameRate` true makes the client the persistence owner: the per-radio `ClientDisplay.fftFps` table is written and restored. Absent keeps a family's existing behavior, which is to store nothing. HL2 only; Flex (the radio stores and reports it), Icom, ANAN, RTL and Sim leave it absent. The save and the restore read the one accessor |
| `panWaterfallRateShaping` (record) | absent | **engaged**, `clientPersistsWaterfallRate` ✅ | **engaged**, `clientPersistsWaterfallRate` ✅ | `MainWindow::clientPersistsWaterfallRate()` → `RadioCapabilities::clientPersistsPanWaterfallRate()`, from `scheduleClientWaterfallRateSave` and `wirePanDisplayStatus` | Who keeps a pan's waterfall rate (Display ▸ Rate) where this engine paces the rows. Engaged with `clientPersistsWaterfallRate` true makes the client the persistence owner: the per-radio `ClientDisplay.waterfallRates` table is written and restored. Engaged with false, or absent, stores and restores nothing. HL2, ANAN, Icom, RTL and Sim each engage it with true, since none of them holds a line duration; Flex (the radio stores and reports it) leaves it absent. A family stops storing the rate with one edit in its own `capabilities()`. The save and the restore read the one accessor |
| `panZoomModes` (record) | ✅ radio flags | — (absent) | — (absent) | `MainWindow::refreshPanZoomControls()` and `gui/PanZoomModeGate.h` | Per-pan Band Zoom and Segment Zoom. Flex engages radio-owned `band_zoom=` / `segment_zoom=` flags. Scope-capable Icom models engage native span zoom. Where it goes follows `PanadapterModel::zoomPlacement()`, published by the backend on `IRadioBackend::panZoomPlacementChanged` (required of a native-span backend). `FitAroundCenter` (Icom Center, SCROLL-C): `MainWindow::togglePanZoomModeForPan()` picks the smallest of the Center detents in `nativeWidthsHz` (`icom::availableBandwidthsHz()`) that covers the active plan region around the radio-reported center, and sends `RadioModel::requestPanBandwidth()`. `CenterAllocation` (SCROLL-F, our Fixed): it sends `RadioModel::requestPanCenter()` with the region's midpoint and exact width, which the backend clamps to its edge window. `Unavailable` (an operator Fixed preset) and `Unknown` dim the buttons with the reason and refuse every command path through `MainWindow::nativePanZoomBlockedReason()`. The tuned frequency remains radio-owned. Capability changes, limits, scope geometry and placement refresh availability. Absent declines all button, shortcut, controller, and automation entry points through the shared gate. Other backends remain absent. |
| `hasRadioSideWaterfallAutoBlack` | ✅ | ❌ | ❌ | `MainWindow::applyRadioSideDspToPanDisplay` | The HW position of the Display ▸ Black Level button. False cycles Off ↔ SW. **Masks, never rewrites** the stored preference — see below |
| `hasRadioSideCwKeyer` | ✅ | ❌ | ❌ | `RadioModel::hasRadioSideCwKeyer()` | Status-bar text-keyer indicator and every text-send entry point. Icom: ✅ only for the verified IC-705 / IC-7300MK2 command-17 profiles |
| `hostCwKeyingControl` (record) | absent | **engaged** | absent | `RadioModel::hasHostCwTextKeyer()`, `RadioModel::hostCwTextRefusal()`, `RadioModel::hasCwTextKeyer()` | An engaged record allows the host text keyer to dispatch client-timed elements via `requestCwControl(Kind::Carrier)`. When the radio can transmit and has no native text buffer, rigctld routes `send_morse` and `stop_morse` through `HostCwTextKeyer`. Each element goes through `queueProducerCwKeyEdge` with the existing transmit gates plus a CW-mode check. A refused key-down ends the message. TCI, SmartCAT and the CWX panel still require a native text buffer. `hasCwTextKeyer()` is `hasRadioSideCwKeyer() \|\| hasHostCwTextKeyer()` (#7146), the check text-CW surfaces move to as the host engine reaches them; none reads it yet. Engaged, `RadioModel` owns one `HostCwTextEngine` per connection, installed as `CwxModel`'s route in `requestProducerCwx`, and admits `Cwx` on it |
| `cwTextKeyerName`, ranges and support flags | CWX, 5–100 WPM, progress/macros/live/modifiers | host engine: 511 chars, modifiers; no progress/stored macros/live | defaults (unused) | `MainWindow::applyCapabilitiesToUi`, CAT/TCI/rigctl/automation adapters | Shapes the shared surface without a family branch. Icom: CWK, 6–48 WPM, 30 chars, no progress/stored macros/live typing/speed modifiers; unsupported text is rejected rather than rewritten |
| `cwTextControl` | buffered text, stored macros, speed/delay/QSK, erase/clear | absent | absent | `RadioModel::dispatchCwxRequest`, `dispatchCwxText`, `finishCwxDispatch` | Desktop-only field-set record, not daemon TX permission. Flex uses the operation-fenced buffered writer; Icom retains its existing native text adapter and typed CW-speed route. ANAN/RTL also explicitly declare absence. No new backend support or delay management |
| `hasVoiceKeyer` | ✅ | ❌ | ❌ | `RadioModel::hasVoiceKeyer()` | Status-bar DVK indicator, the DVK panel, and its F1-F12 arming. ANDed *ahead of* the SmartSDR+ entitlement gate — see below |
| `hasFullDuplex` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi` | Status-bar FDX indicator |
| `hasWaveforms` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi` (Tools ▸ Waveforms… + AetherModem D-STAR tab), `MainWindow::scheduleDigitalVoiceAutoStart` | ThumbDV helper needs a SmartSDR D-STAR waveform. Flex sets true; Icom/HL2/Sim set false; ANAN/RTL inherit the `= false` default. Disconnected restores the tab. Autostart of `aether-dv-waveform` is gated on the same flag so a non-Flex connect cannot launch a helper with no Stop surface |
| `waveformEnvControl` | engaged on firmware 4.3.16+ on a platform with a Waveform Processor (not Microburst/DeepEddy/Unknown) | absent | absent | `RadioModel::requestWaveformEnv`, `RadioModel::applyWaveformEnvironment`, `waveformEnvironmentUnavailableReason` (Waveforms ▸ Environment…, `WaveformEnvironmentDialog`) | Optional record (#6947): the radio keeps a per-container environment (`waveform env K=V` / `waveform env clear` / `waveform recreate`, status `env=` + `waveform restarted`). Requires `hasWaveforms`. Unavailable = the action is dimmed with the reason |
| `ntpSourceControl` | engaged on firmware 4.3.16+ on every known model, FLEX-6000 included (FlexLib gates them on no platform; a FLEX-6300 capture is in #7127), `maxSources` = 10 | absent | absent | `RadioModel::requestNtpSource`, `RadioModel::replaceNtpSource`, `RadioModel::syncNtpSources` (the once-per-session `sub ntp_sources all`), `NtpSourcesPage::unavailableReason` (Radio Setup ▸ Time) | Optional record (#6953): the radio keeps its own NTP source list (`ntp_sources create|remove|enable|disable`, status `ntp_sources id=…`). Unavailable = the Time page stays, dimmed with the reason |
| `hasMultiClientSessions` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi` | Settings ▸ multiFLEX… |
| `alwaysUseClientSideSpots` | ❌ | ✅ | ❌ | `MainWindow_Spots.cpp`, `MainWindow_Wiring.cpp` through `SpotCommandPolicy` | Forces SpotHub and manual spots into the existing passive-local `SpotModel` instead of emitting Flex `spot add` commands. Icom: ✅ because CI-V has no compatible spot service. HL2: ✅ because it has no command plane — `RadioModel::sendCmd` drops `spot add`, so with ❌ no DX-cluster, RBN, WSJT-X, POTA or manual spot was ever drawn (N1MM and EiBi markers were always client-side). Flex and Sim remain under the existing operator Passive toggle. ANAN/RTL inherit the `= false` default and have no command plane either. |
| `hasGpsLocation` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi`, `RadioModel::hasGpsHardware`, GPS dashboard | Family/model can provide coordinates. Flex combines this with per-unit GPSDO/GNSS presence; IC-705 is ✅ from verified `23 00` |
| `hasGpsSatelliteTelemetry` | ✅ | ❌ | ❌ | `GpsLocationDialog::refreshGps` | Shows tracked/visible satellite metrics. Icom: ❌ because the IC-705 CI-V surface provides neither counts nor SNR |
| `hasGpsFrequencyReference` | ✅ | ❌ | ❌ | `MainWindow` status stack, `GpsLocationDialog::refreshGps` | Treats GPS as a 10 MHz/GPSDO reference. Icom: ❌; its receiver reports position/time and does not discipline RF |
| `hasGpsTimeConfiguration` | ❌ | ❌ | ❌ | `GpsLocationDialog::updateGpsTimeControls`, `RadioModel` GPS clock intents | Shows the radio-owned NTP client, configured server address, GPS Time Correct, and Sync Now controls. IC-705: ✅; explicit writes are read back before display |
| `hasGpsHardware` | ✅ | ❌ | ❌ | `RadioSetupDialog` | Shows the GPS page and the GPS entry under Radio › Options only when the backend declares hardware. Icom: ✅ only for the IC-705 profile; IC-9700 and IC-7300MK2 are ❌. Separate from `hasGpsLocation`: hardware presence drives the Setup page, while `hasGpsLocation` (IC-705 `23 00`) drives the live dashboard, so a future model can declare a receiver without a position readout. |
| `gpsHardwareRequiresPresence` | ✅ | ❌ | ❌ | `RadioModel::hasGpsSetupHardware` | Flex GPS hardware is optional per unit and needs live oscillator/GPS presence; fixed-profile hardware such as the IC-705 does not. |
| `hasSupplyVoltageTelemetry` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi`, `MainWindow_Wiring.cpp` (gauge registration) | PA supply-voltage readout in the status bar (hidden) and the MTR applet's Supply Voltage gauge (dimmed with a reason, via `ControlAvailabilityRegistry`) while connected to a radio that declares `false`. Icom: ✅ only when the active model profile provides a calibrated Vd curve; unprofiled models neither publish nor poll Vd/Id. ANAN: ✅ — the DC rail from High Priority status bytes 57-58 (AIN3) at 23.0/1.1 into a 5 V 12-bit ADC, measured on a G2 (536 counts = 13.68 V against a meter's 13.65 V); NOT bytes 49-50, the input the spec calls supply voltage, which fits no published scale on that radio |
| `hasPaTemperatureTelemetry` | ✅ | ✅ | ❌ | `MainWindow::applyCapabilitiesToUi` | PA-temperature gauge and °C/°F selector in Radio Vitals. Icom: ❌ until a model profile declares and implements a PA-temperature meter; the IC-9700 has no such declared telemetry |
| `hasPaCurrentTelemetry` | ❌ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi` | Calibrated PA drain-current face in Radio Vitals, used only when PA-temperature telemetry is unavailable. Icom: ✅ only for the IC-9700 profile's documented 0–20 A Id calibration. Flex remains ❌ because its PACURRENT meter is known to clip below real full-power draw. HL2: ❌ until a keyed ammeter run confirms `hl2PaCurrentAmps()`'s schematic values; `RAD:PACURRENT` and Radio Health show the reading regardless |
| `paTelemetryAudit` (record) | — (absent) | — (absent) | — (absent) | `MainWindow::applyCapabilitiesToUi` | A PROTOCOL audit of the PA telemetry the wire format can carry at all, as opposed to what a session has so far RECEIVED. ENGAGED with `temperatureAbsent` means the payload was read field by field and there is no temperature in it, so the status bar WITHDRAWS its PA temperature row instead of leaving it on `PA --°C` forever. ABSENT (the default) means NOT AUDITED and every consumer keeps its historical presentation — which is what holds Flex, HL2, Icom, Sim and RTL at today's behaviour rather than reclassifying a default `false` above as "proven absent". ANAN: engaged, because Protocol 2's whole analog payload is six fields and none is a temperature. A record and not a bool per #5262 M2, whose boolean count is frozen and shrink-only; the audit can also grow a current/supply field without a second ratchet argument |
| `adcFrontEnd` (record) | — (absent) | — (absent) | — (absent) | `RadioSetupDialog` (ANAN Front End page) | ENGAGED means the radio's session takes its receive front-end options (sample rate, ADC, dither, randomization, filter-bank bypass, the radio-speaker stream, the band-pass selection and the speaker-amp mute) from the settings the ANAN Front End page edits, so the page applies to it; the last two also apply live through the `anan`/`frontend.set` extension verb; ABSENT (the default) means no such page for that radio. No fields: the page offers all of its controls or none, so a per-control field would be a claim nothing reads (#5554); a field arrives with the consumer that leaves a control out. ANAN: engaged. A record and not a bool per #5262 M2 (the boolean count is frozen and shrink-only). NOTE the page is shown with NOTHING CONNECTED as well — most of its options take effect only at the start of a session, so a page that required a connection could never configure a first connect; the capability is what gates it once a radio IS attached |
| `frontEndOverloadObservation` (record) | — (absent) | engaged | — (absent) | `RadioResourceAdapter::publishRadioSession` (aetherd `frontEndOverload` resource) | ENGAGED means the backend observes its own receive converter and emits `frontEndOverloadChanged`, so aetherd publishes the `frontEndOverload` resource while connected and `capabilities.get` lists `frontEndOverload.read`; ABSENT (the default) means no reading exists and nothing is offered. HL2: engaged, from the pre-DDC clip flag. ANAN, Icom and RTL-SDR: absent. No fields: the resource carries the backend's classified level and its automatic gain hold. A record and not a bool per #5262 M2 (the boolean count is frozen and shrink-only) |
| `hasMainFanTelemetry` | ✅ | ❌ | ❌ | `MainWindow::applyCapabilitiesToUi` | Main Fan gauge in Radio Vitals. All current Icom models are ❌ because the backend does not publish fan-speed telemetry |
| `hostFrequencyCalibration` | ❌ | ✅ | ❌ | `RadioSetupDialog` (Calibration page), `AutomationServer::doFreqCal` | Shows the Calibration page and enables the `freqcal` bridge verb. Means "**the client** owns the frequency-error correction", not "this radio has an error" — every radio does. Flex is ❌ because it calibrates itself (`radio set cal_freq` / `pll_start`), and that surface stays in the Frequency Offset group on the Receive page. HL2 is ✅ because its 76.8 MHz NCO scale is a `localparam` in the bitstream (`radio.v` M2) and no register in the HPSDR map accepts a correction — see `docs/architecture/hl2-frequency-calibration.md` |
| `hostDroopCalibration` | ❌ | ❌ | ❌ | `RadioSetupDialog` (Droop Correction page), `AutomationServer::doDroopCal` | Shows the Droop Correction page and enables the `droopcal` bridge verb. Means "the client has measured and can correct a real DDC edge droop on this radio", not "this radio has no droop" — HL2's own DDC decimation chain looks architecturally similar and has never been characterised, so its ❌ is "not yet measured", not "known absent". ANAN: ✅ — the Saturn FPGA's DDC0 CIC/decimation chain has a real, bench-measured sin(x)/x droop near the edges of the displayed span (`AnanDroopCorrection.h`), corrected in-app via `AnanDroopCalibrator` |
| `persistsMemories` | ✅ | ❌ | ❌ | `LocalMemoryBank` engagement (#4590) | selects the active working store: native radio slots or the host database. The bank's ONE shared document lives at `radio_settings (local, '', MemoryBank)` since RFC #4603 PR 6, covered by settings backup/export; legacy `memories.json` is a frozen import source. Icom is always ❌ because its working model is the host database; model-specific Sync support is declared independently by `canRefreshMemories`. |
| `canWriteMemories` | ✅ | ❌ | ❌ | `RadioModel::memoriesWritable`, memory dialog and panadapter memory panel | Separates native ownership from mutation support. Icom's radio-side store stays read-only, while the shared AetherSDR database remains writable for Add, Import, inline edits, Remove, and Tune on every Icom model. |
| `canApplyMemories` | ✅ | ❌ | ❌ | `RadioModel::tryMemoryCommand` | True means the backend accepts its native memory-apply command. Initial Icom support is ❌ and applies recallable cached fields through the existing neutral slice setters instead of entering vendor Memory mode; split/RPS/DV/DD records are display-only. |
| `canRefreshMemories` | ❌ | ❌ | ❌ | Memory Channels dialog → `RadioModel::refreshMemories` | Explicit, button-only radio-memory snapshots. IC-7300MK2 reads 99 channels; IC-9700 reads all 297 or one selected band; IC-705 requires one selected group and reads only its 100 channels. No memory scan runs during connection. |
| `clientSettingsDomains` | empty | Tuning\|Passband\|SpanRate\|RfGain\|TxSetpoints\|Memories\|Agc\|Cw\|Receivers\|Notches | empty | `RadioStateMemory::shouldEngage` → `RadioModel::handRestoredStateToBackend` | connect-time operating-state restore + debounced capture (RFC #4603 PR 3). RTL can transfer overlapping domains to `RtlSlices` after accepted capture and successful feature ownership; see the RTL table below. Consumers re-read current capabilities for persistence and receive runtime changes through `capabilitiesChanged`: `Hl2Backend::applyRestoredState` seeds rate/freq/LNA at connect, `pushInitialState` applies restored mode+passband (reconciled with #4484 — restored as a pair, so mode and passband cannot disagree) and the start band's drive; per-band LNA/drive maps ride the extension document and follow TX-slice band changes. `Agc` (#4909) carries the mode + threshold pair as typed universal fields — FLAT, not per-band, and seeded onto EVERY receiver by `Hl2Backend::seedReceiverAgc()`, because the AGC runs in host-side WDSP and no HPSDR register can be asked what it is. Seeding runs from `connectRadio` when the connect SERIAL changes or the receivers were rebuilt from nothing — never on a plain auto-reconnect, because `handRestoredStateToBackend` re-hands the document before every connect and `buildReceivers` preserves live receiver state, so an unconditional seed flattened per-receiver AGC on each dropped link. The AGC-off level rides the same domain PER RECEIVER (`RestoredRadioState::agcOffLevels`, the `agcOffLevels` array of the `OperatingState` document): `RadioStateMemory` stores and loads it only when the backend declares `Agc` AND `hasAgcThreshold`, the same seed gives each receiver its own entry, and a document without the array restores the default of 10. ANAN declares both, with one entry per receiver, RX1 first; RTL-SDR declares neither, so it ignores it. Memories is declarative only — the bank engages on `persistsMemories` and keeps its own shared document (PR 6). `Cw` carries the keyer and sidetone surface (`RadioModel::captureClientOwnedCwState`). `Tuning` also carries the tuning step (`tuningStepHz`) where there is no command plane: `RadioModel` seeds it into each new slice and captures any slice's step change. `ReceiveOutputLevel` (ANAN today) carries the radio's own output level, seeded into both the backend and `RadioModel::lineoutGain()`. HL2 also keeps, inside its extension sub-objects, the TUNE power per band (`txSetpoints.tuneByBand`, first-set baseline `tuneDefaultPercent`, echoed to `TransmitModel` like drive), the TX output (`txSetpoints.txRoute`, `ANT` or `RF1`, absent or unknown reads ANT, #4954) and a chosen auto-RF-gain law and floor (`rfGain.autoLaw` / `autoFloorDb`). `Receivers` (HL2) is the `receivers` list: each receiver's frequency, pan centre, mode, passband, blanker, APF, NR and ANF (on and level), squelch, RIT/XIT and audio gain/pan, receiver A first; A's entry seeds A at connect and `Hl2Backend::replayRestoredSession()` reopens B.. after link-up through the operator's add path, so the receiver ceiling still applies (#5777). AGC stays flat. `Receivers` (ANAN) is the same key, positional: entry i is receiver i under HL2's names. RX1's entry holds only RIT and NR (`ritOn`, `ritHz`, `nrOn`, `nrLevel`), because its dial, mode and AGC are the document's own fields. RX2's entry adds `open`, `freqHz`, `mode`, `agcMode` and `agcThreshold`, so an RX2 open at disconnect reopens at the next connect. A radio whose RX2 was never opened keeps the one-entry array. `Notches` (HL2) is the `notches` list (centre, width, active), recreated after link-up through `createNotch()` so each comes back with a marker; the global notch bypass is not kept. Flex/Sim: no-op by empty declaration. |
| `extensionNamespaces` | `["flex"]` | `["hl2"]` | — | `RadioModel::backendDeclaresExtension` (every `invokeExtension` pre-check), `MainWindow::applyCapabilitiesToUi` (the `sim` DemoApplet gate, #5263) | Flex: amp / tuner operate/bypass/autotune verbs. HL2: `freqcal.get` / `.set` / `.set_live`, behind the `freqcal` bridge verb and the Calibration page; `hw.get` / `hw.set`, the declared HL2 variant (codec, dither bit, filter board, gateware ATU) behind the HL2 Hardware page — **no bridge verb yet**, unlike `freqcal`, so these are reachable from the dialog only. `hw.set` is PARTIAL: absent keys keep their current value. One exception is worth knowing before writing a caller — **changing `codec` re-seeds `ditherBit`**, because 0x00[11] means band volts on a bare HL2 and a loudspeaker on the two boards that carry a codec, so carrying the old value across would carry a decision about something else (`Hl2HardwareOptions::ditherBitOnCodecChange`). A caller that names `ditherBit` in the SAME call still wins — that is how you declare a board and its speaker together — which also means a caller can set `{codec: 0, ditherBit: true}` and switch on a bare HL2's band-voltage output deliberately. The dialog never sends that shape. Both `hw.get` and `hw.set` also reply with `detectedBoard`, the board the gateware's minor version names (`SQUARE SDR 2`, `SQUARE 3`, or empty), and with `codecSuggested` / `filterBoardSuggested`, true while that field holds the session's suggestion for the detected board rather than a stored choice (#6806): with nothing stored, a SQUARE SDR 2 gets `codec` SquareSDR 2 and `filterBoard` N2ADR transmit only. A suggested field is not persisted by a change to another field; naming `codec` (or `filterBoard`) in `hw.set`, even with the value already shown, stores it and ends that suggestion. `cwlead.get` / `cwlead.set` (#7245) read and set the CW edge lead, `{edgeLeadMs}` clamped to 0..100 ms, with `minMs` / `maxMs` / `defaultMs` in the reply; a setting of the computer, not of the radio, behind the HL2 Hardware page's CW Timing group, no bridge verb. Plus `bandscope.enable` (#5650), the wideband bandscope gate (endpoint `0x04`), reached **only** by the bridge's `bandscope` verb — no UI and no setting, on purpose: it is a diagnostic whose readings land in the health dialog's Converter section, uncalibrated and pre-DDC, and nothing in the app makes a decision from it. HL2 also answers `ioboard.status` (#6702), one read of the N2ADR IO board's status registers 6..9 (input pins, ATU progress, fault, firmware major), **only while connected** — refused otherwise — behind the HL2 Hardware page's **Read IO Board Status** button (on demand only) and with no bridge verb yet; a reply no board can have sent is the error "No IO board answered", not a reading (`HERMES.md`, "The IO board status read"). Icom: `["icom"]`, with PC-audio, scope, control-map, scheduler and diagnostic verbs. **#5262 M1 converted the family-string pre-checks** (PC-audio ×2, `power.wake`, the AX.25 capture dialog) onto `backendDeclaresExtension()` — the gate asks whether the backend *declares the namespace*, not whether it is that family, so a future backend answering the same verbs is not excluded by name. **Still outstanding:** the Flex accessory routes (`RadioModel.cpp:2385/2390/2399/2413`) do not pre-check at all — they gate on `if (m_backend)` and would fire `flex` verbs at whatever backend is connected. |
| `maxNotchFilters` | 1000 | 1024 | 0 | `MainWindow::applyCapabilitiesToUi`, `SpectrumWidget::setNotchCapabilities` | The sidebar `+TNF` button and the panadapter's add/remove-notch entries. **0 hides them.** Flex's figure is a UI sanity limit (neither FlexLib nor the wire declares one); HL2's is WDSP's real notch-database size |
| `notchHasDepth` | ✅ | ❌ | ❌ | `SpectrumWidget::setNotchCapabilities` | The depth submenu on a notch's right-click menu. A WDSP notch is a full null with no depth to set |
| `notchMinWidthHz` / `notchMaxWidthHz` | 10 / 6000 | 50 / 6000 | 0 / 0 | `SpectrumWidget::setNotchCapabilities` | Clamps drag-resize and the width presets. HL2's floor is set by the RX filter length and WDSP **silently widens** anything narrower, so a UI offering less draws a notch narrower than the one being heard |

### Control ranges and native meter units

The shared RX/VFO/Phone/CW surfaces consume these declarations through
`RadioModel::backendCapabilities()`, without inspecting a radio family:

- `hasAgcThreshold`, `hasAmCarrierLevel`, and `voxControl->hasDelay` disable
  controls whose setters have no native implementation. Icom reports false;
  Flex keeps all three, and HL2/ANAN retain their host AGC threshold.
- `agcModes` controls individual AGC choices. Icom exposes Slow/Med/Fast.
  Off requires native CI-V time-constant editing, which is not implemented;
  selecting it must not silently select Fast. Disabled choices are also
  rejected by the automation bridge.
- `cwSpeedMinWpm` / `cwSpeedMaxWpm` flow through
  `MainWindow::applyCapabilitiesToUi` to `PhoneCwApplet::setCwControlLimits`
  for the speed slider/editor bounds. `cwPitchMinHz` / `cwPitchMaxHz` and
  `cwPitchStepHz` also set the pitch editor bounds and button increments.
  Icom uses 6–48 WPM and 300–900 Hz; MK2 pitch steps/readback are 5 Hz.
  Other backends retain their existing ranges.
- `hasCwTune` disables MK2 audio-tone Tune in CW/CW-R, where it cannot
  produce a carrier. RadioModel updates TransmitModel on TX-slice mode/selection
  changes; both Tune starts are refused before side effects, and the UI keeps
  Stop usable while already tuning. Other profiles retain their existing policy.
- `twoToneGenerator` (record) gates the automation bridge's `txtest twotone`
  (`AutomationServer::doTxTest`). True only for `FlexBackend`, which is the sole
  consumer of `transmit set tune_mode=two_tone`; Icom's `setTune()` and the
  HL2's built-in test tone at zero offset both produce one carrier, and the
  remaining backends have no `setTune()` at all. Absent refuses the verb before
  the TX gate, so a single carrier is never recorded as two-tone/IMD evidence.
  A record rather than a bool per #5262 M2: `selectionCommand` carries the route
  and an undeclared backend reads as "not declared" rather than a confident no.
- `hasModeIndependentSquelch` keeps MK2 squelch usable in CW/data. Other
  profiles keep their existing mode rules.
  HL2 declares it FALSE explicitly: its squelch is host-side WDSP, routed by
  mode family (FM → `fmsq` on pihpsdr's map; AM/SAM/DSB/LSB/USB → the level
  squelch `amsq`, -140 + 0.7·level dBFS, measured on the radio; level 0 runs
  nothing) and CW/data have no stage, so the existing client rule
  that disables SQL there is the honest face (`WdspChannel::setSquelch`).
- `hasFmRepeaterOffset` dims offset magnitude and direction when absent.
  MK2 has split operation, but not CI-V repeater commands 0C/0D or 0F 10–12;
  its profile suppresses those reads and writes. IC-705/9700 retain them.
  The independent transmit-frequency check remains available.
  HL2 declares it FALSE: the struct defaults it TRUE, so a backend that says
  nothing CLAIMS a duplex offset, and `IRadioBackend::setSliceRepeaterOffsetDir`
  and `setSliceFmRepeaterOffset` are no-op virtuals this backend never
  overrides. The offset spin and the simplex button moved a number that reached
  nothing.
- `alcMeterUnit` selects the native ALC gauge: Icom percent, otherwise the
  existing dBFS scale. The legacy normalized `swAlc` signal remains for TCI;
  GUI and automation consume native `alcValue`/`alcUnit` instead.
- `compressionMaximumDb` is 30 dB for MK2 and retains 25 dB elsewhere. MK2
  calibration uses its official raw 0/130/210 points for 0/15/30 dB.

TX bandwidth still uses each model's own CI-V profile and radio readback.
For both supported profiles (MK2 and IC-705), the high nibble indexes the high
edge and the low nibble indexes the low edge. MK2 data TBW 100–2900 Hz is
`1A 05 00 17 30`; the SET item is model-specific and must not be borrowed.
The MK2 additionally polls CW pitch/speed, squelch and the active TBW item
every three seconds. These reads reconcile front-panel changes independently
of command confirmations; other model polling profiles are unchanged.

### RTL-SDR experimental profile

RTL-SDR is receive-only and mostly inherits the false/empty capability
defaults. Its non-default declarations are kept separately so adding the
experimental family does not duplicate or stale the main cross-family table.

| Field | RTL-SDR value | Effect |
|---|---|---|
| `family` / `model` / `manufacturer` | `"rtl"` / USB product / USB vendor (fallback `"Realtek"`) | Identifies the local device in the shared radio model and status bar |
| `tuningMinHz` / `tuningMaxHz` | 24 kHz / 1.766 GHz | Bounds tune requests; frequencies below 24 MHz select Q-branch direct sampling |
| `sampleRatesHz` | 225001, 250000, 300000, 1000000, 1536000, 1843200, 2000000, 2400000, 3000000 | Publishes only legal `librtlsdr` detents |
| `panSpanModel` | false / false | Center and span crop genuine FFT bins inside accepted capture; neither changes hardware rate nor receiver RF |
| `receivePanCenterControl` / `receivePanBandwidthControl` | engine; capture-clamped center / sixteen-bin floor through usable capture span | Backend reports the actual quantized geometry; existing receive-control authority checks still apply |
| `receiveCapturePlacement` | 48 kHz when an accepted FM/FM-N receiver exists | Capability-gated explicit whole-set DC placement, keeping absolute receiver RF |
| `canTransmit` / `txPowerMaxWatts` / `hostModulates` | false / 0 / false | Fails closed on every transmit path and never opens the microphone |
| `maxSlices` / `maxPanadapters` | 1 / 1 | Current qualified admission remains one; FM/FMN use the prepared 48 kHz receiver pipeline, other modes the exclusive legacy DDC |
| `persistsMemories` / `hasSupplyVoltageTelemetry` / `hasMultiClientSessions` | false / false / false | Avoids fabricating radio-side services or telemetry |
| `clientSettingsDomains` | Before feature claim: Tuning\|Passband\|SpanRate\|RfGain\|Memories; after claim: RtlSlices\|RfGain\|Memories | `RtlSlices` owns accepted capture and stable receiver documents. Successful ownership activation emits `capabilitiesChanged`; generic overlapping writes are suppressed. Before any accepted capture, even disconnect flush refuses speculative persistence. The shared hooks and runtime cutover were ratified as RTL-owned in [the #5924 ruling](https://github.com/aethersdr/AetherSDR/pull/5924#issuecomment-5787852269); a second backend must justify adoption separately. |
| `extensionNamespaces` | `["rtl"]` | Declares gain, PPM, direct-sampling, offset-tuning, and sample-rate controls |

`MainWindow::applyCapabilitiesToUi()` is the single fan-out for UI visibility. It
is bound to `RadioModel::capabilitiesChanged`, which fires on both connection
edges and on any mid-session revision by the backend. Add a capability by adding
one owning call there — not another connect-time lambda. With several flags in
play, scattered lambdas are how two callers end up both driving one widget's
`setVisible()` and whichever fires last wins.

### `hostModulates` vs `takesTxAudioOverSeam`

They look like one question and are two, and conflating them cost a working
transmitter on the Icom bring-up. `hostModulates` asks **who runs the
modulator**; `takesTxAudioOverSeam` asks **how transmit audio reaches the
radio**. There are three cases, not two:

| | modulator | audio route | `hostModulates` | `takesTxAudioOverSeam` |
|---|---|---|---|---|
| Flex | radio | DAX / VITA-49 | ❌ | ❌ |
| HL2 | host | the seam | ✅ | ✅ |
| Icom | radio | the seam | ❌ | ✅ |

`AudioEngine` gated its entire transmit chain on the first flag, and
`MainWindow_Session` gated capture, the TX stream and the PC-audio lock on it
too. An Icom therefore captured nothing, processed nothing and keyed with no
modulation at all, while TCI's transmit path asked for a DAX stream and failed
with "this radio has no command plane". Everything about the AUDIO now keys off
the second flag; `hostModulates` keeps only the questions that are genuinely
about the modulator.

### `hasRadioSideDsp` is three claims, not one

It began as one flag meaning "the radio runs its own receive DSP", and grew a
second meaning nobody wrote down: "the radio runs *FlexRadio's particular set*
of it". Those came apart the moment a second radio-side family arrived.

An IC-705 is emphatically the first and not the second. It has noise reduction
(`16 40`), a noise blanker (`16 22`), an auto notch (`16 41`) and a manual notch
(`16 48`) — and nothing resembling NRL, ANFL or ANFT, which are WDSP LMS/FFT
filters. Declaring `hasRadioSideDsp` on it therefore lit up three buttons whose
intents reach no register on that radio: the HERMES §17 shape, where the control
moves, the setting persists and the audio never changes.

So the claim is now tiered, and each tier has its own disconnected rule:

| Flag | Means | Disconnected |
|---|---|---|
| `hasRadioSideDsp` | the radio runs its own RX DSP at all | permissive (assume present) |
| `hasLmsNoiseFilters` | ...and it has the WDSP LMS/FFT family | permissive — NRL/ANFL/ANFT predate the flag, and hiding them on a Flex the moment it disconnects would be a regression, not an honesty gain |
| `hasAudioPeakingFilter` | it has a CW audio peaking filter — the radio's (Flex `slice set <n> apf=`) or this host's (HL2, WDSP) | permissive — APF already ships on the DSP tab; hiding the P/CW row on a Flex unplug would blink a control the operator still has |
| `hasManualNotch` | it has one operator-placed in-passband notch | **not** permissive — MN is a new button, and a permissive default would show it on every radio in the window before a backend reports, including the Flexes that notch with TNFs instead |
| `hasHostNoiseBlanker` | **this host** blanks impulses in the radio's IQ, whatever the radio's own DSP does | **not** permissive — it only ever ADDs the NB button, so a permissive default would show NB on a radio claiming neither capability |
| `hasAutoRfGain` | the backend drives its own RF gain from converter saturation | **not** permissive — same rule: it only ever ADDs the Auto checkbox, and a control that moves the operator's gain must not appear on a family that never claimed it |

`hasExtendedDsp` is a fourth, orthogonal tier (the 8000-series NRS/RNN/NRF).

### What `hasRadioSideDsp` must never hide

The host-side equivalents are *not* gated on it, and must not be: the AetherDSP
noise modules (NR2/NR4/MNR/BNR/DFNR/RN2) and the Aetherial RX/TX EQ tiles
(`ceq` / `ceq-rx`). On a radio reporting `hasRadioSideDsp = false` those are the
**only** audio DSP the operator has, so gating them would leave nothing at all.

The test for whether a control belongs behind this flag is whether its only
effect is to emit a verb the radio's firmware executes.

**The `EQ` applet used to be behind this flag and no longer is.** It looked like
it belonged: `EqualizerModel` emits `eq RXsc` / `eq TXsc`, which reach nothing
without a Flex command plane, so the applet passed the test above. But the test
asks about the CONTROL, and the conclusion was drawn about the COMMANDS. The
equalizer those eight sliders ask for exists on every family — `ClientEq` is
already in both audio paths — so `MainWindow::wireHostModulatedVoiceChain()`
maps the octave bands onto it for any backend without a Flex command plane, and
the applet is now unconditionally visible. Hiding it was removing a working
control rather than an empty one.

The same correction applies to the other Flex-shaped voice controls, none of
which are capability-gated: PROC and its NOR/DX/DX+ level drive `ClientComp`,
and the Phone applet's TX low-cut/high-cut reaches a host modulator through
`IRadioBackend::setTxFilter`.

**NB is now the same correction applied to the receive side.** The button used
to be gated on `hasRadioSideDsp` alongside NR and ANF, on the reasoning that
`SliceModel::setNb` emits `slice set N nb=` and that wire text reaches nothing
without a Flex command plane. True of the COMMAND; wrong about the CONTROL. On a
direct-sampling backend the blanker the operator is asking for runs on **this
host** — WDSP's ANB on the raw IQ, ahead of the demodulator, which is the only
place an impulse can still be blanked before the bandpass smears it — so hiding
NB removed a working control. `hasHostNoiseBlanker` is what a backend claims to
say so, and `VfoWidget::applyRadioSideDspVisibility()` ORs it with
`hasRadioSideDsp` rather than replacing it, because on a Flex the blanker really
is the radio's.

NR and ANF stay hidden on such a radio, and the asymmetry is honest rather than
an oversight: WDSP has the stages (`anr`, `emnr`, `anf`) and nothing wires them
up yet. They become visible when they do something, not when they could.

Two consequences worth knowing. The graphic EQ and the compressor write into the
**same** `ClientEq`/`ClientComp` objects the Aetherial strip edits, so the two
surfaces are two views of one object — moving a graphic-EQ slider replaces the
strip's band layout in slots 0..7, and toggling the strip's compressor lights
PROC. And on Flex both mappings are skipped, so one slider movement never
equalizes or compresses twice.

**Which surface may write is its own question, and it is not a capability.**
`core/HostVoiceChainPolicy.h` answers it, because the family check alone gets it
wrong in both directions:

- `EqualizerModel` and `TransmitModel` have no persistence — their state arrives
  from a Flex `eq` / `transmit` status or from an operator move — while
  `ClientEq` and `ClientComp` *do* persist. So at a connect edge the Flex-shaped
  models sit at their construction defaults (eight bands at 0 dB, every enable
  false), and re-pushing them writes those defaults over the operator's saved
  audio chain.
- `hostModulates` is false for a Flex, so a plain Flex connect reaches the
  family-swap unwind too. Disabling the shared objects there switches off the
  operator's own Aetherial RX EQ, TX EQ and compressor on a session that never
  went near a host-modulating backend — the gating this document says must not
  happen, arriving by the back door.

Both predicates therefore turn on whether the operator has actually moved one of
the Flex-shaped controls in this process.
`tests/host_voice_chain_policy_test.cpp` pins the truth table.

### The status-bar row: DIMMED, not hidden — and what stays

> **Superseded 2026-09-12 (#5262 M3a).** This section previously argued for
> hiding. The maintainer ruling reverses it: individual controls are never
> hidden per radio — they dim with a reason, and hiding survives only at applet
> granularity for a cohesive radio-specific cluster. A hidden control is not
> announced to a screen reader, so it tells a blind operator nothing at all.
> The doctrine, the two theme tokens and the accessible-description requirement
> are in `docs/style/theme-style-guide.md` §"Three-state controls"; the
> mechanism is `ControlAvailabilityRegistry`. The migration of the remaining
> hide sites is M3b, scheduled after M4's conversion so gates and visuals change
> once.

`CWX`, `DVK` and `FDX` are three labels in the status bar whose entire
implementation is a verb the radio's firmware executes: `cwx …`, `dvk …`,
`radio set full_duplex_enabled=`. They pass the `hasRadioSideDsp` test above,
but each got its own flag rather than riding that one — a family could plausibly
have a voice keyer without full duplex, and merging them would make the first
such backend a rewrite.

They are **hidden**, not disabled. A greyed-out control says "not right now";
these are "not on this radio, ever", and permanently dim labels read as a fault
the operator can go looking for.

Three things do **not** move with them:

- **ASR (Copy Assist)** sits in the same row and is host-side. `AsrAudioTap`
  subscribes to `AudioEngine::receivePresentationPostDspAudioReady` (or
  `receivePresentationPreDspAudioReady`, operator's choice) and whisper
  runs on this machine, so it works on every family. Gating it would remove a
  working control — the `EQ`-applet mistake above, one row over.
- **TNF**, and its `+TNF` sibling in the pan overlay menu. `tnf create/remove/
  set` and `sub tnf all` are Flex command-plane verbs, so by the test above TNF
  looks like a fourth member of this group — and it was written as one before
  being pulled back out. It stays ungated because the control is about to stop
  being empty: a host-side notch is landing and these are the surfaces it will
  drive. Gating it now would mean deleting the control and putting it straight
  back, which is precisely the round trip the `EQ` applet already made. If that
  notch does not land, reconsider this — but reconsider it as "is the control
  still empty", not as "is this a Flex feature".
- **CW itself.** A radio with `hasRadioSideCwKeyer = false` still transmits CW
  from a key, a paddle or the host keying path. What it lacks is a text buffer.

The **shortcuts** need the flag too, not just the buttons. The keyer F1-F12 keys
are `ApplicationShortcut`s that stay armed whether or not their button is on
screen, so `updateKeyerAvailability()` ANDs both capabilities into the same
availability that drives the enabled state and the panel auto-hide. Without
that, an HL2 in CW keeps F1-F12 firing `cwx send` into a backend with no such
verb.

And the buttons are not the last of it. `cwx` has four entry points that never
touch the status bar at all, so both keyer capabilities are read through
`RadioModel::hasRadioSideCwKeyer()` / `hasVoiceKeyer()` — which carry the
permissive disconnected rule themselves — rather than inline at each site:

| Surface | Where | On a radio that declares false |
|---|---|---|
| FlexControl / Ulanzi `CwxF1`..`CwxF12` macro action | `MainWindow::applyFlexControlAction` | Ignored, logged under `aether.cw`. The binding stays assignable — it is operator-scoped and outlives any one radio |
| MQTT `aethersdr/cw/transmit` | `MainWindow::wireSpotSubsystem` | Ignored, `qCWarning(lcMqtt)` |
| TCI `cw_msg`, `cw_macros`, `cw_macros_stop` | `TciProtocol` | Ignored, `qCWarning(lcCat)`. Checked inside the queued lambda, on the model's thread — the TCI socket thread must not read `RadioModel` |
| Automation bridge `cwx send\|speed\|stop` | `AutomationServer::doCwx` | Returns an error rather than `ok:true`, so a caller polling `get_state cwx` has something to blame |
| rigctl `send_morse` / `b`, `stop_morse` | `RigctlProtocol` | `RPRT -11` (RIG_ENAVAIL) instead of `RPRT 0` — Not1MM/N1MM must not be told a contest exchange went out |
| SmartCAT (Kenwood) `KY` | `SmartCatProtocol::cmdKY` | `?;` for both set and query; the query would otherwise answer `KY0;` "buffer empty" forever |

The two CAT surfaces read the accessor SYNCHRONOUSLY, on their own socket
thread — the same direct-read posture those files already take for
`isConnected()` / `cwxActive()`, and the only way to answer a protocol that
wants a return code. Only the mutation takes the queued hop to the model thread.

An `ok` for work that never happens is the same defect as a permanently dim
button, one plane over.

`hasVoiceKeyer` is evaluated **ahead of** `DvkAvailabilityGate`'s SmartSDR+
entitlement check, and the ordering is load-bearing. That gate fails *open* when
the entitlement is unknown (#4210 — the radio must say no before the UI does),
which is right for a Flex mid-handshake and would otherwise leave a live DVK
button on every radio that never reports a license at all. "Is this radio
licensed for the feature" is a question only a radio that *has* the feature can
be asked.

### What `hasRadioSideWaterfallAutoBlack` must never hide

The same rule one plane over. `SW` — the client-side noise-floor estimate — is
not gated on it and must not be: on a radio reporting false it is the only
automatic waterfall floor the operator has, and hiding it would leave only the
manual slider.

The flag is deliberately separate from `hasRadioSideDsp` rather than riding on
it. Both describe work the radio does instead of this host, but one is audio DSP
driven by command-plane verbs and the other is a display-plane computation
embedded in the waterfall stream. A backend could plausibly have either without
the other, and merging them would make the first such backend a rewrite.

### A gate masks; it must not write through

`DisplayWfAutoBlackRadioSide` is the operator's **intent**, and the capability
decides what is **in effect**. `SpectrumWidget` exposes both —
`wfAutoBlackRadioSide()` for the intent, `effectiveWfAutoBlackRadioSide()` for
intent ∧ capability — and only a deliberate operator action reaches the setter
that persists.

The first implementation coerced the mode and let the normal change signals fire,
which reach `setWfAutoBlackRadioSide()` and write AppSettings. Connecting an HL2
once then destroyed a Flex user's stored HW preference for good. **Rule 2 above
implies this generally:** a gate that persists its coercion cannot restore
anything, so no capability gate may write through to settings.

Note the related gap this exposes, deliberately *not* fixed here: display
settings are flat `AppSettings` keys scoped by pan index only
(`SpectrumWidget::settingsKey`), so two radios share one preference. The mask is
what keeps that from doing damage today — nothing writes through it — but the
underlying state is still radio-scoped state living in a flat key.

The answer is **not** to mangle the family into the key string. `AGENTS.md`
§*"Radio-Scoped Feature Documents (`radio_settings`)"* (RFC #4603) is explicit
that radio-scoped configuration does not go in flat keys: it goes in a versioned
JSON feature document addressed by `RadioModel::settingsScope()`, read back
through `scope.feature(...)` at use time. `MainWindow::rfGainSettingsKey` is a
pre-#4603 precedent and should not be copied into new work.

That also dissolves the objection that used to be recorded here — that
`SpectrumWidget` loads its settings at construction, before any backend has
reported a family, so it cannot build a family-scoped key. A feature document is
read at use time, not baked into a key at construction, so the ordering problem
does not arise. It is still its own change, and it applies to more than this one
control.

### The display scale: who owns it, and whether its numbers mean anything

Two separate questions that both land on the vertical axis of the panadapter,
and conflating them would hide one of them.

| Field | Flex | HL2 | Icom | ANAN | Question it answers |
|---|:--:|:--:|:--:|:--:|---|
| `radioOwnsDbmScale` | ✅ (default) | ❌ | ❌ | ❌ | Will the radio adopt a dBm range sent to it and report it back? |
| `dbmAxisIsCalibrated()` (`panAmplitude->calibratedDbm`) | ✅ (absent) | ❌ | ✅ (absent) | ❌ | Do the numbers on that axis mean absolute dBm at the antenna? |
| `panBinsAbsolute()` (`panAmplitude->binsAbsolute`) | ❌ (absent) | ✅ | ❌ (absent) | ✅ | Do the spectrum bins hold still while the reference level moves? |
| `clientPersistsDbmRange()` (`panAmplitude->clientPersistsDbmRange`, with `binsAbsolute`) | ❌ (absent) | ✅ | ❌ (absent) | ❌ (declared false) | May the client store and restore the dBm range the operator sets? RTL: ❌ (declared false). Sim: ❌ (absent) |
| `squelchLevelScale` | −160 + 1·L, eligible voice modes, display Auto SQL | −119 + 0.7·L, AM/SAM/DSB/LSB/USB, no Auto SQL | IC-7300MK2: −194.8 + 1.49·L on the pan, USB/LSB/CW/CWU/CWL/AM/DIGU/DIGL, no Auto SQL (measured, #6180); Flex's for every other Icom | Flex's (no measured map) | Where does squelch level L open, on this axis? |
| `squelchGateModes` | ❌ (empty) | FM (WDSP `fmsq`, read back per block) | ❌ (empty) | ❌ (empty: no squelch wired) | In which modes does the backend report whether its squelch gate is open (`SliceDelta::squelchGate`)? RTL, Sim: ❌ (empty) |

**`squelchLevelScale` draws the SQL line and drives Auto SQL** (#6092).
The demo keeps Flex's scale. RTL-SDR publishes its own gate, −120 + 1.2·L dBFS/2048-bin in FM/FM-N, with engine-owned Auto and no display line (see Native squelch above). For display-driven Auto, an absent record or an unlisted mode means no line, and the SQL button
skips Auto with the reason on its accessible description. The HL2 offset is
amsq's −140 + 0.7·L dBFS map, referred to the LNA at −12 dB
(`Hl2DbReference::levelSquelchOffsetDb`), plus the pan's LNA offset, plus the
+6.02 dB a steady carrier reads on `Hl2Spectrum`; the LNA terms cancel. At the
default +20 dB LNA the gate is −108 + 0.7·L dBFS: on8st's no-signal input held
it open up to level 49 and his test carrier up to level 54, so at that gain the
working range is a few steps around 50. Lower opens on noise; higher needs a
stronger signal than his carrier. Auto
SQL stays off on the HL2 because amsq reads passband-limited magnitude before
the AGC (`RXA.c` `xamsqcap` after `xnbp(nbp0)`), while the pan floor is per
bin: a pan-derived floor would need both the filter width and the bin width.

The IC-7300MK2's record is its S-meter squelch measured on the pan (#6180):
`14 03` searched for the lowest value at which `15 01` reads closed, against
steady carriers' pan peaks, gives −195.1 + 0.584·raw dBm. That is in the
pan's dBm, which for Icom is `ScopeCalibration`'s uncalibrated estimate, so a
pan calibration must move this record with it. It holds with the preamp on and
for any front end below S9; strong carriers (S9 and up) with the preamp off or
ATT in sit 6–10 dB under the line, so it reads high there. FM noise squelch and
WFM have no line. No Auto SQL: the gate reads passband power on the S-meter,
and the Icom pan's per-bin floor sits below it and often clips at −140.

**`panBinsAbsolute()` is consumed too: as the second term of ONE gate, and as
the unit of a waterfall row.**
`noiseFloorAutoAdjustAllowed(radioOwnsDbmScale, panBinsAbsolute)` in
`core/backends/NoiseFloorAutoAdjustGate.h` is an OR: a real echo from the radio
ends the auto-floor loop by confirmation, absolute bins end it by giving it a
fixed target, and either alone is enough. `SpectrumWidget::applyNoiseFloorAutoAdjust`
and the auto-floor branch of `dbmRangeChangeRequested` both call it, so the
widget and its backstop cannot drift apart.
`SpectrumWidget::updateWaterfallRow` passes the same flag to
`WaterfallImpulseBlanker::decide` as the row kind, because such a backend's
waterfall row is its pan frame: NB Blank tests a ratio on a Flex tile and a dB
margin on an absolute dB row (dBFS under a dBm label). The other three
`radioOwnsDbmScale` gates below are about whether a range can be **sent** and
stay on the echo alone. HL2, ANAN and RTL-SDR declare `binsAbsolute = true`,
each quoting the expression that produces its bins; ANAN is the one whose loop
this turned back on.

**`clientPersistsDbmRange()` is who remembers the range.**
`MainWindow::clientOwnsPanDbmRange()` reads it for
`adoptClientOwnedDbmRange` (the operator's range goes into the pan model and
the per-radio `ClientDisplay.dbmRanges` table) and for
`restoreClientOwnedDbmRange`, so the save and the restore cannot disagree. It is
a declaration, separate from `binsAbsolute`: ANAN and RTL-SDR have absolute bins
and declare no owner. The accessor also requires `binsAbsolute`, because the
adopt writes the range into the pan model, which scales the bins of a radio
whose bins are relative.

**The manual Black Level reads it as the row's unit too.** A backend with no
waterfall plane of its own sends its pan frame on as the row
(`RadioModel::onBackendSpectrumFrame`), so the row is the pan's absolute dB
(dBFS under a dBm label), where a Flex tile is intensity (about 96..120). The
manual Black Level (button on Off) is a threshold in the row's unit. The widget
holds no record of where a row came from, so
`SpectrumWidget::intensityToWaterfallLevel` reads `binsAbsolute` as a proxy for
it and passes it to `WaterfallLevelMap::level` as `rowsAreAbsoluteDb`: false
keeps the tile law `160 - level`, true takes `-60 dB - level`. SW and HW do not
read the flag.

The proxy holds for HL2, ANAN and RTL-SDR. It does not hold for Icom or the
Demo: `IcomCivBackend` (scope rows through `toDbm`) and `SimBackend`
(`SimSignalSource`, floor -120) send dB rows down the same path and declare no
`binsAbsolute`, so Off on either keeps the tile law and draws every row black,
and NB Blank keeps its tile ratio test, which never fires on a dB row.

**The drop notice for Black Level and WtrFall Gain follows the same flag.**
Without a command plane, `RadioModel::setWaterfallBlackLevelFor` withholds the
Flex text only where `panBinsAbsolute()` is true, so on Icom the slider that
draws nothing still raises the notice. `setWaterfallColorGainFor` withholds it
where auto black is on or `panBinsAbsolute()` is true: with manual black on any
other row every row is black, whatever the gain.

**The HL2 declares `false`.** It cannot be commanded a dBm range: with the
default `true`, a scale drag or strip click dispatched a `LevelRange` request
that the HL2's `panDisplayControl` refuses as Unsupported, raising a notice for a
range that was applied and saved locally anyway. Its auto-floor loop does not
depend on the flag: `binsAbsolute` keeps `noiseFloorAutoAdjustAllowed()` open
(bench run d101 measured it settling). The `c.radioOwnsDbmScale = false` sites
are `Hl2Backend`, `IcomCivBackend` and `AnanBackend`;
`tests/hl2_pan_limits_declaration_test.cpp` pins the HL2's.

**`radioOwnsDbmScale` is consumed**, and a backend declaring `false` changes
behaviour at four gates plus two fan-out sites:

| Site | What `false` does |
|---|---|
| `SpectrumWidget::applyNoiseFloorAutoAdjust` | Early return only when the bins are also not absolute (`noiseFloorAutoAdjustAllowed`, an OR): stops the runaway on Icom, where `m_refLevel` is local and would keep marching; a no-op on HL2, ANAN and RTL |
| `sendDbmRangeCommand` (`MainWindow_Wiring.cpp`) | Backstop: no dBm range leaves for the radio, whichever caller asked |
| `radioDbmHeadroomRecoveryRequested` handler | Return — the second ratchet source; gating `dbmRangeChangeRequested` alone did not stop it |
| `dbmRangeChangeRequested`, auto-floor branch | Re-seeds the widget from the pan's real range instead of commanding one |
| `dbmRangeDragFinished` | A hand drag still moves the LOCAL scale, but skips the handshake and the command |
| `MainWindow::applyCapabilitiesToUi`, and the per-pane wiring for a pane added after connect | Pushes the value into every `SpectrumWidget`, restoring the permissive default on disconnect (`!connected \|\| caps.radioOwnsDbmScale`) per rule 2 above |

The flag is about a **command plane**, not about a measurement. The auto-floor
loop is built on an echo: the widget moves its reference level, sends
`display pan set <id> min_dbm=… max_dbm=…`, and waits for the radio to confirm
before moving again. `FlexBackend` is the only reader of `min_dbm` in the tree,
and `RadioModel::sendCmd` drops the text at `hasCommandPlane()` for every
backend but Flex and Sim. So on the HL2 the request cannot arrive and the
confirmation cannot come back — which is what `false` states.

What that declaration does **not** state is that the 24 dB/s ratchet
`RadioCapabilities.h` describes was observed on an HL2. It was not, and the two
radios differ in the way that decides it: an Icom's scope bins are decoded
against the **commanded** range, so a dropped command leaves the measurement
stale and the loop cannot converge, while `RadioModel::onBackendSpectrumFrame`
passes the HL2's absolute float dBFS bins through untouched and
`SpectrumWidget::estimateNoiseFloorDbm` reads them directly — an input that does
not move with `m_refLevel`. The declaration rests on the source fact (there is no
echo to wait for); the runtime question is open.

**The auto-floor gate no longer rests on this flag alone.** It once turned the
noise-floor auto-adjust off for every backend declaring `false`, which is wrong
for a raw-IQ backend whose local auto-floor is the only one it has. That split
has happened through `panBinsAbsolute`: `noiseFloorAutoAdjustAllowed()`
(`NoiseFloorAutoAdjustGate.h`) keeps the loop open when the bins are absolute.

**The calibration claim is declared and nothing reads it yet.** It is the
second question: an HL2's axis is dBFS wearing a dBm label, because nothing on
the board reports what 0 dBFS is worth at the antenna and no HL2 oracle states a
figure for it. `Hl2Backend` reads the declaration off
`Hl2DbReference::isCalibrated()` rather than hardcoding it, so a per-unit
`fullScaleDbm` measured later moves the capability with it. The values stay
internally consistent — a 3 dB stronger signal reads 3 dB higher — so what the
`false` denies is comparison: no spot level, no cross-station claim, no absolute
threshold.

It is **not a bool**. It is a field of `PanAmplitudeModel`, held as
`std::optional<PanAmplitudeModel> panAmplitude`, and read through
`RadioCapabilities::dbmAxisIsCalibrated()`. Absent means *no backend has been
read on the question*, which is not the same as "no" — the distinction a bool
cannot carry, and the reason #5262 M2 asks for a record. The accessor exists
because absence has to fall to the **legacy** answer (`true`): every backend
predating the field labelled its axis dBm and was consumed as though it meant
it, so answering `false` for an unread backend would silently restate a claim
about radios nobody has looked at.

`panBinsAbsolute()` reads the *other* field of the same record and falls the
**opposite** way on the same absent value — undeclared is not "absolute". Two
opposite defaults on one record is precisely why neither is unwrapped at a call
site.

Flex and Icom leave the record absent and keep the legacy `✅` above; that is an
unexamined default, not a finding, and it is exactly the trap rule 1 names,
sitting in the tree. ANAN and RTL-SDR no longer inherit it: both are raw-IQ
paths, both have now been read, and both declare `calibratedDbm = false` with
the bin expression quoted in their own `capabilities()`.

### The panadapter span is a hardware property on a raw-IQ radio

| Field | Flex | HL2 | RTL | Question it answers |
|---|:--:|:--:|:--:|---|
| `panSpanModel->followsSampleRate` | — (absent) | ✅ | ❌ | Is `sampleRatesHz` the complete set of spans, floor included? |
| `panSpanModel->radioWide` | — (absent) | ✅ | ❌ | Does changing one pan's span change every receiver's? |

Both live in one `std::optional<PanSpanModel> panSpanModel`. Absent is *not* a
pair of `false`s: it means no backend has been read, and a client that needs the
distinction checks `has_value()` before the fields.

`followsSampleRate` is declared and nothing reads it yet — the behaviour it
describes is already implemented, by `Hl2Backend::applyPanBandwidth` snapping
through `nearestIqSampleRateHz` and by `panBandwidthLimitsChanged` clamping the
zoom control. What was missing was the **claim**, so a client had no way to ask.

`radioWide` has one consumer (#5750): `MainWindow::syncPanSpanControlPlacement`
keeps the −/+ span pair **live** on one pane when it is true — the pane holding
the TX slice, else the first docked pane in layout order — saying the span is
shared, and **dims** it on every other pane with the reason in the tooltip and
the accessible description (dimmed, never hidden). It leaves every pane its own
live pair when it is false or the record is absent. The decision is `gui/PanSpanControlGate.h`, pinned in
`tests/hl2_pan_limits_declaration_test.cpp` against the HL2's own declaration.

RTL declares both false: its display crops the already captured FFT, so zooming
does not request another sample rate. `panBandwidthLimitsChanged` reports the
actual display limits.

On the HL2 the pan span *is* the DDC sample rate, so `sampleRatesHz` is not a
list of stream rates that happens to exist alongside a span control: it is every
span the radio can deliver, and its first entry (48 kHz) is a floor rather than a
default. A narrower window would need samples the DDC never sent. One array in
`Hl2Backend.h`, `kIqSampleRatesHz`, is simultaneously the capability, the zoom
clamp and the snap target, and `tests/hl2_pan_limits_declaration_test.cpp`
asserts the capability against that array rather than a copy of its values.

`panSpanModel->radioWide` is why `receivePanBandwidthControl` is `nullopt` on a radio
that plainly does change its span: `MetisProtocol::ccConfig` packs one
`SampleRate` into C1[1:0] for the whole board, so the control is real but
radio-wide. Publishing it as a per-pan authority would let an operator narrow one
window and silently retune the other three. The same shared budget is why
`Hl2Backend::receiverCeiling()` falls as the span widens.

Upstream RFC #5223 (display-side crop: show a sub-window of a delivered span at
full bin resolution) would change what the **display** shows. It would not change
what the radio can deliver, which is what these two fields declare.

## Previously bypassed, now reconciled

`maxSlices` / `maxPanadapters` sat here for weeks: declared by every backend
and read by nothing — `RadioModel::maxSlices()` resolved the model-**name**
table, so an HL2 declaring `maxSlices = 1` was ignored and its limit came
from whatever the string `"Hermes-Lite 2"` happened to resolve to (the same
bypass `hasExtendedDsp` once had). **#4545 reconciled them**: both accessors
now prefer the connected non-Flex backend's declaration (`RadioModel.h`,
`maxSlices()` / `maxPanadapters()`). Their fallback paths differ:
`maxSlices()` returns `m_maxSlices`, seeded from the FlexLib model table,
revisable by live Flex `slices=N` status, and retained across disconnect
(#4854); `maxPanadapters()` reads the model table directly. The three
enforcement sites — `RigctlProtocol`, `TciServer`, `AutomationServer` — all
resolve through the accessors. HL2's figure is genuinely dynamic (discovery
receiver count, capped by the link budget at the running span).

The lesson this section keeps: a declared capability needs its consumers
**converted**, not merely present — these two fields looked wired from the
backend side the whole time.

## Declared, but nothing reads them at all

| Field | Flex | HL2 | Sim | Note |
|---|:--:|:--:|:--:|---|
| `sampleRatesHz` | — | 4 rates | `{}` | HL2 populates it honestly; no consumer exists. On the HL2 it is also the complete span set — see `panSpanModel` below |
| `panSpanModel->followsSampleRate` | — (absent) | ✅ | — (absent) | The span IS the rate, so `sampleRatesHz` is every deliverable span and its first entry is a floor |
| `dbmAxisIsCalibrated()` | — (absent ⇒ ✅) | ❌ | — (absent ⇒ ✅) | Whether the dBm axis is absolute. HL2 reads it off `Hl2DbReference::isCalibrated()` |
| `txPowerMaxWatts` | — (0.0) | 5.0 (0.0 receive only) | 0.0 | Global fallback ceiling; Flex still omits it despite transmitting, which remains wrong but inert while `txPowerBands` is empty |
| `hasAmplifier` | — (❌) | ❌ | ❌ | The AMP applet is driven by `TunerModel::presenceChanged`, not by this |
| `extensions` | — | — | — | The namespaced vendor bag; never populated |

`txPowerBands` is the consumed exception to this section: `RadioModel` reads it
to update `TransmitModel::maxPowerLevel` when the transmit slice crosses into a
range with a different PA rating. Flex, HL2 and Sim explicitly leave it empty;
the IC-9700 declares 144–148 MHz at 100 W, 430–450 MHz at 75 W and 1240–1300
MHz at 10 W. An empty list preserves the prior global/radio-reported behaviour.

On the Icom side these ratings are not written into `capabilities()` by hand.
They are read from `bandsFor()` in `IcomModels.cpp` — the same table the tune
guard (`supportsFrequency` / `nearestSupportedFrequency`) uses to refuse the
two holes in the IC-9700's envelope, because the ceilings and the tunable
ranges describe the same three RF decks and must not be able to disagree. An
empty table is also the predicate the tune path keys on, so a model with one
continuous range keeps its untouched command path.

What `maxPowerLevel` actually drives on an Icom is the **meter and gauge full
scale** (`MainWindow_Wiring.cpp`, `VfoWidget::txPowerFullScaleW`). RF power
itself is a 0–100 % CI-V level, so the radio's own PA governs the watts. This
field makes a 10 W 23 cm transmission read against a 10 W scale instead of a
100 W one; it does not clamp the request.

These are the ones to check first when something "should have worked". Note the
pattern in the Flex column: all four fields in the table above are left at
their defaults, and every one of them is correct only by accident or inert
only by luck. That is the trap in rule 1 above, sitting in the tree.

## Not a capability field, but the same contract

`IRadioBackend::linkStats()` / `linkStatsUpdated()` — the transport counters
behind the title-bar heartbeat, the status-bar `Network:` field and the whole
Network Diagnostics pane. Not in `RadioCapabilities` because it carries live
values rather than a yes/no, but it follows rule 1 in the same shape and belongs
on the same checklist when you add a backend.

| | Flex | HL2 | Sim |
|---|:--:|:--:|:--:|
| overrides `linkStats()` | ❌ | ✅ | ❌ |

`LinkStats::reported` defaults to **false**, and that default is the compatible
one for once: a backend that says nothing leaves every consumer on the source it
already had (the Flex `RadioConnection` + `PanadapterStream`). A backend that
owns its own socket must override it, or its operator gets a connected radio
reporting 0 kbps.

Within the struct, individual figures a transport cannot measure are `-1`, not
`0` — `RadioModel::hasLinkRtt()` and `hasStreamCategoryStats()` are the
predicates the readouts ask before printing. See [`HERMES.md`](../HERMES.md)
§21.3 for why a zero there is a claim the app cannot support.

## Where the values come from

- **FlexBackend** seeds `maxSlices`, `maxPanadapters` and `hasExtendedDsp` from
  `ModelCapabilities` — the FlexLib-sourced platform table keyed by model name
  (Principle I). That is derived-from-name truth being used to *seed*
  reported-by-backend truth; the two remain distinct concepts.
- **Hl2Backend** reports `canTransmit` from its own TX gate (`m_txAllowed`) so a
  build with transmit disabled looks RX-only from above the seam. Its
  `receiveOnlyModes` is hand-listed rather than derived, and the evidence for the
  list is a test, not the list. In the default TXA build `tests/hl2_txdsp_test.cpp`
  measures AM, DSB and FM off a real TXA channel; in the phasing build it asserts
  each declared mode produces IQ **bit-identical** to USB. In both,
  `tests/hl2_family_transition_test.cpp` asserts the live backend declares exactly
  the list for that build.
- **IcomCivBackend** derives `receiveOnlyModes` from `modeListFor()` filtered by
  `modeIsReceiveOnly()` rather than listing it a third time, so a mode cannot be
  offered in the combo without a consistent transmit answer for it. It also
  keeps a wire-level backstop in `setKeying`/`setTune` — silent apart from a log
  line, since the operator-facing refusal belongs to the guard above.
- **SimBackend** must never look like something that can key a transmitter
  (Principle VI).

## Tests

[`tests/icom_control_profile_test.cpp`](../../tests/icom_control_profile_test.cpp)
asserts the model-profile capabilities and the refusals they gate, and that the
other backends keep the controls those refusals take away.
[`tests/icom_ptt_authority_test.cpp`](../../tests/icom_ptt_authority_test.cpp)
covers the keying-authority side.
[`tests/hl2_pan_limits_declaration_test.cpp`](../../tests/hl2_pan_limits_declaration_test.cpp)
pins the HL2's panadapter-limit declarations — `panSpanModel`,
`panAmplitude` and `radioOwnsDbmScale` (false, with the auto-floor gate still
open through absolute bins), beside the field's permissive *default* — and
asserts the rate list against
`hl2::kIqSampleRatesHz` and the axis against
`Hl2DbReference::isCalibrated()` rather than against re-typed values, so the
declaration cannot drift away from the code it describes without a failure. It is
its own socket-free target on purpose: the fake-EP6 fixture that once carried the
HL2 seam contract is retired inside a bracket comment in `tests/tests.cmake`, and
a declaration pinned only there would be pinned in something that never builds.
Every assertion reads a **capability** —
never `caps.family`, never a backend type. A test that asserted the family
would pass just as happily against the anti-pattern the struct exists to
prevent.

[`tests/hl2_fm_controls_declaration_test.cpp`](../../tests/hl2_fm_controls_declaration_test.cpp)
pins the two FM-control declarations this radio must NOT make —
`hasFmRepeaterOffset` (whose struct default is the opposite value, so the
default is asserted separately and the two facts fail apart) and
`fmTonePresentation`. In the default TXA build the HL2 has an FM transmit chain,
and that target asserts it (FM and NFM are off `receiveOnlyModes`) beside the two
withdrawals, which stand because no verb is behind either. In the phasing build
it asserts FM and NFM are still on the list.

[`tests/show_tx_in_waterfall_client_flag_test.cpp`](../../tests/show_tx_in_waterfall_client_flag_test.cpp)
pins `txWaterfallClientFlag` on the real backends: the HL2 stores and restores
the flag; Icom, ANAN, RTL and Sim decline and leave a `ClientDisplay` document
that already holds it untouched; Flex keeps its wire route.

The wider per-backend declaration sweep lived in
`tests/radio_capability_gating_test.cpp` until #5452 removed it for an
ASan-flaky IC-9700 block; #5443 tracks recovering the rest of that coverage.


## Confirmed host receive controls

`receiveCwPitchControl` declares a session-wide receive BFO pitch range and step,
with the same `authority` as the other receive records (`Engine` on the HL2 and RTL).
It uses the existing `setCwPitch` verb, with accepted pitch reported through
`TransmitDelta::cwPitch`; aetherd offers `radioSession.setCwPitch` from it. The
record grants no transmit or microphone path; `hostModulates` remains
independent. An optimistic backend (HL2) declaring it keeps the model's pitch
edge route to `setCwPitch`. A backend using confirmed receive controls
publishes pitch only after DSP adoption, and the shared model forwards operator
intent without optimistically changing the observed pitch or sending a raw Flex
command. An accepted pitch report is never routed back as another pitch request.
The backend owns restoration; connecting does not push the preceding session's
pitch into an engine declaring this record.

`receiveDspControl` declares the qualified modes and individually supported
signal controls (AGC, NB, NR, ANF, manual notch, APF and RIT). This can expose host
DSP without claiming `hasRadioSideDsp`. An absent record retains existing family
capability behavior; a present record makes unlisted features/modes unavailable.
The optional entries in `featureModes` restrict an individual feature to a
subset of those modes: RTL declares APF only for CW/CWR while its other receive
controls cover AM/SAM/USB/LSB/CW/CWR. A missing entry preserves the common mode
list; an empty entry makes the feature unavailable. A restriction cannot add a
mode or feature absent from the common lists.
The VFO and RX applet retain accepted state while a confirmed engine prepares a
request. AGC/DSP requests identify the changed field: a confirmed backend merges
that field into its pending recipe rather than overwriting independent pending
edits with companion fields from the last observation.

These desktop records do not themselves grant an aetherd control verb. Flex's
radio-authoritative command/status and persistence contracts remain unchanged.

Tracking-notch engines with `ReceiveControlPolicy::Confirmed` use the existing
`createNotch`, `setNotch`, `removeNotch` and `setNotchesEnabled` verbs. `TnfModel`
keeps moves, widths, removals and global bypass at accepted state until
`notchChanged`, `notchRemoved` or `RadioDelta::tnfEnabled` arrives. Legacy
optimistic sessions retain their existing behavior. Notch capability limits
remain the existing `maxNotchFilters`, width bounds and `notchHasDepth` fields;
a single relative MN control does not imply a tracking-notch bank.
