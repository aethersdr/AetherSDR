---
title: "MFJ-998 Tuner Control"
slug: "/mfj998-tuner-control"
description: "Connect an MFJ-998 IntelliTuner over its serial port and watch or adjust it from the MFJ applet."
status: "Experimental"
applies_to: ["All radios"]
platforms: ["Linux", "macOS", "Windows"]
---

:::info[Status]

**Status:** Experimental · **Applies to:** All radios · **Platforms:** Linux, macOS, Windows

:::

The **MFJ** applet shows an MFJ-998 IntelliTuner connected to the computer by its rear serial port: forward power, SWR, the antenna, whether the matching network is in or bypassed, the last tune, and the L and C in use. It can also ask the tuner to tune and, once you allow it, step L and C, bypass the tuner and restore the match it had before, and change the antenna and other settings. The tuner is independent of any amplifier: PWR and SWR are the tuner's own readings, and all AetherSDR takes from the radio is whether it is transmitting and whether its TUNE carrier is on.

AetherSDR never keys the radio for the tuner. **TUNE** asks the tuner to tune only while the radio's own TUNE carrier is already on. The radio itself must report that its TUNE is on. FlexRadio does; Hermes-Lite 2 and Icom radios do not, so with those the applet's **TUNE** key and L and C steps on the air stay dimmed.

## Requirements

- An MFJ-998 with its factory firmware, connected through the rear DB-9 to a USB serial adapter.
- The serial link is fixed at 4800 baud, 8 data bits, no parity, 1 stop bit, with DTR and RTS on and no flow control. 4800 is the tuner's default; if the speed was changed on the tuner, set it back to 4800 there. AetherSDR never reads or changes the tuner's speed setting.
- A build of AetherSDR with Qt SerialPort. Without it, the row does not appear in **Peripherals**.
- Only one application can own the tuner's serial port.

## Setup

1. Open **Settings → Radio Setup... → Peripherals**, click **Add** and pick **MFJ-998 IntelliTuner**.
2. Pick the tuner's port in **Address/Serial Port** and click **Connect**.
3. Under **MFJ-998 options**, choose what AetherSDR may do:
   - **Read L, C, antenna and relay** (on by default): reads the tuner's settings, including AUTO / SEMI and StickyTune, while it is idle and the radio is receiving. L, C and the capacitor side are also read once on the air, about 0.3 seconds after a tune ends with RF still on. They are read again after every over, once a minute, and whenever the tuner's power reports show the network, the antenna, the amplifier relay or AUTO / SEMI changing (front panel, memory recall, AUTO). A change that comes in while AetherSDR is reading the tuner or sending a command is read once that finishes.
   - **Allow TUNE** (off by default): enables the applet's **TUNE** key.
   - **Allow control writes** (off by default): enables the L and C steps, the capacitor side, **BYPASS** / **RESTORE**, antenna, amplifier relay, AUTO / SEMI, StickyTune and **STORE**. With control writes off, AetherSDR writes nothing to the tuner.
4. The **MFJ** button appears in the applet bar, under **Transmit**, while the port is open.

## Using the applet

**PWR** shows the tuner's forward power, moving like AetherSDR's other meters, and a white marker holds the highest reading of the last few seconds. Like the tuner's own meter in auto range, the scale is 0 to 300 W and changes to 0 to 2000 W above 300 W; it goes back after about three seconds under 250 W. After you unkey it shows **S.PK**, the highest reading of that over, with the average beneath. The tuner reports a smoothed value a few times a second, so **S.PK** is a sampled peak, not a PEP reading. The tuner reports up to 1600 W, the top of its scale; from 1000 W it reports whole watts.

**SWR** is the tuner's own SWR reading while RF is on the line: AetherSDR reads it about once a second, right after a power report. When that reading is missing it is calculated from the forward and reflected power and the label reads **SWR\***. The tooltip says which one is shown.

The tiles show:

