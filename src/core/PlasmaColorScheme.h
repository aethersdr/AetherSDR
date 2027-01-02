#pragma once

#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QString>

#include <functional>

namespace AetherSDR {

// The colors of a KDE theme: a Plasma Style's `colors` file or a stand-alone
// `.colors` file (RFC #8394).
class PlasmaColorScheme {
public:
    // False when the text has no usable window background and text color.
    bool parse(const QByteArray& text);

    // For a style with no colors of its own. In Plasma such a style takes the
    // desktop's colors; here it takes the active theme's.
    static PlasmaColorScheme fromTokens(
        const std::function<QColor(const QString& token)>& tokenColor);

    bool isValid() const { return !m_colors.isEmpty(); }
    QString name() const { return m_name; }

    // `set` is "Window", "Button", "View", "Selection", "Tooltip", "Header" or
    // "Complementary"; `role` is KDE's key, such as "BackgroundNormal". A color
    // the theme leaves out comes from its Window set. Always opaque: a see-through
    // color is returned as it looks over the window background.
    QColor color(const QString& set, const QString& role) const;

    // The same color as the theme wrote it, which may be see-through.
    QColor translucentColor(const QString& set, const QString& role) const;

    bool isDark() const;

    // The value of every AetherSDR token a KDE theme may set. Transmit,
    // warning, error and success colors, slices, meters, the spectrum and the
    // waterfall are not in the table, so a download cannot change them.
    QHash<QString, QColor> tokens() const;

private:
    QHash<QString, QColor> m_colors;   // "Window/BackgroundNormal"
    QString m_name;
};

} // namespace AetherSDR
