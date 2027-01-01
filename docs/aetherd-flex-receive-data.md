# Flex receive data behind the backend seam

This M4 increment implements #6873 under #3849/#5262. It moves Flex spectrum,
waterfall, meter normalization and transport telemetry through `IRadioBackend`.
It does not add remote streaming, a new thread, a capability, or a radio command.

## Mixed speaker audio

The session selects the remote receive stream confirmed for this client.
The Flex UDP worker checks the selection before VITA reordering. Retiring
a selection resets its reorder history and revokes the PCM producer epoch.
Repeated confirmation preserves the cursor. A new UDP binding also starts
a new epoch. Identical late packets after numeric ID reuse cannot be
distinguished on the wire.

The model and device queues each post at most one wake. Both drop the oldest
complete blocks on overflow and check age from PCM production. Stream
retirement revokes both queues immediately.

- The model allows two seconds of audio and age, up to 640 blocks and
  2.5 MiB of retained samples. After eight blocks, it can continue draining
  the backlog present at the start of the turn, up to 64 blocks total.
  It stops taking extra blocks once the turn has used two milliseconds.
  This protects recordings and decoders during recurring display stalls.
  Longer stalls can still leave gaps. The audio log reports lost model blocks
  at most once every five seconds during loss.
- Playback drains at most eight blocks per turn. It follows the engine's
  main receive buffer cap, including jitter and presentation buffering.
  The 100 ms minimum fits a 90 ms concealment
  block. Each 100 ms of budget or fraction thereof allows 32 blocks and
  128 KiB of retained samples. Relayed playback uses the same limits.

The automation bridge's `audioAgeMs` measures elapsed time since production
of the last delivered, still-current mix block. It returns to the unavailable
state when the stream retires.

The backend publishes the original frames on its owner thread. Recording
and decoding observe the mix before playback mute. The same blocks reach
an optional device queue independently so a busy display cannot stall
the speaker. The worker holds only a weak queue reference. It neither
touches the device nor emits an off-thread backend signal. Muting clears
pending playback and resuming excludes older blocks. This
cannot recall samples already accepted by the device. Client recording
on Flex still requires PC Audio, even with independent Line Out demand.

## DAX receive audio and IQ

The optional `IRadioBackend::daxReceive()` endpoint supplies pre-monitor
24 kHz stereo PCM and native float I/Q pairs at the actual packet rate.
The backend owns stream routing, packet decoding and revocation. The model
applies the radio's typed stream reports and handles control requests. An
observed stream alone gives no authority to create, rebind or remove it.
A channel can have several independent holders, including two subscribers
in the same role. The final release starts a 1.5 second grace period for
a managed RX stream. Session reset invalidates outstanding control tickets.

Each asynchronous subscriber has one pending wake, drains up to 32 blocks
per turn and retains at most 4,096 blocks, 8 MiB or one second. Overflow
drops the oldest blocks. A change of IQ pan, rate, stream or UDP binding
invalidates queued samples. Decoders and TCI audio can instead feed their
own bounded queues directly. Device output requires desktop opt-in. A
headless subscriber needs neither an applet nor a virtual audio device.
The automation bridge's `get dax` reports cumulative PCM and IQ block
counts at the producer, plus aggregate bounded subscriber drops. These
counts do not prove playback or audio quality.

## Display and telemetry delivery

`PanadapterStream` assembles complete frames on its existing UDP worker.
`FlexReceiveData` owns bounded pending observations before the first Qt queued
hop. `FlexBackend` emits typed signals on its owner thread; `RadioModel` retains
its existing `panFeed*` signals and derived meter behavior. The native-backend
`spectrumFrameReady`/synthesized-waterfall route stays separate. Demo keeps its legacy
producer.

A session lease parents stream and meter-definition leases. Removal, definition
identity/unit changes, session retirement and destruction revoke old payloads,
including a batch already detached from the queue. Identical definitions retain
queued samples. Full-width unsigned stream IDs remain opaque. A late wire packet
that is indistinguishable from a reused wire ID cannot be identified as old by
this client-only fence; it protects locally admitted work, not invented wire
session identifiers.

| Pending work | Limit and overflow behavior |
|---|---|
| Spectrum | Latest complete frame per stream |
| Waterfall | Up to 32 ordered rows per stream; discard oldest rows, retain radio timecodes |
| Display total | 256 entries / 8 MiB retained vector allocations |
| Meter total | 128 whole packets / 1 MiB; evict oldest complete batches |
| Observation age | Discard queued display/meter data older than 500 ms |
| Owner drain | Up to 16 entries, alternating display/meters, plus one latest telemetry snapshot |
| Admission | 64 streams per display plane, 65,535 bins, 4,096 meter definitions |

