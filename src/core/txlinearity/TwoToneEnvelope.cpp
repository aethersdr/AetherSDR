#include "TwoToneEnvelope.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace AetherSDR::txlin {
namespace {

using Complex = std::complex<double>;
constexpr double kTwoPi = 2.0 * std::numbers::pi;

// Hann-weighted correlation with a tone over one part of the frame.
Complex correlate(std::span<const std::complex<float>> frame, std::size_t from, std::size_t count,
                  double cyclesPerSample)
{
    Complex sum{};
    double weights = 0.0;
    const Complex step = std::polar(1.0, -kTwoPi * cyclesPerSample);
    Complex rotor = std::polar(1.0, -kTwoPi * cyclesPerSample * double(from));
    for (std::size_t i = 0; i < count; ++i) {
        const double w = 0.5 - 0.5 * std::cos(kTwoPi * (double(i) + 0.5) / double(count));
        sum += Complex(frame[from + i]) * rotor * w;
        weights += w;
        rotor *= step;
    }
    return sum / weights;
}

// The phase advance between two halves gives the frequency error directly.
double refine(std::span<const std::complex<float>> frame, double cyclesPerSample)
{
    const std::size_t half = frame.size() / 2;
    for (int pass = 0; pass < 3; ++pass) {
        const Complex a = correlate(frame, 0, half, cyclesPerSample);
        const Complex b = correlate(frame, half, half, cyclesPerSample);
        cyclesPerSample += std::arg(b * std::conj(a)) / (kTwoPi * double(half));
    }
    return cyclesPerSample;
}

}  // namespace

EnvelopeResult measureEnvelope(std::span<const std::complex<float>> frame, double sampleRateHz,
                               double tone1Hz, double tone2Hz)
{
    EnvelopeResult out;
    if (frame.size() < 4096 || sampleRateHz <= 0.0
        || std::abs(tone2Hz - tone1Hz) * double(frame.size()) / sampleRateHz < 32.0) {
        out.invalidReason = "The capture is too short for these tones";
        return out;
    }
    const double f1 = refine(frame, tone1Hz / sampleRateHz);
    const double f2 = refine(frame, tone2Hz / sampleRateHz);
    const Complex a1 = correlate(frame, 0, frame.size(), f1);
    const Complex a2 = correlate(frame, 0, frame.size(), f2);
    if (std::abs(a1) <= 0.0 || std::abs(a2) <= 0.0) {
        out.invalidReason = "No tones in the capture";
        return out;
    }
    if (std::abs(20.0 * std::log10(std::abs(a1) / std::abs(a2))) > 1.0) {
        out.invalidReason = "The tones differ by more than 1 dB, so the drive level is unknown";
        return out;
    }

    // 25 levels of the envelope, the lowest eighth left out: near the null the
    // quotient is all noise.
    constexpr int kBins = 25;
    constexpr double kLowest = 0.125;
    std::array<Complex, kBins> cross{};
    std::array<double, kBins> weight{};
    std::array<double, kBins> level{};
    std::array<int, kBins> count{};
    const Complex u1 = a1 / std::abs(a1);
    const Complex u2 = a2 / std::abs(a2);
    const Complex s1 = std::polar(1.0, kTwoPi * f1);
    const Complex s2 = std::polar(1.0, kTwoPi * f2);
    Complex r1 = u1;
    Complex r2 = u2;
    for (const std::complex<float>& sample : frame) {
        const Complex ideal = 0.5 * (r1 + r2);   // peak 1
        r1 *= s1;
        r2 *= s2;
        const double drive = std::abs(ideal);
        const int bin = int((drive - kLowest) / (1.0 - kLowest) * kBins);
        if (drive < kLowest || bin < 0) {
            continue;
        }
        const std::size_t b = std::size_t(std::min(bin, kBins - 1));
        cross[b] += Complex(sample) * std::conj(ideal);
        weight[b] += drive * drive;
        level[b] += drive;
        ++count[b];
    }

    // Low drive is the reference: the average of the lowest three filled bins.
    Complex reference{};
    double referenceWeight = 0.0;
    int used = 0;
    for (std::size_t b = 0; b < kBins && used < 3; ++b) {
        if (count[b] >= 16) {
            reference += cross[b];
            referenceWeight += weight[b];
            ++used;
        }
    }
    if (used < 3 || std::abs(reference) <= 0.0) {
        out.invalidReason = "Not enough samples across the drive range";
        return out;
    }
    reference /= referenceWeight;
    for (std::size_t b = 0; b < kBins; ++b) {
        if (count[b] < 16) {
            continue;
        }
        const Complex gain = cross[b] / weight[b] / reference;
        out.points.push_back({20.0 * std::log10(level[b] / double(count[b])),
                              20.0 * std::log10(std::abs(gain)),
                              std::arg(gain) * 180.0 / std::numbers::pi, count[b]});
    }
    out.valid = true;
    out.compressionDb = out.points.back().gainDb;
    out.phaseShiftDeg = out.points.back().phaseDeg;
    return out;
}

}  // namespace AetherSDR::txlin
