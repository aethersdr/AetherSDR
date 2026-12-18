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

The **MFJ** applet shows an MFJ-998 IntelliTuner connected to the computer by its rear serial port: forward power, SWR, the antenna, whether the matching network is in or bypassed, the last tune, and the L and C in use. It can also ask the tuner to tune and, once you allow it, step L and C, bypass the tuner and restore the saved match, and change the antenna and other settings. The tuner is independent of any amplifier: PWR and SWR are the tuner's own readings, and the only thing AetherSDR tells it is whether the radio is transmitting.

AetherSDR never keys the radio for the tuner. **TUNE** asks the tuner to tune only while RF is already on the line.

## Requirements

- An MFJ-998 with its factory firmware, connected through the rear DB-9 to a USB serial adapter.
- The serial link runs at 4800 baud, 8 data bits, no parity, 1 stop bit. There is no baud-rate choice.
- A build of AetherSDR with Qt SerialPort. Without it, the row does not appear in **Peripherals**.
- Only one application can own the tuner's serial port.

## Setup

1. Open **Settings → Radio Setup... → Peripherals**, click **Add** and pick **MFJ-998 IntelliTuner**.
2. Pick the tuner's port in **Address/Serial Port** and click **Connect**.
3. Under **MFJ-998 options**, choose what AetherSDR may do:
   - **Read L, C, antenna and relay** (on by default): reads the tuner's settings while it is idle and the radio is receiving.
   - **Allow TUNE** (off by default): enables the applet's **TUNE** key.
   - **Allow control writes** (off by default): enables the L and C steps, the capacitor side, **BYPASS** / **RESTORE**, antenna, amplifier relay, AUTO / SEMI and **STORE**. It also sets the tuner to report power every 200 ms while keyed. With control writes off, AetherSDR writes nothing to the tuner and uses the tuner's own power-report setting as it finds it.
4. The **MFJ** button appears in the applet bar, under **Transmit**, while the port is open.

## Using the applet

**PWR** shows the tuner's forward power, moving like AetherSDR's other meters, and a white marker holds the highest reading of the last few seconds. After you unkey it shows **S.PK**, the highest reading of that over, with the average beneath. The tuner reports a smoothed value a few times a second, so **S.PK** is a sampled peak, not a PEP reading. **SWR** comes from the tuner's forward and reflected readings.

