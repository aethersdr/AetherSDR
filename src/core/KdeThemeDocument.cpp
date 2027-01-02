#include "KdeThemeDocument.h"

#include "ColorContrast.h"
#include "PlasmaColorScheme.h"

#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cmath>

namespace AetherSDR {
namespace {

using Tokens = QMap<QString, QJsonValue>;

// docs/a11y.md asks for 4.5 and 3. The rest covers rounding to 8-bit colors.
constexpr double kText = 4.55;      // normal text
constexpr double kControl = 3.05;   // control borders, focus and states
constexpr double kVivid = 0.39;    // chroma above which a base color is an accent

double lightness(const QColor& c)   // CIE L*, 0 to 1
{
    const double y = relativeLuminance(c);
    return y <= 0.008856 ? y * 9.033 : 1.16 * std::cbrt(y) - 0.16;
}

// Colors whose meaning is ours. A download never supplies them.
bool isProtected(const QString& token)
{
    static const QRegularExpression ours(QStringLiteral(
        "^color\\.(?:"
        "accent\\.(?:warning|danger|success|offline)|background\\.(?:tx|success|warning|spectrum)"
        "|tx|border\\.tx|slice|meter|spectrum|waterfall|map|canvas|networkQuality|cw|highlight"
        "|vfoFlag|accessory|spe|qr|log|terminal|button\\.danger"
        "|toggle\\.(?:success|warning|footer)|canon\\.(?:danger|category|spark\\w*)"
        "|titlebar\\.(?:status|otherTx|caption\\.(?:close|semantic)|applet\\.link)"
        ")(?:\\.|$)|[tT]x(?:[A-Z.]|$)"));
    return ours.match(token).hasMatch();
}

void flatten(const QJsonObject& from, const QString& prefix, Tokens* into)
{
    for (auto it = from.begin(); it != from.end(); ++it) {
        const QString key = prefix.isEmpty() ? it.key() : prefix + QLatin1Char('.') + it.key();
        const QJsonObject inner = it.value().toObject();
        if (it.value().isObject() && !inner.value(QLatin1String("type")).isString()
            && !inner.value(QLatin1String("family")).isString()) {
            flatten(inner, key, into);
        } else {
            into->insert(key, it.value());
        }
    }
}

// Our dark theme's colors for the VFO flag, with aliases resolved so they can
// stand in another document. Its text must also be readable on the flag's grey
// badges.
QJsonObject flagColors(const QJsonObject& theme)
{
    const QJsonObject primitives = theme.value(QLatin1String("primitives")).toObject();
    Tokens tokens;
    flatten(theme.value(QLatin1String("scopes")).toObject()
                .value(QLatin1String("root")).toObject()
                .value(QLatin1String("tokens")).toObject(), QString(), &tokens);
    static const QRegularExpression wanted(
        QStringLiteral("^color\\.(?:text|background|border|accent|canon|control|slider|knob|toggle)(?:\\.|$)"));
    QJsonObject result;
    for (auto it = tokens.cbegin(); it != tokens.cend(); ++it) {
        if (wanted.match(it.key()).hasMatch()) {
            const QString text = it.value().toString();
            result.insert(it.key(), text.startsWith(QLatin1Char('{'))
                              ? primitives.value(text.mid(1, text.size() - 2)) : it.value());
        }
    }
    const QColor ground(result.value(QLatin1String("color.background.0")).toString());
    const QColor badge = mix(ground, Qt::white, 0.15);
    result.insert(QStringLiteral("color.flag.badge"), badge.name());
    for (const char* ink : {"color.text.primary", "color.text.secondary", "color.text.label"}) {
        const QColor color(result.value(QLatin1String(ink)).toString());
        result.insert(QLatin1String(ink), readable(color, {ground, badge}, kText).name());
    }
    return result;
}

class Builder {
public:
    Builder(const PlasmaColorScheme& scheme, const QJsonObject& base)
        : m_primitives(base.value(QLatin1String("primitives")).toObject())
    {
        const QJsonObject root = base.value(QLatin1String("scopes")).toObject()
                                     .value(QLatin1String("root")).toObject();
        flatten(root.value(QLatin1String("tokens")).toObject(), QString(), &m_base);
        m_scopes = root.value(QLatin1String("scopes")).toObject();
        chooseRoles(scheme);
    }

