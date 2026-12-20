# HF 300-Baud Modem — Reliability Research and Roadmap

Companion to [`MODEM.md`](MODEM.md). `MODEM.md` is the *decoder* logbook — the
capture-replay experiment history that produced the earlier 21-lane HF demod.
This file covers everything above and around it: the connected-mode data link,
channel access, and the sensitivity work that is still open.

Scope is the **300 baud HF AFSK profile** (1600/1800 Hz, 24 kHz sample rate) as
used by AetherModem's Terminal tab and the Personal Mailbox System. The VHF
1200 profile shares almost all of this code and is called out where it differs.

---

## 1. Why HF is not "VHF but slower"

Every timing constant in the connected-mode stack was originally sized for
1200-baud VHF FM. At 300 baud the same numbers are not merely conservative,
they are *physically impossible*. The airtime arithmetic:

| Component | Bits | Seconds @ 300 baud |
| --- | ---: | ---: |
| TX preamble, 80 flags (`kTxPreambleFlags`) | 640 | 2.13 |
| I-frame, paclen 128 (146 bytes on air) | 1191 | 3.97 |
| TX postamble, 8 flags | 64 | 0.21 |
| PTT lead + DAX settle + TX tail | — | 0.50 |
| **Our own keyed time for one I-frame** | | **6.81** |

The shipped T1 was **6000 ms**, started at the moment the frame was queued.
T1 therefore expired roughly 0.8 s *before we stopped transmitting* — before
the peer could have heard the frame, let alone answered it. Every I-frame
timed out, retransmitted, and the link died after N2 = 8 tries and about a
minute of continuous keying.

This is the root cause of "HF connected mode doesn't work". It is arithmetic,
not tuning: no amount of decoder sensitivity work could have fixed it.

**The general rule this file exists to enforce:** any constant expressed in
milliseconds that interacts with the air interface must be *derived from the
baud rate and the framing*, never hardcoded. See §3.

---

## 2. What the link layer looked like before this work

Findings from the review that motivated the current change set. Items marked
✅ are addressed on this branch; items marked ⏳ are on the roadmap in §6.

### Link timing
- ✅ **T1 shorter than one transmission** (above). Fixed by the airtime model.
- ✅ **paclen 128 on HF** — a 4.0 s frame on a QSB-prone path is a coin flip,
  and AX.25 has no partial-frame recovery: one hit destroys the whole frame.
  HF now defaults to 64.
- ✅ **Adaptive T1.** Auto starts from the route and framing model. Clean
  I-frame acknowledgments then update the round-trip estimate (§3).

### Link liveness
- ✅ **No T3.** With no I-frames outstanding, T1 is stopped, so a link whose
  peer has vanished stays `Connected` forever. The terminal displays a false
  "Connected to X" indefinitely; the single-caller mailbox is locked out
  permanently, because a SABM from any other station is answered with DM.
- ✅ **Unbounded REJ recovery.** The REJ handler reset the retry counter on
  every REJ, so a peer stuck REJ-ing never drove us to N2 — we would
  retransmit forever.
- ✅ **Retry counter reset without progress.** `ackUpTo()` cleared the retry
  counter even when N(R) acknowledged nothing new, so a peer repeating a
  stale RR could hold the link in a permanent retransmit loop. A separate
  N2 budget bounds resends triggered by busy/ready transitions, REJ and
  SREJ until the peer acknowledges new data. Final responses to a poll
  cannot replenish that budget.

- ✅ **SABME silently ignored.** Only SABM (0x2F) was decoded; SABME (0x6F)
  fell through to `Unknown` and got no reply at all. Peers that try AX.25 v2.2
  first — Direwolf among them — burn their entire retry budget before falling
  back to v2.0. We are mod-8 only, so the correct answer is a prompt DM, which
  makes the peer fall back immediately.

### Mailbox
- ✅ **No session inactivity timeout** — see T3 above; the mailbox needs its
  own timeout as well, because a caller can hold a *live* link open forever
  without ever sending a command.
