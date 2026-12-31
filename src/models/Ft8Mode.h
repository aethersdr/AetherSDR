// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: what differs between FT8 and FT4 for the receive
// side, from stock WSJT-X v3.0.2 (widgets/mainwindow.cpp on_actionFT4_triggered ~10909-10941,
// decode() ~5375-5480, lib/decoder.f90:1828). Pure: constants, the slot maths for a time in
// ms, and jt9's decode line. No state, no Qt objects beyond QString and QRegularExpression.
//
//   FT8: 15 s slots, jt9 nmode 8, a decode line marked '~', 50 Hz wide signal from 0.5 s to 13.1 s
//   FT4: 7.5 s slots, jt9 nmode 5, a decode line marked '+', 83 Hz wide signal from 0.5 s to ~5.5 s

#include <QChar>
#include <QRegularExpression>
#include <QString>
#include <QTime>
#include <QTimeZone>
#include <QDateTime>

namespace AetherSDR {

enum class Ft8Mode { Ft8, Ft4 };

namespace Ft8ModeInfo {

constexpr int kSampleRate = 12000;
constexpr int kHsymSamples = 3456;   // one 0.288 s step; both modes count in these

// "FT4" is FT4; anything else (a stored value that is not ours) is FT8.
inline Ft8Mode fromName(const QString& name)
{
    return name == QLatin1String("FT4") ? Ft8Mode::Ft4 : Ft8Mode::Ft8;
}
inline QString name(Ft8Mode mode)
{
    return mode == Ft8Mode::Ft4 ? QStringLiteral("FT4") : QStringLiteral("FT8");
}

// WSJT-X's m_TRperiod, in ms.
constexpr qint64 slotMs(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? 7500 : 15000; }
constexpr int slotSamples(Ft8Mode mode) { return int(slotMs(mode)) * kSampleRate / 1000; }
// A slot first heard later than this into it is not decoded (1000 ms for FT8, scaled to the slot).
constexpr qint64 lateStartMs(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? 500 : 1000; }
// The samples of a slot's saved .wav: FT4 saves 21 * 3456 (mainwindow.cpp:2507), FT8 the slot.
constexpr int saveSamples(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? 21 * kHsymSamples : slotSamples(mode); }

// jt9's parameters: m_nsps (FT4 6912, FT8 1920), nmode, ntrperiod (the int field takes 7.5 as 7).
constexpr int nsps(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? 6912 : 1920; }
constexpr int jt9Mode(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? 5 : 8; }
constexpr int trPeriod(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? 7 : 15; }

// The signal's extent: tones from 0.5 s to this far into the slot, and its width in Hz
// (FT8 8 tones * 6.25 Hz = 50; FT4 4 tones * 20.83 Hz = 83).
constexpr qint64 signalStartMs(Ft8Mode) { return 500; }
constexpr qint64 signalEndMs(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? 5500 : 13100; }
constexpr int signalHz(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? 83 : 50; }
// The Rx / Tx bracket's width, as WSJT-X's waterfall draws it (plotter.cpp:510-512): from tone 0
// to the highest tone, 7 * 12000 / 1920 = 43.75 Hz (FT8), 3 * 12000 / 576 = 62.5 Hz (FT4).
constexpr double bracketHz(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? 3 * 12000.0 / 576.0 : 7 * 12000.0 / 1920.0; }

// The character after the frequency in jt9's decode line, which WSJT-X also sends as the
// UDP Decode message's mode field.
constexpr char lineMark(Ft8Mode mode) { return mode == Ft8Mode::Ft4 ? '+' : '~'; }

// ---- slot maths, from a time in ms since the epoch (UTC) ----------------------------

constexpr qint64 slotIndex(qint64 ms, Ft8Mode mode) { return ms / slotMs(mode); }
constexpr qint64 slotStart(qint64 ms, Ft8Mode mode) { return slotIndex(ms, mode) * slotMs(mode); }

// Which slot a first sample belongs to and whether it came too late into it. `captureMs` is when the
// sample was HEARD (DecoderPcmBlock::captureMs), never when it was processed: a GUI stall that
// delays a block by seconds must not move it into another slot or make the slot late.
struct FirstAudio {
    qint64 index = 0;
    qint64 slotStartMs = 0;
    qint64 intoSlotMs = 0;   // how far into its slot the sample was heard
    bool late = false;       // heard more than lateStartMs into the slot
};
constexpr FirstAudio judgeFirstAudio(qint64 captureMs, Ft8Mode mode)
{
    FirstAudio f;
    f.index = slotIndex(captureMs, mode);
    f.slotStartMs = f.index * slotMs(mode);
    f.intoSlotMs = captureMs - f.slotStartMs;
    f.late = f.intoSlotMs > lateStartMs(mode);
    return f;
}

// WSJT-X's nutc: hhmmss of the slot start, the seconds truncated (150007 for 15:00:07.5).
inline int nutc(qint64 slotStartMs)
{
    const QTime t = QDateTime::fromMSecsSinceEpoch(slotStartMs, QTimeZone::UTC).time();
    return t.hour() * 10000 + t.minute() * 100 + t.second();
}

// ---- jt9's decode line ---------------------------------------------------------------

struct Line {
    int snr = 0;
    double dt = 0;
    int hz = 0;
    char mark = 0;      // '~' (FT8) or '+' (FT4)
    QString message;
    QString ap;         // a-priori tag (a1..a7), empty if none
};

// "152500  -4  0.0  779 ~  WT1W WA8KQF EM79            a1" (FT8), "150007 -10  0.2 1234 +  CQ K1ABC FN42" (FT4).
inline bool parseLine(const QString& line, Line* out)
{
    static const QRegularExpression re(
        QStringLiteral(R"(^(\d{4,6})\s+(-?\d+)\s+(-?\d+\.\d+)\s+(\d+)\s+([~+])\s+(.*?)\s*(\ba\d)?$)"));
    const auto m = re.match(line);
    if (!m.hasMatch()) return false;
    out->snr = m.captured(2).toInt();
    out->dt = m.captured(3).toDouble();
    out->hz = m.captured(4).toInt();
    out->mark = m.captured(5).at(0).toLatin1();
    out->message = m.captured(6);
    out->ap = m.captured(7);
    return true;
}

} // namespace Ft8ModeInfo

} // namespace AetherSDR