    QJsonObject root()
    {
        m_tokens = m_base;
        for (auto it = m_tokens.begin(); it != m_tokens.end(); ++it) {
            if (it.key().startsWith(QLatin1String("color.")) && !isProtected(it.key())) {
                it.value() = recolored(it.value());
            }
        }
        assignRoles();
        guard();
        QJsonObject tokens;
        for (auto it = m_tokens.cbegin(); it != m_tokens.cend(); ++it) {
            tokens.insert(it.key(), it.value());
        }
        return {{QStringLiteral("tokens"), tokens},
                {QStringLiteral("scopes"), scoped(m_scopes, QString())}};
    }

private:
    QColor base(const QString& token) const { return parsed(m_base.value(token)); }

    QColor parsed(const QJsonValue& value) const
    {
        QString text = value.toString();
        if (text.startsWith(QLatin1Char('{'))) {
            text = m_primitives.value(text.mid(1, text.size() - 2)).toString();
        }
        return QColor(text);
    }

    void set(const QString& token, const QColor& color)
    {
        m_tokens.insert(QStringLiteral("color.") + token,
                        color.name(color.alpha() < 255 ? QColor::HexArgb : QColor::HexRgb));
    }

    void setAll(const std::initializer_list<const char*>& tokens, const QColor& color)
    {
        for (const char* token : tokens) {
            set(QLatin1String(token), color);
        }
    }

    void chooseRoles(const PlasmaColorScheme& scheme)
    {
        const auto from = [&scheme](const char* set, const char* role) {
            return scheme.color(QLatin1String(set), QLatin1String(role));
        };
        m_window = from("Window", "BackgroundNormal");
        m_text = readable(from("Window", "ForegroundNormal"), {m_window}, kText);

        // A surface the text can't be read on moves toward the window.
        const auto surface = [this](const QColor& wanted) {
            return moveUntil(wanted, m_window, [this](const QColor& tried) {
                return contrastRatio(m_text, tried) >= kText;
            });
        };
        m_key = kdePanelColor(scheme);
        m_raised = surface(mix(m_key, m_text, 0.10));
        m_well = surface(from("View", "BackgroundNormal"));
        m_header = surface(from("Header", "BackgroundNormal"));
        m_surfaces = {m_window, m_key, m_raised, m_well, m_header};
        m_text = readable(m_text, m_surfaces, kText);
        m_quiet = readable(from("Window", "ForegroundInactive"), m_surfaces, kText);
        m_faint = readable(mix(m_window, m_text, 0.45), {m_window}, kControl);
        m_line = mix(m_window, m_text, 0.15);
        m_edge = readable(mix(m_window, m_text, 0.35), m_surfaces, kControl);

        // Some schemes select with a grey barely off the window. Their focus
        // color is the one that says "on".
        m_fill = from("Selection", "BackgroundNormal");
        m_fillInk = from("Selection", "ForegroundNormal");
        const QColor focus = from("View", "DecorationFocus");
        if (contrastRatio(m_fill, m_window) < 2.0
            && contrastRatio(focus, m_window) > contrastRatio(m_fill, m_window)) {
            m_fill = focus;
        }
        m_accent = readable(m_fill, m_surfaces, kText);
        m_bright = readable(mix(m_accent, m_text, 0.25), m_surfaces, kText);
        m_accentInk = readable(m_fillInk, {m_accent, m_bright}, kText);
        m_fillInk = readable(m_fillInk, {m_fill}, kText);
        // For places that put ordinary text on a tinted fill.
        m_tint = surface(mix(m_window, m_fill, 0.45));
        m_tint = moveUntil(m_tint, m_window, [this](const QColor& tried) {
            return contrastRatio(m_text, tried) >= kText
                && contrastRatio(m_accent, tried) >= kControl;
        });
    }

    // Greys keep their place between background and text; blues become the
    // theme's highlight, as much lighter or darker as they were.
    QColor recolored(const QColor& from) const
    {
        const double chroma = std::max({from.redF(), from.greenF(), from.blueF()})
            - std::min({from.redF(), from.greenF(), from.blueF()});
        const double ground = lightness(base(QStringLiteral("color.background.0")));
        const double ink = lightness(base(QStringLiteral("color.text.primary")));
        QColor to;
        if (chroma < kVivid) {
            const double place = (lightness(from) - ground) / (ink - ground);
            to = mix(m_window, m_text, std::clamp(place, -0.1, 1.0));
        } else {
            const double own = lightness(base(QStringLiteral("color.accent")));
            const double place = (lightness(from) - own) / (ink - own);
            to = place < 0.0
                ? mix(m_fill, m_window, std::min(0.6, (own - lightness(from)) / (own - ground)))
                : mix(m_fill, m_text, std::min(0.8, place));
        }
        to.setAlpha(from.alpha());
        return to;
    }

