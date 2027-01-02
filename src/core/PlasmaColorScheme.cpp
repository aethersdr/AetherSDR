#include "PlasmaColorScheme.h"

#include <QStringList>

#include <array>

namespace AetherSDR {
namespace {

struct Mapping {
    const char* token;
    const char* set;
    const char* role;
    // A role drawn over this much of the set's background: KDE has no border
    // colors, so borders are a faint version of the text color.
    double strength;
};

constexpr std::array kMappings{
    Mapping{"color.background.app", "Window", "BackgroundNormal", 1.0},
    Mapping{"color.background.0", "Window", "BackgroundNormal", 1.0},
    Mapping{"color.background.1", "Button", "BackgroundNormal", 1.0},
    Mapping{"color.background.2", "Window", "BackgroundAlternate", 1.0},
    Mapping{"color.text.primary", "Window", "ForegroundNormal", 1.0},
    Mapping{"color.text.secondary", "Window", "ForegroundInactive", 1.0},
    Mapping{"color.text.label", "Window", "ForegroundInactive", 1.0},
    Mapping{"color.border.subtle", "Window", "ForegroundNormal", 0.15},
    Mapping{"color.border.strong", "Window", "ForegroundNormal", 0.30},
    Mapping{"color.border.accent", "Window", "DecorationFocus", 1.0},
    Mapping{"color.accent", "Selection", "BackgroundNormal", 1.0},
    Mapping{"color.accent.bright", "Window", "DecorationHover", 1.0},
    Mapping{"color.accent.dim", "Selection", "BackgroundNormal", 0.6},
    Mapping{"color.slider.background", "Window", "ForegroundNormal", 0.25},
    Mapping{"color.slider.foreground", "Selection", "BackgroundNormal", 1.0},
    Mapping{"color.slider.handle", "Selection", "BackgroundNormal", 1.0},
};

QColor parseColor(const QString& text)
{
    if (text.startsWith(QLatin1Char('#'))) {
        return QColor(text);
    }
    const QStringList parts = text.split(QLatin1Char(','));
    if (parts.size() != 3 && parts.size() != 4) {
        return {};
    }
    std::array<int, 4> channels{0, 0, 0, 255};
    for (qsizetype i = 0; i < parts.size(); ++i) {
        bool ok = false;
        const int value = parts.at(i).trimmed().toInt(&ok);
        if (!ok || value < 0 || value > 255) {
            return {};
        }
        channels[static_cast<size_t>(i)] = value;
    }
    return QColor(channels[0], channels[1], channels[2], channels[3]);
}

QColor blend(const QColor& over, const QColor& under, double strength)
{
    const auto mix = [strength](int a, int b) {
        return qRound(a * strength + b * (1.0 - strength));
    };
    return QColor(mix(over.red(), under.red()), mix(over.green(), under.green()),
                  mix(over.blue(), under.blue()));
}

} // namespace

bool PlasmaColorScheme::parse(const QByteArray& text)
{
    m_colors.clear();
    m_name.clear();
    QString group;
    const QStringList lines = QString::fromUtf8(text).split(QLatin1Char('\n'));
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (line.startsWith(QLatin1Char('['))) {
            group = line;
            continue;
        }
        const qsizetype equals = line.indexOf(QLatin1Char('='));
        if (equals <= 0 || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        const QString key = line.left(equals).trimmed();
        const QString value = line.mid(equals + 1).trimmed();
        if (group == QLatin1String("[General]") && key == QLatin1String("Name")) {
            m_name = value;
        }
        // "[Colors:Header][Inactive]" is a variant of a set, not a set.
        if (!group.startsWith(QLatin1String("[Colors:"))
            || group.count(QLatin1Char('[')) != 1
            || !group.endsWith(QLatin1Char(']'))) {
            continue;
        }
        const QColor color = parseColor(value);
        if (color.isValid()) {
            m_colors.insert(group.sliced(8, group.size() - 9) + QLatin1Char('/') + key,
                            color);
        }
    }
    if (!m_colors.contains(QStringLiteral("Window/BackgroundNormal"))
        || !m_colors.contains(QStringLiteral("Window/ForegroundNormal"))) {
        m_colors.clear();
        return false;
    }
    return true;
}

PlasmaColorScheme PlasmaColorScheme::fromTokens(
    const std::function<QColor(const QString& token)>& tokenColor)
{
    PlasmaColorScheme scheme;
    for (const Mapping& mapping : kMappings) {
        const QString key = QLatin1String(mapping.set) + QLatin1Char('/')
            + QLatin1String(mapping.role);
        const QColor value = tokenColor(QString::fromLatin1(mapping.token));
        if (mapping.strength == 1.0 && value.isValid() && !scheme.m_colors.contains(key)) {
            scheme.m_colors.insert(key, value);
        }
    }
    return scheme;
}

QColor PlasmaColorScheme::color(const QString& set, const QString& role) const
{
    const QColor value = translucentColor(set, role);
    const QColor under = m_colors.value(QStringLiteral("Window/BackgroundNormal"));
    return value.isValid() ? blend(value, under, value.alphaF()) : value;
}

QColor PlasmaColorScheme::translucentColor(const QString& set, const QString& role) const
{
    for (const QString& from : {set, QStringLiteral("Window")}) {
        const auto it = m_colors.constFind(from + QLatin1Char('/') + role);
        if (it != m_colors.constEnd()) {
            return it.value();
        }
    }
    if (role.startsWith(QLatin1String("Decoration"))) {
        return translucentColor(QStringLiteral("Selection"),
                                QStringLiteral("BackgroundNormal"));
    }
    return m_colors.value(role.startsWith(QLatin1String("Background"))
                              ? QStringLiteral("Window/BackgroundNormal")
                              : QStringLiteral("Window/ForegroundNormal"));
}

bool PlasmaColorScheme::isDark() const
{
    return color(QStringLiteral("Window"), QStringLiteral("BackgroundNormal"))
               .lightness() < 128;
}

QHash<QString, QColor> PlasmaColorScheme::tokens() const
{
    QHash<QString, QColor> result;
    if (!isValid()) {
        return result;
    }
    for (const Mapping& mapping : kMappings) {
        const QString set = QString::fromLatin1(mapping.set);
        const QColor value = color(set, QString::fromLatin1(mapping.role));
        const QColor under =
            color(QStringLiteral("Window"), QStringLiteral("BackgroundNormal"));
        result.insert(QString::fromLatin1(mapping.token),
                      mapping.strength < 1.0 ? blend(value, under, mapping.strength)
                                             : value);
    }
    return result;
}

} // namespace AetherSDR
