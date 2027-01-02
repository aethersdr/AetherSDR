# Local display data plane v1

A same-account native client can observe an existing owned panadapter in
`aetherd`. This implements the shared-memory path in
[the engine design](aetherd-headless-engine-design.md) and extends the
[control protocol](aetherd-control-protocol-v1-design.md). A spectrum
observation is a complete vector in increasing frequency order. A waterfall
observation is one actual row, which can cover a different frequency range.
Each has its own cadence, source ordinal and publication sequence. There is
no implied correspondence between ordinal N on the two planes.

This is latest-value delivery. A slow reader loses intermediate observations.
No requests connect a radio, change a display, claim a pan, change a rate at
the radio or convey transmit authority. Frames never enter the control queue.
Only a local observer on a daemon with the service enabled sees its methods
in capability discovery. A negotiated network session or a caller without
observation access receives `auth.grant_denied` for all three methods, before
parameter validation. A local observer on the app-hosted control socket or
another host without the service receives `capability.unavailable`.

## Session and admission

1. Connect through the normal current-user local endpoint. Check the server
   account on the connected native handle before hello. Negotiate v1 and
   require the three capabilities below. Each call uses the same open
   connection and the session ID from hello. A local observer is sufficient.
2. Subscribe to `panadapter` resources for `radio-1`. Select an existing
   snapshot with `value.owned` true. Use its exact `resource.id` and
   `revision`. If multiple pans exist, select explicitly.
3. Send `display.local.open` with exactly these parameters. Both bin counts
   are capacities, independent of the actual incoming width.

```json
{
  "version": 1, "radioSession": "radio-1", "panadapter": "0x40000000",
  "revision": 42, "spectrumBins": 8192, "spectrumHz": 30,
  "waterfallBins": 16384, "waterfallHz": 15
}
```

An enabled plane has 1–65,535 samples and 1–60 Hz, both integers. Set both
values to zero to omit a plane. Enable at least one. Revisions must be exact
positive integers up to 2^53 − 1. The private result contains `version`, the
four accepted limits, `binding` and `nonce` (independent random 32-character
lowercase hexadecimal UUIDs), `bytes` (total rounded allocation) and
`cursorBytes` (rounded cursor region). The binding is the lifetime identity.
Never persist or log the descriptor.

4. Validate and attach both regions with `display::Reader::attach`. The
   reader must claim the cursor exactly once. Call `display.local.ready`
   with only `binding` and `nonce` within five seconds, including attach
   time. One successful transition returns `{"accepted":true}`. On lost
   acknowledgement or a transport error, detach and close the session.
5. Poll `read(Plane)` on one thread. An empty result means no new usable
   publication. Hold the move-only view while using its span. A reader can
   hold one view per plane. Check `current()` and the control connection
   immediately before presentation. Never keep the span after view release.
6. Call `display.local.close` with only `binding`. Success returns
   `{"accepted":true}`. Detach, even if the call fails. Reconnect or resync
   requires a fresh snapshot and binding. A stale close has no effect on
   another lifetime.

| Error | Action |
| --- | --- |
| `auth.grant_denied` | Requires a local session with observation access. |
| `capability.unavailable` | Check capability, session resync, connection and native memory availability. |
| `request.invalid_params` | Check exact field set, types, limits and version. |
| `resource.not_found` | Refresh ownership or discard the retired handle. |
| `request.conflict` | Refresh a stale revision or finish a pending attachment. Obtain a new descriptor after a failed first ready. |
| `transport.limit_exceeded` | Close unused bindings, lower requested capacity or rate, or retry later. |

