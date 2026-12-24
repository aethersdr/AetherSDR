#include "SpotModel.h"
#include <QDateTime>
#include <QTimeZone>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

namespace AetherSDR {

QHash<int, int> SpotModel::duplicateSpots() const
{
    constexpr double kSameFrequencyHz = 1000.0;

    struct Candidate {
        const SpotData* spot;
        bool pinned;
        qint64 seenMs;
    };
    QVector<Candidate> candidates;
    candidates.reserve(m_spots.size());
    for (const SpotData& spot : m_spots) {
        if (spot.callsign.isEmpty() || spot.source == QLatin1String("Memory")) {
            continue;
        }
        const bool pinned = spot.source == QLatin1String("Manual")
            || spot.source.startsWith(QLatin1String("N1MM"));
        const qint64 stampedMs = spot.timestamp.isValid() ? spot.timestamp.toMSecsSinceEpoch() : 0;
        candidates.append({&spot, pinned, stampedMs > 0 ? stampedMs : spot.addedMs});
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) {
        return std::tie(a.pinned, a.seenMs, a.spot->addedMs)
            > std::tie(b.pinned, b.seenMs, b.spot->addedMs);
    });

    QHash<int, int> duplicates;
    QHash<QString, QVector<const SpotData*>> shownByCall;
    for (const Candidate& candidate : std::as_const(candidates)) {
        QVector<const SpotData*>& shown = shownByCall[candidate.spot->callsign.toUpper()];
        const auto match = std::find_if(shown.cbegin(), shown.cend(),
                                        [&candidate](const SpotData* other) {
            return std::round(std::abs(other->rxFreqMhz - candidate.spot->rxFreqMhz) * 1.0e6)
                < kSameFrequencyHz;
        });
        if (candidate.pinned || match == shown.cend()) {
            shown.append(candidate.spot);
        } else {
            duplicates.insert(candidate.spot->index, (*match)->index);
        }
    }
    return duplicates;
}

void SpotModel::applySpotStatus(int index, const QMap<QString, QString>& kvs)
{
    bool isNew = !m_spots.contains(index);
    auto& spot = m_spots[index];
    spot.index = index;
    if (isNew)
        spot.addedMs = QDateTime::currentMSecsSinceEpoch();

    for (auto it = kvs.constBegin(); it != kvs.constEnd(); ++it) {
        const QString& key = it.key();
        const QString& val = it.value();

        if (key == "callsign")
            spot.callsign = QString(val).replace(QChar(0x7f), ' ');
        else if (key == "rx_freq")
            spot.rxFreqMhz = val.toDouble();
        else if (key == "tx_freq")
            spot.txFreqMhz = val.toDouble();
        else if (key == "mode")
            spot.mode = val;
        else if (key == "color")
            spot.color = val;
        else if (key == "background_color")
            spot.backgroundColor = val;
        else if (key == "source")
            spot.source = val;
        else if (key == "spotter_callsign")
            spot.spotterCallsign = val;
        else if (key == "comment")
            spot.comment = QString(val).replace(QChar(0x7f), ' ');
        else if (key == "timestamp") {
            bool ok;
            qint64 ts = val.toLongLong(&ok);
            if (ok)
                spot.timestamp = QDateTime::fromSecsSinceEpoch(ts, QTimeZone::utc());
        }
        else if (key == "lifetime_seconds")
            spot.lifetimeSeconds = val.toInt();
        else if (key == "priority")
            spot.priority = val.toInt();
    }

    if (isNew)
        emit spotAdded(spot);
    else
        emit spotUpdated(spot);
}

void SpotModel::removeSpot(int index)
{
    if (m_spots.remove(index))
        emit spotRemoved(index);
}

void SpotModel::removeExpiredTciSpots(qint64 nowMs)
{
    QVector<int> expired;
    for (const SpotData& spot : std::as_const(m_spots)) {
        if (spot.source == QLatin1String("TCI") && spot.lifetimeSeconds > 0
            && spot.addedMs + qint64(spot.lifetimeSeconds) * 1000 <= nowMs) {
            expired.append(spot.index);
        }
    }
    for (int index : std::as_const(expired)) {
        removeSpot(index);
    }
}

void SpotModel::clear()
{
    m_spots.clear();
    emit spotsCleared();
}

void SpotModel::refresh()
{
    emit spotsRefreshed();
}

} // namespace AetherSDR
