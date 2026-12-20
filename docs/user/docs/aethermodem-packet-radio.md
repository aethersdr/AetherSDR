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

AetherModem is AetherSDR's built-in AX.25 packet modem. It decodes and transmits packet without an external TNC or a sound-card modem such as Dire Wolf, and on top of it sit an **APRS client**, a **WIDE1-1 fill-in digipeater**, a **KISS-over-TCP TNC** for other packet programs, a connected-mode **terminal** for calling a BBS, and a **personal mailbox** that other stations can connect to.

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

Before sending, the modem listens for other packet stations. On a clear channel it waits a short random time, so two stations are less likely to key together. On a busy channel it waits for a gap. If the channel stays busy for 60 seconds it drops the packet and says so in the log. Terminal and Mailbox sessions then retry it. At 300 baud a reply can wait a second or more after the other station stops, because the modem needs that long to be sure the channel is clear.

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

## Troubleshooting

The **AetherModem** log category covers decoding, transmit and the KISS server; **AX.25 Link** covers connected-mode sessions. See [Support and Logging](./support-and-logging.md).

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

### The digipeater is off after a restart

Arming the digipeater is never restored at startup; only its configuration is saved. Switching to 300 baud, disabling the modem, changing the slice or disconnecting also disarms it.

1. Make sure the modem is on the **1200 baud** profile and has a valid callsign.
2. On the **Digipeater** tab, tick **Enable WIDE1-1 fill-in** again.

### The start of each 1200-baud burst is clipped

A transverter's T/R switching is cutting into the preamble, which is shorter at 1200 baud than on HF.

1. On the **Terminal** tab, enter `TXDELAY <flags>` at the command prompt. Choose a preamble length in HDLC flags higher than `AUTO` gives.

## See also

- [DAX Virtual Audio](./dax-virtual-audio.md)
- [D-STAR (ThumbDV)](./d-star-thumbdv.md)
- [MQTT Station Automation](./mqtt-station-automation.md)
- [Hermes-Lite 2](./hermes-lite-2.md)
- [Support and Logging](./support-and-logging.md)
- [docs/MODEM.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/MODEM.md) and [docs/HFMODEM.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/HFMODEM.md) (developer notes)
