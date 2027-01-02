#include "PlasmaThemePackage.h"

#include "LogManager.h"
#include "PlasmaSvgSanitizer.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <archive.h>
#include <archive_entry.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <memory>

namespace AetherSDR {
namespace {

using Files = QHash<QString, QByteArray>;

struct ArchiveCloser {
    void operator()(archive* a) const { archive_read_free(a); }
};

QString tr(const char* text)
{
    return QCoreApplication::translate("PlasmaThemePackage", text);
}

// Empty for a path that leaves the archive's own folder.
QString cleanEntryPath(QString path, int maxDepth)
{
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (path.startsWith(QLatin1Char('/')) || path.contains(QLatin1Char(':'))
        || path.contains(QChar::Null)) {
        return {};
    }
    QStringList kept;
    for (const QString& part : path.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part == QLatin1String("..")) {
            return {};
        }
        if (part != QLatin1String(".")) {
            kept.append(part);
        }
    }
    return kept.size() > maxDepth ? QString() : kept.join(QLatin1Char('/'));
}

bool isArchive(const QByteArray& data)
{
    return data.startsWith("\x1f\x8b") || data.startsWith("PK\x03\x04")
        || data.startsWith(QByteArrayView("\xfd" "7zXZ\0", 6))
        || data.sliced(qMin<qsizetype>(data.size(), 257)).startsWith("ustar");
}

bool readArchive(const QByteArray& data, const PlasmaThemeLimits& limits,
                 Files* files, QString* error)
{
    const auto fail = [error](const char* message) {
        *error = tr(message);
        return false;
    };
    const std::unique_ptr<archive, ArchiveCloser> in(archive_read_new());
    if (!in) {
        return fail("There is not enough memory to open this theme.");
    }
    archive_read_support_filter_gzip(in.get());
    archive_read_support_filter_xz(in.get());
    archive_read_support_format_tar(in.get());
    archive_read_support_format_zip(in.get());
    if (archive_read_open_memory(in.get(), data.constData(),
                                 static_cast<size_t>(data.size())) != ARCHIVE_OK) {
        return fail("This file is not a theme AetherSDR can open. Use the .tar.gz, "
                    ".tar.xz, .zip or .colors file from store.kde.org.");
    }

    qint64 total = 0;
    int count = 0;
    QByteArray chunk(64 * 1024, Qt::Uninitialized);
    for (;;) {
        archive_entry* entry = nullptr;
        const int status = archive_read_next_header(in.get(), &entry);
        if (status == ARCHIVE_EOF) {
            return true;
        }
        if (status != ARCHIVE_OK && status != ARCHIVE_WARN) {
            return fail("This theme file is damaged. Download it again.");
        }
        if (++count > limits.maxFiles) {
            return fail("This theme has too many files to open safely.");
        }
        const char* utf8 = archive_entry_pathname_utf8(entry);
        const char* raw = utf8 ? utf8 : archive_entry_pathname(entry);
        const QString path = cleanEntryPath(QString::fromUtf8(raw ? raw : ""),
                                            limits.maxFolderDepth);
        const auto type = archive_entry_filetype(entry);
        if (type == AE_IFDIR) {
            continue;
        }
        if (path.isEmpty() || type != AE_IFREG || archive_entry_hardlink(entry)) {
            return fail("This theme contains a link, or a file that points outside "
                        "its own folder, so it was not opened.");
        }
        // Skipped files are read too, so they count toward the total.
        QByteArray content;
        for (;;) {
            const la_ssize_t got = archive_read_data(
                in.get(), chunk.data(), static_cast<size_t>(chunk.size()));
            if (got < 0) {
                return fail("This theme file is damaged. Download it again.");
            }
            if (got == 0) {
                break;
            }
            total += got;
            if (total > limits.maxTotalBytes
                || content.size() + got > limits.maxFileBytes) {
                return fail("This theme is too large to open safely.");
            }
            content.append(chunk.constData(), got);
        }
        files->insert(path, content);
    }
}

// A .svgz file is gzip by name only: some themes ship plain SVG in it.
QByteArray unpackSvg(const QByteArray& data, qint64 limit)
{
    if (!data.startsWith("\x1f\x8b")) {
        return data;
    }
    z_stream stream{};
    if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
        return {};
    }
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.constData()));
    stream.avail_in = static_cast<uInt>(data.size());
    QByteArray result;
    std::array<char, 64 * 1024> chunk{};
    int status = Z_OK;
    while (status == Z_OK && result.size() <= limit) {
        stream.next_out = reinterpret_cast<Bytef*>(chunk.data());
        stream.avail_out = static_cast<uInt>(chunk.size());
        status = inflate(&stream, Z_NO_FLUSH);
        result.append(chunk.data(),
                      static_cast<qsizetype>(chunk.size() - stream.avail_out));
    }
    inflateEnd(&stream);
    return status == Z_STREAM_END && result.size() <= limit ? result : QByteArray();
}

