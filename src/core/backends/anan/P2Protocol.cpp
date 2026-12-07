#include "core/backends/anan/P2Protocol.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace AetherSDR::anan {

namespace {

std::uint16_t readU16be(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t readU32be(const std::uint8_t* p) noexcept
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16)
         | (static_cast<std::uint32_t>(p[2]) << 8)  |  static_cast<std::uint32_t>(p[3]);
}

void writeU16be(std::uint8_t* p, std::uint16_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<std::uint8_t>(v & 0xFF);
}

void writeU32be(std::uint8_t* p, std::uint32_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<std::uint8_t>(v & 0xFF);
}

int signExtend24(std::int32_t raw) noexcept
{
    if (raw & 0x800000)
        raw -= (1 << 24);
    return raw;
}

}

std::array<std::uint8_t, 60> buildDiscovery() noexcept
{
    std::array<std::uint8_t, 60> pkt{};
    pkt[4] = 0x02;
    return pkt;
}

std::optional<DiscoveryReply> parseDiscoveryReply(std::span<const std::uint8_t> data) noexcept
{
    if (data.size() < 24)
        return std::nullopt;
    if (data[0] != 0 || data[1] != 0 || data[2] != 0 || data[3] != 0)
        return std::nullopt;
    if (data[4] != 0x02 && data[4] != 0x03)
        return std::nullopt;

    DiscoveryReply r;
    r.streaming = data[4] == 0x03;
    for (std::size_t i = 0; i < r.mac.size(); ++i)
        r.mac[i] = data[5 + i];
    r.boardId = data[11];
    r.protoVersionRaw = data[12];
    r.firmwareVer = data[13];
    r.numDdc = data[20];
    r.freqIsPhaseWord = data[21] != 0;
    r.endianByteRaw = data[22];
    r.p2appBuild = data[23];
    return r;
}

std::array<std::uint8_t, 60> buildGeneral() noexcept
{
    std::array<std::uint8_t, 60> pkt{};
    pkt[4] = 0x00;
    pkt[37] = 0x08;
    pkt[38] = 0x01;
    pkt[39] = 0x00;
    return pkt;
}

std::array<std::uint8_t, 1444> buildDdcSpecific(std::span<const DdcConfig> ddcs, int numAdcs,
                                                bool ditherEnabled, bool randomEnabled) noexcept
{
    std::array<std::uint8_t, 1444> pkt{};
    pkt[4] = static_cast<std::uint8_t>(numAdcs);
    pkt[5] = ditherEnabled ? 0x03 : 0x00;
    pkt[6] = randomEnabled ? 0x03 : 0x00;

    std::uint8_t enableBits = 0;
    for (const DdcConfig& ddc : ddcs) {
        if (ddc.ddc < 0 || ddc.ddc >= kMaxDdcs)
            continue;
        const auto bit = static_cast<std::uint8_t>(1u << ddc.ddc);
        if ((enableBits & bit) != 0)
            continue;
        enableBits |= bit;
        const std::size_t row = 17 + 6 * static_cast<std::size_t>(ddc.ddc);
        pkt[row] = static_cast<std::uint8_t>(ddc.adcIndex);
        writeU16be(&pkt[row + 1], static_cast<std::uint16_t>(ddc.rateKsps));
        pkt[row + 5] = 24;
    }
    pkt[7] = enableBits;
    return pkt;
}

std::array<std::uint8_t, 1444> buildDdcSpecific(int ddc0RateKsps, int numAdcs,
                                                bool ditherEnabled, bool randomEnabled,
                                                int ddc0AdcIndex) noexcept
{
    const DdcConfig one{.ddc = 0, .rateKsps = ddc0RateKsps, .adcIndex = ddc0AdcIndex};
    return buildDdcSpecific(std::span<const DdcConfig>(&one, 1),
                            numAdcs, ditherEnabled, randomEnabled);
}

ActiveDdcSet resolveActiveDdcs(std::span<const DdcConfig> requested)
{
    ActiveDdcSet set;
    for (const DdcConfig& ddc : requested) {
        if (ddc.ddc < 0 || ddc.ddc >= kMaxDdcs || (set.mask & (1u << ddc.ddc)) != 0) {
            continue;
        }
        set.mask |= static_cast<std::uint8_t>(1u << ddc.ddc);
        set.ddcs.push_back(ddc);
    }
    return set;
}

ActiveDdcSet resolveLiveDdcs(std::span<const DdcConfig> requested,
                             std::span<const DdcConfig> running)
{
    ActiveDdcSet set = resolveActiveDdcs(requested);
    for (DdcConfig& ddc : set.ddcs) {
        const auto it = std::find_if(running.begin(), running.end(),
                                     [&ddc](const DdcConfig& r) { return r.ddc == ddc.ddc; });
        if (it != running.end()) {
            ddc.rateKsps = it->rateKsps;
        }
    }
    return set;
}