    QJsonValue recolored(const QJsonValue& value) const
    {
        if (!value.isObject()) {
            const QColor from = parsed(value);
            return from.isValid() ? QJsonValue(recolored(from).name(QColor::HexArgb)) : value;
        }
        QJsonObject gradient = value.toObject();
        QJsonArray stops = gradient.value(QLatin1String("stops")).toArray();
        for (QJsonValueRef stop : stops) {
            QJsonObject changed = stop.toObject();
            changed.insert(QLatin1String("color"),
                           recolored(changed.value(QLatin1String("color"))));
            stop = changed;
        }
        gradient.insert(QLatin1String("stops"), stops);
        return gradient;
    }

    // The colors the whole app leans on, named one by one. color.tile.* and
    // color.canon.key* exist only here: stylesheets ask for them first and
    // otherwise fall back to fixed dark colors.
    void assignRoles()
    {
        setAll({"background.0", "background.app", "canon.ground", "tile.clear",
                "titlebar.menu.background", "toggle.background.disabled",
                "toggle.border.disabled"}, m_window);
        setAll({"background.1", "canon.raised", "canon.nested", "canon.key", "canon.keyBottom",
                "tile.key", "toggle.background", "menu.glass", "flag.badge"}, m_key);
        setAll({"background.2", "canon.control", "canon.keyTop", "tile.keyHover"}, m_raised);
        setAll({"tile.well", "tile.field"}, m_well);
        setAll({"titlebar.background", "titlebar.gradientTop", "titlebar.gradientBottom",
                "statusbar.gradientTop", "statusbar.gradientBottom"}, m_header);
        setAll({"text.primary", "canon.ink", "tile.ink", "tile.keyInk", "toggle.foreground",
                "menu.ink", "glyph", "appletHeader.title", "appletHeader.titleHover",
                "appletHeader.icon", "appletHeader.iconHover", "titlebar.applet.glyph",
                "titlebar.applet.glyph.hover", "titlebar.caption.glyph",
                "titlebar.caption.glyph.hover", "brand.wordmark", "slider.handle",
                "knob.handle"}, m_text);
        setAll({"text.secondary", "text.label", "canon.inkSoft", "canon.muted", "tile.inkSoft",
                "tile.muted", "control.inactive"}, m_quiet);
        // Small labels use this one too, so it must read as text.
        set(QStringLiteral("tile.off"), readable(mix(m_window, m_text, 0.45), m_surfaces, kText));
        setAll({"text.disabled", "control.unavailable", "toggle.foreground.disabled",
                "button.foreground.disabled"}, m_faint);
        setAll({"border.subtle", "canon.line", "tile.line", "menu.separator"}, m_line);
        setAll({"border.strong", "canon.lineHi", "canon.keyEdge", "tile.keyEdge",
                "toggle.border", "menu.edge"}, m_edge);
        setAll({"accent", "border.accent", "canon.cyan", "canon.keyInk", "canon.keyLit",
                "tile.accent", "tile.onEdge", "toggle.accent.border.checked"}, m_accent);
        setAll({"accent.bright", "canon.aqua"}, m_bright);
        setAll({"accent.dim", "menu.selected", "canon.keyOnDark"}, m_tint);
        setAll({"canon.keyOn", "canon.tabOn", "tile.on", "toggle.accent.background.checked",
                "slider.foreground", "knob.foreground"}, m_fill);
        set(QStringLiteral("canon.onAccent"), m_accentInk);
        setAll({"canon.keyOnInk", "canon.tabOnInk", "tile.onInk",
                "toggle.accent.foreground.checked"}, m_fillInk);

        setAll({"appletHeader.gradientTop", "appletHeader.hoverMid"}, m_raised);
        set(QStringLiteral("appletHeader.hoverTop"), mix(m_raised, m_text, 0.05));
        set(QStringLiteral("appletHeader.gradientMid"), mix(m_raised, m_key, 0.5));
        setAll({"appletHeader.gradientBottom", "appletHeader.hoverBottom"}, m_key);

        // The status bar's words: shown, off, and not available.
        set(QStringLiteral("status.on"), m_accent);
        set(QStringLiteral("status.off"), m_faint);
        set(QStringLiteral("status.unavailable"), mix(m_window, m_text, 0.25));
        set(QStringLiteral("status.value"), m_quiet);
        set(QStringLiteral("status.separator"), m_line);

        // The CW and RTTY decoders color each letter by confidence and it keeps
        // that color, so the pane behind them is dark in every theme.
        const QList<QColor> letters{QColor(0x00, 0xff, 0x88), QColor(0xe0, 0xe0, 0x40),
                                    QColor(0xff, 0x90, 0x20), QColor(0xff, 0x40, 0x40),
                                    QColor(0x5f, 0xc8, 0xff)};
        set(QStringLiteral("decode.ground"),
            moveUntil(m_window, Qt::black, [&letters](const QColor& tried) {
                return std::all_of(letters.begin(), letters.end(), [&tried](const QColor& letter) {
                    return contrastRatio(letter, tried) >= kText;
                });
            }));
        set(QStringLiteral("decode.ink"), letters.first());
        set(QStringLiteral("decode.own"), letters.last());

        // Small keys and lists that are one fixed dark color in every built-in theme.
        set(QStringLiteral("key.ground"), m_key);
        set(QStringLiteral("list.selectedInk"), m_accentInk);
        set(QStringLiteral("key.hover"), m_raised);
        set(QStringLiteral("key.edge"), m_edge);
        set(QStringLiteral("key.ink"), m_text);
        set(QStringLiteral("key.inkSoft"), m_quiet);
        set(QStringLiteral("key.selected"), m_tint);

        // Ours, under the names the stylesheets use.
        const auto ours = [this](const char* token, const char* from) {
            set(QLatin1String(token), base(QLatin1String("color.") + QLatin1String(from)));
        };
        ours("tile.good", "toggle.success.background.checked");
        ours("tile.goodInk", "toggle.success.foreground.checked");
        ours("tile.goodEdge", "toggle.success.border.checked");
        ours("tile.goodHover", "toggle.success.background.checked");
        ours("tile.ok", "toggle.success.background.checked");
        ours("tile.okInk", "toggle.success.foreground.checked");
        ours("tile.okEdge", "toggle.success.border.checked");
        ours("tile.warn", "toggle.warning.background.checked");
        ours("tile.warnInk", "toggle.warning.foreground.checked");
        ours("tile.warnEdge", "toggle.warning.border.checked");
        ours("tile.warnHover", "toggle.warning.background.checked");
        ours("tile.danger", "vfoFlag.txGem");
        ours("tile.dangerHover", "vfoFlag.txGemHot");
        ours("tile.dangerEdge", "vfoFlag.txGemHot");
        set(QStringLiteral("tile.dangerInk"), Qt::white);
        // The transmit indicator. The guard below leaves these alone.
        ours("tx.solid", "vfoFlag.txGem");
        set(QStringLiteral("tx.solidInk"), Qt::white);
        ours("status.good", "accent.success");
        ours("status.warning", "accent.warning");
        ours("status.danger", "accent.danger");
    }

