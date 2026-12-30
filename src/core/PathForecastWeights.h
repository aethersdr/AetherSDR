#pragma once

#include "PathForecastModel.h"

#include <QString>

#include <memory>

namespace AetherSDR {

// The trained forecast on disk. Only the one file this version was checked
// with is accepted, by its SHA-256.
struct PathForecastWeights {
    enum class Status { Loaded, Missing, Rejected };

    Status status{Status::Missing};
    std::shared_ptr<const PathForecastModel> model;  // set when loaded

    // Reads and hashes about 1 MB: call it from a worker.
    static PathForecastWeights load(const QString& path);
};

} // namespace AetherSDR
