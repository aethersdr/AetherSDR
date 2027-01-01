// GENERATED FILE — DO NOT EDIT.
//
// Regenerate with:  python tools/gen_theme_seed.py
// Source of truth:  resources/themes/default-dark.json
//
// ThemeManager::seedBuiltinDefaults() used to be a hand-maintained copy of
// that JSON. It drifted (9 tokens) and was incomplete (24 tokens never
// seeded at all, resolving TRANSPARENT on themes that predate them) — see
// #3184. Generating it makes the resource authoritative by construction.
//
// `{primitive}` aliases are resolved to concrete values here on purpose: the
// seed runs before any primitives palette exists, and older user themes have
// no primitives section at all.

#include "ThemeManager.h"

#include <QColor>
#include <QPointF>
#include <QVariant>

namespace AetherSDR {

void ThemeManager::seedGeneratedDefaults()
{
    m_tokens.insert("color.accent", QString("#00b4d8"));
    m_tokens.insert("color.accent.bright", QString("#00c8f0"));
    m_tokens.insert("color.accent.danger", QString("#ff4d4d"));
    m_tokens.insert("color.accent.dim", QString("#0070c0"));
    m_tokens.insert("color.accent.offline", QString("#ff7a1a"));
    m_tokens.insert("color.accent.success", QString("#4dd87a"));
    m_tokens.insert("color.accent.warning", QString("#ffb84d"));
    m_tokens.insert("color.accessory.dial.face", QString("#0070c0"));
    m_tokens.insert("color.accessory.dial.needle", QString("#e6f0fa"));
    m_tokens.insert("color.accessory.dial.rim", QString("#3a4a5a"));
    m_tokens.insert("color.accessory.indicator.bypass.foreground", QString("#e0a000"));
    m_tokens.insert("color.accessory.indicator.operate.foreground", QString("#00e060"));
    m_tokens.insert("color.accessory.key.bypass.background", QString("#8a6000"));
    m_tokens.insert("color.accessory.key.bypass.foreground", QString("#ffd9a0"));
    m_tokens.insert("color.accessory.key.meffa.active.background", QString("#006030"));
    m_tokens.insert("color.accessory.key.meffa.active.border", QString("#008040"));
    m_tokens.insert("color.accessory.key.meffa.active.foreground", QString("#e6f0fa"));
    m_tokens.insert("color.accessory.key.meffa.active.hover", QString("#007040"));
    m_tokens.insert("color.accessory.key.meffa.standby.foreground", QString("#008040"));
    m_tokens.insert("color.accessory.key.standby.background", QString("#5a3a0a"));
    m_tokens.insert("color.accessory.key.standby.foreground", QString("#ffb84d"));
    m_tokens.insert("color.appletHeader.bloom", QString("#00000000"));
    m_tokens.insert("color.appletHeader.bottomLine", QString("#ff0a1a28"));
    m_tokens.insert("color.appletHeader.gradientBottom", QString("#1e2e3e"));
    m_tokens.insert("color.appletHeader.gradientMid", QString("#384e68"));
    m_tokens.insert("color.appletHeader.gradientTop", QString("#5a7494"));
    m_tokens.insert("color.appletHeader.grip", QString("#8ea8c0"));
    m_tokens.insert("color.appletHeader.gripHover", QString("#e0ecf4"));
    m_tokens.insert("color.appletHeader.hoverBottom", QString("#233446"));
    m_tokens.insert("color.appletHeader.hoverMid", QString("#3f5773"));
    m_tokens.insert("color.appletHeader.hoverTop", QString("#627d9e"));
    m_tokens.insert("color.appletHeader.icon", QString("#c8d8e8"));
    m_tokens.insert("color.appletHeader.iconHover", QString("#ffffff"));
    m_tokens.insert("color.appletHeader.iconHoverBg", QString("#1cffffff"));
    m_tokens.insert("color.appletHeader.pinChecked", QString("#ffd166"));
    m_tokens.insert("color.appletHeader.title", QString("#e0ecf4"));
    m_tokens.insert("color.appletHeader.titleHover", QString("#ffffff"));
    m_tokens.insert("color.appletHeader.topLineEnd", QString("#00000000"));
    m_tokens.insert("color.appletHeader.topLineMid", QString("#00000000"));
    m_tokens.insert("color.appletHeader.topLineStart", QString("#00000000"));
    m_tokens.insert("color.background.0", QString("#0f0f1a"));
    m_tokens.insert("color.background.1", QString("#1a2a3a"));
    m_tokens.insert("color.background.2", QString("#304050"));
    m_tokens.insert("color.background.3", QString("#506070"));
    m_tokens.insert("color.background.app", QString("#0f0f1a"));
    m_tokens.insert("color.background.spectrum", QString("#000000"));
    m_tokens.insert("color.background.success", QString("#006040"));
    m_tokens.insert("color.background.tx", QString("#3a2a0e"));
    m_tokens.insert("color.background.warning", QString("#5a3a0a"));
    m_tokens.insert("color.border.accent", QString("#00b4d8"));
    m_tokens.insert("color.border.strong", QString("#2a3a4d"));
    m_tokens.insert("color.border.subtle", QString("#1a2330"));
    m_tokens.insert("color.border.tx", QString("#5a4a28"));
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 100.0;
        g.stops.append({0.0, QColor("#1f7cff")});
        g.stops.append({0.55, QColor("#4dbbff")});
        g.stops.append({1.0, QColor("#8ef2ff")});
        m_tokens.insert("color.brand.causticGradient", QVariant::fromValue(g));
    }
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 100.0;
        g.stops.append({0.0, QColor("#3aa7ff")});
        g.stops.append({0.42, QColor("#5de3ff")});
        g.stops.append({1.0, QColor("#8ef7e6")});
        m_tokens.insert("color.brand.gradient", QVariant::fromValue(g));
    }
    m_tokens.insert("color.brand.peakGlow", QString("#88a8ebff"));
    m_tokens.insert("color.brand.sdrGlow", QString("#8c2a91ff"));
    m_tokens.insert("color.brand.waveGlow", QString("#992684ff"));
    m_tokens.insert("color.brand.wavePrimary", QString("#f2f9ff"));
    m_tokens.insert("color.brand.waveSecondary", QString("#2684ff"));
    m_tokens.insert("color.brand.wordmark", QString("#eaf2fb"));
    m_tokens.insert("color.button.background.disabled", QString("#203040"));
    m_tokens.insert("color.button.border.disabled", QString("#304050"));
    m_tokens.insert("color.button.danger.background.disabled", QString("#2a1818"));
    m_tokens.insert("color.button.danger.border.disabled", QString("#4a2828"));
    m_tokens.insert("color.button.danger.foreground.disabled", QString("#8a6055"));
    m_tokens.insert("color.button.foreground.disabled", QString("#506070"));
    m_tokens.insert("color.canon.aqua", QString("#8ef7e6"));
    m_tokens.insert("color.canon.bloom.blue", QString("#293aa7ff"));
    m_tokens.insert("color.canon.bloom.teal", QString("#1a7bf2dc"));
    m_tokens.insert("color.canon.category.amber", QString("#f0a35e"));
    m_tokens.insert("color.canon.category.aqua", QString("#8ef7e6"));
    m_tokens.insert("color.canon.category.blue", QString("#3aa7ff"));
    m_tokens.insert("color.canon.category.cyan", QString("#5de3ff"));
    m_tokens.insert("color.canon.category.rose", QString("#fca5a5"));
    m_tokens.insert("color.canon.category.teal", QString("#7bf2dc"));
    m_tokens.insert("color.canon.category.violet", QString("#c4a1ff"));
    m_tokens.insert("color.canon.control", QString("#12233a"));
    m_tokens.insert("color.canon.cyan", QString("#5de3ff"));
    m_tokens.insert("color.canon.danger", QString("#ff4d4d"));
    m_tokens.insert("color.canon.grid", QString("#0978aad2"));
    m_tokens.insert("color.canon.ground", QString("#060b13"));
    m_tokens.insert("color.canon.ink", QString("#eaf2fb"));
    m_tokens.insert("color.canon.inkSoft", QString("#c4d4e8"));
    m_tokens.insert("color.canon.line", QString("#1f78a5d2"));
    m_tokens.insert("color.canon.lineHi", QString("#4778bee6"));
    m_tokens.insert("color.canon.muted", QString("#8598b4"));
    m_tokens.insert("color.canon.nested", QString("#0e1a2a"));
    m_tokens.insert("color.canon.onAccent", QString("#041019"));
    m_tokens.insert("color.canon.raised", QString("#0a121e"));
    m_tokens.insert("color.canon.sparkGold", QString("#ffd970"));
    m_tokens.insert("color.canon.sparkGoldHot", QString("#fff6d8"));
    m_tokens.insert("color.canon.sparkHot", QString("#e6fdff"));
    m_tokens.insert("color.canvas.background", QString("#08080d"));
    m_tokens.insert("color.canvas.dots", QString("#50e6f0fa"));
    m_tokens.insert("color.control.inactive", QString("#8ea8c0"));
    m_tokens.insert("color.control.unavailable", QString("#3a4a5a"));
    m_tokens.insert("color.cw.confidence.fair", QString("#ff9020"));
    m_tokens.insert("color.cw.confidence.high", QString("#00ff88"));
    m_tokens.insert("color.cw.confidence.low", QString("#ff4040"));
    m_tokens.insert("color.cw.confidence.medium", QString("#e0e040"));
    m_tokens.insert("color.highlight.fg", QString("#000000"));
    m_tokens.insert("color.highlight.message", QString("#e58be5"));
    m_tokens.insert("color.highlight.rx", QString("#379baf"));
    m_tokens.insert("color.highlight.tx", QString("#fc4500"));
    m_tokens.insert("color.knob.background", QString("#1a2a3a"));
    m_tokens.insert("color.knob.background.disabled", QString("#1a2330"));
    m_tokens.insert("color.knob.foreground", QString("#0070c0"));
    m_tokens.insert("color.knob.foreground.disabled", QString("#3a4a5a"));
    m_tokens.insert("color.knob.handle", QString("#c8d8e8"));
    m_tokens.insert("color.knob.handle.disabled", QString("#506070"));
    m_tokens.insert("color.log.category", QString("#eaf2fb"));
    m_tokens.insert("color.log.critical", QString("#fca5a5"));
    m_tokens.insert("color.log.info", QString("#5de3ff"));
    m_tokens.insert("color.log.number", QString("#7bf2dc"));
    m_tokens.insert("color.log.protocol", QString("#c4a1ff"));
    m_tokens.insert("color.log.time", QString("#8598b4"));
    m_tokens.insert("color.log.warning", QString("#f0a35e"));
    m_tokens.insert("color.map.darkBackground", QString("#18212b"));
    m_tokens.insert("color.map.darkDetail", QString("#c8d8e8"));
    m_tokens.insert("color.map.forecast.destination", QString("#f6f23c"));
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 90.0;
        g.stops.append({0.0, QColor("#800a1224")});
        g.stops.append({0.05, QColor("#90102254")});
        g.stops.append({0.17, QColor("#b41652be")});
        g.stops.append({0.33, QColor("#cc16a0f0")});
        g.stops.append({0.53, QColor("#d01ed6cd")});
        g.stops.append({0.73, QColor("#d046e06e")});
        g.stops.append({1.0, QColor("#e0f6f23c")});
        m_tokens.insert("color.map.forecast.ramp", QVariant::fromValue(g));
    }
    m_tokens.insert("color.map.forecast.route", QString("#ffffff"));
    m_tokens.insert("color.map.snr.faint", QString("#e5484d"));
    m_tokens.insert("color.map.snr.fair", QString("#e8c81a"));
    m_tokens.insert("color.map.snr.good", QString("#8fcf2a"));
    m_tokens.insert("color.map.snr.strong", QString("#2fb344"));
    m_tokens.insert("color.map.snr.weak", QString("#f08a24"));
    m_tokens.insert("color.meter.bar.fill", QString("#405060"));
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 0.0;
        g.stops.append({0.0, QColor("#2f9e6a")});
        g.stops.append({0.55, QColor("#6cc56a")});
        g.stops.append({0.8, QColor("#e8b94c")});
        g.stops.append({0.95, QColor("#e8553c")});
        g.stops.append({1.0, QColor("#f2362a")});
        m_tokens.insert("color.meter.bar.fillGradient", QVariant::fromValue(g));
    }
    m_tokens.insert("color.meter.crst", QString("#ff4d4d"));
    m_tokens.insert("color.meter.gainReduction", QString("#f2c14e"));
    m_tokens.insert("color.meter.gainReductionText", QString("#f2c14e"));
    m_tokens.insert("color.meter.multiscale.caution", QString("#e8d23a"));
    m_tokens.insert("color.meter.multiscale.good", QString("#35c46a"));
    m_tokens.insert("color.meter.multiscale.ink", QString("#f2f2ee"));
    m_tokens.insert("color.meter.multiscale.needle", QString("#ff2a20"));
    m_tokens.insert("color.meter.multiscale.needleAlc", QString("#ffffff"));
    m_tokens.insert("color.meter.multiscale.needleCompression", QString("#35c8ff"));
    m_tokens.insert("color.meter.multiscale.needleCurrent", QString("#ff6ad5"));
    m_tokens.insert("color.meter.multiscale.needlePower", QString("#ffa62b"));
    m_tokens.insert("color.meter.multiscale.needleSwr", QString("#3fe07f"));
    m_tokens.insert("color.meter.multiscale.needleVoltage", QString("#a98bff"));
    m_tokens.insert("color.meter.multiscale.onLight.caution", QString("#6e4600"));
    m_tokens.insert("color.meter.multiscale.onLight.good", QString("#0f5226"));
    m_tokens.insert("color.meter.multiscale.onLight.ink", QString("#1c1a17"));
    m_tokens.insert("color.meter.multiscale.onLight.needle", QString("#16130f"));
    m_tokens.insert("color.meter.multiscale.onLight.needleAlc", QString("#16130f"));
    m_tokens.insert("color.meter.multiscale.onLight.needleCompression", QString("#07426b"));
    m_tokens.insert("color.meter.multiscale.onLight.needleCurrent", QString("#820c60"));
    m_tokens.insert("color.meter.multiscale.onLight.needlePower", QString("#7d2e00"));
    m_tokens.insert("color.meter.multiscale.onLight.needleSwr", QString("#0c4d20"));
    m_tokens.insert("color.meter.multiscale.onLight.needleVoltage", QString("#46209a"));
    m_tokens.insert("color.meter.multiscale.onLight.over", QString("#8e1410"));
    m_tokens.insert("color.meter.multiscale.over", QString("#ff4a3d"));
    m_tokens.insert("color.meter.peak", QString("#e6f0fa"));
    m_tokens.insert("color.meter.pivot.fill", QString("#050509"));
    m_tokens.insert("color.meter.pivot.glow", QString("#ffb060"));
    m_tokens.insert("color.meter.pivot.rim", QString("#3a3e48"));
    m_tokens.insert("color.meter.rms", QString("#00b4d8"));
    m_tokens.insert("color.meter.swr.yellow", QString("#e6d000"));
    m_tokens.insert("color.meter.thresh", QString("#ffb84d"));
    m_tokens.insert("color.networkQuality.excellent", QString("#00cc66"));
    m_tokens.insert("color.networkQuality.fair", QString("#cc9900"));
    m_tokens.insert("color.networkQuality.good", QString("#00b4d8"));
    m_tokens.insert("color.networkQuality.off", QString("#8aa8c0"));
    m_tokens.insert("color.networkQuality.poor", QString("#cc3333"));
    m_tokens.insert("color.qr.dark", QString("#000000"));
    m_tokens.insert("color.qr.light", QString("#ffffff"));
    m_tokens.insert("color.slice.a", QString("#00d4ff"));
    m_tokens.insert("color.slice.b", QString("#ff40ff"));
    m_tokens.insert("color.slice.c", QString("#40ff40"));
    m_tokens.insert("color.slice.d", QString("#ffff00"));
    m_tokens.insert("color.slice.dim.a", QString("#006080"));
    m_tokens.insert("color.slice.dim.b", QString("#802080"));
    m_tokens.insert("color.slice.dim.c", QString("#208020"));
    m_tokens.insert("color.slice.dim.d", QString("#808000"));
    m_tokens.insert("color.slice.dim.e", QString("#805000"));
    m_tokens.insert("color.slice.dim.f", QString("#007060"));
    m_tokens.insert("color.slice.dim.g", QString("#803040"));
    m_tokens.insert("color.slice.dim.h", QString("#584080"));
    m_tokens.insert("color.slice.e", QString("#ffa000"));
    m_tokens.insert("color.slice.f", QString("#00e0c0"));
    m_tokens.insert("color.slice.g", QString("#ff6080"));
    m_tokens.insert("color.slice.h", QString("#b080ff"));
    m_tokens.insert("color.slice.tx", QString("#ff4d4d"));
    m_tokens.insert("color.slider.background", QString("#1a2a3a"));
    m_tokens.insert("color.slider.background.disabled", QString("#1a2330"));
    m_tokens.insert("color.slider.foreground", QString("#00b4d8"));
    m_tokens.insert("color.slider.foreground.disabled", QString("#3a4a5a"));
    m_tokens.insert("color.slider.foreground.gateClosed", QString("#3a4a5a"));
    m_tokens.insert("color.slider.handle", QString("#c8d8e8"));
    m_tokens.insert("color.slider.handle.disabled", QString("#506070"));
    m_tokens.insert("color.spe.lcd.background", QString("#102010"));
    m_tokens.insert("color.spe.lcd.bezel", QString("#222822"));
    m_tokens.insert("color.spe.lcd.dim", QString("#3a553a"));
    m_tokens.insert("color.spe.lcd.foreground", QString("#d6f5d6"));
    m_tokens.insert("color.spectrum.average", QString("#8ea8c0"));
    m_tokens.insert("color.spectrum.grid", QString("#1a2330"));
    m_tokens.insert("color.spectrum.peakHold", QString("#ffb84d"));
    m_tokens.insert("color.spectrum.trace", QString("#00b4d8"));
    m_tokens.insert("color.spectrum.zoomButton.disabled.background", QString("#5a0f0f1a"));
    m_tokens.insert("color.spectrum.zoomButton.disabled.border", QString("#5a304050"));
    m_tokens.insert("color.spectrum.zoomButton.disabled.text", QString("#8c90a0b0"));
    m_tokens.insert("color.statusbar.causticEdge", QString("#ff3aa8ff"));
    m_tokens.insert("color.statusbar.causticEdgePeak", QString("#ffd7f5ff"));
    m_tokens.insert("color.statusbar.causticEdgeTx", QString("#ffff5f37"));
    m_tokens.insert("color.statusbar.causticEdgeTxPeak", QString("#ffffdcbe"));
    m_tokens.insert("color.statusbar.gradientBottom", QString("#040a16"));
    m_tokens.insert("color.statusbar.gradientTop", QString("#081325"));
    m_tokens.insert("color.statusbar.horizonCore", QString("#38c3f0ff"));
    m_tokens.insert("color.statusbar.horizonOuter", QString("#201e84ff"));
    m_tokens.insert("color.statusbar.horizonTxCore", QString("#45ffb98c"));
    m_tokens.insert("color.statusbar.horizonTxOuter", QString("#28ff4e2a"));
    m_tokens.insert("color.terminal.ansi.0", QString("#0b1320"));
    m_tokens.insert("color.terminal.ansi.1", QString("#cc444b"));
    m_tokens.insert("color.terminal.ansi.10", QString("#55e88a"));
    m_tokens.insert("color.terminal.ansi.11", QString("#ffd859"));
    m_tokens.insert("color.terminal.ansi.12", QString("#589bff"));
    m_tokens.insert("color.terminal.ansi.13", QString("#d88cff"));
    m_tokens.insert("color.terminal.ansi.14", QString("#5de3ff"));
    m_tokens.insert("color.terminal.ansi.15", QString("#f4f9ff"));
    m_tokens.insert("color.terminal.ansi.2", QString("#38b764"));
    m_tokens.insert("color.terminal.ansi.3", QString("#c7952d"));
    m_tokens.insert("color.terminal.ansi.4", QString("#1f4ea8"));
    m_tokens.insert("color.terminal.ansi.5", QString("#a455c4"));
    m_tokens.insert("color.terminal.ansi.6", QString("#2fa4b8"));
    m_tokens.insert("color.terminal.ansi.7", QString("#c4d4e8"));
    m_tokens.insert("color.terminal.ansi.8", QString("#5b708c"));
    m_tokens.insert("color.terminal.ansi.9", QString("#ff6b72"));
    m_tokens.insert("color.terminal.background", QString("#070e18"));
    m_tokens.insert("color.terminal.cursor", QString("#5de3ff"));
    m_tokens.insert("color.terminal.cursorText", QString("#041019"));
    m_tokens.insert("color.terminal.ghost", QString("#526884"));
    m_tokens.insert("color.terminal.monitor", QString("#6e84a3"));
    m_tokens.insert("color.terminal.prompt", QString("#5de3ff"));
    m_tokens.insert("color.terminal.selection", QString("#475de3ff"));
    m_tokens.insert("color.terminal.system", QString("#8ef7e6"));
    m_tokens.insert("color.text.disabled", QString("#3a4a5a"));
    m_tokens.insert("color.text.label", QString("#506070"));
    m_tokens.insert("color.text.primary", QString("#c8d8e8"));
    m_tokens.insert("color.text.secondary", QString("#8ea8c0"));
    m_tokens.insert("color.titlebar.applet.glyph", QString("#c8d8e8"));
    m_tokens.insert("color.titlebar.applet.glyph.disabled", QString("#5ac8d8e8"));
    m_tokens.insert("color.titlebar.applet.glyph.hover", QString("#ffffff"));
    m_tokens.insert("color.titlebar.applet.link.direct", QString("#4dd87a"));
    m_tokens.insert("color.titlebar.applet.link.offline", QString("#ff8080"));
    m_tokens.insert("color.titlebar.applet.link.relayed", QString("#ffb84d"));
    m_tokens.insert("color.titlebar.background", QString("#eb0d1624"));
    m_tokens.insert("color.titlebar.bloomBrand", QString("#3d1c7aff"));
    m_tokens.insert("color.titlebar.bloomTab", QString("#362b88ff"));
    m_tokens.insert("color.titlebar.bloomTx", QString("#40ff4c2a"));
    m_tokens.insert("color.titlebar.border", QString("#2978bee6"));
    m_tokens.insert("color.titlebar.caption.close.glyph", QString("#ffffff"));
    m_tokens.insert("color.titlebar.caption.close.hover", QString("#c42b1c"));
    m_tokens.insert("color.titlebar.caption.glyph", QString("#8ea8c0"));
    m_tokens.insert("color.titlebar.caption.glyph.hover", QString("#e6f0fa"));
    m_tokens.insert("color.titlebar.caption.hover", QString("#14ffffff"));
    m_tokens.insert("color.titlebar.caption.semantic.close", QString("#ff5f57"));
    m_tokens.insert("color.titlebar.caption.semantic.glyph", QString("#a0000000"));
    m_tokens.insert("color.titlebar.caption.semantic.inactive", QString("#565a60"));
    m_tokens.insert("color.titlebar.caption.semantic.maximize", QString("#28c840"));
    m_tokens.insert("color.titlebar.caption.semantic.minimize", QString("#febc2e"));
    m_tokens.insert("color.titlebar.causticEdge", QString("#ff2d8cff"));
    m_tokens.insert("color.titlebar.causticEdgePeak", QString("#ffd4ecff"));
    m_tokens.insert("color.titlebar.causticEdgeTx", QString("#ffff6941"));
    m_tokens.insert("color.titlebar.causticEdgeTxPeak", QString("#ffffe1c8"));
    m_tokens.insert("color.titlebar.gradientBottom", QString("#091426"));
    m_tokens.insert("color.titlebar.gradientTop", QString("#050c1b"));
    m_tokens.insert("color.titlebar.menu.background", QString("#eb0f0f1a"));
    m_tokens.insert("color.titlebar.otherTx.background", QString("#ffffff"));
    m_tokens.insert("color.titlebar.status.available", QString("#506070"));
    m_tokens.insert("color.titlebar.status.connected", QString("#4dd87a"));
    m_tokens.insert("color.titlebar.status.inUse", QString("#ffb84d"));
    m_tokens.insert("color.titlebar.tab.active.background", QString("#1a00b4d8"));
    m_tokens.insert("color.titlebar.tab.active.border", QString("#7300b4d8"));
    m_tokens.insert("color.titlebar.tab.active.bottom", QString("#4a0b2148"));
    m_tokens.insert("color.titlebar.tab.active.innerGlow", QString("#523d9cff"));
    m_tokens.insert("color.titlebar.tab.active.rimEnd", QString("#5c4da3ff"));
    m_tokens.insert("color.titlebar.tab.active.rimMid", QString("#592b88ff"));
    m_tokens.insert("color.titlebar.tab.active.rimStart", QString("#66b8dcff"));
    m_tokens.insert("color.titlebar.tab.active.top", QString("#292682ff"));
    m_tokens.insert("color.titlebar.tab.active.topGlint", QString("#80cce6ff"));
    m_tokens.insert("color.titlebar.tab.hover", QString("#12ffffff"));
    m_tokens.insert("color.titlebar.waveCore", QString("#ffc8e6ff"));
    m_tokens.insert("color.titlebar.waveHalo", QString("#ff2684ff"));
    m_tokens.insert("color.titlebar.waveTxCore", QString("#ffffc39b"));
    m_tokens.insert("color.titlebar.waveTxHalo", QString("#ffff5630"));
    m_tokens.insert("color.toggle.accent.background.checked", QString("#0070c0"));
    m_tokens.insert("color.toggle.accent.border.checked", QString("#00b4d8"));
    m_tokens.insert("color.toggle.accent.foreground.checked", QString("#00b4d8"));
    m_tokens.insert("color.toggle.background", QString("#1a2a3a"));
    m_tokens.insert("color.toggle.background.disabled", QString("#0f0f1a"));
    m_tokens.insert("color.toggle.border", QString("#304050"));
    m_tokens.insert("color.toggle.border.disabled", QString("#0f0f1a"));
    m_tokens.insert("color.toggle.footer.danger.background.checked", QString("#2dff4d4d"));
    m_tokens.insert("color.toggle.footer.danger.background.hover", QString("#46ff4d4d"));
    m_tokens.insert("color.toggle.footer.success.background.checked", QString("#2d4dd87a"));
    m_tokens.insert("color.toggle.footer.success.background.hover", QString("#464dd87a"));
    m_tokens.insert("color.toggle.footer.warning.background.checked", QString("#2dffb84d"));
    m_tokens.insert("color.toggle.footer.warning.background.hover", QString("#46ffb84d"));
    m_tokens.insert("color.toggle.foreground", QString("#c8d8e8"));
    m_tokens.insert("color.toggle.foreground.disabled", QString("#3a4a5a"));
    m_tokens.insert("color.toggle.success.background.checked", QString("#004a33"));
    m_tokens.insert("color.toggle.success.border.checked", QString("#4dd87a"));
    m_tokens.insert("color.toggle.success.foreground.checked", QString("#4dd87a"));
    m_tokens.insert("color.toggle.warning.background.checked", QString("#5a3a0a"));
    m_tokens.insert("color.toggle.warning.border.checked", QString("#ffb84d"));
    m_tokens.insert("color.toggle.warning.foreground.checked", QString("#ffb84d"));
    m_tokens.insert("color.tx.mox.border", QString("#d08020"));
    m_tokens.insert("color.tx.mox.border.hover", QString("#e09030"));
    m_tokens.insert("color.tx.mox.text", QString("#f0c890"));
    m_tokens.insert("color.tx.mox.text.hover", QString("#ffd8a0"));
    m_tokens.insert("color.vfoFlag.chromeHigh", QString("#f4faff"));
    m_tokens.insert("color.vfoFlag.chromeHorizon", QString("#0a1220"));
    m_tokens.insert("color.vfoFlag.chromeLow", QString("#3c516d"));
    m_tokens.insert("color.vfoFlag.chromeMid", QString("#9db6d2"));
    m_tokens.insert("color.vfoFlag.digitBottom", QString("#d8ecff"));
    m_tokens.insert("color.vfoFlag.digitGhost", QString("#148fc4ff"));
    m_tokens.insert("color.vfoFlag.digitMid", QString("#a9d2ff"));
    m_tokens.insert("color.vfoFlag.digitTop", QString("#ffffff"));
    m_tokens.insert("color.vfoFlag.glassBottom", QString("#e6040914"));
    m_tokens.insert("color.vfoFlag.glassMid", QString("#dc0c1930"));
    m_tokens.insert("color.vfoFlag.glassTop", QString("#d4203656"));
    m_tokens.insert("color.vfoFlag.glint", QString("#ffffff"));
    m_tokens.insert("color.vfoFlag.ink", QString("#d8ecff"));
    m_tokens.insert("color.vfoFlag.inkDim", QString("#a3b8d1"));
    m_tokens.insert("color.vfoFlag.inkHot", QString("#ffffff"));
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#3e96beeb")});
        g.stops.append({0.49, QColor("#225a82b4")});
        g.stops.append({0.5, QColor("#3c142848")});
        g.stops.append({1.0, QColor("#3e3c6eaf")});
        m_tokens.insert("color.vfoFlag.key", QVariant::fromValue(g));
    }
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#8a5e10")});
        g.stops.append({0.49, QColor("#684400")});
        g.stops.append({0.5, QColor("#533500")});
        g.stops.append({1.0, QColor("#744c00")});
        m_tokens.insert("color.vfoFlag.keyAmber", QVariant::fromValue(g));
    }
    m_tokens.insert("color.vfoFlag.keyAmberEdge", QString("#ffc850"));
    m_tokens.insert("color.vfoFlag.keyAmberInk", QString("#ffd970"));
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#3f8cf0")});
        g.stops.append({0.49, QColor("#1f66cc")});
        g.stops.append({0.5, QColor("#1552ac")});
        g.stops.append({1.0, QColor("#2470d8")});
        m_tokens.insert("color.vfoFlag.keyBlue", QVariant::fromValue(g));
    }
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#2f9a58")});
        g.stops.append({0.49, QColor("#1b7440")});
        g.stops.append({0.5, QColor("#125c30")});
        g.stops.append({1.0, QColor("#1f8048")});
        m_tokens.insert("color.vfoFlag.keyGreen", QVariant::fromValue(g));
    }
    m_tokens.insert("color.vfoFlag.keyGreenEdge", QString("#8ff0b4"));
    m_tokens.insert("color.vfoFlag.keyHover", QString("#4696beeb"));
    m_tokens.insert("color.vfoFlag.keyOff", QString("#168cb4e1"));
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#a83434")});
        g.stops.append({0.49, QColor("#7c1c1c")});
        g.stops.append({0.5, QColor("#641212")});
        g.stops.append({1.0, QColor("#8a2020")});
        m_tokens.insert("color.vfoFlag.keyRed", QVariant::fromValue(g));
    }
    m_tokens.insert("color.vfoFlag.keyRedEdge", QString("#ff9a8a"));
    m_tokens.insert("color.vfoFlag.light", QString("#2b88ff"));
    m_tokens.insert("color.vfoFlag.lightHot", QString("#cce6ff"));
    m_tokens.insert("color.vfoFlag.line", QString("#5f9db6d2"));
    m_tokens.insert("color.vfoFlag.lineDim", QString("#289db6d2"));
    m_tokens.insert("color.vfoFlag.over", QString("#ff5463"));
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#e6243a5c")});
        g.stops.append({0.49, QColor("#e6122038")});
        g.stops.append({0.5, QColor("#eb0a1526")});
        g.stops.append({1.0, QColor("#eb101f38")});
        m_tokens.insert("color.vfoFlag.pill", QVariant::fromValue(g));
    }
    m_tokens.insert("color.vfoFlag.rxAntenna", QString("#8cc4ff"));
    m_tokens.insert("color.vfoFlag.shade", QString("#000000"));
    m_tokens.insert("color.vfoFlag.tabLine", QString("#3d9cff"));
    m_tokens.insert("color.vfoFlag.tabOnInk", QString("#6fe39a"));
    m_tokens.insert("color.vfoFlag.tabOnLine", QString("#35c46a"));
    m_tokens.insert("color.vfoFlag.tx", QString("#ff3a28"));
    m_tokens.insert("color.vfoFlag.txAntenna", QString("#ff8a7a"));
    m_tokens.insert("color.vfoFlag.txGem", QString("#cc1010"));
    m_tokens.insert("color.vfoFlag.txGemHot", QString("#ff2a1c"));
    m_tokens.insert("color.vfoFlag.txHot", QString("#ffd2b8"));
    m_tokens.insert("color.vfoFlag.wellBottom", QString("#081428"));
    m_tokens.insert("color.vfoFlag.wellTop", QString("#01040a"));
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#000000")});
        g.stops.append({0.25, QColor("#001e78")});
        g.stops.append({0.5, QColor("#0064b4")});
        g.stops.append({0.75, QColor("#00c882")});
        g.stops.append({1.0, QColor("#dcffdc")});
        m_tokens.insert("color.waterfall.colormap.blueGreen", QVariant::fromValue(g));
    }
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#000000")});
        g.stops.append({0.15, QColor("#000080")});
        g.stops.append({0.3, QColor("#0040ff")});
        g.stops.append({0.45, QColor("#00c8ff")});
        g.stops.append({0.6, QColor("#00dc00")});
        g.stops.append({0.8, QColor("#ffff00")});
        g.stops.append({1.0, QColor("#ff0000")});
        m_tokens.insert("color.waterfall.colormap.default", QVariant::fromValue(g));
    }
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#000000")});
        g.stops.append({0.25, QColor("#800000")});
        g.stops.append({0.5, QColor("#dc5000")});
        g.stops.append({0.75, QColor("#ffc800")});
        g.stops.append({1.0, QColor("#ffffdc")});
        m_tokens.insert("color.waterfall.colormap.fire", QVariant::fromValue(g));
    }
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#05183c")});
        g.stops.append({0.3, QColor("#0a5ad2")});
        g.stops.append({0.55, QColor("#3ca0ff")});
        g.stops.append({0.8, QColor("#a8dcff")});
        g.stops.append({1.0, QColor("#ffffff")});
        m_tokens.insert("color.waterfall.colormap.glacier", QVariant::fromValue(g));
    }
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#000000")});
        g.stops.append({1.0, QColor("#ffffff")});
        m_tokens.insert("color.waterfall.colormap.grayscale", QVariant::fromValue(g));
    }
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#000000")});
        g.stops.append({0.25, QColor("#50008c")});
        g.stops.append({0.5, QColor("#c80078")});
        g.stops.append({0.75, QColor("#f07800")});
        g.stops.append({1.0, QColor("#ffff50")});
        m_tokens.insert("color.waterfall.colormap.plasma", QVariant::fromValue(g));
    }
    {
        ThemeGradient g;
        g.type = ThemeGradient::Linear;
        g.angle = 180.0;
        g.stops.append({0.0, QColor("#000000")});
        g.stops.append({0.15, QColor("#0000ff")});
        g.stops.append({0.3, QColor("#00ff00")});
        g.stops.append({0.45, QColor("#ffff00")});
        g.stops.append({0.6, QColor("#ff0000")});
        g.stops.append({0.75, QColor("#800080")});
        g.stops.append({1.0, QColor("#ffffff")});
        m_tokens.insert("color.waterfall.colormap.purple", QVariant::fromValue(g));
    }
    m_tokens.insert("color.waterfall.history", QString("#506070"));
    m_tokens.insert("color.waterfall.live", QString("#ff4d4d"));
    m_tokens.insert("color.waterfall.timeMarker.background", QString("#dc0f0f1a"));
    m_tokens.insert("color.waterfall.timeMarker.foreground", QString("#c8d8e8"));
    {
        ThemeFont f;
        f.family = QStringLiteral("DSEG7 Modern");
        f.size = 20;
        f.color = QColor("#00b4d8");
        m_tokens.insert("font.family.freq", QVariant::fromValue(f));
    }
    {
        ThemeFont f;
        f.family = QStringLiteral("monospace");
        f.size = 12;
        f.color = QColor("#c8d8e8");
        m_tokens.insert("font.family.mono", QVariant::fromValue(f));
    }
    {
        ThemeFont f;
        f.family = QStringLiteral("DSEG14 Modern");
        f.size = 14;
        f.color = QColor("#00b4d8");
        m_tokens.insert("font.family.segment14", QVariant::fromValue(f));
    }
    {
        ThemeFont f;
        f.family = QStringLiteral("DSEG7 Modern");
        f.size = 14;
        f.color = QColor("#00b4d8");
        m_tokens.insert("font.family.segment7", QVariant::fromValue(f));
    }
    {
        ThemeFont f;
        f.family = QStringLiteral("DSEG7 Modern");
        f.size = 12;
        f.color = QColor("#8ea8c0");
        m_tokens.insert("font.family.temp", QVariant::fromValue(f));
    }
    {
        ThemeFont f;
        f.family = QStringLiteral("Inter");
        f.size = 12;
        f.color = QColor("#c8d8e8");
        m_tokens.insert("font.family.ui", QVariant::fromValue(f));
    }
    {
        ThemeFont f;
        f.family = QStringLiteral("DSEGWeather");
        f.size = 14;
        f.color = QColor("#c8d8e8");
        m_tokens.insert("font.family.weather", QVariant::fromValue(f));
    }
    m_tokens.insert("font.size.large", 14);
    m_tokens.insert("font.size.normal", 12);
    m_tokens.insert("font.size.small", 10);
    m_tokens.insert("font.size.tiny", 9);
    m_tokens.insert("sizing.border.strong", 2);
    m_tokens.insert("sizing.border.subtle", 1);
    m_tokens.insert("sizing.panel.cornerRadius", 4);
    m_tokens.insert("sizing.panel.padding", 4);
    m_tokens.insert("sizing.panel.spacing", 4);
    m_tokens.insert("style.chrome", QString("2026"));

    // scope: applet/comp
    seedScopedToken(QStringLiteral("applet/comp"), "color.knob.foreground", QString("#ffb84d"));
    seedScopedToken(QStringLiteral("applet/comp"), "color.slider.foreground", QString("#ffb84d"));
    seedScopedToken(QStringLiteral("applet/comp"), "color.toggle.accent.background.checked", QString("#ffb84d"));

    // scope: applet/rx
    seedScopedToken(QStringLiteral("applet/rx"), "color.knob.foreground", QString("#4dd87a"));
    seedScopedToken(QStringLiteral("applet/rx"), "color.slider.foreground", QString("#4dd87a"));
    seedScopedToken(QStringLiteral("applet/rx"), "color.toggle.accent.background.checked", QString("#4dd87a"));

    // scope: applet/tx
    seedScopedToken(QStringLiteral("applet/tx"), "color.knob.foreground", QString("#ff4d4d"));
    seedScopedToken(QStringLiteral("applet/tx"), "color.slider.foreground", QString("#ff4d4d"));
    seedScopedToken(QStringLiteral("applet/tx"), "color.toggle.accent.background.checked", QString("#ff4d4d"));

    // scope: canon
    seedScopedToken(QStringLiteral("canon"), "color.accent", QString("#5de3ff"));
    seedScopedToken(QStringLiteral("canon"), "color.accent.bright", QString("#8ef7e6"));
    seedScopedToken(QStringLiteral("canon"), "color.background.0", QString("#0a121e"));
    seedScopedToken(QStringLiteral("canon"), "color.background.1", QString("#0e1a2a"));
    seedScopedToken(QStringLiteral("canon"), "color.background.2", QString("#12233a"));
    seedScopedToken(QStringLiteral("canon"), "color.background.3", QString("#4778bee6"));
    seedScopedToken(QStringLiteral("canon"), "color.border.strong", QString("#4778bee6"));
    seedScopedToken(QStringLiteral("canon"), "color.border.subtle", QString("#1f78a5d2"));
    seedScopedToken(QStringLiteral("canon"), "color.knob.background", QString("#12233a"));
    seedScopedToken(QStringLiteral("canon"), "color.knob.foreground", QString("#5de3ff"));
    seedScopedToken(QStringLiteral("canon"), "color.slider.background", QString("#12233a"));
    seedScopedToken(QStringLiteral("canon"), "color.slider.foreground", QString("#5de3ff"));
    seedScopedToken(QStringLiteral("canon"), "color.text.label", QString("#8598b4"));
    seedScopedToken(QStringLiteral("canon"), "color.text.primary", QString("#eaf2fb"));
    seedScopedToken(QStringLiteral("canon"), "color.text.secondary", QString("#c4d4e8"));
}

} // namespace AetherSDR
