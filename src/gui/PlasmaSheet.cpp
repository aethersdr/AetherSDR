#include "PlasmaSheet.h"

#include "core/ThemeManager.h"

#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QWidget>

#include <algorithm>
#include <array>
#include <utility>

namespace AetherSDR {
namespace {

struct Rule {
    QString selectors;
    QString body;
};

struct Declaration {
    QString name;
    QString value;
};

struct Selector {
    QString text;
    QString subject;   // without states and sub-control, such as "QDialog QPushButton#ok"
    QString part;      // sub-control, such as "handle"
    bool hasState{false};
    PlasmaControl control{PlasmaControl::None};
};

struct Kind {
    const char* type;
    PlasmaControl control;
};

constexpr std::array kKinds{
    Kind{"QPushButton", PlasmaControl::Button},
    Kind{"QToolButton", PlasmaControl::Button},
    Kind{"QLineEdit", PlasmaControl::Field},
    Kind{"QAbstractSpinBox", PlasmaControl::Field},
    Kind{"QSpinBox", PlasmaControl::Field},
    Kind{"QDoubleSpinBox", PlasmaControl::Field},
    Kind{"QDateTimeEdit", PlasmaControl::Field},
    Kind{"QDateEdit", PlasmaControl::Field},
    Kind{"QTimeEdit", PlasmaControl::Field},
    Kind{"QComboBox", PlasmaControl::Combo},
    Kind{"QSlider", PlasmaControl::Slider},
    Kind{"QCheckBox", PlasmaControl::Check},
    Kind{"QRadioButton", PlasmaControl::Check},
    Kind{"QScrollBar", PlasmaControl::ScrollBar},
    Kind{"QTabBar", PlasmaControl::Tab},
    Kind{"QProgressBar", PlasmaControl::Progress},
};

// Lets the application's style draw a control that another rule gives a fill.
const QString kHandOver = QStringLiteral(
    "background-color: transparent; -qt-style-features: background-color;");
// Scroll bars, tabs and progress bars with any fill, even a clear one, are
// drawn by Qt itself. Number fields without one get a white box from Qt.
const QString kNoFill = QStringLiteral("background: none;");
const QString kNoTint = QStringLiteral(" alternate-background-color: transparent;");

// Splits at `separator`, but not inside brackets, quotes or {{tokens}}.
QStringList splitOutside(const QString& text, QChar separator)
{
    QStringList parts;
    int depth = 0;
    QChar quote;
    qsizetype from = 0;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (!quote.isNull()) {
            if (c == quote) {
                quote = QChar();
            }
        } else if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            quote = c;
        } else if (QStringLiteral("([{").contains(c)) {
            ++depth;
        } else if (QStringLiteral(")]}").contains(c)) {
            --depth;
        } else if (c == separator && depth == 0) {
            parts.append(text.sliced(from, i - from));
            from = i + 1;
        }
    }
    parts.append(text.sliced(from));
    return parts;
}

// Empty for a sheet that is only declarations. `ok` is false for one this
// can't follow, which is then used as it is.
QList<Rule> parseRules(const QString& sheet, bool* ok)
{
    QList<Rule> rules;
    Rule rule;
    bool inBody = false;
    *ok = true;
    for (qsizetype i = 0; i < sheet.size(); ++i) {
        const QChar c = sheet.at(i);
        QString& into = inBody ? rule.body : rule.selectors;
        if (sheet.sliced(i).startsWith(QLatin1String("{{"))) {
            const qsizetype end = sheet.indexOf(QLatin1String("}}"), i);
            if (end < 0) {
                *ok = false;
                return {};
            }
            into += sheet.sliced(i, end + 2 - i);
            i = end + 1;
        } else if (c == QLatin1Char('{') && !inBody) {
            inBody = true;
        } else if (c == QLatin1Char('}') && inBody) {
            rule.selectors = rule.selectors.trimmed();
            rules.append(std::exchange(rule, {}));
            inBody = false;
        } else if (c == QLatin1Char('{') || c == QLatin1Char('}')) {
            *ok = false;
            return {};
        } else {
            into += c;
        }
    }
    *ok = !inBody;
    return rules;
}

