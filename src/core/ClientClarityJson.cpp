#include "core/ClientClarityJson.h"

#include "core/ClientClarity.h"

#include <QJsonValue>

#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {

constexpr std::pair<ClientClarity::Mode, const char*> kModes[]{
    {ClientClarity::Mode::Contest, "contest"},
    {ClientClarity::Mode::Dx, "dx"},
    {ClientClarity::Mode::RagChew, "ragchew"}};

}  // namespace

QJsonObject clientClarityToJson(const ClientClarity& clarity)
{
    QJsonObject amounts;
    const char* mode = kModes[0].second;
    for (const auto& [value, name] : kModes) {
        // Whole percent, as the control sets it, so a float does not store 0.75
        // as 0.7499999.
        amounts.insert(QLatin1String(name),
                       std::round(static_cast<double>(clarity.amount(value)) * 100.0) / 100.0);
        if (value == clarity.mode()) {
            mode = name;
        }
    }
    return QJsonObject{{"enabled", clarity.isEnabled()}, {"mode", mode}, {"amounts", amounts}};
}

void applyClientClarityJson(ClientClarity& clarity, const QJsonObject& json)
{
    // An object from before the modes means what the stage did then: Contest,
    // with the one amount there was.
    if (json.value("amount").isDouble()) {
        clarity.setAmount(ClientClarity::Mode::Contest,
                          static_cast<float>(json.value("amount").toDouble()));
        clarity.setMode(ClientClarity::Mode::Contest);
    }
    const QJsonObject amounts = json.value("amounts").toObject();
    for (const auto& [value, name] : kModes) {
        const QJsonValue amount = amounts.value(QLatin1String(name));
        if (amount.isDouble()) {
            clarity.setAmount(value, static_cast<float>(amount.toDouble()));
        }
        if (json.value("mode").toString() == QLatin1String(name)) {
            clarity.setMode(value);
        }
    }
    if (json.value("enabled").isBool()) {
        clarity.setEnabled(json.value("enabled").toBool());
    }
}

}  // namespace AetherSDR
