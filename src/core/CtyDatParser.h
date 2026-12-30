#pragma once

#include <QList>
#include <QString>
#include <QHash>
#include <QSet>

namespace AetherSDR {

struct DxccEntity {
    QString primaryPrefix;   // e.g. "G"; a WAE-only entity keeps cty.dat's '*' ("*IT9")
    QString dxccPrefix;      // the DXCC entity it counts for: "I" for "*IT9", otherwise primaryPrefix
    QString displayPrefix;   // for people: cty.dat's case, without the '*' ("GM/s")
    QString name;            // e.g. "England"
    QString continent;       // e.g. "EU"
    int     cqZone{0};
    int     ituZone{0};
    // Entity center from cty.dat, east-positive longitude (the file stores
    // west-positive; the parser flips it).  hasLatLon false on parse issues.
    double  latitude{0.0};
    double  longitude{0.0};
    bool    hasLatLon{false};
};

// ---------------------------------------------------------------------------
// CtyDatParser
//
// Parses the AD1C cty.dat file and resolves callsigns to DXCC entities via
// longest-prefix matching.  Load once at startup; queries are O(prefix_len).
//
// The lookup rules follow WSJT-X's (GPL-3.0) logbook/AD1CCty.cpp and Radio.cpp:
//  - the first entity that lists a prefix or call keeps it;
//  - only listed entries match: a header's primary prefix is a name;
//  - an entry's (CQ zone), [ITU zone], {continent} and <lat/lon> overrides
//    apply to the calls it matches;
//  - KG4 calls other than 2x2 are the United States, not Guantanamo Bay;
//  - in a compound call the shorter side decides, unless it is a suffix that is
//    never a prefix (/P, /R, /4, ...) or matches nothing (/B, /50); /MM and /AM
//    are in no entity.
// ---------------------------------------------------------------------------
class CtyDatParser {
public:
    // Returns true on success.
    bool loadFromFile(const QString& path);
    bool loadFromResource(const QString& resourcePath);   // e.g. ":/cty.dat"

    // Resolve callsign -> prefix of the DXCC entity it counts for ("G", "VK", …),
    // for worked status.  cty.dat's '*' entities (Sicily, Shetland, Vienna Intl
    // Ctr, …) are separate for WAE/CQ contests only, so they resolve to the DXCC
    // entity they belong to.  Returns empty string if no match.
    QString resolveDxccPrefix(const QString& callsign) const;

    // Look up entity details by primary prefix.
    const DxccEntity* entityByPrefix(const QString& primaryPrefix) const;

    // Resolve a callsign to the entity cty.dat lists it under, with the matched
    // entry's overrides applied, or nullptr when nothing matches.
    const DxccEntity* entityForCallsign(const QString& callsign) const;

    // Every entity, in no particular order.
    QList<DxccEntity> entities() const { return m_entityByPrefix.values(); }

    int entityCount() const { return m_entityByPrefix.size(); }
    bool isLoaded()   const { return !m_entityByPrefix.isEmpty(); }

private:
    void parse(const QStringList& lines);

    // The key of the entry (exact call or prefix) that matches, or empty.
    QString matchedEntry(const QString& callsign) const;
    // The longest listed prefix of one part of a call, or empty.
    QString matchedPrefix(const QString& call) const;

    // exact-match table:  "=VK9XX"  -> primaryPrefix
    QHash<QString, QString> m_exactMatch;
    // prefix table: "VK9X" -> primaryPrefix
    QHash<QString, QString> m_prefixTable;
    // entries with overrides: the entity with them applied
    QHash<QString, DxccEntity> m_overridden;
    // entity details keyed by primaryPrefix
    QHash<QString, DxccEntity> m_entityByPrefix;
    int m_maxPrefixLen{0};
};

} // namespace AetherSDR
