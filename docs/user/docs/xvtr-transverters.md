---
title: "XVTR (Transverters)"
slug: "/xvtr-transverters"
description: "AetherSDR supports transverters for VHF, UHF and microwave operation through the FlexRadio's XVTR configuration and its XVTA / XVTB antenna ports, and transverters on a networked Icom or a Hermes-Lite 2."
status: "Supported"
applies_to: ["FlexRadio", "Networked Icom (early)", "Hermes-Lite 2 (early)"]
---

:::info[Status]

**Status:** Supported · **Applies to:** FlexRadio, Networked Icom (early), Hermes-Lite 2 (early)

:::

AetherSDR supports transverters for VHF, UHF and microwave operation through
the FlexRadio's XVTR configuration and its XVTA / XVTB antenna ports. A
networked Icom keeps no transverter list, so AetherSDR holds one for it and
does the frequency conversion itself; see
[Transverters on a networked Icom](#transverters-on-a-networked-icom). The
Hermes-Lite 2 works the same way; see
[Transverters on a Hermes-Lite 2](#transverters-on-a-hermes-lite-2).

## Setup

### Configuring a transverter

<img src="/img/screens/radio-setup-transverters.png" width="679" alt="Transverters page headed FLEX-8600, with tabs 2m, 70cm, 23cm and a plus tab. The 2m tab shows Name 2m, RF Freq 144.000 MHz, IF Freq 28.000 MHz, LO Freq 116.000 MHz, LO Error 0.000000, RX Gain 0.0 dB, RX Only Disabled, Max Power 10.0 dBm, a green Valid status and a red Remove button." />

*Radio Setup, Transverters page, showing a transverter already set up on the radio.*

1. Open **Settings → Radio Setup... → Transverters** (or click **XVTR** in the
   panadapter's Band panel, which jumps there).
2. Click **Create New Transverter**.
3. Fill in:
   - **Name** — up to four characters, e.g., "2m"
   - **RF Freq (MHz)** — transverter RF frequency (e.g., 144.000)
   - **IF Freq (MHz)** — radio IF frequency (e.g., 28.000)
   - **LO Freq (MHz)** — calculated for you (RF − IF)
   - **LO Error (MHz)** — local-oscillator calibration offset
   - **RX Gain (dB)** — transverter receive gain
   - **RX Only** — disable TX for receive-only transverters
   - **Max Power (dBm)** — maximum safe TX drive. A decimal comma is read as a
     point: `0,5` is 0.5 dBm

   Press Enter or leave a field to save what you typed. An untouched field
   follows the radio and sends nothing.
4. The entry shows **Valid** or **Invalid** as the radio checks it. **Remove**
   deletes it after the radio confirms removal.

Transverter tabs follow the radio’s reported inventory. A new tab appears when
the radio reports the transverter, including changes made by another client.
After a reconnect or replacement, edit the current tab; an old editor cannot
change a newly created transverter that reuses the same number.

### Antenna ports

XVTR bands use the **XVTA** or **XVTB** antenna ports. The radio routes
through the transverter when these ports are selected. You can give the ports
friendly names in **Radio Setup → Antennas**; the radio still uses XVTA/XVTB.

The internal antenna tuner is outside the transverter TX path. Selecting
**XVTA**, **XVTB** or **XVTR** as the TX antenna dims **ATU**, **MEM** and their
status indicators in [TX Controls](./tx-controls.md). **TUNE** remains available
to check transverter drive with a carrier; set the transverter's **Max Power
(dBm)** for its rated input.

### Transverters on a networked Icom

On a single-receiver networked Icom, **Settings → Radio Setup... →
Transverters** shows a table that AetherSDR stores for that radio. (On macOS,
Radio Setup is in the application menu: **AetherSDR → Preferences…**. The
dual-receiver IC-7610, IC-7760, IC-7851 and IC-9700 are not served.) The radio
only ever tunes the IF;
AetherSDR adds the LO, so the VFO, the panadapter, spots, TCI and CAT show the
operating (RF) frequency.

1. Click **Add** and fill in the row:
   - **Name** — the band button's label, e.g., "QO-100". Each row needs its own name;
     **Apply** refuses two rows with the same name
   - **IF low (MHz)** / **IF high (MHz)** — the part of the radio's range the
     transverter uses, e.g., 28.500 to 29.000
   - **RX LO (MHz)** — receive LO; RF = IF + LO, e.g., 10461.000
   - **TX LO (MHz)** — transmit LO of a split up/down converter, e.g.,
     2371.500; leave it empty when transmit uses the receive LO
   - **Max Power (%)** — the most RF power the transverter's input takes, as
     a percentage of the radio's RF power setting, e.g., 5; leave it empty for
     a receive-only transverter. A value that is not a whole number from 1 to
     100 (for example 500, or 5%) also makes the transverter receive-only
   - **Enabled** — untick to keep a row without using it
2. **RF range** shows the resulting band, the transmit range when the TX LO
   differs, and "receive-only" when no Max Power is set.
3. Click **Apply**. Incomplete rows are saved but ignored.

A transverter becomes active when you tune into its RF range: by its band
button, a typed frequency or a spot. It stays active while the radio's IF stays
inside the IF range. Tuning up to 1 MHz past either end of the RF range holds
the radio at that edge. A frequency that is outside the radio's own range and
outside every transverter's RF range is refused with a notice, and the radio
does not move. The transverter stays active until the radio reports a frequency
outside its IF range. Tune to a native frequency outside that range to leave
the transverter band.

### Transverters on a Hermes-Lite 2

The Hermes-Lite 2 uses the same table, band buttons and Max Power as a
networked Icom, with three differences:

- **One slice.** A transverter becomes active only while one slice is open,
  and no second slice (panadapter) opens while one is active. Close the other
  slices first; the refusal says so.
- **IF inside the radio's range.** The Hermes-Lite 2 tunes 0.1 to 38.4 MHz. A
  transverter whose IF lies outside that range never becomes active, and
  tuning to its band is refused with a notice.
- **Max Power is held in the radio's drive.** The Hermes-Lite 2 has no power
  readback: the RF power it reports is the drive AetherSDR writes. While a
  transverter is active no drive above Max Power is written on any path: the
  RF power and TUNE settings, the per-band drive recalled on the IF band, and
  an over keyed with the radio's own PTT input or CW key. A receive-only
  transverter (no Max Power) holds the drive at 0, and so does its IF after
  the row is disabled, until the radio is unkeyed and off the IF. RF power and
  TUNE power set on a transverter are not saved as any band's settings; when
  you leave it, the band's own settings apply again.

#### Transmit and Max Power

A transverter with no **Max Power** is **receive-only**: **MOX**, **TUNE** and
the antenna tuner are refused with the notice "The *name* transverter has no
Max Power set, so it is receive-only".

With a **Max Power** set, AetherSDR holds the radio to it while the transverter
is active:

- Tuning into the transverter lowers the radio's RF power to Max Power if it
  is higher.
- AetherSDR writes the earlier power back only when the radio is unkeyed and
  has reported a frequency outside the transverter's IF range. Until then,
  power requests stay held to the old Max Power. An edit in Radio Setup
  (rename, disable or remove the row, or clear its Max Power) leaves the radio
  on the IF, so the edit itself never raises the power. Until you tune off the
  IF, AetherSDR also refuses to key (MOX, TUNE, CW) or turn VOX on while the
  radio reports an RF power above the held Max Power, for example after a
  raise at the front panel. Tune off the IF to get the earlier power back.
- If you change RF power while on the transverter, in AetherSDR or on the
  radio's front panel, the earlier power is not written back when you leave.
  The radio keeps the power it was held to: a request above Max Power (the
  slider dragged to 80% with a 5% Max Power, say) is sent as 5%, and 5% is
  what stays.
- **RF Power** and **Tune Power** requests above Max Power reach the radio as
  Max Power.
- **MOX** and **TUNE** are refused until the radio has reported an RF power at
  or below Max Power. If you raise power on the radio's front panel,
  AetherSDR does not change it back, and refuses to key until it is lowered.
- If the radio reports an RF power above Max Power during an over that
  AetherSDR keyed (MOX, TUNE, CW or a TCI client), AetherSDR unkeys it with
  the notice "Unkeyed: the radio's RF power rose to …". During TUNE an Icom
  reports the level of the tune carrier, and AetherSDR checks that level.
- If you lower Max Power while TUNE runs, AetherSDR ends the TUNE with the
  notice "TUNE ended: the *name* transverter's Max Power was lowered to …".
  Start TUNE again to tune at the new Max Power.
- **VOX** turns on only when the radio has reported an RF power at or below
  Max Power, the same check as MOX; otherwise it is refused with the notice
  "VOX not turned on: …". While VOX is on, if the radio reports an RF power
  above Max Power, AetherSDR turns VOX off, unkeys the radio if it is
  transmitting, and shows the notice "VOX turned off: the radio's RF power
  rose to …". VOX is turned off rather than only unkeyed, because VOX would key
  again on the next audio at the same power. Turn VOX on again after you lower
  the power.

:::warning[Max Power is not hardware protection]

Max Power works only while AetherSDR is running and connected to the radio.
When AetherSDR is closed or disconnected, nothing limits the radio's power,
and the radio puts out whatever its own power setting says. Protect the
transverter input in hardware too, for example with an attenuator sized for
the radio's full output.

AetherSDR also sees a power change made at the radio only when it next polls
it. On an Icom it reads RF power about every three seconds, so if you raise
power on the radio's front panel just before you key, the radio can transmit
above Max Power for up to about three seconds before AetherSDR sees the raise
and unkeys. Do not change power at the radio while on a transverter.

:::

Max Power is a percentage of the radio's power setting, not watts: the same
percentage is a different power on an IC-705 running from its battery and from
an external supply, and the output is not exactly proportional (one IC-705 on
an external supply gave about 0.7 W at 5%). Measure the output into a dummy
load at the percentage you choose, and start low.

The radio's own PTT and front-panel key are outside AetherSDR's control.
AetherSDR lowers the radio's power when the transverter becomes active, but it
cannot stop the radio keying itself: check the radio's power before keying a
transverter from the radio.

Before AetherSDR writes the earlier power back on leaving a transverter, it
checks that the radio is not keyed. A key made at the radio counts only once
the radio has reported it, and an Icom is polled about every half second. A
key made at the radio within that half second before the write can transmit
at the earlier power. Do not key at the radio while leaving a transverter.

AetherSDR unkeys on a power raise only during an over that it keyed, or
while VOX is on. After that over ends, a key made with the radio's own PTT is
left alone, even if the power rises, unless VOX is on: AetherSDR cannot tell a
VOX key from the radio's own PTT, so while VOX is on it treats every over as a
VOX over.

The earlier power is kept only for the current connection. After a disconnect
or a restart of AetherSDR on a transverter band, the radio stays at the Max
Power, and leaving the transverter does not write the earlier power back. Set
RF power again after you tune away.

The radio's internal antenna tuner stays unavailable on a transverter band.

Receive-only and Max Power follow the **active** transverter: the one whose
band you tuned to, and only while the radio's dial stays in its IF range. On
the radio's own bands it transmits as usual, and on an IF frequency with no
transverter active AetherSDR has nothing to protect.

TCI clients see `tx_enable:<trx>,false;` while a receive-only transverter is
active, and `true` on one with Max Power set. After
tuning away, AetherSDR releases the interlock and updates TCI when the radio
reports a frequency outside the IF range. If the radio stays on the IF, MOX
and TUNE stay blocked.

While the radio is keyed, a tune onto a transverter band is refused with the
notice "Unkey before tuning to the *name* transverter band", and the radio stays
where it is. Keyed means a MOX or TUNE from AetherSDR, the radio's own PTT,
footswitch or front-panel key, or a CW text (CWX) message the radio may still be
sending. A CWX message counts as keyed from the moment it is sent until the
longest time it could take at the current speed, plus a second; clearing the
message ends that at once. Unkey first, then tune.

The same tune is refused while VOX is on, with the notice "Turn VOX off before
tuning to the *name* transverter band", on a receive-only transverter, and on
one with Max Power unless the radio has already reported an RF power at or
below it. On the transverter's IF, VOX would key the radio on audio before
AetherSDR could lower the power. Turn VOX off, tune, and turn VOX on again on
the band.

AetherSDR sees the radio's own key through its regular poll (every 250 ms on
the IC-705), so a tune sent within that time of a front-panel key-up or key-down
is judged on the last reading.

TCI reports the transmit frequency through the TX LO (`tx_frequency` is
2400.040 MHz for a 10489.540 MHz QO-100 downlink).

While client transverters are configured, the upper limit in TCI's
`vfo_limits` is raised to the top of the highest transverter band (10490 MHz
for the QO-100 example), both in the start-up burst and in the answer to a
`vfo_limits` query. The value is not re-sent after start-up: TCI defines
`vfo_limits` as a start-up message, so a client that connected before you
changed the list sees the new limit when it reconnects or queries. Without
client transverters the limits are unchanged.

The range is advertised as one block from the radio's bottom edge to the top
transverter band, although the radio cannot tune the gap between them; a tune
into that gap is refused with a notice. WSJT-X 3.0.2 and JTDX do not act on
`vfo_limits` at all; they reach 10489.540 MHz because they apply their own
limits.

## Using transverter bands

### Selecting a band

1. Click **Band** in the panadapter's overlay menu.
2. Your configured transverter bands appear as their own buttons in the band
   grid, between the HF bands and the utility row. On a networked Icom they
   appear beside the radio's own bands.
3. Click one to tune to it.

The [Band applet](./panadapter-controls.md#band-applet) (button **BAND**) shows the same transverter buttons in the applet panel.

Band stacks are kept per transverter band.

### Built-in 4 m and 2 m (FLEX-6500 / FLEX-6700)

On the FLEX-6500 (4 m, Region 1) and FLEX-6700 (4 m and 2 m), **4** and **2**
band buttons appear in the band grid. They open a slice through the radio's
XVTR path, using its built-in transverter or an external one, as SmartSDR
does.

### Entering a frequency

When on an XVTR band (antenna XVTA/XVTB or frequency above 54 MHz):

- Bare integers get the decimal inserted after the 3rd digit
- `1446` → 144.6 MHz
- `14696` → 146.96 MHz
- `4401` → 440.1 MHz
- Explicit decimals work normally: `144.6` → 144.6 MHz

Direct entry works above 450 MHz.

On a FlexRadio, two transverters can cover the same band. When you move into
that band by typing a frequency or recalling a memory, AetherSDR picks the one
with the highest **RF Freq** at or below that frequency. A transverter named
exactly after the band is always picked first. Each transverter's own button
under **XVTR** selects that transverter.

## Reference

### Microwave bands

AetherSDR knows the microwave bands for band-stack and bookmark grouping:

| Band | Range (MHz) | Default (MHz) |
|---|---|---|
| 13 cm | 2300–2450 | 2304.100 |
| 9 cm | 3300–3500 | 3456.100 |
| 5 cm | 5650–5925 | 5760.100 |
| 3 cm | 10000–10500 | 10368.100 |

All default to USB. They need a configured transverter; they are not band-grid
buttons of their own. Common band-name aliases are accepted (for example
`70cm` for 440).

A radio can also advertise which bands it supports, and the band UI follows
it.

## See also

- [Radio Setup](./radio-setup.md)
- [Panadapter Controls](./panadapter-controls.md)
- [CAT Control](./cat-control.md)
- [TCI Server](./tci-server.md)