QList<Declaration> parseBody(const QString& body)
{
    QList<Declaration> result;
    const QStringList parts = splitOutside(body, QLatin1Char(';'));
    for (const QString& part : parts) {
        const qsizetype colon = part.indexOf(QLatin1Char(':'));
        if (colon > 0) {
            result.append({part.first(colon).trimmed().toLower(), part.sliced(colon + 1).trimmed()});
        }
    }
    return result;
}

PlasmaControl controlOf(const QWidget* widget)
{
    for (const Kind& kind : kKinds) {
        if (widget->inherits(kind.type)) {
            return kind.control;
        }
    }
    return PlasmaControl::None;
}

Selector parseSelector(const QString& text, const QWidget* widget)
{
    Selector s;
    s.text = text.trimmed();
    const qsizetype part = s.text.indexOf(QLatin1String("::"));
    QString head = s.text;
    if (part >= 0) {
        static const QRegularExpression states(QStringLiteral(":[!\\w-]+"));
        const QString tail = s.text.sliced(part + 2);
        s.part = tail.section(QLatin1Char(':'), 0, 0);
        QString rest = tail.sliced(s.part.size());
        // Which way a control lies is not a state.
        rest.remove(QLatin1String(":horizontal")).remove(QLatin1String(":vertical"));
        s.hasState = states.match(rest).hasMatch();
        head = s.text.first(part);
    }
    // States follow the last compound; a colon inside [property="a:b"] does not count.
    int depth = 0;
    qsizetype last = 0;
    qsizetype state = -1;
    for (qsizetype i = 0; i < head.size(); ++i) {
        const QChar c = head.at(i);
        if (c == QLatin1Char('[')) {
            ++depth;
        } else if (c == QLatin1Char(']')) {
            --depth;
        } else if (depth == 0 && (c.isSpace() || c == QLatin1Char('>'))) {
            last = i + 1;
            state = -1;
        } else if (depth == 0 && c == QLatin1Char(':') && state < 0) {
            state = i;
        }
    }
    if (state >= 0) {
        QString states = head.sliced(state);
        states.remove(QLatin1String(":horizontal")).remove(QLatin1String(":vertical"));
        s.hasState = s.hasState || !states.isEmpty();
    }
    s.subject = state >= 0 ? head.first(state) : head;
    const QString compound = s.subject.sliced(qMin(last, s.subject.size()));
    static const QRegularExpression type(QStringLiteral("^\\w+"));
    const QString name = type.match(compound).captured();
    if (name.isEmpty()) {
        // "#name", "[property]", ".class" or "*": only the widget can tell.
        s.control = last == 0 && widget ? controlOf(widget) : PlasmaControl::None;
        return s;
    }
    for (const Kind& kind : kKinds) {
        if (name == QLatin1String(kind.type)) {
            s.control = kind.control;
        }
    }
    return s;
}

bool isClear(const QString& value)
{
    return value == QLatin1String("none") || value == QLatin1String("transparent");
}

