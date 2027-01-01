---
title: "Panadapter Controls"
slug: "/panadapter-controls"
description: "The panadapter is the main display: the FFT spectrum on top and the scrolling waterfall below."
---

The panadapter is the main display: the FFT spectrum on top and the scrolling waterfall below. AetherSDR can show up to 8 panadapters (as many as the connected radio allows), stacked in the main window or popped out into their own windows.

<img src="/img/screens/panadapter.png" width="1340" alt="Panadapter covering 14.150 to 14.350 MHz. A blue spectrum trace with a dBm scale on the right shows SSB signals across the phone band, and band-plan segments run along the bottom of the spectrum. The slice A VFO flag reads 14.250.000 with its passband marked by the cyan line. The overlay buttons on the left read back arrow, +RX, +TNF, Band, ANT, Display, Memory and DAX, and the waterfall below shows the voice signals as speckled vertical columns against a dark blue background, with a time scale in seconds on the right and the zoom buttons S, B, minus and plus at the bottom left." />

*A panadapter on 20 m with its waterfall, the slice A VFO flag and the overlay menu down the left edge.*

The **B** and **S** buttons at the bottom left zoom to the active band or band-plan segment. On a scope-capable Icom, the tuned frequency never changes, and what the buttons do depends on the scope mode:

- **SCROLL-F, or Fixed chosen in AetherSDR:** the scope shows the allocation itself, centered at its exact width, wherever the window was. With the ARRL US plan, **S** on 14.050 MHz shows 14.025–14.070 MHz (45 kHz). Allocations wider than 1 MHz show a 1 MHz window inside them.
- **Center:** the scope keeps its center and picks the smallest span that covers both allocation edges. With a center of 14.050 MHz, **S** selects 50 kHz for the same segment; at 14.069 MHz it widens to 100 kHz. Allocations wider than the widest span use that span.
- **Fixed set on the radio (presets 1–3):** the buttons are dimmed, because the radio's preset owns the scope edges.

A second press at the same zoom does nothing; Icom zoom is not a toggle. FlexRadio uses its own band and segment zoom modes. The buttons remain disabled when the connected radio does not declare either control.

## Using the panadapter

### Mouse controls

| Action | Spectrum / waterfall | Frequency scale | dBm scale | Waterfall time scale |
|--------|---------------------|-----------------|-----------|---------------------|
| **Drag** | Pan the display | Zoom the span | Shift the reference level | — |
| **Ctrl+drag** (Cmd on macOS) | — | — | Zoom the dB span (bottom stays anchored) | Change the waterfall scroll rate |
| **Double-click** | Tune to that frequency | — | — | — |
| **Scroll wheel** | Tune by the step size | — | — | — |
| **Ctrl+scroll wheel** | Zoom the span around the frequency under the cursor | — | — | — |
| **Right-click** | Context menu (below) | — | — | — |

