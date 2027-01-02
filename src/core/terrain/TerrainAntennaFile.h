#pragma once

#include "core/terrain/TerrainWireSolver.h"

#include <QByteArray>
#include <QString>

namespace AetherSDR {

enum class AntennaFileError {
    None,
    // A line that cannot be read, or a variable that has no value.
    BadLine,
    // A card that is not about wires, or that the solver does not have: see `card`.
    Unsupported,
    NoWires,
    NoSource,
    // Fed by something other than voltage, at more than one place.
    SourceKind,
    TooLarge,
};

struct AntennaFileResult {
    NecModel model;
    bool overGround{false};  // its heights are above the ground, not in free space
    AntennaFileError error{AntennaFileError::None};
    int line{0};  // at fault, counted from 1, or 0 if it is the file as a whole
    QString card;
};

inline constexpr qsizetype kAntennaFileMaxBytes = 1024 * 1024;

// Reads a NEC-2 antenna model, as EZNEC, 4nec2 and others write it, with 4nec2's
// variables (SY cards). The frequency, the ground and the results the file asks
// for are left out: the window has its own. Of several runs it takes the first.
AntennaFileResult parseAntennaFile(const QByteArray& data);

} // namespace AetherSDR
