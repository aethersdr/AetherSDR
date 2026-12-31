#include "core/ClientMultibandJson.h"

#include "core/ClientMultiband.h"

#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>

namespace AetherSDR {

namespace {

float number(const QJsonValue& v, float fallback)
{
    return v.isDouble() ? static_cast<float>(v.toDouble()) : fallback;
}

}  // namespace

QJsonObject clientMultibandToJson(const ClientMultiband& multiband)
{
    QJsonArray crossovers;
    for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
        crossovers.append(static_cast<double>(multiband.crossoverHz(i)));
    }
    QJsonArray bands;
    for (int i = 0; i < ClientMultiband::kBands; ++i) {
        const ClientMultiband::Band b = multiband.band(i);
        bands.append(QJsonObject{{"thresholdDb", static_cast<double>(b.thresholdDb)},
                                 {"ratio", static_cast<double>(b.ratio)},
                                 {"attackMs", static_cast<double>(b.attackMs)},
                                 {"releaseMs", static_cast<double>(b.releaseMs)},
                                 {"makeupDb", static_cast<double>(b.makeupDb)},
                                 {"bypass", b.bypass}});
    }
    return QJsonObject{{"enabled", multiband.isEnabled()},
                       {"amount", static_cast<double>(multiband.amountPercent()) / 100.0},
                       {"outputDb", static_cast<double>(multiband.outputDb())},
                       {"crossoversHz", crossovers},
                       {"bands", bands}};
}

void applyClientMultibandJson(ClientMultiband& multiband, const QJsonObject& json)
{
    multiband.clearSolo();
    multiband.setAmountPercent(
        number(json.value("amount"), multiband.amountPercent() / 100.0f) * 100.0f);
    multiband.setOutputDb(number(json.value("outputDb"), multiband.outputDb()));
    if (const QJsonArray saved = json.value("crossoversHz").toArray(); !saved.isEmpty()) {
        std::array<float, ClientMultiband::kCrossovers> hz{};
        for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
            hz[static_cast<std::size_t>(i)] = number(saved.at(i), multiband.crossoverHz(i));
        }
        multiband.setCrossoversHz(hz);
    }
    const QJsonArray bands = json.value("bands").toArray();
    const int count = std::min<int>(ClientMultiband::kBands, static_cast<int>(bands.size()));
    for (int i = 0; i < count; ++i) {
        const QJsonObject o = bands.at(i).toObject();
        ClientMultiband::Band b = multiband.band(i);
        b.thresholdDb = number(o.value("thresholdDb"), b.thresholdDb);
        b.ratio = number(o.value("ratio"), b.ratio);
        b.attackMs = number(o.value("attackMs"), b.attackMs);
        b.releaseMs = number(o.value("releaseMs"), b.releaseMs);
        b.makeupDb = number(o.value("makeupDb"), b.makeupDb);
        b.bypass = o.value("bypass").toBool(b.bypass);
        multiband.setBand(i, b);
    }
    if (json.value("enabled").isBool()) {
        multiband.setEnabled(json.value("enabled").toBool());
    }
}

}  // namespace AetherSDR