The queue posts at most one pending wake, tagged with its session generation.
Nested event loops cannot start a second drain before the detached batch ends.
No queue mutex is held while emitting signals. Consumers recheck leases after
reentrant callbacks. MeterModel also ends a batch when a callback clears or
redefines its metadata. Receipt time is captured before queueing: monotonic time
controls freshness; UTC remains the public observation timestamp. The daemon
projection preserves the original age instead of restarting it at delivery.

## Receive stream management

The model submits the full set of owned panadapter and waterfall IDs through
`IRadioBackend::syncReceiveDisplays`. A waterfall needs a current parent and
a compatible owner. Flex retires removed IDs before admitting replacements.
Within a session, an unchanged ID keeps its lease, partial frames and pending
dBm transition. Starting another session clears the previous registrations
and orphan history even without a disconnect. Only admitted IDs appear in
diagnostics. Sync retries refused IDs, so each refusal increments `rejected`,
including repeated attempts for the same ID.

Removing a pan discards its pixel height and dBm calibration. After a change
of owner or reconnect, the decoder uses 700 pixels until a height is available.
If a configured pan returns without a height, the desktop requests its
widget dimensions once through the normal resize path. The first valid height refreshes FFT scaling and smoothing even
when it matches the previous owner's height.

The decoder returns the dBm scale generation synchronously. A matching status
echo can complete a pending request even when the model value is unchanged.
An ownership change cancels a pending UI edit even if the range is unchanged.
A reply or timeout cannot apply the prior edit to a replacement pan or session.
Live buffer and packet-loss concealment changes run on the UDP worker under
the current binding. Each new bind reloads the saved preferences.

The automation bridge reads a local snapshot of registrations, recently seen
orphan streams and the raw kernel buffer grant. The setup dialog converts the
grant for display. Reset clears orphan observations while preserving the
registration history needed to detect continued traffic. The radio inventory
and its refresh command have independent sources. Demo reports its synthetic
displays directly. A backend without diagnostics returns no snapshot.

## Diagnostics and compatibility

FlexBackend clears the removed stream's sequence history and queued audio
before relaying its status. A reused ID starts fresh. Other streams keep their
pending gaps, and the cumulative loss counter survives removal. RadioModel
retains speaker selection and DAX diagnostics.

The model takes normalized Flex meter batches with their leases and Demo's
typed meter readings. It disconnects its own DAX create, remove and retirement
callbacks when replacing a backend. Reconnects keep those bindings and
invalidate outstanding requests through the DAX session and command tickets.
PCM and IQ subscribers manage their own connections.

A 250 ms worker snapshot preserves cumulative transport bytes, packets, VITA
sequence errors and traffic-category counters. Session end and a UDP bind
retry clear endpoint and timing observations, even when the retry fails.
The snapshot does not enter the TCP-ping/heartbeat path.
The troubleshooting snapshot adds `network.receive_delivery` queue replacement,
drop, rejection and current/peak byte counters. Those are application delivery
statistics, never added to VITA loss or used to change adaptive FPS policy.

FFT dBm calibration, decode-scale generation, waterfall intensity/frequency
bounds, radio auto-black values, meter scaling and derived-meter thresholds are
preserved. The decoder accepts signed near-DC waterfall overhang. Live firmware
qualification is RX-only; testing one Flex model does not limit the shared Flex
protocol implementation to that model.

## Verification

`flex_receive_data_test` covers capacity and count bounds, service fairness,
normalization, definition revision, retired producer leases and wake generations.
`flex_receive_path_test` drives the production decoder on its worker without
opening a radio transport, observes the owner-thread seam/model relays, and checks
reentrant retirement, ID reuse, admission refusal, calibration,
orphan reset, receipt age and telemetry/ping separation.
`flex_display_observation_test` exercises headless ownership changes.
`radio_setup_no_transient_window_test` checks the setup dialog's live readback.
`control_telemetry_test` covers receipt-aware daemon expiry. The focused tests
join the normal full/sanitizer graph without expanding the frozen PR test gate.

Positive session/display/meter/audio convergence is qualified using the private
MCP automation bridge and slice-0 RX harness against real Flex firmware on macOS,
Linux and Windows; build/test results and limitations belong in the PR evidence.
