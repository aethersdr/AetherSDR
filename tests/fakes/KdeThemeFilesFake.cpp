// For tests that compile ThemeManager by itself: no KDE themes, so no archive
// reader to link. plasma_theme_package_test covers the real one.
#include "core/KdeThemeFiles.h"

namespace AetherSDR {

QList<KdeThemeFile> readKdeThemeFile(const QString&, QString* error)
{
    *error = QStringLiteral("KDE themes are not part of this test.");
    return {};
}

QJsonObject loadKdeThemeDocument(const QString&, const QString&, QString* error)
{
    *error = QStringLiteral("KDE themes are not part of this test.");
    return {};
}

} // namespace AetherSDR
