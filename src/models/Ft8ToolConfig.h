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
        QString show = QStringLiteral("all");   // "all", "cq" (last message a CQ)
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