- ✅ **Unbounded inbound line buffer** — a peer that never sends CR grew
  `m_lineBuffer` without limit.

### Channel access
The shared half-duplex queue uses the carrier detector (§5.2) while the
receiver is enabled. A clear indication is no guarantee that the channel is
free.

- A frame never keys while the detector reports busy. If the channel is busy
  60 s after the frame first had to wait, it is dropped and logged. A connected link treats that like a frame
  lost on the air: T1 retries it and N2 ends the link.
- After the channel clears or a packet is received, wait 100 ms at 1200 baud
  or 200 ms at 300 baud (DWAIT).
- Then draw once per slot, on an idle channel too: 64 chances in 256, 100 ms
  slots, at most 20 deferrals. Each station draws its own random sequence.
  Digipeats skip the draw.
- A KISS client's slot time, persistence, preamble, tail and full-duplex
  settings apply to its own frames only.
- On HF the detector can stay busy after a packet ends, typically for about
  1 s and rarely for more than 10 s. A reply waits that long.

### Instrumentation
- ✅ **No round-trip measurement.** There was no way to tell whether T1 was
  too short, too long, or right — the single most important number for tuning
  an HF link, and it was not recorded anywhere.

---

## 3. The airtime model

`src/core/tnc/Ax25LinkTiming.h` is now the single source of truth for "how
long does this take on the air". It is pure arithmetic, no Qt, unit-tested.

```
onAirBytes = 14 (addresses) + 7·digiHops + 1 (control)
           + (info ? 1 (PID) + infoBytes : 0) + 2 (FCS)
frameBits  = onAirBytes · 8 · 1.02        // bit-stuffing allowance
           + (preambleFlags + postambleFlags) · 8
airtimeMs  = frameBits · 1000 / baud
```

T1 must cover a full round trip: our frame out, the peer's turnaround, its
supervisory reply back, plus a margin.

```
iAirMs      = airtime(paclen)
replyAirMs  = airtime(no info)
ourFrameMs  = iAirMs + localTxOverheadMs
peerReplyMs = replyAirMs + peerTurnaroundMs
relayMs     = digiHops · (iAirMs + replyAirMs + 2 · digiTurnaroundMs)
roundTripMs = ourFrameMs + peerReplyMs + relayMs
initialT1   = clamp(1.5 · roundTripMs, 2000, 60000)
```

The model adds 350 ms for each digipeater turnaround in each direction.
Each hop also increases the address field on both legs. A settings refresh
retains the active path. The 60 s ceiling still applies on long HF routes,
even if the modelled round trip itself exceeds it.

Direct paths with default preambles, eight trailing flags and a 500 ms
keying budget (200 ms lead, 150 ms settle and 150 ms tail) give these
initial estimates.

| Profile | paclen | Our frame | Peer reply | Round trip | **T1** |
| --- | ---: | ---: | ---: | ---: | ---: |
| HF 300 | 64 | 5.08 s | 3.31 s | 8.39 s | **12.6 s** |
| HF 300 | 128 | 6.82 s | 3.31 s | 10.1 s | **15.2 s** |
| VHF 1200 | 128 | 1.97 s | 1.10 s | 3.07 s | **4.6 s** |

**Automatic T1** uses smoothed RTT plus four times the RTT variation.
The first clean sample seeds the mean and a quarter of that sample
seeds the variation. The floor is the larger of 2 s and 1.15 times the
modelled round trip, capped at 60 s. Retransmitted frames contribute no
samples. In the modem queue, only a matching raw frame can start the
measurement or complete the pending TX wait. A watchdog covers the queue
and key-up interval. A manual retry value disables RTT adjustment.

Retries add 15% per attempt up to 1.5× for direct 1200 baud, and 50%
up to 3× for HF or relayed paths, with up to 10% jitter and the 60 s cap.
On timeout, multiple outstanding frames or at least 64 unacknowledged
payload bytes can prompt a short RR poll before a full retransmission.
Short single commands retry directly. Terminal defaults to 10 tries
on both profiles and Mailbox uses 8.