    void guard()
    {
        const auto onSurfaces = [this](const QString& token, double floor) {
            const QColor ink = parsed(m_tokens.value(token));
            if (ink.isValid()) {
                m_tokens.insert(token, readable(ink, m_surfaces, floor).name());
            }
        };
        static const QRegularExpression inks(QStringLiteral(
            "^color\\.(?:accent\\.(?:danger|warning|success|offline)|canon\\.(?:danger"
            "|category\\.\\w+|sparkHot|sparkGold|sparkGoldHot)|networkQuality\\.\\w+|log\\.\\w+"
            "|titlebar\\.(?:status|applet\\.link)\\.\\w+|status\\.(?:good|warning|danger)|tx\\.mox\\.text(?:\\.hover)?"
            "|appletHeader\\.(?:grip|gripHover|pinChecked))$"));
        const QStringList names = m_tokens.keys();
        for (const QString& token : names) {
            if (inks.match(token).hasMatch()) {
                onSurfaces(token, kText);
            }
        }
        onSurfaces(QStringLiteral("color.tx.mox.border"), kControl);

        // A state's text on that state's own fill.
        for (const auto& [ink, fill] : std::array<std::pair<const char*, const char*>, 7>{{
                 {"tile.goodInk", "tile.good"}, {"tile.okInk", "tile.ok"}, {"tile.warnInk", "tile.warn"},
                 {"tile.dangerInk", "tile.danger"},
                 {"toggle.success.foreground.checked", "toggle.success.background.checked"},
                 {"toggle.warning.foreground.checked", "toggle.warning.background.checked"},
                 {"button.danger.foreground.disabled", "button.danger.background.disabled"}}}) {
            const QString prefix = QStringLiteral("color.");
            const QColor on = parsed(m_tokens.value(prefix + QLatin1String(fill)));
            const QColor color = parsed(m_tokens.value(prefix + QLatin1String(ink)));
            // Some keys write these words on their unlit face too. Where no color
            // reads on both, the lit face wins.
            const QColor both = readable(color, {on, m_key, m_raised}, kText);
            set(QLatin1String(ink), contrastRatio(both, on) >= kText
                                        ? both : readable(color, {on}, kText));
        }
    }

