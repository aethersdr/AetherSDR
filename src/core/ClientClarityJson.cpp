#include "core/ClientClarityJson.h"

#include "core/ClientClarity.h"

#include <QJsonValue>

#include <cmath>

namespace AetherSDR {

QJsonObject clientClarityToJson(const ClientClarity& clarity)
{
    // Whole percent, as the control sets it, so a float does not store 0.75
    // as 0.7499999.
    return QJsonObject{{"enabled", clarity.isEnabled()},
                       {"amount", std::round(static_cast<double>(clarity.amount()) * 100.0) / 100.0}};
}

void applyClientClarityJson(ClientClarity& clarity, const QJsonObject& json)
{
    if (json.value("amount").isDouble()) {
        clarity.setAmount(static_cast<float>(json.value("amount").toDouble()));
    }
    if (json.value("enabled").isBool()) {
        clarity.setEnabled(json.value("enabled").toBool());
    }
}

}  // namespace AetherSDR
