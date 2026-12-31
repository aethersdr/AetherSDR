// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8Jt9Version.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QRegularExpression>

namespace AetherSDR {

namespace {

constexpr int kVersionToolTimeoutMs = 3000;

QString versionKey(const QString& path)
{
    const QFileInfo jt9(path);
    const QDir dir = jt9.absoluteDir();
    QString key = jt9.absoluteFilePath();
    for (const QFileInfo& file : {jt9, QFileInfo(dir, QStringLiteral("wsjtx_app_version")),
                                  QFileInfo(dir, QStringLiteral("wsjtx_app_version.exe")),
                                  QFileInfo(dir, QStringLiteral("../Info.plist")),
                                  QFileInfo(dir, QStringLiteral("CMakeCache.txt"))}) {
        key += QStringLiteral("|%1:%2").arg(file.size()).arg(file.lastModified().toMSecsSinceEpoch());
    }
    return key;
}

QMutex g_cacheMutex;
QHash<QString, Ft8Jt9Version>& cache()
{
    static QHash<QString, Ft8Jt9Version> c;
    return c;
}

} // namespace

QString Ft8Jt9Version::supportedText()
{
    return QStringLiteral("3.0.0, 3.0.1 and 3.0.2");
}

QString Ft8Jt9Version::text() const
{
    if (!valid()) return {};
    const QString number = QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(patch);
    return rc > 0 ? number + QStringLiteral("-rc%1").arg(rc) : number;
}

bool Ft8Jt9Version::atLeast(int maj, int min, int pat) const
{
    if (!valid()) return false;
    if (major != maj) return major > maj;
    if (minor != min) return minor > min;
    return patch >= pat;
}

Ft8Jt9Version Ft8Jt9Version::parseText(const QString& text)
{
    static const QRegularExpression re(R"((?<![\d.])(\d+)\.(\d+)\.(\d+)(?:-rc(\d+))?)");
    const QRegularExpressionMatch m = re.match(text);
    if (!m.hasMatch()) return {};
    return {m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt(), m.captured(4).toInt()};
}

Ft8Jt9Version Ft8Jt9Version::parseInfoPlist(const QString& xml)
{
    for (const char* key : {"CFBundleShortVersionString", "CFBundleVersion"}) {
        const QRegularExpression re(QStringLiteral("<key>%1</key>\\s*<string>([^<]*)</string>")
                                        .arg(QLatin1String(key)));
        const QRegularExpressionMatch m = re.match(xml);
        if (m.hasMatch()) {
            const Ft8Jt9Version v = parseText(m.captured(1));
            if (v.valid()) return v;
        }
    }
    return {};
}

Ft8Jt9Version Ft8Jt9Version::detectUncached(const QString& jt9Path)
{
    const QFileInfo jt9(jt9Path);
    if (!jt9.isFile()) return {};
    const QDir dir = jt9.absoluteDir();

    // 1. wsjtx_app_version -v, beside jt9.
#ifdef Q_OS_WIN
    const QString tool = dir.filePath(QStringLiteral("wsjtx_app_version.exe"));
#else
    const QString tool = dir.filePath(QStringLiteral("wsjtx_app_version"));
#endif
    if (QFileInfo(tool).isExecutable()) {
        QProcess p;
        p.setProgram(tool);
        p.setArguments({QStringLiteral("-v")});
        p.start();
        if (p.waitForStarted(kVersionToolTimeoutMs) && p.waitForFinished(kVersionToolTimeoutMs)
            && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
            const Ft8Jt9Version v = parseText(QString::fromLocal8Bit(p.readAllStandardOutput()));
            if (v.valid()) return v;
        } else if (p.state() != QProcess::NotRunning) {
            p.kill();
            p.waitForFinished(1000);
        }
    }

    // 2. The bundle's Info.plist: <app>/Contents/MacOS/jt9 -> <app>/Contents/Info.plist.
    QDir contents = dir;
    if (contents.dirName() == QLatin1String("MacOS") && contents.cdUp()) {
        QFile plist(contents.filePath(QStringLiteral("Info.plist")));
        if (plist.open(QIODevice::ReadOnly)) {
            const Ft8Jt9Version v = parseInfoPlist(QString::fromUtf8(plist.read(256 * 1024)));
            if (v.valid()) return v;
        }
    }

    // 3. A WSJT-X build tree: jt9 built in place (e.g. ~/wsjtx/build-jt9, a jt9-only build that
    //    makes no wsjtx_app_version) sits beside the build's CMakeCache.txt, which records the
    //    project version as CMAKE_PROJECT_VERSION:STATIC=3.0.2.0. Only accepted when the same cache
    //    names the WSJT-X project, so another program's cache is never read as WSJT-X's.
    QFile cache(dir.filePath(QStringLiteral("CMakeCache.txt")));
    if (cache.open(QIODevice::ReadOnly)) {
        const QString text = QString::fromUtf8(cache.read(512 * 1024));
        static const QRegularExpression proj(QStringLiteral(R"(^CMAKE_PROJECT_NAME:STATIC=wsjtx\s*$)"),
                                             QRegularExpression::MultilineOption
                                                 | QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression ver(QStringLiteral(R"(^CMAKE_PROJECT_VERSION:STATIC=(\S+)\s*$)"),
                                            QRegularExpression::MultilineOption);
        const auto m = ver.match(text);
        if (proj.match(text).hasMatch() && m.hasMatch()) {
            const Ft8Jt9Version v = parseText(m.captured(1));
            if (v.valid()) return v;
        }
    }
    return {};
}

Ft8Jt9Version Ft8Jt9Version::detect(const QString& jt9Path)
{
    const QString key = versionKey(jt9Path);
    {
        QMutexLocker lock(&g_cacheMutex);
        const auto it = cache().constFind(key);
        if (it != cache().constEnd()) return *it;
    }
    // A missing jt9 is not cached: it may be installed while the window is open.
    if (!QFileInfo(jt9Path).isFile()) { return {}; }
    const Ft8Jt9Version v = detectUncached(jt9Path);
    if (!v.valid() || versionKey(jt9Path) != key) { return {}; }
    QMutexLocker lock(&g_cacheMutex);
    cache().insert(key, v);
    return v;
}

void Ft8Jt9Version::setCachedForTest(const QString& jt9Path, const Ft8Jt9Version& v)
{
    QMutexLocker lock(&g_cacheMutex);
    cache().insert(versionKey(jt9Path), v);
}

void Ft8Jt9Version::clearCache()
{
    QMutexLocker lock(&g_cacheMutex);
    cache().clear();
}

QStringList ft8DefaultJt9Candidates()
{
#if defined(Q_OS_MACOS)
    return {QStringLiteral("/Applications/wsjtx.app/Contents/MacOS/jt9")};
#elif defined(Q_OS_WIN)
    // %ProgramFiles%\wsjtx\bin, and the WSJT-X installer's own default root
    // C:\WSJT (cmake/Modules/CMakeCPackOptions.cmake.in, CPACK_NSIS_INSTALL_ROOT).
    QStringList out;
    const QString pf = qEnvironmentVariable("ProgramFiles");
    if (!pf.isEmpty()) out << QDir::toNativeSeparators(pf + QStringLiteral("/wsjtx/bin/jt9.exe"));
    out << QStringLiteral("C:\\WSJT\\wsjtx\\bin\\jt9.exe");
    return out;
#else
    return {QStringLiteral("/usr/bin/jt9"), QStringLiteral("/usr/local/bin/jt9")};
#endif
}

QString ft8PickJt9(const QStringList& candidates)
{
    for (const QString& c : candidates) {
        const QFileInfo fi(c);
        if (fi.isFile() && fi.isExecutable()) return c;
    }
    return candidates.isEmpty() ? QString() : candidates.first();
}

QString ft8WsjtxDataDir(const QString& jt9Path)
{
    const QFileInfo jt9(jt9Path);
    // A link to jt9 leads to the real one: the data is beside that.
    for (const QString& bin : {jt9.absolutePath(), QFileInfo(jt9.canonicalFilePath()).absolutePath()}) {
        for (const char* sub : {"", "/../Resources/wsjtx", "/../share/wsjtx"}) {
            const QString dir = QDir::cleanPath(bin + QLatin1String(sub));
            if (QFileInfo(dir + QStringLiteral("/ALLCALL7.TXT")).isFile()) return dir;
        }
    }
    return jt9.absolutePath();
}

} // namespace AetherSDR
