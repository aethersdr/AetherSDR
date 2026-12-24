---
title: "AetherModem Packet Radio"
slug: "/aethermodem-packet-radio"
description: "AetherModem is AetherSDR's built-in AX.25 packet modem."
status: "Supported"
applies_to: ["FlexRadio", "Hermes-Lite 2", "Networked Icom (IC-705 and IC-7300MK2 supported; other models experimental)", "RTL-SDR (experimental, receive-only)"]
---

:::info[Status]

**Status:** Supported · **Applies to:** FlexRadio, Hermes-Lite 2, Networked Icom (IC-705 and IC-7300MK2 supported; other models experimental), RTL-SDR (experimental, receive-only)

:::

AetherModem is AetherSDR's built-in AX.25 packet modem. It decodes and transmits packet without an external TNC or a sound-card modem such as Dire Wolf, and on top of it sit an **APRS client**, a **WIDE1-1 fill-in digipeater**, a **KISS-over-TCP TNC** for other packet programs, an **AGWPE server** for Winlink programs such as Pat, a connected-mode **terminal** for calling a BBS, and a **personal mailbox** that other stations can connect to.

AetherModem works on FlexRadio, on the [Hermes-Lite 2](./hermes-lite-2.md) and on [Networked Icom](./networked-icom.md) radios. On a FlexRadio it transmits through DAX TX: the modem keys PTT itself and restores your previous DAX state afterwards.

## Setup

Open it from **Tools → AetherModem...**

### Window layout

The available tabs are **APRS**, **Digipeater**, **KISS TNC**, **Terminal**, **Mailbox**, **D-STAR**, **HF Data** and **HF Gateway** (the D-STAR tab is covered on [D-STAR (ThumbDV)](./d-star-thumbdv.md) and is hidden on radios without waveform support). **HF Data** appears in builds with the Data2G decoder. A slim status bar along the bottom shows the modem state, the receive gain and a packet-activity strip.

The window has no title bar. Drag any empty part of it to move it, and drag an edge or corner to resize it. Close it with the round **✕** in the top-right corner, **Esc** or **Ctrl+W** (**⌘W** on macOS). It's a window of its own, with its own taskbar entry, so you can minimize it from the taskbar or park it on another monitor. **View → Frameless Window** does not apply to it. Closing only hides it: the KISS TNC, the mailbox and the APRS modem keep running, and reopening brings back the same window.

All AetherModem transmissions share one queue and key the radio one at a time, so the APRS client, digipeater, KISS clients, terminal and mailbox never talk over each other.

<img src="/img/screens/aethermodem-aprs.png" width="1114" alt="AetherModem window with tabs APRS (selected), Digipeater, KISS TNC, Terminal, Mailbox, D-STAR and HF Data. Rows of settings cover the baud rate (300 or 1200), Enable Modem and Autostart at launch, then My Callsign (placeholder N0CALL-9), Symbol Home, Path WIDE1-1,WIDE2-1 and a Beacon every 30 min, the Position line (blacked out) with manual grid, latitude and longitude fields, a message composer with Send APRS Msg, and an empty table of heard stations with columns Time, Station, Symbol, Age, Pkts, Grid, Dist, CRS/SPD and Status / Comment. The status bar reads Modem Standby and No audio yet." />

*AetherModem on the APRS tab. The station's GPS position is blacked out.*

### Modem and profiles

The modem controls are on the **APRS** tab:

| Control | What it does |
|---|---|
| **BAUD RATE** | **300 baud** (HF, 1600/1800 Hz tones) or **1200 baud** (VHF Bell 202, 1200/2200 Hz tones) |
| **Enable Modem** | Starts decoding on the attached slice |
| **Autostart at launch** | Starts the modem when AetherSDR starts |

The 1200-baud receiver uses a Direwolf-derived AFSK demodulator. The 300-baud HF receiver is AetherModem's own multi-lane decoder.

