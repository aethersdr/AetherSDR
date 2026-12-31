// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8FrequencyList.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace AetherSDR {

namespace {

// WSJT-X v3.0.2 models/Bands.cpp (the ADIF band table).
struct AdifBand {
    const char* name;
    qint64 low;
    qint64 high;
};
constexpr AdifBand kBands[] = {
    {"2190m", 135700LL, 137800LL},         {"630m", 472000LL, 479000LL},
    {"560m", 501000LL, 504000LL},          {"160m", 1800000LL, 2000000LL},
    {"80m", 3500000LL, 4000000LL},         {"60m", 5060000LL, 5450000LL},
    {"40m", 7000000LL, 7300000LL},         {"30m", 10100000LL, 10150000LL},
    {"20m", 14000000LL, 14350000LL},       {"17m", 18068000LL, 18168000LL},
    {"15m", 21000000LL, 21450000LL},       {"12m", 24890000LL, 24990000LL},
    {"10m", 28000000LL, 29700000LL},       {"8m", 40000000LL, 45000000LL},
    {"6m", 50000000LL, 54000000LL},        {"5m", 54000001LL, 69900000LL},
    {"4m", 70000000LL, 71000000LL},        {"2m", 144000000LL, 148000000LL},
    {"1.25m", 222000000LL, 225000000LL},   {"70cm", 420000000LL, 450000000LL},
    {"33cm", 902000000LL, 928000000LL},    {"23cm", 1240000000LL, 1300000000LL},
    {"13cm", 2300000000LL, 2450000000LL},  {"9cm", 3300000000LL, 3500000000LL},
    {"6cm", 5650000000LL, 5925000000LL},   {"3cm", 10000000000LL, 10500000000LL},
    {"1.25cm", 24000000000LL, 24250000000LL}, {"6mm", 47000000000LL, 47200000000LL},
    {"4mm", 75500000000LL, 81000000000LL}, {"2.5mm", 119980000000LL, 125020000000LL},
    {"2mm", 133000000000LL, 149000000000LL}, {"1mm", 241000000000LL, 250000000000LL},
};

struct Row {
    qint64 hz;
    const char* mode;
    int region;
    const char* description;
    const char* source;
    bool preferred;
};

// WSJT-X v3.0.2 models/FrequencyList.cpp `default_frequency_list`, row for row
// (none has a start or end date).
constexpr Row kDefaults[] = {
        {198000LL, "FreqCal", 1, "", "", false},
        {4996000LL, "FreqCal", 1, "", "", false},
        {9996000LL, "FreqCal", 1, "", "", false},
        {14996000LL, "FreqCal", 1, "", "", false},
        {660000LL, "FreqCal", 2, "", "", false},
        {880000LL, "FreqCal", 2, "", "", false},
        {1210000LL, "FreqCal", 2, "", "", false},
        {2500000LL, "FreqCal", 0, "", "", false},
        {3330000LL, "FreqCal", 0, "", "", false},
        {5000000LL, "FreqCal", 0, "", "", false},
        {7850000LL, "FreqCal", 0, "", "", false},
        {10000000LL, "FreqCal", 0, "", "", false},
        {14670000LL, "FreqCal", 0, "", "", false},
        {15000000LL, "FreqCal", 0, "", "", false},
        {20000000LL, "FreqCal", 0, "", "", false},
        {136000LL, "WSPR", 0, "", "", false},
        {136000LL, "FST4", 0, "", "", false},
        {136000LL, "FST4W", 0, "", "", false},
        {136000LL, "JT9", 0, "", "", false},
        {474200LL, "JT9", 0, "", "", false},
        {474200LL, "FST4", 0, "", "", false},
        {474200LL, "WSPR", 0, "", "", false},
        {474200LL, "FST4W", 0, "", "", false},
        {1836600LL, "WSPR", 0, "", "", false},
        {1836800LL, "FST4W", 0, "", "", false},
        {1838000LL, "JT65", 0, "", "", false},
        {1839000LL, "JT9", 0, "", "", false},
        {1839000LL, "FST4", 0, "", "", false},
        {1840000LL, "FT8", 0, "", "", true},
        {3567000LL, "FT8", 0, "", "", false},
        {3570000LL, "JT65", 0, "", "", false},
        {3572000LL, "JT9", 0, "", "", false},
        {3573000LL, "FT8", 0, "", "", true},
        {3568600LL, "WSPR", 0, "", "", false},
        {3568600LL, "FST4W", 0, "", "", false},
        {3575000LL, "FT4", 0, "", "", true},
        {3568000LL, "FT4", 3, "", "", false},
        {5357000LL, "JT65", 0, "", "", false},
        {5357000LL, "JT9", 0, "", "", false},
        {5357000LL, "FT8", 0, "", "", true},
        {5357000LL, "FT4", 0, "", "", true},
        {7038600LL, "WSPR", 0, "", "", false},
        {7038600LL, "FST4W", 0, "", "", false},
        {7056000LL, "FT8", 0, "", "", false},
        {7074000LL, "FT8", 0, "", "", true},
        {7076000LL, "JT65", 0, "", "", false},
        {7078000LL, "JT9", 0, "", "", false},
        {7047500LL, "FT4", 0, "", "", true},
        {10131000LL, "FT8", 0, "", "", false},
        {10136000LL, "FT8", 0, "", "", true},
        {10138000LL, "JT65", 0, "", "", false},
        {10138700LL, "WSPR", 0, "", "", false},
        {10138700LL, "FST4W", 0, "", "", false},
        {10140000LL, "JT9", 0, "", "", false},
        {10140000LL, "FT4", 0, "", "", true},
        {14095600LL, "WSPR", 0, "", "", false},
        {14095600LL, "FST4W", 0, "", "", false},
        {14074000LL, "FT8", 0, "", "", true},
        {14090000LL, "FT8", 0, "", "", false},
        {14076000LL, "JT65", 0, "", "", false},
        {14078000LL, "JT9", 0, "", "", false},
        {14080000LL, "FT4", 0, "", "", true},
        {18095000LL, "FT8", 0, "", "", false},
        {18100000LL, "FT8", 0, "", "", true},
        {18102000LL, "JT65", 0, "", "", false},
        {18104000LL, "JT9", 0, "", "", false},
        {18104000LL, "FT4", 0, "", "", true},
        {18104600LL, "WSPR", 0, "", "", false},
        {18104600LL, "FST4W", 0, "", "", false},
        {21074000LL, "FT8", 0, "", "", true},
        {21091000LL, "FT8", 0, "", "", false},
        {21076000LL, "JT65", 0, "", "", false},
        {21078000LL, "JT9", 0, "", "", false},
        {21094600LL, "WSPR", 0, "", "", false},
        {21094600LL, "FST4W", 0, "", "", false},
        {21140000LL, "FT4", 0, "", "", true},
        {24911000LL, "FT8", 0, "", "", false},
        {24915000LL, "FT8", 0, "", "", true},
        {24917000LL, "JT65", 0, "", "", false},
        {24919000LL, "JT9", 0, "", "", false},
        {24919000LL, "FT4", 0, "", "", true},
        {24924600LL, "WSPR", 0, "", "", false},
        {24924600LL, "FST4W", 0, "", "", false},
        {28074000LL, "FT8", 0, "", "", true},
        {28091000LL, "FT8", 0, "", "", false},
        {28076000LL, "JT65", 0, "", "", false},
        {28078000LL, "JT9", 0, "", "", false},
        {28124600LL, "WSPR", 0, "", "", false},
        {28124600LL, "FST4W", 0, "", "", false},
        {28180000LL, "FT4", 0, "", "", true},
        {50200000LL, "Echo", 0, "", "", false},
        {50211000LL, "Q65", 0, "EME", "", false},
        {50275000LL, "Q65", 0, "", "", true},
        {50276000LL, "JT65", 2, "", "", false},
        {50276000LL, "JT65", 3, "", "", false},
        {50380000LL, "MSK144", 1, "", "", false},
        {50260000LL, "MSK144", 2, "", "", false},
        {50260000LL, "MSK144", 3, "", "", false},
        {50293000LL, "WSPR", 2, "", "", false},
        {50293000LL, "WSPR", 3, "", "", false},
        {50293000LL, "FST4W", 2, "", "", false},
        {50293000LL, "FST4W", 3, "", "", false},
        {50310000LL, "JT65", 0, "", "", false},
        {50312000LL, "JT9", 0, "", "", false},
        {50313000LL, "FT8", 0, "", "", true},
        {50318000LL, "FT4", 0, "", "", true},
        {50323000LL, "FT8", 0, "", "", false},
        {70102000LL, "JT65", 1, "", "", false},
        {70104000LL, "JT9", 1, "", "", false},
        {70091000LL, "WSPR", 1, "", "", false},
        {70091000LL, "FST4W", 1, "", "", false},
        {70154000LL, "FT8", 1, "", "", true},
        {70230000LL, "MSK144", 1, "", "", false},
        {144116000LL, "Q65", 0, "EME", "", false},
        {144120000LL, "JT65", 0, "", "", false},
        {144120000LL, "Echo", 0, "", "", false},
        {144170000LL, "FT4", 0, "", "", true},
        {144174000LL, "FT8", 0, "", "", true},
        {144180000LL, "Q65", 0, "", "", true},
        {144360000LL, "MSK144", 1, "", "", false},
        {144150000LL, "MSK144", 2, "", "", false},
        {144489000LL, "WSPR", 0, "", "", false},
        {144489000LL, "FST4W", 0, "", "", false},
        {222065000LL, "Echo", 2, "", "", false},
        {222065000LL, "JT65", 2, "", "", false},
        {222065000LL, "Q65", 2, "", "", false},
        {222174000LL, "FT8", 2, "", "", true},
        {432065000LL, "Echo", 0, "", "", false},
        {432065000LL, "JT65", 0, "", "", false},
        {432174000LL, "FT8", 0, "", "", true},
        {432300000LL, "WSPR", 0, "", "", false},
        {432360000LL, "MSK144", 0, "", "", false},
        {432065000LL, "Q65", 0, "EME", "", false},
        {902065000LL, "JT65", 2, "", "", false},
        {902065000LL, "Q65", 2, "", "", false},
        {1296065000LL, "Echo", 0, "", "", false},
        {1296065000LL, "JT65", 0, "", "", false},
        {1296500000LL, "WSPR", 0, "", "", false},
        {1296065000LL, "Q65", 0, "", "", false},
        {1296174000LL, "FT8", 0, "", "", true},
        // FrequencyList.cpp:353-388: the microwave rows, QO-100's two "All" rows among them.
        {2301000000LL, "Echo", 0, "", "", false},
        {2301065000LL, "JT4", 0, "", "", false},
        {2301065000LL, "JT65", 0, "", "", false},
        {2301065000LL, "Q65", 0, "", "", false},
        {2304065000LL, "Echo", 0, "", "", false},
        {2304065000LL, "JT4", 0, "", "", false},
        {2304065000LL, "JT65", 0, "", "", false},
        {2304065000LL, "Q65", 0, "", "", false},
        {2320065000LL, "Echo", 0, "", "", false},
        {2320065000LL, "JT4", 0, "", "", false},
        {2320065000LL, "JT65", 0, "", "", false},
        {2320065000LL, "Q65", 0, "", "", false},
        {2400040000LL, "All", 0, "QO-100 Uplink", "", false},
        {3400065000LL, "Echo", 0, "", "", false},
        {3400065000LL, "JT4", 0, "", "", false},
        {3400065000LL, "JT65", 0, "", "", false},
        {3400065000LL, "Q65", 0, "", "", false},
        {5760065000LL, "Echo", 0, "", "", false},
        {5760065000LL, "JT4", 0, "", "", false},
        {5760065000LL, "JT65", 0, "", "", false},
        {5760200000LL, "Q65", 0, "", "", false},
        {10368100000LL, "Echo", 0, "", "", false},
        {10368200000LL, "JT4", 0, "", "", false},
        {10368200000LL, "Q65", 0, "", "", false},
        {10489540000LL, "All", 0, "QO-100 Downlink", "", false},
        {24048100000LL, "Echo", 0, "", "", false},
        {24048200000LL, "JT4", 0, "", "", false},
        {24048200000LL, "Q65", 0, "", "", false},
};

} // namespace