    // Applets and dialogs override some colors for their own area. Those follow
    // the theme too, except where the override is a signal: red sliders in the
    // transmit applet, for one.
    QJsonObject scoped(const QJsonObject& scopes, const QString& path) const
    {
        QJsonObject result;
        for (auto it = scopes.begin(); it != scopes.end(); ++it) {
            const QJsonObject scope = it.value().toObject();
            const QString where = path + QLatin1Char('/') + it.key();
            Tokens tokens;
            flatten(scope.value(QLatin1String("tokens")).toObject(), QString(), &tokens);
            const bool signal = where.startsWith(QLatin1String("/applet/"));
            QJsonObject changed;
            for (auto token = tokens.cbegin(); token != tokens.cend(); ++token) {
                changed.insert(token.key(), signal ? token.value()
                                                   : m_tokens.value(token.key(), token.value()));
            }
            const QString checked = QStringLiteral("color.toggle.accent.background.checked");
            if (signal && tokens.contains(checked)) {
                const QColor fill = parsed(tokens.value(checked));
                changed.insert(QStringLiteral("color.toggle.accent.foreground.checked"),
                               readable(m_fillInk, {fill}, kText).name());
            }
            result.insert(it.key(),
                          QJsonObject{{QStringLiteral("tokens"), changed},
                                      {QStringLiteral("scopes"),
                                       scoped(scope.value(QLatin1String("scopes")).toObject(),
                                              where)}});
        }
        return result;
    }

