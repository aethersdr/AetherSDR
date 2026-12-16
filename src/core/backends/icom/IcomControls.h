#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "core/backends/icom/IcomModels.h"

namespace AetherSDR::icom {

enum class Encoding : std::uint8_t {
    None,
    Level255,
    OnOff,
    Enum,
    BcdByte,
    BcdFreq,
    ModeFilter,
    Bcd4,
    Bcd6,
    Dtcs,
    Ascii,
    GpsPosition,
};

enum class Plane : std::uint8_t {
    Slice,
    Transmit,
    Pan,
    Radio,
    Meter,
    None,
};

enum class Wiring : std::uint8_t {
    Both,
    SendOnly,
    DecodeOnly,
    Declared,
};

struct ControlSpec {
    std::string_view id;
    std::uint8_t cmd = 0;
    std::uint8_t sub = 0;
    bool hasSub = false;
    std::string_view label;

    Plane plane = Plane::None;
    Encoding encoding = Encoding::None;
    Wiring wiring = Wiring::Declared;

    int rawLow = 0;
    int rawHigh = 0;

    std::string_view neutralUnit;
    std::int64_t neutralLow = 0;
    std::int64_t neutralHigh = 0;

    std::string_view seamVerb;

    std::string_view uiTarget;

    bool readAtConnect = false;

    std::string_view note;

    IcomFeature requiredFeature = IcomFeature::Core;
};

struct NeutralRange {
    std::int64_t low = 0;
    std::int64_t high = 0;
};

[[nodiscard]] std::span<const ControlSpec> controlSpecs(const IcomModelProfile& profile = {});
// The "freq" row publishes the span of the model's published receive ranges
// (every region's, for the IC-7110). Every other row, and an unidentified
// radio, publishes the row's declared range.
[[nodiscard]] NeutralRange publishedNeutralRange(const IcomModel& model, const ControlSpec& spec);
[[nodiscard]] bool controlSupported(const IcomModel& model,
                                    const IcomModelProfile& profile,
                                    const ControlSpec& spec) noexcept;
[[nodiscard]] int speechProcessorRawLevel(int maximum, int level) noexcept;
[[nodiscard]] int speechProcessorLevelFromRaw(int maximum, int raw) noexcept;

inline constexpr int kNoiseReductionMaxStep = 15;
[[nodiscard]] int noiseReductionStepFromRaw(int raw) noexcept;
[[nodiscard]] int noiseReductionRawFromStep(int step) noexcept;
[[nodiscard]] int noiseReductionPercentFromRaw(int raw) noexcept;
[[nodiscard]] int noiseReductionRawFromPercent(int percent) noexcept;

[[nodiscard]] std::string_view encodingName(Encoding e);
[[nodiscard]] std::string_view planeName(Plane p);
[[nodiscard]] std::string_view wiringName(Wiring w);

}
