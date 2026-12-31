// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool, automation support: reading a saved slot .wav for replay
// (WSJT-X's File > Open and "Decode remaining files in directory"). Pure: file names, the .wav
// format, and the mode rule. The receive path that decodes the samples is Ft8ReceiveModel's.

#include "Ft8Mode.h"

#include <QString>
#include <QStringList>

#include <vector>

namespace AetherSDR {

struct Ft8ReplayFile {
    QString path;
    QString name;                    // the file name alone
    qint64 nameMs = 0;               // the UTC time in the name ("yyMMdd_hhmmss"), ms since the epoch
    Ft8Mode mode = Ft8Mode::Ft8;
    QString modeRule;                // which rule chose the mode, for the operator
    std::vector<qint16> samples;     // 12 kHz mono
};

namespace Ft8Replay {

// "yyMMdd_hhmmss.wav", as Ft8Saver::wavFileName writes it (WSJT-X takes nutc from the same name,
// mainwindow.cpp:4999-5009). The time in the name is UTC; the year is 20yy.
bool parseName(const QString& fileName, qint64* ms);

// The slot's mode from the file's sample count: a 15 s slot's audio (150000..200000 samples) is FT8, a
// 7.5 s slot's (60000..100000, FT4 saves 72576) is FT4. Any other count is ambiguous and the current mode
// is kept. `rule` says which.
Ft8Mode modeForSamples(qint64 samples, Ft8Mode current, QString* rule);

// A 16-bit mono 12 kHz PCM .wav (what Ft8Saver::wavBytes writes and WSJT-X saves); anything else is an error.
bool readWav(const QString& path, std::vector<qint16>* samples, QString* error);

bool load(const QString& path, Ft8Mode current, Ft8ReplayFile* out, QString* error);

// What `ft8 replay <path> [--all]` replays, in the order WSJT-X's "Open next in directory" walks them (by
// name): a directory is every saved .wav in it; a file is that file, or with `all` that file and every
// later one of its directory ("Decode remaining files in directory").
QStringList filesFor(const QString& path, bool all, QString* error);

} // namespace Ft8Replay
} // namespace AetherSDR
