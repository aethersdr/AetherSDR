#pragma once

// ClientClarity's settings as one object, for its AppSettings key
// (ClientClarityTx) and an AetherTX profile's "clarity":
//   {"enabled": bool, "amount": 0..1}
// Applying takes only fields of the right type; the stage clamps the range.

#include <QJsonObject>

namespace AetherSDR {

class ClientClarity;

[[nodiscard]] QJsonObject clientClarityToJson(const ClientClarity& clarity);
void applyClientClarityJson(ClientClarity& clarity, const QJsonObject& json);

}  // namespace AetherSDR
