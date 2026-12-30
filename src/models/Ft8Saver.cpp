// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8Saver.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimeZone>

#include <cstring>

namespace AetherSDR {

namespace {

QDateTime slotTime(qint64 slotStartMs)
{
    return QDateTime::fromMSecsSinceEpoch(slotStartMs, QTimeZone::UTC);
}

void put16(QByteArray& b, quint16 v)
{
    b.append(char(v & 0xff));
    b.append(char(v >> 8));
}

void put32(QByteArray& b, quint32 v)
{
    put16(b, quint16(v & 0xffff));
    put16(b, quint16(v >> 16));
}

} // namespace

QString Ft8Saver::defaultAllTxtDir()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("ft8"));
}

QString Ft8Saver::defaultSaveDir()
{
    return QDir(defaultAllTxtDir()).filePath(QStringLiteral("save"));
}

QString Ft8Saver::allTxtDir(const Saving& s) { return s.allTxtDir.isEmpty() ? defaultAllTxtDir() : s.allTxtDir; }

QString Ft8Saver::saveDir(const Saving& s) { return s.saveDir.isEmpty() ? defaultSaveDir() : s.saveDir; }

// mainwindow.cpp:15211-15279 (write_all). The Rx line is stamped with the slot start, the dial
// frequency at that time as "%10.3f " in MHz, then "Rx", the mode padded to 6 ("FT8   ", "FT4   ") and
// the decode with its time stamp (and the "~" or "+" column) removed.
QString Ft8Saver::allTxtLine(qint64 slotStartMs, double dialMhz, const QString& jt9Line, const QString& mode)
{
    const QString message = jt9Line.trimmed();
    QString msg = (message.size() > 5 && message[4] == QLatin1Char(' ')) ? message.mid(4) : message.mid(6);
    msg = msg.mid(0, 15) + msg.mid(18);   // drops the three characters after the frequency ("~  " or "+  ")
    const QString line = slotTime(slotStartMs).toString(QStringLiteral("yyMMdd_hhmmss"))
        + QStringLiteral("%1 ").arg(dialMhz, 10, 'f', 3) + QStringLiteral("Rx ") + mode.leftJustified(6, QLatin1Char(' ')) + msg;
    return line.trimmed();
}

QString Ft8Saver::allTxtFileName(Saving::AllTxt mode, qint64 slotStartMs)
{
    const QDateTime t = slotTime(slotStartMs);
    switch (mode) {
    case Saving::AllTxt::Disabled: return QString();
    case Saving::AllTxt::Yearly: return t.toString(QStringLiteral("yyyy")) + QStringLiteral("-ALL.TXT");
    case Saving::AllTxt::Monthly: return t.toString(QStringLiteral("yyyy-MM")) + QStringLiteral("-ALL.TXT");
    case Saving::AllTxt::NoSplit: break;
    }
    return QStringLiteral("ALL.TXT");
}

QString Ft8Saver::wavFileName(qint64 slotStartMs)
{
    const qint64 namedMs = (slotStartMs + 999) / 1000 * 1000;   // up to the whole second (FT4 odd slots)
    return slotTime(namedMs).toString(QStringLiteral("yyMMdd_hhmmss")) + QStringLiteral(".wav");
}

bool Ft8Saver::isWavFileName(const QString& name)
{
    static const QRegularExpression re(QStringLiteral(R"(^\d{6}_\d{6}\.wav$)"));
    return re.match(name).hasMatch();
}

QByteArray Ft8Saver::wavBytes(const std::vector<qint16>& samples)
{
    const quint32 dataBytes = quint32(samples.size() * sizeof(qint16));
    QByteArray b;
    b.reserve(int(44 + dataBytes));
    b.append("RIFF", 4);
    put32(b, 36 + dataBytes);
    b.append("WAVEfmt ", 8);
    put32(b, 16);                       // the fmt chunk
    put16(b, 1);                        // PCM
    put16(b, 1);                        // mono
    put32(b, kSampleRate);
    put32(b, kSampleRate * 2);          // bytes per second
    put16(b, 2);                        // block align
    put16(b, 16);                       // bits per sample
    b.append("data", 4);
    put32(b, dataBytes);
    for (const qint16 s : samples) put16(b, quint16(s));   // little endian on any host
    return b;
}

bool Ft8Saver::keepWav(Saving::Wav mode, int decodes)
{
    return mode == Saving::Wav::All || (mode == Saving::Wav::Decoded && decodes > 0);
}

QString Ft8Saver::writeWav(const QString& dir, qint64 slotStartMs, const std::vector<qint16>& samples)
{
    if (!QDir().mkpath(dir)) return QStringLiteral("cannot create %1").arg(dir);
    QFile f(QDir(dir).filePath(wavFileName(slotStartMs)));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return QStringLiteral("%1: %2").arg(f.fileName(), f.errorString());
    const QByteArray bytes = wavBytes(samples);
    if (f.write(bytes) != bytes.size()) {
        const QString why = QStringLiteral("%1: %2").arg(f.fileName(), f.errorString());
        f.close();
        f.remove();   // not a short file
        return why;
    }
    return QString();
}

QString Ft8Saver::appendLine(const QString& dir, const QString& fileName, const QString& line)
{
    if (!QDir().mkpath(dir)) return QStringLiteral("cannot create %1").arg(dir);
    QFile f(QDir(dir).filePath(fileName));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Append))
        return QStringLiteral("%1: %2").arg(f.fileName(), f.errorString());
    const QByteArray bytes = line.toUtf8() + '\n';
    return f.write(bytes) == bytes.size() ? QString() : QStringLiteral("%1: %2").arg(f.fileName(), f.errorString());
}

QString Ft8Saver::removeWav(const QString& dir, qint64 slotStartMs)
{
    const QString path = QDir(dir).filePath(wavFileName(slotStartMs));
    return !QFileInfo::exists(path) || QFile::remove(path) ? QString() : QStringLiteral("cannot remove %1").arg(path);
}

int Ft8Saver::removeOld(const QString& dir, int days, const QDateTime& now)
{
    const QDir d(dir);
    if (!d.exists()) return 0;
    const QDateTime limit = now.addDays(-days);
    int removed = 0;
    for (const QFileInfo& fi : d.entryInfoList(QDir::Files | QDir::NoSymLinks))
        if (isWavFileName(fi.fileName()) && fi.lastModified() < limit && QFile::remove(fi.absoluteFilePath()))
            ++removed;
    return removed;
}

} // namespace AetherSDR
