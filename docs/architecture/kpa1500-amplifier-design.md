# Elecraft KPA1500 Amplifier Support — Design Note

**Status:** Draft for maintainer review (#4097). Not a new `IRadioBackend`
family under the aetherd RFC — the KPA1500 has no FlexRadio awareness at all,
so this adds a **peripheral accessory** in the same sense as the existing 4O3A
PGXL/TGXL/Antenna Genius integrations, the ACOM S-series amplifier
(`acom-600s-amplifier-design.md`), the SPE Expert
(`spe-expert-amplifier-design.md`) and the VK3AMP
(`vkamp-amplifier-design.md`). AGENTS.md's touchpoint taxonomy explicitly
exempts a standalone accessory's transport (`peripheral(...)`) from the
`IRadioBackend`-design-doc requirement that gates a *new radio family*.

**Scope of the implementation this note accompanies:** a dedicated
`Kpa1500Applet` driven by `Kpa1500Connection` over TCP or UDP, plus a Peripherals
settings row. Telemetry (forward/reflected power, SWR, temperature, band,
fault), operate/standby, internal-ATU tune (start, progress, cancel) and
in-line/bypass, and antenna select between ANT1 and ANT2. **Network keying (`^TX`/`^RX`) is implemented in the protocol and
connection layers but is not reachable from the UI or the engine** — see §6,
which is the part of this note the maintainer actually has to rule on.

---

## 1. Why this is a peripheral, not a backend

The KPA1500 is a standalone Ethernet-controlled RF amplifier with **zero radio
awareness**: no CAT link to AetherSDR, no shared session, and — unlike the
PGXL — no `amplifierChanged(AmpDelta)`-style relay riding through the
FlexRadio's own `amplifier` status object. The Flex 8600 does not discover it,
does not know its IP, and cannot proxy a single byte of its telemetry. It sits
downstream of the radio in the RF chain and is addressed directly.

So, same as `AcomConnection`/`SpeConnection`/`VkampConnection`,
`Kpa1500Connection` lives directly under `src/core/`, outside the radio seam,
and never touches `IRadioBackend`/`invokeExtension`. Presence is
user-configured: an IP in the Peripherals row is the only thing that can ever
reveal this applet, exactly as for ACOM/SPE/VK3AMP.

One consequence worth stating explicitly, because an earlier triage pass on
#4097 got it wrong: there is **no new "presence model" to invent** here. The
standalone-amp pattern already exists three times over in this tree. This is a
fourth instance of it, not a deviation from it.

**Protocol authority (Principle I) and clean-room compliance (Principle IV):**
the wire protocol comes from Elecraft's own published *KPA1500 Programming
Reference V3*, a public manufacturer document. That is one of Principle IV's
explicitly clean inputs, and it puts this integration in a materially better
position than VK3AMP's (reverse-engineered) or even ACOM's. Nothing here is
decompiled, disassembled, or paraphrased from a proprietary binary.

**What is and is not confirmed.** Command spellings and reply encodings follow
that reference, and the protocol test asserts its literal examples. Nothing has
yet been run against a physical unit; §7 lists the few points the reference
itself leaves open.

---

## 2. Relationship to #4953 (KPA500 + KAT500)

#4953 requests the same *shape* from the same *vendor*, but it is not the same
protocol and not the same box count:

| | #4097 (this note) | #4953 |
|---|---|---|
| Hardware | KPA1500 — amp **with internal ATU** | KPA500 amp **+** KAT500 tuner, two boxes |
| Transport | Ethernet, TCP **and** UDP on port 1500 (`^CP` configurable) | RS-232/USB serial; network only via an external ser2net-style proxy |
| Command set | `^`-prefixed, `;`-terminated | KPA500 / KAT500 references — *different* command sets, one per box |
| Network keying | `^TX`/`^RX`/`^TQ` (firmware 3.07) | none — hardware KEY IN only |

**Do not build a single `ElecraftConnection` that speaks both.** What the two
issues genuinely share is the peripheral scaffolding (settings row, applet
registration, auto-reconnect fan-out), this family design note, and the
TX-interlock decision in §6 — which applies to both. The protocol classes stay
separate.

---

## 3. Wire protocol

### 3.1 Framing

One ASCII shape for every message, in both directions:

```
'^' <CMD> [<args>] ';'
```

`<CMD>` is two upper-case letters, or three for the handful of commands the
reference names that way (`^PWF`, `^PWR`, `^STS`, …). A bare `^CMD;` is a **query**; the
same token with an argument is a **set**, and the amp answers a query by
echoing the command with its current value. That symmetry is why
`Kpa1500::MessageParser` handles the whole stream with one decoder — there is
no separate reply framing.

The amp **does not broadcast spontaneously**. Every reading AetherSDR displays
arrives because `Kpa1500Connection` asked for it (§4).

### 3.2 Transport

A TCP server on port 1500 accepts the command set; a UDP server on the same
port accepts the identical set. The port is movable with `^CP`, so the
Peripherals row exposes it as an editable spin box rather than a fixed label.

Both transports are implemented; the Peripherals row picks one
(`Kpa1500/Transport`, `tcp` by default).

**UDP needs its own delivery story,** because every control path here is a
command whose delivery matters and UDP gives no delivery signal. So on UDP:

- Each `^CMD;` goes in its own datagram, and each received datagram is parsed
  on its own, so a lost datagram cannot splice two replies together.
- The link is declared up on the first well-formed reply (8 s connect
  timeout) and down after 3 s without one (`kLinkSilenceMs`; TCP uses the
  same rule, below). A link that went silent stays
  open and keeps polling, so the first reply brings it back up; the
  Auto-reconnect setting is not involved (it governs TCP, and a UDP attempt
  that never got a reply).
- Queries are paced (`Kpa1500::QueryPacer`): at most one is outstanding, and
  the next goes when the amp answers that command or after 120 ms. A poll
  tick that finds the previous cycle still in flight starts the next cycle
  when it drains, so the meter cadence stays at 250 ms when replies allow
  and stretches, rather than piling up, when they don't. The reference asks
  a client to "wait for the corresponding RESPONSE before sending more
  commands". SETs are not paced (they get no reply, and STANDBY must
  not queue behind meter queries), and a control's readback query goes to the
  head of the queue.
