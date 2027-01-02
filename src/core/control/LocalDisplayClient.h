#pragma once

#include "ControlProtocolCodec.h"

#include <functional>
#include <memory>
#include <optional>

namespace AetherSDR::control {
class ControlSession;

// One session owns its display bindings. Destroying this object must retire
// every publication synchronously without invoking the session or TX callbacks.
class LocalDisplayClient {
public:
    virtual ~LocalDisplayClient() = default;
    virtual std::optional<ProtocolError> handle(const ProtocolRequest& request, QJsonObject& result) = 0;
};

using LocalDisplayFactory = std::function<std::unique_ptr<LocalDisplayClient>(ControlSession&)>;
} // namespace AetherSDR::control
