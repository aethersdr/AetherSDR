#pragma once

#include "LocalDisplayClient.h"

#include <QDeadlineTimer>
#include <functional>

namespace AetherSDR {
class RadioModel;
namespace control {
class ControlResourceStore;

// Call while holding the local endpoint lock, before serving any clients.
// Tests can advance the admission clock independently of timer delivery.
LocalDisplayFactory makeLocalDisplays(RadioModel& radio, ControlResourceStore& store,
                                      const QString& endpoint,
                                      std::function<QDeadlineTimer()> now = {});
}
}
