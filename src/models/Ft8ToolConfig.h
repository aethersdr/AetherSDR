// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: the FT8 tool's stored settings. One
// compact JSON document under one AppSettings key (the AprsSettings pattern),
// written whole, so a later version's named sets and fields survive this one.

#include "Ft8MultithreadSettings.h"
#include "models/Ft8FrequencyList.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <array>

namespace AetherSDR {

// Named Ft8ToolConfig because core/Ft8Agent.h already owns AetherSDR::Ft8Config.
struct Ft8ToolConfig {
    static constexpr int kSchema = 1;
    static constexpr const char* kSettingsKey = "Ft8Config";
    static constexpr const char* kDefaultSet = "Default";

    struct Station {
        QString myCall;          // upper case
        QString myGrid;          // 4 or 6 characters, upper case
        bool autoGrid = false;   // use the radio's GPS grid when it has one
        int iaruRegion = 0;      // WSJT-X "Region": 0 All, 1, 2, 3; filters the band selector
        bool operator==(const Station&) const = default;
    } station;

    struct Decoder {
        int depth = 3;           // 1 Fast, 2 Normal, 3 Deep
        bool enableAp = false;
        QString jt9Path;         // empty: the platform default
        bool hideAp = false;     // strip a1..a9 and '?' from the displayed messages
        bool reduceFalseDecodes = false;   // WSJT-X's FDR rules (Ft8FalseDecodeFilter)
        // The Rx audio offset (WSJT-X's "RxFreq", default 1500): the Rx Frequency pane's
        // center and jt9's nfqso. Clamped inside the waterfall's Start..End (WSJT-X: 200..5000).
        int rxOffsetHz = 1500;
        // Ours: the receive audio's gain in dB, the window's "Rx" slider. WSJT-X has none: it
        // decodes whatever level the sound card gives, set outside it (for a Flex, the DAX slider). Here the audio
        // is the radio's own stream, so the window carries the control. Applied after resampling, to live audio
        // only (a replayed file is decoded as recorded, as WSJT-X decodes disk data).
        static constexpr int kMinRxGainDb = -50;
        static constexpr int kMaxRxGainDb = 20;
        int rxGainDb = 0;
        // WSJT-X's "DisableClicksOnWaterfall" (default off): a click then does not set the Rx offset.
        bool disableWaterfallClicks = false;
        // The Decode menu's multithreaded FT8 decoder and its parameters (WSJT-X's
        // defaults; needs jt9 3.0.2 or later). Ft8StageSchedule.h turns them into stages.
        Ft8MultithreadSettings multithread;
        QString mode = QStringLiteral("FT8");   // "FT8" or "FT4" (the FT8/FT4 window's Mode)
        bool operator==(const Decoder&) const = default;
    } decoder;

    // The display range is also the jt9 decode range (nfa/nfb).
    struct Waterfall {
        int startHz = 100;
        int endHz = 3100;
        int timeSpanS = 120;
        QString palette = QStringLiteral("glacier");
        QString levelMode = QStringLiteral("auto");   // "auto" or "manual"
        int autoOffsetDb = 3;
        int autoRangeDb = 30;
        double floorTrackS = 3.0;
        int manualBottomDb = -100;
        int manualRangeDb = 30;
        bool showLabels = true;
        QString labelKinds = QStringLiteral("all");   // "all", "cqAndMe", "meOnly"
        int labelFontPx = 11;
        bool operator==(const Waterfall&) const = default;
    } waterfall;

    // The map's live look controls (its Display panel).
    struct Map {
        int ageMinutes = 2;                 // a station leaves this long after its last decode, 1-30; 0 = Live: the last slot only
        QString show = QStringLiteral("all");   // "all", "highlighted" (a color rule matched), "cq" (last message a CQ)
        bool labels = true;                 // callsign labels on the markers
        // As AetherMap's: Globe off, Paths off, Day/night on, Dark map off, Brightness 100.
        bool globe = false;
        bool paths = false;                 // a line from My Grid to each station
        bool dayNight = true;               // the day/night terminator
        bool dark = false;                  // the dark basemap
        int brightness = 100;               // the basemap's brightness, 20-100 %
        bool operator==(const Map&) const = default;
    } map;