- **View → Single-Click to Tune** (off by default) makes a single click tune instead of a double-click.
- Clicking an empty part of a panadapter that has no slice on it adds a new slice there.
- Dragging a slice to the edge of the pan keeps panning the display, unless [Lock view](#lock-view) is on. While it is on, dragging the display or the frequency scale and Ctrl+scroll do nothing.
- When the radio's span is fixed, the − and + zoom buttons are dimmed and their tooltip says why. Ctrl+scroll, pinch-to-zoom, dragging the frequency scale and the zoom shortcuts leave the range unchanged. Dragging the spectrum or waterfall still moves the center if the radio allows it. A pane showing KiwiSDR still zooms the KiwiSDR view.
- On a trackpad, scroll vertically to tune. Sideways swipes are ignored. If your system supports pinch-to-zoom, point at a signal in the spectrum or waterfall and pinch to change the span. The frequency under the pointer stays in place.
- If the wheel tunes the wrong way for your mouse or trackball, turn on **Radio Setup → Appearance & Behavior → Reverse mouse-wheel tuning direction**.
- Dragging any slider shows its value in a small popup.

### Touch controls

On a touchscreen the panadapter and the rest of the app are fully operable by touch:

| Gesture | Does |
|--------|------|
| **Tap** | Same as a click — double-tap to tune (or single-tap with **Single-Click to Tune** on) |
| **Drag** on the spectrum / waterfall | Pan the display |
| **Two-finger pinch** | Zoom the span while keeping the frequency midway between your fingers in place |
| **Press and hold** (about ⅔ of a second) | Acts as a right-click — opens the context menu |
| **Drag** in a list or menu | Flick-scroll it, with momentum; a tap still selects the item |

While [Lock view](#lock-view) is on, dragging the spectrum or waterfall and pinching do not change the range.

When the radio's span is fixed, pinching does not change the range either. A pane showing KiwiSDR still zooms the KiwiSDR view.

Touch-scroll works in every scrollable list and menu. The exception is the drag-to-rearrange lists — the applet panel down the left edge and the favorites picker — where a drag moves items instead of scrolling.

### The header

A thin header runs across the top of each panadapter, drawn over the spectrum so the trace and grid show through it.

- **At the left:** the **⋮⋮** grip and the pan's name (its slice, or the pan's ID when it has no slice). On a popped-out pan, drag the grip or the name to move the window. Clicking them never tunes.
- **At the right:** **⬈ Pop out** (**↩ Dock** on a popped-out pan), **□ Maximize** and **✕ Close**, which closes that pan. They show when more than one pan is open, and always on a popped-out pan.
- **In between,** the header is part of the spectrum: click, double-click to tune, drag and scroll there as anywhere else.
- The overlay menu (←, +RX, Band…) and the dBm scale's ▲▼ arrows start just below the header. The VFO flags and the readouts at the top right (WNB, RF gain, propagation) sit at the very top, over it.

### Right-click menu

Right-click the spectrum or waterfall:

<img src="/img/screens/pan-right-click-menu.png" width="238" alt="Panadapter context menu: Add Spot at 14.288000 MHz..., Add TNF at 14.288000 MHz, Add Slice at 14.288000 MHz, Move capture away from DC, Center Lock Slice A, Waterfall Time Markers (submenu), Show Tune Guides, Extended Frequency Line, Extended Passband, Extended TNF and Pop out." />

*The panadapter's right-click menu. The frequency in the first items is the point you clicked.*

| Item | What it does |
|------|-------------|
| **Add Slice at X MHz** | Opens a new slice at the clicked frequency. |
| **Add TNF at X MHz** | Places a tracking notch. See [TNF (Tracking Notch Filters)](./tnf-tracking-notch-filters.md). |
| **Add Spot at X MHz…** | Adds your own spot. |
| **Close Slice X** | Closes the slice under the pointer. |
| **Center Lock** | Keeps this pan centered on a slice (below). |
| **Link Slice ▸** | Links two slices so tuning one retunes the other. See [Multi-Slice Operation](./multi-slice-operation.md). |
| **Waterfall Time Markers ▸** | Off, 15 seconds, 30 seconds, 1, 5, 10 or 15 minutes (below). |
| **Show Tune Guides** | Checkable display option. |
| **Show WSJT-X Rx/Tx Frequency** | Shows or hides the live Rx/Tx bracket markers for this pan's WSJT-X instance. Per pan; does not affect other panadapters. |
| **Show Spot Markers** | Shows or hides spot labels (DX cluster, decoded stations, Signal History and QRM History) on this panadapter. Per pan; for DX cluster and decoded-station labels the global Spots setting must also be on. |
| **Extended Frequency Line** | Extends each slice's frequency line down through the waterfall. |
| **Extended Passband** | Extends each slice's passband shading down through the waterfall. |
| **Extended TNF** | Extends each notch down through the waterfall. |
| **3D Slice Shadow** | In 3D mode, draws slice shadows on the 3D surface. |
| **↗ Pop out** / **↩ Dock** | Moves this panadapter into its own window, or back. |

Right-click a **TNF marker** for Remove TNF, Width ▸, Depth ▸, Extended TNF and Make Permanent / Make Temporary. Right-click a spot you added for **Remove Spot**.

#### Center Lock

Center Lock keeps a panadapter centered on one slice as it tunes, independently for each pan.

- With one slice on the pan, the menu item reads **Center Lock Slice A** (checkable).
- With several slices, a **Center Lock** submenu lists them, active slice first.
- The lock survives band changes. When it is released, the pan shows "Center Lock released".
- Closing the pan (its ✕ or **Close Active Panadapter**) forgets its lock. A close that is refused, for example the TX pan while transmitting on the Hermes-Lite 2, keeps the lock.
- It can also be toggled from a keyboard shortcut (**Center Lock Active Slice**), MIDI, FlexControl and RC-28.

> **Upgrading from an older version:** Center Lock replaces the title-bar Pan Lock button.

#### Waterfall Time Markers

Thin lines across the waterfall at clock boundaries, each labeled with its UTC time. They stay pinned to their rows as the waterfall scrolls, pauses or resizes. Off by default; the choice is remembered per panadapter.

### FFT/waterfall split

Drag the divider between the spectrum and the waterfall to resize them. The split is remembered.

### FlexRadio native waterfall

During receive, AetherSDR compares nearby waterfall rows when the center frequency or zoom changes. This also applies when the radio or another client recenters the panadapter. The correction runs automatically on FlexRadio models with a native waterfall. It has been verified only on the FLEX-6700. There is no setting to turn it off.

- When signals still line up with the previous center, AetherSDR can realign them and reduce extra copies in the live display and scrollback. A new signal can briefly look like a copy. If a signal seems to disappear, stop panning and check the incoming rows at that frequency.
- During a zoom, AetherSDR reduces misplaced dots and short bands of uneven brightness. With hardware auto black, the display can keep the previous black level for a fraction of a second while the radio updates its estimate. The radio's settings stay unchanged.
- Older rows stay blank at the edges where the radio did not capture those frequencies.

### dBm scale

- **Drag** the scale up or down to shift the reference level.
- **Ctrl+drag** (Cmd+drag on macOS) to zoom the dB span; the bottom stays anchored.
- Click the **▲ / ▼** arrows at the top to step the reference level by 10 dB.
- Labels use 1-2-5 steps.

### 3D Stacked Trace

**Display → 3D VIEW → Spectrum: 3D Stacked Trace** turns the spectrum into a perspective surface built from recent traces receding into the distance. Ridge height is measured from the noise floor and colored from floor to peak, and single-frame impulse bursts are rejected. The waterfall, scales and every overlay (spots, memories, markers, band plan) still draw as normal, and the dBm scale stays on the right as a full-height axis. It works on KiwiSDR sources too, and uses the GPU where available (see [GPU Rendering](./gpu-rendering.md)).

On the **AetherSDR 2027** theme the traces join into one smooth, lit surface without lines between them. Small noise differences are averaged over the last few rows, so a very weak signal that has just appeared can look slightly lower than in the 2D trace. With most radios, on every theme, the 3D view also drops spikes that last a single row, so a new signal shows from its second row. The other themes draw each trace with its outline, as in the picture.

Each time you switch from 2D to 3D, the surface starts empty and fills one row per waterfall update. It holds 96 rows by default and up to 384 with **3D History** at 400; slower waterfall rates take longer to fill them. Where the 3D view is drawn without the graphics card, it stays at 96. The 3D view has no scrollback, and switching back to 2D releases it.

<img src="/img/screens/pan-3d-stacked-trace.png" width="1340" alt="Panadapter in 3D Stacked Trace mode. Above the frequency scale from 14.150 to 14.350 MHz, successive spectrum traces are stacked into a blue landscape that recedes towards the top, with SSB signals standing out as green ridges running back in time. The slice A VFO flag sits at 14.250.000." />

*The panadapter with Spectrum set to 3D Stacked Trace: recent sweeps are drawn as a receding landscape.*

### Band plan overlay

The strip along the bottom of the spectrum shows band segments, colored by use. In the ARRL (US) plan, for example: blue for CW, red for data, orange for phone/SSB, cyan for beacons, purple for satellite, green for weak-signal SSB, and yellow for mixed or experimental segments. Dots mark spot frequencies (FT8, WSPR, QRP calling and so on); hover for a tooltip. Some segments also carry a usage note from the published band plan, such as "Digimodes, automatically controlled data stations (unattended)" or "All modes except SSB". Hover over the segment to read it. The IARU Region 1 and SSA (Sweden) plans have these notes.

**View → Band Plan** sets:

- **Size:** Off, Small, Medium, Large or Huge.
- **Show Spots:** turns the spot dots on or off.
- **Region:** ARRL (US), IARU Region 1, IARU Region 2, IARU Region 3, RAC (Canada) or SSA (Sweden).

The ARRL and RAC plans mark license classes by brightness. The ARRL plan's 60 m band follows the FCC order effective 13 February 2026. The selected plan is remembered.

### Lock view

Lock view freezes a panadapter's frequency range, so the slice moves across a still display instead of the display following the slice. Toggle it with the padlock button at the bottom left of each panadapter, beside the − and + zoom buttons. Each panadapter has its own setting, and it is remembered for that radio.

- Dragging a slice stops at the edge of the display; the band does not scroll.
- Tuning with the scroll wheel, keyboard, FlexControl, MIDI or RC-28 does not move the display. If the slice tunes off the edge, the off-screen indicator shows where it went; click it to bring the slice back into view.
- Clicking the spectrum or a spot, typing a frequency or recalling a memory tunes in place when the frequency is already on screen, and so does a band button on radios without band stacks. Near the edge, a click lands on the nearest step that is still on screen.
- On a FlexRadio a band button recalls that band's saved view. A typed frequency or memory that is on screen but across a band edge tunes in place, without recalling that band's saved antenna, mode and filter.
- Going somewhere off screen still moves the display: a band button, a memory, a spot or DX click, a typed frequency, or a logging program over CAT/TCI. The lock stays on at the new range.
- The range itself is frozen too: dragging the display or the frequency scale, Ctrl+scroll, pinch-to-zoom and the zoom shortcuts do nothing, the − + S B zoom buttons are dimmed, and **Center Slice** is unavailable. Unlock to change the range.
- Lock view and Center Lock do opposite things, so turning one on turns the other off for that panadapter.
- Closing a panadapter with its **✕**, or choosing a layout with fewer panadapters, forgets its Lock view setting.
- A padlock turned on or off while no radio is connected applies to the next radio you connect and is remembered for it.
- While WFM is running on a slice, the display still follows it once it leaves the WFM capture window.
- On a Hermes-Lite 2 the radio recenters itself once the slice is near the edge, so Lock view holds only the middle 80% of the display: a dragged slice stops there, and tuning past it moves the display. With RIT on, the radio judges the edge on the RIT frequency, so the held range is smaller by the RIT offset. If RIT alone carried the slice past the edge, turning RIT off leaves the display centered on the dial frequency, not on the range you locked; the radio does this with Lock view off too.
- On a networked Icom, Lock view works while the scope is in **Scroll-F** or **Fixed** and the button is dimmed in **Center**, where the window follows every tune. Switching back to Scroll-F or Fixed brings a saved lock back. In Scroll-F, tuning off the edge still pages the window, because the radio does that itself. Turning the radio's own dial into the outer tenth of the window also moves it.
- On ANAN and RTL-SDR radios the button is dimmed, because the panadapter can move with the slice.
- Another MultiFlex station tuning your slice can still move the display.

### Off-screen VFO indicator

When a slice is outside the visible span, an indicator at the edge shows its letter, TX status, a chevron and its frequency. **Click** it once to make that slice active and bring it into view. Right-click it for the slice menu.

<img src="/img/screens/offscreen-vfo-indicator.png" width="400" alt="The top right corner of the panadapter. Under the +8 dB gain label, an indicator reads TX A &gt; and 14.400, showing that slice A is off to the right of the visible span." />

*When the slice is outside the visible span, an arrow at the edge of the spectrum points to it.*

### Mini-Pan

**Mini-Pan** is a narrow, K4-style spectrum of the active slice in an applet (button **MINI**, off by default). It shows a ±5 kHz window by default, or ±3 or ±10 kHz; right-click it to choose. The window is centered on the slice's passband (on SSB that is offset from the carrier); a hairline and readout mark the carrier.

It re-uses the main panadapter's data, so it uses no extra radio panadapter or slice, and its detail follows the main pan's zoom: zoom the main pan in for a finer mini-pan. It is an applet rather than a menu item so it is available in Minimal Mode; float it from its title bar to keep it on top of a logging program.

<img src="/img/screens/mini-pan-applet.png" width="248" alt="Mini-Pan applet. A small spectrum display spans -5.0 kHz to +5.0 kHz around the slice frequency 14.250000, with the receive passband shaded in teal and a spectrum trace along the bottom." />

*The Mini-Pan applet: a small spectrum view of the slice's passband.*

#### Mini-Pan settings

Click the gear in the applet's title bar to open **Mini-Pan Settings**. The window can stay open while you operate, and changes apply at once. These settings belong to the mini-pan alone: changing them does not affect a panadapter, and changing a panadapter's smoothing, colors or grid does not affect the mini-pan. The first time you use it, the mini-pan copies the main pan's colors, line, fill, **Heat Map** and **Grid**.

<img src="/img/screens/mini-pan-settings.png" width="300" alt="Mini-Pan Settings window with three groups. View: span buttons ±3 kHz, ±5 kHz (selected) and ±10 kHz, with Heat Map and Grid ticked. Averaging and smoothing: sliders for FFT AVG (Off, with a Wt Avg check box), FFT FPS (60), FFT Smooth (Off) and De-comb Hz (Off). Trace and scale: FFT Line (1.0) and FFT Fill (70), each with a color button, Peak Hold with a color button and On unticked (10 dB/s, dimmed because it is off), Max Scale in dBm with Fixed off, and FFT Floor (75), dimmed because Auto is off. A Reset to Defaults button is at the bottom right." />

*Mini-Pan Settings, opened from the gear in the applet's title bar.*

| Control | Range / default | What it does |
|---------|-----------------|-------------|
| **±3 kHz / ±5 kHz / ±10 kHz** | ±5 kHz | The span, the same choice as on the right-click menu. |
| **Heat Map**, **Grid** | On | As on the Display panel. |
| **FFT AVG** | Off–100, default Off | Averages the mini-pan over time. The main pan's **FFT AVG** is already in the data the mini-pan receives, so the two add up; set the main pan's to 0 for the mini-pan's to have full control. |
| **Wt Avg** | Off | Averages in dB instead of power, so the trace settles sooner after a signal stops. Needs **FFT AVG** on. |
| **FFT FPS** | 5–60, default 60 | The most frames per second the mini-pan draws. It never draws faster than the main pan's **FFT FPS**. |
| **FFT Smooth** | Off–16 px, default Off | Smooths across frequency, in mini-pan pixels, so it does not change with the main pan's zoom. |
| **De-comb Hz** | Off–600 Hz, default Off | As on the Display panel. |
| **FFT Line**, **FFT Fill** | 1.0 px, 70 | Trace thickness and fill opacity, each with a color button. |
| **Peak Hold** + **On** | Hold–60 dB/s, default 10; off | With **On** ticked, draws a line at the highest recent level on each frequency. It is amber unless you pick another color with the color button. The slider sets how fast it falls; at **Hold** it never falls. Turn it off and on again to clear it. |
| **Max Scale** + **Fixed** | -120 to 20 dBm; Fixed off | The signal level at the top of the mini-pan. Lower it to make weak signals taller. Moving the slider turns on **Fixed**; with it off, the top follows the main pan's dBm scale. If you set it at or below the noise floor, **FFT Floor Auto** can't hold its height. |
| **FFT Floor** + **Auto** | 1–99, default 75; Auto off | With **Auto** on, keeps the noise floor at this height (% from top). With it off, the bottom of the mini-pan follows the main pan's dBm scale. |
| **Reset to Defaults** | | Resets every setting in this window. |

### Band applet

The **Band** applet (button **BAND**, first in the drawer, off by default) keeps the band buttons of the overlay's **Band** panel open in the applet panel, so you can change band in one click without covering the spectrum.

- The grid holds **160** to **6**, **4** and **2** on radios that have them, your configured transverter bands, then **WWV**, **GEN**, **2200**, **630** and **XVTR**. **XVTR** opens **Settings → Radio Setup... → Transverters**.
- A click acts on the active slice and changes band exactly as the overlay's **Band** panel does, band stack included.
- The lit button follows the active slice wherever it is tuned, under the band plan chosen in **View → Band Plan**, exactly as the overlay's **Band** panel does. A frequency outside the plan lights **GEN**.
- Bands outside the radio's tuning range are disabled; hover over one to see the range.
- A radio that declares its own band list shows those bands instead, without transverter entries.

### Multiple and detached panadapters

- **Tools → Add Panadapter...** or the **+PAN** icon in the status bar opens a layout picker and adds a pan if the radio has room.
- **Right-click → ↗ Pop out**, or the header's **⬈** button, moves a pan into its own window; **↩ Dock** puts it back.
- Pan layouts, including floating pans, are restored when you reconnect.
- On Flex radios, restored display settings come from the radio. The panadapter and its waterfall can return at different times. If another client takes ownership of a display, AetherSDR keeps the existing pane quiet and stops sending it display changes.
- With the [Workspace Canvas](./workspace-canvas.md) on, **Import pop-outs onto canvas** places floating pans on the canvas.

Opening a pan waits for the connected backend to publish its actual display.
The waterfall may arrive afterward. If creation remains unconfirmed, AetherSDR
does not automatically retry: another request could allocate a second display.
Closing a pan requests cleanup; the pan disappears when the backend reports its
removal. The normal close action preserves the last pan, and a backend may
refuse a close because it still needs that receiver.

### Panadapter messages

Status cards appear over the spectrum for things like "Center Lock released", a renderer problem, or KiwiSDR connection state. KiwiSDR status cards can be collapsed to a small pill but not closed.

### Status bar

The status bar at the bottom of the window starts with the band-stack indicator and **+PAN** (add a panadapter), followed by indicators such as **TNF**, **CWX**, **ASR**, **DVK** and **FDX** (each only on radios and builds that support it). Click an indicator to toggle it, or press **Tab** to reach it and **Return** or **Enter** to activate it.

Temporary status messages appear as a small text notice just above the bar and
clear automatically. The station name, controls and telemetry stay visible in
their usual positions. Messages do not take keyboard focus or block clicks.
Long messages shorten with an ellipsis to fit between the panadapter controls,
without covering the zoom buttons or applet panel. Screen readers receive the
complete message once rapid updates settle.

Click a bookmark in the band-stack panel to recall its saved receive settings
on the active slice. The recall stays with that slice and its panadapter even
if focus changes. Disconnecting, replacing either resource, or starting another
recall stops the remaining settings from the older recall.

Saved antenna ports must appear in the radio's available-port lists; invalid or
unavailable ports are skipped. Antenna indicators change when the radio reports
the accepted selection. Saved AGC-T does not override automatic AGC-T. With
KiwiSDR receive replacement active, the saved radio AGC settings remain separate
from KiwiSDR's receive AGC.

**FDX** requests full duplex through the connected radio. A refusal leaves its
state unchanged; a delayed reply cannot overwrite a newer request or a newer
radio status. Enabling full duplex does not start a transmission.

**View → FPS Meters** (Ctrl+F) adds spectrum and waterfall frame-rate readouts to each pan.

<img src="/img/screens/pan-status-bar.png" width="1430" alt="The status bar. From left: the add-panadapter icon, the indicators TNF, CWX, ASR, DVK and FDX, the radio model FLEX-8600 with firmware 4.2.20.41343, the nickname FLX8600 in a box, the GPS satellite count with Fine Lock, CPU and memory use, the PA temperature and supply voltage, Network: [Excellent], a TUN STANDBY indicator, a TX indicator and the date and UTC time." />

*The status bar on a FlexRadio: feature indicators, radio and firmware, nickname, GPS, CPU, PA telemetry, network quality, TUN and TX indicators and the UTC clock.*

### Changing the status bar clock

Right-click the date or time at the right end of the status bar. From the keyboard, press **Tab** to reach the clock, then press the **Menu** key or **Shift+F10**.

- Under **Time zone**, choose **UTC** (default) or **Local** for your computer’s time zone. The date follows that zone and keeps your regional date order.
- Under **Format**, choose **24-hour** (default) or **12-hour (AM/PM)**. UTC appears as `19:42:08Z` or `7:42:08 PM UTC`. Local time has no suffix.
- Under **Separator**, choose **Steady (:)** (default), **Flashing (:)** or **Alternating (: / ·)**. Both animated modes change once per second. **Flashing (:)** shows the colon for one second and hides it for the next. **Alternating (: / ·)** shows a middle dot instead of a blank. When seconds are visible, both separators change together. The digits stay in place.
- Clear **Show seconds** to display hours and minutes only. Seconds are on by default.

Changes take effect immediately. AetherSDR remembers these choices on this computer across radios. They affect only the status bar clock.

The clock uses the computer’s time when GPS time is unavailable. When GPS becomes usable again, the clock accounts for time elapsed since the last report. If the receiver supplies only a time of day, AetherSDR uses the UTC date closest to the computer’s clock before converting to local time.

## Using the applet panel

The applet panel holds the radio controls (S-Meter, RX, TX, Phone, P/CW, EQ and many more).
Screen readers identify the scrollable area as **Applet panel**. In **EQ**,
**Reset equalizer bands** sets all bands in the selected RX or TX view to 0 dB.

### Showing, hiding and moving the panel

Use the icons at the right of the title bar:

- **Dock left** / **Dock right** — put the panel on that side of the panadapters. Clicking the side it is already on hides it.
- **Pop out** — float the panel in its own window (also **Ctrl+Shift+S**). Popped-out applets have a pin for always-on-top.

The dock side is remembered when you restart AetherSDR.

### The button bar

The top row of the panel holds **five favorite buttons** (by default VU, PWR, RX, TX and P/CW; BAND is first in the drawer) and a **▼/▲** drawer button that shows the rest. Right-click the bar (or the drawer button) and choose **Customize Button Bar** to pick your favorites and hide buttons you don't use; the first five active entries fill the bar and the rest go in the drawer. Hiding a button also closes its applet. Buttons for accessories you don't have (tuner, amplifier, Antenna Genius and so on) appear only when that hardware is present.

> **Upgrading from an older version:** your favorites and drawer are kept as you arranged them, and the new **BAND** button is added after your last button. Use **Customize Button Bar** to move it.

<img src="/img/screens/customize-button-bar.png" width="440" alt="Customize Button Bar dialog. A note explains that the top five active buttons fill the row and the rest live in the drawer, while hidden buttons and their applets are disabled. The Active list holds VU, PWR, RX, TX and P/CW, a Favorites divider, then LOCK, PHN, EQ, WAV, VUDU, CAT, DAX, TCI, IQ, MTR, PROF, SS, MQTT and CTR2. The Hidden list is empty, with arrow buttons between the lists and OK and Cancel at the bottom." />

*Customize Button Bar: choose which applet buttons are favorites and which go in the drawer.*

<img src="/img/screens/applet-button-bar-drawer.png" width="260" alt="The top of the applet panel. The first row holds VU, PWR, RX, TX, P/CW and the drawer button, now an up arrow. The open drawer below lists LOCK, PHN, EQ, WAV, VUDU, CAT, DAX, TCI, IQ, MTR, PROF, MQTT, CTR2, CLK, MINI, KSDR, RADE, HLTH, GHE, AG and TUN, with VU, RX, TX, P/CW, PHN, EQ and WAV lit." />

*The applet button bar with its drawer open. Lit buttons are applets that are showing.*

### Reordering applets

Drag an applet by its title bar (⋮⋮ grip) to reorder it. The order is remembered. **View → Reset Applet Order** restores the default.
## Reference

### Screen layout

<img src="/img/screens/pan-band-panel.png" width="284" alt="The Band panel open beside the overlay menu, with the Band button lit. A grid of band buttons reads 160, 80, 60, 40, 30, 20 (outlined), 17, 15, 12, 10 and 6, then 2m, 70cm and 23cm in cyan, then WWV, GEN, 2200, 630 and XVTR." />

*The Band panel, opened from the Band button on the overlay menu. The current band, 20 m, is outlined.*

- **FFT spectrum** — real-time signal strength across the displayed span
- **Frequency scale** — between spectrum and waterfall, in MHz
- **Waterfall** — scrolling time-versus-frequency history
- **dBm scale** — right edge of the spectrum
- **Time scale** — right edge of the waterfall. It is measured from the rows as they arrive and then held steady, so jitter between rows does not move the labels. If the rows settle at a different pace for a sustained stretch (after a slow start, or a change of **FPS** on a radio whose rows follow it), the scale recalibrates once to the new pace. At slow **WtrFall Rate** settings that takes longer, up to most of a minute at one row per second.
- **Band plan** — colored strip along the bottom of the spectrum
- **Overlay menu** — the button column at the left: **+RX**, **+TNF**, **Band**, **ANT**, **Display**, **Memory**, **DAX** (the DAX flyout holds the **IQ Ch** selector and the **WFM** demodulator, and only appears on radios with DAX)

Clicks inside an open overlay panel stay in that panel. Right-clicking a label
or double-clicking empty panel space does not tune the spectrum behind it.

### Display panel

Click **Display** in the overlay menu. The panel is divided into sections and scrolls when the window is short. Settings apply to the panadapter you opened it from.

<img src="/img/screens/display-panel.png" width="381" alt="The Display panel open beside the overlay menu, with the Display button lit. It has sections Panadapter (Heat Map and Grid on, Wt Avg off, FFT averaging, FPS, line and fill colors and floor), Waterfall (NB blanker, black level, gain and rate), Background (Choose, Clear, Off, opacity and color), Appearance (grid, scale text and scheme), 3D View (Spectrum set to 2D Waterfall, 3D floor, gain and span), and System (GPU set to Auto (system default)), with Clone to all Pans and Reset to Defaults buttons at the bottom." />

*The Display panel, opened from the Display button on the panadapter overlay menu.*

On a Flex radio, a band change that AetherSDR sends to a pan (a band button, a memory recall, or a frequency typed on another band) can bring that band's saved display settings with it. While the change is in progress, **Link Rates** and **Clone to all Pans** hold the values they would send to that pan (**FFT FPS**, **WtrFall Rate**, and Clone's averaging, waterfall gain and black level). When the change finishes, they apply the latest of each to the new band, in place of that band's saved value. A change you make on that pan yourself in the meantime takes precedence. Clone's confirmation says how many pans are still waiting.

