# Paired display protocol v1

This optional extension to [control v1](aetherd-control-protocol-v1-design.md) uses
the existing [paired WebSocket](aetherd-remote-clients.md). The same listener,
credential, tunnel checks, TLS pin, four network slots and control budget apply.
The engine alone owns the radio. Delivery settings do not call radio controls.
The local socket does not advertise these methods. A client never sends binary
frames. A server never sends display data before a successful open.

## Negotiate

Keep hello unchanged. Require all three capabilities `display.remote.open`,
`display.remote.close` and `display.remote.ack`. The engine advertises them
only for network observers with a provider. Both remote scopes can observe.
Obtain an atomic resource snapshot first. Use its subscription covering the
exact owned panadapter, radio session and current pan revision. IDs that can
exceed the JSON safe integer range use canonical positive decimal strings.

```json
{"v":1,"id":"7","sessionId":"session","method":"display.remote.open","params":{"subscription":"sub-1","radioSession":"radio-1","pan":"0x40000000","revision":"24","version":1,"format":"f32le","view":{"spectrumHz":30,"waterfallHz":30,"bins":8192,"samples":16384,"peak":false}}}
```

The result contains `binding` (string), its equal nonzero u32 `alias` (number),
`epoch`, version, format, accepted view, centerHz, bandwidthHz and available
dbmRange and cadence. Each connection allocates increasing aliases. The view
is exact or rejected. Each rate is 0–60 Hz. Zero disables that plane. At least
one must be enabled. The sample capacities are 1–65504 and 1–65508 respectively.

- Add `"replace":"1"` to the open parameters to replace binding 1 for the same
  subscription and pan. A refusal leaves the old stream live. A new binding
  starts after its reply and waits for fresh observations.
- Close with `display.remote.close` and `{"binding":"1"}`. A stale close has no
  effect on any newer view. Confirm a new open before resuming.
- Return cumulative credit with `display.remote.ack` and `{"ordinal":"35"}`.
  ACK the highest contiguous delivery consumed or deliberately discarded,
  including late frames for retired views. Repeated ACKs refund nothing.
  Future ordinals are invalid. A gap or invalid frame ends the transport.
- `display.remote.state` carries a session, binding, plane, state and cumulative
  source, sent and skipped counters. It does not advance the resource sequence.
  States include waiting, active, invalid, oversize, throttled and retired.
  The client tracks stale delivery separately.
- Unsubscribe, resync, authorization loss, replacement and source teardown
  retire unsent work. Already queued bytes stay charged until ACK or disconnect.
  Reconcile a new snapshot before opening again after resync.

## One binary message

Use reassembled WebSocket messages, little endian integers and IEEE 754
floating point. The total limit is 262144 bytes. Never align by casting a
native structure. Reject reserved flags, zero identity or sequence, invalid
lengths, nonfinite values, inconsistent dimensions or contradictory provenance.

| Offset | Type | Meaning |
|---|---|---|
| 0 | 4 bytes | ASCII AEDP |
| 4, 5 | u8 each | version 1, kind 1 spectrum or 2 waterfall |
| 6 | u16 | flags below |
| 8, 12, 16, 20 | u32 each | payload bytes, native count, delivered count, source pixel height (zero unknown) |
| 24, 32 | u64 each | binding and geometry epoch |
| 40, 48 | u64 each | socket delivery ordinal and per-source, per-plane observation ordinal |
| 56 | u64 | pan resource revision at dispatch |
| 64, 72 | i64, u64 | center and span in Hz, both zero when geometry is unknown |

Flag values are 1 for known geometry, 2 for peak projection, 4 for coherent
spectrum coverage, 8 for present hardware black level, 16 for calibrated dBm,
32 for relative dBFS and 64 for pixel-range encoding. Bits 16 and 32 are
mutually exclusive. Neither means unknown calibration. Unknown pixel height
cannot assert calibration. No viewer draws unknown geometry. Epochs distinguish
a return to previous axes. Radio timecodes may wrap. Source timestamps are
process-local nanoseconds. Use the viewer's clock to time rendering.