- **ANT 1** or **ANT 2**.
- **NET IN** or **NET BYP**: the matching network in circuit or bypassed, as the tuner reports it.
- **STICKY ON** or **STICKY OFF**: the tuner's StickyTune setting. Press it to switch StickyTune, only while the radio receives. While it is on, "the tuning process starts automatically when the transmitter is keyed with at least five watts of power regardless of the SWR", in AUTO and in SEMI (MFJ-998 manual).
- The last tune: **TUNING** while the tuner tunes, then how it ended:

  | Shows | Meaning |
  | --- | --- |
  | **TUNED 1.1** (green) | Ended at SWR 1.5 or less, the tuner's default target. |
  | **TUNED 2.6** (orange) | Ended at SWR 1.6 to 3.0: over the default target. AetherSDR does not read the target set on the tuner. |
  | **HIGH SWR** (red) | Ended over SWR 3.0. The tuner does not store such a setting. |
  | **TUNE DONE** | Ended, but the tuner's result could not be read as an SWR. |
  | **TUNE FAIL** (red) | The tuner refused to tune. |
  | **TUNE INT** (red) | RF went before the tune ended. |

  The result keeps its colour until the next time you transmit. It changes to **TUNE —** when the tuner leaves that match without tuning: a stored match recalled on another band, an L or C change, or a bypass. The ranges are those of the manual's SWR beeps. The SWR comes from the tuner's own result message; its meaning was found by observation and is not documented by MFJ. The tooltip says who started the tune and shows the raw bytes.

The state indicator at the top right reads **IDLE** or, with RF on the line, **RF**: green at SWR 1.5 or less, orange up to 3.0, red above.

While the tuner tunes, the state indicator reads **AUTO TUNING** and the seconds when the tuner started by itself in AUTO mode (its SWR threshold was exceeded at key-down), and **TUNING** otherwise. It flashes amber until the tune ends, and for at least 2 seconds, because many tunes take well under a second; the time shown stops when the tune ends. If your system is set to reduce motion it stays solid amber. Its tooltip names the source:

- **AetherSDR's TUNE key**: the tuner's start message answered AetherSDR's own request.
- **AUTO mode**: the tuner sent its AUTO start message (`06 01 01 00`) with no request from AetherSDR.
- **The front panel or another program**: the tuner's command start message (`06 01 00 00`) with no request from AetherSDR. This message has been reported but not yet seen in a capture.

The tuner sends a start message whoever started the tune. A tune whose start was not seen (for example, one already running when AetherSDR connected) shows the source as not known.

Under the tiles, **Last measured** shows the last RF frequency the tuner measured. It is the tuner's own reading, not the radio's frequency, and it can be old.

**L** and **C** show the values the tuner reports; they cannot be typed in. Their tooltips show the relay step counts. Use the arrows to step them:

- **C▼**/**C▲** move one capacitor relay step.
- **L▼**/**L▲** move one coil relay step.

Both work with or without RF on the line; on the air they work only during the radio's TUNE carrier under 20 W (see below). Each change is read back from the tuner, and the line at the bottom of the applet shows, in plain words, what was asked and what the tuner now reports; the log also has the protocol bytes.

A step is relative: the tuner moves from wherever it is. If the tuner does not answer a step, AetherSDR does not send it again, because the step may have been carried out with only the answer lost and a second one would move twice. The read-back shows where the tuner is: "not carried out (no reply), still … - press again" when it did not move, or "carried out (reply lost): …" when it did. No command is ever sent again by AetherSDR: not a step, the capacitor side, **BYPASS** / **RESTORE**, **TUNE** or **STORE**. When **TUNE** gets no answer within 1.5 s, the line says so; press it again if no tune started.

If the tuner starts a tune by itself (AUTO) while a command is on its way, the command stops with "a tune started"; check the values once the tune ends.

An L or C change made on the air may not last: after you unkey and key again, the tuner can return to its stored match. Press **STORE** to keep a setting in the tuner's memory.

**STORE** saves the L and C in use in the tuner's memory for this frequency. It is sent only when you press it. For 3 seconds afterwards the key shows the result: green **ACK'D** when the tuner acknowledged it, red **NO REPLY** when it did not answer (it is not sent again). An acknowledgement does not prove the memory changed: the tuner's memory cannot be read back, and the tuner does not store a setting over SWR 3.0. One beep from the tuner means the memory was overwritten.

**C TX** / **C ANT** shows which side of the coil the capacitor bank is on, the transmitter side or the antenna side. Press it to switch sides. It works only while the radio receives.

While you transmit, power, SWR, NET IN / NET BYP, AMP and AUTO / SEMI stay current. L, C and the capacitor side update after a tune; any other change to them, such as a stored match the tuner recalls at key-down, shows after you unkey. StickyTune and the last measured frequency also update after you unkey.