#### PANADAPTER

| Control | Range / default | What it does |
|---------|-----------------|-------------|
| **Heat Map** | On by default | Colors the spectrum trace by signal strength instead of one color. |
| **Grid** | On by default | Frequency and dB grid lines. |
| **Wt Avg** | Off by default | Weighted averaging that favors recent frames. |
| **Link Rates** | Off by default | While on, moving **FFT FPS** or **WtrFall Rate** on any pan sets every open pan to that rate. Turning it on changes no rate by itself; **Clone to all Pans** makes them match now, or, for a pan in the middle of a band change, once that change finishes (see above). AetherSDR remembers it per radio. A pan showing a KiwiSDR waterfall keeps its own waterfall rate. **Reset to Defaults** still resets only its own pan. |
| **FFT AVG** | 0–100 | Frame averaging. Higher is smoother but slower to react; 0 is unaveraged. |
| **FFT FPS** | 5–60, default 25 | Spectrum frame rate. While the spectrum is updating, the waterfall scroll and the SmartMTR value labels redraw at this rate too, together with the trace, so a lower FFT FPS also makes them move in coarser steps. With **Link Rates** on, it sets every open pan. |
| **FFT Smooth** | Off–16 px, default Off | Smooths the trace across frequency by averaging each point with its neighbors this many pixels either side, in linear power, so a dB average doesn't drag the noise floor down; the smoothed floor reads its true average power, about 1–1.5 dB above the middle of the unsmoothed noise. FFT AVG smooths over time; this smooths across the band. Only the trace is affected, not the waterfall. |
| **De-comb Hz** | Off–600 Hz, default Off | Zoomed in on SSB, the trace and waterfall show each voice as a comb of its pitch harmonics, 100–250 Hz apart. De-comb draws a smooth curve over that comb (a cepstral envelope), keeping the signal's outline and peak level. The value is the widest harmonic spacing it removes: about 300 Hz covers most voices; raise it if a high voice still shows a comb. It rounds a signal's steep edges by about half this width, and carriers closer together than it blur into one. It works on signals more than about 8 dB above the noise; the noise floor itself is left as drawn, and the waterfall is not changed. At wide spans, where the comb isn't resolved, it does nothing. |
| **FFT Line** | Off–5.0 px, default 1.0 px | Trace thickness, with its own color button. |
| **FFT Fill** | 0–100, default 70 | Fill opacity under the trace, with its own color button. |
| **FFT Floor** + **Auto** | 1–99, default 75 | With **Auto** on, the dBm scale follows the noise floor and keeps it at this height (% from top). Off by default. |
| **NF Range** | 0–10 dB in 0.5 dB steps; the radio's default is 1.5 | How far the measured noise floor may move before **Auto** repositions the scale. A larger range steadies the display at high zoom. The radio stores it. Needs SmartSDR+ on a FLEX-8000 series or Aurora radio with firmware 4.3.16 or later; otherwise it is dimmed and its tooltip says why. |

