#pragma once

#include "PlasmaColorScheme.h"

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QtGlobal>

#include <optional>

namespace AetherSDR {

// What a download may unpack to. The largest of the store's 30 most popular
// Plasma Styles is 1.9 MB packed and 5.3 MB unpacked.
struct PlasmaThemeLimits {
    qint64 maxDownloadBytes{32LL * 1024 * 1024};
    qint64 maxFileBytes{8LL * 1024 * 1024};
    qint64 maxTotalBytes{64LL * 1024 * 1024};
    int maxFiles{4096};
    int maxFolderDepth{12};
};

// A KDE theme as downloaded from store.kde.org (RFC #8394): a Plasma Style
// archive, or a color scheme on its own.
//
// Everything is read into memory; nothing from the archive is written to disk
// or run. An archive with a link, or a path that leaves its folder, is refused.
class PlasmaThemePackage {
public:
    // Empty, with a message for the user in `error`, when it can't be used.
    static std::optional<PlasmaThemePackage> load(const QString& path, QString* error,
                                                  const PlasmaThemeLimits& limits = {});

    // Every theme in the file. Store downloads often hold a light and a dark
    // version, or one scheme per highlight color.
    static QList<PlasmaThemePackage> loadAll(const QString& path, QString* error,
                                             const PlasmaThemeLimits& limits = {});

    QString name() const { return m_name; }
    QString author() const { return m_author; }
    QString license() const { return m_license; }

    // Not valid for a style that follows the desktop's colors. Give it some
    // with setColors() before drawing.
    const PlasmaColorScheme& colors() const { return m_colors; }
    void setColors(const PlasmaColorScheme& colors) { m_colors = colors; }

    // Checked SVG by KDE's name for it, such as "widgets/button".
    const QHash<QString, QByteArray>& artwork() const { return m_artwork; }
    bool hasArtwork() const { return !m_artwork.isEmpty(); }

    // A file holding this one theme: the scheme's text, or the style's archive.
    QByteArray source() const { return m_source; }
    bool isColorScheme() const { return m_isColorScheme; }

private:
    void readMetadata(const QHash<QString, QByteArray>& files, const QString& root);

    QString m_name;
    QString m_author;
    QString m_license;
    PlasmaColorScheme m_colors;
    QHash<QString, QByteArray> m_artwork;
    QByteArray m_source;
    bool m_isColorScheme{false};
};

} // namespace AetherSDR