**AMP** shows the tuner's amplifier relay setting: **AMP ON** or **AMP OFF**. An orange **AMP HELD** means the setting is on but the tuner reports the amplifier held off, as it does while tuning and when the SWR is over its Amp Bypass SWR setting (default 2.0). It can stay held after you unkey; a tune that ends at a low SWR normally clears it. AMP HELD follows a status bit seen in use and not documented by MFJ: it is shown for information only and blocks nothing. Do not rely on it to know that the amplifier cannot key. The tooltip shows both status bits.

The MFJ-998 manual says the Amplifier Bypass Control "MUST be used when implementing Auto-Tune", so AetherSDR never lets AUTO and a disabled amplifier relay meet:

- Turning the amplifier relay off is refused while the tuner is in **AUTO**. Select **SEMI** first.
- **AUTO** is refused while the amplifier relay is off. Turn it on first.
- Turning StickyTune on is refused while the amplifier relay is off, for the same reason.
- These are refused until AetherSDR has read the tuner's AUTO / SEMI and amplifier relay settings.

The **AMP**, **AUTO / SEMI** and **STICKY** keys are dimmed while one of these applies, with the reason in the tooltip. **STORE** is dimmed the same way while the tuner is bypassed or C and L both read 0.

Changing the amplifier relay turns the tuner's StickyTune off (manual); press **STICKY** to turn it back on. AetherSDR reads StickyTune right after every amplifier relay change, so **STICKY** shows the new setting at once.

### Bypass and restore

One key does both. It reads **BYPASS** while the tuner reports the matching network in, and **RESTORE** while it reports it bypassed and AetherSDR holds a snapshot from its own **BYPASS**. With no snapshot it reads **BYPASSED** and is dimmed: the tuner is at L 0 / C 0, as after a tune that needed no L or C or a bypass from its front panel, and there is no earlier match to restore. Tune, or step L or C, to bring the network in.

**BYPASS** uses the tuner's own bypass toggle. First it reads the network state, C, L, the capacitor side and the antenna and keeps them as a snapshot. Then it sends the toggle once and reads the network, C, L and side again. The bypass counts only when the tuner reports the network bypassed with C and L at 0; the line under the keys then shows the snapshot with "RESTORE available".

**RESTORE** sends the same toggle once more. The tuner puts back the match it had before the bypass, even one that was never stored. AetherSDR reads the network, C, L and side again and compares them with the snapshot.

RESTORE is offered only after a bypass made and verified by AetherSDR in this session. It is no longer offered, though the snapshot stays on screen with the reason, after any of these: a tune (yours, AUTO's or the front panel's), the network read or reported engaged by anything other than RESTORE (a settings change, an L or C step, a memory recall or the front panel), an antenna change, a power report that cannot be read, or the tuner disconnecting. RF on its own does not end it: a carrier only blocks the keys while it is on. A carrier under 5 W leaves the tuner bypassed; at 5 W or more, AUTO tunes and RESTORE ends. If RESTORE is stopped before its toggle was sent, it stays available. A bypass from the tuner's front panel has no snapshot, so the key then reads **BYPASSED** and is dimmed. AetherSDR never steps relays to rebuild a match.

The toggle is never sent again by AetherSDR. If its answer is lost, the reads that follow decide what happened.

The same goes for every command: AetherSDR never sends one twice. If a command gets no answer, AetherSDR reads the setting it changed (the network for BYPASS and RESTORE, the L or C value, the antenna, and so on) and shows what the tuner now reads. If the tuner does not answer those reads either for about 3 seconds, the result is not known: the applet shows **tuner state unknown - reading**, every key is refused, and RESTORE ends if it was the bypass toggle. AetherSDR keeps reading the tuner every 3 seconds, and the keys come back by themselves as soon as it answers. There is no unlock key to press. Both keys work only while the radio receives and no RF is on the line. In **AUTO** mode the tuner may tune again at the next key-down if the SWR is over its threshold; to stay bypassed on the air, switch to **SEMI** before pressing **BYPASS**. Any settings change made while bypassed (AUTO / SEMI, antenna, amplifier relay) takes the tuner out of bypass; AetherSDR reads the network after every settings change.

When a key cannot be used, it is dimmed and its tooltip says why. If a request is refused, the reason appears in orange under the last command and in the log. A successful **RESTORE** message clears when a new tune starts, because the tuner is then no longer on the match it names.

### On the air

