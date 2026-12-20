#include "core/NetSchedulePlanner.h"

#include "core/NetRecurrence.h"
#include "models/NetEntry.h"

namespace AetherSDR {

PendingReminder nextReminderAcross(const QList<NetEntry>& entries, const QDateTime& afterUtc)
{
    PendingReminder best;
    const QDateTime afterUtcNorm = afterUtc.toUTC();

    for (int i = 0; i < entries.size(); ++i) {
        const NetEntry& entry = entries.at(i);
        if (!entry.enabled)
            continue;

        const int lead = entry.reminderLeadMinutes > 0 ? entry.reminderLeadMinutes : 0;
        const qint64 leadSecs = static_cast<qint64>(lead) * 60;

        // A reminder is future only if its start is strictly after now plus
        // the lead. Shift the UTC cutoff once, even for year-long leads.
        const QDateTime occurrence = NetRecurrence::nextOccurrence(entry, afterUtcNorm.addSecs(leadSecs));
        if (!occurrence.isValid()) {
            continue;
        }
        const QDateTime reminderUtc = occurrence.toUTC().addSecs(-leadSecs);
        if (reminderUtc > afterUtcNorm && (!best.isValid() || reminderUtc < best.reminderUtc)) {
            best.entryIndex = i;
            best.occurrenceUtc = occurrence.toUTC();
            best.reminderUtc = reminderUtc;
        }
    }

    return best;
}

} // namespace AetherSDR
