# MFJ-998 IntelliTuner Support — Design Note

**Status:** Draft for maintainer review under RFC #8030 (approved with
conditions) and PR #8023. The one open departure from the approval is
BYPASS / RESTORE: it uses the tuner's own `05 01` toggle with one key, which
the approval had excluded. §6 explains the change; it awaits the maintainer's
agreement.

**Scope:** a standalone serial peripheral. It has a pure codec
(`Mfj998Protocol`), a connection engine (`Mfj998Connection`), a facade for the
GUI thread (`Mfj998Link`), the **MFJ** applet (`Mfj998Applet`) and a
Peripherals Setup row (`Mfj998Settings`). It has no link to any amplifier.
From the radio it takes only two facts: whether the radio is transmitting,
and whether its TUNE carrier is on.

---

## 1. Why this is a peripheral, not a backend

The MFJ-998 is an automatic antenna tuner on its own RS-232 port, and the
radio knows nothing about it. Like the ACOM, SPE, KPA500 and LP-100A
integrations, it lives under `src/core/` outside the radio seam and never
touches `IRadioBackend`. The tuner measures power and SWR at its own coupler.
The applet shows those readings and nothing from any other device.

## 2. What gets added

```
Mfj998Protocol (src/core/Mfj998Protocol.h/.cpp)   -- pure, Qt6::Core only
  Decoder        streaming: FA / FB, FF power records, FE FE frames
                 (power: BCD tenths of a watt; from 1000 W whole watts with
                 the leading 1 as A, A6 00 = 1600 W, top of scale)
  Tracker        the tuner's state from the events
  builders       the reads and writes in §4, nothing else

Mfj998Connection (src/core/Mfj998Connection.h/.cpp)
  QIODevice*     a QSerialPort at 4800 8N1, or any open device
                 (openDevice(), for tests)
  the wake / frame / reply sequencer (§3), the refusals (§5), the
  read-back of every write, the BYPASS snapshot

Mfj998Link (src/core/Mfj998Link.h/.cpp)
  Owns the engine and moves it to the ExtControllers thread (#502) with
  the other serial controllers, so painting on the main thread cannot
  delay a frame past the tuner's window. Requests cross by queued call;
  status and refusals come back as signals.

Mfj998Applet (src/gui/Mfj998Applet.h/.cpp)   -- the MFJ applet
RadioSetupDialog_Peripherals                 -- the Setup row
MainWindow_Mfj998.cpp                        -- the wiring
```

From the radio the wiring passes only `TransmitModel::transmittingChanged`
and `TransmitModel::tuneConfirmedChanged`. The second is TUNE as the radio
itself reports it, not the local state, which is on as soon as the key is
pressed. A radio that does not report TUNE (Hermes-Lite 2, Icom) never opens
the on-air L / C steps or the tuner's TUNE.

## 3. Link and timing

- **Line settings:** 4800 8N1, DTR and RTS on, no flow control. 4800 is
  the tuner's default and the only speed tested. The tuner's speed setting
  (`11 15`) is never read or written.
- **Sleep and wake:** the tuner sleeps between overs (FB) and answers
  nothing while asleep.
  - Every request starts with a wake byte `00`.
  - The tuner answers FA within 350 ms. The frame then goes 30–80 ms after
    the `00`, and at least 5 ms after FA.
  - The reply is due within 850 ms.
  - Chained reads go 5 ms after a reply.
  - On the air the tuner is already awake, but a frame still needs a `00`
    first.
- **Retries:** a missing reply to a read is read again after a new wake. A
  write is never sent again (§5).
- **Writes in receive** need two things:
  - a 0 W report from the tuner no older than 1.5 s, with no RF reported in
    the last 1.2 s;
  - when the report is older, the connection reads the network (`10 43`) until
    a fresh one comes: up to 8 reads within 2 s.
- **Flag changes:** a change of the network (0x10), antenna (0x01), SEMI
  (0x20) or amplifier relay (0x08) flag bit, from the front panel, AUTO, a memory recall or a command,
  makes the connection read the tuner again once the line is quiet.
  On the air, AUTO / SEMI and the relay setting are shown from those bits.
- **Read after a tune:** a tune that ends with RF still on is followed, 300 ms
  later and right after a power report, by one read each of C, L, the side and
  SWR (`10 41`, `10 42`, `11 02`, `10 40`). A command goes ahead of them and
  drops the rest; another tune or RF going off stops them; a lost reply is not
  asked for again. No other settings are read on the air.
- **Refresh owed:** a refresh asked for while a read pass or a command is on
  the line is kept (`m_refreshOwed`) and runs once, half a second after that
  work ends. Several become one. The connection's own wakes and sleeps never
  ask for one.

### Bytes on the wire

| Bytes | Meaning |
|---|---|
| `FA` | wake: RF arrived, or a byte was received |
| `FB` | sleep: about 98 ms after the last byte with no RF, or at RF off |
| `FF f1 f0 r1 r0 fl` | status record: forward and reflected power in packed BCD tenths of a watt, and flags. From 1000 W, whole watts with the leading 1 sent as `A` (`A4 39` = 1439 W) |
| `FE FE b1 b2 b3 b4 ck FD` | frame; `b1+b2+b3+b4+ck` = 0 mod 256. The checksum can itself be `FD` |

