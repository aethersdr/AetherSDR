#pragma once

#include <cstdint>

namespace AetherSDR {

class RadioSettingsScope;

class Hl2FreqCal {
public:
    static constexpr double kNominalClockHz = 76'800'000.0;

    static constexpr int kMinPpb = -50'000;
    static constexpr int kMaxPpb =  50'000;

    static double scaleForPpb(int ppb) noexcept;

    static int ppbFromZeroBeat(double referenceHz, double dialledHz) noexcept;

    static int clampPpb(int ppb) noexcept;

    static double effectiveClockHz(int ppb) noexcept;

    static double errorHzAt(double rfHz, int ppb) noexcept;

    static std::uint32_t ncoCommandHz(double trueHz, double scale) noexcept;

    static double dspShiftHz(double sliceTrueHz, std::uint32_t ncoCommand,
                             double scale) noexcept;

    static constexpr const char* kFeature = "Calibration";
    static constexpr const char* kFieldPpb = "freqErrorPpb";
    static constexpr int kSchemaVersion = 1;

    static int loadPpb(const RadioSettingsScope& scope);
    static void savePpb(const RadioSettingsScope& scope, int ppb);
};

}
