---
title: "Support and Logging"
slug: "/support-and-logging"
description: "When something isn't working, AetherSDR has several built-in tools for capturing what happened and turning it into a useful report."
---

When something isn't working, AetherSDR has several built-in tools for capturing what happened and turning it into a useful report:

- **Help → Support & Diagnostics...**: log categories and a live log viewer
- **Help → File an Issue...**: helps you write a bug report, then builds a support bundle and opens a pre-filled GitHub issue
- **Help → Submit your Idea... 💡**: an AI-assisted reporter for feature requests and conceptual bugs
- **Help → Slice Troubleshooting...**: a guided check for slice problems
- **Tools → Runtime Monitor...**, **Tools → Network Diagnostics...** and **Tools → Radio Health...**: see [Runtime Monitor](./runtime-monitor.md)

The JSON view in **Help → Slice Troubleshooting...** includes read-only FlexRadio metadata when the
radio reports it: `radio.iaru_region` (1–3) and each slice's `chain_mode`.
Unknown, unsupported or invalid observations appear as `null`. The processing
chain is separate from the selected mode; a waveform slice can have mode `FDVU`
and chain `DIGU`. The reported IARU region does not select your client band plan
or grant transmit permission. Select your display plan under **View → Band Plan**.

In diagnostic JSON, `network.packet_drop_count` counts individual missing audio, FFT, waterfall and meter packets after the reorder wait, plus DAX sequence breaks. It matches **Session missing packets / DAX breaks** in **Tools → Network Diagnostics...**. A burst of three absent audio packets adds three to this count; the network-quality score still treats the burst as one gap.

For TX audio, the JSON uses the explicit
`voice_input_normalizing_to_48k`, `voice_egress_resampling_to_24k` and
`rade_resampling_to_24k` fields instead of the ambiguous generic
`resampling_active` key. RX, sidetone and Quindar endpoints retain
`resampling_active`. While TX is not streaming, the three TX fields are `null`.

Before you file a report, drop your log or support bundle on the [Log Analyzer](/log-analyzer). It checks for known problems and links the fix for each one it finds. It runs in your browser; the file is never uploaded. **Help → Log Analyzer** and the **Log Analyzer** button in **Help → Support & Diagnostics...** open it.

The Help menu starts with **AetherSDR Documentation** (this site), **Printable Manual (PDF)** and **Log Analyzer**, which open in your browser. It also has **Getting Started...**, **AetherSDR Help...**, **What's New...**, three how-to guides (**Understanding Noise Cancellation...**, **Configuring AetherSDR Controls...**, **Configuring Data Modes...**), **AetherSDR Website**, **Donate to AetherSDR**, **Contributing to AetherSDR...**, **Check for Updates...**, **Check for Updates Automatically** and **About AetherSDR**. On Windows and Linux the menus are behind the **☰** button at the left of the title bar; on macOS they are in the system menu bar.

## Using Support & Diagnostics

**Help → Support & Diagnostics...** has two parts, followed by two buttons that open these docs in your browser: **Troubleshooting Guide** opens [Troubleshooting](./troubleshooting.md) and **Log Analyzer** opens the [Log Analyzer](/log-analyzer).

Choosing **Support & Diagnostics...** while it is open brings the window to the front. Close it with the round **✕** in its top-right corner, **Esc**, or **⌘W** (**Ctrl+W** on Windows and Linux). The log path can be selected and copied into a report.

<img src="/img/screens/support-diagnostics-dialog.png" width="680" alt="Support &amp; Diagnostics window. Diagnostic Logging lists modules in three columns with checkboxes, Discovery, Connection / Commands, Protocol / Status, Audio Summary, KiwiSDR and System Info ticked. Below are the log file path (blacked out) and size, a log tail, Refresh, Clear Log and Open Log Folder buttons, and four numbered steps for reporting an issue." />

*Support & Diagnostics: per-module diagnostic logging and the log file. The log path is blacked out.*

