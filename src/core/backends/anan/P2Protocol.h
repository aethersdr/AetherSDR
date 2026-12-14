#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace AetherSDR::anan {

inline constexpr std::uint16_t kRadioPort = 1024;

inline constexpr std::uint16_t kDdcSpecificPort = 1025;
inline constexpr std::uint16_t kHighPriorityPort = 1027;

inline constexpr std::uint16_t kSpeakerAudioPort = 1028;

inline constexpr std::uint16_t kDdc0DefaultPort = 1035;

[[nodiscard]] std::optional<int> ddcIndexForSenderPort(
    std::uint16_t senderPort, int numDdc,
    std::uint16_t basePort = kDdc0DefaultPort) noexcept;

inline constexpr std::array<int, 6> kDdc0RatesKsps{48, 96, 192, 384, 768, 1536};

inline constexpr std::uint32_t kDspClockHz = 122'880'000;

inline constexpr int kFullScale24Bit = (1 << 23) - 1;

constexpr std::uint32_t phaseWord(double freqHz, std::uint32_t dspClockHz = kDspClockHz) noexcept
{
    constexpr double kTwoTo32 = 4294967296.0;
    const double delta = kTwoTo32 * freqHz / static_cast<double>(dspClockHz);
    return static_cast<std::uint32_t>(delta + 0.5);
}

std::array<std::uint8_t, 60> buildDiscovery() noexcept;

struct DiscoveryReply {
    bool streaming = false;
    std::array<std::uint8_t, 6> mac{};
    std::uint8_t boardId = 0;
    std::uint8_t protoVersionRaw = 0;
    std::uint8_t firmwareVer = 0;
    std::uint8_t numDdc = 0;
    bool freqIsPhaseWord = false;
    std::uint8_t endianByteRaw = 0;
    std::uint8_t p2appBuild = 0;

    [[nodiscard]] constexpr bool isSaturn() const noexcept { return boardId == 10; }
};

[[nodiscard]] constexpr bool discoveryDeclaresBigEndian3Byte(std::uint8_t byte22) noexcept
{
    return byte22 == 0 || (byte22 & 0x01) != 0;
}

std::optional<DiscoveryReply> parseDiscoveryReply(std::span<const std::uint8_t> data) noexcept;

std::array<std::uint8_t, 60> buildGeneral() noexcept;

std::array<std::uint8_t, 1444> buildDdcSpecific(int ddc0RateKsps = 48, int numAdcs = 2,
                                                bool ditherEnabled = true,
                                                bool randomEnabled = true,
                                                int ddc0AdcIndex = 0) noexcept;

inline constexpr int kMaxDdcs = 4;

struct DdcConfig {
    int ddc = 0;
    int rateKsps = 48;
    int adcIndex = 0;
};

std::array<std::uint8_t, 1444> buildDdcSpecific(std::span<const DdcConfig> ddcs,
                                                int numAdcs = 2,
                                                bool ditherEnabled = true,
                                                bool randomEnabled = true) noexcept;

struct ActiveDdcSet {
    std::vector<DdcConfig> ddcs;
    std::uint8_t mask = 0;
};
[[nodiscard]] ActiveDdcSet resolveActiveDdcs(std::span<const DdcConfig> requested);

[[nodiscard]] ActiveDdcSet resolveLiveDdcs(std::span<const DdcConfig> requested,
                                           std::span<const DdcConfig> running);

[[nodiscard]] bool highPriorityWithDdcChange(std::uint8_t wasMask, std::uint8_t isMask,
                                             const std::array<double, kMaxDdcs>& ddcFreqHz) noexcept;

enum class AlexRxFilter {
    Bypass,
    Bpf1_5MHz,
    Bpf6_5MHz,
    Bpf9_5MHz,
    Bpf13MHz,
    Bpf20MHz,
    Preamp6m,
};

[[nodiscard]] std::uint16_t alexRxFilterBits(AlexRxFilter filter) noexcept;

[[nodiscard]] AlexRxFilter alexRxFilterFor(double tunedHz) noexcept;

[[nodiscard]] std::array<double, 2> bandFilterFrequenciesHz(
    std::span<const DdcConfig> ddcs, const std::array<double, kMaxDdcs>& ddcFreqHz) noexcept;

struct HighPriorityOptions {
    std::optional<AlexRxFilter> adc0Filter;
    std::optional<AlexRxFilter> adc1Filter;
    bool muteSpeakerAmp = false;
};

std::array<std::uint8_t, 1444> buildHighPriority(bool run, std::uint32_t ddc0FreqWord,
                                                  bool bypassAdc0Filters = true,
                                                  bool bypassAdc1Filters = true,
                                                  int adc0AttenuationDb = 0,
                                                  int adc1AttenuationDb = 0,
                                                  const HighPriorityOptions& opts = {}) noexcept;

std::array<std::uint8_t, 1444> buildHighPriority(bool run,
                                                  std::span<const std::uint32_t> ddcFreqWords,
                                                  bool bypassAdc0Filters = true,
                                                  bool bypassAdc1Filters = true,
                                                  int adc0AttenuationDb = 0,
                                                  int adc1AttenuationDb = 0,
                                                  const HighPriorityOptions& opts = {}) noexcept;

inline constexpr int kMaxStepAttenuationDb = 31;

inline constexpr int kSpeakerSampleRateHz = 48000;
inline constexpr int kSpeakerFramesPerPacket = 64;
inline constexpr int kSpeakerChannels = 2;
inline constexpr std::size_t kSpeakerSampleBytes = 256;
inline constexpr std::size_t kSpeakerPacketBytes = 260;
inline constexpr int kSpeakerPacketIntervalUs = 1333;

std::array<std::uint8_t, kSpeakerPacketBytes> buildSpeakerAudio(
    std::uint32_t sequence, std::span<const std::int16_t> interleavedLr) noexcept;

inline constexpr std::size_t kHighPriorityStatusBytes = 60;

inline constexpr double kSupplyRailVoltsPerCount = (23.0 / 1.1) * (5.0 / 4095.0);

struct HighPriorityStatus {
    std::uint32_t seq = 0;
    bool speakerUnderflow = false;
    std::uint16_t speakerFifoLevel = 0;
    std::uint16_t supplyRailCounts = 0;
};

[[nodiscard]] std::optional<HighPriorityStatus> parseHighPriorityStatus(
    std::span<const std::uint8_t> data) noexcept;

inline constexpr int kDdcHeaderLen = 16;
inline constexpr int kDdcSampleBytes = 6;

struct DdcFrame {
    std::uint32_t seq = 0;
    int samples = 0;
    std::span<const std::uint8_t> iqRaw;
};

std::optional<DdcFrame> parseDdcFrame(std::span<const std::uint8_t> data) noexcept;

std::complex<float> decodeIqSample(const std::uint8_t* be6) noexcept;

void decodeIq(const DdcFrame& frame, std::vector<std::complex<float>>& out);

}