**Spectrum** uses [AESP v1](../src/core/control/SpectrumFrameTap.h) at offset 80.
The 48-byte header contains AESP, u8 version 1, u8 kind 1, u16 zero, u32 alias,
u32 delivered count, u64 tap sequence, i64 emission time, u64 range generation,
then float32 minimum and maximum dBm. A nonzero generation requires a plausible
range. Zero denotes absolute bins. Follow with delivered float32 bins in
ascending frequency. Never ACK the tap sequence. The outer header limits this
message to 65504 bins. For a requested peak cap M smaller than N input bins,
take the maximum of each half-open interval [floor(iN/M), floor((i+1)N/M)).
The full input can have up to 65535 bins. No cropping, padding or interpolation.

**Waterfall** uses a 32-byte prefix at offset 80. Two float64 values give the
low and high edges in MHz, then u32 timecode, u32 auto black, and i64 emission
time. Follow with up to 65508 native float32 samples. Low may be negative.
Bit 4 marks already coherent coverage. Otherwise preserve native intensities.
Bit 8 distinguishes a genuine zero level from absence. Clear the field when
absent. Rows can have different widths, coverage and cadence from the trace.

## Budgets and evidence

Share the latest validated observation per plane and reuse current projections.
Limit each socket to eight pans, 2 MiB of simultaneous view capacity and
3 MiB/s of requested full-width traffic including headers. Charge only successful
writes, at most 256 messages or 1 MiB unacknowledged. A display write cannot
take queued output over 512 KiB or half the transport limit. Reserve scheduling
turns for control. ACK periodically, including the last partial batch. Stalling
one viewer cannot accumulate a history queue.

[Known bytes](../tests/remote_display_vectors.txt) cover one projected spectrum
and one native row, one hex message per line. The independent decoder accepts
a single binary file. Run from the checkout root after building the targets.

```sh
python3 -B tests/remote_display_decoder_test.py
python3 tools/decode_remote_display.py message.bin
"$BUILD/remote_display_codec_test" tests/remote_display_vectors.txt
"$BUILD/remote_display_loopback_test"
"$BUILD/remote_display_loopback_test" --benchmark
"$BUILD/aetherd_remote_display_probe" --engine "$FINGERPRINT" --seconds 20 \
  --replace '{"spectrumHz":10,"waterfallHz":5,"bins":1024,"samples":16384,"peak":true}'
```

The benchmark uses its own ephemeral loopback WSS listener. It measures
1800 seconds with one viewer and a separate 1800 seconds with both viewers,
after equal warmups. Native input is 2048 bins at 30 Hz and 2460 samples at
15 Hz. The second viewer uses 1024 peaks at 10 Hz and native rows at 5 Hz.
Require at least 95% of each fixed count and 1500 native spectra per full
minute. Compare the JSON reports and sample CPU and RSS externally. Use
`--slow-ms 3000` on a separate probe to exercise backpressure outside the timed
run. The probe requires an existing keychain-backed pairing. See the
[operator guide](user/docs/remote-display.md) for usage and troubleshooting.

## Local delivery diagnostics

Set `AETHERSDR_REMOTE_DISPLAY_TRACE=1` in a test process and capture its
protocol log. This is off by default. Limit the capture interval as it emits
one record per publication. A plane is 0 for spectrum and 1 for waterfall.

- `display.send` records alias, plane, delivery ordinal, source ordinal,
  native and sent widths, input and output checksums, message bytes, queued
  socket bytes before writing, unacknowledged bytes, replaced snapshots and
  elapsed nanoseconds since source emission (−1 if absent), then elapsed
  nanoseconds since the model offered the observation.
- `display.receive` records the first six identifiers and widths in the same
  order, then the decoded checksum, message bytes, skipped source observations
  and most recently confirmed credit ordinal. A skipped observation includes
  deliberate rate reduction. It does not measure radio packet loss.
- `display.present` records plane, delivery ordinal, width and local nanoseconds
  from receipt to widget update. Confirm actual drawing separately with trace
  sequence, row history and screen captures. Renderer updates can coalesce.

Match a single socket's records by delivery ordinal. Checksums use Qt's
16-bit checksum over float bytes on little-endian hosts for comparison only.
Do not subtract timestamps from different machines.
