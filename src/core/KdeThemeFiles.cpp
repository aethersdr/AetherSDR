#include "KdeThemeFiles.h"

#include "KdeThemeDocument.h"
#include "PlasmaThemePackage.h"

#include <QFile>
#include <QJsonDocument>

namespace AetherSDR {

QList<KdeThemeFile> readKdeThemeFile(const QString& path, QString* error)
{
    QList<KdeThemeFile> files;
    const QList<PlasmaThemePackage> themes = PlasmaThemePackage::loadAll(path, error);
    for (const PlasmaThemePackage& theme : themes) {
        files.append({theme.name(), theme.source(), !theme.isColorScheme()});
    }
    return files;
}

QJsonObject loadKdeThemeDocument(const QString& path, const QString& name, QString* error)
{
    const QList<PlasmaThemePackage> themes = PlasmaThemePackage::loadAll(path, error);
    if (themes.isEmpty()) {
        return {};
    }
    QFile darkFile(QStringLiteral(":/themes/default-dark.json"));
    QFile lightFile(QStringLiteral(":/themes/default-light.json"));
    if (!darkFile.open(QIODevice::ReadOnly) || !lightFile.open(QIODevice::ReadOnly)) {
        *error = darkFile.errorString() + lightFile.errorString();
        return {};
    }
    const QJsonObject dark = QJsonDocument::fromJson(darkFile.readAll()).object();
    // In Plasma a style with no colors of its own follows the desktop. Here it
    // gets our dark ones.
    const PlasmaColorScheme colors = themes.first().colors().isValid()
        ? themes.first().colors() : kdeThemeColors(dark);
    QJsonObject document = kdeThemeDocument(colors,
                            colors.isDark()
                                ? dark : QJsonDocument::fromJson(lightFile.readAll()).object(),
                            dark, name);
    if (themes.first().artwork().contains(QStringLiteral("dialogs/background"))) {
        showPanelArtwork(&document);
    }
    if (themes.first().artwork().contains(QStringLiteral("widgets/panel-background"))) {
        showBarArtwork(&document);
    }
    return document;
}

} // namespace AetherSDR
