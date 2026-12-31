#pragma once

// The Multiband stage's configuration as one JSON object (Principle V), shared
// by its settings key and by TX profiles and presets:
//   {"enabled": bool, "amount": 0..1, "outputDb": num,
//    "crossoversHz": [num, num, num],
//    "bands": [{"thresholdDb": num, "ratio": num, "attackMs": num,
//               "releaseMs": num, "makeupDb": num, "bypass": bool}, ...]}
// Solo is not part of it.

#include <QJsonObject>

namespace AetherSDR {

class ClientMultiband;

[[nodiscard]] QJsonObject clientMultibandToJson(const ClientMultiband& multiband);

// Missing or mistyped keys keep the stage's current value; values are clamped
// by the stage's own setters. Clears every solo.
void applyClientMultibandJson(ClientMultiband& multiband, const QJsonObject& json);

}  // namespace AetherSDR