// A fill whose color means something. Everything else is decoration, and the
// theme's artwork takes its place.
QColor meaningOf(const QWidget* widget, const QString& value, const PlasmaSheetRules& rules)
{
    static const QRegularExpression token(QStringLiteral("\\{\\{\\s*([\\w.]+)"));
    static const QRegularExpression ours(QStringLiteral(
        "^color\\.(?:tile\\.(?:good|ok|warn|danger)|key\\.on\\b|toggle\\.(?:success|warning)|tx\\b"
        "|accent\\.(?:warning|danger|success|offline)|background\\.(?:tx|success|warning)"
        "|button\\.danger|canon\\.(?:danger|category|spark)|status\\.(?:good|warning|danger)"
        "|accessory|slice|spe|networkQuality|vfoFlag\\.tx)"));
    static const QRegularExpression color(QStringLiteral("#[0-9a-fA-F]{3,8}\\b|rgba?\\([^)]*\\)"));
    const auto first = [](const QString& text) {
        const QString found = color.match(text).captured();
        if (!found.startsWith(QLatin1String("rgb"))) {
            return QColor(found);
        }
        const QStringList parts = found.section(QLatin1Char('('), 1).chopped(1).split(QLatin1Char(','));
        return parts.size() < 3 ? QColor()
                                : QColor(qBound(0, parts.at(0).trimmed().toInt(), 255),
                                         qBound(0, parts.at(1).trimmed().toInt(), 255),
                                         qBound(0, parts.at(2).trimmed().toInt(), 255));
    };
    QColor fill = first(rules.resolve(widget, value));
    if (!fill.isValid()) {
        return {};
    }
    fill.setAlpha(255);
    const QString name = token.match(value).captured(1);
    if (!name.isEmpty()) {
        if (ours.match(name).hasMatch()) {
            return fill;
        }
        // An applet may give an ordinary token a color of its own, such as the
        // red sliders under transmit.
        const QColor everywhere = first(rules.resolve(nullptr, QStringLiteral("{{%1}}").arg(name)));
        return everywhere.isValid() && everywhere.rgb() != fill.rgb() ? fill : QColor();
    }
    // Written out in our sheet: greys and blues are our old decoration.
    const int hue = fill.hsvHue();
    return rules.isSliceColor(fill) || (fill.hsvSaturation() > 90 && (hue < 165 || hue > 255))
        ? fill : QColor();
}

QString tint(const QColor& color)
{
    if (!color.isValid()) {
        return kNoTint;
    }
    QColor marked = color;
    marked.setAlpha(kPlasmaTintAlpha);
    return QStringLiteral(" alternate-background-color: %1;").arg(marked.name(QColor::HexArgb));
}

// The 1 px border we take out was part of the control's size.
QString widened(const QString& padding)
{
    static const QRegularExpression pixels(QStringLiteral("^(\\d+)(?:px)?$"));
    QStringList sides = padding.simplified().split(QLatin1Char(' '));
    for (QString& side : sides) {
        const auto match = pixels.match(side);
        if (!match.hasMatch()) {
            return padding;
        }
        side = QStringLiteral("%1px").arg(match.captured(1).toInt() + 1);
    }
    return sides.join(QLatin1Char(' '));
}

const QString* backgroundIn(const QList<Declaration>& body)
{
    const QString* found = nullptr;
    for (const Declaration& d : body) {
        if (d.name == QLatin1String("background") || d.name == QLatin1String("background-color")) {
            found = &d.value;
        }
    }
    return found;
}

// A button or field meant to look like plain text or a bare icon.
bool isBare(const QList<Declaration>& body)
{
    bool noBorder = false;
    for (const Declaration& d : body) {
        if (d.name == QLatin1String("border")) {
            noBorder = d.value.startsWith(QLatin1String("none")) || d.value.startsWith(QLatin1Char('0'));
        }
    }
    const QString* fill = backgroundIn(body);
    return noBorder && (!fill || isClear(*fill));
}

// A button that shows a color the operator picked: a fixed fill and no text color.
bool isSwatch(const QList<Declaration>& body)
{
    const QString* fill = backgroundIn(body);
    return fill && (fill->startsWith(QLatin1Char('#')) || fill->startsWith(QLatin1String("rgb")))
        && std::none_of(body.cbegin(), body.cend(), [](const Declaration& d) {
               return d.name == QLatin1String("color");
           });
}

