# TelePost LP-500 / LP-700 Station Monitor Support — Design Note

**Status:** Draft for maintainer review. Tracks issue #5488.

**Scope:** A dedicated `Lp500MeterApplet` driven by `Lp500Connection`, a USB
HID client, plus a Peripherals device page. Reads average and peak forward
power, SWR, the power range and the coupler channel, and can step the channel
and the range.

---

## 1. Why it is separate from the LP-100A

It is a peripheral, not an `IRadioBackend`, for the reasons in
`lp-100a-wattmeter-design.md` §1: a standalone instrument that knows nothing
of the radio. It is also not an extension of `LpMeterConnection` or
`LpMeterApplet`:

| | LP-100A | LP-500 / LP-700 |
|---|---|---|
| Bus | RS-232 / ser2net / radio USB passthrough | USB HID on the host |
| Framing | ASCII `;`-led record, no terminator | fixed 64-byte binary report |
| Fields | power, \|Z\|, phase, dBm, SWR, callsign | avg and peak power, SWR, range, channel |
| Full scale | not on the wire; operator-configured ceilings | on the wire |

Sharing a class would mean two protocols behind one set of conditionals, the
coupling the ACOM design note §2 warns against. The two share only the applet
conventions (status pill, `HGauge`, ThemeManager tokens) and the rule in §5.

---

## 2. What gets added

```
Lp500Protocol   (src/core/Lp500Protocol.h/.cpp)    pure, Qt6::Core only
  commandReport()  64-byte output report, report ID prepended
  decode()         input report -> Reading, or nullopt
Lp500Connection (src/core/Lp500Connection.h/.cpp)
  Lp500HidPort     injection boundary; production port runs hidapi on ExtControllers
  poll at 100 ms, stall watchdog, retry while unplugged
Lp500MeterApplet (src/gui/Lp500MeterApplet.h/.cpp)
  AVG bar (peak marker), PK bar, SWR bar, mode/peak/range/channel, CH and RANGE steps
AppletPanel        "LP500", Metering, markHardwareConditional, not in kDefaultOrder
RadioSetupDialog   Peripherals page "lp500" (Kind::UsbHid)
```

Everything that touches hidapi is under `HAVE_HIDAPI`. Without it the device
page says so and the connection reports that it cannot connect.

---

## 3. Protocol

**Sources.** The KD4Z Node-RED flow "LP-500 / LP-700 HID DIRECT v1.2" the
reporter runs against an LP-700, which quotes TelePost's VB reference for the
power and SWR offsets, and a 290-report raw capture off that LP-700 posted to
#5488: idle on Auto, a carrier at about 8 W peak, then channels 2, 3 and 4.
**Where the flow and the capture disagree, the capture wins.**

The flow (`LP-500-HID_KD4Z_v1.2.json`, by Warren KD4Z) is posted in the Files
section of the nodered-hamradio group on Groups.io. It states no licence; its
only terms are a request to buy the author a beer. Only protocol facts were
taken from it (report offsets, scaling, the range table and the command
bytes), no code, so nothing is added to `THIRD_PARTY_LICENSES`.

**Device.** VID `0x04D8` (Microchip), PID `0x0001`, manufacturer
"TelePost Inc.", product "LP-500", one HID collection. The LP-700 enumerates
identically, product string included (checked on Windows 11 with the
reporter's LP-700; its USB serial number reads `0x00000001`, so serial numbers
cannot be relied on to tell two meters apart).
`04D8:0001` is Microchip's shared demo PID, so enumeration also requires the
manufacturer to contain "TelePost" or the product to start with "LP-"
(`Lp500::isTelePostMeter()`, pinned by `lp500_connection_test`).

**Host to meter.** One unnumbered 64-byte output report: report ID 0, then
the command byte, then zeros. hidapi wants the report ID in front, so
`commandReport()` is 65 bytes.

| Command | Byte | Effect |
|---|---|---|
| Poll | `0x30` (48) | the meter answers with one input report |
| Next channel | `0x38` (56) | step the coupler channel |
| Next range | `0x39` (57) | step the power range |

The meter does not stream; it answers polls. The flow polls at 10 Hz and so
does `Lp500Connection`.

**Meter to host.** A 64-byte input report, report ID already removed by
hidapi. Offsets are 0-based.