// The folder that holds widgets/ or dialogs/, from the shortest such path, so
// a style's own opaque/widgets/ is never taken for the style.
std::optional<QString> findStyleRoot(const Files& files)
{
    std::optional<QString> best;
    for (auto it = files.keyBegin(); it != files.keyEnd(); ++it) {
        const QString path = QLatin1Char('/') + *it;
        for (const auto folder : {QLatin1String("/widgets/"), QLatin1String("/dialogs/")}) {
            const qsizetype at = path.indexOf(folder);
            if (at < 0 || !(path.endsWith(QLatin1String(".svg"))
                            || path.endsWith(QLatin1String(".svgz")))) {
                continue;
            }
            const QString root = path.left(at + 1).mid(1);
            if (!best || root.size() < best->size()
                || (root.size() == best->size() && root < *best)) {
                best = root;
            }
        }
    }
    return best;
}

} // namespace

void PlasmaThemePackage::readMetadata(const Files& files, const QString& root)
{
    const auto json = files.constFind(root + QStringLiteral("metadata.json"));
    if (json != files.constEnd()) {
        const QJsonObject plugin = QJsonDocument::fromJson(json.value())
                                       .object()
                                       .value(QLatin1String("KPlugin"))
                                       .toObject();
        m_name = plugin.value(QLatin1String("Name")).toString();
        m_license = plugin.value(QLatin1String("License")).toString();
        m_author = plugin.value(QLatin1String("Authors"))
                       .toArray()
                       .first()
                       .toObject()
                       .value(QLatin1String("Name"))
                       .toString();
    }
    const auto desktop = files.constFind(root + QStringLiteral("metadata.desktop"));
    if (!m_name.isEmpty() || desktop == files.constEnd()) {
        return;
    }
    const QStringList lines =
        QString::fromUtf8(desktop.value()).split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        const QString key = line.section(QLatin1Char('='), 0, 0).trimmed();
        const QString value = line.section(QLatin1Char('='), 1).trimmed();
        if (key == QLatin1String("Name")) {
            m_name = value;
        } else if (key == QLatin1String("X-KDE-PluginInfo-Author")) {
            m_author = value;
        } else if (key == QLatin1String("X-KDE-PluginInfo-License")) {
            m_license = value;
        }
    }
}

std::optional<PlasmaThemePackage> PlasmaThemePackage::load(
    const QString& path, QString* error, const PlasmaThemeLimits& limits)
{
    QList<PlasmaThemePackage> themes = loadAll(path, error, limits);
    return themes.isEmpty() ? std::nullopt : std::optional(themes.takeFirst());
}

