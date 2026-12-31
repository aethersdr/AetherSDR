// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: the FT8 tool's working-frequencies list
// and Station Information, and the pure rules the band selector uses. The
// default list is WSJT-X v3.0.2's (models/FrequencyList.cpp
// `default_frequency_list`), every row with its fields.

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

namespace AetherSDR {

// One row of WSJT-X's working-frequencies table (FrequencyList_v2_101::Item).
struct Ft8FrequencyItem {
    qint64 hz = 0;              // the dial frequency
    QString mode;               // one of Ft8FrequencyList::modes()
    int region = 0;             // IARU region: 0 All, 1, 2, 3
    QString description;
    QString source;
    QDateTime start;            // UTC; invalid: no start
    QDateTime end;              // UTC; invalid: no end
    bool preferred = false;
    bool operator==(const Ft8FrequencyItem&) const = default;
};

class Ft8FrequencyList {
public:
    // WSJT-X's built-in list, in its order.
    static const QList<Ft8FrequencyItem>& defaults();

    // WSJT-X's mode names (models/Modes.cpp), "All" first, and its region names.
    static const QStringList& modes();
    static QString regionName(int region);          // "All", "Region 1", ...
    static QStringList regionNames();

    // The ADIF band names (models/Bands.cpp), and the band holding a frequency
    // (empty when it is in none).
    static const QStringList& bandNames();
    static QString bandName(qint64 hz);

    // "20m 14.074": the band and the dial in MHz to the kHz.
    static QString label(const Ft8FrequencyItem& item);

    // Whether a row is kept by an IARU region filter (FrequencyList.cpp:654-657),
    // a mode filter (:658-663: a row of mode "All" passes unless the mode is
    // FreqCal) and the date window (:664-668: a missing start or end is open).
    static bool accepts(const Ft8FrequencyItem& item, int region, const QString& mode,
                        const QDateTime& nowUtc);

    // What the band selector offers: the rows that pass, the preferred ones first
    // and the rest after them, each group by frequency. `preferredCount` is the
    // size of the first group.
    static QList<Ft8FrequencyItem> selectable(const QList<Ft8FrequencyItem>& list, int region,
                                              const QString& mode, const QDateTime& nowUtc,
                                              int* preferredCount = nullptr);

    // The index of the entry the dial (MHz) is on, within half a hertz; -1 when
    // it is on none.
    static int indexOfDial(const QList<Ft8FrequencyItem>& entries, double dialMhz);

    // WSJT-X's best_working_frequency(f) (FrequencyList.cpp:534-565), for a mode switch: the entry
    // in the same band as `dialHz`, the first preferred one, else the closest. -1 when the band
    // has none (or the dial is in no band).
    static int bestInBand(const QList<Ft8FrequencyItem>& entries, qint64 dialHz);
};

} // namespace AetherSDR
