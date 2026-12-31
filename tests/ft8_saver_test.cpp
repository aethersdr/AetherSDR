// FT8/FT4 tool saving (Ft8Saver): ALL.TXT is only ever appended to, and the 30-day cleanup removes nothing but our own
// .wav files. Files go in a temporary directory.

#include "models/Ft8Saver.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTimeZone>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool ok, const char* name)
{
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", name);
    g_failures += !ok;
}

void touch(const QString& path, const QDateTime& modified)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write("x");
    f.close();   // flushes: the time is set after, on a reopened file
    if (f.open(QIODevice::ReadWrite)) f.setFileTime(modified, QFileDevice::FileModificationTime);
    f.close();
}

void appendsToTheLog()
{
    QTemporaryDir tmp;
    const QString dir = tmp.filePath(QStringLiteral("a/b"));   // created on demand
    check(Ft8Saver::appendLine(dir, QStringLiteral("ALL.TXT"), QStringLiteral("one")).isEmpty()
              && Ft8Saver::appendLine(dir, QStringLiteral("ALL.TXT"), QStringLiteral("two")).isEmpty(),
          "appendLine appends");
    QFile all(QDir(dir).filePath(QStringLiteral("ALL.TXT")));
    // Text mode: the file has the platform's line ends (CRLF on Windows, as WSJT-X writes ALL.TXT).
    check(all.open(QIODevice::ReadOnly | QIODevice::Text) && all.readAll() == "one\ntwo\n", "the log keeps its earlier lines");
}

void cleanup()
{
    QTemporaryDir tmp;
    const QDir d(tmp.path());
    const QDateTime now(QDate(2026, 12, 9), QTime(12, 0), QTimeZone::utc());
    const QDateTime old = now.addDays(-31), fresh = now.addDays(-29), edge = now.addDays(-30).addSecs(60);
    touch(d.filePath(QStringLiteral("261108_000000.wav")), old);          // ours, old: goes
    touch(d.filePath(QStringLiteral("261109_000000.wav")), fresh);        // ours, recent: stays
    touch(d.filePath(QStringLiteral("261109_120100.wav")), edge);         // ours, 29 d 23 h 59 m: stays
    touch(d.filePath(QStringLiteral("ALL.TXT")), old);                    // the log is never removed
    touch(d.filePath(QStringLiteral("2026-ALL.TXT")), old);
    touch(d.filePath(QStringLiteral("my_recording.wav")), old);           // someone else's .wav
    touch(d.filePath(QStringLiteral("261108_000000.wav.bak")), old);
    touch(d.filePath(QStringLiteral("notes.txt")), old);
    QDir().mkdir(d.filePath(QStringLiteral("261001_000000.wav")));        // a directory with our name
    QDir().mkdir(d.filePath(QStringLiteral("sub")));
    touch(d.filePath(QStringLiteral("sub/261001_000000.wav")), old);      // not recursive

    check(Ft8Saver::removeOld(tmp.path(), 30, now) == 1, "one old file of ours is removed");
    check(!d.exists(QStringLiteral("261108_000000.wav")), "the 31-day-old .wav is gone");
    check(d.exists(QStringLiteral("261109_000000.wav")) && d.exists(QStringLiteral("261109_120100.wav")),
          "recent .wav files stay");
    check(d.exists(QStringLiteral("ALL.TXT")) && d.exists(QStringLiteral("2026-ALL.TXT")), "ALL.TXT files stay");
    check(d.exists(QStringLiteral("my_recording.wav")) && d.exists(QStringLiteral("261108_000000.wav.bak"))
              && d.exists(QStringLiteral("notes.txt")),
          "files that are not named like ours stay, however old");
    check(QFileInfo(d.filePath(QStringLiteral("261001_000000.wav"))).isDir()
              && d.exists(QStringLiteral("sub/261001_000000.wav")),
          "a directory and a subdirectory's file stay");
    check(Ft8Saver::removeOld(tmp.filePath(QStringLiteral("missing")), 30, now) == 0, "a missing directory is not an error");
}

} // namespace

int main()
{
    appendsToTheLog();
    cleanup();
    return g_failures ? 1 : 0;
}