### Diagnostic Logging

A grid of checkboxes, one per log category. The three columns stay fully visible at the window’s minimum width; scroll vertically to reach the remaining categories. Hover a box for what it covers. Turn on the categories relevant to your problem, then reproduce it. The dialog advises restarting AetherSDR after changing categories so the new settings are in effect from startup.

**Enable All** / **Disable All** toggle every category at once. The categories, and which are on by default, are listed under [Log categories](#log-categories).

For refused audio-output or **Show TX in Waterfall** edits, the Protocol / Status log names the requested setting and value, such as `Backend refused operation line output gain 30`. This records a request that was not dispatched; it does not confirm a radio state change.

### Log viewer

Below the grid, the dialog shows the path of the current log file, its size, and the last part of the log. **Refresh** re-reads it, **Clear Log** empties it (handy just before reproducing a bug), and **Open Log Folder** opens the log directory in your file manager.

Each log line starts with the time, severity, and category. Line breaks inside a message appear as spaces in the file. Audio summaries use one timestamped entry per detail line.

## Filing a bug report

**Help → File an Issue...**:

1. Click **Claude**, **ChatGPT**, **Gemini**, **Grok** or **Perplexity**. That copies a prompt to your clipboard, pre-filled with your AetherSDR version, Qt version, OS and radio, and opens the AI in your browser. The window stays open. Nothing is copied until you click.
2. Paste the prompt into the AI and describe what went wrong. It writes a structured bug report.
3. Copy the report, come back to AetherSDR and paste it into the report field. You can also write the description yourself, or leave the field empty and fill in the GitHub form.
4. Click **Submit Bug Report**. It saves a support bundle, `support-bundle-<date>-<time>.zip`, in the `logs/support/` folder and opens that folder. It also opens a GitHub issue pre-filled with your report, your system and radio details and a redacted tail of the recent log. A `### Title:` line at the top of the report becomes the issue title. Clicking it again in the same window reuses the bundle. Its contents are listed under [Support bundle contents](#support-bundle-contents).
5. Drag the support bundle onto the large text box on the GitHub page, or click **Paste, drop, or click to add files** below it.

If the report is too long for the link, the log tail is left out first; the support bundle has the full log. If it is still too long, AetherSDR copies the report to your clipboard and tells you to paste it into the GitHub form, including when your browser could not be opened.

The report you paste is redacted the same way as the log (see [What is redacted](#what-is-redacted)) before it goes into the link. That includes the address part of every link in it: `https://github.com/...` arrives as `https://***REDACTED***/...`, so fix any links you need on the GitHub page. A four-part version number written right after *firmware* or *version* (`firmware 3.10.15.0`) is kept.

Closing the window while the report field holds text asks first, because the text would be lost. **Cancel** is the default.

When connected to a Hermes-Lite 2, the pre-filled form also includes a **Hermes-Lite 2** section: gateware, the configured board variant, IQ sample rate, receiver count, TX modulator, open-slice modes, packet-loss and DSP counters, and the TX pacing fault state. Values the backend has not reported are omitted. The board variant is your configured hardware choice; it is not detected from the radio. These extra details appear in the issue form; the support-email bundle uses its existing fields.

### Reporting a crash

For a crash, also attach the crash report your operating system kept: `coredumpctl info` on Linux, the `.ips` file on macOS, or a minidump on Windows. Every release has matching debug-symbol archives, so this is enough for a developer to see exactly where it crashed. Step-by-step instructions are in [Troubleshooting](./troubleshooting.md) and [docs/debugging-crashes.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/debugging-crashes.md).

## Submitting an idea

**Help → Submit your Idea... 💡** opens the **AI-Assisted Issue Reporter**. It is for **feature requests and conceptual bug reports** rather than runtime diagnostics. No support bundle is built.

1. If a newer release exists, AetherSDR first says so and suggests updating, since your issue may already be fixed.
2. The **AI-Assisted Issue Reporter** offers Claude, ChatGPT, Gemini, Grok and Perplexity. Click one: a structured prompt is copied and that AI opens in your browser.
3. Paste the prompt and replace the bracketed section with your idea or bug. The prompt tells the AI to check the open issue list for duplicates first, then write a complete issue in the project's format.
4. Click **Submit Your Idea** (feature request) or **Report a Bug** to open the matching GitHub issue template, and paste the AI's output.

## Finding your version and build details

**Help → About AetherSDR** shows the version and commit, and a build-details card (Qt version, build date and the active renderer) whose text you can select and copy into a bug report. **Contributor Logbook ↗** opens [contributors.aethersdr.com](https://contributors.aethersdr.com/#all-time). Esc or Ctrl/Cmd+W closes it.

## Before you share a log

- Logs, the GitHub log tail and the support bundle are redacted as described under [What is redacted](#what-is-redacted), but **skim before you post publicly**.
- `radio-info.json` carries your callsign in clear and the radio's serial and IP only in redacted form.
- `audio-devices.json` and the audio summary in the log carry your audio device names in clear.
- Passwords and tokens (SmartLink, MQTT, automation token, Copy Assist API key and others) are kept in the OS keychain, never in the settings, so they cannot appear in `settings.txt`.
- On Linux, never attach a core file. Attach the `coredumpctl info` text instead.

## Reference

### When to use which

| Situation | Use |
|---|---|
| Crash or wrong behavior while operating | Enable the relevant categories → reproduce → **Help → File an Issue...** |
| Audio glitch, spectrum freeze, DAX problem | **Support & Diagnostics...** with *Audio*, *VITA-49* or *DAX*; **Tools → Network Diagnostics...** |
| App feels slow or freezes | **Tools → Runtime Monitor...**; *Performance* and *Render* categories |
| Connection or discovery problem | *Discovery* + *Connection / Commands* |
| SmartLink problem | *SmartLink* + *Audio* + *VITA-49* |
| WSJT-X / TCI / CAT keying the wrong slice | *TCI / CAT / rigctld* |
| Feature request or design idea | **Help → Submit your Idea... 💡** |

### Log categories

| Label | Category | Covers |
|---|---|---|
| **Discovery** | `aether.discovery` | UDP radio discovery broadcasts, including Hermes-Lite 2 interfaces that cannot be used and sweeps no HL2 answered |
| **Connection / Commands** | `aether.connection` | Raw TCP command channel: commands sent, responses, socket state |
| **Protocol / Status** | `aether.protocol` | Parsed SmartSDR protocol handling and status updates |
| **Audio** | `aether.audio` | RX/TX audio, device negotiation, volume |
| **Audio Summary** | `aether.audio.summary` | Audio routing and device summaries for support logs |
| **VITA-49** | `aether.vita49` | UDP packet routing: FFT, waterfall, meters, DAX. Missing audio, FFT, waterfall and meter packets are logged as `VITA-49 sequence errors` after the short reorder wait; DAX logs arrival-order breaks. Each stream logs at most once every 10 seconds. |
| **DSP** | `aether.dsp` | Client noise reduction and CW decoder processing |
| **RADE** | `aether.rade` | FreeDV RADE digital voice: registration, sync and SNR |
| **RADE V2 codec** | `aether.radev2.codec` | RAD2 codec start-up and the end of each over |
| **RADE V2 text** | `aether.radev2.text` | Every RAD2 callsign text sent and received, repeats included |
| **Flex waveform** | `aether.flex.waveform` | Registering RAD2 with the radio |
| **Flex waveform RX** | `aether.flex.waveform.rx` | RAD2 receive stream, including missing packets |
| **Flex waveform TX** | `aether.flex.waveform.tx` | RAD2 transmit: keying, the end of each over and unkeying |
| **SmartLink** | `aether.smartlink` | SmartLink sign-in, TLS tunnel, WAN streaming |
| **TCI / CAT / rigctld** | `aether.cat` | TCI server (slice and DAX arming, TX audio summary), rigctld TCP servers, PTY virtual serial ports |
| **DAX** | `aether.dax` | Virtual audio bridge (PipeWire / CoreAudio) |
| **Meters** | `aether.meters` | Meter definitions and value conversion |
| **Transmit** | `aether.transmit` | TX state, ATU, profiles, power control |
| **Firmware** | `aether.firmware` | Firmware download, staging, upload |
| **Tuner/AGM** | `aether.tuner` | TGXL tuner, Antenna Genius state |
| **Peripheral Authorization** | `aether.peripheral.auth` | Peripheral access-code storage (code values are never logged) |
| **GUI** | `aether.gui` | Windows, applets, dialogs |
| **DX Cluster** | `aether.dxcluster` | Cluster telnet connection and spot parsing |
| **MQTT** | `aether.mqtt` | MQTT client connection and messages |
| **RBN** | `aether.rbn` | Reverse Beacon Network connection and spots |
| **Ext Devices** | `aether.devices` | Serial ports, FlexControl, MIDI, HID encoders |
| **Performance** | `aether.perf` | Render timing and CPU profiling |
| **Render** | `aether.render` | GPU/QRhi path selection and fallback, paint stalls |
| **Propagation** | `aether.propforecast` | Solar and propagation forecast updates |
| **CW / netCW** | `aether.cw` | CW keying, MIDI paddle, iambic and netCW timing |
| **S History** | `aether.shistory` | Signal History voice detection |
| **AetherModem** / **AX.25 Link** | `aether.ax25`, `aether.ax25.link` | Packet modem, and connected-mode link timing and retransmits |
| **Waveform** | `aether.waveform` | Waveform install upload and the local waveform helper (D-STAR) |
| **KiwiSDR** / **KiwiSDR Audio/DSP** | `aether.kiwisdr`, `aether.kiwisdr.audio` | KiwiSDR receivers; the audio category is high-rate |
| **Automation Bridge** | `aether.automation` | The agent automation bridge |
| **External Services** | `aether.network` | Failed requests to external services (update check, QRZ, maps, propagation, radar, KiwiSDR list), once per service, host, error and HTTP status, with any TLS errors. Addresses are logged as `scheme://host` only. |
| **QRZ Lookup** | `aether.qrz` | QRZ.com lookups and cache |
| **FT8/FT4** | `aether.ft8ft4` | The FT8/FT4 tool: decoder start/stop and errors always; every decode and stage timing when ticked |
| **AetherClock** | `aether.clock` | WWV/WWVB time-signal decoder |
| **Hermes-Lite 2** / **Hermes-Lite 2 TX** | `aether.hl2`, `aether.hl2.tx` | HL2 backend; the TX category is high-rate transmit telemetry |
| **ANAN Protocol 2** | `aether.anan.p2` | ANAN-G2 Protocol 2 session |
| **Icom Session / Streams / CI-V / Scope / Link / Credentials** | `aether.icom.*` | Networked Icom backend; **Icom CI-V** logs every frame and is high-rate |
| **BNR (NVIDIA AFX)** | `aether.nvafx` | BNR runtime download and install failures, and filter load errors |
| **System Info** | `aether.sysinfo` | Startup hardware inventory: OS, CPU and SIMD features, RAM, GPU |

**On by default:** Discovery, Connection / Commands, Protocol / Status, Audio Summary, KiwiSDR and System Info. Everything else is off until you turn it on. A category that is off still records its warnings and errors, so failures such as External Services and BNR download errors always reach the log. The [Log Categories](./generated/log-categories.md) reference lists every category with the description the app shows.

### Log files

| Platform | Log folder |
|---|---|
| **Linux** | `~/.config/AetherSDR/logs/` |
| **macOS** | `~/Library/Preferences/AetherSDR/logs/` |
| **Windows (installer or portable)** | `%LOCALAPPDATA%\AetherSDR\logs\` |
| **Windows (Microsoft Store)** | Usually `%LOCALAPPDATA%\Packages\<package-family>\LocalCache\Local\AetherSDR\logs\` |

For the Microsoft Store build, use the path shown in **Support & Diagnostics**
or **Open Log Folder** to find the current file. Windows can keep older files
from an installer or portable build in the original location. **File an
Issue** opens the folder that holds the support bundle it just saved.

- Every launch starts a new file named `aethersdr-<date>-<time>.log`. Attach the newest one. On Linux and macOS, `aethersdr.log` in the same folder is a link to it. Windows keeps only the timestamped files; **Help → Support & Diagnostics...** shows the current log.
- A log that grows past 100 MB is rotated to a new file.
- Old logs are pruned at startup after 7 days or once they total more than 500 MB; the two most recent are always kept.
- Logging is buffered and written in the background, so it does not slow the app down.

### What is redacted

Every line is scrubbed before it is written: IP addresses (all but the last part), MAC addresses, radio serial numbers (all but the last group), your home-directory path, email addresses, tokens and passwords, personal names, GPS coordinates and grid squares. Your **callsign**, radio model, firmware version, frequencies and modes are deliberately kept, because they are what makes a log useful. Skim a log before sharing it anyway.

### Driving categories from the command line

The categories are Qt logging categories, so `QT_LOGGING_RULES` can raise one before the GUI opens. For example, to log one line for every TCI transmit-routing decision (useful when TCI keys the wrong slice):

```bash
QT_LOGGING_RULES="aether.cat.info=true" ./AetherSDR-*.AppImage
```

For anything else, prefer the checkboxes in **Help → Support & Diagnostics...**.

### Support bundle contents

| File | Contents |
|---|---|
| `aethersdr.log` (plus up to two older logs) | Recent logs, re-scrubbed on the way out |
| `system-info.json` | AetherSDR version, Qt version, OS, kernel, CPU model with SIMD features, architecture, RAM, GPU, build date |
| `radio-info.json` | Radio model, firmware, protocol version and callsign, with serial and IP redacted |
| `audio-devices.json` | TX audio route (including the name of the selected audio input device) and DAX TX chain verdict from Slice Troubleshooting. Addresses, serials and credentials are redacted; device names are kept |
| `settings.txt` | The same sanitized dump as **Export Sanitized...**: every password and token removed, your home directory shown as `~` in folder and file paths, and radio serials kept only to their last group. It also includes any settings-store notice, scrubbed the same way. See [Settings and Backups](./settings-and-backups.md). |
| `enabled-categories.txt` | Which log categories were on |

## Troubleshooting

### The log has no detail about your problem

The relevant log category is off, so only its warnings and errors were recorded.

1. Open **Help → Support & Diagnostics...** and tick the categories for your problem. [When to use which](#when-to-use-which) suggests a set.
2. Restart AetherSDR so the categories are on from startup.
3. Click **Clear Log**, reproduce the problem, then use **Help → File an Issue...**.

### The GitHub bug report form has no log tail

The log tail was too long to fit in the link. The support bundle contains the full log: drag it from `logs/support/` onto the large text box on the GitHub page.

### You can't find the support bundle

The bundle is written to the `support/` folder inside the log folder listed under [Log files](#log-files).

1. Open **Help → Support & Diagnostics...** and click **Open Log Folder**.
2. Open the `support` folder and take the newest `support-bundle-<date>-<time>.zip`.

## See also

- [Troubleshooting](./troubleshooting.md): symptom index and crash-report instructions
- [Runtime Monitor](./runtime-monitor.md)
- [Settings and Backups](./settings-and-backups.md): **Settings → Reset Settings...** and **Settings → Settings Browser...**
- [Contributing Guide](./contributing-guide.md)
- [docs/debugging-crashes.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/debugging-crashes.md)