**Packet length** applies to new segments. From the second retry, a
reduction halves the limit down to 32 bytes. Four clean acknowledgments
allow 16 bytes of growth toward the configured and negotiated bounds.
Shorter frames can reduce exposure to individual errors. They cost extra
key-ups and acknowledgments and may use more airtime during a deep fade.

**T2** defers acknowledgments during a burst. Its target is one third of
T1, raised to at least 2.2 s on VHF or 4.5 s on HF, then limited to half
of T1 and the range 0.5–10 s. Direct VHF at the default settings changes
from about 1.53 s to 2.2 s. A busy channel can add eight 250 ms deferrals
before the reply joins the TX queue. A peer with a short retry timer
may retransmit before that acknowledgment arrives.

**T3** (idle-link poll) is derived from T1 as `10 · T1`, floored at 60 s and
capped at 300 s — long enough not to be chatty on a shared channel, short
enough to notice a dead peer within a couple of minutes.

---

## 4. Instrumentation for the HF soak

New logging category **`aether.ax25.link`** (`lcAx25Link`), Info by default so
it lands in a support log captured without foreknowledge — same reasoning as
`aether.hl2`.

What it records:

- **On connect** — the whole timing contract in one line: baud, preamble
  flags, paclen, configured T1/T2/T3, modelled I-frame airtime, and modelled
  round trip. If the link then misbehaves, this line says whether the settings
  were even plausible.