Antenna, amplifier relay, AUTO / SEMI, StickyTune, the capacitor side, **BYPASS** and **RESTORE** are refused while the radio transmits or RF is on the line.

Before any command with the radio in receive, AetherSDR also checks the tuner's own power reports: the last report with power must be at least 1.2 seconds old, and a 0 W report must have come in the last 1.5 seconds. The tuner does not send a report with every reply, so when the last 0 W report is older than 0.9 seconds AetherSDR first reads the tuner's network state (a read changes nothing) until a report comes, for up to 2 seconds. If none comes, or RF is reported, the command is not sent and the applet says why: press the key again. This catches RF from anything the radio does not know about, such as another transmitter on the same tuner.

On the air, AetherSDR follows the MFJ-998 manual (Version 1G):

- **L and C steps**: "Manual tuning must only be attempted under low power (less than 20 watts) conditions." On the air a step works only while the radio's own **TUNE** carrier is on: the tuner's power reading is smoothed, so on SSB, CW or any other transmission the relays could switch above 20 W between readings. During the TUNE carrier a step also needs the tuner's own power reading from the last second under 20 W, and no reading of 20 W or more in the last 1.2 s. Both checks are made again just before the step is sent. The L and C keys are dimmed on the air outside the TUNE carrier.
- **TUNE**: works only during the radio's own **TUNE** carrier, never during MOX, SSB, CW or any other transmission. The transmitter must be keyed "with at least five watts", and the manual allows at most 100 W while tuning (20 W without foldback); tune at about 10-30 W. The manual also says "any in-line amplifier must be bypassed" while tuning, so **TUNE** is refused unless the tuner reports its Amplifier Bypass Control on (switching it off at the front panel while keyed counts too). The **TUNE** key lights green while these conditions hold, by the tuner's own power reading; otherwise it is dimmed and its tooltip says why.
- **STORE**: "Settings with SWR greater than 3.0 will not be stored." The tuner applies this itself, as it does for the front panel's TUNE + C-DN + L-DN. AetherSDR refuses **STORE** only when it knows the tuner will not store: on the air, when the tuner's own SWR reading of the setting in it now (read on this carrier after the last change of L, C, side, antenna, bypass or a tune) is over 3.0. With no RF, or before the tuner has measured a new setting, **STORE** is sent and the tuner decides. The manual sets no power limit and needs no RF for it, so neither does AetherSDR. **STORE** is also refused, on the air or not, when the tuner reports the network bypassed or C and L both read 0: the tuner would store the bypass as a match over the memory for this frequency. It is refused too until C and L have been read.

Without a fresh power reading these requests are refused. A power reading the tuner sends garbled counts as unknown, never as zero.

AetherSDR does not see or check the amplifier itself. The tuner's Amplifier Bypass Control takes the amplifier off-line while it tunes and when the SWR is over its Amp Bypass SWR setting. That works only when the amplifier's enable line runs through the tuner's AMP ENABLE IN / OUT jacks, which MFJ recommends always. Some amplifiers do not un-key while RF is present: with those the manual advises against fully automatic tuning. Use SEMI mode, take the amplifier off-line yourself, then press **TUNE**.

Every command follows a wake byte, with the timing measured on the station:

- AetherSDR sends the wake byte 00 and waits up to 350 ms for the tuner's FA. If FB (sleep) comes instead, it tries the wake again.
- The command goes 30 to 80 ms after the wake byte, and never while bytes from the tuner are still arriving (the end of a power report, for example). If that moment passes, the command is not sent; AetherSDR wakes the tuner again for it.
- The reply may take up to 850 ms. A read can follow the previous reply in the same wake; a read that gets no reply is sent again after a fresh wake of its own, at most twice. A command that changes the tuner is never sent twice; its read-back shows what it did.
- On the air the tuner is already awake, and it still answers a command only after a wake byte, so the same timing applies.

## Reference

| Setting | Default | Stored as |
| --- | --- | --- |
| Serial port | none | `Peripherals → Mfj998 → SerialPort` |
| Read L, C, antenna and relay | on | `Mfj998 → Reads` |
| Allow TUNE | off | `Mfj998 → AllowTune` |
| Allow control writes | off | `Mfj998 → AllowControl` |