QList<PlasmaThemePackage> PlasmaThemePackage::loadAll(
    const QString& path, QString* error, const PlasmaThemeLimits& limits)
{
    QString ignored;
    QString& message = error ? *error : ignored;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        message = tr("The theme file could not be read.");
        return {};
    }
    const QByteArray data = file.read(limits.maxDownloadBytes + 1);
    if (data.size() > limits.maxDownloadBytes) {
        message = tr("This theme is too large to open safely.");
        return {};
    }

    PlasmaThemePackage theme;
    theme.m_source = data;
    const QString fallbackName = QFileInfo(path).fileName().section(QLatin1Char('.'), 0, 0);

    const auto colorScheme = [](const QByteArray& text, const QString& otherwise) {
        PlasmaThemePackage scheme;
        scheme.m_isColorScheme = true;
        scheme.m_source = text;
        if (scheme.m_colors.parse(text)) {
            scheme.m_name = scheme.m_colors.name().isEmpty() ? otherwise
                                                             : scheme.m_colors.name();
        }
        return scheme;
    };

    // A bare .colors file is text; every other download is an archive.
    if (!isArchive(data)) {
        const PlasmaThemePackage scheme = colorScheme(data, fallbackName);
        if (scheme.colors().isValid()) {
            return {scheme};
        }
    }

    Files files;
    if (!readArchive(data, limits, &files, &message)) {
        return {};
    }

    const std::optional<QString> root = findStyleRoot(files);
    if (!root) {
        QStringList names = files.keys();
        names.sort(Qt::CaseInsensitive);
        QList<PlasmaThemePackage> schemes;
        for (const QString& name : std::as_const(names)) {
            if (name.endsWith(QLatin1String(".colors"))) {
                const PlasmaThemePackage scheme =
                    colorScheme(files.value(name), QFileInfo(name).completeBaseName());
                if (scheme.colors().isValid()) {
                    schemes.append(scheme);
                }
            }
        }
        if (!schemes.isEmpty()) {
            return schemes;
        }
        const bool global = std::any_of(files.keyBegin(), files.keyEnd(),
            [](const QString& name) {
                return name.endsWith(QLatin1String("contents/defaults"));
            });
        message = global
            ? tr("This is a Global Theme, which only names other themes. Download its "
                 "Plasma Style or color scheme instead.")
            : tr("This download has no Plasma Style or color scheme in it. Window "
                 "decorations, icons, cursors and Kvantum themes are not supported.");
        return {};
    }

    theme.readMetadata(files, *root);
    if (theme.m_name.isEmpty()) {
        theme.m_name = fallbackName;
    }
    const auto colors = files.constFind(*root + QStringLiteral("colors"));
    if (colors != files.constEnd() && !theme.m_colors.parse(colors.value())) {
        message = tr("This theme's colors file is damaged.");
        return {};
    }
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        if (!it.key().startsWith(*root)) {
            continue;
        }
        QString name = it.key().mid(root->size());
        if (!name.startsWith(QLatin1String("widgets/"))
            && !name.startsWith(QLatin1String("dialogs/"))
            && !name.startsWith(QLatin1String("solid/dialogs/"))
            && !name.startsWith(QLatin1String("translucent/dialogs/"))
            && !name.startsWith(QLatin1String("solid/widgets/panel-background."))
            && !name.startsWith(QLatin1String("translucent/widgets/panel-background."))) {
            continue;
        }
        if (name.endsWith(QLatin1String(".svgz"))) {
            name.chop(5);
        } else if (name.endsWith(QLatin1String(".svg"))) {
            name.chop(4);
        } else {
            continue;
        }
        QString reason;
        const QByteArray svg =
            sanitizePlasmaSvg(unpackSvg(it.value(), limits.maxFileBytes), &reason);
        if (svg.isEmpty()) {
            // The built-in look covers for a missing image.
            qCWarning(lcGui) << "Theme" << theme.m_name << "image" << name
                             << "was left out:" << reason;
            continue;
        }
        if (!svg.contains(" id=\"")) {   // artwork is looked up by element name
            qCWarning(lcGui) << "Theme" << theme.m_name << "image" << name
                             << "was left out: it has no named elements";
            continue;
        }
        theme.m_artwork.insert(name, svg);
    }
    if (!theme.hasArtwork() && !theme.m_colors.isValid()) {
        message = tr("None of the images in this theme can be used, and it has no colors "
                     "of its own.");
        return {};
    }
    return {theme};
}

} // namespace AetherSDR