| Field | Offsets | Decode | Seen in the capture |
|---|---|---|---|
| SWR | `[2]` hi, `[37]` lo | word / 100 | 1.00 idle, 1.15–1.18 on carrier |
| Held peak | `[0]` hi, `[1]` lo | word × 0.2 W | 6.0 W, 8.0 W after key-down |
| Display mode | `[8]`, repeated at `[32]` | 0 = Peak Hold, 1 = Average, 2 = Tune | 0, 1, 2 |
| Channel | `[4]` | 0 = auto, 1..4 | 1, 2, 3, 4 |
| Range | `[6]` | 0..10 = 5 W..10 kW, 11 = Auto | 11, 0, 11, 6 |
| Peak power | `[23]` hi, `[24]` lo | word × 0.2 W | 0..8.0 W |
| Average power | `[25]` hi, `[26]` lo | word × 0.2 W | 0..4.8 W |
| Bargraph avg / peak / SWR | `[27]`, `[28]`, `[29]` | not used | track the values above |
| Full scale | `[30]` hi, `[31]` lo | word / 2 = watts | 10 and 5 (Auto), 5 (range 0), 500 (range 6) |

The SWR bytes are not adjacent. That is what both the VB reference and the
capture show, not a transcription slip.

The full-scale word settles the question #5488 left open about the flow's
"power multiplier": it is twice the active range's full scale in watts, it
agrees with the range byte on every fixed range in the capture, and on Auto
it is the range Auto picked (10 W, then 5 W once idle). The power bar's
scale therefore comes from the meter, and nothing has to be configured, which
is unlike the LP-100A.

### Validation

There is no checksum. `decode()` rejects a report unless:

- it is exactly 64 bytes;
- the range byte is 0..11 and the channel byte 0..4;
- the full-scale word is even and names one of the eleven ranges;
- on a fixed range, the full scale is that range's;
- SWR is at least 1.00 (the meter reports 1.00 with no carrier).

An all-zero report fails the full-scale check. A rejected report is dropped;
a steady stream of them reads as `NO DATA` (§5).

### Channel and range steps

The LP-100A design note (§4) sets three rules for blind-increment writes: show
only what the next poll reports, send the command in place of a poll tick, and
confirm in the next reading that the field changed. They were weighed here:

- **Only the next report is shown.** Followed. The labels change when a report
  says so, never on the button press.
- **No interleave hazard.** The LP-100A rule exists because its serial line
  carries a byte stream, so a command can collide with a poll mid-record. Here
  every poll and every step is its own 64-byte HID output report, so the two
  cannot corrupt each other, and the step is sent at once.
- **Dropped writes are not silent.** A failed `hid_write` is caught and
  reported. A step the meter accepts but ignores leaves the applet showing the
  real channel or range, so it reads as "nothing happened". No separate
  confirm check is added.

### Not yet established

- **Power units on the kW ranges.** A third session (a KPA500 on 10 m,
  250 W by the amplifier's own meter, Auto on the 500 W scale) read
  271.2 W average, 273.6 W peak and a 284.2 W held peak. That uses the high
  bytes of all three words and confirms 0.2 W per count up to the 500 W
  scale; the 8% gap to the amplifier is within the KPA500 meter's own
  accuracy. No capture yet covers 1 kW and above.
- **Bytes `[3]`, `[5]` and `[7]`.** `[3]` is always 0. `[5]` repeats the
  channel on a fixed channel; in the third session, on Auto (`[4]` = 0) with
  a coupler on channel 1 only, it read 1, so it is probably the channel Auto
  is measuring. One capture is not enough to show it in the applet. `[7]` read 0 on channel 1 and 1 on channels 2..4 in the first
  capture, and 1 on channel 4 in the second; it is not used. `[32]` repeats
  the display mode in every report seen but is not checked.
- **An echoed command.** Once in the third session the meter returned the
  poll command itself (`30` then 63 zeros) between two real reports. Its
  full-scale word is 0, so the validity checks drop it; read as a report it
  would have claimed a 2,457.6 W held peak.

### Display mode and the held peak

A second session on the reporter's LP-700 (channel 4, 100 W range, a tune
carrier on 144 MHz) stepped the front-panel mode button with the order noted:
Average, Tune, Peak Hold. `[8]` read 1, 2, 0 in turn, and kept cycling in
that order. The meter's display agreed with the applet's average in Average
mode (5.4 W).