bool highPriorityWithDdcChange(std::uint8_t wasMask, std::uint8_t isMask,
                               const std::array<double, kMaxDdcs>& ddcFreqHz) noexcept
{
    const unsigned enabled = static_cast<unsigned>(isMask) & ~static_cast<unsigned>(wasMask);
    for (int ddc = 0; ddc < kMaxDdcs; ++ddc) {
        if ((enabled & (1u << ddc)) != 0 && ddcFreqHz[static_cast<std::size_t>(ddc)] == 0.0) {
            return false;
        }
    }
    return true;
}

std::uint16_t alexRxFilterBits(AlexRxFilter filter) noexcept
{
    switch (filter) {
    case AlexRxFilter::Bypass:    return std::uint16_t(1u << 12);
    case AlexRxFilter::Bpf1_5MHz: return std::uint16_t(1u << 6);
    case AlexRxFilter::Bpf6_5MHz: return std::uint16_t(1u << 5);
    case AlexRxFilter::Bpf9_5MHz: return std::uint16_t(1u << 4);
    case AlexRxFilter::Bpf13MHz:  return std::uint16_t(1u << 1);
    case AlexRxFilter::Bpf20MHz:  return std::uint16_t(1u << 2);
    case AlexRxFilter::Preamp6m:  return std::uint16_t(1u << 3);
    }
    return std::uint16_t(1u << 12);
}

AlexRxFilter alexRxFilterFor(double tunedHz) noexcept
{
    const double mhz = tunedHz / 1e6;
    if (!std::isfinite(mhz)) {
        return AlexRxFilter::Bypass;
    }
    if (mhz < 1.5) {
        return AlexRxFilter::Bypass;
    }
    if (mhz < 2.1) {
        return AlexRxFilter::Bpf1_5MHz;
    }
    if (mhz < 5.5) {
        return AlexRxFilter::Bpf6_5MHz;
    }
    if (mhz < 11.0) {
        return AlexRxFilter::Bpf9_5MHz;
    }
    if (mhz < 22.0) {
        return AlexRxFilter::Bpf13MHz;
    }
    if (mhz < 35.0) {
        return AlexRxFilter::Bpf20MHz;
    }
    return AlexRxFilter::Preamp6m;
}

std::array<double, 2> bandFilterFrequenciesHz(std::span<const DdcConfig> ddcs,
                                              const std::array<double, kMaxDdcs>& ddcFreqHz) noexcept
{
    std::array<double, 2> hz{};
    if (ddcs.empty()) {
        return hz;
    }
    const auto frequencyOf = [&ddcFreqHz](const DdcConfig& ddc) {
        return ddc.ddc >= 0 && ddc.ddc < kMaxDdcs
            ? ddcFreqHz[static_cast<std::size_t>(ddc.ddc)] : 0.0;
    };
    for (std::size_t adc = 0; adc < hz.size(); ++adc) {
        const auto owner = std::find_if(ddcs.begin(), ddcs.end(), [adc](const DdcConfig& ddc) {
            return ddc.adcIndex == static_cast<int>(adc);
        });
        hz[adc] = frequencyOf(owner != ddcs.end() ? *owner : ddcs.front());
    }
    return hz;
}

std::array<std::uint8_t, 1444> buildHighPriority(bool run,
                                                  std::span<const std::uint32_t> ddcFreqWords,
                                                  bool bypassAdc0Filters,
                                                  bool bypassAdc1Filters,
                                                  int adc0AttenuationDb,
                                                  int adc1AttenuationDb,
                                                  const HighPriorityOptions& opts) noexcept
{
    std::array<std::uint8_t, 1444> pkt{};
    pkt[4] = run ? 0x01 : 0x00;
    const std::size_t count =
        std::min(ddcFreqWords.size(), static_cast<std::size_t>(kMaxDdcs));
    for (std::size_t n = 0; n < count; ++n)
        writeU32be(&pkt[9 + 4 * n], ddcFreqWords[n]);
    std::uint32_t alex0 = std::uint32_t{1} << 24;
    if (opts.adc0Filter) {
        alex0 |= alexRxFilterBits(*opts.adc0Filter);
    } else if (bypassAdc0Filters) {
        alex0 |= std::uint32_t{1} << 12;
    }
    writeU32be(&pkt[1432], alex0);
    if (opts.adc1Filter) {
        writeU16be(&pkt[1430], alexRxFilterBits(*opts.adc1Filter));
    } else if (bypassAdc1Filters) {
        writeU16be(&pkt[1430], std::uint16_t{1} << 12);
    }
    if (opts.muteSpeakerAmp) {
        pkt[1400] = std::uint8_t(1u << 1);
    }
    pkt[1443] = static_cast<std::uint8_t>(
        std::clamp(adc0AttenuationDb, 0, kMaxStepAttenuationDb));
    pkt[1442] = static_cast<std::uint8_t>(
        std::clamp(adc1AttenuationDb, 0, kMaxStepAttenuationDb));
    return pkt;
}