- Every control is **confirmed by readback**: the SET is followed by its
  query (`^OS`, `^AI`, `^AN`, `^FL`, `^TP`) and resent every 600 ms until the
  reply shows the requested state, at most five times, after which
  `controlUnconfirmed()` reaches the applet. A newer request in the same
  group replaces a pending one, so the operator's latest intent wins.
- `^FT` (start tune) is **never resent** — a repeat could restart a running
  tune. It is confirmed by `^TP1` or the amp's own `^FT;` completion echo.
- **Network keying (§6) is refused on UDP**: a lost refresh would drop the
  key mid-transmission and a lost `^RX` would leave release to the timeout.
- Meters poll every 250 ms (500 ms on TCP).

- The amp accepts **one TCP client but any number of UDP clients**, so UDP
  lets AetherSDR coexist with Elecraft's KPA1500 Remote.

**TX frequency tracking (`^FR`).** `Kpa1500Connection::setTxFrequency()` is
fed from `MainWindow::refreshTunerPortFrequency()`, the same effective-TX
frequency (TX-flagged slice, FM offset, XIT) the KAT500 and KPA500 follow.
Fast tuning is coalesced to one `^FR` per 300 ms; nothing is sent while the
radio transmits, including another client's transmission. An unconfirmed `^FR`
is dropped (not resent) when TX starts, then sent again `kControlRetryMs`
after unkey (the TX flag drops at `UNKEY_REQUESTED`, before RF is down), because
a band change under RF would hot-switch the amp's relays. `^FR` is sent only
once `^ON1` has been read back on the current link (the link-up queries
include `^ON`), so an amp whose power state is unknown or asleep is not tracked.
Other unconfirmed UDP relay controls (antenna, ATU in-line/bypass, and
OPERATE) are held, not dropped, while TX lasts, and their retry clock
restarts at unkey so a held control repeats no sooner than `kControlRetryMs`
after the TX edge. STANDBY (`^OS0`), tune cancel (`^FE`) and fault clear
(`^FLC`) take power off rather than switching a relay into the RF path, so
they keep retrying under TX and still expire with `controlUnconfirmed`
(`PendingControl::retryUnderTx`). Off by default (applet **TRACK**), since an amp
fed by a radio cable already has a frequency source.
Losing the TX slice, disconnecting the radio, or moving outside the amplifier's
coverage cancels queued and unconfirmed frequency commands.

