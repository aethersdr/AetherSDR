#include "models/HeadlessDisplayMetrics.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

void HeadlessDisplayMetrics::observe(qint64 ns, const QVector<float>& samples)
{
    if (last) {
        const qint64 delta = ns - last;
        gap = std::max(gap, delta);
        if (!period || delta <= 3 * period) {
            period = period ? (7 * period + delta) / 8 : delta;
            intervals = std::min(3, intervals + 1);
        }
    }
    ++count;
    last = ns;
    float minimum = samples.first();
    float maximum = minimum;
    for (float sample : samples) {
        if (!std::isfinite(sample)) { ++invalid; return; }
        minimum = std::min(minimum, sample);
        maximum = std::max(maximum, sample);
    }
    if (maximum > minimum) { ++changes; }
    low = std::min(low, minimum);
    high = std::max(high, maximum);
}

QString HeadlessDisplayMetrics::state(qint64 now) const
{
    if (!last) { return QStringLiteral("waiting"); }
    if (intervals < 3) { return QStringLiteral("measuring"); }
    return now - last > std::max<qint64>(1'000'000'000, 3 * period)
        ? QStringLiteral("stale") : QStringLiteral("active");
}

QJsonObject HeadlessDisplayMetrics::interval(qint64 now, const ReceiveStreamStats::Counters& traffic)
{
    QJsonObject data{{"state", state(now)}, {"count", count}, {"nonflat", changes}, {"invalid", invalid},
                     {"gapMs", gap / 1e6}, {"periodMs", period / 1e6},
                     {"bytes", traffic.bytes}, {"packets", traffic.packets}, {"errors", traffic.errors},
                     {"late", traffic.late}, {"reordered", traffic.reordered}};
    if (high >= low) {
        data.insert("min", low);
        data.insert("max", high);
    }
    gap = count = invalid = changes = 0;
    low = std::numeric_limits<float>::max();
    high = std::numeric_limits<float>::lowest();
    return data;
}

} // namespace AetherSDR