// The rule's replacement: a selector and a body, or nothing.
Rule replaced(const Selector& s, const QList<Declaration>& body, const QWidget* widget,
              const PlasmaSheetRules& rules)
{
    const QString* fill = backgroundIn(body);
    const QColor meaning = fill ? meaningOf(widget, *fill, rules) : QColor();
    if (s.control == PlasmaControl::ScrollBar) {
        return {};
    }
    if (!s.part.isEmpty() && s.control != PlasmaControl::Tab) {
        // Handles, arrows, indicators and bars are all artwork. Only a color
        // that means something survives, as the whole control's tint.
        QString kept;
        if (s.control == PlasmaControl::Check) {
            for (const Declaration& d : body) {
                if (d.name == QLatin1String("width") || d.name == QLatin1String("height")) {
                    kept += d.name + QStringLiteral(": ") + d.value + QLatin1Char(';');
                }
            }
            if (!kept.isEmpty()) {
                return {s.text, kept};
            }
        }
        if (!meaning.isValid() || (s.hasState && s.control != PlasmaControl::Check)) {
            return {};
        }
        QString owner = s.subject;
        if (s.control == PlasmaControl::Check) {
            owner += QLatin1String(":checked");
        }
        return {owner, tint(meaning)};
    }

    QString kept;
    bool padded = false;
    for (const Declaration& d : body) {
        if (d.name.startsWith(QLatin1String("border")) || d.name.startsWith(QLatin1String("background"))
            || d.name.startsWith(QLatin1String("outline"))) {
            continue;
        }
        QString value = d.value;
        if (d.name == QLatin1String("padding")) {
            padded = true;
            if (s.control != PlasmaControl::Combo) {   // its arrow already takes more room
                value = widened(value);
            }
        }
        if (s.control == PlasmaControl::Tab
            && (d.name.startsWith(QLatin1String("padding")) || d.name.startsWith(QLatin1String("margin")))) {
            continue;   // with either, Qt would not ask the style for the tab
        }
        if (s.control == PlasmaControl::Field && d.name == QLatin1String("color")) {
            static const QRegularExpression hex(QStringLiteral("#[0-9a-fA-F]{3,8}\\b"));
            const QColor ink(hex.match(rules.resolve(widget, value)).captured());
            if (ink.isValid()) {
                value = rules.fieldInk(ink).name();
            }
        }
        kept += d.name + QStringLiteral(": ") + value + QLatin1Char(';');
    }
    if (s.control == PlasmaControl::Tab) {
        return {s.text, kept + kNoFill};
    }
    if (!s.hasState) {
        kept += s.control == PlasmaControl::Progress ? kNoFill : kHandOver;
        if (!padded && s.control != PlasmaControl::Slider && s.control != PlasmaControl::Check) {
            kept += QLatin1String("padding: 1px;");
        }
    }
    if (fill || !s.hasState) {
        kept += tint(meaning);
    }
    return {s.text, kept};
}

const QStringList kFilled{QStringLiteral("QAbstractButton"), QStringLiteral("QLineEdit"),
                          QStringLiteral("QAbstractSpinBox"), QStringLiteral("QComboBox"),
                          QStringLiteral("QSlider")};
const QStringList kUnfilled{QStringLiteral("QScrollBar"), QStringLiteral("QProgressBar"),
                            QStringLiteral("QTabBar")};

QString listed(const QStringList& types, const QString& before = {})
{
    QStringList list;
    for (const QString& type : types) {
        list.append(before + type);
    }
    return list.join(QLatin1String(", "));
}

} // namespace

bool isOverSpectrum(const QWidget* widget)
{
    for (const QWidget* w = widget; w; w = w->parentWidget()) {
        if (w->inherits("AetherSDR::SpectrumWidget") || w->inherits("AetherSDR::VfoWidget")
            || w->inherits("AetherSDR::SpectrumOverlayMenu")) {
            return true;
        }
        if (w->isWindow()) {
            return false;
        }
    }
    return false;
}