The tiles show **ANT 1** or **ANT 2**, **NET IN** or **NET BYP** (the matching network in circuit or bypassed), **STICKY ON** or **STICKY OFF** (the tuner's StickyTune setting), and the last tune: its final SWR, **TUNE FAIL** or **TUNE INT** (interrupted).

**L** and **C** show the values in use; they cannot be typed in. Their tooltips show the step counts. Use the arrows to step them:

- **C▼**/**C▲** move one capacitor step (15.5 pF).
- **L▼**/**L▲** move one coil step (0.095 µH).

Both work with or without RF on the line; on the air see the 20 W limit below. Each change is read back from the tuner, and the line at the bottom of the applet shows what was asked and what the tuner now reports.

A step is relative: the tuner moves from wherever it is. If the tuner does not answer a step, AetherSDR does not send it again, because the step may have been carried out with only the answer lost and a second one would move twice. The read-back shows where the tuner is: "not carried out (no reply), still … - press again" when it did not move, or "no reply; reads …" when it did. On the air about one command in ten gets no answer. **STORE** is sent once more when it gets no answer, and so is a **TUNE** request that gets no answer within 0.8 s.

An L or C change made on the air may not last: after you unkey and key again, the tuner can return to its stored match. Press **STORE** to keep a setting in the tuner's memory.

**STORE** saves the L and C in use in the tuner's memory for this frequency.

**C TX** / **C ANT** shows which side of the coil the capacitor bank is on, the transmitter side or the antenna side. Press it to switch sides. It works only while the radio receives.

### Bypass and restore

One key does both. It reads **BYPASS** while the matching network is in, and **RESTORE** when C and L both read 0.

**BYPASS** takes the matching network out of the line. It first reads the C and L step counts and the capacitor side (transmitter or antenna) and saves them, then bypasses the tuner, all within one wake of the tuner. C and L then read 0, the **NET** tile shows **NET BYP** and the key reads **RESTORE**. The line under the keys shows the saved match, and it is kept when AetherSDR restarts. When the tuner finishes a new tune, the saved match is out of date and is forgotten.

**RESTORE** puts the saved match back. It steps C and L up from 0 to the saved counts, switches the capacitor side if it differs, and reads all three back to check them. It works only from bypass, with C and L both at 0: the steps are relative, so from anywhere else they would land in the wrong place.

Both work only while the radio receives and no RF is on the line. **RESTORE** is dimmed until a match has been saved; its tooltip shows the saved match. Bypassing from the tuner's front panel (a short **TUNE** tap with no RF) saves nothing, so the key then reads **RESTORE** and is dimmed.

In **AUTO** mode the tuner may tune again at the next key-down if the SWR is over its threshold. To stay bypassed on the air, switch to **SEMI** first.

When a key cannot be used, it is dimmed and its tooltip says why. If the tuner refuses a request, the reason appears in orange under the last command.

### On the air

Antenna, amplifier relay, AUTO / SEMI, the capacitor side, **BYPASS** and **RESTORE** are refused while the radio transmits or RF is on the line. L and C may be stepped on the air only at 20 W or less, the limit the MFJ-998 manual gives for manual tuning. That check uses the tuner's own power reading from the last second; without a fresh reading the change is refused. **STORE** works at any power.

On the air the tuner is already awake, and it answers a command only after a wake byte: AetherSDR sends one 10 ms before each command.

## Reference

| Setting | Default | Stored as |
| --- | --- | --- |
| Serial port | none | `Peripherals → Mfj998 → SerialPort` |
| Read L, C, antenna and relay | on | `Mfj998 → Reads` |
| Allow TUNE | off | `Mfj998 → AllowTune` |
| Allow control writes | off | `Mfj998 → AllowControl` |
| Saved match (C steps, L steps, capacitor side) | none | `Mfj998 → SavedCSteps`, `SavedLSteps`, `SavedCSide` |

Log messages are in the **MFJ-998 Tuner** category (`aether.mfj998`): reads, each write and its read-back, the saved match, refusals, commands sent again or not sent again, anything unexpected from the tuner, and one line per over.

## Troubleshooting

### The MFJ button does not appear

The serial port is not open.

1. Open **Settings → Radio Setup... → Peripherals → MFJ-998 IntelliTuner** and check the port and its status.
2. Close any other program that has the port open.
3. Click **Connect**. AetherSDR retries the port every 5 seconds while it is set.

### L and C show a dash

The tuner has not been read yet. Reads run only while the tuner is idle, the radio is receiving and the line has been quiet briefly; the first read comes about half a second after the tuner goes back to sleep. Check that **Read L, C, antenna and relay** is on, then wait a moment after unkeying.

### L or C changes are refused on the air

The power on the line is over 20 W, or the tuner has not reported power in the last second. Reduce power. If the tuner was found with its power reports off, AetherSDR turns them on (every 200 ms) at the next read after unkeying; try again after that.

### RESTORE is dimmed

No match has been saved, or the saved match was forgotten after a tune. Press **BYPASS** with the network in: it saves the match in use. If the tuner was bypassed from its front panel, nothing was saved; step L and C by hand or let the tuner tune.

### RESTORE reports a different value

The tuner did not end at the saved counts, for example because a step got no answer. Read the values in the applet, then press **BYPASS** and **RESTORE** again, or step L and C by hand.

## See also

- [Peripherals](./peripherals.md)
- [KAT500 Tuner Control](./kat500-tuner-control.md)
- [TGXL Tuner Control](./tgxl-tuner-control.md)