    // The Decode Lists page (WSJT-X's Settings > Display). Stored defaults are
    // WSJT-X v3.0.2's (Configuration.cpp), except the font: empty and 0 mean
    // AetherSDR's own monospace look rather than WSJT-X's "Courier, 10".
    struct Display {
        bool decodesFromTop = false;       // "DecodesFromTop"
        bool insertBlank = true;           // "InsertBlank": a separator row between periods
        bool detailedBlank = true;         // "DetailedBlank": ... with the period's time stamp
        bool showDxcc = true;              // "DXCCEntity": the Country column
        bool principalPrefix = false;      // "PrincipalPrefix"
        bool dxccAllMessages = false;      // "AlwaysShowCountryNames": not only on CQs
        bool miles = false;                // "Miles"
        bool showDistance = false;         // "showDistance"
        bool showAzimuth = false;          // "showAzimuth"
        bool eraseOnBandChange = false;    // "erase_BandActivity"
        bool alternateErase = true;        // "AlternateEraseButtonBehavior"
        QString fontFamily;                // "DecodedTextFont"; empty: the default monospace
        int fontPt = 0;                    // 0: the default size
        bool operator==(const Display&) const = default;
    } display;

    // The Colors page (WSJT-X's Settings > Colors): the 16 highlight rules in
    // priority order, the options that change what a rule means, and the
    // Logbook of the World users list. Each rule has ONE color (WSJT-X's
    // foreground/background pair cannot show on the waterfall or the map): the
    // WSJT-X background, or its foreground where a scheme has no background.
    // Stored defaults are WSJT-X v3.0.2's (models/DecodeHighlightingModel.cpp
    // "Default 1", Configuration.cpp).
    struct Highlight {
        struct Rule {
            QString key;          // stable id, one of ruleKeys()
            bool enabled = false;
            QString color;        // "#rrggbb": the one color of the rule, in all three views
            bool operator==(const Rule&) const = default;
        };
        QList<Rule> rules = scheme1();   // first enabled match wins, in this order
        bool byMode = false;             // "HighlightByMode": worked means worked in this mode
        bool includeWae = false;         // "IncludeWAEEntities": WAE entities have their own name and are worked apart
        bool onlyFields = false;         // "OnlyFieldsSought": a new grid is a new grid field
        bool also73 = true;              // "Highlight73": 73 and RR73 messages are highlighted too
        // Not in WSJT-X: the worked-before and LoTW rules judge the sender of ANY message, not only
        // of CQ / QRZ (and 73 / RR73); the grid rules still need a grid, "CQ in message" stays CQ-only.
        bool allFromStation = false;
        QString lotwUrl = QStringLiteral("https://lotw.arrl.org/lotw-user-activity.csv");
        int lotwDays = 365;              // "LotWDaysSinceLastUpload"
        bool operator==(const Highlight&) const = default;

        // WSJT-X's two schemes, "Default 1" and "Default 2", in their own order.
        static QList<Rule> scheme1();
        static QList<Rule> scheme2();
        // Every stable id: WSJT-X's 16 ("myCall", "continent", "continentBand", "cqZone", ...)
        // and then the Filters menu's highlight items ("workedBand", "worked" (any band; ours, not WSJT-X's), "workedToday", "ignored",
        // "territory1".."territory4", "whitelist"), which are rules like the others, FIRST in the
        // default order (they outrank decode highlighting, as in WSJT-X); each id with WSJT-X's name (the extras with its menu's wording).
        static constexpr int kWsjtxRules = 16;
        static const QStringList& ruleKeys();
        static QString ruleName(const QString& key);
        // One of the Filters menu's highlight rules (worked before, ignore list,
        // territories, whitelist), which outrank WSJT-X's decode highlighting.
        static bool isFilterRule(const QString& key);
        // A rule's "Default 1" color; empty for an unknown key.
        static QString defaultColor(const QString& key);
    } highlight;

    // The Filters page (WSJT-X's Settings > Filters and its Filters menu). Stored
    // defaults are WSJT-X v3.0.2's (Configuration.cpp, mainwindow.cpp): everything off, the
    // lists empty. WSJT-X keeps twelve fixed entries per list; these are open lists. The
    // highlight half of the Filters menu is in `highlight` (extra rules).
    struct Filters {
        static constexpr int kMaxEntries = 100;      // per list
        bool hideListOn = false;                     // "Blacklisted": hide messages containing an entry
        QStringList hideList;                        // "Blacklist1-12"
        bool showOnlyOn = false;                     // "Whitelisted": show only messages containing an entry
        QStringList showOnly;                        // "Whitelist1-12"
        bool alwaysPassOn = false;                   // "AlwaysPass"
        QStringList alwaysPass;                      // "Pass1-12"
        bool callingOnly = false;                    // "FiltersForWord2": match the calling station's call only
        bool twoDays = false;                        // "TwoDays": "worked today" also means yesterday (UTC)
        std::array<QString, 4> territory;            // "Territory1-4": text found in the country name
        bool hideWorkedBand = false;                 // "HideB4": worked before on this band
        bool hideWorkedToday = false;                // "HideToday"
        bool hideIgnored = false;                    // "HideIgnored"
        QStringList hideContinents;                  // "HideEU" ... "HideAN", as "EU", "NA", ...
        std::array<bool, 4> hideTerritory{};         // "HideTerritory1-4"
        QStringList ignoreList;                      // WSJT-X's ignore.list file
        bool cqOnly = false;                         // "CQonly" (the Band Activity chip)
        // "BypassFilters" (the BP chip): the filters below stop hiding decodes;
        // CQ only is not bypassed (mainwindow.cpp:2705, 8454).
        bool bypass = false;
        bool operator==(const Filters&) const = default;