A USB adapter can deliver a record or frame in two parts. The rest is joined to
the first part if it comes within 700 ms and can belong to it; otherwise the
first part is dropped. A joined power report is as old as its first part.

**Flags:** 0x01 ANT 2; 0x10 network engaged (clear = bypassed or C 0 / L 0);
0x20 SEMI; 0x08 the amplifier relay setting; 0x04 undocumented, probably that
the amplifier may key. StickyTune is not in the flags: read it with `11 05`.

**Tune frames received:** `06 01 01 00` started by AUTO; `06 01 02 00` started
by StickyTune; `06 01 00 00` started by a command or button; `06 00 b3 b4` finished; `06 01 8x yy` refused.

**Error reply:** `00 01 cc 00`, with `cc` 01 unknown function, 02 unknown
selector, 03 bad data, 05 bad checksum.

A `10 40` / `10 41` / `10 42` reply counts as a value only up to the manual's
range: 3926 pF, 24.28 uH, and for SWR a byte 3 under `80`. 

**Notices:** the tuner also sends a frame by itself with a status in byte 3
under the header of the register read last: `80` when TUNE is pressed at the
tuner with no RF (bench), `82` after a 1600 W report (capture); `81` is not yet
seen. W9MDB names them increase power, decrease power and overload. A `10 xx`
or `11 xx` frame with byte 3 at `80`-`82` is logged and never taken as that
register's value (`11 80`-`11 89` carry a frequency there and are excluded).

**Reads** are `fn sel 00 00`, and the reply repeats `fn sel`. C, L, SWR and the
step counts are BCD. `11 80` replies with selector 80, 81 or 82, whose low
nibble is the ten-thousands digit of kHz (`11 81 42 25` = 14 225 kHz).

## 4. Commands and where each comes from

Sources:

- **W9MDB:** W9MDB's AmpAutoTunerUtil, `TunerMFJ928.cs` / `TunerMFJ928X.cs`.
  It is public domain (Unlicense). It gives the frame format and the commands
  marked W9MDB.
- **Capture:** passive captures of an MFJ-998's own serial traffic.
- **Bench:** black-box tests on the author's MFJ-998 (firmware 1208), with
  no RF. Each was a single frame from an allow-list, and the tuner was read
  back after each one.
- **Hardware run:** confirmed from AetherSDR on that tuner.

| Frame | Meaning | Source |
|---|---|---|
| `10 41` / `10 42` | read C (pF) / L (0.01 µH) | W9MDB |
| `10 40` | read SWR (live only with RF) | capture |
| `10 43` | read network engaged / bypassed | capture, bench |
| `11 00` / `11 01` | read C / L relay step counts | capture, bench |
| `11 02` | read capacitor side | capture, bench |
| `11 03` / `21 03` | read / set antenna | W9MDB |
| `11 05` / `21 05` | read / set StickyTune | bench |
| `11 06` / `21 06` | read / set amplifier relay (Amplifier Bypass Control) | W9MDB |
| `11 14` / `21 14` | read / set AUTO or SEMI | W9MDB (`21 14`), bench (`11 14`) |
| `11 16` | read the power-report rate; logged once per connection, never written | W9MDB (as `21 16`), bench |
| `11 80` | read the last measured frequency | capture, bench |
| `10 10` / `10 11` | read the firmware version (`12 08` + `02 01` = 1208.02.01), once per connection, for the log only | capture, front panel |
| `02 00` / `02 01` | C up / down one step | W9MDB |
| `03 00` / `03 01` | L up / down one step | bench |
| `04 00` | capacitor side toggle | bench |
| `05 01` | the tuner's own bypass toggle | capture, hardware run |
| `06 01` | tune request (needs RF) | W9MDB |
| `30 00` | store L and C for this frequency | W9MDB |

**Never built:**

| Frame | Why |
|---|---|
| `31` | stopped the tuner answering until a power cycle |
| `33` and `42 4C` | the bootloader |
| `05 00` | an older bypass; `05 01` replaces it |
| `07 xx` | not confirmed |
| `21 00` / `21 01` / `21 02` | absolute L / C / side writes |
| `21 0D` | memory recall (depends on frequency) |
| `21 15` | serial speed |
| `21 16` | power-report rate |

Any settings write also takes the tuner out of bypass, which is one more
reason the code sends as few writes as it can.

## 5. Safety rules and where they are enforced

All in `Mfj998Connection`; the applet only dims what the connection would
refuse anyway.

- **No resend:** no step, toggle, TUNE or STORE is sent twice.
  - Each write is followed by the read that shows its effect (`readbackFor`).
  - When the reply is lost, the read-back decides the result.
  - When the read-back cannot be read either, the state is held as
    "unknown": every key is refused (`stateunknown`). The tuner is read every
    3 s until it answers, then the hold clears by itself.
