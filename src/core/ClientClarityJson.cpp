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
    // Whole percent, as the control sets it, so a float does not store 0.75
    // as 0.7499999.
    const char* mode = kModes[0].second;
    for (const auto& [value, name] : kModes) {
        if (value == clarity.mode()) {
            mode = name;
        }
    }
    return QJsonObject{{"enabled", clarity.isEnabled()},
                       {"mode", mode},
                       {"amount", std::round(static_cast<double>(clarity.amount()) * 100.0) / 100.0}};
}

void applyClientClarityJson(ClientClarity& clarity, const QJsonObject& json)
{
    if (json.value("amount").isDouble()) {
        clarity.setAmount(static_cast<float>(json.value("amount").toDouble()));
    }
    // An object from before the modes means what the stage did then.
    ClientClarity::Mode mode = ClientClarity::Mode::Contest;
    for (const auto& [value, name] : kModes) {
        if (json.value("mode").toString() == QLatin1String(name)) {
            mode = value;
        }
    }
    clarity.setMode(mode);
    if (json.value("enabled").isBool()) {
        clarity.setEnabled(json.value("enabled").toBool());
    }
}

}  // namespace AetherSDR
