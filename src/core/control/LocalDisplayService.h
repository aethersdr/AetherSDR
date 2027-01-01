#pragma once

#include "LocalDisplayClient.h"

namespace AetherSDR {
class RadioModel;
namespace control {
class ControlResourceStore;

// Call while holding the local endpoint lock, before serving any clients.
LocalDisplayFactory makeLocalDisplays(RadioModel& radio, ControlResourceStore& store,
                                      const QString& endpoint);
}
}