These are fixed v1 contract limits, separate from the `limits` object in
`hello` and `capabilities.get`. Each session may have one pending open and
eight total bindings. The daemon allows 32 bindings across sessions.
Admission charges pending and live bindings at full capacity. The
daemon accepts up to 64 allocation attempts per one-second window, 64 MiB of
rounded mapped storage plus a 4096-byte allowance per binding **within**
that cap, and 128 MiB/s summed over slot stride times requested Hz. A burst
can include the first observation of every admitted plane. These are
reservation limits, not measurements of total RSS. An external process may
retain its own mapping after retirement. A failed allocation rolls back
both regions and the reservation. An oversized input ends the binding with
status 3. Reopen with sufficient capacity. There is no truncation.

## Meaning and freshness

The publisher runs on the existing model thread and subscribes to the live
feed only after ready. It checks the pan identity, live ownership, stream
IDs and model lifetime. A late first waterfall can join the original pan.
An established waterfall replacement, pan removal or reclaim, owner change,
backend rebuild, radio disconnect, session end, revocation or resync retires
the binding. Resync takes effect even if a new baseline replaces its notice.
Control event sequencing is independent of display publication.

Spectrum bounds use reported model geometry at ingress. This cannot recover
the radio's capture-time tuning or distinguish an upstream late frame.
Geometry changes invalidate the previous publication even across a round
trip to the original center. Frequencies are in the model's original domain.
No RF/IF translation is applied or inferred. A clear bounds flag withholds
frequency labels. Preserve each row's signed native bounds, including wider
coverage, timecode wrap and any auto-black value. Zero can be a valid black
level. Coherent rows already contain same-scale samples.

A valid decode range and generation describe how the input was decoded.
Pixel-encoded bins with no confirmed height have unspecified level accuracy.
On a headless radio the existing feed may be very narrow or almost flat,
since there is no desktop widget supplying dimensions. This transport
preserves those samples. Treat relative and unspecified levels as unsuitable
for absolute signal reports. Original emission time can be zero when source
instrumentation is disabled. Use the host monotonic publication clock for age.

The two integer rate accumulators start with one frame plus one clock tick
of credit. Each admitted frame costs 10^9 units. Add elapsed nanoseconds
times negotiated Hz, capped at two frames. After two periods of silence
restart with the initial credit. Each input can supply at most one frame.
Do not replay after a pause. Discard nonfinite samples without spending
publication credit. The offered ordinal advances before rate and sample
validation. Published sequences start at 1 and advance on success only.

Track waiting for the first observation separately from staleness. After
the first frame call `stale(plane, expectedPeriodMs)` with the slower source
or negotiated interval. The limit is the greater of one second and three
intervals. The diagnostic initially allows six seconds per row and estimates
subsequent intervals from arrivals. A speed control is not a duration. A
retained view can stay readable after retirement. Drop it on stale state,
socket loss, resync, suspend or any ambiguity in continuity. Require a fresh
publication before resuming.

## Native layout

Supported hosts are little-endian macOS, Linux and Windows with IEEE-754
binary32 and aligned lock-free 64-bit atomic operations. No Qt objects,
process pointers or serialized control envelopes appear in the mappings.
Use the first 24 characters of the binding as the suffix. The data name is
`add` plus suffix, the cursor name `adc` plus suffix. Prefix with `/` on
POSIX and `Local\\` on Windows. Clients do not supply names. Each data
view is read-only in the reader. Its cursor is read/write.

Both regions begin with this identical header. Integer fields are unsigned
little-endian unless marked signed. Reserved bytes are ignored.

| Offset | Type | Value |
| --- | --- | --- |
| 0 | 4 bytes | ASCII ADSP |
| 4 | u32 | 1 |
| 8, 24 | 16 bytes each | binding, nonce decoded in hex string order |
| 40, 44 | u32 | spectrum and waterfall capacities |
| 48, 52 | u32 | spectrum and waterfall Hz |
| 56 | u64 | total rounded bytes |

Data starts at byte 128. Spectrum slots precede waterfall slots. Each enabled
plane has three slots of stride `roundUp(128 + 4 * capacity, 64)`. Cursor
size is 256 bytes before rounding. Round each region separately to the host
page size on POSIX or 65,536 on Windows. Verify both headers and lengths
against the descriptor before claiming. For a two-bin spectrum at 60 Hz with
waterfall disabled the first eight bytes are `41 44 53 50 01 00 00 00`,
stride is 192, and the first samples at byte 256 for −1 and +0.5 are
`00 00 80 bf 00 00 00 3f`.