The modem chooses a starting packet length, retry timer and preamble for the baud rate. HF starts at 64 bytes and VHF at 128. Repeated retries can shorten subsequent packets. Shorter packets can help with isolated errors, but take more key-ups to carry the same message. The modem grows them again after clean acknowledgments. Raise **TXD flags** if a transverter clips the start of a burst.

Before sending, the modem listens for other packet stations. On a clear channel it waits a short random time, so two stations are less likely to key together. On a busy channel it waits for a gap. If it finds no gap within 60 seconds it drops the packet and says so in the log. Terminal and Mailbox sessions then retry it. At 300 baud a reply can wait a second or more after the other station stops, because the modem needs that long to be sure the channel is clear.

**Tips for receive level:** avoid clipping (peaks around −10 dBFS are fine) and don't chase every missed decode with AF gain once the tones are clearly visible.

### RTL-SDR receive-only packets

On [RTL-SDR](./rtl-sdr.md), the modem decodes the selected slice's audio. For VHF APRS, choose **FM** or **FM-N**, select **1200 baud** and enable **Enable Modem**. The status reports **RX: selected slice**. Speaker mute and volume do not affect this source, but receiver squelch does. Slice selection changes the modem's receive source; there is no fixed-source selector.

Parking, removing or reconfiguring that receiver clears stale decoder input. Decoded packets can populate the APRS table and reach receive consumers such as KISS and MQTT. RTL remains receive-only: beacons, acknowledgements, digipeating and packet transmit are unavailable. APRS-IS gateway operation is not provided.

## Using AetherModem

### APRS

The APRS tab is a lightweight APRS client.

- **MY CALLSIGN** (for example `N0CALL-9`), **SYMBOL** and **PATH**.
- **BEACON:** **Every** *n* **min**, a status text, and **Beacon Now**.
- **POSITION:** taken from the radio's GPS when it has a fix (for example a FlexRadio with the GPSDO option). Without GPS, type a Maidenhead locator in **GRID** (for example `JN48Qm`, which fills the latitude and longitude) or enter **MANUAL LAT** / **LON**.
- **Station table:** TIME, STATION, SYMBOL, AGE, PKTS, GRID, DIST, CRS/SPD and STATUS / COMMENT, with symbol icons and decoded weather reports.

#### Messaging

Type the recipient in **To**, the text beside it, and press **Send APRS Msg**. Messages ask for an acknowledgement and are retried until acknowledged; incoming messages are acknowledged automatically, and digipeated duplicates are dropped. The **✉** button opens the message view.

The **▾** button beside the To field addresses common APRS services and fills in the right syntax (hover an entry for its hint):

| Entry | Service |
|---|---|
| **SMS** | Text a phone through the SMS gateway: `@<number> <message>` |
| **EMAIL-2** | Send an email: `<address> <message>` |
| **WLNK-1** | Winlink APRSLink: `?` for help, or a one-line email/SMS |
| **WXBOT** | Weather forecast or METAR for a city, airport code or grid |
| **ISS / ARISS** | Path hint only: set the TX path to `ARISS` for the ISS digipeater |

Internet gateways (APRS-IS) are not part of AetherModem.

### Digipeater

A **WIDE1-1 fill-in digipeater**, for filling gaps in local APRS coverage.

- **Enable WIDE1-1 fill-in** arms it. It answers the first unused hop when that hop is `WIDE1-1`, and optionally your own call (**MYCALL**) or the legacy **RELAY** alias. It inserts your callsign with the "has been repeated" bit set.
- It needs the **1200 baud** profile and a valid callsign, and it must be **armed again each session**: your configuration is saved, but arming is never restored at startup.
- Switching to 300 baud, disabling the modem, changing the slice, disconnecting or closing AetherSDR disarms it.
- It does not decrement `WIDE2-n` hops; it is a fill-in digipeater, not a wide-area one.
- The tab has its own **CALL**, **ALIAS**, **BEACON** (with **Now**), **SYMBOL**, **PATH** and **TEXT** fields, **MESSAGES**, **DIGIPEATS** and **SKIPPED** traffic graphs, and a **RAW MESSAGES** list in TNC-2 format.

### KISS TNC

