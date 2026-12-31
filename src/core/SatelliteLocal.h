#pragma once

#include "satcore/satcore.h"

#include <QByteArray>
#include <QDateTime>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace AetherSDR {

// One line of the satellite list: what a satellite is called in the element
// files and what it is worked on. Elements say where a satellite is; this
// says how to use it. The list ships with the program and the user may add
// to it or correct it (see mergeLists).
struct SatListEntry {
    QString key;               // short name, unique: "RS-44"
    QString display;           // as shown; the key when empty
    QString elementsName;      // its name in the element files: "RS-44 & BREEZE-KM R/B"
    int catalog{0};            // NORAD catalogue number; 0 = find it by name
    double downKhz{0.0};
    double upKhz{0.0};
    double rxKhz{0.0};         // a signal to receive only (weather pictures)
    QString downMode;
    QString upMode;
    bool inverting{false};
    std::optional<double> toneHz;
    QString note;
    bool hidden{false};        // a user entry that takes a shipped one off the list
};

// One pass of one satellite over the station.
struct SatPass {
    QString key;               // the list's key for the satellite
    QString name;
    QDateTime aos;
    QDateTime los;
    double aosAz{0.0};
    double losAz{0.0};
    double peakAz{0.0};
    double peakEl{0.0};
    double downlinkMhz{0.0};   // 0 = not given
    double uplinkMhz{0.0};     // 0 = not given
    bool receiveOnly{false};   // downlinkMhz is a weather signal, not for a transceiver
    QString downMode;
    QString upMode;
    bool inverting{false};     // a transponder that turns the passband over ("REV")
    std::optional<double> toneHz;  // the access tone: 0 = none; not set = the list does not say
    QString note;              // the list's own advice, e.g. the tone that opens it
    QVector<QPointF> track;    // x = azimuth, y = elevation; evenly spaced AOS..LOS
};

struct SatPassList {
    QDateTime at;              // the time the passes were worked out for
    QDateTime newestEpoch;     // of the element sets used; invalid when there are none
    QVector<SatPass> passes;   // in order of rising
    QStringList outOfDate;     // keys whose only element sets are too old, or dated ahead of `at'
};

// One satellite at one moment, as heard and as it must be sent to.
struct SatLive {
    double downlinkHz{0.0};    // with Doppler, as heard at the station
    QDateTime at;
    double uplinkHz{0.0};      // what to transmit on so the satellite hears its own; 0 = none
};

// Passes and Doppler worked out here, from element sets and the list above:
// with no outside service. Pure: no network, no files, no clock of its own.
class SatelliteLocal {
public:
    static QVector<SatListEntry> parseList(const QByteArray& json, QString* error = nullptr);
    // The user's entries win, key by key; new keys are added; "hidden" removes.
    static QVector<SatListEntry> mergeLists(const QVector<SatListEntry>& shipped,
                                            const QVector<SatListEntry>& user);

    struct ElementFile {
        QVector<satcore::Elements> sets;
        QDateTime newestEpoch;
        int rejected{0};       // sets that could not be read
    };
    // Reads OMM as JSON or CSV (AMSAT, CelesTrak) or classic two-line text.
    static ElementFile parseElements(const QByteArray& data);

    // "40.6892, -74.0445" (north and east positive) or a Maidenhead locator
    // of 4, 6, 8 or 10 characters (its centre). Height is not asked for.
    static std::optional<satcore::Station> parseStation(const QString& text);

    void setList(const QVector<SatListEntry>& list);
    void setElements(const ElementFile& file);
    void setStation(const std::optional<satcore::Station>& station);

    // Empty when passes can be worked out; otherwise what is missing.
    QString notReady() const;
    // Listed satellites with no usable element set (not found, or an orbit
    // this program cannot work out).
    QStringList withoutOrbit() const { return m_withoutOrbit; }
    // Listed satellites past kMaxSatellites, which are not worked out.
    int overLimit() const { return m_overLimit; }
    // What a key is shown as: the list's display name, or the key itself.
    QString displayName(const QString& key) const;
    QDateTime newestEpoch() const { return m_newestEpoch; }

    SatPassList passes(const QDateTime& now, double minElDeg, double hours = 24.0) const;
    std::optional<SatLive> live(const QString& key, const QDateTime& now) const;

    // Pure helpers over a worked-out list.
    // Az/el at `t`, interpolated along the pass's track; empty outside the pass.
    static std::optional<QPointF> positionAt(const SatPass& pass, const QDateTime& t);
    static bool isUp(const SatPass& pass, const QDateTime& t) { return pass.aos <= t && t < pass.los; }
    // The first `count` passes not yet over at `t`, including any in progress.
    static QVector<SatPass> passesFrom(const SatPassList& list, const QDateTime& t, int count);

    static constexpr int kTrackPoints = 61;
    static constexpr int kMaxPassesPerSatellite = 18;
    static constexpr int kMaxSets = 5000;
    // The pass list is worked out on the GUI thread: about 1.3 ms a satellite
    // for 24 hours (measured, optimised build), so this many stay under 0.1 s.
    static constexpr int kMaxSatellites = 50;
    // Elements are a prediction that goes wrong with age: a month-old set can
    // put a low satellite minutes out and its Doppler kHz out. A set dated
    // ahead of the clock is a damaged file or a wrong clock.
    static constexpr int kMaxElementAgeDays = 30;
    static constexpr int kMaxElementAheadDays = 1;
    static constexpr double kMaxHours = 240.0;      // longest pass list
    // Pure: may a set with this epoch be used at `now`?
    static bool elementsUsableAt(double epochUnix, double unixNow);

private:
    // One listed satellite with the element sets found for it, newest first.
    struct Known {
        SatListEntry entry;
        QVector<satcore::Orbit> orbits;
    };
    void rebuild();
    // The newest set that is neither too old nor ahead of `unixNow`; null if none.
    static const satcore::Orbit* usableOrbit(const Known& known, double unixNow);

    QVector<SatListEntry> m_list;
    ElementFile m_file;
    std::optional<satcore::Station> m_station;
    QVector<Known> m_known;
    QStringList m_withoutOrbit;
    int m_overLimit{0};
    QDateTime m_newestEpoch;
};

} // namespace AetherSDR