- **L / C steps on the air (RFC condition 1):** allowed only while the
  radio's own TUNE carrier is on and the tuner's fresh reading is under
  20 W, with no reading of 20 W or more in the last 1.2 s. Anything else is
  refused (`notunecarrier`, `power`, `powerunknown`). The tuner's reading is
  smoothed, so on SSB the relays could switch above the manual's 20 W.
  - Checked in `requestControl`, again before the wake byte and again just
    before the frame.
  - Steps in receive have no power condition.
- **Receive only:** antenna, amplifier relay, AUTO / SEMI, capacitor side,
  BYPASS and RESTORE (`transmitting`, `rf`).
- **TUNE (MFJ manual):**
  - Only during the radio's own TUNE carrier (`tuneradio` otherwise), checked
    again just before the frame.
  - RF 5–100 W on a steady carrier. Not steady means a 0 W report in the last
    1.2 s or fewer than two readings in this over.
  - The Amplifier Bypass Control on: `11 06` reads on, and no later power
    report has flag bit 0x08 clear (switched off at the front panel).
  - Never keys the radio.
  - Until the tuner answers the request (about 0.35 s, 1.5 s at most) nothing
    else is sent and every other key is refused (`busy`).
- **AUTO and the amplifier relay (MFJ manual: the Amplifier Bypass Control
  "MUST be used when implementing Auto-Tune"):**
  - relay off refused in AUTO (`ampoffauto`), or with AUTO / SEMI not read
    (`modeunknown`);
  - AUTO refused with the relay off (`autoampoff`), or not read
    (`ampunknown`);
  - StickyTune on (`21 05 01 00`) refused with the relay off
    (`stickyampoff`) or not read: it starts a tune at key-down. Receive only,
    sent once and read back with `11 05`. Not in the RFC: for maintainer
    review;
  - StickyTune (`11 05`) read right after every `21 06`: the manual says
    the relay toggle disables StickyTune.
- **STORE:**
  - the tuner applies the manual's SWR 3.0 rule itself, as for its
    front-panel STORE. AetherSDR refuses (`swrhigh`) only when it knows:
    on the air, a `10 40` reading taken on this carrier after the network
    last changed (any command but STORE, a C / L / side / antenna /
    engaged / tune change seen in a read or record) is over 3.0. With no
    RF, or not yet measured, STORE is sent;
  - refused when the network bit reads bypassed, or C and L both read 0 (RFC
    condition 4), because the tuner would store the bypass as a match. C and
    L are read on the air only after a tune: a 0 / 0 read before a tune or before the
    network engaged does not count. Checked again just before the frame;
  - refused until C and L have been read.

**Display only, from observed and undocumented data:** the last tune's final
SWR (the `06 00` result bytes, BCD tenths) in the manual's SWR beep bands, and
AMP HELD (relay setting on, flag bit 0x04 clear). Neither refuses anything.

**PWR scale:** the manual's auto range. 0-300 W, and 0-2000 W once a reading is
over 300 W; back when every reading of the last 3 s was under 250 W, so an SSB
over does not flip it between words.

**Tuning indicator:** the applet's state box flashes amber at 2 Hz while the
tuner tunes and for at least 2 s, so a remote operator sees a short AUTO tune.
Steady amber under the OS reduced-motion setting. The style guide asks for an
RFC before new animation: for maintainer review.

**No power seen:** after 1.5 s of the radio's TUNE carrier with nothing from the
tuner, the applet says to unkey, press BYPASS, then tune, as the manual does for
a band change. Display only: nothing is sent. For maintainer review.

**State box and last tune:** with RF on the line the state box is coloured by
the SWR in the manual's beep bands. The last tune's result loses its colour at
the next over and is cleared when C, L or the side no longer read as they did
after that tune, or the network is bypassed.

## 6. BYPASS / RESTORE with `05 01`

The RFC proposed a RESTORE that stepped C and L back from a saved match.
Conditions 2 and 3 of the approval address that design's failure cases: an
interrupted RESTORE losing the saved match, and the capacitor side changed
after C.

The code now uses the tuner's own toggle instead.

**BYPASS:**
1. Takes a snapshot: network, C, L, side, antenna.
2. Sends `05 01` once.
3. Reads back that the network is bypassed with C 0 / L 0.

**RESTORE:**
1. Sends `05 01` once.
2. The tuner puts back the match it held, even one that was never stored.
3. The read-back is compared with the snapshot.

No relay is stepped, so there is no half-restored state and no side-ordering
problem.

**When RESTORE is no longer offered:**
- after a tune;
- after the network is seen engaged by anything else: a settings write, a
  step, a memory recall or the front panel;
- after an antenna change;
- after an unreadable power report;
- after a disconnect.

RF alone does not end it.

## 7. Tests

- `mfj998_protocol_test`: the codec, including stray bytes and frames split
  across reads.
- `mfj998_applet_test`: every applet state, rendered offscreen.
- `mfj998_connection_test`: the connection against a scripted tuner on an
  injected `QIODevice`, with no socket or pty, at the tuner's real timing. It
  covers:
  - conditions 1 and 4;
  - BYPASS / RESTORE with `05 01`;
  - every refusal;
  - the held unknown state;
  - that no command is sent twice.
- `tools/mfj998/` keeps the Python mock tuner and the timing harnesses for
  runs by hand.