const QList<Ft8FrequencyItem>& Ft8FrequencyList::defaults()
{
    static const QList<Ft8FrequencyItem> list = [] {
        QList<Ft8FrequencyItem> l;
        for (const Row& r : kDefaults) {
            Ft8FrequencyItem i;
            i.hz = r.hz;
            i.mode = QString::fromLatin1(r.mode);
            i.region = r.region;
            i.description = QString::fromLatin1(r.description);
            i.source = QString::fromLatin1(r.source);
            i.preferred = r.preferred;
            l.append(i);
        }
        return l;
    }();
    return list;
}

const QStringList& Ft8FrequencyList::modes()
{
    // models/Modes.cpp
    static const QStringList m = {
        QStringLiteral("All"),   QStringLiteral("JT65"),   QStringLiteral("JT9"),    QStringLiteral("JT4"),
        QStringLiteral("WSPR"),  QStringLiteral("Echo"),   QStringLiteral("MSK144"), QStringLiteral("FreqCal"),
        QStringLiteral("FT8"),   QStringLiteral("FT4"),    QStringLiteral("FST4"),   QStringLiteral("FST4W"),
        QStringLiteral("Q65"),
    };
    return m;
}

QString Ft8FrequencyList::regionName(int region)
{
    switch (region) {
    case 1: return QCoreApplication::translate("Ft8FrequencyList", "Region 1");
    case 2: return QCoreApplication::translate("Ft8FrequencyList", "Region 2");
    case 3: return QCoreApplication::translate("Ft8FrequencyList", "Region 3");
    default: return QCoreApplication::translate("Ft8FrequencyList", "All");
    }
}

