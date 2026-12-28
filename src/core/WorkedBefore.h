#pragma once

#include <QDate>
#include <QHash>
#include <QString>
#include <QVector>

namespace AetherSDR {

class CtyDatParser;
struct DxccEntity;
struct QsoRecord;

// What a log has worked before: calls, grids, grid fields, entities, continents and
// zones, each on any band or one, in any mode or one. The questions are those of
// WSJT-X's logbook/WorkedBefore.cpp (GPL-3.0).
//
// It is separate from DxccWorkedStatus, which spot coloring uses and every import
// fills. This one costs more, so only a feature that asks these questions builds it.
// load() may run on a worker thread; queries are const.
class WorkedBefore {
public:
    // `cty` gives each QSO's entity, continent and zones; without it those stay empty.
    void load(const QVector<QsoRecord>& records, const CtyDatParser* cty);
    void add(const QsoRecord& record, const CtyDatParser* cty);
    void clear();
    bool isEmpty() const { return m_seen[Call].isEmpty(); }

    // An empty `band` is any band. `mode` is an exact mode ("FT8"), a mode group
    // ("DATA"), or empty for any mode.
    // The call as logged: W1ABC/P is another call than W1ABC, as in WSJT-X.
    bool callWorked(const QString& call, const QString& band, const QString& mode) const;
    // The 4-character square; with `fieldOnly`, any square of its field ("FN").
    bool gridWorked(const QString& grid, const QString& band, const QString& mode, bool fieldOnly = false) const;
    // By the DXCC list, a WAE entity such as Sicily counts as its DXCC entity, Italy. With
    // `includeWae` the two count apart, as for the WAE award and CQ contests.
    bool entityWorked(const DxccEntity& entity, const QString& band, const QString& mode,
                      bool includeWae = false) const;
    bool continentWorked(const QString& continent, const QString& band, const QString& mode) const;
    bool cqZoneWorked(int zone, const QString& band, const QString& mode) const;
    bool ituZoneWorked(int zone, const QString& band, const QString& mode) const;
    // The latest QSO with this station, whatever it signed: /P and prefixes don't count.
    QDate lastQsoDate(const QString& call) const;

private:
    enum Kind { Call, Grid, Field, Entity, WaeEntity, Continent, CqZone, ItuZone, KindCount };
    // One band and mode something was worked in; indexes into m_names.
    struct Slot {
        quint16 band;
        quint16 mode;
        quint16 modeGroup;
        bool operator==(const Slot&) const = default;
    };

    quint16 intern(const QString& name);
    void see(Kind kind, const QString& value, Slot slot);
    bool worked(Kind kind, const QString& value, const QString& band, const QString& mode) const;

    QHash<QString, QVector<Slot>> m_seen[KindCount];
    QHash<QString, quint16> m_names;    // bands and modes, upper case; 0 is empty or unknown
    QHash<QString, QDate> m_lastQso;    // by base call
};

} // namespace AetherSDR