Log messages are in the **MFJ-998 Tuner** category (`aether.mfj998`): the tuner's firmware version and power-report setting (once each time it connects), each change of its StickyTune setting, reads, each write and its read-back, the bypass snapshot and why RESTORE stopped being offered, refusals, anything unexpected from the tuner, wakes the tuner did not answer, frames the program sent late or did not send because the moment after the wake had passed, reads sent again, and one line per over.

## Troubleshooting

### The MFJ button does not appear

The serial port is not open.

1. Open **Settings → Radio Setup... → Peripherals → MFJ-998 IntelliTuner** and check the port and its status.
2. Close any other program that has the port open.
3. Click **Connect**. AetherSDR retries the port every 5 seconds while it is set.

### Nothing is read, or every read times out

AetherSDR talks to the tuner at 4800 baud only. If the speed was changed on the tuner, set it back to 4800 there. The log says "no FA after the wake byte" when the tuner did not answer: check that the tuner is on, the cable is in its rear DB-9 and no other program has the port open.

### Reads are often sent again with an FTDI cable (Windows)

If the log often says "read again after a new wake" and the cable uses an FTDI chip, lower the cable's latency setting. FTDI's Windows driver can hold received data for up to 16 ms, its default, and the tuner goes back to sleep soon after each wake.

1. Click **Disconnect** on the MFJ-998 row.
2. In Windows, open **Device Manager → Ports (COM & LPT)** and double-click the cable's port.
3. Open **Port Settings → Advanced**, set **Latency Timer (msec)** to **1** and click **OK**.
4. Unplug the cable, plug it back in and click **Connect**.

### L and C show a dash

The tuner has not been read yet. Apart from SWR and the read after a tune, reads run only while the tuner is idle, the radio is receiving and the line has been quiet briefly; the first read comes about half a second after the tuner goes back to sleep. Check that **Read L, C, antenna and relay** is on, then wait a moment after unkeying.

### L, C, STORE or TUNE are refused on the air

- **L or C**: the radio's **TUNE** carrier is not on (SSB, CW or any other transmission), or the power is 20 W or more, was 20 W or more in the last 1.2 s, or the tuner has not reported power in the last second. Use the radio's TUNE carrier at under 20 W.
- **TUNE**: the radio's **TUNE** carrier is not on (MOX, SSB, CW or any other transmission), the power is under 5 W or over 100 W, the carrier is not steady, or the tuner reports its Amplifier Bypass Control off. Use the radio's TUNE carrier at about 10-30 W with any amplifier bypassed, and turn the Amplifier Bypass Control on at the tuner (MODE + L-UP + L-DN).
- **STORE**: on the air, this setting reads SWR over 3.0 on this carrier; or the network is bypassed (or C and L both read 0), or C and L have not been read yet. If the tuner does not beep after an acknowledged **STORE**, its SWR was probably over 3.0: the tuner does not store that setting.

If the tuner sends too few power reports while keyed, its power-report setting is probably off. The setting is not in the tuner's front-panel menus and can be changed only over the serial port. AetherSDR reads it and writes it to the log each time the tuner connects ("power-report setting"), but never changes it. Include that log line when you report the problem.

### "Tuner sees no power"

The radio's **TUNE** carrier has been on for 1.5 seconds and the tuner reports nothing. After a band or antenna change the match still in the tuner can be so far off that it detects no power (MFJ-998 manual). Unkey, press **BYPASS**, then tune. The message goes when the tuner sees power or is bypassed; AetherSDR never bypasses it for you. If the tuner still shows no power after **BYPASS**, check the cables.

### The key reads BYPASSED, or RESTORE is dimmed

**BYPASSED**: the tuner is at L 0 / C 0 and AetherSDR made no bypass in this session, so there is nothing to restore. Nothing is stuck: tune, or step L or C. **RESTORE** dimmed: something happened since the bypass; the tooltip and the snapshot line say what. Step L and C by hand or let the tuner tune.

### RESTORE reports a different value

The tuner came back engaged, but not at the snapshot's values. AetherSDR does not correct it: read the values in the applet, then step L and C by hand or let the tuner tune.

### The log says a frame was sent late

The program was busy and a command left later than planned. The tuner goes back to sleep about 0.1 s after its last byte, so a late command can go unanswered. Close heavy displays and try again, and include the log line when you report it.

## See also

- [Peripherals](./peripherals.md)
- [KAT500 Tuner Control](./kat500-tuner-control.md)
- [TGXL Tuner Control](./tgxl-tuner-control.md)