std::array<std::uint8_t, 1444> buildHighPriority(bool run, std::uint32_t ddc0FreqWord,
                                                  bool bypassAdc0Filters,
                                                  bool bypassAdc1Filters,
                                                  int adc0AttenuationDb,
                                                  int adc1AttenuationDb,
                                                  const HighPriorityOptions& opts) noexcept
{
    return buildHighPriority(run, std::span<const std::uint32_t>(&ddc0FreqWord, 1),
                             bypassAdc0Filters, bypassAdc1Filters,
                             adc0AttenuationDb, adc1AttenuationDb, opts);
}

std::array<std::uint8_t, kSpeakerPacketBytes> buildSpeakerAudio(
    std::uint32_t sequence, std::span<const std::int16_t> interleavedLr) noexcept
{
    std::array<std::uint8_t, kSpeakerPacketBytes> pkt{};
    writeU32be(pkt.data(), sequence);
    constexpr std::size_t kMaxSamples = kSpeakerSampleBytes / sizeof(std::int16_t);
    const std::size_t count = std::min(interleavedLr.size(), kMaxSamples);
    for (std::size_t i = 0; i < count; ++i) {
        writeU16be(pkt.data() + 4 + i * sizeof(std::int16_t),
                   static_cast<std::uint16_t>(interleavedLr[i]));
    }
    return pkt;
}

std::optional<HighPriorityStatus> parseHighPriorityStatus(
    std::span<const std::uint8_t> data) noexcept
{
    if (data.size() != kHighPriorityStatusBytes)
        return std::nullopt;
    HighPriorityStatus s;
    s.seq = readU32be(data.data());
    s.speakerUnderflow = (data[30] & 0b0000'1000) != 0;
    s.speakerFifoLevel = readU16be(data.data() + 37);
    s.supplyRailCounts = readU16be(data.data() + 57);
    return s;
}

std::optional<int> ddcIndexForSenderPort(std::uint16_t senderPort, int numDdc,
                                          std::uint16_t basePort) noexcept
{
    if (numDdc <= 0 || senderPort < basePort)
        return std::nullopt;
    const int index = static_cast<int>(senderPort) - static_cast<int>(basePort);
    if (index >= numDdc)
        return std::nullopt;
    return index;
}

std::optional<DdcFrame> parseDdcFrame(std::span<const std::uint8_t> data) noexcept
{
    if (data.size() < static_cast<std::size_t>(kDdcHeaderLen))
        return std::nullopt;

    const std::uint32_t seq = readU32be(&data[0]);
    const std::uint16_t bitsPerSample = readU16be(&data[12]);
    const std::uint16_t samplesDeclared = readU16be(&data[14]);

    const std::size_t expectedLen = static_cast<std::size_t>(kDdcHeaderLen)
        + static_cast<std::size_t>(samplesDeclared) * static_cast<std::size_t>(kDdcSampleBytes);
    if (bitsPerSample != 24 || data.size() != expectedLen)
        return std::nullopt;

    DdcFrame frame;
    frame.seq = seq;
    frame.samples = samplesDeclared;
    frame.iqRaw = data.subspan(static_cast<std::size_t>(kDdcHeaderLen),
                               data.size() - static_cast<std::size_t>(kDdcHeaderLen));
    return frame;
}

std::complex<float> decodeIqSample(const std::uint8_t* be6) noexcept
{
    const int iRaw = (static_cast<std::int32_t>(be6[0]) << 16)
                    | (static_cast<std::int32_t>(be6[1]) << 8)
                    |  static_cast<std::int32_t>(be6[2]);
    const int qRaw = (static_cast<std::int32_t>(be6[3]) << 16)
                    | (static_cast<std::int32_t>(be6[4]) << 8)
                    |  static_cast<std::int32_t>(be6[5]);
    const float scale = 1.0f / static_cast<float>(kFullScale24Bit);
    return {static_cast<float>(signExtend24(iRaw)) * scale,
            static_cast<float>(signExtend24(qRaw)) * scale};
}

void decodeIq(const DdcFrame& frame, std::vector<std::complex<float>>& out)
{
    out.reserve(out.size() + static_cast<std::size_t>(frame.samples));
    for (int i = 0; i < frame.samples; ++i)
        out.push_back(decodeIqSample(&frame.iqRaw[static_cast<std::size_t>(i) * kDdcSampleBytes]));
}

}