QString plasmaSheet(const QWidget* widget, const QString& sheet, const PlasmaSheetRules& rules)
{
    if (!widget || !sheet.contains(QLatin1Char(':')) || isOverSpectrum(widget)) {
        return sheet;
    }
    static const QRegularExpression comments(QStringLiteral("/\\*.*?\\*/"),
                                             QRegularExpression::DotMatchesEverythingOption);
    QString text = sheet;
    text.remove(comments);
    bool ok = false;
    const QList<Rule> parsed = parseRules(text, &ok);
    if (!ok) {
        return sheet;
    }
    if (parsed.isEmpty()) {
        // Declarations for the widget itself.
        Selector self;
        self.control = controlOf(widget);
        const QList<Declaration> body = parseBody(text);
        if (self.control == PlasmaControl::None || !rules.hasArtwork(self.control)
            || (self.control != PlasmaControl::Slider && isBare(body))
            || (self.control == PlasmaControl::Button && isSwatch(body))) {
            return sheet;
        }
        return replaced(self, body, widget, rules).body;
    }

    struct Parsed {
        QList<Selector> selectors;
        QList<Declaration> body;
    };
    QList<Parsed> list;
    QSet<QString> bare;
    for (const Rule& rule : parsed) {
        Parsed p;
        p.body = parseBody(rule.body);
        const QStringList selectors = splitOutside(rule.selectors, QLatin1Char(','));
        for (const QString& one : selectors) {
            p.selectors.append(parseSelector(one, widget));
            const Selector& s = p.selectors.constLast();
            const bool canBeBare = s.control == PlasmaControl::Button || s.control == PlasmaControl::Field
                || s.control == PlasmaControl::Combo;
            if (canBeBare && !s.hasState && s.part.isEmpty()
                && (isBare(p.body) || (s.control == PlasmaControl::Button && isSwatch(p.body)))) {
                bare.insert(s.subject);
            }
            // A checkbox or radio button without its box is a key of our own.
            if (s.control == PlasmaControl::Check && s.part == QLatin1String("indicator")
                && std::any_of(p.body.cbegin(), p.body.cend(), [](const Declaration& d) {
                       return d.name == QLatin1String("width") && d.value.startsWith(QLatin1Char('0'));
                   })) {
                bare.insert(s.subject);
            }
        }
        list.append(p);
    }

    // A window's sheet also reaches the controls over its spectrum. Those keep
    // our own look.
    const QString overSpectrum = QStringLiteral("AetherSDR--SpectrumWidget ");
    const bool holdsSpectrum = widget->isWindow() || widget->inherits("AetherSDR::PanadapterApplet");
    QString out;
    const auto emitRule = [&out](const QString& selectors, const QString& body) {
        out += selectors + QLatin1String(" { ") + body + QLatin1String(" }\n");
    };
    for (qsizetype i = 0; i < list.size(); ++i) {
        const Parsed& p = list.at(i);
        QStringList same;
        QStringList original;
        QList<Rule> changed;
        bool all = false;
        for (const Selector& s : p.selectors) {
            all = all || s.text == QLatin1String("QWidget") || s.text == QLatin1String("*");
            if (s.control == PlasmaControl::None || !rules.hasArtwork(s.control)
                || bare.contains(s.subject)) {
                same.append(s.text);
                continue;
            }
            original.append(overSpectrum + s.text);
            const Rule rule = replaced(s, p.body, widget, rules);
            if (!rule.body.isEmpty()) {
                changed.append(rule);
            }
        }
        if (!same.isEmpty()) {
            emitRule(same.join(QLatin1String(", ")), parsed.at(i).body);
        }
        for (const Rule& rule : std::as_const(changed)) {
            emitRule(rule.selectors, rule.body);
        }
        if (holdsSpectrum && !original.isEmpty()) {
            emitRule(original.join(QLatin1String(", ")), parsed.at(i).body);
        }
        // "QWidget" gives every control a fill too, and maybe a border.
        const QString* fill = all ? backgroundIn(p.body) : nullptr;
        const bool border = all && std::any_of(p.body.cbegin(), p.body.cend(), [](const Declaration& d) {
            return d.name.startsWith(QLatin1String("border"));
        });
        if (border) {
            emitRule(listed(kFilled + kUnfilled), QStringLiteral("border: native;"));
        }
        if (fill) {
            emitRule(listed(kFilled), kHandOver + kNoTint);
            emitRule(listed(kUnfilled), kNoFill + kNoTint);
            if (holdsSpectrum) {
                emitRule(listed(kFilled + kUnfilled, overSpectrum),
                         QStringLiteral("background-color: ") + *fill);
            }
        }
    }
    return out;
}

} // namespace AetherSDR
