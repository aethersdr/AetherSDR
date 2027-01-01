// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: the Alerts page's logic, pure so it is
// unit-tested without a sound card. Three parts:
//  - Ft8Alerts::category(): which alert category a decoded message belongs to;
//  - Ft8AlertGate: the rate limit, one alert per decode stage;
//  - Ft8AlertTones: the short tones that stand for the categories.
//
// It follows WSJT-X v3.0.2 (widgets/displaytext.cpp displayDecodedText() and
// AudioAlerts(), widgets/mainwindow.cpp ~7140-7240):
//  - the new-DXCC / grid / continent / zone categories use exactly the worked-before
//    facts of the highlight rules (Ft8Highlighter::matchedKeys), independent of whether
//    a color rule for them is switched on; as in WSJT-X they exist only for CQ messages
//    (and 73 / RR73 when highlighted) and only while "Show DXCC entity and worked before
//    status" is on;
//  - "CQ in message" is a message with a CQ word; "My Call" is a message to my call;
//  - "Wanted callsigns, ..." matches the sender's call or grid, a prefix, or the
//    directional word of "CQ DX ..." against the Wanted list;
//  - a sender on the Ignore List mutes every category but My Call (WSJT-X: m_muted,
//    mainwindow.cpp:6789; displaytext.cpp:640 does not look at it for My Call);
//  - WSJT-X queues every category that fired and plays them one after another on a timer,
//    each at most once per period, a "new DXCC" silencing "new DXCC on band" and so on.
//    Here the highest priority alone is played, once per decode stage, and a category that
//    was played in a slot is not played again in it. WSJT-X has no rule against repeating
//    a call over several periods, so none is added.
// Not wired: "DX Call or DX Grid in message" (there is no DX call) and "Message received"
// (MSK144's), and WSJT-X's recorded voices (Qt TextToSpeech is not in this build).

#include "models/Ft8Highlighter.h"
#include "models/Ft8ToolConfig.h"

#include <QByteArray>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

namespace AetherSDR {

class Ft8Alerts {
public:
    // The highest-priority enabled category the message belongs to; empty for none, or when
    // audio alerts are off. `ctx` is the one the highlighter is given (it needs `filters`
    // for the Ignore List).
    static QString category(const QString& message, const Ft8ToolConfig::Alerts& alerts,
                            const Ft8ToolConfig::Highlight& highlight, const Ft8HighlightContext& ctx);

    // The Wanted list against a message (see the header).
    static bool matchesWanted(const QString& message, const QStringList& wanted);

    // The Wanted list as typed: entries split at commas, spaces and line ends; upper case.
    static QStringList parseWanted(const QString& text);
};

// One alert per decode stage at most. Decodes of a stage are offered as they arrive; the stage
// ending (finish()) or the first decode of the next one (offer() returning) hands back the
// category to play.
class Ft8AlertGate {
public:
    // A decode of (slot, stage) belongs to `category` (empty: to none). Returns the category due
    // from the PREVIOUS stage, if this decode starts a new one.
    QString offer(qint64 slotStartMs, int stage, const QString& category);
    // The stage is over: the category to play, or empty.
    QString finish();
    void reset();

private:
    QString settle();

    bool m_open = false;          // a stage has been seen
    qint64 m_slot = 0;
    int m_stage = 0;
    QString m_best;               // the best candidate so far; empty: none
    qint64 m_playedSlot = -1;
    QSet<QString> m_played;       // categories already played in m_playedSlot
};

class Ft8AlertTones {
public:
    struct Note {
        int hz;   // 0: a rest
        int ms;
        bool operator==(const Note&) const = default;
    };
    // The notes for a category key, or for "test" (the Test button). Empty for an unknown key.
    static QList<Note> notes(const QString& key);
    static constexpr int kSampleRate = 48000;
    // The notes as signed 16-bit mono PCM at kSampleRate, each with a 10 ms fade at both ends.
    static QByteArray pcm(const QString& key);
    static int durationMs(const QString& key);
};

} // namespace AetherSDR
