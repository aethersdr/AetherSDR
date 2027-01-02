# AetherSDR Style Guide — the visual canon

> **Adding or changing UI?** This is the direction every new or reworked
> surface follows (RFC #6226, approved). Most of the app predates it.
> Apply it to the UI your issue already changes; **do not restyle other UI
> on your own** — screens move to the canon when an issue or RFC asks them
> to, never as a side effect of unrelated work (GOVERNANCE.md §AI
> Contributors). Colours still resolve through ThemeManager tokens exactly
> as [`theme-style-guide.md`](theme-style-guide.md) describes; this guide
> says which tokens and what the result should look like.

The canon exists so the app, aethersdr.com, the Contributor Logbook and the
agent dashboard read as one product. Visual design is reserved to the
maintainer; this document is that direction written down, so agents and
contributors can apply it without guessing.

The first implementation is the **About window** (#6227):
`src/gui/CanonWindow.{h,cpp}` and the About block in
`src/gui/MainWindow_Menus.cpp`. When in doubt, look at it.

## Principles

- **Light, not paint.** Depth comes from soft blooms, a faint sheen and
  glows on dark surfaces — not from bevels or heavy borders.
- **One accent, used as light.** Cyan and the brand gradient mark what is
  live, selected or clickable. **The canon's gold (`color.canon.sparkGold`)
  is reserved for recognising people** (awards, the Contributor Logbook).
  Existing state colours that happen to be amber or gold — warnings
  (`color.accent.warning`), meter zones, peak hold — are unaffected.
- **State is never colour alone.** Good / warn / crit always travel with a
  word, sign or icon (`docs/a11y.md`).
- **Transmit is the one loud state.** Red marks the transmit indicators
  (the TX label, the slice's TX flag). TX panels and the MOX button keep
  their existing amber and orange tokens (`color.background.tx`,
  `color.tx.mox.*`). Errors, faults and destructive actions keep
  `color.accent.danger` (red) as `theme-style-guide.md` maps them, always
  with a word or icon and never as a window or panel background. The one
  exception is a canon window's destructive button, which takes
  `color.canon.danger`. The #7044 ruling named `color.accent.danger`, but
  Default Light's `accent.danger` reads only 3.95:1 on the canon button
  fill, and darkening it would dim red on the always-dark panadapter. The
  maintainer chose a canon token for this one role (#7120).
  Instrument faces (SmartMTR, the analog meter faces) keep their own
  palettes exactly.

## Foundations

Dark is the canon and the priority. These are the dark-theme values; they
live in the `color.canon.*` token group of
`resources/themes/default-dark.json`.

| Role | Token | Dark value |
|---|---|---|
| Ground (window background) | `color.canon.ground` | `#060b13` |
| Raised surface | `color.canon.raised` | `#0a121e` |
| Nested surface (cards inside a surface) | `color.canon.nested` | `#0e1a2a` |
| Control fill (buttons, fields) | `color.canon.control` | `#12233a` |
| Ink (primary text) | `color.canon.ink` | `#eaf2fb` |
| Ink-soft (body text, values) | `color.canon.inkSoft` | `#c4d4e8` |
| Muted (labels, secondary text) | `color.canon.muted` | `#8598b4` |
| Hairline | `color.canon.line` | `rgba(120,165,210,.12)` |
| Emphasised line | `color.canon.lineHi` | `rgba(120,190,230,.28)` |
| Accent (cyan) | `color.canon.cyan` | `#5de3ff` |
| Aqua (hover, active) | `color.canon.aqua` | `#8ef7e6` |
| Text on accent | `color.canon.onAccent` | `#041019` |
| Spark tip (cyan) | `color.canon.sparkHot` | `#e6fdff` |
| Recognition gold / its tip | `color.canon.sparkGold` / `sparkGoldHot` | `#ffd970` / `#fff6d8` |
| Destructive button text | `color.canon.danger` | `#ff4d4d` (light `#b31616`) |
| Blooms | `color.canon.bloom.blue` / `bloom.teal` | blue 16 % top-right, teal 10 % top-left |
| Grid | `color.canon.grid` | 64 px grid at 3.5 %, fading out |
| Brand gradient | `color.brand.gradient` | `#3aa7ff → #5de3ff → #8ef7e6` at 100° |
| Categories (marks only: chip dots, card edges) | `color.canon.category.{cyan,aqua,blue,amber,violet,rose,teal}` | aethersdr.com's category palette; 3:1 on the ground and raised cards in both themes |

The theme JSON writes alpha colours in Qt's `#AARRGGBB` order
(`#1f78a5d2` is the hairline above).

**Light theme.** Every role exists in `default-light.json` too. All
light-mode values are AI-generated and not managed by humans.
`tests/theme_manager_test.cpp` checks that every canon token resolves in
both themes and that the About pairs it lists (link, button, card and
focus-ring colours) meet the `docs/a11y.md` contrast floors, as does a
destructive button's `color.canon.danger` text on `color.canon.control` and
`color.canon.nested` (4.5:1 in both themes). It also
checks the primary action on every brand-gradient stop: 4.5:1 in dark, and
the 3.0:1 recorded for light's accepted exception (see below). Unlike dark,
several light canon tokens (`ground`, `ink`, `muted`, `line`, `nested`, `control`,
`raised`, `onAccent`, `sparkHot`) alias the same grey and blue primitives
the base tokens use, so retuning the light primitives moves them too.

**Type and geometry stay as they are.** Inter for UI, DSEG7 for instrument
readouts; the 22 px standard control height of
[`applet-style-guide.md`](applet-style-guide.md) and the 52 px title bar.
The canon does not change control geometry.

## Building blocks

| You want | Use |
|---|---|
| A window in the canon (no title bar, 16 px rounded corners, ambient ground, round close button, drag to move, Escape or ⌘W / Ctrl+W to close) | `CanonWindow`; put content in `bodyWidget()` |
| A surface in the canon inside the main window: an applet, a panadapter, a canvas (the same ground, hairline and round close button, square corners) | `CanonApplet`, `CanonPan` or `CanonCanvas` from `gui/CanonSurface.h`; put content in `bodyWidget()` |
| A confirmation inside a canon window (instead of a `QMessageBox`) | `CanonPrompt` from `gui/CanonPrompt.h`: a small `CanonWindow` with a `color.accent.warning` eyebrow, the question in `ink`, and Cancel (secondary, the default) beside a confirm button named for the action, outlined in `color.accent.warning`. Return, Escape and the corner button decline; `exec()` returns `Accepted` only for the confirm button |
| A logo or avatar with a contrast ring and a cyan spark | `SparkRing` |
| A recognition control (gold spark around a button) | `SparkBorder` |
| The "AetherSDR" wordmark ("Aether" in ink, "SDR" in the gradient) | `BrandMark::paintWordmark` |
| A primary action | `color.brand.gradient` fill with `color.canon.onAccent` text. Dark clears 4.5:1 on every gradient stop (7.5–15.2:1). Light measures 3.7:1 and 3.3:1 at the middle and teal stops; that is accepted for About's OK per the RFC approval. Get a ruling before using it on another surface (#6239). `theme_manager_test` checks both |
| A secondary control | `color.canon.control` fill, `color.canon.lineHi` border, `color.canon.cyan` text; `color.canon.nested` + `color.canon.aqua` on hover |
| A card of label / value rows | `color.canon.nested` fill, `color.canon.line` border, 12 px radius; keys in `muted`, values in `inkSoft` |
| A check box or radio button | The canon indicators: `canonIndicatorRules()` from `gui/CanonIndicators.h`, appended to the window's sheet and applied with `applyCanonSheet()` so they follow a theme change. 18 px, `color.canon.control` fill and `lineHi` edge; a checked box is `cyan` with an `onAccent` tick, a selected radio a `cyan` ring with a centre dot; muted when disabled. Never a fill or ring alone: the operator must be able to see what is selected. They are painted images, because a stylesheet border can draw neither a tick nor a clean circle in a translucent hairline |
| Modem-chrome content (the AetherNR page, AetherRX/AetherTX's stage column) inside a canon window | `ModemChrome::styleSheet(scale, ModemChrome::Look::Canon)`: the same sheet in canon colours, with the canon indicators. The default `Look::Modem` is unchanged for the docked applets |
| Canon colours on content that other, non-canon surfaces share (AetherRX's AetherNR page is the docked applet's widget) | Put the window under the `canon` theme scope (`theme::setContainer(this, "canon/<name>")`): it remaps the base `color.background.*`, `color.text.*`, `color.border.*`, `color.accent*`, `color.knob.*` and `color.slider.*` tokens to the canon palette inside that window only. Painted code must use the widget-aware lookups (`color(this, …)`, `theme::withAlpha(this, …)`) to see it |

### `CanonWindow` is a deliberate exception to the dialog pattern

Canon windows are **frameless and translucent on every platform**. That is
a deliberate split from the main window, which follows the per-platform
policy in [`../architecture/window-chrome.md`](../architecture/window-chrome.md)
(#6198). A `CanonWindow` does not follow `View → Frameless Window` and is not
tracked by `trackPersistentDialog()`. It restores no saved geometry unless it
opts in with `setGeometryKey()`, as Network Diagnostics does.
[`dialog-patterns.md`](dialog-patterns.md) §"The exception: `CanonWindow`
windows" lists what it keeps (the `FramelessMoveHelper` drag, Escape and
⌘W, `WA_DeleteOnClose` plus a `QPointer` so a second open raises it).
Which windows the canon covers: short-lived, informational windows (About,
Remote Access, and the candidates listed on #6239, once the maintainer picks
them), and the tool windows the maintainer has moved to it (Updates, Waveforms,
Network Diagnostics, AetherRX, AetherTX, AetherModem, AetherMap, AetherGPS, SpotHub, FreeDV Reporter, AetherControl, the multiFLEX Dashboard, Radio Setup, TX Band Settings, Callsign Lookup, Connect to Radio, AGC-T Calibration, Icom RC-28 Button Mapping, FFTW Wisdom, MQTT Settings, Keyboard Shortcuts, Ulanzi Dial — Control Mapping, Net Scheduler, Memory Channels, Theme Editor, Support & Diagnostics, the Help guides, Runtime Monitor, What's New, Radio Health, Profile Manager, Import/Export Profiles, MIDI Controller Mapping, Settings Browser). Other tool and workspace dialogs keep
`PersistentDialog` and `FramelessWindowTitleBar` as `docs/agents/gui.md`
describes. For windows the canon covers,
`FramelessWindowTitleBar` is deprecated: those dialogs move to
`CanonWindow` one at a time, each in its own PR.

### `CanonApplet`, `CanonPan` and `CanonCanvas`: the canon inside the main window

Applets, panadapters and canvases live inside the main window's frame, so
they are not windows. They share one base, `CanonSurface`, which paints the
same ground as `CanonWindow` (`paintCanonGround()`: fill, blooms, fading
grid, `color.canon.lineHi` hairline) with **square corners**, and carries
the same round close button. What stays with `CanonWindow` is window
behavior: a surface does not move when dragged, and Escape and ⌘W / Ctrl+W
do not close it. Its close button only emits `closeRequested()`; the owner
decides what closing means and hides the button with
`setCloseButtonVisible(false)` where closing is not allowed, as the
container and panadapter title bars do today. Pick the class by what the
surface is, not by what it looks like today: the three are separate types
so each can grow its own chrome. Surfaces move to them one at a time, each
in its own PR.

The panadapter (`PanadapterApplet`) is the first `CanonPan`. The GPU
`SpectrumWidget` sits in its body unchanged (spectrum black, trace and
waterfall stay as they are) and runs to the top of the pan. The pan's
22 px canon header lies over the spectrum with a transparent background, so
the spectrum renders underneath it: the grip and slice title (in
`color.canon.ink`) at the left, and pop-out, maximize and close as 18 px
round canon buttons at the right, the close button moved there with
`placeCloseButtonIn()`. The empty middle belongs to the spectrum, so clicks
there tune as anywhere else; the grip, title and buttons keep their own
input (`PanadapterHeader`), so clicking them never tunes. `SpectrumWidget::setTopInset()` moves the
spectrum's own top-anchored controls (overlay menu and its panels, CW and
RIT/XIT marker labels, dBm arrows) below the header. The slice flags, the
marks drawn with them (VFO triangle, center-lock target, slice-link label)
and the top-right text (WNB, RF gain, propagation, MQTT values) stay at the
very top and ride over the header; `setTopRightReserve()` ends that text
left of the header's buttons when they show. The close button shows with more than one pan, and on a floating
pan. These rules are the pan's own; `CanonApplet` and `CanonCanvas` keep
the plain `CanonSurface` chrome.

### Motion

Two things move in the canon: the spark, and a picture of live audio (below).

The spark is a point of light circling a border, once every 7 s for the brand (cyan) and every 3 s for recognition
(gold). Sparks run only while visible, tick slowly while their window is not
exposed, and **hold still when the OS asks for reduced motion**
(`QAccessibilityHints::motionPreference`). Do not add other animation
without an RFC.

### Live pictures

A page that sets up an audio stage has one large live picture above its
controls that shows what the stage does to the audio (#8331). AetherTX's and AetherRX's
pages do; `StageView` (`src/gui/StageView.h`) is the base class.

- **Colors mean the same everywhere:** `color.canon.cyan` is what goes
  in, `color.canon.aqua` what comes out (cyan and mint in AetherSDR 2026, blue
  and light blue in 2027), gold a peak or what is held back, red over a limit. Gold is the
  `color.meter.gainReduction` pair, never `color.canon.sparkGold`.
- **Never color alone:** lamps fill, buttons carry a mark, and every picture
  describes itself to a screen reader (`spokenState()`).
- **Motion comes from the audio.** The pictures and the transmit power bar
  time themselves and do not use `MeterSmoother`. Trails and glides are left
  out when the OS asks for reduced motion.
- **Cost:** at most 30 frames a second, and only while visible.
- **Watching changes nothing:** reading a stage never alters its audio, and a
  test checks that.
- **Controls on these pages** come from the same set: `LightKnob`,
  `LightLevelMeter`, `LightLimiterButton` and `LightCombo`. `LightCombo` draws its own
  field and list, so the rule that a canon drop-down list sits on
  `color.canon.nested` (#6764) does not apply to it.
- **Terrain Analysis** uses the same pictures and controls. It has no audio:
  its motion is the way from one result to the next.
- **The rest of the app matches them on AetherSDR 2027.** `GlassControls` draws
  every `QComboBox`, `QCheckBox` and `QRadioButton` the same way, whatever its
  sheet says, so a new one needs nothing more. The one with focus has a ring.
  If a sheet colors a combo's text to say something, such as an unsent change,
  name that token in `glasscontrol::kCueInkProperty` too. A button names the key tokens
  with its own look as the fallback (`color.canon.key` or `color.tile.key`,
  `sizing.key.radius`, `style.keyWeight`), or takes its whole sheet from
  `keySheet()` in `GlassKeys.h`.

**The Updates window's** primary action (File → Update..., RFC #5304),
**Get AetherSDR x**, uses the brand gradient under the same accepted
light-theme exception as About's OK (#6239).

## Migrating a surface

The canon changes token *values*, not the theming mechanism. The base
tokens are shared aliases (`color.background.0` and
`color.background.app` both resolve to one primitive, which other tokens
use too), so **a base token cannot move one surface at a time**. The order
is fixed by the RFC's approval:

1. **Now:** surfaces use the `color.canon.*` group directly.
2. **One surface at a time, each in its own PR under an issue:** move that
   surface's widgets from the base tokens to `color.canon.*`.
3. **Once, at the end:** flip the base tokens to canon values in a single
   PR, after the surfaces have moved. **Repoint the tokens; never change a
   shared primitive.** `color.accent`'s primitive also feeds the spectrum
   trace and the RMS meter, which must not change, so the flip points
   each listed token at the canon value instead:

   | Base token | Becomes |
   |---|---|
   | `color.background.0` and `color.background.app` | ground |
   | `color.background.1` | control |
   | `color.text.primary` | ink-soft |
   | `color.text.secondary` | muted |
   | `color.border.subtle` / `strong` | hairline / emphasised line |
   | `color.accent` | cyan |
   | `color.accent.dim` | `#3aa7ff`, the brand gradient's first stop; the flip adds it as a dark primitive, with a light counterpart in `default-light.json` |

**A migration PR never changes a base token's value.** Slice colours, meter
zones, TX / RX / dynamics scopes and spectrum black stay exactly as users
know them.

Every migration keeps the colour-audit ratchet (`tools/audit_colours.py`)
flat or lower. The inventory of existing literals and the base-token set is
[`../theming/canonical-tokens.md`](../theming/canonical-tokens.md).

## See also

- [`theme-style-guide.md`](theme-style-guide.md) — the semantic state map
  and the no-new-literals rule (still binding).
- [`dialog-patterns.md`](dialog-patterns.md) — persistent dialogs, and the
  `CanonWindow` exception.
- [`../theming/canonical-tokens.md`](../theming/canonical-tokens.md) — the
  base-token inventory the migration works through.
- [`../a11y.md`](../a11y.md) — contrast floors and the colour-alone rule.
- RFC #6226 and its approval comment for the rulings behind this document.