QStringList Ft8FrequencyList::regionNames()
{
    return {regionName(0), regionName(1), regionName(2), regionName(3)};
}

const QStringList& Ft8FrequencyList::bandNames()
{
    static const QStringList n = [] {
        QStringList l;
        for (const AdifBand& b : kBands) l.append(QString::fromLatin1(b.name));
        return l;
    }();
    return n;
}

QString Ft8FrequencyList::bandName(qint64 hz)
{
    for (const AdifBand& b : kBands)
        if (b.low <= hz && hz <= b.high) return QString::fromLatin1(b.name);
    return QString();
}

QString Ft8FrequencyList::label(const Ft8FrequencyItem& item)
{
    const QString mhz = QString::number(double(item.hz) / 1.0e6, 'f', 3);
    const QString band = bandName(item.hz);
    return band.isEmpty() ? mhz : QStringLiteral("%1 %2").arg(band, mhz);
}

bool Ft8FrequencyList::accepts(const Ft8FrequencyItem& item, int region, const QString& mode,
                               const QDateTime& nowUtc)
{
    if (region != 0 && item.region != 0 && item.region != region) return false;
    if (mode != QLatin1String("All")) {
        const bool all = item.mode == QLatin1String("All") && mode != QLatin1String("FreqCal");
        if (!all && item.mode != mode) return false;
    }
    if (item.start.isValid() && item.start > nowUtc) return false;
    if (item.end.isValid() && item.end < nowUtc) return false;
    return true;
}

