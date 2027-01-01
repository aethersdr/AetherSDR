#pragma once

#include "core/ReceiveData.h"
#include <QJsonObject>
#include <QString>
#include <limits>

namespace AetherSDR {

// Fixed storage per feed. Only the optional diagnostic path inspects samples.
struct HeadlessDisplayMetrics {
    qint64 last{}, gap{}, period{};
    int count{}, changes{}, invalid{}, intervals{};
    float low = std::numeric_limits<float>::max();
    float high = std::numeric_limits<float>::lowest();

    void observe(qint64 ns, const QVector<float>& samples);
    QString state(qint64 now) const;
    QJsonObject interval(qint64 now, const ReceiveStreamStats::Counters& traffic);
};

} // namespace AetherSDR