        // The seven continents WSJT-X can hide, in its menu's order.
        static const QStringList& continents();
    } filters;

    // The Frequencies page (WSJT-X's Settings > Frequencies). The working list is
    // WSJT-X v3.0.2's built-in one until it is edited: it is stored only when it
    // differs from the defaults (toDocument), and "Reset to WSJT-X defaults" makes
    // it equal again.
    struct Frequencies {
        QList<Ft8FrequencyItem> list = Ft8FrequencyList::defaults();
        bool operator==(const Frequencies&) const = default;
    } frequencies;

    // The Saving page (WSJT-X's Save menu): the .wav of each slot, and ALL.TXT. Stored defaults
    // are WSJT-X v3.0.2's (mainwindow.cpp:1867-1870, 1832-1835): Save None, no cleanup,
    // ALL.TXT not split. WSJT-X keeps ALL.TXT in its log directory and the .wav files in its
    // "save" directory (Configuration.cpp:1819); an empty path here means the same split under
    // the app's data location: <data>/ft8 and <data>/ft8/save (Ft8Saver::defaultAllTxtDir).
    struct Saving {
        enum class Wav { None, Decoded, All };                        // "SaveNone", "SaveDecoded", "SaveAll"
        enum class AllTxt { NoSplit, Yearly, Monthly, Disabled };     // "actionDontSplitALLTXT" ...
        Wav wav = Wav::None;
        bool removeOld = false;            // "RemoveAudioFiles": delete our .wav files older than 30 days
        AllTxt allTxt = AllTxt::NoSplit;
        QString saveDir;                   // the .wav directory; empty: the default
        QString allTxtDir;                 // the ALL.TXT directory; empty: the default
        bool operator==(const Saving&) const = default;
    } saving;

    // The Alerts page (WSJT-X's Settings > Alerts). Stored defaults are WSJT-X v3.0.2's
    // (Configuration.cpp:2686-2701): audio alerts off and every category off. `categories` holds
    // the keys of the checked ones, in priority order (categoryKeys()); "DX Call or DX Grid" and
    // "Message received" have no key until they work. `wanted` is WSJT-X's "Highlight orange" and
    // "Highlight blue" lists in one: entries are a callsign, a grid, a 2-3 letter prefix ending
    // in ';' or the directional word of a "CQ DX ..." call.
    struct Alerts {
        static constexpr int kMaxWanted = 200;
        // Every category, highest priority first: the order WSJT-X plays them in (displaytext.cpp
        // AudioAlerts), with Wanted ahead of the rest as WSJT-X plays it at once
        // (mainwindow.cpp:7215) rather than on the period timer.
        static const QStringList& categoryKeys();
        static QString categoryName(const QString& key);   // WSJT-X's label for it
        bool enabled = false;              // "alert_Enabled"
        QStringList categories;            // "alert_CQ", "alert_MyCall", "alert_DXCC" ...
        QStringList wanted;                // "HighlightOrangeCallsigns" / "HighlightBlueCallsigns"
        bool operator==(const Alerts&) const = default;
    } alerts;

    // Clamps every field to its documented range and cases call and grid.
    void normalize();
    bool operator==(const Ft8ToolConfig&) const = default;

    // Pure (no AppSettings), for tests. fromDocument reads the active set,
    // defaults for anything absent or invalid. toDocument overwrites only the
    // fields this version owns inside `existing`, keeping other sets, unknown
    // keys and a newer schema number.
    static Ft8ToolConfig fromDocument(const QJsonObject& doc);
    static QJsonObject toDocument(const QJsonObject& existing, const Ft8ToolConfig& cfg);

    // AppSettings wrappers.
    static Ft8ToolConfig load();
    void save() const;         // one setValue, then AppSettings::save()
};

} // namespace AetherSDR