- **Per-ack round-trip samples** — measured from first transmission of an
  I-frame to the ack that covers it. Retransmitted frames are excluded
  (Karn's algorithm) because their RTT is ambiguous.
- **On T1 expiry** — configured T1 against observed RTT, with an explicit
  `T1_TOO_SHORT` marker when the average measured round trip exceeds T1. That
  marker is the single grep that answers "is the timing wrong, or is the
  channel bad?"
- **On disconnect** — a session summary: duration, payload bytes each way,
  effective throughput, retransmit ratio, and RTT min/avg/max.

The soak this was built for: PMS answering on the FlexRadio, Terminal calling
from the Hermes-Lite 2, both running at once so each side of the link is
independently instrumented.

---

## 5. Sensitivity — where the decoder actually loses frames

### 5.1 Confidence and FCS repair

Each slicer records the tone and confidence for each symbol. A burst can
yield multiple copies. The decoder tries exact reception first within each
audio block, then single-symbol repair, confidence-weighted combining and
two-symbol repair. The default level is 2. A valid CRC after a search is
evidence of a possible decode, not a guarantee of the original bytes. The
offline replay tool accepts levels 0, 1 and 2 for comparison.

### 5.2 Timing recovery

Each slicer has a digital phase-locked loop. HDLC preamble and frame state
select the tracking inertia.

Carrier detection reports busy when either of two checks passes:

- **Flag lock.** Four aligned flags, in two lanes on banks of four or more. It
  catches a preamble early. It expires after the longest frame the receiver
  accepts.
- **Clock lock.** Enough lanes (8 on HF, 7 on VHF) whose data transitions fall
  close to their bit clock. It holds through damaged frames and catches a
  transmission joined partway. A lane that recently went eight bits without a
  transition does not count, because bit stuffing rules that out in a packet
  and power-line noise does it often.

The clock measurement only observes the loop, so it cannot change decoding. On
HF, packet signals near the decoding limit and steady pulse trains at exactly
50, 60 or 100 Hz are the two cases it can get wrong.

### 5.3 Frequency coverage

The HF bank decimates 24 kHz to 6 kHz. Nine I/Q offsets from −100 to +100 Hz
at 25 Hz intervals each feed seven slicers. Seven FM discriminator slicers
cover DC offsets equivalent to ±75 Hz. The receiver has 70 lanes in all.

### 5.4 Receive gate

Level tracking uses a one-second time constant. Opening or closing the
level gate leaves demodulation running so a quiet packet can span the
transition. Broadband level alone does not assert carrier detect.

### 5.5 Duplicate suppression

A 100 ms window collapses simultaneous copies from different lanes. The
signature includes the traversed digipeater path. A later retry can be
delivered even if it contains identical data.

## 5.6 Measured baseline — first working HF session

2026-07-31, HL2 mailbox (KI6BCJ-10) ↔ FlexRadio terminal (KI6BCJ-12), 21.100
MHz, 5 W. 537 bytes delivered over 330 s. Both sides logging `aether.ax25.link`.

| | mailbox (TX side) | terminal (RX side) |
| --- | --- | --- |
| I-frames sent / resent | 9 / 20 | 1 / 0 |
| I-frames received | 1 | 9 |
| Duplicates re-acked | 0 | 3 |
| Sequence gaps dropped | 0 | 0 |
| T1 timeouts | 21 | 0 |
| Measured RTT | 6900 / 7424 / 7948 ms | — |

**Frame error rate = 1 − 12/29 = 59%.** The mailbox made 29 I-frame
transmissions; the terminal decoded 12 of them (9 new + 3 duplicates). Every
frame arrived *eventually* — nothing was permanently lost — but well over half
of all transmissions did not decode.

What this settles:

- **Timing is not the problem.** Measured RTT 6.9–7.9 s against T1 12.6 s is
  36–45% headroom, and the model's 8.4 s estimate is if anything pessimistic.
  The earlier 11.7 s sample that suggested T1 was too tight was an outlier
  (almost certainly a T2-deferred ack). The peer-turnaround allowance does
  **not** need raising.
- **Pacing is not the problem.** Stretch 0.97–0.99x on the HL2 (max chunk gap
  46–66 ms) and 0.96–0.97x on the Flex (21–22 ms, zero late chunks), both well
  inside the 120 ms lead cushion.
- **Decodes are clean or absent.** Confidence 0.89–1.03 on everything that got
  through, clustered near 1.0 — the all-or-nothing FCS signature. There is no
  partial-copy middle ground, which is what makes frame *length* so expensive.

### The airtime budget, at 80 flags / paclen 64

| Component | Data frame | Acknowledgement |
| --- | ---: | ---: |
| **Preamble (80 flags)** | **2.13 s (42%)** | **2.13 s (65%)** |
| Payload + header + FCS | 2.23 s | 0.46 s |
| Postamble | 0.21 s | 0.21 s |
| PTT lead + settle + tail | 0.50 s | 0.50 s |
| **Total** | **5.07 s** | **3.30 s** |

One clean exchange costs 8.4 s to move 64 bytes. Observed throughput was
1.6 B/s — about 4% of the 300-baud channel — with roughly 168 s of the 330 s
actually radiating.

### The TXDELAY sweep

The preamble is the largest single term and the only one that shortens **both**
directions, so it is the first thing to tune. `Ax25DemodConfig::txPreambleFlags`
(0 = profile default) is now an operator knob — Terminal tab "TXD flags", or
`modem preamble <flags|auto>` over the bridge — and both the modulator and the
airtime model read it through `ax25EffectiveTxPreambleFlags()`, so the timers
re-derive on their own. Verified:

| TXD flags | I-frame airtime | modelled RTT | derived T1 |
| ---: | ---: | ---: | ---: |
| 80 (default) | 4577 ms | 8386 ms | 12579 ms |
| 32 | 3297 ms | 5826 ms | 8739 ms |
| 24 | 3084 ms | 5400 ms | 8100 ms |

**Protocol.** Sweep 80 → 48 → 32 → 24, two sessions per setting, and score on
frame error rate — *not* throughput. FER is computed by pairing the two session
summaries:

```
FER = 1 − (peer.rxDecoded / self.txAttempts)
    = 1 − ((peer.iRcvd + peer.iDuplicate) / (self.iSent + self.iResent))
```

Both halves are in the `link status` verb's `quality` block. FER is the right
score because it counts transmissions against decodes and is therefore immune
to T1 behaviour — timing changes cannot skew it, whereas throughput conflates
everything. At ~29 transmissions per session a single estimate carries roughly
±10%, hence two sessions per point.

Expected: 32 flags takes an exchange from 8.4 s to ~5.4 s (−36%), and shorter
frames should lower FER as well, so the two gains compound. Too few flags and
the far end's AGC and PLL cannot settle and it copies nothing — that floor is
what the sweep is looking for.

For preamble comparisons, keep retry settings fixed and record measured
RTT alongside airtime. Automatic T1 tracks the measured RTT, so changing
the preamble also changes the timer. A short timeout can make a late
acknowledgment look like a lost frame.

---

## 6. Roadmap

Checked items describe the current implementation. Open items still need work.

1. ✅ **Profile-derived T1 and paclen** (§3) — without this nothing else about
   HF connected mode is testable.
2. ✅ **Link liveness**: T3 idle poll, bounded REJ recovery, retry-on-progress,
   SABME → DM, mailbox inactivity timeout and line-buffer cap (§2).
3. ✅ **Channel access** with bounded carrier sensing, DWAIT and slotted
   contention (§2).
4. ✅ **Confidence-ranked FCS repair** (§5.1).
5. ✅ **Timing recovery and frequency-offset lanes** (§5.2, §5.3).
6. ✅ **Adaptive T1** with route-aware estimates and measured RTT (§3).
7. ⏳ **Mistuning readout** (§5.3) — small, and immediately useful to an
   operator hunting a marginal HF path.
8. ⏳ **File transfer — YAPP** (§7). Works without anything below it, but only
   stops being painful once `MAXFRAME` can exceed 1.
9. ⏳ **Single-keyup multi-frame TX.** Build several I-frames into one audio
   burst so `MAXFRAME` can rise above 1. This is the throughput ceiling today:
   with a window of 1, every frame costs a full radio turnaround. Highest-value
   change for file transfer, more than the protocol choice.
10. ⏳ **FEC — IL2P or FX.25.** Reed-Solomon around AX.25 turns marginal frames
    into good ones instead of retransmitting them. On a long HF session — and
    on any file transfer, where hundreds of consecutive frames must all pass
    FCS — this is arguably a prerequisite rather than an enhancement. Same axis
    as §5.1, one layer down.
11. ⏳ **TX preamble review.** HF's 80 flags is 2.13 s of dead air per frame,
    the single largest term in the airtime budget. Real HF TNCs use far less.
    Shortening it would nearly halve frame airtime — but it protects the *far*
    end's AGC and PLL, so it cannot be changed on our own authority. Needs an
    A/B against a real BBS before touching, and it is deliberately left alone
    here: the airtime model reads the constant, so if it ever drops, T1 tracks
    it automatically.

### Deliberately deferred

- **Terminal autoanswer.** `Ax25Connection` is symmetric: it accepts any SABM
  addressed to its local address regardless of role, so the Terminal is
  already an answering station. An unsolicited inbound connect to MYCALL is
  accepted silently and yanks the operator into converse mode mid-typing.
  There should be a setting, defaulting to off — the PMS is the thing meant to
  answer. Not addressed here by decision, not oversight.
- **Callsign collision guard.** The PMS and the Terminal are both fed every
  decoded frame unconditionally, with nothing preventing an operator from
  configuring the same callsign in both. If MYCALL equals the PMS listen or
  alias address, *both* state machines answer the same SABM — two UAs on the
  air, two sessions believing they own the peer, duelling acks. Belongs with
  the autoanswer setting.

## 7. File transfer

**Direction chosen: YAPP**, for both the Terminal and the PMS.

The rationale is interop, not elegance. The Terminal's value is dialing BBSes
we do not control, and YAPP is what those BBSes speak — it is the native
binary-transfer protocol of the AX.25 packet BBS world. A protocol of our own
design would work only against our own mailbox, which is the one case the user
already has other options for. Implementing YAPP on both sides means the
Terminal can pull files from real packet BBSes, and other people's terminals
can transfer against our PMS.

### 7.1 The constraint that governs every decision here

At these speeds **turnarounds dominate, not bit rate.** One HF round trip is
~8.4 s (§3). A protocol that acknowledges every block therefore moves one
paclen per round trip:

```
64 bytes / 8.4 s ≈ 7.6 B/s        against a 37.5 B/s channel
```

— roughly 80% of the link thrown away on protocol chatter. So the data phase
must **stream, with no application-layer acknowledgements**, and let AX.25's
own window carry the reliability.

This is also the whole reason the obvious candidates are wrong:

| Protocol | Verdict |
| --- | --- |
| **YAPP** | **Chosen.** Native to AX.25 BBSes, does not re-do error control, interops with stations we do not control. |
| **XMODEM / YMODEM** | Disqualified. Stop-and-wait: one block per round trip, by construction. |
| **ZMODEM** | Poor fit. Designed for a full-duplex reliable stream; its ZRPOS rewind fights AX.25's own retransmit, and it degenerates badly on half duplex with multi-second turnarounds. |
| **Kermit** (long packets + sliding window) | Workable and famously robust, but its value is surviving 7-bit, flow-controlled, lossy paths — none of which apply here. Pays for machinery we do not need. |
| **FBB B1F/B2F** | Best answer *if* Winlink interop ever becomes a goal for the PMS: compression and resume built in, and it is what Winlink speaks. Worth revisiting as a second protocol, not a replacement for YAPP. |

### 7.2 Do not duplicate the ARQ

`Ax25Connection` already provides reliable, ordered, error-free, 8-bit-clean
delivery: FCS validation, REJ, sequenced retransmit. Any file protocol that
brings its own error correction pays twice — two retransmit timers fighting
each other, and two sets of checksums on a link where every byte costs a third
of a second. What is genuinely needed on top of AX.25 is only *metadata,
framing, compression, and resume*. YAPP is a good fit precisely because it was
designed against this link layer and assumes it.

### 7.3 Open question to settle before implementing

**Read the YAPP spec first.** Its exact acknowledgement discipline in the data
phase needs verifying: the recollection driving this choice is that YAPP
streams data blocks rather than acking each one, but that is not verified here,
and if it does ack per block it collides head-on with §7.1. That single fact
determines whether YAPP is usable as-is on HF, needs a streaming variant, or
should be restricted to the VHF profile. Settle it before writing code.

### 7.4 Prerequisites in our code

1. **`sendData()` has no backpressure.** It appends straight into
   `m_sendBuffer` with no cap, so a 200 KB file means 200 KB queued in RAM
   draining at ~30 B/s with no clean cancel. Needs a `bytesQueued()` accessor
   and a ready-for-more signal so the sender paces against the link.
2. **An explicit binary mode switch.** `PmsMailbox::onLinkData` splits on CR
   and treats Ctrl-Z (0x1A) as end-of-message; `TncTerminal::sendToPeer` does
   `toLatin1()` and appends CR. Binary payloads trip all three. A real transfer
   state that bypasses the line parser is required, on both sides.
3. **The PMS never sends RNR**, so there is no inbound flow control at all. A
   sender that outruns us has no way to be told.
4. **`MAXFRAME = 1`** (§6 item 9) is the throughput ceiling. Transfers work
   without it; they stop being painful with it.

### 7.5 Design notes for the implementation

- **Block size should equal paclen**, so one transfer block is exactly one
  I-frame. A loss then retransmits exactly one block, with no fragmentation
  amplification.
- **Compression matters more than protocol choice.** At ~30 B/s, deflate's
  2–4× on text is the single largest win available anywhere in the transfer
  path — larger than any framing decision.
- **Resume is not optional on HF.** Sessions die mid-transfer; a transfer that
  cannot resume from an offset is useless for anything but small files.
- **CRC per block for detection only**, not recovery — AX.25 already recovers.

