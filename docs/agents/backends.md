# Agent guide — radio backends, aetherd, and the engine boundary

Part of [`AGENTS.md`](../../AGENTS.md). Read this before changing anything in
`src/core/backends/`, `RadioModel`, `RadioSession`, `TransmitModel`,
`ConnectionPanel`, discovery, `RadioCapabilities`, `src/aetherd/`,
`src/core/control/`, or any file that includes a vendor wire header — and
before adding a `#include` that crosses `gui/` ↔ `core/`/`models/`.

## Standing notice — #5554

The 2026-09-10 backend architecture review is tracked in **#5554** (meta:
every open seam/multi-radio issue plus the new findings). Before you submit,
check that your change does not add to any item listed there — no new
`usesFlexCommandPlane()` / family-string branches, no new raw Flex wire text
above the seam, no new `dynamic_cast` to a concrete backend, no new
capability declared without a verb behind it, no copy of HL2 scaffolding into
another host-DSP family, and no new keying-class verb that skips the TX gate
in `RadioModel`. If your PR resolves one of those items, link it. The notice
in `AGENTS.md` is removed when #5554's §2 items each have their own issue and
#5262 M1 has landed.

## In-flight: aetherd engine/UI decoupling

The accepted RFC
[`docs/aetherd-headless-engine-design.md`](../aetherd-headless-engine-design.md)
(tracking issue #3849) splits this codebase into an engine library
(`libaethercore`), a headless engine daemon (`aetherd`), and thin UI clients,
with pluggable radio backends (`IRadioBackend`). Implementation follows the
RFC's §10 staged order. Step 1 (`libaethercore`) and the step-2 seam have
landed; steps 3 and 4 are in progress — the current implementation status is
the RFC's appendix "Implementation status", and the per-stage contracts are
the `docs/aetherd-*.md` documents it links.

`IRadioBackend` (`src/core/backends/`) has **seven** implementors, selected at
connect time by a `family` string through `makeBackend()`. The seam's known
gaps and the multi-radio migration order are tracked in #5262 (M0–M6) and the
review meta-issue #5554 — read both before changing anything in this table's
territory.

**Every implementor honours the THREADING AND LIFETIME CONTRACT at the top of
`IRadioBackend.h`** (backend lives on its owner's thread, every seam signal is
emitted from it, workers are private, payloads declared and registered in one
place, teardown bounded and ordered). What is pinned versus surveyed:
`backend_seam_affinity_test` pins rules 1, 2 and 6 for the simulator and
rule 1 plus a cold construct/teardown for every other family;
`hl2_connect_reentrancy_test` pins rule 2 for HL2 while its DSP build runs on
the I/O thread; `backend_family_switch_test` pins rule 5 across the
production switch with a deterministic stale-delivery injection. Live-emission
affinity for flex, anan, icom and rtl is a survey result until
`tests/SeamThreadAffinityProbe.h` is carried by a test that drives one of them.

**The probe table is GENERATED. Do not hand-edit it.** Adding a signal to
`IRadioBackend.h` means running `python tools/gen_seam_probe_table.py` and
committing `tests/SeamSignalProbeTable.inc`; `Static checks` runs the same
tool's `--check` on every PR and fails naming the signal you missed.

| Family | Backend | Notes |
|---|---|---|
| `flex` | `FlexBackend` (`src/core/backends/flex/`) | SmartSDR wire stack; every status and message line enters through its `FlexStatusIngress`, and the Panadapter / Slice / Meter / Transmit / Amp / Tuner status+command paths decode behind it (2.2b–2.4) |
| `hl2` | `Hl2Backend` (`src/core/backends/hl2/`) | Hermes-Lite 2, shipped v26.7.4 — Metis/HPSDR transport, raw-IQ RX/TX DSP done in-client |
| `icom` | `IcomCivBackend` (`src/core/backends/icom/`) | Networked Icom, shipped v26.8.2 — CI-V command plane inside the RS-BA1 UDP transport; the radio owns its own state, so `clientSettingsDomains` is empty |
| `sim` | `SimBackend` (`src/core/backends/sim/`) | Synthetic demo backend, shipped v26.7.4 — generates its own audio + spectrum, RX-only by construction (Principle VI) |
| `anan` | `AnanBackend` (`src/core/backends/anan/`) | ANAN-G2 receive support over openHPSDR Ethernet Protocol 2; raw-IQ RX DSP runs in-client and TX remains absent by construction |
| `rtl` | `RtlSdrBackend` (`src/core/backends/rtl/`) | RTL-SDR USB receive backend; raw-IQ RX DSP runs in-client and the backend is RX-only by construction |
| `aetherd` | `RemoteEngineBackend` (`src/core/backends/aetherd/`) | A remote aetherd over its WebSocket listener ([`aetherd-remote-backend.md`](../aetherd-remote-backend.md)); mirrors the engine's resources, never connects or releases its radio, RX-only by construction; `clientSettingsDomains` is empty. Needs Qt WebSockets: without it `makeBackend("aetherd")` returns `nullptr` |

### Rules for step 3 (aetherd control plane)

- New resource fields belong in `RadioResourceAdapter` and the versioned
  catalogue, never in a transport or via QObject reflection.
- No protocol TX method is advertised before the step-4 arbiter exists.
- The desktop adapter has not landed; UI code still consumes models directly,
  and that remains correct. The remote-engine backend
  ([`docs/aetherd-remote-backend.md`](../aetherd-remote-backend.md), family
  `aetherd`) is not that adapter: it is a radio family whose "radio" is a
  remote aetherd, feeding the same models as every other family.
- The Flex PTT hardware evidence covers FLEX-6700 firmware 4.2.18.41174; do
  not claim other models were tested
  ([`docs/aetherd-flex-ptt-stop-evidence.md`](../aetherd-flex-ptt-stop-evidence.md)).

### Rules for step 4 (`TxCoordinator`)

Contract: [`docs/aetherd-stage4-tx-coordinator.md`](../aetherd-stage4-tx-coordinator.md).

- A queue-consumed callback ends local handoff only; it never proves the radio
  idle. Preserve normal operator reengagement, but use `finishLocalIntent()`
  rather than asserting a qualified stop: the coordinator retains that actor
  until matching stop evidence arrives. Uncorrelated RX status must not clear
  this handoff barrier.
- Preserve short key-down/key-up sequences, Quindar/RADE release tails, and
  held MOX when cancelling a CWX batch.
- Do not enable independent-client handoff or daemon TX until independent
  trusted grants and the qualified stop/recovery contract are complete.
- The bridge watchdog's authorization deadline is monotonic and
  non-renewable: repeated commands must not renew it, and a boolean keyed
  sample alone cannot establish ownership (CWX has QSK gaps). Deferred TX
  widget invocations retain the original input before queueing and claim only
  after admission.
- Local producers hold opaque `TxCoordinator::Intent` handles, not activity
  bits. Repeat admission reuses a producer's live handle. Mark release before
  callbacks/queueing, retain the captured handle until its normal tail is
  consumed, and end that handle only. Reengagement gets a distinct handle.
  Capture before the first queued hop; derive scheduled elements from the
  original root, never from callback-time authority. Device close,
  authorization changes and reconnect fence stale work. Keep TX audio context
  through backend queues and retries. Producer identity does not confer an
  independent actor grant.

Keep three decisions independent in `IRadioBackend::txRoutingPolicy()`.
The default publishes backend TX events with the existing readback and command
fallback rules, times every transmission and offers no client DAX selection.
Flex uses interlock for radio-wide TX, times only the local client's interval
and implements client stream selection. Ownership can change without a TX
edge. It never grants permission to key. A WSPR request waits for its own
stream selection to finish even when an audio permit is already available.
The policy is an owner-thread query and adds no daemon capability or method.

### Step 5 local display observations

Follow the [local display v1 contract](../aetherd-local-display-v1.md).
Only `aetherd` binds the service. Observe the model's existing owned
`panFeed` streams without issuing radio commands or changing display size.
Each attachment has its own read-only payload view and writable cursor.
Publish only the latest complete spectrum or waterfall row. A slow reader
can miss rows and must never delay another reader. Invalidate held views
on geometry changes and retire bindings on ownership or session loss.

## Radio and client status observations

`FlexStatusIngress` decodes Flex `radio`, `radio oscillator`,
`radio static_net_params` and `client 0x…` reports, LAN and WAN alike, into
present-only `RadioStatusObservation` values stamped with the status epoch
(`FlexRadioStatus.cpp`). Existing `RadioDelta` fields remain the radio-global
contract, and `FlexBackend` announces a capability revision after a model-name
change is applied. RadioModel applies a report only while its observation
session is open for that epoch; the ingress hop and the transport's disconnect
both reach the model in wire order, so a forced or duplicate-identity
disconnect of this client lands before the session ends. The model owns client
inventory, discovery precedence and notification policy; delayed client
notices keep the original client incarnation. Demo publishes its own oscillator and radio identity.

## Flex LAN session ownership

`FlexLanSession`, private to the backend, coordinates the existing TCP and UDP
workers. `IRadioBackend::connectRadio` takes the selected endpoint and bind
preferences; `connectionSessionStarting` opens the model's observation session
before the dial is queued. Lifecycle notifications capture their epoch on the
transport thread and cross the same single queued hop as status. Cancellation
retires that epoch before draining TCP cleanup and stopping UDP, so an abandoned
attempt cannot connect, publish status, or close its replacement.

The backend publishes a copied `ConnectionSession` at the accepted handshake.
Endpoint classification and receive startup use that snapshot rather than
borrowing mutable TCP-worker fields. A selected command plane can exist before
the handshake. Only a matching live session authorizes startup commands. A GUI
refusal queued just before TCP close can still end that attempt.

After GUI registration, `registerReceiveTransport` owns registration and one
LAN port-collision retry. Radio info and slice enumeration follow the final
result. On LAN, a first registration that expires or is never sent ends the
connection. WAN tolerates any first reply, because FlexLib sends no
`client udpport` over SmartLink. A rebind revokes pending receive deliveries
and diagnostic resets without losing the registered displays or meter
definitions. WAN keeps its prebound port and uses its own registration path.
Synthetic transports need no UDP port. TCP ping measurements and UDP telemetry
stay independent.

Session end also forgets the DAX channel ownership table without emitting
removals, because the radio reaps the client's streams itself.

Disconnect retires ordinary command admission,
waits up to two seconds for a sequenced keepalive-disable acknowledgment, then
removes only the supplied session-owned receive stream and closes TCP. Cleanup
uses the existing shared sequence allocator; backend destruction also retires
keepalive before closing its transport. A missing or refused cleanup reply is
logged, and shutdown remains bounded. Receive registrations are cleared before
announcing the session's end.

Forced, terminal and Multi-Flex-cancel disconnects request deferred TCP cleanup:
the session and receive deliveries retire immediately, and `isConnected()` is
false while the worker drains. Replacement dials wait for that drain to finish,
including its nested event loops. The default disconnect and backend destruction
wait for actual cleanup completion, even after a deferred close was requested.

RadioModel retains GUI registration, settings, presentation, and desktop retry
policy. The daemon's connection target requires fresh intent after failure.
SmartLink uses the backend-owned `FlexWanSession`; selecting another route retires
the previous session.

## Demo session ownership

The desktop and daemon select the same in-process `SimBackend`. A selected
serial completes on the next owner-thread turn. An empty direct request
completes synchronously. Both use one epoch from `connectionSessionStarting`
through teardown. The live synthetic snapshot supplies the client handle
and has no network endpoints. The reserved serial is rejected on Flex LAN.

The backend reserves the primary display before `connected`, reports each
pan and waterfall pair before its geometry, and publishes slice 0 with
ownership and receiver values together. The signal source starts with the
PCM session established by `connected`. A display revision rejects rows
queued before a slot was reused. The compatibility stream retains DAX
bookkeeping only. Demo never starts UDP, Flex registration or a second feed.

Retirement invalidates the snapshot, pending callbacks, PCM and DAX ownership
before `disconnected`. The model withdraws public resources and can retain
private objects until a fresh observation reclaims them. A queued disconnect
fault belongs to its original epoch. Clearing sustained faults does not
restore a dropped slice.

## SmartLink account and WAN ownership

`RadioModel` owns `SmartLinkAccountModel`, which exposes account state, discovery
snapshots and typed operator intents. Its implementation below the backend seam
owns the Auth0/broker client; credentials and TLS sockets never reach the GUI.
Credential operations are serialized per account, including queued forgets after
outstanding writes. Account authentication survives an ordinary radio disconnect.

A `RemoteRadioRequest` carries a shared account lease source and one selected
radio snapshot into `FlexBackend`. `FlexWanSession` owns UDP preparation, the
broker request, TLS validation, status routing, heartbeat and teardown. It binds
status ingress before the handshake and publishes a `ConnectionSession` with
trusted WAN transport identity. WAN cannot offer the independent LAN PTT-stop
channel required for headless TX grants.

FlexLib 4.3.16.42034's `connect_ready` (`WanServer.cs`) has a serial and handle but no request ID. The
account service permits one connection lease and retires the originating broker
transport before another request can reuse that serial. It does not relabel a
late reply with a newly selected local generation. Explicit client eviction is
consumed once; desktop retry creates an intent without eviction handles.

Connect and close phases have deadlines. WAN close runs asynchronously on its
owning event loop; `connectionClosing()` holds the reservation until completion.
Certificate decisions are tied to the model intent, backend incarnation and WAN
attempt. Headless callers reject an unresolved mismatch rather than replacing a
pin. The desktop retains its existing prompt and TOFU policy.

The daemon's `--smartlink-account` and `--smartlink-radio` options are local
startup configuration. `RadioConnectionTarget::connectConfiguredRemote` reserves
the same owner used by local connection control throughout authentication and
teardown. The public catalogue identity, `radio.connect` request, credential
schema and WAN TX eligibility remain unchanged.

## Flex command and reply ownership

`FlexCommandSession` owns each transport session's sequence allocator, pending
replies and expiry timer. `FlexBackend` installs its own typed-control routes;
`RadioModel` supplies policy and receives results, without a raw command writer
or reply map. The `ForTest` sink setters are encoding and transport injections
only. LAN queues immutable writes to its existing worker. The owned SmartLink
transport uses the same ledger for controls and heartbeat sequencing.

Register a pending reply before invoking the writer, which can answer immediately.
LAN replies capture their original epoch on the producer and cross one queued
hop, preserving status-before-reply order. A write receipt means only that the
local transport accepted the bytes; it does not confirm execution or radio idle.
Cancellation before dispatch is distinct from an unknown result after a partial
or completed write. Nothing is replayed on reconnect.

Entries expire after 30 seconds by default. Ordinary admission is capped at
4096 pending entries, with 64 reserved for classified cleanup. Closing admission
revokes ordinary writes immediately; already-queued cleanup may drain through
the original transport before retirement cancels it too. TX requests retain
their original `TxCoordinator` operation and deadlines at the final writer.
Sequence exhaustion refuses further admission until a new transport epoch.

Profile-load timing, deferred pan intent, local memory storage, registration and
administrative intent remain model policy. The backend enforces the profile
write hold after encoding. DSP relocation and process isolation remain separate work.

## Receiver topology

`IRadioBackend::receiverTopology()` describes how the backend supplies receiver
limits, display IDs, initial slice state, session identity and display pacing.
Keep these choices independent. Read live capacity from the declared source.
Neither a command channel nor a display index grants permission to write.

For opaque IDs, allocate a neutral slot only on slice association or geometry.
Look up existing slots for metadata and removal. A backend that publishes
display IDs and generates local frames (Demo) supplies `publishedPanFrameIndex()`.
Use one live display for the spectrum and its waterfall, even when focus moves.
After emitting the spectrum, discard the row if the session, display or pairing
changed. Retiring a slot also discards its geometry and rate history.

## Display status observations

`FlexStatusIngress` decodes Flex panadapter/waterfall reports, LAN and WAN
alike, into present-only `DisplayObservation` values stamped with the status
epoch they arrived in. RadioModel applies one, live or deferred, only while its
observation session is open for that epoch. The session closes at disconnect,
reconnect and backend teardown, so a queued or deferred report never acquires
new-session authority. RadioModel owns the bounded inventory, ownership,
pairing, retirement and publication policy. Initialize available fields before
publishing a new or reclaimed pan; optional waterfall status may follow later.
Explicit foreign or zero ownership revokes writes while a held pan remains quiet.
Do not clear confirmed ownership evidence to relieve cache pressure: an incomplete
inventory refuses controls until reconnect. Repeated cadence reports remain
observations even when their numeric values do not change. Demo publishes typed display observations directly.

## In-process audio and spectrum — one route each

The mixed speaker feed uses `IRadioBackend::audioFrameReady` on the owner
thread. Flex selects the owned stream after allocation or restored status.
Its UDP decoder posts one revocable frame to independent model and device
queues. Only the model queue publishes the signal. Recording and decoding
observe the model before playback mute. Use the optional
`IRadioBackend::daxReceive()` endpoint for DAX RX and IQ. Subscribe on
the consumer's thread or bind an existing thread-safe PCM queue. Passive
IQ status does not request a rate or start desktop audio output.
See [Flex receive data](../aetherd-flex-receive-data.md).

Use exactly one device route. In `wireBackendSeam()` a successful
`bindSpeakerPlayback()` replaces model-relayed playback. Flex uses this
to avoid waiting for display rendering. Demo alone connects directly to
`AudioEngine::feedPcmFrame`. Other backends, including HL2, need the
model relay. Client recording policy depends on whether the feed
requires PC Audio, independently of which backend supplies the frames.

Use the model's receive controls for display registration, decoder calibration,
UDP buffer and concealment changes, and stream diagnostics. Only the backend
owns the decoder and publishes the admitted IDs.

Spectrum has one producer and one path: `spectrumFrameReady` is consumed by
`RadioModel::onBackendSpectrumFrame` and re-emitted on the neutral `panFeed`
path every backend renders. Do not draw it a second time at the seam.

## Build targets

| Target | Contents | May link |
|---|---|---|
| `libaethercore` (`aethercore`) | `src/core/` + `src/models/` — the engine | Qt Core/Gui/Network/Multimedia/WebSockets/SerialPort/DBus, the DSP + third-party libs. Qt Gui remains because `BandPlanManager` and `DxccColorProvider` expose `QColor`; removing it is a burndown target. **Never `gui/` or QtWidgets**; the remaining EB2 warnings are source-location debt compiled only by the desktop target |
| `AetherSDR` | `src/gui/` + `main.cpp` — the desktop app | `aethercore` + Qt Widgets + qgeoview + QRhi private |
| `aetherd` | `src/aetherd/main.cpp` — headless service shell | `aethercore` + direct Qt Core/Network links; inherits the engine's runtime surface (Qt Concurrent, Gui, Multimedia, SerialPort, WebSockets, DBus, qtkeychain when enabled). Narrowing those edges is a burndown target. **Never QtWidgets** |

## CI-enforced ratchets

All run in the required `Static checks` job. Findings against a TRACKED
baseline warn; a new violation or a grown baseline errors.

- **EB1** (`tools/check_engine_boundary.py`) — no `core/`/`models/` file may
  include a `gui/` header.
- **EB2** — no `core/`/`models/` file may use QtWidgets (a shrinking
  tracked-legacy set warns, new usage errors). EB2 is a per-file **count**, so
  a lateral swap inside a tracked file passes flat.
- **EB3** — no file **above the radio seam** (all of `src/gui/`, `src/core/`,
  `src/models/`, the `src/aetherd/` shell, plus `src/main.cpp` and
  `src/MacStartupAbortGuard.{h,cpp}`,
  **except** `src/core/backends/`) may include a **vendor header** — a
  radio-family wire class tagged `vendor(...)` in
  `docs/architecture/aetherd-touchpoint-tags.json`. Accessory transports are
  `peripheral(...)`, USB input surfaces `ui-support`, and generic models fused
  with vendor relay (e.g. `TunerModel`) `mixed(flex)`; none are EB3-gated.
- **Family-gating freeze** (#5443, `tools/check_family_gating.py`). Literal
  radio-family comparisons and concrete radio backend casts above the backend
  boundary may only shrink. The retired `usesFlexCommandPlane()` predicate
  has no allowance. Select band recall, EQ paths, text speed and processing
  from their own capabilities. A WSPR bypass profile names the controls that
  stay in the digital audio path, independently of voice control availability.
  Remove unused baseline entries reported by notices in the same PR. Review
  spare slots, renamed locals, named constants (such as ConnectionPanel's
  `kFamilyIcom`), `SimBackend::familyName()`, aliases and runtime values by
  hand. Use declared capabilities to select a radio control.
- **Capability-boolean freeze** (#5262 M2, `tools/check_capability_records.py`).
  `RadioCapabilities`' boolean population may only shrink. **A new capability
  lands as a per-feature record** — `std::optional<FeatureRecord>`, engaged =
  present, fields = shape (the `cwText*` pattern) — because a bool cannot
  carry shape and an unset bool reads as a considered "no". Converting one to
  a record lowers `FROZEN_BOOL_COUNT` in the same commit.
- **Command-plane freeze** (#5262 M4, `tools/check_command_plane.py`). Raw Flex
  wire text above the seam is frozen per file and may only shrink; **a file
  not already in the baseline must stay at zero.** On HL2/Icom/ANAN/RTL that
  text is silently dropped, so a control written that way looks live and does
  nothing. New controls use a typed intent through `IRadioBackend`. Growth
  under `src/core/backends/flex/` is not counted.

`SliceModel` and `TransmitModel` no longer encode Flex commands. Their remaining
desktop setters emit validated `SliceControlRequest` / `TransmitControlRequest`
values through the identity-guarded `RadioModel` route. `FlexModelControls.cpp`
owns the encoding; HL2 and Icom adapt only implemented controls and return
explicit dispatch, local-only, or unsupported receipts. RX-only backends refuse
TX controls. RTL active-slice selection validates accepted membership and
publishes confirmed focus; other RX-only backends inherit local selection.
These are desktop intents,
not new daemon methods or TX permissions.
`RadioSetupDialog`, `TxBandDialog` and `UsbCableModel` also have no raw command
emitters. Their configuration requests use `RadioModel` and `FlexSetupControls`;
unsupported families explicitly refuse vendor operations. `radioSetupControl`
is a desktop-only field-set record, consumed at dispatch and by timing/power
availability, not serialized into the daemon catalogue. Reply contexts and
connection/backend generations fence calibration and transverter creation;
acceptance does not confirm completion. Entity editors retain their original
session, and USB inventory is retired at disconnect/replacement. Preserve the
client-owned TX-waterfall flag and station settings separately from radio state.
Flex setup reports cross the seam as `SetupStatusObservation`: transverters,
USB cables and bits, licensing, and filter sharpness. `FlexStatusIngress`
decodes them (`FlexSetupStatus.cpp`), bounding each field and keeping
absent-versus-empty, and stamps the status epoch; RadioModel applies one only
while the observation session it shares with display reports is open for that
epoch. RadioModel mints an identity for each transverter and cable, retired on
removal, cable-family replacement and session end; an editor holds the identity
it opened with, and its write is refused at the final write once that identity
is retired. Filter sharpness commands on firmware 4.3.16 do not echo status to
their originating client, so accepted values are retained with per-field
revisions and later status always wins. These are radio-global inventories, not
client-owned slice data. The model keeps at most 256 transverters, 256 USB
cables and 128 license feature names, and rejects new entries beyond those
bounds without evicting existing state. The latest subscription expiration
selects the displayed subscription, including lapsed ones. Reported feature
records remain authoritative; CW auto-tune uses an active subscription only
when firmware has not reported that feature.

Profile and memory dialogs use typed `ProfileRequest` / `MemoryRequest` values
through `RadioModel`; `FlexStoredControls` owns encoding, including recall
corrections. Local memories consume neutral patches directly and retain their
existing shared-bank persistence. Create/populate/rollback is engine-owned;
session fences, bounded completions and slot revisions reject stale work.
Slot retirement is tracked even before a create reply or initial slot status;
retired/reused slots must not be populated or rolled back. Reply owners and
sessions are rechecked after cache signals, which can synchronously retire them.
Neutral storage validation covers supported backend modes and wide FM filters;
the legacy Flex editor dropdown is not the storage vocabulary.
These desktop operations add no daemon catalogue methods or TX authority.
NetCW carrier edges and CW PTT envelopes also use typed backend requests.
RadioModel retains admission, producer ownership and sidetone policy;
FlexCwControls owns the stream, framing, timestamp/index counters and redundant
UDP scheduling with the operation-fenced TCP backstop. Queue completion includes
cancelled work and is never radio-idle evidence. Local PTT requests retain their
original session/client; only radio client status changes confirmed ownership.

CWX buffered-keyer requests are typed `CwTextRequest` values; Flex owns their
encoding and queue-reply decoding. Native text keyers retain the existing
`sendCwText` adapter, with one actual sender per backend. Keep original producer,
operation, batch and speed-edit fences at the terminal writer. Operator
configuration uses a separate session/edit-fenced writer, so admitting text
cannot discard its staged WPM. Erase and clear remain counted, original-operation
cleanup. Queue consumption is not radio-idle evidence. Unknown delivery must
never retry text. Session reset retires transient speed echoes and queued restores;
exhausting the echo bound cancels the batch and its queued writes together.
No connect-time delay push or minimum is permitted (#5945); TCI delay semantics
and TCI producer ownership remain separate work (#6193, #5873).
Independent slice create/remove, TX-slice selection, full duplex and runtime
slice refresh also use typed `RadioModel` routes. `FlexSliceLifecycleControls`
owns their wire encoding; the initial connection subscription batch is separate.
A transient split receiver needs both its create reply and original-session,
owned model publication before any consumer receives a cleanup receipt. Numeric
ID reuse, retired slots, competing creators and destroyed requesters never grant
ownership. Native ordinary lifecycle hooks remain adapters; transient creation
requires an answered identity and must not fall back to an uncorrelated hook.
Retirement history is bounded. Compaction retains live/quarantined identities
and refuses any pending creation whose discarded history makes ownership
uncertain, rather than issuing a cleanup receipt from incomplete evidence.
GUI, CAT and TCI retain their existing topology, frequency, focus and audio
policies. TX assignment is not keying and grants no extra TX authority.
Band-stack recall runs through `RadioModel` with a value copy of the bookmark;
the GUI supplies its existing tuning policy. Each step rechecks the original
session, slice, pan and ownership, and a newer recall supersedes the older tail.
Physical antenna requests and radio AGC behind external receive replacement use
typed backend verbs. CAT tuning steps use the same typed preset route as desktop
controls and retain the queued request's original session and slice identity.
A completed recall requests one slice-status refresh so a mode-change status
cannot leave AGC values stale on firmware that only acknowledges AGC writes.
Desktop spot, pan-utility and net/tuning-step requests also use typed backend
verbs; their desktop-only field-set records are not daemon permissions. Spot
batches retain their original control session and Clear All epoch and detach
before dispatch. TCI/memory/passive marker namespaces remain local, and radio
spot triggers leave lock/SWR admission to firmware. Net repeater patches carry
present fields only. Physical-output setup preserves native ANAN lineout and
the separate MIDI/PC-audio routing policy. Temporary station overrides never
persist client identity; restore is fenced by session, ownership and newer edits.
MOX, TUNE and ATU start/stop still use the existing operation-fenced TX path;
host TUNE-power edits additionally require a live locally admitted carrier.
HL2 host-keyer, sidetone and compressor settings return local-only receipts;
their existing local consumers still apply them (#6153). Icom pitch uses
`receiveCwPitchControl`. Speed and break-in require `cwKeyerControl` on a
transmit-qualified profile. `hasRadioSideCwKeyer` gates CW text separately.

Audio stream create/remove and IQ-rate intents use `AudioStreamRequest`;
graphic EQ uses `GraphicEqRequest`, and pan IQ binding extends the typed display
control. Capability records describe actual dispatch, not daemon permissions.
Flex owns encoding; native audio and host EQ must not fall through to Flex text.
The engine validates original-session stream ownership and incarnation, retains
bounded unconfirmed-allocation reservations, and revokes the immutable-deadline
guard before a stale queued write can reach the transport. Allocation grants no
DAX TX selection, global DAX-input mutation or keying authority. Keep sample/DSP
paths unchanged during this control-plane migration; the legacy status readers
are not evidence that their touchpoints are fully converted.

If your change trips any of these, restructure the change — do not move the
file, weaken the check, or add an exemption. Engine code that needs a UI
callback defines a gui-free interface in `core/` (e.g. `IConnectionAutomation`)
that the gui implements.

### Flex receive-data ownership

Flex spectrum, waterfall and normalized meter batches cross `IRadioBackend` on
its owner thread. `FlexReceiveData` bounds the worker-to-owner backlog before
posting a single drain wake. Consumers validate the session/resource lease;
retirement revokes even a payload already detached for delivery. Meter freshness
uses monotonic receipt time, while public observation timestamps remain UTC.

RadioModel reads Flex transport telemetry from the backend cache. UDP delivery
counters are separate from VITA sequence loss and do not confirm a TCP ping.
Flex speaker audio uses independent queues for playback and model delivery.
DAX, IQ and native spectrum/synthesized-waterfall routing remain separate.
See [Flex receive data](../aetherd-flex-receive-data.md) for the delivery limits.

### Engine boundary ratchet — EB3 (vendor includes)

- **Relocation does not convert a touchpoint.** The five Flex wire classes
  (`RadioConnection`, `PanadapterStream`, `SmartLinkClient`, `WanConnection`,
  `CommandParser`) live under `src/core/backends/flex/`; existing callers use
  those explicit paths and remain tracked. No forwarding headers or new
  include-directory shortcuts. Demo-only compatibility data lives in
  `core/backends/sim/DemoRadioConstants.h`.
- **The rule.** Each tracked file's baseline row
  (`KNOWN_VENDOR_INCLUDE_BASELINE`, top of `tools/check_engine_boundary.py`) is
  the exact **set** of vendor headers it may include. A vendor `#include` in an
  untracked file, or a header not in a tracked file's set — *including a
  lateral swap that keeps the count flat* — fails. The vendor vocabulary is
  derived at runtime from `aetherd-touchpoint-tags.json`, so tagging a new
  header `vendor(...)` arms enforcement with no checker edit.
- **De-classification is pinned.** `VENDOR_STEMS_PINNED` freezes today's vendor
  stems: a stem the audit no longer tags `vendor(...)` is a blocking `EB3-load`
  error. The only permitted rebaseline is an intentional
  vocabulary-classification change: every newly tracked include proven to
  predate it against the merge base, the evidence documented, and explicit
  maintainer review; the same evidence releases a stem from
  `VENDOR_STEMS_PINNED` in that commit. Shrink-only afterwards.
- **Adding a radio feature?** Put the wire code in the family backend
  (`src/core/backends/<family>/`) and surface it through `IRadioBackend` (a
  canonical verb/signal, or the namespaced `invokeExtension`/`extensionStatus`
  channel), then consume *that* from the model/UI.
- **Removing coupling (the goal).** When you drop a vendor include, remove that
  stem from the file's row (delete the row when it empties). Never add a stem
  or row to make a build pass; if EB3 blocks you and the include is genuinely
  unavoidable, that is a design conversation for a maintainer.
- `src/gui/**` is in the `static-checks.yml` trigger, so gui-only PRs are
  checked too.

## Where radio-facing code goes

| Your change | Goes |
|---|---|
| Code speaking a vendor wire protocol (commands, discovery, stream parsing) | that family's backend under `src/core/backends/<family>/`, behind `IRadioBackend` — never in `gui/`, and increasingly not in the models |
| A new radio family | a new `IRadioBackend` implementation under `src/core/backends/<family>/` — requires an approved design doc naming its open protocol authority (Constitution Principles I & IV apply per backend) |
| A new engine feature | `libaethercore`, exposed through models — never via a new gui→core header |

Do **not** reroute existing model↔wire code through `FlexBackend` wholesale —
the per-touchpoint conversion is staged work
(`docs/architecture/aetherd-touchpoints.md`). The five `mixed` models
(Radio/Slice/Transmit/Panadapter/Meter) and the amp/tuner models decode
SmartSDR status in `FlexBackend` behind typed deltas; their remaining
model/UI consumers are converted subsystem-by-subsystem. Converting a
touchpoint follows the claim protocol + a before/after
`tools/verify_slice0_rx.py` run; a converted file drops its vendor include and
lowers its EB3 baseline.

### The Flex status ingress

Each `FlexBackend` owns one `FlexStatusIngress` (`src/core/backends/flex/`).
It binds to the active transport, either a LAN `RadioConnection` or a
SmartLink `WanConnection`, and delivers typed events to the model.

- **One entry.** A transport emits `lineReceived(line, epoch)` once per line,
  and only the ingress subscribes. No model, dialog or tool reads raw status:
  `RadioModel` has no raw relay, and a GUI that needs radio state gets a typed
  signal.
- **One fence.** The ingress takes each line over one queued hop on the
  owner's thread and accepts it only from its current route and epoch.
  The backend's `FlexLanSession` opens a fresh epoch before queueing a dial and
  stamps it on the transport immediately before connecting, so a line from an abandoned
  attempt or a retired session never reaches the model. SmartLink binds with
  `bindLive()`; its lifecycle signals and its command replies take the same
  queued hop, fenced per bind, so a reply never overtakes status read ahead
  of it (as on the LAN, where replies queue as `commandResponse`).
- **Decoders live in the ingress** (`FlexStatusDecoders.cpp`, plus header-only
  `Flex*Status.h` parses that lightweight tests share) and emit typed results. A handler
  can retire or replace the session synchronously, so each subsequent delta
  must check the route, epoch and object lifetime again. A decoder's state moves with it (DAX TX streams, TUNE output
  bands, amp/tuner encode handles); `FlexBackend` reads it through accessors.
- **Typed results travel an existing seam signal where one fits** (transmit,
  audio streams, amplifier/tuner, notches). Flex-only features (TX band tables,
  spots, CWX, graphic EQ, waveforms, stream facts, interlock, firmware updates)
  go out as `FlexBackend`-only signals that `RadioModel` relays, so the seam
  does not grow.
- **The relays need the concrete backend.** `RadioModel::wireStatusIngress()`
  casts to `FlexBackend` to connect the Flex-only relays.
  This is a deliberate exception to "no new `dynamic_cast` to a concrete
  backend": the alternative is growing `IRadioBackend` with Flex-only signals.
  It is a separate site from `setupBackend()` because `setBackendForTest()`
  skips that and must still wire the ingress.
- **Tests inject lines through `FlexStatusTestPeer::line()` or `status()`**
  in `tests/FlexStatusTestSupport.h`. A Flex fixture installs its backend with
  `setBackendForTest()` or `rebuildBackendForTest()` so the real ingress runs.
  A Flex alias without that backend aborts the test. For a before/after
  comparison, run `flex_ingress_characterization_test` with the wire corpus,
  `-vs -maxwarnings 0` and `tools/flex_ingress_trace.py`.
- **No raw line is handed to `RadioModel`.** The handle notice arms startup
  suppression before connection, and the model sees message text and severity.
  Both forms of slice waveform status use `WaveformStatusDelta::Kind::Report`.
  The decoder rejects reports with an object longer than 64 UTF-16 code units,
  more than 256 incoming fields, or more than 65,536 UTF-16 code units across
  field names and values. The slice ID comes from the object.
  A band report refreshes TUNE once, even without a valid suppression value.
  `lineAccepted` is a backend test probe only.

Do not pre-emptively restructure code toward the RFC — no new engine/UI
seams, backend interfaces, or speculative library targets ahead of a landed
step. Each migration step lands together with an update to this file stating
its rules (pre-drafted in
[`docs/aetherd-agents-md-staging.md`](../aetherd-agents-md-staging.md)).
Architecture changes ahead of the RFC steps remain maintainer-only.

## Before you merge — the aetherd conformance checklist

Every item below has a green CI run behind it, so a passing `Static checks`
answers none of them. Whoever lands a PR in this territory — agent or human,
author or reviewer — walks the list:

1. **Run the four gates on the merge base *and* on the head, and diff the
   findings per file** — not the exit codes: `check_engine_boundary.py
   --strict`, `gen_touchpoint_manifest.py --check`,
   `check_capability_records.py --strict`, `check_command_plane.py --strict`
   (stdlib Python, seconds each). Tracked-baseline findings only warn.
2. **A new `gui/`→engine include stops at "regenerate", not at "justify".**
   Regenerating the touchpoint manifest clears the red check without flagging
   the new touchpoint. Diff the manifest between merge base and head; a new
   row, or a row whose includer count went up, needs a justification in the
   PR body, or it is a finding.
3. **Regenerate the manifest; never hand-edit it.** Run
   `python tools/gen_touchpoint_manifest.py` and commit the result.
4. **A baseline edit is never how a check goes green — but a reduction is
   required maintenance, not a finding.** Dropping a stem whose coupling the
   PR removed, lowering `FROZEN_BOOL_COUNT` when a bool became a record, and
   lowering a converted file's command-plane count are all conforming. Growing
   a baseline, adding a stem or row, or retagging a `vendor(...)` header is
   forbidden; the three maintainer carveouts (EB3 reclassification with
   merge-base proof; a `FROZEN_BOOL_COUNT` raise on a maintainer ruling; an
   EB3 **relocation**, below) are rulings carrying that evidence, never a
   route to a passing check.

   A **relocation** moves existing stems with the code that needs them, from
   one file's row to another's, when a maintainer has ruled that the code
   moves. All of these must hold: the old row shrinks by exactly the stems the
   new row gains; no stem or vendor header is new to the baseline; the PR body
   shows the merge-base and head per-file EB3 findings; and the ruling is
   recorded on the tracking issue. It adds no coupling and converts nothing;
   the moved stems stay burndown targets. First use: the radio firmware flow
   leaving Radio Setup for the Updates window (#6718, ruling on #5304).
5. **Touching a backend?** Read the THREADING AND LIFETIME CONTRACT in
   `IRadioBackend.h` against the diff, and re-check the #5554 notice above. A
   survey result means reading is the check, because no test will fail.