QList<Ft8FrequencyItem> Ft8FrequencyList::selectable(const QList<Ft8FrequencyItem>& list, int region,
                                                     const QString& mode, const QDateTime& nowUtc,
                                                     int* preferredCount)
{
    QList<Ft8FrequencyItem> preferred, rest;
    for (const Ft8FrequencyItem& i : list)
        if (accepts(i, region, mode, nowUtc)) (i.preferred ? preferred : rest).append(i);
    const auto byHz = [](const Ft8FrequencyItem& a, const Ft8FrequencyItem& b) { return a.hz < b.hz; };
    std::stable_sort(preferred.begin(), preferred.end(), byHz);
    std::stable_sort(rest.begin(), rest.end(), byHz);
    if (preferredCount) *preferredCount = int(preferred.size());
    return preferred + rest;
}

int Ft8FrequencyList::indexOfDial(const QList<Ft8FrequencyItem>& entries, double dialMhz)
{
    for (int i = 0; i < entries.size(); ++i)
        if (std::abs(double(entries[i].hz) - dialMhz * 1.0e6) < 0.5) return i;
    return -1;
}

int Ft8FrequencyList::bestInBand(const QList<Ft8FrequencyItem>& entries, qint64 dialHz)
{
    const QString band = bandName(dialHz);
    if (band.isEmpty()) return -1;
    int best = -1;
    qint64 bestDelta = 0;
    for (int i = 0; i < entries.size(); ++i) {
        if (bandName(entries[i].hz) != band) continue;
        if (entries[i].preferred) return i;
        const qint64 delta = std::abs(dialHz - entries[i].hz);
        if (best < 0 || delta < bestDelta) {
            best = i;
            bestDelta = delta;
        }
    }
    return best;
}

} // namespace AetherSDR