    QJsonObject m_primitives;
    Tokens m_base;
    Tokens m_tokens;
    QJsonObject m_scopes;
    QColor m_window, m_text, m_quiet, m_faint, m_line, m_edge;
    QColor m_key, m_raised, m_well, m_header;
    QColor m_fill, m_fillInk, m_accentInk, m_accent, m_bright, m_tint;
    QList<QColor> m_surfaces;
};

} // namespace

QJsonObject kdeThemeDocument(const PlasmaColorScheme& scheme, const QJsonObject& base,
                             const QJsonObject& dark, const QString& name)
{
    QJsonObject root = Builder(scheme, base).root();
    if (!scheme.isDark()) {
        QJsonObject scopes = root.value(QLatin1String("scopes")).toObject();
        QJsonObject spectrum = scopes.value(QLatin1String("spectrum")).toObject();
        QJsonObject inner = spectrum.value(QLatin1String("scopes")).toObject();
        inner.insert(QLatin1String("vfo"),
                     QJsonObject{{QStringLiteral("tokens"), flagColors(dark)}});
        spectrum.insert(QLatin1String("scopes"), inner);
        scopes.insert(QLatin1String("spectrum"), spectrum);
        root.insert(QLatin1String("scopes"), scopes);
    }
    QJsonObject document = base;
    document.insert(QLatin1String("baseTheme"), base.value(QLatin1String("name")));
    document.insert(QLatin1String("name"), name);
    document.insert(QLatin1String("scopes"),
                    QJsonObject{{QStringLiteral("root"), root}});
    return document;
}

PlasmaColorScheme kdeThemeColors(const QJsonObject& theme)
{
    const QJsonObject primitives = theme.value(QLatin1String("primitives")).toObject();
    Tokens tokens;
    flatten(theme.value(QLatin1String("scopes")).toObject()
                .value(QLatin1String("root")).toObject()
                .value(QLatin1String("tokens")).toObject(), QString(), &tokens);
    return PlasmaColorScheme::fromTokens([&](const QString& token) {
        const QString text = tokens.value(token).toString();
        return QColor(text.startsWith(QLatin1Char('{'))
                          ? primitives.value(text.mid(1, text.size() - 2)).toString() : text);
    });
}

QColor kdePanelColor(const PlasmaColorScheme& scheme)
{
    const QColor window = scheme.color(QLatin1String("Window"), QLatin1String("BackgroundNormal"));
    const QColor text = readable(
        scheme.color(QLatin1String("Window"), QLatin1String("ForegroundNormal")), {window}, kText);
    QColor panel = scheme.color(QLatin1String("Button"), QLatin1String("BackgroundNormal"));
    if (contrastRatio(panel, window) < 1.1) {
        panel = mix(window, text, 0.08);   // flat themes give both one color
    }
    return moveUntil(panel, window, [&text](const QColor& tried) {
        return contrastRatio(text, tried) >= kText;
    });
}

namespace {

QString faded(const QJsonObject& tokens, const char* token, float alpha)
{
    QColor color(tokens.value(QLatin1String(token)).toString());
    color.setAlphaF(alpha);   // the color itself stays, for contrast checks
    return color.name(QColor::HexArgb);
}

// `scope` with tokens added to the area `path` names.
QJsonObject with(QJsonObject scope, QStringList path, const QJsonObject& added)
{
    const QLatin1String key(path.isEmpty() ? "tokens" : "scopes");
    QJsonObject inner = scope.value(key).toObject();
    if (path.isEmpty()) {
        for (auto it = added.begin(); it != added.end(); ++it) {
            inner.insert(it.key(), it.value());
        }
    } else {
        const QString next = path.takeFirst();
        inner.insert(next, with(inner.value(next).toObject(), path, added));
    }
    scope.insert(key, inner);
    return scope;
}

} // namespace

void showPanelArtwork(QJsonObject* document)
{
    QJsonObject scopes = document->value(QLatin1String("scopes")).toObject();
    QJsonObject root = scopes.value(QLatin1String("root")).toObject();
    const QJsonObject tokens = root.value(QLatin1String("tokens")).toObject();
    // The quietest ink and line only just show on the window color, and here more
    // than that lies behind them.
    const QJsonObject ground{{QStringLiteral("color.tile.clear"), faded(tokens, "color.tile.clear", 0.0F)},
                             {QStringLiteral("color.tile.off"), faded(tokens, "color.text.secondary", 1.0F)},
                             {QStringLiteral("color.tile.line"), faded(tokens, "color.text.primary", 0.25F)}};
    root = with(root, {QStringLiteral("applet")}, ground);
    root = with(root, {QStringLiteral("canon"), QStringLiteral("applet")}, ground);
    root = with(root, {QStringLiteral("dialog")}, ground);
    // These share the applets' colors, but no panel lies under them.
    const QJsonObject solid{{QStringLiteral("color.tile.clear"), faded(tokens, "color.tile.clear", 1.0F)}};
    for (const char* name : {"dspPopup", "message", "panadapter", "radios", "station", "titlebar"}) {
        root = with(root, {QStringLiteral("applet"), QLatin1String(name)}, solid);
    }

    // An applet's header lies on its panel too.
    QJsonObject header;
    for (const char* name : {"gradientTop", "gradientMid", "gradientBottom", "bloom"}) {
        header.insert(QStringLiteral("color.appletHeader.") + QLatin1String(name),
                      faded(tokens, "color.background.app", 0.0F));
    }
    for (const char* name : {"hoverTop", "hoverMid", "hoverBottom"}) {
        header.insert(QStringLiteral("color.appletHeader.") + QLatin1String(name),
                      faded(tokens, "color.text.primary", 0.10F));
    }
    root = with(root, {QStringLiteral("titlebar"), QStringLiteral("applet")}, header);
    scopes.insert(QLatin1String("root"), root);
    document->insert(QLatin1String("scopes"), scopes);
}

void showBarArtwork(QJsonObject* document)
{
    QJsonObject scopes = document->value(QLatin1String("scopes")).toObject();
    QJsonObject root = scopes.value(QLatin1String("root")).toObject();
    const QJsonObject tokens = root.value(QLatin1String("tokens")).toObject();
    // The main window's bars let the backdrop through. Text in the quiet ink keeps
    // 4.5:1 on them, so a word this close to that ink keeps 3:1.
    const QColor quiet(tokens.value(QLatin1String("color.text.secondary")).toString());
    const QColor off = moveUntil(QColor(tokens.value(QLatin1String("color.status.off")).toString()),
                                 quiet, [&quiet](const QColor& tried) {
        return contrastRatio(tried, quiet) <= kText / kControl;
    });
    root = with(root, {}, {{QStringLiteral("color.status.off"), off.name()},
                           {QStringLiteral("color.status.grip"), faded(tokens, "color.background.app", 0.0F)}});
    scopes.insert(QLatin1String("root"), root);
    document->insert(QLatin1String("scopes"), scopes);
}

} // namespace AetherSDR