**Sleep and wake.** `^ON`, `^RV` and `^SN` answer while the amp sleeps. When
`^ON0` is read back, polling drops to `^ON` alone, which also keeps the UDP
link alive. The reference's wake sources (Programming Reference rev. 5/5/2024,
firmware 03.02, "Wakeup", p. 8) are the power button, REMOTE, an ACC
pull-down, characters on the USB host port, and, with the NET WAKE on LAN menu
item enabled (`^WL1`, new in 01.67), a Wake-on-LAN magic packet: "6 bytes of
255 followed by 16 repetitions of the KPA1500's MAC address". The MAC comes
from `^MA` (`^MA54:10:EC:14:75:22;`). Both are asked at link-up and on the wake
edge. In the slow rotation `^WL` is re-read every cycle once it has answered,
and `^MA` until it is known; either is dropped from the rotation after three
unanswered asks on a link (firmware before 01.67 has no `^WL`).
POWER on an asleep amp sends `^ON1` and, unless `^WL0` was read, the magic
packet to UDP port 9 on the broadcast address of each local network holding
the amp's address, and to the amp itself (`Kpa1500Connection::wakeTargets`).
The MAC is persisted as `PeripheralSettings` device `"Kpa1500"` field
`MacAddress`, so wake works after a restart; Remove and a changed address
clear it. The sleep dialog and the asleep tooltip say whether NET WAKE is on;
off or unknown reads "may not wake over the network".

**TCP link-up.** As on UDP, a TCP link is up on the amp's first reply, not on
the handshake (`onTcpOpen()` starts the poll; `onTcpBytes()` declares the link
up), so a peer that accepts and never answers fails at the 8 s connect
timeout instead of flapping.

**TCP silence.** A TCP link that receives no bytes for `kLinkSilenceMs` (3 s)
is closed and takes the normal drop path (reconnect, and the asleep-offline
state below), since a peer whose network went quiet without FIN or RST would
otherwise hold the socket open until the kernel gives up. Every 500 ms tick
asks the fast set (or `^ON` while asleep), so an answering amp is never that
quiet; the slow rotation does not matter.

