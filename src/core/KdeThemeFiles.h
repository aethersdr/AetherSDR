#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>

namespace AetherSDR {

// ThemeManager's whole view of KDE themes (RFC #8394). Kept apart so the tests
// that compile ThemeManager by itself need no archive reader.

struct KdeThemeFile {
    QString name;
    QByteArray source;      // a file holding this one theme
    bool hasArtwork{false}; // a Plasma Style, not only colors
};

// The themes in a download. Empty, with a message for the user in `error`, when
// there is none AetherSDR can use.
QList<KdeThemeFile> readKdeThemeFile(const QString& path, QString* error);

// The AetherSDR theme document for an installed KDE theme, built from our dark
// or our light theme to match its window. Empty, with `error` set, on failure.
QJsonObject loadKdeThemeDocument(const QString& path, const QString& name, QString* error);

} // namespace AetherSDR
