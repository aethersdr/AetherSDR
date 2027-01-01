---
title: "AetherMap"
slug: "/psk-reporter-map"
description: "AetherMap, the PSK Reporter map, shows who is hearing your signal, and who you are hearing, using live reports from PSK Reporter."
---

AetherMap, the PSK Reporter map, shows who is hearing your signal, and who you are hearing, using live reports from [PSK Reporter](https://pskreporter.info/). Reports are drawn on an OpenStreetMap world map or a 3D globe, colored by mode, with optional great-circle paths, a day/night terminator, NASA night lights and weather radar. The same window also has a one-shot **WSPR beacon**.

## Setup

Open the map from **Tools → AetherMap...** Type your callsign in **Call:** to see who is hearing you and who you are hearing.

The window has no title bar. Drag any empty part of it to move it, and drag an edge or corner to resize it. Close it with the round **✕** in the top-right corner, **Esc** or **Ctrl+W** (**⌘W** on macOS). It's a window of its own, with its own taskbar entry, so you can minimize it from the taskbar or park it on another monitor. **View → Frameless Window** does not apply to it. However you close it, the map stops fetching reports and weather radar, and a WSPR beacon that is armed or transmitting is canceled.

## Using the map

### Choosing reports

The **Reports** group at the top of the left sidebar chooses what is shown:

<img src="/img/screens/psk-reporter-sidebar.png" width="300" alt="AetherMap sidebar. WSPR beacon: TX call KK7GWY, Grid (blacked out), Band 20m, Reported 30 dBm, Offset 1500.0 Hz, Level -20 dBFS, a Transmit once button and an Idle status. Reports: Call KK7GWY, Band All, Mode All, Lookback 1 hour, All Callsigns unticked and Active monitors ticked. Band conditions: 80-40m Good, 30-20m Good, 17-15m Fair, 12-10m Poor. Map: Globe, Paths, Day/night (ticked), Dark map and a Map brightness slider at 100%, then City lights." />

*AetherMap's sidebar: WSPR beacon, report filters, band conditions and map options. The grid square is blacked out.*

If the [WSPR receiver](./wspr-receiver.md) is running on your radio and **SpotHub → WSPR** is reading it, the stations it hears appear here too.

| Control | What it does |
|---|---|
| **Call:** | A callsign whose sent and received reports you want to see (normally your own) |
| **All Callsigns** | Show every PSK Reporter report instead of one callsign |
| **Band:** | All, or one band |
| **Mode:** | All, FT8, FT4, WSPR, JS8, CW, PSK, RTTY, SSB or Other |
| **Lookback:** | 15 min, 30 min, 1 hour, 2 hours, 4 hours or 8 hours |
| **Active monitors** | Also show stations that are monitoring and reporting right now |
| **Keep my report history** | Save who reported your signal for the [path forecast](#path-forecast), even while the map is closed |
| **Delete history…** | Delete that saved history from this computer, after asking |
| **Globe** | Switch between the flat map and an interactive 3D globe |
| **Paths** | Draw great-circle paths between the stations in each report |
| **Day/night** | Shade the part of the world that is in darkness |

Reports arrive from PSK Reporter's live feed, backed up by periodic polling, and are cached so the map is not empty when you reopen it. Markers are colored by mode; the legend is in the status bar at the bottom. Hover or click a marker for a card with the station's details.

When a band-conditions forecast is available, a **Band conditions** group appears below Reports.

### Path forecast

**Path forecast** colors the map by the chance that your signal is reported from each place, for one band and one UTC hour. It is off by default, draws on the flat map and the globe, and never tunes or keys the radio.

The trained forecast does not come with AetherSDR yet, and without it the **Path forecast** group is not shown. You can already keep your report history.

The forecast colors lie above the city lights and below weather radar, so turn radar off where the two overlap.

1. Make sure the map knows your station: enter your **Grid:** under **WSPR beacon**, or connect a radio with GPS.
2. Tick **Show forecast**.
3. Choose **Band:** and **Hour (UTC):**. They change the picture only.
4. Check **Power:**. It starts as the power you report for the WSPR beacon and follows it until you enter your own. It does not change the radio's power.
5. Click the map to choose a destination, or type a grid locator (`PM95`) or coordinates (`35.7, 139.7`) in **To:** and press **Enter**. Clicking a station marker still opens its card, and double-clicking still zooms.

A dotted great-circle path runs to the destination, a headline names its best band and hours, and the map moves to them if there is a good opening. The table below the map has the chance in percent for nine bands and the next 24 hours, with the best opening outlined; an empty cell means under 1%. Choose a cell with a click or the arrow keys to show that band and hour on the map. Screen readers get each cell's band, hour and percent. The arrow beside the table's title hides or shows it; in a small window it starts hidden.

- The chance is that **a station within 500 km** of the place reports you during that hour, if someone there is listening. It is the chance of the best station there that reported you in the last 28 days, on any band.
- Where no station has reported you in that time, it is the chance of one typical station, which is usually much lower. The text above the table says which of the two you see.
- The forecast is **experimental**. It was trained on WSPR beacons and has not been checked on FT8 yet, so read the percentages as a guide.
- It assumes that you transmit at least once during the hour, for about two minutes, as a WSPR beacon does. Voice needs a much stronger signal than these numbers suggest.
- Places within 500 km of you have no forecast.
- The map appears a moment after you turn it on. With reports from many thousands of stations it can take several seconds, longer on a Raspberry Pi. The rest of AetherSDR keeps running meanwhile.
- It learns your antenna and location from reports of your own signal. Tick **Keep my report history** in the **Reports** group to save them on this computer for 30 days, with the band, mode, time and signal of each. It also saves the minutes in which the live feed was connected and your radio transmitted, on which band and in which radio mode, so that a missing report can be told from a closed app or a silent radio. Nothing is uploaded. While the box is ticked, the PSK Reporter connection for your radio's callsign stays open when the map is closed. Showing the forecast does not turn this on. Reports you already saved are used even while it is off. The group says how many there are and how old the latest is; without any you get a general forecast.
- Reports and damaged history files older than 30 days are deleted even while the box is not ticked, whenever AetherSDR runs.
- If the saved history is damaged, unreadable or from a newer version, the **Reports** group says so. AetherSDR never writes over such a file. A damaged one is renamed, with `.damaged-` and the time added to its name, when the first new report is saved, and a new history starts. With an unreadable or newer file, new reports are not saved. **Delete history…** removes such files too, renamed copies included, and other running copies of AetherSDR forget the deleted reports as well. A small, empty `path-reports.db` stays, because it tells the other copies about the deletion.
- It uses the solar flux and the A and K indices from **View → Propagation Conditions**. It assumes quiet conditions for values it does not have, and says so. During a geomagnetic storm (K index 5 or more) it warns that the forecast is less certain.

### Moving around the map

- **Drag** to pan. The flat map wraps continuously across the date line, so you can keep panning east or west; markers and paths repeat in every copy of the world.
- **Mouse wheel or trackpad scroll** zooms; equal steps in and out return to the same scale.
- **Pinch** to zoom on a trackpad.
- **Double-click** to zoom in on that point.

The **Map** group has **Dark map** (a dark-tinted basemap) and **Map brightness**.

### City lights

**City lights** overlays the NASA/GSFC VIIRS night-lights image (a historical 2016 composite, not live data) on the map or globe. With **Day/night** on, the lights fade in between sunset and the end of civil twilight; with Day/night off they are shown worldwide.

| Control | Default | Effect |
|---|---|---|
| **Brightness** | 70 % | Overall intensity |
| **Faint lights** | 50 % | Lifts dim settlements while keeping the background black. 0 restores the original image. |
| **Warmth** | 0 | 0 keeps NASA's grayscale; higher values tint the lights gold |

Some light sources are not cities. A status line at the bottom of the map reports loading and retries.

### Weather

Tick **Weather overlay** to show precipitation on the map or globe. It is off by default and needs no account or API key. The **Weather precipitation** group chooses the sources:

| Source | Coverage |
|---|---|
| **Global primary · LibreWXR** | Worldwide precipitation. This is a mix of ground radar, satellite estimates and model data, not worldwide radar. |
| **US backup · NOAA** | NOAA/NWS radar, United States |
| **Canada backup · ECCC** | Environment and Climate Change Canada radar |
| **Europe backup · OPERA** | EUMETNET OPERA radar, Europe |

LibreWXR is the primary source. Each regional backup has its own checkbox and is used when LibreWXR is turned off or unavailable; turn LibreWXR off to see the regional radar feeds directly.

- **Radar coverage** shades the radar sites and their nominal range.
- **Intensity legend** shows the color scale, with **Position at top** to move it.

#### Sources & licenses

Expand **Sources & licenses** under **Weather precipitation** for the LibreWXR contributors and licenses, regional radar providers, and map credits. NOAA/NWS supplies the US backup radar and US radar station locations. EUMETNET OPERA supplies European radar station locations.

<img src="/img/screens/aethermap-source-credits.png" width="262" alt="Expanded Sources &amp; licenses panel with LibreWXR, its upstream weather providers, NOAA/NWS regional radar, and NASA/GSFC city lights from 2016 via NASA GIBS." />

*AetherMap lists the weather contributors, regional backups, map sources and licenses.*

#### Playback

Press the play button to loop through past observations.

- **History:** 1 h, 2 h or 4 h, limited to what the provider still holds (LibreWXR currently offers about two hours).
- **Speed:** 0.25× to 5×.
- Each frame shows its observation time in local time. In live mode the age shows as **Age unknown**, because live images carry no verified scan time.
- Playback shows original images only; nothing is interpolated between frames.

Radar can be delayed or missing. **This overlay is not a substitute for official weather warnings.**

If a weather or NASA server fails, AetherSDR backs off (60 seconds, then longer) and honors the server's `Retry-After`, so a busy map does not hammer a public service.

## Using the WSPR beacon

The **WSPR beacon** group sends a single WSPR transmission.

| Field | Meaning |
|---|---|
| **TX call:** | Callsign to encode |
| **Grid:** | Four-character Maidenhead locator, for example `CN85` |
| **Band:** | 160 m to 6 m; default 20 m. Tunes the TX slice to the standard WSPR dial frequency in DIGU with a 1200–1800 Hz filter. |
| **Reported:** | Power to report, 0–60 dBm, default 30. **This only goes into the message; it does not change your RF power.** |
| **Offset:** | Audio tone, 1400–1600 Hz, default 1500 |
| **Level:** | Generated audio level, −60 to −3 dBFS |

**Transmit once** arms one transmission for the next even UTC minute; it does not repeat. The button becomes **Cancel** while armed. The status line shows progress, then **Complete**.

On a FlexRadio, the beacon waits for the radio to confirm this computer's DAX TX stream before it transmits. If you already selected the stream, it stays selected after the beacon ends. Otherwise the beacon deselects it again, even if the radio confirms the selection late.

Screen readers receive an announcement when the beacon refuses to start, stops or completes.

If this computer's transmit time-out is holding transmission off, the beacon refuses to arm. Release every PTT input and wait for the radio to return to receive before arming again. If the time-out stops a transmission while the beacon is armed, the beacon is cancelled once the transmitter returns to receive, and its status gives the reason.

The beacon refuses to start when the TX slice is in RAD2 (RADE digital voice), the radio cannot transmit, the transmitter is already in use, there is no TX slice or the TX slice is locked. It also refuses when either time-out is shorter than a WSPR frame (about 111.6 s): the radio's **Timeout (sec):**, or the [transmit time-out](./tx-controls.md#transmit-time-out) on this computer, if it is on. Both must be at least 120 s, or off, and the beacon checks them again just before it keys. With this computer's time-out at exactly 120 s and the default 10 s **Warn before (sec):**, its notice and beep come at 110 s, during the frame. They are only a warning: the frame is not cut, and the beacon unkeys before the time-out would stop it. It unkeys if the audio stream is lost, you close the window or you press Cancel.

## Reference

### Saved settings

All map choices (callsign, filters, layers, weather sources, playback history and speed, light settings, beacon fields) are saved with the PSK Reporter preferences and restored next time. The path forecast keeps its band, destination, power and on/off state, but not its hour.

## Troubleshooting

### The WSPR beacon won't start

The beacon refuses to start when the TX slice is in RAD2 (RADE digital voice), the radio cannot transmit, the transmitter is already in use, there is no TX slice, the TX slice is locked, or a time-out is shorter than 120 s.

1. If the status says **Stop RADE first**, change the TX slice from RAD2 to another mode.
2. Make sure a slice holds TX and is not locked.
3. In **Radio Setup → Transmit**, set **Timeout (sec):** and **Stop transmitting after** to at least 120 s, or turn the transmit time-out off.
4. On a FlexRadio, let any pending DAX TX stream selection finish.
5. Wait until nothing else is transmitting, then press **Transmit once** again.

### The weather overlay is missing or out of date

Radar can be delayed or missing, and a failing server is retried with a growing delay.

1. Check the status line at the bottom of the map for loading and retry messages.
2. To use a regional radar feed directly, tick its backup source and turn **Global primary · LibreWXR** off.

## See also

- [SpotHub](./spothub.md)
- [WSJT-X Integration](./wsjt-x-integration.md)
- [AetherClock and GPS](./aetherclock-and-gps.md)
- [PSK Reporter](https://pskreporter.info/)
- Developer notes: [weather radar](https://github.com/aethersdr/AetherSDR/blob/main/docs/psk-reporter-weather-radar.md), [regional radar and LibreWXR](https://github.com/aethersdr/AetherSDR/blob/main/docs/weather-radar-regions.md), [city lights](https://github.com/aethersdr/AetherSDR/blob/main/docs/psk-reporter-city-lights.md), [provider retries](https://github.com/aethersdr/AetherSDR/blob/main/docs/map-provider-retries.md)
