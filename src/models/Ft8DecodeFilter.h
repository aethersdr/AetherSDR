// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: the Filters page's decision on one
// decoded message: shown or hidden. Pure: the message, the settings and the
// context go in, so every rule is unit-tested.
//
// It follows WSJT-X v3.0.2 (widgets/mainwindow.cpp, the "Filtering" block of
// readFromStdout() ~6471-6785, the hide/ignore block ~6796-6820, and
// DisplayText::displayDecodedText() for CQ only):
//  - "Always Pass" keeps a message out of the hide list, the show-only list,
//    the territories, "worked before on band" and the continents, but NOT out
//    of "worked today" and the Ignore List (WSJT-X checks those after it);
//  - a hide-list entry hides, then a show-only list hides what has no entry;
//  - with "calling station only" only the message's second word (the sender)
//    is matched, and only from its start; otherwise an entry matches anywhere
//    in the message (WSJT-X matches in the whole decoded line, time and report
//    included; here the message text only).
// The Filters menu's Highlight items ("worked before on band", ...) share the
// same facts and are answered by highlightKeys(), for Ft8Highlighter.

#include "models/Ft8ToolConfig.h"

#include <QDate>
#include <QList>
#include <QPair>
#include <QSet>
#include <QString>

namespace AetherSDR {

class CtyDatParser;
class WorkedBefore;

struct Ft8FilterContext {
    QString band;                         // "20m"; empty: any band
    QString mode;                         // the log's mode group when "Highlight by Mode" is on; empty: any
    const WorkedBefore* worked = nullptr;   // null: an empty log
    const CtyDatParser* cty = nullptr;    // null: no entity is known
    bool also73 = true;                   // "Highlight also messages with 73 or RR73": CQ only keeps them
    QDate today = QDate::currentDate();   // UTC date of the log's QSOs
    bool bypass = false;                  // the BP chip: every filter but CQ only is skipped (mainwindow.cpp:2705 ...)
};

class Ft8DecodeFilter {
public:
    // True: keep the decode out of Band Activity, the map and the waterfall
    // labels. (ALL.TXT is never filtered.)
    static bool hidden(const QString& message, const Ft8ToolConfig::Filters& f, const Ft8FilterContext& ctx);

    // True when the hide list or the show-only list (and not Always Pass, nor any other filter) is what hides the
    // message: of the filters only these apply to the Rx Frequency pane.
    static bool hiddenByLists(const QString& message, const Ft8ToolConfig::Filters& f, const Ft8FilterContext& ctx);

    // The ids of the Filters menu's highlight rules that apply to the message's
    // sender ("workedBand", "worked" (any band, not in WSJT-X), "workedToday", "ignored", "territory1".."territory4",
    // "whitelist"), whether or not the rule is enabled.
    static QSet<QString> highlightKeys(const QString& message, const Ft8ToolConfig::Filters& f,
                                       const Ft8FilterContext& ctx);

    // The word WSJT-X filters on with "calling station only": the second word,
    // the third after a two-letter directional ("CQ DX K1ABC"), the fourth of a
    // combined message with ';'; "___" when there is none.
    static QString callingWord(const QString& message);

    // A country name as the Territory fields are matched against: WSJT-X's
    // abbreviations ("Islands" -> "Is.", "United States" -> "U.S.A.", ...).
    static QString territoryName(const QString& entityName);
    static bool inTerritory(const QString& entityName, const QString& territory);

    // WSJT-X's abbreviations, in the order territoryName() applies them, as
    // {text, replacement} pairs (some carry a trailing space: "North " -> "N. ").
    static const QList<QPair<QString, QString>>& abbreviations();

    // The country names as the Territory fields are matched against them (every
    // entity of cty.dat, territoryName() applied), with the entity's primary
    // prefix and continent, sorted by name.
    struct CountryName {
        QString name;
        QString prefix;
        QString continent;
    };
    static QList<CountryName> countryNames(const CtyDatParser& cty);

    // How many entities a territory text matches (0 for an empty text).
    static int territoryMatches(const CtyDatParser& cty, const QString& territory);

    // CQ, CQDX or QRZ as a word (or 73 / RR73 when `also73`): WSJT-X's "CQ only" keeps these.
    static bool isCqMessage(const QString& message, bool also73);
};

} // namespace AetherSDR