#### WATERFALL

| Control | Range / default | What it does |
|---------|-----------------|-------------|
| **NB Blank** + **Off/On** | 5–95, default 15 | Suppresses impulse-noise stripes in the waterfall. Higher values blank less. |
| **Scrollback** + **Off/On** | 1–20 minutes, default On at 20 min | How much waterfall history to keep for [scrolling back](#waterfall-scrollback). Shortening it drops the oldest rows when you release the slider. **Off** keeps no history and stores the rows on screen in 16-bit. |
| **Black Level** + **Off / SW / HW** | 0–100, default 50 | Waterfall black point. The button cycles automatic black level: **SW** estimates the noise floor in AetherSDR and the slider sets the offset from it; **HW** uses the radio's own level (FlexRadio only; other radios cycle Off ↔ SW); **Off** is manual. |
| **WtrFall Gain** | 0–100, default 50 | Waterfall color gain. |
| **WtrFall Rate** | 1–100, default 100 | Scroll speed: 1 is slowest, 100 fastest. With **Link Rates** on, it sets every open pan, and so does dragging the waterfall time scale. |

##### Waterfall scrollback

With **Scrollback** on, drag the waterfall time scale to look back through the history, and click **LIVE** to return. Rows are stored in 8-bit after black level and gain are applied, so changing **Black Level** or **WtrFall Gain** affects new rows only. The history also stops at 24,000 rows, as before, which is 20 minutes at one row per 50 ms. At slow rates the waterfall keeps at least the rows that fill the widget, even when they span more time than the selected length.

With **Scrollback** off, rows are kept in 16-bit before black level and gain are applied. Moving **Black Level** or **WtrFall Gain** then changes every visible row at once, and lowering black can bring out a weak signal that has already gone by. The waterfall is always live, so the **LIVE** badge is hidden, and dragging the time scale does not scroll back; **Ctrl+drag** (Cmd on macOS) still changes the rate. The slider is dimmed and keeps its value.

Turning scrollback off or on clears the waterfall, on every source, and it starts again from the next row. KiwiSDR rows follow the KiwiSDR range instead of these two sliders. With scrollback off, after switching between the radio's waterfall and a KiwiSDR one, or between KiwiSDR profiles, the rows drawn before the switch can clear the next time **Black Level** or **WtrFall Gain** moves.

The 3D view is not part of the history: it always shows the live signal, also while the waterfall is scrolled back. After a large pan or zoom it refills from new rows.

#### BACKGROUND

| Control | What it does |
|---------|-------------|
| **Background: Choose…** | Pick a background image. The picker can show small icons or thumbnails. |
| **Clear** | Back to the default background, which is the same in every theme. |
| **Off** | No background image. |
| **Silk Wave** | Use the built-in Canon Light Silk Wave background. It stays when you change theme. |
| **BG Opacity** | 0–100, default 80. |
| **Color** | Solid color painted beneath the image. |

#### APPEARANCE

| Control | What it does |
|---------|-------------|
| **Grid** | Frequency grid spacing (Auto adapts to the span). |
| **Scale text** | Size of the frequency-scale labels. |
| **Scheme** | Waterfall palette: Default, Grayscale, Blue-Green, Fire, Plasma, Purple, Glacier. Changing it recolors the waterfall already on screen, including scrollback. |

#### 3D VIEW

| Control | Range / default | What it does |
|---------|-----------------|-------------|
| **Spectrum** | 2D Waterfall / 3D Stacked Trace | Switches to the 3D view (see [3D Stacked Trace](#3d-stacked-trace)). |
| **3D Floor** | 0–24, default 6 | How far below the noise floor the surface starts. |
| **3D Gain** | 0–100, default 70 | Ridge height. |
| **3D Span** | 0–100, default 100 | How far the nearest rows overhang the plot edges. 100 fills edge to edge; 0 gives a narrowing trapezoid. |
| **3D Tilt** | 10–90, default 58 | Height of the back edge, as a percentage of the plot (with 3D History at 100; more history reaches higher). Lower is flatter; higher looks down on the surface from above. Near the top of the range the ridges get shorter so that strong signals still fit. |
| **3D History** | 100–400, default 100 | How far back in time the surface reaches. 400 is four times as long as 100. The added history lies behind the surface and recedes toward the horizon, so signals move at the same speed. A lower **3D Tilt** leaves more room for it. After you raise it, the surface fills in from the front as new signals arrive. More history uses more of the graphics card. |

#### SYSTEM

| Control | What it does |
|---------|-------------|
| **GPU:** | Which graphics adapter draws the spectrum. Only shown on computers with more than one GPU; takes effect after a restart ("Restart to apply"). See [GPU Rendering](./gpu-rendering.md). |
| **Clone to all Pans** | Copies every Display setting from this pan to all other open pans: colors, fill, scheme, floor, 3D settings, background, and the radio-side values (FFT AVG, FPS, weighted average, waterfall rate, gain, black level). The **Scrollback** setting is copied too; the history itself is not. |
| **Reset to Defaults** | Resets this pan's display settings, including turning the grid back on and the line width to 1.0 px. |

## Troubleshooting

### Clicking the spectrum doesn't tune

Tuning takes a double-click by default.

1. Double-click the frequency you want.
2. To tune with one click, turn on **View → Single-Click to Tune**.

### The mouse wheel tunes the wrong way

Some mice and trackballs scroll the opposite way.

1. Open **Settings → Radio Setup... → Appearance & Behavior**.
2. Turn on **Reverse mouse-wheel tuning direction**.

### The spectrum is drawn too low or too high

The reference level or dB span is set for a different band or signal level.

1. Drag the **dBm scale** up or down, or click its **▲ / ▼** arrows to step it 10 dB.
2. Or open **Display** and turn on **Auto** next to **FFT Floor**, so the scale follows the noise floor.

### Impulse noise leaves stripes across the waterfall

Waterfall noise blanking is off or set too high.

1. Open **Display** in the overlay menu.
2. Turn on **NB Blank** under **WATERFALL** and adjust its slider. Higher values blank less.

### My panadapters look different from each other

Display settings belong to the panadapter you opened them from.

1. Open **Display** on the pan that looks right.
2. Click **Clone to all Pans** under **SYSTEM**.

### A slice has disappeared off the edge of the display

The slice is outside the visible span.

1. Click the off-screen indicator at the edge of the spectrum. The slice becomes active and comes into view.
2. If the padlock button at the bottom left is lit, [Lock view](#lock-view) is on and the display does not follow tuning. Turn it off to let the display follow the slice again.
3. To keep a pan on one slice as it tunes, right-click and choose **Center Lock**.

### A floating panadapter won't restore properly

The saved floating-window layout could not be put back as it was.

1. Turn on **View → Workspace Canvas → Enabled**.
2. Choose **View → Workspace Canvas → Workspaces → Import pop-outs onto canvas**. See [Workspace Canvas](./workspace-canvas.md).

## See also

- [VFO Widget](./vfo-widget.md)
- [Multi-Slice Operation](./multi-slice-operation.md)
- [TNF (Tracking Notch Filters)](./tnf-tracking-notch-filters.md)
- [GPU Rendering](./gpu-rendering.md)
- [Workspace Canvas](./workspace-canvas.md)
- [Menu Reference](./menu-reference.md)
