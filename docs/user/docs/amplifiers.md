---
title: "Amplifiers"
slug: "/amplifiers"
description: "AetherSDR controls several linear amplifiers directly, independent of the radio: the ACOM S-series, the SPE Expert 1.3K-FA / 1.5K-FA / 2K-FA and the original 1K-FA, the VK3AMP 600 / 1000 / 2000 W, the Elecraft KPA500 / KPA1500, RF-KIT and OM Power."
---

AetherSDR controls several linear amplifiers directly, independent of the
radio: the ACOM S-series, the SPE Expert 1.3K-FA / 1.5K-FA / 2K-FA and the
original 1K-FA, the VK3AMP 600 / 1000 / 2000 W, the Elecraft KPA500 / KPA1500, RF-KIT and OM Power. Each is configured in
[Peripherals](./peripherals.md) and gets its own applet in the **Amplifiers** category. Any
combination can be connected at once, alongside a PGXL.

An amplifier with no data link at all (RF-sensed, no serial or network
port) can be entered as a [passive amplifier](#using-a-passive-amplifier-no-data-link):
AetherSDR then estimates its output.

The 4O3A Power Genius XL is relayed by the FlexRadio and has its own applet,
described on [Peripherals](./peripherals.md) (PGXL applet). The TelePost LP-100A wattmeter and
the LP-500 / LP-700 station monitors are covered at the end of this page.

An amplifier's applet button stays hidden from the applet bar until that
amplifier is configured and present; it then appears on its own.

> **SWR sweeps:** [AetherSweep](./aethersweep.md) only knows how to check a PGXL. Put any of
> the amplifiers on this page into standby or bypass yourself before sweeping.

## Setup

1. Open **Settings → Radio Setup... → Peripherals**.
2. Click **Add** and choose the amplifier.
3. Fill in the connection (see [Reference](#reference)) and click **Connect**.

**Reconnect automatically** on the Peripherals page retries after a dropped
connection.

For serial-capable amplifiers, choose the **Connection Type**, then either
pick the serial port (**Refresh Serial Ports** rescans) or enter the ser2net
host and **TCP Port/Speed**.

## Using the ACOM S-series

Supports the current S-series line: 500S, 600S, 700S, 1200S, 1400S and
2020S. The model is detected from the amplifier, so there is no model
selector.

The **ACOM Amplifier** applet shows:

- A status pill with the amplifier mode (OPERATE, STANDBY, OFF).
- **PWR**, **REF** (reflected) and **SWR** gauges. They rescale with the
  detected model.
- An info grid with temperature (click to switch °C / °F), high voltage,
  drain current, band and the amplifier's total operating time.
- A fault banner while a fault stands, with **CLEAR** to clear it.
- **STANDBY**, **OPERATE** and **OFF** buttons.

## Using the SPE Expert 1.3K-FA / 1.5K-FA / 2K-FA

In Peripherals, leave the **Amplifier Model** on **1.3K / 1.5K / 2K-FA** (the
default). For the original 1K-FA, see
[Using the original SPE Expert 1K-FA](#using-the-original-spe-expert-1k-fa).

The amplifier only answers when polled, so AetherSDR polls it every 100 ms.
The exact model is identified from its status. If the amplifier goes silent
behind a live ser2net link, the applet reports it as off.

**ser2net:** monitoring and control work with the proxy port in raw or telnet
mode. Powering the amplifier **on** over the network drives the proxy's
DTR/RTS lines, which needs an RFC 2217 telnet port
(`accepter: telnet(rfc2217=true),<port>`). A sample configuration is in the
tooltip on the network address field.

The **SPE Expert Amplifier** applet (button **SPE**):

- Gauges for output power (rescaled with the LOW / MID / HIGH level), antenna
  SWR, and the SWR seen before the ATU.
- Temperature, voltage and current readouts, and a warning / alarm banner.
- **ON** (a DTR/RTS power pulse; works over the network with RFC 2217; if the
  network bridge cannot switch the lines, a note under the buttons says so),
  **OFF**, **OPER / STBY**, the power level (click to cycle LOW / MID / HIGH),
  **TUNE** (the ATU), **INPUT** 1/2, **ANT** (cycles the antenna for the
  current band), and drive up / down.

Popped out into its own window, the applet adds a live mirror of the
amplifier's LCD and a **FRONT PANEL** key group: **BAND −** / **BAND +**,
**SET**, and the manual ATU steps **L −** / **L +** / **C −** / **C +**. These
keys work only while the LCD mirror is current; if its data goes stale they
are dimmed, and the display stays visible.

## Using the original SPE Expert 1K-FA

The original 1K-FA (the model with only an RS-232 port, not the newer 1K-FA
"Taurus") speaks an older protocol at **9600 8N1** and cannot be detected, so
you choose it: in Peripherals, set **Amplifier Model** to **1K-FA (original,
RS-232)**. The fixed serial settings shown next to it change to 9600 8N1. For
a ser2net proxy, set the proxy's serial side to 9600 baud; raw mode is
preferred, because the 1K-FA's binary status loses an occasional frame in
telnet mode.

The **SPE Expert Amplifier** applet works as for the newer models, with these
differences:

- The amplifier streams its status on its own, 5–8 times a second, once
  AetherSDR connects.
- The power level reads **HALF** / **FULL**; clicking it toggles between them.
- The antenna SWR is estimated from forward and reflected power while the
  amplifier is in OPERATE, and is shown as **SWR ≈**. In STANDBY it is the
  value the amplifier reports.
- There is no SWR before the ATU and no LCD mirror, so that gauge row is
  dimmed, the popped-out display says so, and the **FRONT PANEL** keys stay
  dimmed. Hover over a dimmed control for the reason.

### Power on and off

The 1K-FA stays powered while the serial port's DTR line is held high, and
AetherSDR holds it only while it is connected:

- **ON** raises DTR. The amplifier boots in a few seconds.
- **OFF** sends the amplifier's OFF key and then releases DTR.
- **Disconnect**, quitting AetherSDR, or losing the serial link releases DTR,
  and an amplifier that **ON** switched on powers off. Reconnecting, by hand
  or with **Reconnect automatically**, does not switch it back on; press
  **ON** again.
- In the Windows bench, an amplifier switched on at its own front panel
  stayed on when connecting. The final line policy still needs bench
  verification, including the brief DTR pulse during serial open on macOS
  and Linux.
- While AetherSDR holds DTR, the amplifier refuses its own front-panel power
  switch. Use **OFF** in the applet.

Avoid disconnecting or quitting while transmitting: the amplifier then powers
off mid-transmission.

Over the network, **ON** and **OFF** need ser2net with RFC 2217
(`accepter: telnet(rfc2217=true),<port>`) and a serial adapter that has a DTR
line. A plain serial-to-Ethernet converter only passes data: monitoring and
the keys work, but **ON** cannot, so switch the amplifier on at its front
panel.

## Using the VK3AMP 600 / 1000 / 2000 W

A network amplifier controlled over TCP, with live telemetry on UDP. There is
no serial option.

In Peripherals, pick the **Amplifier Model** (600 W, 1000 W or 2000 W; default
2000 W). It sets the forward-power gauge's scale.

The **VK3AMP Amplifier** applet:

- A status pill (`CONNECTED` / —).
- **PWR**, **REF** and **SWR** gauges.
- An info grid with temperature, voltage, current, band and antenna.
- A fault banner. Faults are shown as the amplifier's numeric code; there is
  no fault-name table.
- **BYPASS / AMP ON** (the label shows the current state) and **COOLING**
  (cooling override).
- **ANT** 1–3 antenna select.
- **RAIL LOW / HIGH** voltage-rail buttons. They are unavailable while the
  amplifier is bypassed.
- **RESET**, which asks for confirmation and then holds the reset command for
  about ten seconds.

The VK3AMP reads **Reconnect automatically** only at startup.

## Using the Elecraft KPA500

Choose **Add → Elecraft KPA500** in **Peripherals**, then choose **Connection Type**:

- **Serial:** choose the local port and speed in **TCP Port/Speed**. Supported
  rates are 4800, 9600, 19200 and 38400 baud, using 8N1 with no handshake.
  Close any other program using that port first.
- **Network:** enter a ser2net host and raw TCP port (initial value 2000).
  Configure 8N1, no flow control, and the amplifier's baud rate on the server.
  The local serial speed does not configure the remote port. Use a trusted LAN
  or VPN; this raw connection has no authentication or encryption.

Click **Connect**. The device list shows **DIRECT** for a connected serial port,
**NETWORK** for a connected TCP bridge, and **OFFLINE** when disconnected.
**Cancel** stops a pending network connection. Disconnect
before editing the endpoint. **Connect automatically** controls startup
connection; **Reconnect automatically** also needs to be enabled to retry a
failed or dropped link. Serial and network targets are saved separately.
**Device Information** shows the connected endpoint, amplifier firmware and
serial number from readback; unreported values remain unknown. The same
information appears in the applet's **Settings**.

<img src="/img/kpa500/kpa500-applet-drv.png" width="360" alt="KPA500 Full view with output power, SWR and the radio-sourced DRV meter; illustrative replay values." />

*Full view with replayed telemetry illustrating the DRV meter.*

*The KPA500 applet shows amplifier readback. This capture was taken without RF.*

The **KP500** applet-bar button opens **Elecraft KPA500 Amplifier**. Its shorter
label fits the standard button width and preserves the full name in the applet title.
The button appears after a valid amplifier reply, not just an open connection.
Once detected, it stays available while that connection remains open, including during
power-off or lost replies, so you can wake the amp or inspect **Debug**. Closing
the connection hides the button; reconnecting requires a fresh reply.

The main-window status bar also shows a **KPA** indicator beside the
PGXL indicator. It appears after amplifier detection and stays visible when
the radio disconnects. Closing the amplifier connection hides it.

| State | Meaning | Color |
|---|---|---|
| **FAULT** | The amplifier reports a fault; takes priority over other states | Red |
| **TX** | Fresh power-on and Operate readbacks, with forward power at least 5 W | Red |
| **OPERATE** | Confirmed power on and Operate | Green |
| **STANDBY** | Confirmed power on and Standby | Amber |
| **OFF** | Confirmed power off | Muted |
| **–** | The amplifier is not responding or the required readback is unknown or stale | Muted |

Left-click **OPERATE** to switch to Standby, **STANDBY** to switch to Operate,
or **FAULT** to clear the fault. With keyboard focus on the indicator, press Enter
to perform the same action. These controls wait for the amplifier to report 0 W
and for maintenance to finish. A transmission by any radio client blocks them,
even while the amplifier still shows 0 W. If the power reading expires, the
controls become available again after a fresh 0 W reading and a return to RX.

The applet shows power with a peak marker, SWR, temperature,
voltage, current, confirmed band and amplifier state. **Standby**, **Operate**,
**Fan min**, **Speaker alarm**, **Clear fault**, and the **ON**/**OFF** button
send requests; amplifier replies confirm their displayed state. The power button
shows **ON** when the amp is on and **OFF** when it is off; **—** means its
power state is unknown. Click it to request the opposite state. Its tooltip
explains the action, and the label changes only after amplifier readback.
Waking the amp requires its rear power switch to be on. After a power-off request, a confirmed off reply,
or loss of replies, normal telemetry polling stops. A power-status query every
five seconds detects front-panel power-on; a confirmed on reply resumes normal
polling. The check never wakes the amp. Silence does not prove it is off.
**Speaker alarm** controls the amplifier's audible fault warning. Its setting
refreshes during normal polling, including after a front-panel power-on.
Speaker queries use a command the bootloader ignores when the amp is off.
**RF ACTIVE** and the red status banner mean the amplifier reports forward
power above zero. Radio TX alone does not indicate amplifier activity. The
published serial protocol does not report the RCA **KEY IN** / PTT input state,
so the applet cannot confirm that the radio has keyed the amplifier. Radio TX
still holds power, mode and band changes until RX.

Active features use the same green, Standby amber, and unavailable-control
dimming as the PGXL applet.
**Auto** fan minimum permits the fan to stop; the amplifier still manages
cooling automatically.

**Settings → Follow TX flag** is enabled by default. The amplifier follows
the TX-assigned slice, including split selection, XIT and FM transmit offset,
within the active band plan. Receive-only and Demo radios supply no TX band.
The top band pill shows the confirmed amplifier band and **Follow TX**.
Hover over it, or open **Settings**, for the source frequency, target band and
pending state. Disable the setting to park the amp with the band dropdown
that replaces the pill; it also shows confirmed amplifier readback. Band changes wait while the radio reports TX or the amplifier reports
RF, then send only the latest requested band. Missing readback stops automatic
retries; select again or toggle **Follow TX flag** to retry. Following never
powers the amp on, selects Operate, or keys the radio.

The meter readouts use compact pills beside scales with major and minor ticks.
In **Full**, **DRV** shows the connected radio's measured forward watts before
cable losses. It is not a measurement at the KPA500 input, an RF-power slider
setting, or amplifier output. The scale is **0–100 W**; the pill retains readings
above the scale. **DRV —** means the radio is disconnected or its forward-power
measurement is missing or more than two seconds old. Other fresh meters cannot
keep an old drive reading alive. The source stays radio forward power when the
shared **VU** and **PWR** meters switch to **AMP**. **TX Controls** continues
to show the radio’s forward power and SWR on the radio scale, so drive remains
visible. Its **RF Power** and **Tune Pwr** sliders show percentages.
**Mini** has no DRV row.

The shared **VU** and **PWR** meters use KPA500 output only while its power-on,
Operate and forward-power readbacks are current. If amplifier power telemetry
expires while other replies continue, the shared meters and scale return to
the radio until a fresh amplifier measurement arrives.

The KPA500 SWR scale runs from **1 to 5**, matching the amplifier faceplate;
its display turns amber at 2 and red at 2.5. No RF means SWR is unmeasured.

**Mini** shows the power control, band header, amplifier mode and faults, with
power and SWR meters at the bottom. It hides mode controls and the bottom
**History** and **Settings** buttons. **Full** restores those controls, the other
meters, and any previously expanded drawers; use it to change Standby/Operate
or clear a fault. **History** adds graphs for power, SWR, temperature,
voltage and current over 1, 5 or 10 minutes. Collection continues with the
history collapsed or in Mini mode. Gaps represent unavailable measurements.
The graphs use fixed scales and display measured peaks; values beyond a
scale are clipped. Floating or placing the applet on the canvas opens the
full view with History. Meters and graphs follow the window width, and History
uses extra height for taller graphs. Controls stay grouped at the top. A vertical
scrollbar keeps expanded History and Debug accessible in a smaller window.

<img src="/img/kpa500/kpa500-applet-mini.png" width="360" alt="KPA500 Mini mode with power, SWR, band and amplifier status." />

*Mini mode keeps the essential controls and readings visible.*

<img src="/img/kpa500/kpa500-applet-history.png" width="420" alt="KPA500 expanded history graphs for power, SWR, temperature, voltage and current." />

*History uses amplifier measurements; SWR remains unmeasured without RF.*

**Settings** includes **Temperature in °F**, connection endpoint (and local serial speed), last valid
reply age, firmware and serial number, plus an explanation of history gaps and
scales. **Debug** normally shows connection and
power transitions, control requests, errors and pending band changes. Enable
**Verbose** to include routine queries, raw amplifier replies and decoded telemetry.
Non-printable replies are discarded before they reach device status or diagnostics.
Raw received bytes are escaped in Verbose so they cannot insert log lines or control sequences.
**TX** in this log means protocol writes, not RF transmission. Switching Verbose
changes the displayed history; polling chatter does not displace normal events. **Pause** freezes the display while each bounded 2,000-line view
continues collecting; **Resume** catches up. **Copy** and **Save…** export the
visible paused log or the current buffer.

*Settings and Debug. Station identifiers are redacted.*

**NO RESPONSE** means the connection is open without valid amplifier replies.
Cached readings clear after silence; individual missing fast and slow fields
expire after 3 and 8 seconds. The power button shows **—** and remains available
to request wake while the connection is open. A missing mode response is never treated as Standby. **SWR: NO RF**
means SWR is unmeasured, rather than a measured 1:1 ratio.

Serial connects locally; Network connects directly to a raw TCP serial proxy
and does not require AetherD. Telnet/RFC 2217 and Elecraft Remote Server are
not supported. KAT500 tuner control is not implemented.

### KPA500 Advanced maintenance

Open **Peripherals → Elecraft KPA500 → Advanced**, or **Settings → Advanced…**
in the KP500 applet. Maintenance supports confirmed firmware **01.54**. The
amplifier must be powered on, responding and reporting zero RF; radio TX
blocks all maintenance. Reads run only when requested.

Only one maintenance file chooser opens at a time. Canceling it leaves the
amplifier and files unchanged. Closing Peripherals also closes its chooser;
reopening Advanced lets you start a new selection.

- **Save backup…** reads the 224-byte configuration and saves a `.KPAConfig`
  file with firmware, serial number and CRC32. It includes the power-on banner.
- **Choose backup…** validates a file and shows its identity without changing
  the amplifier. To restore, put the amp in **Standby**, select a backup with
  the same serial number and firmware, check **Replace this amplifier’s stored
  configuration**, then click **Restore selected backup**. AetherSDR verifies
  the written bytes by reading them back. Power-cycle the amplifier manually
  after successful verification; it does not restart automatically.
- **Read banner** loads the confirmed power-on text. Edit up to eight printable
  ASCII characters, then click **Save banner** while in Standby. The confirmed
  label changes only after verified readback.
- **Refresh fault history** reads up to 128 stored events, newest first, with
  amplifier uptime, band, fault code, raw data and a description. Uptime is not
  a calendar timestamp. **Export CSV…** saves the captured table. This history
  is separate from the applet’s live telemetry graphs and **Clear fault**.

Polling, band following and amplifier controls pause during maintenance.
**Cancel operation** stops further requests; it cannot undo bytes already
written. A timeout, disconnect, unexpected response or TX aborts the operation.
Writes are never retried or resumed automatically. An incomplete restore may
have changed part of the configuration; reconnect and inspect the amplifier
before attempting another restore. Fault history is not part of a configuration
backup and is never overwritten by Restore.

<img src="/img/kpa500/kpa500-advanced-window.png" width="720" alt="Peripherals with a NETWORK-connected KPA500 and Advanced backup, restore, banner and stored fault history controls." />

*Advanced maintenance after reading the banner and stored fault history. Station identifiers are redacted.*

## Using the Elecraft KPA1500

> **Not yet validated on real hardware.** The KPA1500 support follows
> Elecraft's published programming reference but has not been run against a
> physical amplifier.
> Reports from owners are welcome.

Add it with **Peripherals → Add → Elecraft KPA1500**, enter the amplifier's IP
address (or host name) and port (default 1500), choose a **Transport**, and
press **Connect**. If you don't know the address, press **Find**: AetherSDR
asks every address on this computer's local networks for a KPA1500 serial
number on that port, over UDP, and fills in the address of the amplifier that
answers (a menu lets you pick when there are several). **Find** sends queries
only and changes nothing on the amplifier.

The amplifier serves the same commands over TCP and UDP on that one port:

- **TCP** (default): a stream connection; meters refresh every 500 ms. The
  connection reads as connected once the amplifier answers, and as lost
  after 3 seconds without a reply, even if the network never closes it. The
  amplifier accepts only one TCP client at a time, so Elecraft's KPA1500
  Remote and AetherSDR cannot both use TCP.
- **UDP**: one command per datagram, so a lost packet never stalls the
  meters, which refresh about every 250 ms. AetherSDR waits for each answer
  (or a short timeout) before asking the next question, so a slow link
  refreshes more slowly rather than flooding the amplifier. The link reads as
  connected once the amplifier answers, and as disconnected after 3 seconds
  without a reply. While disconnected AetherSDR keeps asking, and the link
  comes back by itself on the first answer, whether or not **Reconnect
  automatically** is on. Every control is confirmed by reading the
  amplifier's state back and is retried until it takes; if the amplifier
  never reports the requested state, the applet shows, for example,
  `Operate not confirmed by the amplifier`. While the radio transmits,
  antenna, ATU in-line/bypass and OPERATE retries pause, so AetherSDR never
  repeats one of those relay changes under RF; they resume at least 0.6 s
  after transmit ends. **STANDBY**, cancelling a tune and **CLR FAULT** keep
  retrying while the radio transmits, because they take the amplifier out of
  line or stop it, and you are told if they are not confirmed. How the
  KPA1500 sequences its own bypass relay when STANDBY arrives mid-transmission
  has not been checked on hardware. **TUNE** is
  sent once and never repeated. The amplifier accepts any number
  of UDP clients, so AetherSDR can run alongside Elecraft's KPA1500 Remote.

The transport can be changed only while disconnected.

The **Elecraft KPA1500** applet (button **KPA1500**):

- A status pill, **PWR**, **REF** and **SWR** gauges. Hover over the pill for
  the amplifier's firmware version and serial number.
- An info grid with PA temperature, band and the ATU state; **DRIVE** (input
  power from the radio, 0 in standby and while tuning); **PA** supply voltage
  and current; **FAN** speed; and **FREQ**, the frequency the amplifier is set
  to.
- The amplifier's own tuner summary under the grid: antenna, side, inductance,
  capacitance and stored SWR.
- An `Attenuator in` warning naming the reason when the amplifier's overdrive
  attenuator is engaged, for example `PA CURRENT` or `INPUT POWER`.
- A fault banner showing the code in hex (for example `Fault B0`) and a
  **CLR FAULT** button.
- **OPERATE / STANDBY**. The label changes only when the amplifier confirms.
- The internal ATU: **ATU IN / ATU BYP**, and **TUNE**, which reads
  `TUNING` while a tune runs; press it again to cancel. A full-search tune
  needs RF, so key the radio's own TUNE: nothing in this applet keys the
  radio. **ATU IN / ATU BYP** switches a relay, so it is refused while the
  radio transmits and for 0.6 s after, and the applet shows, for example, `ATU bypass refused
  while transmitting`. **TUNE** is not refused.
- **ANT** **1** / **2**, the amplifier's two antenna connectors. An `ANT n`
  label appears when an external antenna switch reports an antenna number
  from 3 to 32. An antenna change is refused while the radio transmits and
  for 0.6 s after, and the applet shows, for example, `Antenna 2 refused while transmitting`.
- **POWER**, which puts the amplifier to sleep; it reads `ASLEEP` while the
  amplifier sleeps, and pressing it then wakes the amplifier. Waking sends the
  amplifier's power-on command and a Wake-on-LAN packet, which the amplifier
  answers only when its **NET WAKE on LAN** menu item is on. AetherSDR reads
  that setting and the amplifier's MAC address while it is awake, and keeps the
  MAC address so it can wake the amplifier after AetherSDR restarts. Putting it
  to sleep asks for confirmation first, and the question says whether NET WAKE
  is on. If it is off or not reported, the amplifier may not wake again over
  the network. Sleep is refused while the radio transmits: the applet then
  shows `Sleep refused while transmitting`. Waking is never refused. While
  asleep, every other control is dimmed, and hovering over one says whether
  POWER can wake the amplifier. If the connection drops while the amplifier is asleep, or
  just after you put it to sleep (its network may sleep with it), the applet
  stays open and shows `ASLEEP`. The same happens when AetherSDR gets no answer
  from the amplifier at startup and has its MAC address from an earlier
  session, since it may have been left asleep. A refused connection (for
  example while Elecraft's KPA1500 Remote holds the one TCP slot) does not
  count.
  **POWER** then sends the Wake-on-LAN packet and AetherSDR keeps trying to
  reach the amplifier until it answers. **POWER** is dimmed in that state if
  AetherSDR has never read the amplifier's MAC address, or if the amplifier is
  entered by host name and AetherSDR has not reached it during this session. Pressing **Disconnect**
  on the amplifier's Peripherals row, or
  removing the amplifier or changing its address, closes the applet.
- **FAN MIN**, the lowest speed the fans run at, 0 (off) to 5 (full). The
  amplifier raises the speed further as it heats up; **FAN** shows the speed
  it is actually running.
- **TRACK**, which sends the transmit slice's frequency to the amplifier so it
  changes band and recalls its tuner setting without a transmission. It follows
  whichever slice has the TX flag, including split, XIT and the FM repeater
  offset, and coalesces fast tuning into a few updates a second. Band changes
  wait until the radio stops transmitting, including transmissions owned by
  another client. Losing the transmit slice or disconnecting the radio cancels
  pending frequency updates. Slices outside 160–6 m are not tracked, and no
  frequency is sent until the amplifier has reported that it is awake; until
  then **FREQ** shows `Waiting for the amplifier's power state`. **TRACK**
  is off by default and is remembered; turn it off if the amplifier already gets
  frequency from a radio cable.

The amplifier is keyed by its KEY IN line from the radio (for a Flex, an RCA
TX output). There is no network PTT and no lost-link TX inhibit.

## Using the RF-KIT

> **Tested on an RF2K-S, firmware G200C267.** The RF-KIT support follows the
> vendor's published REST API documentation (RFKIT API 0.9.0). Other RF-KIT
> models have not been tried. Reports from owners are welcome.

Add it with **Peripherals → Add → RF-KIT Amplifier**, enter the amplifier's IP
address (or host name) and HTTP port (default 8080), and press **Connect**.
AetherSDR talks to the amplifier's REST API over plain HTTP; there is no login.

The **RF-KIT Amplifier** applet:

- A header with the amplifier's name and the connection pill. The name is
  whatever you set as the amplifier's Personalization Text; if it is too long
  for the space it is shortened with "…", and the full name shows when you hover
  over it.
- **PWR**, **REF** and **SWR** gauges. The scales are fixed, like the
  amplifier's own display: forward power
  0–1600 W, reflected power 0–200 W, and SWR on the amplifier's 1 / 1.5 / 2 / 3 /
  5 / ∞ scale. The reflected-power and SWR bars turn orange from 1.5:1 and red
  from 2:1 (on the reflected-power bar these points follow the forward power).
- An info grid with temperature, supply voltage, current, band, frequency and
  the operational interface (`UNIV`, `CAT`, `UDP` or `TCI`).
- An **ATU** line that starts with a tuner indicator showing what the amplifier
  reports, worded like the KPA1500's ATU: **ATU IN** (AUTO) and **ATU MAN** in
  green. **ATU NO TUNE** is the only red state. **ATU MAN BYP** (manual, network
  bypassed), **ATU BYP** and **ATU OFF** are settings you chose and stay
  neutral. ATU NO TUNE means the tuner is in line but the
  amplifier reports no valid stored tuning for the present frequency; the RF2K-S
  manual says transmission is blocked until one is stored, so press TUNE (with a
  carrier) or tune manually. The indicator is a status and cannot be clicked.
  The rest of the line shows the tuner's mode, setup and L/C values.
- A **TUNE** button, off by default. The vendor's API has no tune command, so a
  stock amplifier cannot use it. It works only on an amplifier whose
  `restServer.py` has been modified to add a tune start (a community
  modification, installed at your own risk, and overwritten by the amplifier's
  updater, after which TUNE stops working). If you installed it, tick
  **Amplifier runs the modified server (TUNE)** in Radio Setup → Peripherals →
  RF-KIT Amplifier. AetherSDR never asks the amplifier whether it has the
  modification: with the box unticked it sends the amplifier nothing new, and
  never touches its sleep timer. A failed tune is not reported by the amplifier,
  so AetherSDR cannot show a result. If the amplifier is asleep, TUNE wakes it,
  which can take several seconds while the button stays grey. The button is
  available while the tuner is in Auto or Manual (the amplifier refuses a tune
  when the tuner is bypassed or off). It is disabled while the amplifier
  reports a tune in progress, when it reads **TUNING**, while the tuner state is
  unknown, and while the amplifier is disconnected. **The amplifier only tunes while a tune carrier is
  being transmitted, and AetherSDR does not transmit one:** start the radio's
  own TUNE first, then press TUNE here. The button turns amber while the
  amplifier reports a tune in progress.

  If RF is removed in the middle of a tune, the amplifier keeps reporting that it is tuning, so the button stays amber and TUNE is unavailable until RF is applied again (or the tuner is reset from the amplifier's front panel). AetherSDR sends no cancel and has no tuner-mode control, so it cannot clear this itself; pressing TUNE again while it is tuning does nothing.

  The RF2K-S manual (section 7.2) says tuning needs **4 to 39 W** of drive, and
  recommends at least 10 W for a precise tune; outside that range the amplifier's
  own Tune button stays inactive. When the forward power the amplifier reports is
  in that range, the TUNE button gets a blue outline as a hint, and its tooltip
  says so (and notes when the drive is under 10 W). It lights for any
  transmission in that range, including MOX, because the amplifier cannot tell a
  tune from other transmit; the amplifier's own Tune button behaves the same
  way. The hint never blocks
  anything: it does not change whether TUNE is available, and the amplifier makes
  the final decision. The manual's procedure is to put the amplifier in standby first. The
  tuner can be switched off per band on the amplifier (Menu → Settings → Tuner →
  Tuner On/Off), which is when you will see **ATU OFF**.
- A red error banner when the amplifier reports an error: the status text from
  `/data`, and the operational-interface error on its own line.
- **OPERATE / STANDBY**, **TUNE** and **RESET** share one row at one width. The
  OPERATE label changes only when the amplifier confirms.
- **ANT** buttons for the internal antennas (1–4). Antennas the amplifier
  reports as disabled, or does not list, are dimmed (hover for the reason), and the amplifier may refuse a change at
  times (it answers 409). **EXT** is dimmed unless the amplifier lists an external
  antenna, and lights, with the switch port ("EXT 16") when the amplifier gives
  one, while the external antenna is in use. It is an indicator only: the
  external antenna cannot be selected from AetherSDR.
- **RESET** asks the amplifier to clear its error state. It is available only
  while the amplifier reports an error (a non-empty status text, or an error
  from its operational interface), when it is red, and it asks you to confirm
  first. Make sure the cause has been dealt with first.

  The RF2K-S manual lists the messages the amplifier raises when one of its
  safety circuits trips, all cleared by this reset: High Antenna Reflection,
  High Input Power, Severe Error LPF, Wrong Frequency, No internal high
  voltage, High Current, Overheating and High SWR. They appear in the red
  **Error** line, in the amplifier's own words. Work out and fix the cause first; the manual's table gives the likely
  one for each.

The operational interface is shown but cannot be changed from AetherSDR:
switching it could cut the amplifier off from the radio driving it. There is no
network PTT.

## Using the OM Power amplifier

The OM Power applet connects directly to the OM Power Remote Control Box over
TCP. The OM3500A has been tested by the contributor; OM2500A compatibility
has not yet been verified.

1. Open **Settings > Radio Setup... > Peripherals**.
2. Choose **Add > OM Power Amplifier**.
3. Enter the remote control box IP address or hostname and TCP port (default
   **10001**), then click **Connect**.
4. Open **OM POWER** from the **Amplifiers** applet category.

The applet shows TCP connection status, drive power from the radio in watts,
raw amplifier output (0-127), mode and fault status. Raw output is not a
calibrated watt reading. `--` means data is unavailable; a last-known mode
is not current telemetry. TCP ONLINE does not mean the amplifier is on.

Use **POWER ON**, **POWER OFF**, **STANDBY**, **OPERATE** or **RESET FAULT**
to request a change. The active colors reflect reported state, not the last
button pressed. A flashing reset button indicates a latched fault. Commands
are restricted by radio state and amplifier telemetry; they are unavailable
while transmitting, tuning or when the radio state is unknown. Software
checks do not replace an independent RF interlock or the manufacturer's
operating instructions.

Control and the optional CAT serial port require a FlexRadio. The CAT responder
answers read-only Kenwood `FA;` frequency queries on HF (1.8–29.7 MHz) at
9600 baud, 8N1. It holds the last confirmed RX frequency during transmit.

**Auto operate** is off by default. When enabled, an explicit POWER ON can
request OPERATE once after confirmed startup, ready standby, fresh RX and zero
RF. The request expires after five minutes. OFF, another startup, TX, TUNE,
unknown radio state, a fault, timeout, disconnection or another command click
cancels it. Removing the device clears its Auto operate and CAT settings.

Standby and Operate can make up to two bounded retries within the original
ten-second response window when the required conditions remain valid. Power
On, Power Off and Reset Fault are not automatically retried. Reconnection
never replays an earlier command.

If a command result is uncertain, independently check the actual amplifier
state and follow **RECOVER / ACKNOWLEDGE COMMAND STATUS** when available.
Some cases require reconnection and fresh telemetry before acknowledgement.
Do not delete the recovery journal to bypass this check. Acknowledgement
clears uncertainty, not the amplifier fault, and sends no device command.
A power-off acknowledgement is not proof of physical shutdown.

The applet's **Connect / Disconnect** button manages TCP only; disconnecting
is not a power-off command. The Peripherals **Reconnect automatically** option
retries the connection, not pending amplifier commands.

## Using a passive amplifier (no data link)

Many amplifiers switch on RF and have no serial or network port, so nothing
can report their output. Add one with **Peripherals → Add → Passive amplifier
(no data link)** and describe it; AetherSDR then estimates the output from
the radio's own forward power and shows it on the TX meters.

:::warning[The estimate cannot detect a fault]

The estimate is the radio's forward power times the gain you entered; nothing
measures the amplifier's output. It keeps showing a normal reading when the
amplifier is faulty, bypassed, in standby or tripped while **In line** is
still set, when the wrong band filter is selected, and when the coax or the
antenna has failed. Put an inline wattmeter or SWR meter after the amplifier
to see its real output and the antenna's SWR, and use that meter, not the
estimate, for an RF-exposure evaluation.

:::

The page has these fields:

- **Preset**: fills the fields with a known amplifier's figures.
  **Manual configuration** is the first entry, for any passive amplifier:
  every figure is yours, and there is no estimate until you enter a gain. Changing any figure of a preset switches to it.
  The line under the preset says where its figures come from.
- **Name**: shown in the applet.
- **Nominal output**: the rated output on every covered band without a value
  of its own. On each band it sets the "above nominal" warning and where the
  S-Meter's power scale turns red.
- **Maximum output**: where the amplifier saturates. The reading never goes
  above it. The S-Meter uses the smallest power scale that holds it (120,
  150, 200, 600 or 2000 W), so a 100 W amplifier that saturates at 125 W is
  shown on the 150 W scale.
- **Maximum input**: the most drive the amplifier accepts. Drive above it is
  flagged in the applet, judged on the highest forward-power sample of the
  last second so that short SSB peaks count.
- **Limit drive to protect the amplifier input**: off by default; tick it to
  hold the radio's drive. While the amplifier is in line, the drive is then
  held under a limit; see [The drive limit](#the-drive-limit).
- **Gain**: the gain in dB on every covered band without a value of its own.
  A new entry reads **Not entered**: until you choose a preset or enter a
  gain, there is no estimate and the meters show the radio's own power.
- **Bands**: the grid's columns are **Band covered**, **Gain** and
  **Nominal output**. Untick a band the amplifier does not cover; there is no output reading
  on it and the meters show the radio's own power, while the drive limit
  still holds the maximum input there. Each band can have its own
  gain and its own nominal output (an amplifier rated 100 W on HF and 80 W on
  6 m, for example); **Default** uses the figure above.

Every change is saved as you make it. **Remove** clears the entry.

The amplifier is set up for one radio: the radio connected when you add it.
The page names it. With another radio connected there is no estimate and the
meters show that radio's own power; **Use with the connected radio** moves
the amplifier to it. Added with no radio connected, or loaded from settings
that name no radio, it is tied to no radio: connecting a radio does not tie
it, and there is no estimate until you choose **Use with the connected
radio**.

### What the meters show

The TX meters show the amplifier's output, labeled **EST** (estimated) in
the meter's text color, on a contrasting backing on the physical meter faces:
before the watts on the S-Meter (**EST 100 W**) and before the forward **(W)**
on the PWR cross-needle meter. On the multi-scale S-Meter with **All
needles**, the power needle stays up while the readout shows another scale;
the readout's left corner then reads **TX EST PO**. Where the S-Meter is too
narrow for the label beside the S scale's numbers, the readout is drawn
smaller so the label clears them. It is calculated from the radio's forward power
and the gain, capped at the maximum output, not measured; near full drive an
amplifier compresses, so it is least accurate there. The meter's tooltip and
its spoken description say it is estimated.
A TMate 2 has no room for the label, so it keeps showing the radio's own
measured forward power, on its usual full scale.

The radio's SWR is measured at the amplifier's input and says nothing about
the antenna behind the amplifier, so the TX meters show no SWR and no
reflected power while they show the amplifier: in **SWR** mode the S-Meter
reads **---** and has no needle, and the PWR cross-needle meter draws no
reflected needle and reads **No SWR** where it usually reads **SWR**. The applet shows the radio's SWR as **Radio input SWR**.
An amplifier that reports its own power (PGXL, KPA500, KXPA100) always takes
the meters instead.

### The Passive Amplifier applet

The **Passive Amplifier** applet in the **Amplifiers** category shows:

- **In line** / **Bypass**: tell AetherSDR whether the amplifier is in the
  signal path. It switches nothing on the amplifier. Bypassed, the meters show
  the radio's own power and a drive limit lifts, so drive returns to your
  setting.
- The output, as **Estimated output 100 W**, or why there is none
  (bypassed, no gain entered, band not covered, transmit frequency outside
  the amplifier's bands, or a TX output the radio cannot measure, such as
  the Hermes-Lite 2's RF1).
- The gain used on the current band. Its tooltip says where it comes from:
  **datasheet, not measured**, **entered** with its date, or **measured**
  with its date.
- The radio's drive against the maximum input, and the **Radio input SWR**:
  the radio's own SWR, at the amplifier input.
- The drive limit: **Drive held to** the radio's drive percent, with the
  limit in watts at the radio's rating, or why drive is not limited (with
  another radio connected: which radio it is set up for). At 100 % it says
  the drive is not limited by this radio, because the limit is at or above
  the radio's full drive. The tooltip gives the figures the limit comes from
  and what the percent cannot promise.
- Warnings: drive above the maximum input, output capped at the maximum
  (saturated), or output above the nominal. The first two use the highest
  forward-power sample of the last second, so a short peak shows them for
  about a second.
- With another radio connected than the one it is set up for, which radio
  that is, in place of an output.

### The drive limit

With **Limit drive to protect the amplifier input** ticked, AetherSDR holds
the radio's drive setting so the amplifier input is meant to stay at or under

> drive limit on a band = the lower of the **Maximum input** and
> nominal output ÷ 10^(gain ÷ 10)

using the band's own nominal output and gain where it has them. With 100 W
nominal, 14 dB and the default 5 W maximum input that is 3.98 W: 100 W ÷
25.1, which is under 5 W.

The limit needs a gain. Until you choose a preset or enter a gain, drive is
not limited and the applet says **Drive not limited: no gain entered**. With a
gain on some bands only, a covered band without one holds the **Maximum
input**.

- The limit only ever lowers drive. **RF Power** and **Tune Pwr** keep your
  setting; the radio writes the lower of the setting and the limit. While the
  limit is under a setting, the TX applet shows **≤** and the held percent
  next to that slider, and the slider's tooltip says why.
- It holds on every way drive is set: the TX applet, CAT, TCI, MIDI and other
  controllers, the per-band drive the radio restores on a band change, and
  the TUNE carrier.
- It follows the transmit frequency, so a band change applies the new band's
  limit before the next transmission. Outside every amplifier band the
  lowest band limit holds. On a band you unticked the **Maximum input**
  holds: it belongs to the amplifier's input, not to a band.
- A lower limit applies at once, also during a transmission. A higher limit,
  or the limit lifting, waits for the end of the transmission, so a carrier
  on air never steps up into the amplifier.
- It lifts, and your setting comes back exactly, when you choose **Bypass**,
  untick **Limit drive**, remove the amplifier, or connect a radio other than
  the one it is set up for. With another radio connected the applet says so
  and names the radio the amplifier is set up for.
- An amplifier tied to no radio does not limit drive, and connecting a radio
  does not tie it: the applet says **Drive not limited: not tied to a
  radio** until you choose **Use with the connected radio**. Tied to a radio
  that is not connected yet, the limit is held until the connected radio is
  known.
- On a TX output the radio cannot measure (the Hermes-Lite 2's RF1) there is
  no estimate, but the drive limit still holds: it comes from the figures on
  the Peripherals page, not from a measurement.
- While a figure on the Peripherals page is not valid, the last valid limit
  stays in force rather than lifting, also after AetherSDR restarts: the
  page keeps your edited figures, and the last valid ones are saved beside
  them until the figures are valid again.

The radio turns the limit in watts into its own drive control, and only a
radio that can do so is limited:

- **Hermes-Lite 2**: drive percent = limit ÷ 5 W × 100, rounded down, from
  the radio's declared 5 W rating. That is a drive setting, not a measured
  output. The HL2 makes about 5.6 W at full drive and its drive steps are
  not linear in watts, so the output at that percent can be above the
  limit, most of all for a limit above about 4.5 W; a limit under the
  lowest drive step (about 0.2 W) cannot be met. A limit of 5 W or more is
  100 %: nothing is held, and the applet says so. Measure with a wattmeter
  if the margin matters.
- **Other radios**: not limited. The applet says **Drive not limited: this
  radio cannot be limited**; keep the drive at or under the limit yourself.

### Calibrate the gain

A datasheet gain is a starting point. Measure it once per band:

1. Put the amplifier into a dummy load, with a wattmeter between them.
2. Transmit a steady carrier at a drive well below saturation, for example
   half the maximum input.
3. Read the radio's forward power and the wattmeter. The gain is
   10 × log10(output ÷ drive) dB; 4 W in and 100 W out is 14.0 dB.
4. Enter it for that band. An entered gain is recorded with the date.

### Presets

Every preset comes from the maker's datasheet or manual; none is measured.
A **stated** gain is the document's own figure. A **derived** gain is
10 × log10(output ÷ drive) from the document's drive and output, so it is
only as good as those two figures.

| Preset | Nominal | Gain | Gain is |
|---|---|---|---|
| 60dBm 100 W HF/6m (2x RD100HHF1) | 100 W | 14.0 dB | derived |
| 60dBm 50 W HF/6m | 50 W | 13.5 dB | derived |
| Xiegu XPA125B | 100 W, 80 W on 6 m | 13.0 dB | stated |
| RM Italy HLA305V | 200 W | 16.5 dB | stated |
| RM Italy BLA350 | 300 W | 14.0 dB | stated |
| Ameritron AL-811H | 600 W | 9.7 dB | derived |
| Ameritron AL-80B | 800 W | 10.7 dB | derived |
| Ameritron ALS-600 | 500 W | 7.8 dB | derived |
| Ameritron ALS-1306 | 1200 W | 11.0 dB | stated |
| ACOM 1000 | 1000 W | 12.2 dB | derived |

The line under the preset gives the figures it rests on and a link to the
document. Because no preset gain is measured, the page says it is
**uncalibrated** until you enter your own.

To add a preset, add an entry to `resources/passiveamp/presets.json` with
the figures, the band list, whether the gain is stated or derived (with the
drive and output it is derived from), and a link to the document they come
from, then send it as a pull request. The tests check every entry for
consistency.

## Using the LP-100A wattmeter

The TelePost LP-100A is a wattmeter, not an amplifier, but it is set up the
same way: **Peripherals → Add → LP-100A Meter**. It connects in one of three
ways:

- **Serial:** a local serial port at 115200 8N1.
- **Network:** a ser2net proxy in raw mode (default TCP 2000).
- **Radio USB:** the meter is plugged into a FlexRadio's USB port. Pick its
  cable from the list. The radio names the cable after the meter's USB serial
  number, and at first labels it as a CAT cable. Only CAT and passthrough
  cables are listed. When you press **Connect**, AetherSDR asks before it
  changes any of the cable's settings on the radio to passthrough at 115200
  8N1, because that replaces them there. The cable stays in passthrough
  afterwards. If another program changes the cable's settings, AetherSDR stops
  using it and does not change them back. To use it again, press **Connect**,
  or, with **Reconnect automatically** on, unplug the meter and plug it back
  in. At startup, or after a replug, AetherSDR never changes a cable that is
  no longer a CAT or passthrough cable: it reports it and waits for you to
  press **Connect**. Radio USB is dimmed, with the reason, when the radio
  reports no CAT or passthrough cable.

**Poll Interval** (100–1000 ms, default 100) sets how often AetherSDR asks the
meter for a reading. In Radio USB mode the radio sends each reading to every
program connected to it, so a longer interval means less traffic for them.

The **LP-100A Meter** applet is in the **Metering** category.

- **Power** and **SWR** gauges, plus dBm, return loss, impedance (Z), phase
  and the meter's power range.
- A status pill: `LIVE` (AetherSDR is polling the meter), `SHARED` (another
  program is already polling it; AetherSDR rides along instead of doubling
  the traffic), `NO DATA` (connected but the meter stopped answering) or
  `OFFLINE`. In both built-in themes, `LIVE` and `SHARED` use the green
  checked toggle colors, `NO DATA` uses the amber ones, and every pill state
  has at least 4.5:1 contrast against its background.

The gear in the applet's title bar opens **LP-100A Settings**. The first three
change the meter itself, over the cable:

- **Power reading:** which power figure the meter sends. **Average** is for
  steady signals. **Peak** holds the highest peak for the time set on the
  meter. **Fast (Tune)** holds peaks for only a quarter second, so the gauge
  moves with your voice.
- **SWR alarm:** the SWR that trips the meter's alarm. **User** is the value
  set on the meter. The meter steps through the other settings on its way,
  including **Off**. Wait until the change finishes before transmitting.
  If the meter reports 1 W or more, the app stops stepping and disables
  the alarm controls. Check the reported setting before trying again.
- **Meter screen:** **Next screen** does the same as the meter's Mode button.
  The meter doesn't report which screen it shows.
- **Power gauge full scale:** the meter reports which range it is on but not
  its full-scale value. Set each range to match the meter.

A mark moves when the meter reports the change. Everything else, such as the
peak hold time and the call sign, can only be set on the meter.

## Using the LP-500 or LP-700 station monitor

The TelePost LP-500 and LP-700 connect to this computer by USB. Add one with
**Peripherals → Add → LP-500/700 Meter**, pick it from the **Meter** list
(**Refresh** looks again) and press **Connect**. There is no port, speed or
address to set. AetherSDR asks the meter for a reading ten times a second.
With **Reconnect automatically** on, it waits for an unplugged meter and
reconnects when it comes back.

The **LP-500/700 Meter** applet is in the **Metering** category:

- The **AVG** bar shows average power, and its marker shows the meter's
  peak. The **PK** bar below it fills to that peak. Both bars' full scale
  follows the range the meter is using, including the range it picked on Auto.
- The **SWR** bar, and the meter's display mode (Average, Tune or Peak
  Hold), peak power, range and coupler channel. In **Peak Hold** the peak
  reads **Hold** and shows the peak the meter is holding, the same number as
  its display, and the **PK** bar fills to that held peak; the **AVG** bar
  still shows average power. A tune carrier often
  overshoots at key-down, so the held peak can sit above the average. The
  meter keeps the held peak for a few seconds after the carrier drops (about
  5 s on an LP-700), then it falls to zero.
- **CH ▸** steps the meter to its next coupler channel and **RANGE ▸** to its
  next power range, the same as the buttons on the meter. Each press is one
  step; the applet shows the result when the meter next reports. Both are
  dimmed while the meter is not sending readings.
- A status pill: `LIVE`, `NO DATA` (the meter is open on USB but sends no
  readings) or `OFFLINE` (the meter was unplugged; the tile stays, dimmed,
  and comes back when the meter does). In both built-in themes, every pill
  state has at least 4.5:1 contrast against its background.

Only one program can use the meter at a time. Close TelePost's LP 500 VM
before connecting AetherSDR, and disconnect AetherSDR before starting LP 500
VM.

The meter does not report reflected power, so the applet does not show it.
If the meter stops, the applet says so; it never shows the radio's own power
reading in its place.

## Reference

| Amplifier | Connection | Defaults |
|---|---|---|
| ACOM Amplifier | Serial, or network through a ser2net proxy in raw mode | 9600 8N1; TCP 7000 |
| SPE Expert Amplifier | Serial, or network through ser2net (raw or telnet) | 115200 8N1 (original 1K-FA: 9600 8N1); TCP 7000 |
| VK3AMP Amplifier | Network only: TCP control, UDP telemetry | TCP 5005; UDP 5010 |
| Elecraft KPA500 | Serial, or network through a raw TCP ser2net proxy | 4800 8N1; selectable locally, configured on the server for TCP; TCP 2000 |
| Elecraft KPA1500 | Network only: TCP or UDP | TCP or UDP 1500 |
| OM Power Amplifier | Direct TCP to Remote Control Box | TCP 10001 |
| LP-100A Meter | Serial, network through a ser2net proxy in raw mode, or a FlexRadio's USB port | 115200 8N1; TCP 2000; poll 100 ms |
| LP-500/700 Meter | USB HID on this computer | poll 100 ms |
| Passive amplifier (no data link) | None: output estimated from the radio's forward power | 100 W nominal, 125 W maximum, 5 W maximum input, gain not entered, drive not limited until **Limit drive** is ticked and a gain is entered |

## Troubleshooting

### The TX meters show the radio's power with a passive amplifier in line

Check, in the **Passive Amplifier** applet, that it says **In line** and
shows an output. With **No output reading**, the reason follows: no gain has
been entered (choose a preset or enter the gain), the radio transmits on an
output it cannot measure (the Hermes-Lite 2's RF1, where the TX applet reads
**not measured on RF1**), the band is
unticked on the Peripherals page, the transmit frequency is outside every
amplifier band, the maximum output is below the nominal output, or the
amplifier is set up for another radio or tied to none (**Use with the
connected radio** on the Peripherals page ties it to the connected radio). An
amplifier that reports its own power, if one is connected, takes the meters
first.

### The KPA1500 says "No reply from the amplifier on UDP port 1500"

AetherSDR sent queries but nothing came back within 8 seconds.

1. Check the address and port: the UDP server uses the same port as TCP,
   which the KPA1500 Utility's **Network** tab shows.
2. Make sure no firewall between the two blocks UDP on that port in either
   direction; replies come back to the port AetherSDR sent from.
3. If UDP still fails, set **Transport** to **TCP**.

### Find does not locate the KPA1500

1. Make sure the computer and the amplifier are on the same network. **Find**
   searches the computer's own networks only (at most 1,022 addresses each),
   skipping VPN tunnels and other point-to-point links, so it cannot reach an
   amplifier behind a router or at the far end of a VPN. Virtual adapters
   that are not point-to-point, such as container bridges, are searched.
   If it reports `Find could not open a UDP socket`, the computer refused
   AetherSDR a UDP socket, and the text after the colon says why.
2. Check the **Port**: it must match the amplifier's, which the KPA1500
   Utility's **Network** tab shows.
3. Allow AetherSDR through the computer's firewall for UDP, or enter the
   address by hand.

### The KPA1500 does not wake when I press POWER

1. On the amplifier, turn on the **NET WAKE on LAN** menu item. Without it the
   amplifier ignores the Wake-on-LAN packet.
2. Connect once while the amplifier is awake, so AetherSDR can read its MAC
   address. The packet is not sent until the MAC address is known.
3. The packet goes to the amplifier's address and to the broadcast address of
   the local network it is on. A router does not forward it, so an amplifier
   on another network may not wake. Use the front panel **ON** switch instead.

### KPA1500 controls show "not confirmed by the amplifier" over UDP

The amplifier did not report the requested state after five tries, about
three seconds.

1. Look at the amplifier's front panel: some changes are refused in certain
   states, such as during a fault or a tune.
2. For **ATU tune**, key the radio's TUNE so the amplifier has RF.
3. If it happens often on a lossy link, set **Transport** to **TCP**.

### The SPE amplifier will not power on over the network

Powering on drives the ser2net proxy's DTR/RTS lines, which a plain raw or
telnet port cannot do.

1. Configure the ser2net port as an RFC 2217 telnet port:
   `accepter: telnet(rfc2217=true),<port>`. The tooltip on the network address
   field has a sample configuration.
2. Reconnect the amplifier in **Peripherals** and press **ON**.

### The original 1K-FA will not power on over the network

The network bridge cannot switch the serial port's DTR line. A note under the
applet's buttons says so when you press **ON**.

1. If the bridge is a plain serial-to-Ethernet converter, switch the
   amplifier on at its front panel; monitoring and the keys still work.
2. For remote power on, use ser2net with `accepter: telnet(rfc2217=true),<port>`
   and a serial adapter that has a DTR line, then reconnect and press **ON**.

### The original 1K-FA switches off when I disconnect

AetherSDR holds the 1K-FA's power line only while it is connected, so an
amplifier that **ON** switched on powers off on **Disconnect**, when you quit
AetherSDR, or when the serial link drops.

1. To keep the amplifier on without AetherSDR, switch it on at its front panel
   instead of with **ON**.

### The VK3AMP takes a long time to connect on Windows

After the amplifier has been idle, the first connection can take 9–12
seconds, because the amplifier answers only broadcast ARP.

1. Wait: AetherSDR waits up to 18 seconds before trying again.

### The RF-KIT will not connect

AetherSDR declares the link up only when the amplifier answers `GET /info` with
an RF-KIT document, so a wrong address or port fails rather than half-connecting.

1. Check the address and port in **Peripherals**; the default HTTP port is 8080.
2. Open `http://<address>:<port>/info` in a web browser on the same network. An
   RF-KIT answers with a short JSON document.
3. If the link drops, AetherSDR marks it down after three failed requests in a
   row; enable **Reconnect automatically** to have it retry.

### The SPE front-panel keys are dimmed

The popped-out **FRONT PANEL** keys work only while the LCD mirror is current.
Its data has gone stale, or the amplifier is an original 1K-FA, which has no
LCD mirror; on the 1K-FA the keys stay dimmed.

1. Check the amplifier's connection in **Peripherals**.
2. Wait for the LCD mirror to update; the keys come back with it.

### The LP-500/700 Meter list says "No meter found on USB"

1. Check the meter is powered and its USB cable is plugged into this
   computer, then press **Refresh**.
2. On Linux, your user needs read and write access to the meter's `hidraw`
   device. Add a udev rule such as
   `SUBSYSTEM=="hidraw", ATTRS{idVendor}=="04d8", ATTRS{idProduct}=="0001", MODE="0660", GROUP="plugdev"`
   in `/etc/udev/rules.d/`, make sure you are in that group, reload the rules
   and plug the meter in again.
3. If it says "USB HID support is not in this build", this copy of AetherSDR
   was built without hidapi and cannot use the meter.

### The LP-500/700 Meter says "Cannot open the meter"

Another program has the meter open, usually TelePost's LP 500 VM. Close it,
then press **Connect** again.

### The LP-500/700 applet shows NO DATA

The meter is open on USB but has sent no valid reading for 1.5 seconds.
Unplug the meter's USB cable and plug it back in; with **Reconnect
automatically** on, AetherSDR reconnects when it comes back.

## See also

- [Peripherals](./peripherals.md)
- [TGXL Tuner Control](./tgxl-tuner-control.md)
- [Meters](./meters.md)
- [AetherSweep](./aethersweep.md)
