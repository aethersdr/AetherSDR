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

The **MFJ** applet shows an MFJ-998 IntelliTuner connected to the computer by its rear serial port: forward power, SWR, the antenna, whether the matching network is in or bypassed, the last tune, and the L and C in use. It can also ask the tuner to tune and, once you allow it, change L, C, the antenna and other settings. The tuner is independent of any amplifier: PWR and SWR are the tuner's own readings, and the only thing AetherSDR tells it is whether the radio is transmitting.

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
   - **Allow control writes** (off by default): enables L, C, antenna, amplifier relay, AUTO / SEMI, **STORE** and **BYPASS**.
   - **Power telemetry**: how often the tuner reports power while keyed, **A** every 200 ms, **B** every 100 ms or **C** every 500 ms. Setting it writes to the tuner, so it needs **Allow control writes**. With control writes off, AetherSDR writes nothing to the tuner and uses the tuner's own setting as it finds it.
4. The **MFJ** button appears in the applet bar, under **Transmit**, while the port is open.

## Using the applet

**PWR** shows the tuner's forward power, moving like AetherSDR's other meters, and a white marker holds the highest reading of the last few seconds. After you unkey it shows **S.PK**, the highest reading of that over, with the average beneath. The tuner reports a smoothed value a few times a second, so **S.PK** is a sampled peak, not a PEP reading. **SWR** comes from the tuner's forward and reflected readings.

The tiles show **ANT 1** or **ANT 2**, **NET IN** or **NET BYP** (the matching network in circuit or bypassed), **MATCH OK** or **MATCH HIGH** (the tuner's own SWR flag while keyed), and the last tune: its final SWR, **TUNE FAIL** or **TUNE INT** (interrupted).

**L** and **C** show the values in use. Press one to type a new value, or use the arrows: **L▼**/**L▲** move one 0.095 µH step, **C▼**/**C▲** one capacitor step. Each change is read back from the tuner, and the line at the bottom of the applet shows what was asked and what the tuner now reports.

**BYPASS** sets L 0 and C 0, which takes the network out, and keeps the values in use. The key then reads **RESTORE**, which puts them back. A tune forgets the saved values. In **AUTO** the tuner may retune at the next key-down if the SWR is over its threshold; switch to **SEMI** to keep the bypass.

**STORE** saves the L and C in use in the tuner's memory for this frequency.

When a key cannot be used, it is dimmed and its tooltip says why. If the tuner refuses a request, the reason appears in orange under the last command.

### On the air

Antenna, amplifier relay, AUTO / SEMI, bypass and telemetry changes are refused while the radio transmits or RF is on the line. L and C may be changed on the air only at 20 W or less, the limit the MFJ-998 manual gives for manual tuning. That check uses the tuner's own power reading from the last second, so power telemetry must be on; without a fresh reading the change is refused. **STORE** works at any power.

## Reference

| Setting | Default | Stored as |
| --- | --- | --- |
| Serial port | none | `Peripherals → Mfj998 → SerialPort` |
| Read L, C, antenna and relay | on | `Mfj998 → Reads` |
| Allow TUNE | off | `Mfj998 → AllowTune` |
| Allow control writes | off | `Mfj998 → AllowControl` |
| Power telemetry | A (200 ms) | `Mfj998 → Telemetry` |

Log messages are in the **MFJ-998 Tuner** category (`aether.mfj998`): reads, each write and its read-back, refusals, and one line per over. **DIAG** in the applet adds one line for every raw power record.

## Troubleshooting

### The MFJ button does not appear

The serial port is not open.

1. Open **Settings → Radio Setup... → Peripherals → MFJ-998 IntelliTuner** and check the port and its status.
2. Close any other program that has the port open.
3. Click **Connect**. AetherSDR retries the port every 5 seconds while it is set.

### L and C show a dash

The tuner has not been read yet. Reads run only while the tuner is idle, the radio is receiving and the line has been quiet for 1.5 s. Check that **Read L, C, antenna and relay** is on, then wait a few seconds after unkeying.

### L or C changes are refused on the air

The power on the line is over 20 W, or the tuner has not reported power in the last second. Reduce power, or turn on power telemetry under **MFJ-998 options**.

## See also

- [Peripherals](./peripherals.md)
- [KAT500 Tuner Control](./kat500-tuner-control.md)
- [TGXL Tuner Control](./tgxl-tuner-control.md)