**Asleep and offline.** If the link drops while `^ON0` is the last power
reading, or within `kSleepDropWindowMs` (6 s: the 3 s silence limit plus the
sleep's own 5 × 600 ms confirmation) of a `^ON0` POWER sent that was never
confirmed (`Kpa1500Connection::isAsleepOffline()`), the applet stays up showing
ASLEEP, with every control but POWER disabled. POWER then sends the magic
packet to the saved MAC (`wakeFromSleep()`) and is disabled, with a reason,
when no MAC is saved. A probing UDP link is still open; otherwise (TCP, or a UDP
attempt that timed out) it dials again and keeps dialing for 60 s after the
wake, whatever the Auto-reconnect setting. The packet goes out even after
`^WL0`, and a host-name address uses the one resolved at link-up. The
Peripherals row offers Disconnect in this state. The same
state is offered when an attempt gets no answer at all (connect timeout,
network error) before any link to the address came up in this run, and a MAC
and an IPv4 target are known: the amp may have been left asleep. A refused
connection or an unknown host name does not count, and an `^ON1` read more
than one poll interval after a sleep was sent cancels the unconfirmed-sleep
rule. The
state ends when the link comes back, on `disconnect()` (operator disconnect
or Remove), or on `connectNetwork()` to another address. A drop while the amp
was awake hides the applet as before.

**Discovery.** The amp has no discovery protocol; `Kpa1500Discovery` sends
`^SN;` over UDP to each local IPv4 subnet's broadcast address and every host
(whole subnet up to /22, otherwise the /24 around the computer; 4096 cap),
then `^RV;` to each responder. Queries only. Loopback and point-to-point
interfaces (VPN tunnels, PPP) are skipped (`Kpa1500Discovery::probesInterface`).
A bind failure emits `failed(error)`, not `finished(0)`, so the dialog does not
report it as "no amplifier answered".

**Relay controls under TX.** `sendControl()` refuses `AN` (antenna) and `AI`
(ATU in-line/bypass) while local or observed TX holds and for `kControlRetryMs`
after it ends (the unkey tail), and drops the click rather than queuing it; `setPower(false)`
refuses sleep; each emits `controlRefused` with the notice the applet shows.
ATU tune and wake are not refused. A `^FR` whose write fails is retried at
the track interval and, after `kMaxControlAttempts` failures, reported through
`controlUnconfirmed`.

Still open for hardware validation: whether the amp ever packs several
replies into one datagram (handled either way), whether it answers to the
sender's source port (assumed), whether its network servers stay reachable
while asleep (if not, the asleep-offline state above takes over), whether the
magic packet wakes it, and whether it answers the
subnet broadcast (the per-host sweep covers it if not).

### 3.3 Command set used

| Capability | Command(s) |
|---|---|
| Forward / reflected power | `^PWF`, `^PWR` |
| SWR | `^SW` |
| Temperature | `^TM` |
| Band data | `^BN` (read); `^FR` sets the TX frequency |
| Drive, PA supply | `^PWI`, `^VI` |
| Fan | `^FC` (minimum, settable), `^FS` (actual) |
| Overdrive attenuator | `^AS` |
| ATU summary | `^DA` |
| Sleep / wake | `^ON` |
| Identity | `^RV`, `^SN` |
| Wake-on-LAN | `^MA` (MAC address), `^WL` (NET WAKE on LAN) |
| Fault, and clearing it | `^FL` (two hex digits), `^FLC;` |
| Operate / standby | `^OS` |
| ATU mode / in-line | `^AM` (`I`/`B`), `^AI` |
| ATU tune start / progress / cancel | `^FT;`, `^TP`, `^FE;` |
| Antenna select | `^AN` |
| Network keying | `^TX`, `^RX`, `^TQ` |

Encodings that matter for the readouts, all from the reference: `^SW` is SWR in
tenths (`^SW123;` is 12.3:1); `^PWF`/`^PWR` are whole watts; `^FL` answers two
hex digits (`B0`, `C1`, …); `^AM` answers `^AMI;` or `^AMB;`; `^TQ` answers 0
(not keyed) or 1–3 (keyed by `^TX`, with or without KEY IN). The amp has two
antenna connectors, ANT1 and ANT2; firmware 3.00 adds antenna numbers 3–32
behind an external switch, which `^AN` reports but this integration never
selects.

A full-search tune "needs continuous exciter RF power to complete" (`^FE`). The
applet starts and cancels it and shows it running from `^TP`; supplying the RF
is the operator's, with the radio's own TUNE. Nothing here keys the radio.

### 3.4 Boundary validation (Principle VII)

These bytes arrive on a LAN socket, so `MessageParser` treats malformed input
as expected input, not an error path:

- bytes before a `^` are discarded, so connecting mid-stream resynchronizes
  rather than poisoning every later frame;
- **a second `^` before the current frame's `;` resynchronizes onto the later
  one.** This is not theoretical tidiness — without it, a truncated fragment
  immediately followed by a genuine frame causes the genuine frame to be
  swallowed, and the unit test for exactly that case failed before the guard
  was added;
- the command is matched by name — two letters, or one of the reference's
  three-letter commands (`^PWF`, `^STS`, …) — because payloads can start with a
  letter: a leading run of letters would read `^FLB0;` as a command `FLB`. A
  frame that does not start with a command is dropped, never forwarded;
- payloads are length-capped (`kMaxArgChars`) and the accumulation buffer is
  capped (`kMaxBufferBytes`), so a peer that opens a `^` and never sends `;`
  cannot grow memory without bound, and one `feed()` is linear in its input
  however the bytes are arranged;
- `applyMessage()` range-checks every decoded value and leaves the snapshot
  **untouched** on anything malformed. A bad frame cannot flip OPERATE, drive a
  gauge negative, or select an antenna that does not exist.

---

## 4. Polling model

Because the amp never pushes, `Kpa1500Connection` drives a poll (500 ms on
TCP, 250 ms on UDP, paced as in §3.2) split in two:

- **fast set, every tick:** `^PWF`, `^PWR`, `^SW`, `^TM`, `^TP`, `^PWI`, `^VI`
  — the values that move while the operator is transmitting or tuning (plus
  `^TQ` while keyed, §6.2);
- **slow set, one per tick round-robin:** `^FL`, `^OS`, `^BN`, `^AN`, `^AM`,
  `^AI`, `^ON`, `^FC`, `^FS`, `^AS`, `^FR`, `^DA`, `^WL`, and `^MA` until it is
  known — configuration readbacks that change only when someone changes them.
  A full cycle is about 3.5 s on UDP and 7 s on TCP. A control does not wait
  for it: `sendControl()` asks the control's readback right after the SET, on
  both transports, since the reference says SETs "do not generally result in
  a RESPONSE message".

`Status` holds every field as a `std::optional`. A field stays unset until its
own reply lands, so the applet renders `—` rather than a confident `0` for
something the amp has not actually reported. That distinction matters most at
connect time and after a drop.

**Principle II applies to peripherals too.** Nothing in the applet latches an
optimistic value from a button click: pressing OPERATE sends `^OS1;` and the
label moves only when the amp's own `^OS` readback confirms it.

---

## 5. UI surface

A dedicated `Kpa1500Applet`, not a reuse of `AmpApplet`, for two concrete
reasons:

1. `AmpApplet`'s title bar connection light (direct or relayed) describes the PGXL's
   radio-relayed telemetry path. It has no meaning for a device the Flex radio
   cannot see at all, and a light that shows direct because there is no
   alternative is noise, not information.
2. The internal ATU and the antenna switch need somewhere to live that is not
   bolted onto the PGXL panel.

Layout follows the `AcomApplet`/`VkampApplet` convention: PWR/REF/SWR gauges, a
temp/band/ATU info row, a fault banner shown only when a fault stands, and a
control row (OPERATE, TUNE, ATU IN/BYP) plus antenna buttons for ANT1 and ANT2,
with an `ANT n` label when an external switch has the amp on antenna number
3–32. TUNE lights while `^TP` reports a tune running, and pressing it then
cancels. Readouts are throttled through the shared 10 Hz label timer rather than
repainting on every reply.

Fault codes are shown as the amp's own two-digit hex code (`Fault B0`), matching
the reference's `^FL` table and the amplifier's front panel.

---

## 6. Network keying — the open decision

This is the part of #4097 that is genuinely hard, and it is the reason this
note exists before the feature is complete.

### 6.1 The hazard

`^TX;` with **no argument** keys the amplifier and leaves it keyed until an
explicit `^RX;`, with no fail-safe if the controlling application crashes or
the LAN drops. That recreates precisely the "radio keyed into an amp that
cannot be told to stop" failure mode #4097 asks to eliminate.

The vendor reference documents the correct pattern: `^TX1;` through `^TX99;`
takes a 1–99 s timeout, and *should connection to the control software be lost,
the amplifier will turn off `^TX` when the timeout expires.*

### 6.2 What is implemented

`Kpa1500::buildKey()` is structurally incapable of emitting the bare form.
There is no input — negative, zero, or enormous — that produces `^TX;`; the
timeout is clamped into `[1, 99]` rather than rejected, because a *refused* key
command is its own hazard (a silent no-key). The protocol test asserts this
over the whole range `[-1000, 1000]`, and treats an empty frame as a failure
too.

`Kpa1500Connection::key()` sends `^TX10;` and refreshes it every 3 s while
held; `unkey()` sends `^RX;` unconditionally rather than gating on a remembered
flag. If the link drops while keyed, the connection logs that the amp's own
timeout is now the only thing that will release it, and stops pretending to
manage a key it can no longer refresh. While keyed, every poll also sends
`^TQ;`, and the amp's answer is authoritative: a `^TQ0;` stops the refresh.

### 6.3 What is NOT implemented, and why

**Nothing calls `key()`.** There is no UI control, no engine hook, and no
transmit-path wiring. Constitution Principle VI requires that any code path
which can transmit fails closed when the operator's intent is not unambiguous;
with the decision below unresolved, the fail-closed state is the shipped state.

Two things need a maintainer ruling before that changes:

1. **Is Ethernet keying trusted as the sole keying path?** T/R sequencing
   requires the amp to be keyed *before* RF reaches it, and PTT-over-Ethernet
   inserts LAN latency into that path — a hot-switching hazard if RF leads the
   key. Worth noting that KEY IN and `^TX` run in **parallel**, not
   either/or, so "network keying additive, hardware line stays" is available as
   a low-risk first milestone that does not require pulling the PTT cable.

2. **How does the amp-liveness TX interlock hook the transmit guard?** #4097
   asks that transmit be inhibited if the amp connection is lost. AetherSDR has
   no such interlock today: TX safety is gated on `RadioCapabilities::
   canTransmit` in the engine guard, not on external-device liveness. None of
   the existing standalone amps gate transmit on their own state —
   `AudioEngine.cpp` and `FlexBackend.cpp` contain no reference to `Acom`,
   `Spe` or `Vkamp` at all. So this is **net-new engine-side work**, not a
   pattern to copy, and per EB3 the hook must be a GUI-free `core/` interface
   (the `IConnectionAutomation` shape), never a `gui/` include from the engine.

The same ruling governs #4953, which is why §2 asks that the two issues not be
designed in isolation.

---

## 7. Hardware-validation checklist

The reference settles the wire encodings (§3.3). What it leaves open, and what
only a physical unit can confirm:

| # | Open point | Where | Failure if wrong |
|---|---|---|---|
| 1 | The bypassed reply to `^AI;` is printed as `^AT0;` (p.13), almost certainly a typo for `^AI0;` | `applyMessage` | ATU IN/BYP never shows bypassed |
| 2 | `^TP` reports a full-search tune started by `^FT;` as running until it completes or `^FE;` cancels it | TUNE button state | TUNE does not light, so it cannot cancel from the app |
| 3 | `^AN` answers antenna numbers 3–32 as plain digits when an external switch is in use | `applyMessage` | The `ANT n` label stays hidden |

---

## 8. Files

| File | Role |
|---|---|
| `src/core/Kpa1500Protocol.h/.cpp` | Framing parser, `Status` decode, command builders, the Wake-on-LAN packet and the UDP query pacer. No Qt GUI, no sockets — unit-testable in isolation. |
| `src/core/Kpa1500Connection.h/.cpp` | TCP and UDP transport, reconnect, poll loop, control confirmation, Wake-on-LAN, keying refresh. `peripheral(kpa1500)`. |
| `src/gui/Kpa1500Applet.h/.cpp` | The panel. |
| `tests/kpa1500_protocol_test.cpp` | Framing/boundary tests, decode and command spellings against the reference's examples, and the keying-builder safety invariant. |
| `src/gui/RadioSetupDialog_Peripherals.cpp` | Peripherals device (`PeripheralSettings` device `"Kpa1500"`). |
| `src/gui/MainWindow_Wiring.cpp` | Signal wiring and startup auto-connect. |

Settings live under `PeripheralSettings` device `"Kpa1500"`, fields `ManualIp`,
`ManualPort`, `Transport` and `MacAddress` — the nested per-feature object
Principle V requires, not new flat keys.
