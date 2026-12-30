#include "WorkedBefore.h"

#include "AdifParser.h"
#include "CallsignUtils.h"
#include "CtyDatParser.h"

#include <algorithm>
#include <limits>

namespace AetherSDR {

void WorkedBefore::clear()
{
    *this = {};
}

void WorkedBefore::load(const QVector<QsoRecord>& records, const CtyDatParser* cty)
{
    clear();
    for (const QsoRecord& record : records) {
        add(record, cty);
    }
}

void WorkedBefore::add(const QsoRecord& record, const CtyDatParser* cty)
{
    const QString call = record.callsign.trimmed().toUpper();
    if (call.isEmpty()) {
        return;
    }
    const Slot slot{intern(record.band), intern(record.mode), intern(record.modeGroup)};
    see(Call, call, slot);
    see(Grid, record.gridsquare.toUpper(), slot);
    see(Field, record.gridsquare.left(2).toUpper(), slot);
    if (const DxccEntity* entity = cty ? cty->entityForCallsign(call) : nullptr) {
        see(Entity, entity->dxccPrefix, slot);
        see(WaeEntity, entity->primaryPrefix, slot);
        see(Continent, entity->continent, slot);
        see(CqZone, QString::number(entity->cqZone), slot);
        see(ItuZone, QString::number(entity->ituZone), slot);
    }
    if (record.qsoDate.isValid()) {
        QDate& last = m_lastQso[Callsigns::baseCall(call)];
        if (!last.isValid() || record.qsoDate > last) {
            last = record.qsoDate;
        }
    }
}

quint16 WorkedBefore::intern(const QString& name)
{
    const QString key = name.toUpper();
    if (key.isEmpty()) {
        return 0;
    }
    if (const auto it = m_names.constFind(key); it != m_names.cend()) {
        return it.value();
    }
    // Real logs hold a few dozen bands and modes. Names past the last index stay unknown, so
    // a hostile log can hide a QSO's band or mode, but never match another one's.
    if (m_names.size() >= std::numeric_limits<quint16>::max()) {
        return 0;
    }
    const auto index = static_cast<quint16>(m_names.size() + 1);
    m_names.insert(key, index);
    return index;
}

void WorkedBefore::see(Kind kind, const QString& value, Slot slot)
{
    if (value.isEmpty()) {
        return;
    }
    QVector<Slot>& places = m_seen[kind][value];
    if (!places.contains(slot)) {
        places.append(slot);
    }
}

bool WorkedBefore::worked(Kind kind, const QString& value, const QString& band, const QString& mode) const
{
    const auto seen = m_seen[kind].constFind(value);
    if (value.isEmpty() || seen == m_seen[kind].cend()) {
        return false;
    }
    const quint16 wantedBand = m_names.value(band.toUpper(), 0);
    const quint16 wantedMode = m_names.value(mode.toUpper(), 0);
    if ((!band.isEmpty() && !wantedBand) || (!mode.isEmpty() && !wantedMode)) {
        return false;   // a band or mode the log never names
    }
    return std::any_of(seen->cbegin(), seen->cend(), [=](const Slot& slot) {
        return (!wantedBand || slot.band == wantedBand)
            && (!wantedMode || slot.mode == wantedMode || slot.modeGroup == wantedMode);
    });
}

bool WorkedBefore::callWorked(const QString& call, const QString& band, const QString& mode) const
{
    return worked(Call, call.trimmed().toUpper(), band, mode);
}

bool WorkedBefore::gridWorked(const QString& grid, const QString& band, const QString& mode, bool fieldOnly) const
{
    return worked(fieldOnly ? Field : Grid, grid.left(fieldOnly ? 2 : 4).toUpper(), band, mode);
}

bool WorkedBefore::entityWorked(const DxccEntity& entity, const QString& band, const QString& mode,
                                bool includeWae) const
{
    return includeWae ? worked(WaeEntity, entity.primaryPrefix, band, mode)
                      : worked(Entity, entity.dxccPrefix, band, mode);
}

bool WorkedBefore::continentWorked(const QString& continent, const QString& band, const QString& mode) const
{
    return worked(Continent, continent, band, mode);
}

bool WorkedBefore::cqZoneWorked(int zone, const QString& band, const QString& mode) const
{
    return worked(CqZone, QString::number(zone), band, mode);
}

bool WorkedBefore::ituZoneWorked(int zone, const QString& band, const QString& mode) const
{
    return worked(ItuZone, QString::number(zone), band, mode);
}

QDate WorkedBefore::lastQsoDate(const QString& call) const
{
    return m_lastQso.value(Callsigns::baseCall(call.trimmed().toUpper()));
}

} // namespace AetherSDR