`[0..1]` is the meter's latched peak. At key-down the tune carrier overshoots:
the peak word read 30 (6.0 W) while the average word was still 0 and rose to
27 (5.4 W) over about 1.5 s. `[0..1]` caught the 30 and kept it after the
carrier dropped. That is the 6.0 W the meter showed in Peak Hold while the
applet showed 5.4 W average. In the first capture, `[1]` = `0x28` (8.0 W) is
the same latch: `[8]` was 0, Peak Hold, throughout that capture.

The latch clears on its own a few seconds after the carrier drops, in every
mode: about 2 s in Tune and about 4.5 s in Average in that session, and about
5 s in Peak Hold in a later one on an LP-700 (Range Auto on 25 W, a carrier of
about 20 W), timed both off the applet's PK bar and off the meter through
LP-700-Server. Peak Hold does not keep the value until the next carrier.

The applet shows the mode, and in Peak Hold its peak marker, PK bar and readout
use the larger of `[0..1]` and the live peak, so they match the meter's display.
The AVG bar is always the average, and the PK bar is always the peak.
- **The step commands' order** (does channel step past 4 to Auto; does range
  step past 10 kW to Auto). The applet never assumes; it shows the next report.

---

## 4. Transport and threading

The production `Lp500HidPort` starts no thread. Its worker runs on
MainWindow's shared **ExtControllers** thread, alongside `HidEncoderManager`
(RC-28, TMate 2, PowerMate) and the Ulanzi dial, and `Lp500Connection` is
given that thread with `setIoThread()`. Every hidapi call on the handle is made
there: open, a nonblocking `hid_read` every 10 ms, the 100 ms poll writes, and
close. A stalled `hid_write` (Windows waits up to about a second for one to
finish) therefore never blocks the GUI. The cost of sharing the thread: if a meter stays
enumerated but stops taking output reports, each 10 Hz poll write could hold
the thread for that long, which would stall RC-28, TMate 2 and Ulanzi input
(not the GUI). This is reasoned from hidapi, not measured, and an RC-28 has
not been tried alongside the meter. Closing the port queues the handle's
close and the worker's deletion on that thread, behind any queued write; at
shutdown the close runs before the thread stops. Discovery and open go through
`HidDiscovery`, which serialises them with the other HID users in the
process. No other device in the tree uses `04D8:0001`, so
`HidEncoderManager` never claims the meter.

`Lp500Connection` runs on the GUI thread: it chooses the meter (the saved USB
serial number if present, else the first found), sends a poll every 100 ms,
and turns reports into `readingUpdated()`. Tests inject the port and the
device list (`tests/lp500_connection_test.cpp`); no test opens USB.

**Sharing the meter.** It cannot be shared. On Windows 11 with the
reporter's LP-700, AetherSDR and TelePost's LP 500 VM cannot both have the
meter open; the open error names LP 500 VM as the likely holder. Linux and
macOS have not been tried with a second program.

---

## 5. Failure mode

Same rule as the LP-100A: show the state and stop, never substitute.

- Open, valid reports arriving: `LIVE`.
- Open, no valid report for 1.5 s: `NO DATA`. The tile stays; the link is
  not dropped; the step buttons dim.
- Unplugged (`hid_read` fails): `disconnected()`. The tile stays, dimmed and
  `OFFLINE` (`AppletPanel::updateHardwareAvailability()` never hides a tile),
  and with **Reconnect automatically** the connection looks for the meter
  after 2 s, then backs off (4, 8, 16, then every 30 s) so a meter left off
  does not cost a whole-bus HID enumeration on the GUI thread every 2 s; the
  interval resets once the meter opens or the operator connects. Unticking
  **Reconnect automatically** while waiting ends the wait. Verified on
  Windows 11 with an LP-700 (replug).

The radio's own forward power is never shown in the tile. The meter measures
at its coupler, downstream of any amplifier; a silent switch to the radio's
reading would change the measurement point without saying so.

---

## 6. Settings

`Peripherals/Lp500`: `Enabled` (set by **Connect**, cleared by **Remove**)
and `UsbSerial` (the meter chosen). At startup, `Enabled` connects to the
saved meter. The global **Reconnect automatically** applies.