Turns AetherModem into a KISS-over-TCP TNC so other packet and APRS programs can use it, for example Xastir, YAAC, APRSdroid, UISS, or anything that talks to Dire Wolf's KISS port.

- **KISS TNC SERVER:** **Enable TNC**, **Start TNC on Startup** and **TCP PORT** (default **8001**, listening on all network interfaces). All three are saved.
- With **Start TNC on Startup**, the TNC runs in the background from launch and keeps running when the window is closed.
- Several programs can connect at once. All receive the frames the modem accepts, including repaired frames. Outbound packets share the APRS tab’s baud rate and the modem queue. A later packet for the same stations can replace a queued receive-ready acknowledgment, including one sent by a KISS program.
- **Each program has its own timing.** Preamble, transmit tail, slot time, persistence and full duplex set by a KISS program apply only to the packets it sends. Full duplex skips the channel check, so that program can transmit over other stations.
- Enabling the TNC turns the modem on, but a slice must be attached for traffic to flow.
- **TNC STATUS** shows the port, the number of clients and RX/TX frame counts.

### AGWPE server

Lets [Pat](https://getpat.io), the open-source Winlink client, and other programs that speak the AGWPE host interface use AetherModem for connected-mode AX.25. AetherModem runs the link itself, with timers sized for the modem's baud rate, so no bridge program is needed. The settings are in the **AGWPE SERVER (PAT / WINLINK)** section of the **KISS TNC** tab.

- **Enable AGWPE server** listens on **TCP PORT (LOCALHOST)** (default **8000**), on this computer only. It is saved and comes back at the next launch.
- **Allow transmit** is off until you check it, then stays on, across restarts, until you uncheck it. While it is off, AetherModem refuses the program's connects with a reason the program shows, drops its beacon frames, and does not answer stations calling you. Unchecking it during a session drops the link without transmitting.
- **Set baud, mode and simplex from the band on connect** (on by default) sets the modem and the attached slice when the program dials, before the first frame goes out. It never changes the frequency:

  | Slice frequency | Baud | Slice mode | Repeater offset |
  |---|---|---|---|
  | 29 MHz and up | 1200 | DFM (FM-D on Icom) | Simplex |
  | Below 29 MHz | 300 | DIGU | Unchanged |

  If the radio has no DFM or DIGU mode, it uses FM or USB. The Hermes Lite 2 and ANAN radios have no DFM, so at 29 MHz and up they get FM.
- AetherModem transmits for the program only when the slice attached to the modem is the radio's **TX slice**. Otherwise a connect is refused with the slice and its frequency in the reason, and if the TX slice moves away during a session, the link is dropped without transmitting.
- Once a session's first frame has gone out, the channel must stay as it is. Retuning the slice, changing its mode or its XIT, attaching another slice, making another slice the TX slice or changing the baud rate drops the link without transmitting, and the program shows why. The setup AetherModem does itself before the first frame doesn't count. Frames the program has already queued, beacons included, are discarded rather than sent on the new channel.
- Switching the modem off (**Enable Modem**) drops the program's session without transmitting and discards its queued frames.
- The **Terminal** and the **Mailbox** share the modem and the slice. While either has a session, the program's connects are refused with *busy* and the reason, and a station calling the program is left to them.
- Only one part of AetherModem answers each callsign. If the program registers the Mailbox's callsign or alias, or the Terminal's while **CONOK** is on, stations calling that callsign reach the Mailbox or the Terminal, not the program. The status line says so. The program can still dial out with that callsign.
- If the program closes or crashes during a session, AetherModem drops the link without transmitting; the other station times out by itself.
- The status line shows the connected program and session, and the slice and frequency it will transmit on.
- One program and one AX.25 session at a time. A second program is refused.
- When a station calls you (Pat's listen mode), AetherModem answers on the attached slice as it is set; it does not change the baud rate or mode.
- After you stop the transmitter (or the radio session resets), a station calling you is not answered until the program dials out or reconnects to the port, which gives it transmit authority again. The AGWPE status line says so.

#### Using Pat

Start AetherSDR before Pat: Pat connects to its rig only when it starts.

1. In the **CAT** applet, enable a **Rigctld** port, usually **4532**, on the slice you use for packet. See [CAT Control](./cat-control.md).
2. On the **KISS TNC** tab, check **Enable AGWPE server** and **Allow transmit**.
3. In Pat's web interface (`pat http`), open **Configure**:
   - Under **Rig Control → Hamlib rigs**, add a rig named `AetherSDR`, **Connection Type** TCP, **Address/Port** `localhost:4532`.
   - Under **Transports → AX.25**, set **Engine** to **AGWPE**, **Rig** to `AetherSDR`, **AGWPE Address** to `localhost:8000` and **Radio Port** to `0`.
   - Save, and restart Pat when it asks.
4. Click **Connect...**, then **Show RMS list**, filter on **Packet** and pick a gateway. Pat fills in the target and frequency and tunes the radio. Leave **Transport** on **AX.25**: with the engine set to AGWPE it already goes through AetherModem. Choosing **AX.25+agwpe** instead clears the frequency, which then has to be typed in kHz (144.990 MHz is `144990`).
5. Save the connection with the **+** button next to the alias list, so next time it is one click.

### Terminal

Use the 80-column **Terminal** to connect to a packet BBS or another station's mailbox. Click inside the terminal and type at the `cmd:` prompt. Press **Enter** to submit a line. Use **Tab** for completion, the up and down arrows for command history, and `HELP` for the command list.

- Set your callsign with `MYCALL <call>`, then use `CONNECT <call>` to call a station. In Converse mode, **Enter** sends the line to the peer. Press **Ctrl+C** to return to the command prompt without disconnecting. Use `CONV` to resume or `BYE` to disconnect.
- Pasting stages text for review. Command mode turns line breaks into spaces. Converse mode keeps separate lines and asks for confirmation with an airtime estimate before a large send. Leaving Converse discards unsent text.
- Incoming connections are off by default. `CONOK ON` allows the terminal to answer and transmit automatically when called. Use a callsign distinct from the enabled Mailbox callsign and alias. Check for **LISTENING (CONOK)** and use `CONOK OFF` to stop listening. Disconnecting or switching radios disarms listening.
- Use `CHARSET CP437` for BBS graphics, `CHARSET LATIN1` for Latin-1 or `CHARSET UTF8` for UTF-8. `ANSI OFF` disables ANSI rendering.
- `MONITOR ON` shows decoded frames at the prompt. `LOG ON` records the session. `MHEARD` lists heard stations and `STATUS` shows link counters.
- `DISP` shows the link settings. Use `FRACK`, `RETRY`, `PACLEN`, `TXDELAY` and `TXTAIL` to adjust them. `FRACK`, `PACLEN` and `TXDELAY` accept `AUTO` for baud-dependent values. `RETRY` is 10 in new profiles.
- Each session's measured round-trip time is logged (the **AX.25 Link** log category), which tells a mis-sized timeout from a poor channel.
- Asking to disconnect a second time ends a disconnect that is still retrying. Turning the modem off stops transmitting and drops the session.

### Mailbox

A personal mailbox (PMS) in the style of the Kantronics KPC-3. One station at a time can connect to it over 1200-baud connected mode, read and leave messages, see who has been heard, and disconnect.

- **Enable Mailbox (PMS)**, the **LISTEN CALLSIGN** (full `CALL-SSID`, for example `N0CALL-10`), and an optional **VANITY ALIAS** of up to 6 characters (for example `AETBBS`) that it also answers on.
- **WELCOME / PTEXT** greeting, and an optional **Send hourly beacon** with its own **BEACON TEXT**.
- **MAILBOX STATUS**, **STATISTICS** and **LAST CALLERS**.

**Commands for callers** (first letter or the full word): `H` help, `B` bye, `I` info, `J` heard list, `L` list, `LM` list mine, `R n` read, `K n` kill, `S` / `SP call` send, `SB cat` send bulletin, `U` users. End a message with `/EX` or Ctrl-Z on its own line. Address a public message to `ALL`.

Messages, callers and the heard list are kept in `~/.config/AetherSDR/pms/` (`messages.json`, `callers.json`, `heard.json`).

### HF Data

A receive-only monitor for [Data2G](https://github.com/arodland/Data2G), an open HF data modem. It lists every Data2G burst heard on the modem's receive audio: connects, chat and file transfers between other stations, broadcast frames and station IDs. Nothing on this tab transmits.

Data2G is beta software and its on-air protocol can still change. The tab shows the Data2G version this build of AetherSDR understands; a station running a different protocol version may not decode.

- Tune a slice in **DIGU** or **USB** so the whole Data2G signal sits in the passband. A full-speed signal needs about 2.4 kHz, so use the widest filter you have (3 kHz or more).
- Turn on **Enable Modem** on the APRS tab, then **Monitor** on this tab. **Monitor** is dimmed while the modem is off, because the monitor listens to the modem's receive audio. It is off again each time AetherSDR starts.
- The status next to **Monitor** reads **Monitoring** while audio is arriving and **Waiting for audio** when the modem has no receive audio, for example with no radio connected.
- Each burst appears as a block of text: the time in UTC, the kind of burst, the stations when they are known, and any data it carried. Data2G is not encrypted, so the monitor shows traffic whoever it is addressed to. A session the monitor joined partway through can show bytes it never heard as `<??>`.
- **Clear** empties the list.
- The strip at the bottom counts **BURSTS HEARD**, **AUDIO DROPPED** (the decoder fell behind and skipped audio) and **DECODE FAULTS** (a burst the decoder rejected).

:::caution
The monitor itself never transmits, but **Enable Modem** is shared with the rest of AetherModem. A beacon, digipeater, KISS client, terminal session or mailbox you have switched on can still transmit packet on the slice you are monitoring. Turn those off before you park the modem on a Data2G frequency.
:::

### HF Gateway

The **HF Gateway** tab connects to external modems you run in a receive-only setup and shows their state. It requires the modem to acknowledge that automatic answering is off before showing it as connected.

It works with any modem that has a VARA-style host interface: a command port plus a data port, usually 8300 and 8301. Examples are [Mercury](https://github.com/Rhizomatica/mercury), [Data2G](https://github.com/arodland/Data2G)'s `data2g-host`, or another VARA-compatible modem you have installed. AetherSDR doesn't include or start any of them: run the modem yourself, with its receive audio set to the slice's DAX channel.

- **Add a modem.** Pick its kind, give it a name if you like, enter the host it runs on (normally `127.0.0.1`, this computer) and its command port, then **Add**. The data port is taken to be the next one up. The list is saved; it holds up to four modems.
- **Connect.** Verify the modem is idle and configured for receive only. Select **Connect**, review **Confirm receive-only setup**, then select **Connect (receive only)**. Some modems accept one host program per port, so programs such as Winlink, Pat or BPQ may be unable to use the modem until you select **Disconnect**.
- Each modem's row shows whether it's connected, the version it reports, whether its channel-busy detector says the channel is busy, and the last signal-to-noise figure. A modem on another computer is marked **Remote host**.
- **Monitor** (Mercury only) turns on Mercury's passive monitor. It lists every connect request and CQ it hears in **HEARD**, without taking part in any session. It never transmits, but it uses several times Mercury's usual CPU, so it starts off.
- **EVENTS** logs connections and anything worth noticing. If a modem reports that it's transmitting, the event log says so. The gateway didn't key the radio: check that modem's own PTT setting.

:::caution
Use an idle modem dedicated to receive only. Before connecting, disable its CAT, VOX and serial PTT, and route its transmit audio away from the radio. Opening or closing a host connection can end a session already running in the modem and cause the modem to send a final frame through its own transmit path.
:::

### MQTT

Decoded frames are published on `aethersdr/ax25/rx`, and AetherModem transmits frames received on `aethersdr/ax25/tx`. See [MQTT Station Automation](./mqtt-station-automation.md).

## Known issues

- After a CAT or TCI program such as Pat tunes from a transverter band back to HF, the slice's TX antenna can stay on **XVTR** ([#3543](https://github.com/aethersdr/AetherSDR/issues/3543)).
- **300 baud (HF) has been tested only into a dummy load.** HF packet gateways are scarce, and none answered during testing. An independent receiver confirmed that AetherModem's first frame to a gateway is correct at 300 baud, but a full HF session has not been run. Full sessions, including sending and receiving mail, have been tested at 1200 baud on 2 m.

## Troubleshooting

The **AetherModem** log category covers decoding, transmit and the KISS server; **AX.25 Link** covers connected-mode sessions and the AGWPE server. See [Support and Logging](./support-and-logging.md).

### Nothing decodes

The modem is off, listening to the wrong slice, set to the wrong baud rate, or the receive level is clipping.

1. On the **APRS** tab, check **Enable Modem** is on.
2. Check the right slice is attached.
3. Match the **BAUD RATE** to the channel: **300 baud** on HF, **1200 baud** on VHF.
4. Lower the receive level until it no longer clips; peaks around −10 dBFS are fine.

### A KISS client connects but nothing transmits

The modem has no slice attached, or the radio can't transmit.

1. Attach a slice to the modem. Enabling the TNC turns the modem on, but traffic only flows with a slice attached.
2. Check that the radio is able to transmit.

### Pat shows "transmit not allowed"

AetherModem refused the connect. The reason after it says why.

1. *"Allow transmit" is off in AetherSDR*: on the **KISS TNC** tab, check **Allow transmit**.
2. *slice ... is not the TX slice*: make the slice attached to the modem the TX slice, or attach the modem to the TX slice.

### Pat shows "busy"

AetherModem refused the connect because another session is using the modem. The reason after it says which.

1. *busy with ...*: the program already has a session; wait for it to end.
2. *busy: the Terminal has a session*, *the Terminal is connecting* or *the Terminal is disconnecting*: disconnect the Terminal (**BYE**) first, and wait until its disconnect completes.
3. *busy: the Mailbox has a session with ...*: wait for the caller to finish, or turn the Mailbox off.

### Pat's session drops with "retuned" or "changed mode"

The slice attached to the modem was retuned, or its mode or the baud rate changed, during the session. AetherModem dropped the link without transmitting on the new setting. Set the slice back and connect again.

### Pat can't open the AGWPE TNC: connection refused

AetherSDR isn't running, or the AGWPE server is off.

1. Start AetherSDR, then on the **KISS TNC** tab check **Enable AGWPE server**.
2. Check that Pat's **AGWPE Address** uses the same port as **TCP PORT (LOCALHOST)**.

### Pat shows a QSY failure and doesn't tune the radio

Pat can't reach AetherSDR's rigctl port, or Pat started before AetherSDR.

1. In the **CAT** applet, check that the **Rigctld** port Pat uses (usually **4532**) is enabled.
2. Restart Pat. It connects to its rig only when it starts.

### The digipeater is off after a restart

Arming the digipeater is never restored at startup; only its configuration is saved. Switching to 300 baud, disabling the modem, changing the slice or disconnecting also disarms it.

1. Make sure the modem is on the **1200 baud** profile and has a valid callsign.
2. On the **Digipeater** tab, tick **Enable WIDE1-1 fill-in** again.

### The start of each 1200-baud burst is clipped

A transverter's T/R switching is cutting into the preamble, which is shorter at 1200 baud than on HF.

1. On the **Terminal** tab, enter `TXDELAY <flags>` at the command prompt. Choose a preamble length in HDLC flags higher than `AUTO` gives.

## See also

- [CAT Control](./cat-control.md)
- [DAX Virtual Audio](./dax-virtual-audio.md)
- [D-STAR (ThumbDV)](./d-star-thumbdv.md)
- [MQTT Station Automation](./mqtt-station-automation.md)
- [Hermes-Lite 2](./hermes-lite-2.md)
- [Support and Logging](./support-and-logging.md)
- [docs/MODEM.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/MODEM.md) and [docs/HFMODEM.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/HFMODEM.md) (developer notes)
