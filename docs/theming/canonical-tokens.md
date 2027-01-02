# Canonical token taxonomy for AetherSDR theming (RFC #3076 Phase 2)

This document fixes the design-system token set that the Phase 2
stylesheet migration converts every hardcoded colour to.  Generated
from `tools/audit_colours.py` output (3621 references across 524
unique colours) by clustering close variants into a smaller canonical
set.

> Writing new UI? The agent-facing rules for *using* these tokens —
> the semantic system-state map, the no-new-literals rule, and the
> add-a-token path for new UX — live in
> [`docs/style/theme-style-guide.md`](../style/theme-style-guide.md).
> This file is the migration inventory behind them.
>
> The **visual canon** — where these tokens' values are heading, the
> `color.canon.*` group, and the order surfaces migrate in — is
> [`docs/style/aethersdr-style-guide.md`](../style/aethersdr-style-guide.md)
> (RFC #6226).

## Methodology

The audit produced 524 unique colours.  Frequency distribution:

| Count bucket | Unique colours |
|---|---|
| Used 50+ times | 10 |
| Used 20-49 times | 25 |
| Used 10-19 times | 21 |
| Used 5-9 times | 62 |
| Used 2-4 times | 195 |
| Used exactly once | 211 |

**Canonicalisation rule:** every colour within ΔRGB ≤ ~24 of a canonical
token's hex value collapses onto that token.  In practice this means
that close variants — for instance `#1a2a3a`, `#203040`, `#1e2e3e`,
`#2a3a4a`, `#1a2230`, `#2a3744` are all "blue-grey panel mid-tier" —
become a single `color.background.1` token.  The post-migration UI
will have sub-perceptual visual differences (most variants differ by
1-3 RGB units, well below the eye's discrimination threshold at the
GUI's display brightness).

Result: **42 canonical tokens** covering ~95% of references.  The 211
single-use colours snap to the nearest canonical neighbour.

## Token set

### Backgrounds (6 tiers)

| Token | Canonical | Refs (collapses) |
|---|---|---|
| `color.background.0` | `#0a0e14` | `#0a0a14` (46), `#0a0a18` (40), `#08121d` (23), `#0e1b28` (23), `#0f0f1a` (84 — spectrum), `#1a1a2e` (24), `#0a1420` (19) ≈ 259 refs |
| `color.background.1` | `#1a2a3a` | `#1a2a3a` (182), `#203040` (131), `#204060` (40), `#243a4e` (30), `#1e2e3e` (26), `#2a3a4a` (26), `#2a3744` (18), `#1a2230` (18), `#2a4458` (22) ≈ 493 refs |
| `color.background.2` | `#304050` | `#304050` (142), `#205070` (45), `#506070` (43), `#404858` (16), `#1a3a5a` (17), `#0070c0` (27 — selected) ≈ 290 refs |
| `color.background.3` | `#506070` | raised surface — popups, dialog headers |
| `color.background.tx` | `#3a2a0e` | TX-active panel tint: `#3a2a0e` (22), `#4a3a1e` (13) ≈ 35 refs |
| `color.background.spectrum` | `#000000` | spectrum/oscilloscope: `#000000` (29) — pure black, distinct from background.0 because the spectrum has its own canvas |

### Text (4 tiers)

| Token | Canonical | Refs (collapses) |
|---|---|---|
| `color.text.primary` | `#e6f0fa` | `#c8d8e8` (369 — most-referenced colour in codebase), `#d7e7f2` (29), `#d7e4f2` (12), `#d4deea` (9), `#e0f0ff` (6), `#ffffff` (94 — high-emphasis) ≈ 519 refs |
| `color.text.secondary` | `#8ea8c0` | `#8aa8c0` (132), `#8090a0` (57), `#7f93a5` (30), `#8d99ad` (20), `#a0b0c0` (11), `#a0b4c8` (7) ≈ 257 refs |
| `color.text.label` | `#506070` | `#808080` (47), `#607080` (16), `#6a8090` (15) ≈ 78 refs — dimmed labels, axis text |
| `color.text.disabled` | `#3a4a5a` | currently overlaps with label tier; will surface a distinct tone in default-dark v2 for accessibility |

### Accents (cyan family)

| Token | Canonical | Refs (collapses) |
|---|---|---|
| `color.accent` | `#00b4d8` | `#00b4d8` (170) — primary brand cyan, untouched |
| `color.accent.bright` | `#00c8f0` | `#00c8f0` (20), `#00c8ff` (15) ≈ 35 refs — hover / focused states |
| `color.accent.dim` | `#0070c0` | `#0090e0` (35), `#0070c0` (27), `#008ba8` (13), `#4db8d4` (17) ≈ 92 refs — desaturated cyan for non-primary surfaces; canonical value matches the legacy `kBlueActive` checked-button fill so tokenised active states render identically to pre-refactor sites |

### Status accents

| Token | Canonical | Refs (collapses) |
|---|---|---|
| `color.accent.success` | `#4dd87a` | `#00ff88` (39), `#00a060` (25), `#66d19e` (15), `#00e060` (14), `#30d050` (14), `#006040` (25 — background variant) ≈ 132 refs |
| `color.accent.warning` | `#ffb84d` | `#f2c14e` (81), `#ffd070` (9), `#e8a540` (9), `#e8b977` (7), `#ff8c00` (6), `#ffff00` (8) ≈ 120 refs |
| `color.accent.danger` | `#ff4d4d` | `#ff4444` (12), `#ff4040` (11), `#ff6b6b` (10), `#c03030` (9), `#ff8080` (8) ≈ 50 refs |

Default Light's `color.accent.warning` is `#8a5200`, dark enough for warning text on
its light surfaces (#6765). Two scopes that draw a propagation reading's border keep
the lighter `#a85a00`, which clears 3:1 against the panel: `dialog/propDashboard` (the
HF Propagation Dashboard) and `canon/aetherMap/bandConditions` (AetherMap's band
conditions).

Surfaces that stay dark in Default Light keep `color.amber.500`: `spectrum/vfo` (the
VFO flag) and `spectrum/tnfPopup` (the notch hover popup). The flag's `DUP+` badge is a
fill under light text, so `spectrum/vfo/duplexBadge` uses `#8a5200`.

### SWR meter zones

| Token | Default dark | Default light | Purpose |
|---|---|---|---|
| `color.meter.swr.yellow` | `{color.yellow.500}` (`#e6d000`) | `{color.yellow.500}` (`#b5a000`) | TGXL SWR 1.5-2.0 zone |

The yellow primitive is distinct from the existing amber warning primitive:
the TGXL meter displays yellow and amber as adjacent zones, so aliasing both
to `color.amber.500` would erase their boundary.

### Borders

| Token | Canonical | Refs |
|---|---|---|
| `color.border.subtle` | `#1a2330` | hairline panel separators (~80 refs collapsed) |
| `color.border.strong` | `#2a3a4d` | container borders, focused outlines (~60 refs) |
| `color.border.accent` | `#00b4d8` | active / selected border highlight |
| `color.border.tx` | `#5a4a28` | TX-active border (matches `background.tx` family) |

### Title bar + brand (unified 52 px bar)

Added with the frameless-window chrome. The bar is the app's only title bar on
every platform, so it needs its own surface tokens rather than borrowing
`background.0` — the two used to be the same colour, which silently hid a 32 px
band of reserved-but-empty space above the old strip for as long as they matched.

| Token | Canonical (dark) | Refs |
|---|---|---|
| `color.networkQuality.excellent` | `#00cc66` | Excellent/Very Good network grade; light aliases `green.500` |
| `color.networkQuality.good` | `#00b4d8` | Good grade; light aliases `blue.500` |
| `color.networkQuality.fair` | `#cc9900` | Fair grade / 8 fps cap; light `#a85a00` |
| `color.networkQuality.poor` | `#cc3333` | Poor grade / 4 fps cap; light aliases `red.500` |
| `color.networkQuality.off` | `#8aa8c0` | Off or unknown network grade, both themes |
| `color.titlebar.background` | `#eb0d1624` | the 52 px bar's surface (0.92 alpha, pre-composited over `background.app` — the window is opaque) |
| `color.titlebar.border` | `#2978bee6` | 1 px rule under the bar (0.16 alpha) |
| `color.titlebar.tab.hover` | `#12ffffff` | inactive radio tab, hovered |
| `color.titlebar.tab.active.background` | `#1a00b4d8` | active radio tab fill |
| `color.titlebar.tab.active.border` | `#7300b4d8` | active radio tab border |
| `color.titlebar.status.connected` | `{color.green.500}` | radio-link dot: this client owns the session |
| `color.titlebar.status.available` | `{color.gray.500}` | radio-link dot: discovered, idle |
| `color.titlebar.status.inUse` | `{color.amber.500}` | radio-link dot: another station has it |
| `color.titlebar.menu.background` | `#eb0f0f1a` | application (☰) menu panels: `background.0` at 0.92 alpha over the see-through rounded menu window |
| `color.menu.glass`, `.edge`, `.ink`, `.selected`, `.separator` | AetherSDR 2027 only | the same menu panels as glass: fill (gradient, 0.98 alpha), outline, text, selected row (a gradient with cyan top and bottom edges) and divider. Right-click menus and button menus take them too (`GlassMenus.h`). Without them the ☰ menu uses `color.titlebar.menu.background`, and other menus keep their own look |
| `color.tile.*` | AetherSDR 2027 only, in the `applet` and `canon/applet` scopes | applets as glass: `clear` (see-through fill), `well` and `field` (recesses), `ink`, `inkSoft`, `muted`, `off`, `accent`, `line`, `lineHi`, an idle key (`key`, `keyInk`, `keyEdge`, `keyHover`), a lit one (`on`, `onInk`, `onEdge`) and a toggle (`toggle…`), and `good`, `warn` and `danger` keys with their `…Ink`, `…Edge` and `…Hover`. `good` is a switched-on key and blue on 2027; the green of a good state, such as a status label, is `ok`, `okInk` and `okEdge`. Name each with its flat color: `{{color.tile.key\|color.background.2}}` |
| `color.key.on`, `.onInk`, `.onEdge` | AetherSDR 2027 only | a switched-on key outside the applets: fill, text and edge. Other themes use the fallback in the sheet |
| `color.titlebar.otherTx.background` | `#ffffff` | "other station transmitting" badge fill, under `color.accent.danger` text |
| `color.titlebar.applet.glyph` | `#c8d8e8` | settings gear in an applet's title bar. The bar is light in Default Light, so its gear and connection light are dark there |
| `color.titlebar.applet.glyph.hover` | `#ffffff` | the gear, hovered |
| `color.titlebar.applet.glyph.disabled` | `#5ac8d8e8` | the gear while its device is offline |
| `color.titlebar.applet.link.direct` | `#4dd87a` | connection light in an applet's title bar: connected directly |
| `color.titlebar.applet.link.relayed` | `#ffb84d` | the connection light: relayed by the radio |
| `color.titlebar.applet.link.offline` | `#ff8080` | the connection light: no connection |
| `color.titlebar.caption.glyph` | `{color.gray.400}` | window-control glyph, at rest |
| `color.titlebar.caption.glyph.hover` | `{color.gray.50}` | window-control glyph, hovered |
| `color.titlebar.caption.hover` | `#14ffffff` | window-control hover wash |
| `color.titlebar.caption.close.hover` | `#c42b1c` | close control hover fill |
| `color.titlebar.caption.close.glyph` | `#ffffff` | close glyph on that fill |
| `color.titlebar.caption.semantic.close` | `#ff5f57` | macOS close light and Linux close-chip hover |
| `color.titlebar.caption.semantic.minimize` | `#febc2e` | macOS minimize light and Linux minimize-chip hover |
| `color.titlebar.caption.semantic.maximize` | `#28c840` | macOS zoom light and Linux maximize-chip hover |
| `color.titlebar.caption.semantic.inactive` | `#565a60` | inactive macOS traffic-light cluster |
| `color.titlebar.caption.semantic.glyph` | `#a0000000` | dark glyph on semantic caption fills |
| `color.brand.wordmark` | `#eaf2fb` | the "Aether" half of the wordmark |
| `color.brand.gradient` | linear 100° | the "SDR" half (`#3aa7ff → #5de3ff → #8ef7e6`) |

The `status.*` triple is a **redundant** encoding: every radio tab also spells
its state out in words, on the rendered status line and in its accessible name.
Nothing in the bar may depend on the dot's colour alone (WCAG 1.4.1).

The traffic-light / caption-chip fills retain the platform semantic values in
both bundled themes, but still resolve through tokens so custom and future light
themes can preserve contrast without bypassing the theme system.

### Accessory status indicators

The TGXL, PGXL and KPA500 status-bar labels use these foregrounds on
`color.background.0`. STANDBY uses `color.accessory.key.standby.foreground`;
fault and TX use `color.accent.danger`, and off or unknown uses
`color.text.secondary`.

| Token | Dark | Light |
|---|---|---|
| `color.accessory.indicator.operate.foreground` | `#00e060` | `#007030` |
| `color.accessory.indicator.bypass.foreground` | `#e0a000` | `#6a3f00` |

### Meter colours (specialised — paint code only)

| Token | Canonical | Refs |
|---|---|---|
| `color.meter.crst` | `#ff4d4d` | crest factor peak indicator |
| `color.meter.rms` | `#00b4d8` | RMS bar fill |
| `color.meter.thresh` | `#ffb84d` | threshold marker |
| `color.meter.peak` | `#e6f0fa` | peak-hold tick |
| `color.meter.gainReduction` | `#f2c14e` | GR meter bar |
| `color.meter.gainReductionText` | `#f2c14e` | Gold numbers and lamp text; darker than the bar in the light theme so it reads at 4.5:1 |
| `color.meter.bar.fill` | `#405060` | meter bar inactive fill (~31 refs) |

### CW decoder confidence (specialised — paint code only)

DeepFist letters, by cost = 1 − the model's posterior (< 0.15 / < 0.35 / < 0.60 / else). Light values are at least
4.5 : 1 on `color.background.0`.

| Token | Dark | Light |
|---|---|---|
| `color.cw.confidence.high` | `#00ff88` | `{color.green.500}` (`#1a8040`) |
| `color.cw.confidence.medium` | `#e0e040` | `#737313` |
| `color.cw.confidence.fair` | `#ff9020` | `#ae5700` |
| `color.cw.confidence.low` | `#ff4040` | `{color.red.500}` (`#c02020`) |

### Log highlighting (specialised — paint code only)

`LogSyntaxHighlighter`, shared by the Runtime Monitor and Network Diagnostics
log viewers, colors each line part with this group (maintainer ruling on #7037).
Every value is at least 4.5 : 1 on `color.canon.nested`, the ground both log
panes draw on, in both bundled themes; `theme_manager_test` holds that floor.
Debug levels share `time`. `color.canon.category.*` stays marks-only.

| Token | Dark | Light | Paints |
|---|---|---|---|
| `color.log.time` | `#8598b4` | `{color.gray.100}` (`#506070`) | timestamps, DBG |
| `color.log.category` | `#eaf2fb` | `{color.gray.50}` (`#1a2a3a`) | category name (bold) |
| `color.log.info` | `#5de3ff` | `#005f85` | INF |
| `color.log.protocol` | `#c4a1ff` | `#6a3fc8` | protocol terms |
| `color.log.warning` | `#f0a35e` | `#914d00` | WRN |
| `color.log.critical` | `#fca5a5` | `#aa3449` | CRT, FTL |
| `color.log.number` | `#7bf2dc` | `#0c6b5e` | numbers |

### Spectrum / waterfall (specialised — paint code only)

| Token | Canonical | Notes |
|---|---|---|
| `color.spectrum.trace` | `#00b4d8` | live FFT trace |
| `color.spectrum.peakHold` | `#ffb84d` | the Mini-Pan's Peak Hold line (`MiniPanScope`). **RESERVED on the panadapter.** See the note below |
| `color.spectrum.average` | `#8ea8c0` | **RESERVED — nothing paints this.** See the note below |
| `color.spectrum.grid` | `#1a2330` | dB/frequency grid lines |
| `color.waterfall.colormap.*` | (gradient family — Phase 2 gradient support) | the RF colormap presets: `.default`, `.grayscale`, `.blueGreen`, `.fire`, `.plasma`, `.purple`, `.glacier`. One linear gradient per `WfColorScheme` enumerator; the Display ▸ Scheme selector is generated from that enum. `.glacier` is the only preset whose `at: 0.00` stop is not `#000000` — cleared waterfall pixels take `waterfallFloorRgb()` (the `t=0` colour) rather than black so its deep-blue floor is continuous |
| `color.spectrum.zoomButton.disabled.background` | `#5a0f0f1a` | disabled state of the waterfall zoom / band-segment buttons |
| `color.spectrum.zoomButton.disabled.border` | `#5a304050` | as above, border |
| `color.spectrum.zoomButton.disabled.text` | `#8c90a0b0` | as above, glyph |

#### `color.spectrum.peakHold` and `color.spectrum.average` are RESERVED on the panadapter

The maintainer ruled on #8242 that the Mini-Pan's Peak Hold line may paint
`peakHold`. That covers `MiniPanScope` only: the panadapter still paints neither
token, and nothing paints `average`. They are defined under `color.spectrum` in
`resources/themes/default-dark.json` and `default-light.json`, emitted into
`src/core/ThemeSeedGenerated.cpp` by `tools/gen_theme_seed.py`, and listed in
`SpectrumWidget`'s `declareWidgetTokens()` call so an Inspect-mode click on the
panadapter produces a hit-list. On the panadapter that is every occurrence: no
painter, no shader UBO and no `ThemeManager::color()` lookup resolves either one.

Both entered in #3080 as 2 of 51 tokens generated wholesale under theming RFC
#3076, which locked the token vocabulary and assumed each overlay as a region to
colour — it never proposed building one. The only design work is @ten9876's
2026-03-29 decomposition of #333 (item 4, *FFT Peak Hold / Max Hold*),
explicitly deferred to community interest. Painting either anywhere else needs an
approved RFC first (GOVERNANCE.md: *"Any change to **visual design**"*); #5561, which ruled on
the existing trace's line width, is the bar.

**`peakHold`** — there is no peak-hold overlay on the panadapter: no hold state,
no draw pass, no control. (`SMeterWidget` draws a peak-hold line, but that is a
different surface with its own `color.meter.*` tokens. The Mini-Pan's is the one
above.)

**`average`** — no backend draws a *separate* averaged trace, which is what this
token was for. Do not read that as "there is no averaging": there is, in three
places that are not this token.

- **The live trace is client-smoothed, unless the backend already averaged.**
  `SpectrumWidget::updateSpectrum` runs `m_smoothed[i] = SMOOTH_ALPHA * bins[i]
  + (1 - SMOOTH_ALPHA) * m_smoothed[i]` at `SMOOTH_ALPHA = 0.35f`, except when
  `m_clientFftSmoothing` is off: then `m_smoothed` copies the frame straight
  through. `MainWindow` turns that flag off while connected if
  `RadioCapabilities::backendPanAveraging` is set, so the widget does not
  average a second time. Today ANAN and HL2 set that capability. That paint does
  not use `color.spectrum.trace` either — `SpectrumWidget` draws the trace in
  `m_fftFillColor` / `m_fftLineColor`, which are operator settings rather than
  tokens. `color.spectrum.trace` is resolved only by `BandscopeDialog` and, as
  a fallback, by `MiniPanScope`.
- **`SpectrumWidget::setFftAverage` stores a number no render path reads.** It
  is not an unused member — two snapshots and the overlay-menu sync read it
  (@ten9876's correction on #5678). On a raw-spectrum backend
  `RadioModel::requestPanAverage` applies it in the `shapesDisplayRatesLocally()`
  branch: ANAN turns it into WDSP analyzer averaging TIME
  (`AnanBackend::setPanAverage`, steps of `kMsPerAverageStep`). HL2 and RTL do
  not override `setPanAverage()`, so the slider still does not average their
  spectra.
- **On Flex the averaging is the radio's.** The same function sends
  `display pan set <pan> average=<n>` and the Flex display engine applies it, so
  the bins that arrive are already averaged and those are what is drawn.

Where client-side averaging should live for the backends that still do none
(HL2, RTL), and in which domain, is still open — see #5782 and #5794.

The three `zoomButton.disabled.*` tokens are the exception to this section's
"paint code only" heading — they are consumed from a QSS template through
`ThemeManager::applyStyleSheet()`, not from a painter.

These tokens use the enabled colours at reduced opacity against the widget's
own dark backdrop. Both bundled themes carry the same values to preserve that
dimming, while theme authors can override each role.

Store translucent values in canonical `#AARRGGBB` format so `QColor` and the
Theme Editor can read them and restore their factory values. The stylesheet
resolver converts that storage format to `rgba()` before applying QSS; raw
`rgba()` token values would bypass the editor's colour and Reset paths.

The AetherRX/AetherTX footer toggles use
`color.toggle.footer.{warning,danger,success}.background.{checked,hover}`.
The checked and hover fills have alpha `2d` and `46` respectively, and use
the amber, red and green accent RGB values. Both bundled themes define all
six tokens so the footer stays editable and follows theme changes.

### Hardware-display colours (specialised — paint code only)

| Token | Canonical | Notes |
|---|---|---|
| `color.spe.lcd.background` | `#102010` | SPE Expert LCD glass background |
| `color.spe.lcd.foreground` | `#d6f5d6` | illuminated SPE Expert LCD pixel |
| `color.spe.lcd.dim` | `#3a553a` | waiting-for-display text |
| `color.spe.lcd.bezel` | `#222822` | SPE Expert LCD bezel |

### QR codes (specialised — paint code only)

The same in every theme on purpose: phone cameras read a QR code reliably only
as dark modules on a light ground, with a light quiet zone around it, so the
code must not follow a dark theme's inversion.

| Token | Canonical | Use |
|---|---|---|
| `color.qr.dark` | `#000000` | QR code modules (Remote Access sign-in) |
| `color.qr.light` | `#ffffff` | QR code ground and quiet zone |

### AetherSDR 2027 chrome (`style.chrome`, `color.titlebar.*`, `color.statusbar.*`, `color.appletHeader.*`, `color.brand.*`)

Themes set `style.chrome` to `"2027"` to opt into the Canon Light window chrome
and glass VFO flags, or `"2026"` for the classic flat dark chrome. Every bundled
theme defines these tokens so custom themes derived from any base stay complete.

| Token group | Role |
|---|---|
| `style.chrome` | `"2027"` for Canon Light chrome, glass VFO flags, a smooth lit 3D panadapter surface and Canon light default meter faces; `"2026"` for classic flat chrome |
| `color.titlebar.gradientTop`, `.gradientBottom` | main title bar vertical obsidian backdrop gradient |
| `color.titlebar.bloomBrand`, `.bloomTab`, `.bloomTx` | ambient radial blooms behind the brand mark, active radio tab, and while transmitting |
| `color.titlebar.waveCore`, `.waveHalo`, `.waveTxCore`, `.waveTxHalo` | 5% dual-wave RF ribbon drifting in the title bar drag gutter (RX and TX) |
| `color.titlebar.causticEdge`, `.causticEdgePeak`, `.causticEdgeTx`, `.causticEdgeTxPeak` | 1 px caustic bottom hairline peaking beneath the active radio tab |
| `color.titlebar.tab.active.{top,bottom,innerGlow,topGlint,rimStart,rimMid,rimEnd}` | active radio tab glass fill, internal lower caustic bounce, 1 px top catchlight and directional rim |
| `color.statusbar.{gradientTop,gradientBottom}` | main footer vertical obsidian-mirror backdrop |
| `color.statusbar.{horizonCore,horizonOuter,horizonTxCore,horizonTxOuter}` | elliptical horizon spotlight anchored behind the station callsign |
| `color.statusbar.{causticEdge,causticEdgePeak,causticEdgeTx,causticEdgeTxPeak}` | 1 px top caustic hairline peaking above the station callsign |
| `color.appletHeader.{gradientTop,gradientMid,gradientBottom,hoverTop,hoverMid,hoverBottom,bloom}` | Frosted Obsidian 3-stop sheen and cobalt bloom for docked applets and frameless pop-out window frames |
| `color.appletHeader.{topLineStart,topLineMid,topLineEnd,bottomLine}` | 1 px top specular rim and bottom rail separator on applet and pop-out headers |
| `color.appletHeader.{title,titleHover,grip,gripHover,icon,iconHover,iconHoverBg,pinChecked}` | header title, painted 2×3 grip dots, vector action icons, hover pills and pin state |
| `color.brand.{wavePrimary,waveSecondary,peakGlow,waveGlow,sdrGlow,causticGradient}` | dual-wave emblem and its glows, and the `"SDR"` wordmark gradient and glow on 2027; transmitting uses the `color.titlebar.*Tx*` tokens |

### VFO flag (`color.vfoFlag.*`)

The glass flag, drawn when a theme sets `style.chrome` to `2027`. The panadapter's
button strip and its panels use the same tokens (`PanMenuGlass.cpp`). Other themes
carry the tokens so a derived theme can use them, but paint the flat flag.

| Token | Role |
|---|---|
| `color.vfoFlag.glassTop`, `.glassMid`, `.glassBottom` | the pane, top to bottom. Translucent, so the panadapter shows through |
| `color.vfoFlag.chromeHigh`, `.chromeMid`, `.chromeLow`, `.chromeHorizon` | the rim, and the beads beside the flag |
| `color.vfoFlag.light`, `.lightHot` | the light inside the glass, which follows the received signal, and its hottest point. `.lightHot` also colors the glint on the 2027 theme's 3D surface |
| `color.vfoFlag.over` | the meter past S9 |
| `color.vfoFlag.tx`, `.txHot` | the same light while transmitting |
| `color.vfoFlag.wellTop`, `.wellBottom` | the recess behind the frequency, and small readouts |
| `color.vfoFlag.digitTop`, `.digitMid`, `.digitBottom`, `.digitGhost` | lit segments, top to bottom, and the unlit ones |
| `color.vfoFlag.ink`, `.inkDim`, `.inkHot` | text at rest, quiet, and on a lit button |
| `color.vfoFlag.glint`, `.shade` | reflections on the glass, and the dark beneath them |
| `color.vfoFlag.line`, `.lineDim` | edges at rest and when unavailable |
| `color.vfoFlag.rxAntenna`, `.txAntenna` | antenna names |
| `color.vfoFlag.txGem`, `.txGemHot` | the TX badge, assigned and on the air |
| `color.vfoFlag.tabLine`, `.tabOnLine`, `.tabOnInk` | the open tab, and a closed DSP tab with something running |
| `color.vfoFlag.key`, `.keyHover`, `.keyOff` | a button at rest (gradient), hovered and unavailable |
| `color.vfoFlag.keyGreen`, `.keyBlue`, `.keyAmber`, `.keyRed` | a lit button (gradients). On AetherSDR 2027 the green and blue keys are both AetherTX's blue. `.keyGreenEdge`, `.keyAmberEdge` and `.keyRedEdge` are their edges, and `.keyAmberInk` the text on amber |
| `color.vfoFlag.pill` | the frequency beside a collapsed flag (gradient) |

### Clear Obsidian glass (scopes `canon`, `dialog`, `canon/aetherTx`)

A window is a pane of Clear Obsidian glass where its scope defines the tokens
below. AetherSDR 2027 defines them, with a sapphire palette, for every canon
window (`canon`) and every older dialog (`dialog`); both scopes alias the
`color.obsidian.*` primitives, so a color is written once. Default Light defines
the glass for AetherTX alone (`canon/aetherTx`) and keeps its canon colors.
AetherSDR 2026 has none of them. They are never defined in the root scope, which
the panadapter and applets use. A style sheet names them with a fallback,
`{{color.canon.key|color.canon.nested}}`, so a theme without them is unchanged.
Message boxes, text prompts and other plain `QDialog`s are dressed from the
`dialog` scope as they open (`GlassPopups`), so they need no style of their own.

| Token | Role |
|---|---|
| `color.canon.glass.top`, `.mid`, `.bottom` | the pane, top to bottom. `glass.top` is what turns the glass on |
| `color.canon.glass.light` | the light rising from the foot of the pane |
| `color.canon.glass.glint`, `.rim` | the catchlight along the top edge and on a recess's lower lip, and the 1 px outline |
| `color.canon.glass.clear` | fully clear: a body or content area that lets the pane behind it show |
| `color.canon.key`, `.keyOn` | a button or drop-down at rest, and switched on (gradients) |
| `color.canon.keyInk` | the label of a button at rest |
| `color.canon.keyOnInk` | the label of a switched-on button, where cyan is too dark for `.keyOn` |
| `color.canon.keyOnDark` | a switched-on button with a red or amber label (gradient) |
| `color.canon.keyLit` | the selected AetherVoice mode (gradient) |
| `color.canon.tabOn` | the selected stage (gradient) |
| `color.canon.keyTop`, `.keyBottom` | the two ends of a plain button, for a fill that cannot be `.key` |
| `color.canon.keyEdge` | the edge of an AetherVoice mode button |
| `color.canon.wave`, `.waveRms` | the waveform, until the operator picks a spectrum color, and its average |

AetherRX and Terrain Analysis have the same glass in Default Light, in the
scopes `canon/aetherRx` and `canon/terrainAnalysis`.

### KDE themes (RFC #8394)

`kdeThemeDocument()` in `src/core/KdeThemeDocument.cpp` builds these themes from a KDE color scheme when they load. It also defines `color.tile.*`, `color.canon.key*` and `color.menu.*`, which stylesheets otherwise replace with a fixed dark color. Only KDE themes define the tokens below; name each with the color the built-in themes use, such as `{{color.status.off|#404858}}`. Where AetherSDR 2027 has a glass color of its own, name all three: `{{color.decode.ground|color.tile.clear|color.background.0}}`.

| Token | Use |
|---|---|
| `color.tx.solid`, `.solidInk` | the transmit indicator: always our red with white text |
| `color.status.on`, `.off`, `.unavailable` | a word in the status bar that is on, off or can't be used |
| `color.status.value`, `.good`, `.warning`, `.danger`, `.separator` | status bar readings and the dots between them |
| `color.canon.tabOnInk` | text on `color.canon.tabOn` |
| `color.flag.badge` | an unlit badge on the VFO flag |
| `color.glyph` | icons and labels an applet paints itself; read it with `tileglass::glyph()`, and pass fixed curve and level colors through `tileglass::signal()` |
| `color.key.ground`, `.hover`, `.edge`, `.ink`, `.inkSoft`, `.selected` | small keys and lists that are a fixed dark color in the built-in themes |
| `color.decode.ground`, `.ink`, `.own` | the CW and RTTY decoder panes, dark in every theme |

#### Plasma Styles: artwork on standard controls

While a Plasma Style is active, `ThemeManager` passes every stylesheet through `plasmaSheet()` (`src/gui/PlasmaSheet.cpp`) before it resolves the tokens. That takes the borders and fills off standard Qt controls, so Qt asks `PlasmaStyle` to draw them from the theme's SVG artwork. Built-in themes and color schemes never go through it. When you write a stylesheet:

- Set it with `ThemeManager::applyStyleSheet()`. A sheet set with `setStyleSheet()` keeps hiding the artwork.
- Name a fill that carries a meaning with a status token, such as `color.tile.good`, `color.tile.warn` or `color.tile.danger`. It survives as a tint. Any other fill on a control is taken as decoration and dropped. So is a fixed color, unless it is clearly green, amber or red, or is a slice's color.
- A button with `border: none` and no fill stays bare. A button with a fixed fill and no text `color` is taken for a color swatch and left alone.
- Anything inside `SpectrumWidget`, `VfoWidget` or `SpectrumOverlayMenu` keeps our own look.

#### Plasma Styles: panels behind applets and windows

If a style has panel artwork (`dialogs/background`), `PlasmaPanel` draws it behind each applet and a backdrop behind the whole rail. For these styles `color.tile.clear` is transparent in the `applet` and `canon/applet` scopes, so give an applet's ground `{{color.tile.clear|…}}` and never a solid color, or the panel is hidden. `PlasmaPanel` measures its own drawing and covers it with the window color until `color.text.primary`, `color.text.secondary` and `color.accent` reach 4.5:1. Other text on an applet needs one of those, or a check of its own.

`paintCanonGround()` hands the ground of every `CanonWindow`, `CanonSurface` and `GlassGround` to the same code, through `CanonGround`. A window of ours therefore needs nothing of its own. A widget that keeps a painted ground must drop it on `CanonGround::changed()`, which fires when the operator moves the transparency slider. `color.tile.clear` is transparent in the `dialog` scope too, and solid again in the few `applet/…` scopes with no panel under them (`showPanelArtwork()` in `KdeThemeDocument.cpp`).

The title bar and the status bar are drawn from `widgets/panel-background`, and the strip behind an applet's or a window's title from `widgets/plasmoidheading`. The bars ask for both through `HeaderArtwork`. On the two main bars the same check also covers the `color.status.*` and `color.networkQuality.*` signals; a new text color there must join `signalInks()` in `PlasmaPanel.cpp`. `color.status.grip` is the ground of the main window's size grip. Only styles with panels define it.

A list row selected with `color.accent` takes its text from `{{color.list.selectedInk|palette(highlighted-text)}}`. Only KDE themes define that token.

### Slice indicators

| Token | Canonical | Notes |
|---|---|---|
| `color.slice.a`–`color.slice.h` | TBD per slice | one per slice letter; current code uses scattered per-slice colours that need a consolidated palette |
| `color.slice.tx` | `#ff4d4d` | active-TX slice highlight |

### Font tokens

| Token | Value | Notes |
|---|---|---|
| `font.family.ui` | `Inter` | |
| `font.family.mono` | `monospace` | |
| `font.family.segment7` | `DSEG7 Modern` | bundled (SIL OFL 1.1) via `third_party/dseg/`; all six weights loaded at startup from `:/fonts/DSEG7Modern-*.ttf` |
| `font.family.segment14` | `DSEG14 Modern` | bundled (SIL OFL 1.1) via `third_party/dseg/`; all six weights loaded at startup from `:/fonts/DSEG14Modern-*.ttf` |
| `font.family.weather` | `DSEGWeather` | bundled (SIL OFL 1.1) via `third_party/dseg/DSEGWeather/`; icon font keyed off ASCII letters. |
| `font.family.freq` | `DSEG7 Modern` | widget-class token — `VfoWidget` + `RxApplet` frequency labels read this so the operator can swap font families across both surfaces with one pick in the Theme Editor.  Defaults to `DSEG7 Modern` so a fresh install gets the segment look out of the box; reset to `Inter` or `monospace` for a plain proportional / fixed look. |
| `font.family.temp` | `DSEG7 Modern` | widget-class token — temperature readouts (band-conditions / propagation surfaces, future temperature widgets) read this so the operator can theme them independently from `font.family.freq`.  Same default as `freq` for visual consistency on a fresh install. |
| `font.size.tiny` | 9 | |
| `font.size.small` | 10 | |
| `font.size.normal` | 12 | |
| `font.size.large` | 14 | |

### Sizing tokens (unchanged from Phase 1 seed)

| Token | Value |
|---|---|
| `sizing.panel.padding` | 4 |
| `sizing.panel.spacing` | 4 |
| `sizing.panel.cornerRadius` | 4 |
| `sizing.border.subtle` | 1 |
| `sizing.border.strong` | 2 |
| `sizing.key.radius` | 6, AetherSDR 2027 only. A button rule names it as `{{sizing.key.radius\|3}}px`, with its own corner as the fallback |
| `style.keyWeight` | `"600"`, AetherSDR 2027 only. The weight of a button's label, as `{{style.keyWeight\|400}}` |

## Token count summary

- Backgrounds: **6**
- Text: **4**
- Accents: **6** (3 cyan family + 3 status)
- Borders: **4**
- Title bar + brand: **20** (19 scalar + 1 gradient)
- Meters: **6**
- Spectrum / waterfall: **5** (4 scalar + 1 gradient)
- Slice: **9** (A–H + TX)
- Font: **6**
- Sizing: **5**

**Total: 71 tokens** — still inside the 50-80 envelope from the RFC.
(51 at the Phase 1 migration; +20 for the unified title bar and brand mark.)

## Migration risks

- **Pure black for spectrum** (`color.background.spectrum = #000000`) is intentionally distinct from `color.background.0 = #0a0e14`.  Spectrum widgets paint a pure-black canvas for maximum contrast against the trace; collapsing them onto background.0 would make the spectrum harder to read.  Keep separate.
- **Warning family is wide** (`#f2c14e` to `#ffff00` to `#ff8c00`).  The canonical `#ffb84d` is a middle.  Sites using `#ffff00` (pure yellow) will shift visibly.  Audit those specific sites before conversion — if the visual change is unacceptable, add a `color.accent.warning.bright` token.
- **`color.text.disabled` currently overlaps with `color.text.label`** in the existing codebase (both are around #506070-ish).  Migration introduces a distinct token even though they look identical today, so Phase 4's Light theme can give them different contrast values without breaking the dark theme.
- **Per-slice colours need a separate small audit** before locking the slice taxonomy — current code has them scattered across SliceLabel, SliceModel, indicator paint code.

## Acceptance criteria for the migration

- All ~3621 colour references replaced with a canonical token lookup
- `default-dark.json` expanded from 24 to ~51 tokens
- Default Dark UI runs side-by-side with v26.5.3 and shows no perceptible visual diff except for the documented intentional shifts (warning bright yellow → middle yellow, etc.)
- Audit re-run on post-migration `src/` shows 0 hardcoded colours (or only documented exemptions like resource files)

## Next steps

1. **Lock the taxonomy** — review this doc, edits, agreement
2. **Expand `default-dark.json`** with the 51 tokens
3. **Pilot conversion on one shared stylesheet** — pick `src/gui/SliceLabel.h` or `src/gui/CommonStyles.h` to validate the mechanical conversion process
4. **Mass conversion in batches** — file-by-file, with diff-screenshot review
5. **Resolver records widget→token reverse-map** as conversions land (feeds Phase 5 inspector)

## Optional dark basemap palette

`color.map.darkBackground` and `color.map.darkDetail` are the endpoints of the
PSK Reporter dark-map luminance ramp. Both bundled themes use the same dark
cartographic palette; selecting the light app theme does not turn an explicitly
enabled dark map light. These tokens affect only basemap images, not data
overlays, attribution, or window chrome.

## Path forecast

AetherMap's path forecast has three tokens. `color.map.forecast.ramp` is a linear
gradient from no chance (0) to a chance of 60 percent or more (1); the map, the
table, and the legend share it. The alpha of each stop is how much of the map
shows through, so the low end stays clear or faint. `color.map.forecast.route` is
the dotted path to the destination and `color.map.forecast.destination` the ring
around it; `color.background.0` outlines both.

### Waterfall time markers

`color.waterfall.timeMarker.foreground` is the pale gray-blue foreground for
UTC row annotations. Lines use 55% of its opacity; timestamp text uses its full
opacity. `color.waterfall.timeMarker.background` provides a compact translucent
dark text backing. Both bundled themes retain the same colors because waterfall
signal palettes do not invert when application chrome changes theme. These
annotations are independent of RX/TX, warning, and selection colors.