| Offset within a data slot | Type | Meaning |
| --- | --- | --- |
| 0, 8, 16 | u64 | publication sequence, source ordinal, geometry revision |
| 24, 32 | i64 | original emission ns, host monotonic publication ms |
| 40, 48 | f64 | lower and upper MHz |
| 56 | u64 | decode generation, zero if absent |
| 64, 68 | f32 | decode minimum and maximum |
| 72, 76 | u32 | row timecode, auto-black |
| 80 | u32 | sample count from 1 through capacity |
| 84 | u32 | 0 unspecified, 1 dBm, 2 relative, 3 intensity |
| 88 | u32 | bits 0 bounds known, 1 coherent, 2 black present. Others zero. |
| 128 | f32 array | contiguous finite samples |

The cursor at offset 64 holds status (0 pending, 1 live, 2 retired, 3
oversize), at 72 a reader claim (compare-exchange 0 to 1). The spectrum and
waterfall control blocks begin at 128 and 192. Each has a publication token
at +0, pin at +8, invalidation floor at +16 and latest publication ms at +24.
All are aligned u64 words accessed through sequentially consistent atomics.

The writer chooses a slot other than its private current slot and the pin
(0–2, or 3 for empty). It copies once, finishes the metadata and publishes
`(sequence << 2) | slot`. Zero token means no eligible frame. Retire before
sequence wrap or on a malformed pin. The reader loads the token, claims the
pin and rechecks the complete token, live status and floor before reading.
If a writer already passed its pin check for reuse, an intervening token
change is visible on that recheck. Otherwise it sees the pin before reuse.
There is no retry loop. Release the pin only after the last sample access.
A floor invalidates all sequences at or below it. A view keeps both mappings
alive even when its reader detaches.

The trust boundary is the OS account. The cursor is cooperative, and this
protocol does not isolate mutually hostile code within one account. POSIX
uses exclusive owner-only creation, checks ownership and size, and reserves
Linux backing with fallocate before mapping. Pending names have per-endpoint
markers under the private runtime directory. After a crash the next owner
of that endpoint recovers only marked objects. Names are unlinked on ready
or rollback. Windows uses noninheritable page-file-backed objects scoped to
the current user and session. The creator keeps the handles through attach,
then closes them while the mapped views retain the pages.

## Validation

Build `aetherd_display_probe` explicitly. Pass `--socket NAME`. The daemon's
default name is `aetherd-v1`. Optional arguments are `--pan ID`, `--bins N`,
`--hz N`, `--seconds N`, `--hold-ms N` and
`--plot new-file.pgm`. On a retryable revision conflict, the probe refreshes
the same pan with `resource.get` and retries once if it is still owned.
It never repeats an open after a missing reply.

The plot shows the last spectrum above up to 1024 waterfall rows in
arrival order with white gap markers. Each trace is
normalized independently across its own width and range. It is unsuitable
for comparing calibrated amplitudes or absolute horizontal positions across
different spans. Treat the plot and validation output as private station data.

For isolated diagnostics only, set `AETHER_DISPLAY_VALIDATE=1` on the daemon
and pass `--validate` to a single probe. Compare the first and every tenth
subsequent published observation on each plane by sequence and SHA-256 over
the binding, plane, logical metadata and entire sample span. Source tracing
adds work and writes to stderr. Keep it off in normal use. The native
`control_local_display_test --soak` runs an independent reader for 30 minutes
without a radio and requires 95% delivery on each plane. The short test
checks that the reader reaches the final spectrum and row of each burst,
allowing intermediate observations to be skipped. Standard tests cover byte
vectors, corruption, lifetime, admission, pacing and session authorization.
