---
title: "TX Linearity Check"
slug: "/tx-linearity-check"
description: "Watch how clean your own transmitted signal is while you talk, and measure intermodulation with a two-tone test."
status: "Experimental"
applies_to: ["FlexRadio"]
---

:::info[Status]

**Status:** Experimental · **Applies to:** FlexRadio

:::

A transmitter or amplifier that is driven too hard spreads your signal onto the channels beside it. The linearity check shows that while you transmit: how wide your signal is, and how much of it lands outside your transmit filter.

Open it from **Tools → TX Linearity...**. It works with any microphone, also one plugged into the radio. There is a smaller **TX Linearity** applet (applet-tray button **LIN**, closed by default) that shows the same live picture and the power meter. The gear in the applet's title bar opens the window, where all the controls are. The check never changes your audio; only AetherPD does, and only while you have it on.

The picture has two views:

- **Live**, the one that opens, measures your own signal while you talk. It never keys the radio.
- **Two-tone test** is a diagnostic. **One press of the button transmits** two steady tones and measures the distortion between them. **Back to live** returns to your own signal.

The other controls in the window:

- **APD** turns the radio's predistortion (SmartSignal) on and off. It reads **APD active** while the radio is correcting your signal, and **APD on** while it is on but not correcting yet. It is dimmed when the radio offers none on this band.
- **AetherPD** corrects your signal on this computer. See [Correct your signal with AetherPD](#correct-your-signal-with-aetherpd).
- **Run A** and **Run B** record what you transmit, so that you can compare two settings. See [Compare two runs](#compare-two-runs).
- **Report** opens every figure, and the two runs side by side. The window stays open and follows the measurement. It is dimmed until something is measured.
- **Clear** forgets both runs, the two-tone result and the live figures, and ends a recording.
- **Power** shows your output as a bar, with the watts and the peak of the last two seconds beside it. See [Output power](#output-power).

For a first look with moving pictures, see [TX Linearity](./aethertx-linearity.md).

## Requirements

- A FlexRadio with DAX IQ, and a panadapter on an antenna port that hears your transmitter.
- For the two-tone test: a transmit slice in USB or LSB, and a dummy load.

## Setup

### What is measured

The check looks at the band around your transmission, through a receiver in the radio. It covers your radio, and your amplifier if the sample is taken after it. Without a sample from the radio nothing is shown.

### Set up feedback from the radio

Two lists at the bottom of the **TX Linearity** window say how your signal travels:

- **TX output** is the antenna you transmit on. It is the same setting as the transmit antenna of your slice. Choosing another one transmits nothing.
- **Sampler input** is the port the sample of your signal comes back on.

For an amplifier with its sample connected to the radio, that is for example **ANT1** and **RX_A**.

| Sampler input | Use it for |
|---|---|
| A receive port, such as **RX_A** | A sample from after your amplifier. The choice for most stations |
| Your transmit antenna, such as **ANT1** | The radio's own output, with no cable. Works only on some radios |
| **None** | Nothing is measured, and your receiver is left alone |

On a FlexRadio on your own network, opening the window starts with your transmit antenna by itself. Over SmartLink, choose an input first.

When you choose another port than your transmit antenna, the radio's full duplex (**FDX**) turns on and the panadapter of your transmit slice listens to that port for about a second, to measure its noise. After that you hear the band on your own antenna as usual. Each time you transmit, the panadapter switches to the port and your receive audio is muted, so you don't hear yourself. When you stop, your antenna and audio come back: at once in voice, after half a second in CW and after about a second in digital modes. After the panadapter has moved to another part of the band, or to another band, the first transmission takes about a second longer to come back, because the noise is measured again. Audio that goes to other programs over DAX or TCI is not muted: while your receiver is on the port, they hear the port. FDX goes back to what it was when you choose something else, close both the window and the applet, or disconnect.

The switch takes a moment, so the first instant of each transmission is not measured or recorded. The two-tone test switches first and transmits when the port is heard. If nothing arrives within two seconds, it does not transmit.

The check picks a free DAX IQ channel by itself while the window or the applet is visible, and gives it back when both are closed. If the panadapter is still set to a channel but nothing streams from it, for example after an earlier session, the check uses its own channel and puts the setting back afterwards. With [Auto ESC](./diversity-and-esc.md#auto-esc) on the same panadapter, both share one channel. If Auto ESC was on first, the check uses its sample rate, usually 48 kHz, so the picture is narrower. For the full width, turn Auto ESC off, close and reopen the check, and turn Auto ESC on again.

While feedback is in use, the radio streams that channel at up to 192 kHz whenever a view is open, which is about 12 Mbit/s. If Auto ESC is turned on while the check is open, the second antenna runs at the same rate, so together it is about 24 Mbit/s until the check is closed. On a slow connection to the radio, close the view when you don't need it. The analysis itself runs only while you transmit and takes about 1 % of one processor core.

A panadapter on the transmit antenna can hear the radio's own output with no cable. If it delivers only zeros while you transmit, as some models do, the check says so. To include an external amplifier you need a sample from after it.

:::danger[A transmitter can destroy a receiver input]

Never connect a transmitter or an amplifier to a receive port directly. Use the amplifier's own sample output, a directional coupler or an RF sampler, and check your radio's manual for the level its receive port accepts.

:::

The Power Genius XL has a -60 dB sample output for this. It goes to a receive-only port of the radio, such as **RX A**. A -60 dB sample gives this level at the port:

| Peak power | Level | After a -60 dB sample |
|---|---|---|
| 100 W | +50 dBm | -10 dBm |
| 500 W | +57 dBm | -3 dBm |
| 1500 W | +62 dBm | +2 dBm |

The feedback cable must go to a port that cannot transmit. If the check says the sample is far too strong, lower that panadapter's RF gain first.

### Make sure you are measuring the transmitter

An overloaded receiver makes distortion of its own that looks exactly like yours. The check refuses to show figures when the level is far too high, but it cannot see every case. With a strong sample it shows the figures and says **Strong sample**. That is normal behind an amplifier, and a reason to test the setup once:

1. Note the figures while you transmit.
2. Lower the panadapter's **RF Gain** by 8 dB, or add about 10 dB of attenuation in the feedback path.
3. Transmit the same way again.

The spill **relative to your signal** should stay the same. If it improves, the receiver was making part of it. Keep the lower gain or the extra attenuation.

## Using the live view

Open the window and talk. The figures appear after about 1.5 seconds of speech, and describe roughly the last three seconds of it. Pauses don't count. When you stop, the last figures stay.

A line above the picture says why when nothing can be measured. The picture shows the band around your carrier, with the two bright walls of your transmit filter and the band beyond each of them: a little over three times the width of your filter, and at least 10 kHz. 0 kHz is your carrier. In LSB your signal lies to the left of it. What stands outside the walls is what your neighbors on the band hear of you.

- **Light blue** (mint in AetherSDR 2026), between the walls, is your signal. The bracket on top of it spans the width that holds 99 % of your power.
- **White** (dark in the light theme), outside the walls, is what spills over. The number above each side is the strongest spill there, compared with your signal, and a small ring marks where it was read. The numbers and rings describe the last three seconds, so they stand still while the picture moves.
- The dotted lines marked **IMD3**, **IMD5** and **IMD7** show how far each order of distortion can reach: one, two and three filter widths from your filter. With speech the orders lie on top of each other, so only the two-tone test can give each one a number. FM and CW have no such marks.
- The blue lines are the **ARRL limits** for the two-tone test: −36 dB as far as IMD3, −42 dB as far as IMD5 and −48 dB as far as IMD7. Where your spill is over them, its line turns **red**. The 150 Hz next to the filter, and other stations, don't count.
- The thin line above both holds the recent **peaks**.
- The **dashed line** is the noise. Nothing weaker can be seen.
- **Gray** patches under **Others, left out** were on the port before you transmitted.

A gray spectrum with a few words over it means that it can't be measured; the line above it says why.

Press **Report** for these figures:

| Figure | Meaning |
|---|---|
| **Average** and **peak** | The power that each connected meter saw |
| **Peak over average** | How far your peaks stand above your average power |
| **Occupied bandwidth** | The width that holds 99 % of your power |
| **Spill below your filter**, **Spill above your filter** | The strongest spill just outside your transmit filter, compared with your signal |
| **Next channel below**, **Next channel above** | The total in the 3 kHz beside your filter, compared with your signal |
| **Splatter bursts** | Short jumps of the spill |
| **Noise floor** | Weaker spill than this cannot be seen. A figure with **<** is at most that high |

Other stations don't count. The check listens on the port before you transmit and leaves out what was already there.

The live view gives no pass or fail. The ARRL limits are for two steady tones, and loud words rise above the average that 0 dB stands for, so take red as a hint and use the two-tone test to be sure. The live view is best for comparing: change one thing, talk the same way, and see which way the figures move.

### Compare two runs

1. Press **Run A** and transmit: talk, run the two-tone test, or both. The button shows the length of the recording. Recording itself never transmits.
2. Press **Run A** again to finish, and change the setting that you want to compare.
3. Press **Run B** and transmit the same way. Press it again to finish.
4. Press **Report**.

The report shows both runs with their settings, what changed from A to B, both spectra on top of each other, the two-tone products against their limits, and every figure in columns. **Text** shows the same as text, and **Copy** copies it.

Pressing the other run's button also finishes a run. So do closing the TX Linearity window and disconnecting. Record a run again to replace it; a run without a transmission replaces nothing. If you change a setting while a run records, the report says so. The runs are kept until you press **Clear** or close AetherSDR.

Talk for about the same time, and say the same words, in both runs. Average power includes the pauses between words.

### Output power

Choose under **Power** which meter the bar follows. The list has the radio and every device that AetherSDR is connected to and that answers, by name. A device that goes away leaves the list.

| Source | What it reads |
|---|---|
| **Radio** | The radio's own forward power meter |
| Amplifiers | The output of a Power Genius XL, ACOM, SPE, VK3AMP, KPA500, KPA1500, KXPA100 or RF-KIT amplifier |
| **TGXL** | A Tuner Genius XL's output power |
| Wattmeters | A TelePost LP-100A, LP-500 or LP-700 |

Your choice is kept. While its device is away the bar shows the radio, and it goes back when the device returns. An amplifier without a data link isn't listed, because nothing measures its output.

The bar follows every reading of the meter; the watts beside it are steadier, so that you can read them. It grows with the square root of the power, as on a wattmeter, so that a few watts still show. The gold mark is the peak of the last two seconds. A Power Genius XL and a Tuner Genius XL are read over their direct connection, or through the radio when there is none. If the source has not sent a reading for two seconds, the bar says so.

### Modes

- **AM:** the carrier counts toward the power, so the occupied bandwidth reads narrow. The spill is the figure to watch.
- **FM:** bandwidth and spill only.
- **CW:** the spill around the keyed carrier, which shows key clicks.
- **Digital modes:** bandwidth and spill only.

## Using the two-tone test

:::warning[One press transmits]

Use a dummy load. The **Two-tone test** button keys the radio at once, at its **Tune** power, until you press **Stop**, for at most 10 seconds. There is no second question. Its tooltip names the power and the antenna.

:::

Where the distortion products come close to a band edge or cross it, the tooltip says so, also before the test, and the report keeps the note with the result.

The radio makes the two tones itself, at 710 and 1900 Hz. They **do not pass through AetherTX**, so the test says nothing about your compressor, AetherVoice or microphone. It checks the radio and the amplifier.

1. Connect the dummy load, and set the radio's Tune power to a low value.
2. Press **Two-tone test**. **Stop** ends it at once. So do **Back to live**, closing the view you started it from, and the lit **TUNE** button.

The figures are measured again about once a second while it transmits, and the last ones stay. There is no rest period between tests: let the PA and the dummy load cool when you run several. A PA that is already too hot, or a supply that is already too low, refuses the test before anything is sent. The test ends by itself when:

- the time limit is reached
- SWR goes above 2.0
- the PA is hotter than 75 °C
- the supply falls below 11 V
- the PA temperature or supply voltage stops reporting, if the radio reported it at the start
- the frequency, mode, transmit slice or transmit antenna changes
- the power and SWR meters stop updating for two seconds
- the feedback stops or contains only zeros
- the radio leaves transmit

:::warning[If the app stops responding]

The time limit and the other checks run in AetherSDR. If the app hangs during a test, they cannot unkey the radio. Then only the radio's own transmit time-out, or switching the radio off, is certain to end the transmission. Set the time-out before you test: **Timeout (sec)** in **Settings → Radio Setup... → Transmit**. The button's tooltip and the report warn you while it is off.

:::

If a test is cut off by a lost connection, AetherSDR sets **TUNE** back to a single carrier the next time it connects to that radio.

While it transmits, a large red **Stop** button lies across the top of the window, and the picture shows the time that is left.

### Read the result

In the picture the two tall light blue bars are the tones. The white bars beside them are the distortion products, each at its own frequency, with its level on top. The blue mark on each (cyan in AetherSDR 2026) is the limit for that product. The dashed line is the noise. The line above the picture gives the verdict, and **Report** has the rest:

- **IMD3**, **IMD5** and **IMD7** are the distortion products, compared with **one tone**. Compared with **PEP** (peak envelope power) they are 6 dB lower. Check which one a published figure uses before you compare.
- A product below the noise floor has a **<** before it: it is weaker than that, by an unknown amount.
- If the feedback receiver was overloaded, no figures are given and the test is not used in a comparison. Add attenuation and test again.
- **Gain at the peaks** shows how much the transmitter compresses, and its phase shift. It holds for these two tones only.
- **The verdict** compares the products with the limits the ARRL uses for its Clean Signal Initiative: -36, -42 and -48 dB from one tone for IMD3, IMD5 and IMD7. It covers one measurement on one frequency. Only the ARRL Lab certifies equipment.

### Compare predistortion off and on

On a FlexRadio with SmartSignal, record a two-tone test as **Run A** with **APD** off, and another as **Run B** with it on, at the same frequency and power. In the report, a negative difference for a product is an improvement. In the picture, the wider gray bars behind the white ones are the last test with APD off.

## Correct your signal with AetherPD

:::info[Experimental]

**Needs:** a FlexRadio on your local network · AetherSDR for Linux · USB or LSB · the **PC** microphone.

Tested on a FLEX-8600 at 5 W into a dummy load, without an amplifier. On other models the button's tooltip says that it was not measured there. Start with low power into a dummy load, and check the result.

:::

AetherPD listens to your transmitted signal through the **Sampler input** and bends your audio the other way, so that the distortion cancels out. It learns while you talk. It never keys the radio.

1. Choose the **Sampler input**, as for the check itself. Use a port that hears your signal after the amplifier, such as **RX_A**, and mind the [safe level](#set-up-feedback-from-the-radio).
2. Turn off the radio's own **APD**. The two cannot run together.
3. Press **AetherPD**. The line below says **ready: transmit to calibrate**.
4. Transmit and talk normally for some seconds. The line goes from **Looking for your signal** to **Calibrating** and **Correcting**.

| Button | Does |
|---|---|
| **AetherPD** | On and off. Off during a transmission takes effect when it ends. It is always off after a start and after connecting |
| **Bypass** | Sends the same signal without the correction. Use it with [Run A and Run B](#compare-two-runs) to hear and see the difference |
| **Calibrate** | Forgets what was learned and learns again while you transmit |
| **Copy details** | Copies the numbers behind the line, for a bug report |

What was learned is kept from one transmission to the next. It is forgotten when you change the frequency, the power, the antenna, or the state of the amplifier or tuner. Until it has learned again, your signal goes out uncorrected. The same happens when the sampler signal is lost or too strong; your transmission goes on.

Good to know:

- You can close the TX Linearity window. AetherPD goes on.
- AetherPD makes the signal itself, with your transmit filter. Your audio still goes through AetherTX. The radio's own speech processor and equalizer are not in the path.
- Your average power can be a little different with AetherPD on. Look at your wattmeter, and don't raise the power to make up for it.
- The two-tone test and the radio's recorded messages (DVK) are not available while it is on, because the radio makes those after AetherPD.
- Changing to a mode other than USB or LSB turns it off.

| The line says | Do this |
|---|---|
| **your loudest syllables do not reach full drive yet** | Raise the AetherTX output, or speak up. It learns from your peaks |
| **the sampler input is overloaded** | Add attenuation in the sampler path, or lower that panadapter's RF gain |
| **AetherPD stopped the audio after an error** | Nothing is sent any more. Turn **AetherPD** off and on, and send the details with a bug report |
| **the sampler signal was lost** | Check the cable and the **Sampler input** |
| **move the panadapter's center closer to your frequency** | Do that, or zoom in on your signal |

## Troubleshooting

### The figures stay empty while I talk

Read the line above the picture; it says why. Common reasons:

- Not enough speech yet. Keep talking for a few seconds.
- The feedback is too weak. Reduce the attenuation, but stay below the safe level.
- The transmit frequency is outside the feedback panadapter. Center it on your frequency.

### "Radio's output" never appears

1. Check that the panadapter has no IQ channel of its own: set **IQ Ch** to **None** in its DAX flyout.
2. Check in the **DAX IQ** applet that at least one channel is free (a radio has two or four, depending on the model).
3. Choose the **Sampler input** again.

### The Two-tone test button is dimmed

Its tooltip says what is missing. A sampler input must be in use, the slice must be in USB or LSB, and the transmit filter must pass 600 to 2000 Hz. The test frequency must also lie inside the active band plan; if it doesn't, the button works but the line above the picture says why nothing was sent.

## Accessibility

Every figure shown in the plot is also given as text in the report, which can be read with the keyboard: press **Text** in the report. The picture and the power bar describe themselves to screen readers. A change of status, a refusal and a verdict are announced to screen readers. The dimmed controls carry the reason in their description.

## See also

- [Aetherial Audio](./aetherial-audio.md)
- [Before You Transmit](./before-you-transmit.md)
- [DAX IQ Streaming](./dax-iq-streaming.md)
- [Meters](./meters.md)
- [ARRL Clean Signal Initiative, QST April 2026](https://www.arrl.org/files/file/CSI/GS_April_2026_Launch_of_ARRL_CSI.pdf)
