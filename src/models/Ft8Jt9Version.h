// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: which WSJT-X release the jt9 in use came
// from, and where a stock install keeps it. jt9 prints no version of its own
// (jt9.f90 has no version option), so the release is read from beside it,
// without ever launching WSJT-X itself, first match wins:
//   1. `wsjtx_app_version -v` in the same folder (prints "WSJT-X 3.0.2"; a
//      console tool, AppVersion/AppVersion.cpp, no window, no side effects);
//   2. the app bundle's Info.plist when jt9 sits in a .app (macOS:
//      CFBundleShortVersionString, else CFBundleVersion).
// Anything else is "unknown", which gates like an old version.
//
// The multithreaded FT8 decoder needs 3.0.2: 3.0.0's live path leaves npts1
// unset (lib/jt9a.f90), 3.0.2 fixes it. A "-devel" or "-rc1" suffix counts as
// its number.
//
// Results are cached per jt9 path for the life of the process.

#include <QString>
#include <QStringList>

namespace AetherSDR {

struct Ft8Jt9Version {
    int major = -1;
    int minor = -1;
    int patch = -1;
    int rc = 0;             // the "-rcN" of a release candidate, for text(); 0: none

    bool valid() const { return major >= 0; }
    QString text() const;   // "3.0.2", "3.2.0-rc1", or empty when unknown
    bool atLeast(int maj, int min, int pat) const;
    bool supportsMultithread() const { return atLeast(3, 0, 2); }
    // The releases whose jt9 interface has been checked (RFC #8044 condition 1): 3.0.0, 3.0.1, 3.0.2, and
    // 3.2.0, checked as 3.2.0-rc1 and accepted in every form (release candidates and the final). Its control words
    // carry a protocol version: a jt9 with another one quits, and the window says so (Ft8Jt9Decoder::readLines).
    // Any other jt9, older, newer or unknown, is refused. 3.3.0 replaces the interface (native shared memory,
    // --ipc-lock, a versioned dec_data).
    bool supported() const
    {
        return major == 3 && ((minor == 0 && patch >= 0 && patch <= 2) || (minor == 2 && patch == 0));
    }
    // The control words of 3.2 (Ft8Jt9Ipc.h), not 3.0's.
    bool hasGenerationIpc() const { return atLeast(3, 2, 0); }
    // "3.0.0, 3.0.1, 3.0.2 and 3.2.0", for messages.
    static QString supportedText();
    bool operator==(const Ft8Jt9Version&) const = default;

    // "WSJT-X 3.0.2" (wsjtx_app_version -v), also "v3.0.2-devel", "3.1.0-rc1".
    static Ft8Jt9Version parseText(const QString& text);
    // An Info.plist document: CFBundleShortVersionString, else CFBundleVersion.
    static Ft8Jt9Version parseInfoPlist(const QString& xml);

    // The release behind this jt9 program (cached per path; an unreadable
    // answer is cached too).
    static Ft8Jt9Version detect(const QString& jt9Path);
    // The same without the cache or the process: for the version sources only
    // (used by detect and by the tests, which point it at fixtures).
    static Ft8Jt9Version detectUncached(const QString& jt9Path);
    // Tests only: fix the answer for a path.
    static void setCachedForTest(const QString& jt9Path, const Ft8Jt9Version& v);
    static void clearCache();
};

// Where a stock WSJT-X install keeps jt9, most likely first.
QStringList ft8DefaultJt9Candidates();
// The first candidate that is an executable file, else the first candidate
// (what the settings show as the expected place).
QString ft8PickJt9(const QStringList& candidates);
// The folder of the read-only data this jt9 shipped with, known by ALLCALL7.TXT: beside jt9 (3.0.0 on macOS),
// Contents/Resources/wsjtx (macOS) or share/wsjtx (Linux, Windows). jt9's own folder when it is in none of them.
QString ft8WsjtxDataDir(const QString& jt9Path);

} // namespace AetherSDR
