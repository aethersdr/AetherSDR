#pragma once

#include "TxLinearityTypes.h"

#include <complex>
#include <span>

// Gain and phase against drive level, recovered from a two-tone capture.
//
// The radio does not hand its own transmit signal back, but two equal tones
// have a known shape: the ideal input is rebuilt from the measured frequencies
// and phases, and the captured output is divided by it. That is valid for this
// stimulus only. Speech has no such reference.
namespace AetherSDR::txlin {

[[nodiscard]] EnvelopeResult measureEnvelope(std::span<const std::complex<float>> frame,
                                             double sampleRateHz, double tone1Hz, double tone2Hz);

}  // namespace AetherSDR::txlin
