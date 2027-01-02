#include "KdeThemeFiles.h"

#include "KdeThemeDocument.h"
#include "PlasmaThemePackage.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>

namespace AetherSDR {
namespace {

QList<PlasmaThemePackage> packagesWithColors(const QString& path, QString* error)
{
    const QList<PlasmaThemePackage> themes = PlasmaThemePackage::loadAll(path, error);
    if (!themes.isEmpty() && !themes.first().colors().isValid()) {
        *error = QCoreApplication::translate(
            "KdeThemeFiles", "This Plasma Style has no colors of its own, so there is "
                             "nothing to apply yet.");
        return {};
    }
    return themes;
}

} // namespace

QList<KdeThemeFile> readKdeThemeFile(const QString& path, QString* error)
{
    QList<KdeThemeFile> files;
    const QList<PlasmaThemePackage> themes = packagesWithColors(path, error);
    for (const PlasmaThemePackage& theme : themes) {
        files.append({theme.name(), theme.source(), !theme.isColorScheme()});
    }
    return files;
}

QJsonObject loadKdeThemeDocument(const QString& path, const QString& name, QString* error)
{
    const QList<PlasmaThemePackage> themes = packagesWithColors(path, error);
    if (themes.isEmpty()) {
        return {};
    }
    const PlasmaColorScheme& colors = themes.first().colors();
    QFile darkFile(QStringLiteral(":/themes/default-dark.json"));
    QFile lightFile(QStringLiteral(":/themes/default-light.json"));
    if (!darkFile.open(QIODevice::ReadOnly) || !lightFile.open(QIODevice::ReadOnly)) {
        *error = darkFile.errorString() + lightFile.errorString();
        return {};
    }
    const QJsonObject dark = QJsonDocument::fromJson(darkFile.readAll()).object();
    return kdeThemeDocument(colors,
                            colors.isDark()
                                ? dark : QJsonDocument::fromJson(lightFile.readAll()).object(),
                            dark, name);
}

} // namespace AetherSDR
