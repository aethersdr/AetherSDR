// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8ReplayFile.h"

#include "Ft8Saver.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTimeZone>

#include <algorithm>
#include <cstring>

namespace AetherSDR {
namespace Ft8Replay {

namespace {

quint32 le32(const char* p)
{
    return quint32(quint8(p[0])) | quint32(quint8(p[1])) << 8 | quint32(quint8(p[2])) << 16 | quint32(quint8(p[3])) << 24;
}

quint16 le16(const char* p) { return quint16(quint8(p[0])) | quint16(quint8(p[1])) << 8; }

} // namespace

bool parseName(const QString& fileName, qint64* ms)
{
    if (!Ft8Saver::isWavFileName(fileName)) return false;
    const QDateTime t = QDateTime::fromString(fileName.left(13), QStringLiteral("yyMMdd_hhmmss"));
    if (!t.isValid()) return false;
    // QDateTime reads "yy" as 19yy: the files are ours, 20yy.
    const QDate d = t.date();
    const QDateTime utc(QDate(2000 + d.year() % 100, d.month(), d.day()), t.time(), QTimeZone::UTC);
    if (!utc.isValid()) return false;
    if (ms) *ms = utc.toMSecsSinceEpoch();
    return true;
}

Ft8Mode modeForSamples(qint64 samples, Ft8Mode current, QString* rule)
{
    Ft8Mode mode = current;
    QString why;
    if (samples >= 150000 && samples <= 200000) {
        mode = Ft8Mode::Ft8;
        why = QStringLiteral("%1 samples is a 15 s slot: FT8").arg(samples);
    } else if (samples >= 60000 && samples <= 100000) {
        mode = Ft8Mode::Ft4;
        why = QStringLiteral("%1 samples is a 7.5 s slot: FT4").arg(samples);
    } else {
        why = QStringLiteral("%1 samples is ambiguous: kept the current mode, %2")
                  .arg(samples).arg(Ft8ModeInfo::name(current));
    }
    if (rule) *rule = why;
    return mode;
}

bool readWav(const QString& path, std::vector<qint16>* samples, QString* error)
{
    auto fail = [&](const QString& why) {
        if (error) *error = QStringLiteral("%1: %2").arg(QFileInfo(path).fileName(), why);
        return false;
    };
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return fail(f.errorString());
    constexpr qint64 kMaxReplayBytes = 4 * 1024 * 1024;
    const QByteArray b = f.read(kMaxReplayBytes + 1);
    if (b.size() > kMaxReplayBytes) { return fail(QStringLiteral("slot recording exceeds 4 MiB")); }
    if (b.size() < 12 || std::memcmp(b.constData(), "RIFF", 4) != 0 || std::memcmp(b.constData() + 8, "WAVE", 4) != 0)
        return fail(QStringLiteral("not a RIFF .wav file"));
    bool haveFmt = false;
    qsizetype pos = 12;
    while (pos + 8 <= b.size()) {
        const char* chunk = b.constData() + pos;
        const quint32 len = le32(chunk + 4);
        const qsizetype body = pos + 8;
        if (std::memcmp(chunk, "fmt ", 4) == 0 && len >= 16 && body + 16 <= b.size()) {
            const char* p = b.constData() + body;
            if (le16(p) != 1 || le16(p + 2) != 1 || le32(p + 4) != 12000 || le16(p + 14) != 16)
                return fail(QStringLiteral("expected 16-bit mono PCM at 12000 Hz"));
            haveFmt = true;
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            if (!haveFmt) return fail(QStringLiteral("no fmt chunk before the data"));
            const qsizetype avail = std::min<qsizetype>(qsizetype(len), b.size() - body);
            const qsizetype n = avail / 2;
            samples->assign(size_t(n), 0);
            for (qsizetype i = 0; i < n; ++i) (*samples)[size_t(i)] = qint16(le16(b.constData() + body + 2 * i));
            return true;
        }
        pos = body + qsizetype(len) + (len & 1);
    }
    return fail(QStringLiteral("no data chunk"));
}

bool load(const QString& path, Ft8Mode current, Ft8ReplayFile* out, QString* error)
{
    Ft8ReplayFile f;
    f.path = path;
    f.name = QFileInfo(path).fileName();
    if (!parseName(f.name, &f.nameMs)) {
        if (error) *error = QStringLiteral("%1: the name is not yyMMdd_hhmmss.wav").arg(f.name);
        return false;
    }
    if (!readWav(path, &f.samples, error)) return false;
    if (f.samples.empty()) {
        if (error) *error = QStringLiteral("%1: no samples").arg(f.name);
        return false;
    }
    f.mode = modeForSamples(qint64(f.samples.size()), current, &f.modeRule);
    *out = std::move(f);
    return true;
}

QStringList filesFor(const QString& path, bool all, QString* error)
{
    const QFileInfo info(path);
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return QStringList();
    };
    if (!info.exists()) return fail(QStringLiteral("%1 does not exist").arg(path));
    const QDir dir = info.isDir() ? QDir(info.absoluteFilePath()) : info.dir();
    QStringList names = dir.entryList({QStringLiteral("*.wav")}, QDir::Files, QDir::Name);
    names.erase(std::remove_if(names.begin(), names.end(), [](const QString& n) { return !Ft8Saver::isWavFileName(n); }),
                names.end());
    QStringList out;
    if (info.isDir()) {
        for (const QString& n : names) out << dir.absoluteFilePath(n);
        if (out.isEmpty()) return fail(QStringLiteral("no yyMMdd_hhmmss.wav files in %1").arg(path));
        return out;
    }
    if (!Ft8Saver::isWavFileName(info.fileName()))
        return fail(QStringLiteral("%1: the name is not yyMMdd_hhmmss.wav").arg(info.fileName()));
    if (!all) return {info.absoluteFilePath()};
    for (const QString& n : names)
        if (n >= info.fileName()) out << dir.absoluteFilePath(n);
    return out;
}

} // namespace Ft8Replay
} // namespace AetherSDR
