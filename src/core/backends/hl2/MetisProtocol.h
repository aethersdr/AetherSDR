#pragma once

#include <algorithm>
#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace AetherSDR::hl2 {

inline constexpr std::uint16_t kMetisPort = 1024;

// The UDP port a connect request names, or the radio's own when it names none.
// A relay (hl2_relay) or a port forward listens elsewhere; every packet of the
// session, discovery included, goes to the same port.
constexpr std::uint16_t metisPortOrDefault(std::uint16_t requested) noexcept
{
    return requested != 0 ? requested : kMetisPort;
}
inline constexpr int kFullScale = (1 << 23) - 1;

inline constexpr double kHl2CarrierAmplitude = 1.0;

inline constexpr std::size_t kUsbPacketSize = 1032;
inline constexpr std::size_t kFrameSize = 512;
inline constexpr std::size_t kFramePayload = 504;

inline constexpr std::size_t kRxIqBytes   = 6;
inline constexpr std::size_t kRoundMicBytes = 2;

inline constexpr int kMaxReceivers = 12;

constexpr std::size_t ep6RoundBytes(int numRx) noexcept
{
    if (numRx < 1) numRx = 1;
    return static_cast<std::size_t>(numRx) * kRxIqBytes + kRoundMicBytes;
}

constexpr int ep6RoundsPerFrame(int numRx) noexcept
{
    return static_cast<int>(kFramePayload / ep6RoundBytes(numRx));
}

constexpr int ep6SamplesPerPacket(int numRx) noexcept
{
    return 2 * ep6RoundsPerFrame(numRx);
}

constexpr double ep6PacketsPerSecond(int sampleRateHz, int numRx) noexcept
{
    const int perPacket = ep6SamplesPerPacket(numRx);
    return perPacket > 0 ? static_cast<double>(sampleRateHz) / perPacket : 0.0;
}

constexpr double ep6BitsPerSecond(int sampleRateHz, int numRx) noexcept
{
    constexpr double kWireBytesPerPacket = kUsbPacketSize + 8 + 20 + 18 + 20;
    return ep6PacketsPerSecond(sampleRateHz, numRx) * kWireBytesPerPacket * 8.0;
}

inline constexpr double kEp6LinkBitsPerSecond = 100.0e6;
inline constexpr double kEp6LinkBudgetFraction = 0.70;

constexpr int maxReceiversAtRate(int sampleRateHz, int hardMax = kMaxReceivers) noexcept
{
    constexpr double budget = kEp6LinkBitsPerSecond * kEp6LinkBudgetFraction;
    int best = 1;
    for (int n = 1; n <= hardMax; ++n) {
        if (ep6BitsPerSecond(sampleRateHz, n) <= budget)
            best = n;
    }
    return best;
}

inline constexpr int kEp6BlockSamples = ep6SamplesPerPacket(1);

inline constexpr std::size_t kTxSampleBytes = 8;

inline constexpr std::uint8_t kC0Config = 0x00;
inline constexpr std::uint8_t kC0Rx1Freq = 0x04;
inline constexpr std::uint8_t kC0TxFreq  = 0x02;
inline constexpr std::uint8_t kC0TxDrive = 0x12;
inline constexpr std::uint8_t kC0CwConfig = 0x1E;
inline constexpr std::uint8_t kC0CwHangPitch = 0x20;
inline constexpr std::uint8_t kC0CwKeyer = 0x16;

inline constexpr std::uint8_t kC0MoxBit = 0x01;

inline constexpr std::uint8_t kC0RespRqstBit = 0x80;

inline constexpr int kMaxRegisterAddress = 0x3F;

inline constexpr int kRespAddrError = 0x3F;

inline constexpr int kTxDriveMax = 255;
inline constexpr std::uint8_t kC0AdcGain = 0x14;
inline constexpr std::uint8_t kC0AdcAssignOrTxGain = 0x1C;

inline constexpr std::uint8_t kC0Sync = 0x72;

inline constexpr std::uint8_t kConfigMercury = 0x40;
inline constexpr std::uint8_t kConfigDuplex = 0x04;

inline constexpr std::uint8_t kConfigDither = 0x08;
inline constexpr std::uint8_t kConfigRandom = 0x10;

enum class SampleRate : std::uint8_t { R48k = 0, R96k = 1, R192k = 2, R384k = 3 };
int sampleRateHz(SampleRate rate) noexcept;

inline constexpr std::uint8_t kOcLpf160   = 0x01;
inline constexpr std::uint8_t kOcLpf80    = 0x02;
inline constexpr std::uint8_t kOcLpf60_40 = 0x04;
inline constexpr std::uint8_t kOcLpf30_20 = 0x08;
inline constexpr std::uint8_t kOcLpf17_15 = 0x10;
inline constexpr std::uint8_t kOcLpf12_10 = 0x20;
inline constexpr std::uint8_t kOcHpfAmBc  = 0x40;
inline constexpr std::uint8_t kOcNone     = 0x00;

std::uint8_t ocFilterByteForHz(double hz) noexcept;

const char* ocFilterName(std::uint8_t oc) noexcept;

using Cc = std::array<std::uint8_t, 5>;

Cc ccConfig(SampleRate rate, int numRx = 1, std::uint8_t ocFilterByte = kOcNone,
            bool dither = false, bool random = false) noexcept;
Cc ccRxFreq(int rxIndex, std::uint32_t hz) noexcept;
Cc ccRx1Freq(std::uint32_t hz) noexcept;
Cc ccRxGain(int db) noexcept;
inline constexpr std::uint8_t kGainPureSignal = 0x40;
Cc ccGain(int db, bool pureSignal) noexcept;
Cc ccAdcAssign() noexcept;
Cc ccTxLnaGain(int rxGainDb, bool pureSignal) noexcept;
Cc ccPipelineReset() noexcept;

Cc ccTxFreq(std::uint32_t hz) noexcept;
// C2 bit 0 (DATA[16]) is the AK4951 codec's +20 dB mic boost: the gateware
// writes the codec's input-volume register when it changes, and drops that
// write while its I2C bus is busy, so the bit is repeated, not sent once.
inline constexpr std::uint8_t kTxDriveMicBoost = 0x01;
Cc ccTxDrive(int level, bool paEnable = false, bool atuTune = false,
             bool micBoost = false) noexcept;

inline constexpr int kSidetoneVolumeMax = 127;
Cc ccCwSidetoneVolume(int volume, bool cwxEnable = false, int pttDelayMs = 0) noexcept;
inline constexpr int kSidetoneMinHz = 200;
inline constexpr int kSidetoneMaxHz = 2250;
Cc ccCwSidetonePitch(int hz, int cwHangTimeMs = 0) noexcept;
int sidetoneVolumeFor(bool sidetoneOn, int monitorGainPercent) noexcept;

inline constexpr int kKeyerMinWpm = 1;
inline constexpr int kKeyerMaxWpm = 60;
inline constexpr int kKeyerMinWeight = 33;
inline constexpr int kKeyerMaxWeight = 66;
inline constexpr int kKeyerWeightNominal = 50;
struct CwKeyerSettings {
    int speedWpm = 20;
    bool iambic = true;
    int iambicMode = 0;
    bool swapPaddles = false;
    bool operator==(const CwKeyerSettings&) const = default;
};
Cc ccCwKeyer(const CwKeyerSettings& keyer, int weight = kKeyerWeightNominal) noexcept;

enum class TxRoute : std::uint8_t { Ant, Rf1 };
Cc ccTxDriveForRoute(TxRoute route, int level, bool txAllowed, bool atuTune,
                     bool micBoost = false) noexcept;

inline constexpr std::uint8_t kC0Ad9866Spi = 0x76;
inline constexpr std::uint8_t kC0I2c1 = 0x78;
inline constexpr std::uint8_t kC0I2c2 = 0x7A;
inline constexpr std::uint8_t kI2cCookieWrite = 0x06;
inline constexpr std::uint8_t kI2cStopAtEnd   = 0x80;
inline constexpr std::uint8_t kI2cCookieRead  = 0x07;

inline constexpr std::uint8_t kIoBoardI2cAddr      = 0x1D;
inline constexpr std::uint8_t kIoBoardRegTxFreqMsb = 0;
inline constexpr std::uint8_t kIoBoardRegTxFreqLsb = 4;

Cc ccI2c2Write(std::uint8_t chip, std::uint8_t reg, std::uint8_t data) noexcept;

Cc ccI2c1Write(std::uint8_t chip, std::uint8_t reg, std::uint8_t data) noexcept;

inline constexpr std::uint8_t kVersaClockI2cAddr = 0x6A;
inline constexpr std::size_t kVersaClockCl1Banks = 24;
std::array<Cc, kVersaClockCl1Banks> versaClockCl1Banks(bool externalRef) noexcept;

inline constexpr std::size_t kIoBoardTxFreqBanks = 5;
static_assert(kIoBoardTxFreqBanks
                  == static_cast<std::size_t>(kIoBoardRegTxFreqLsb
                                              - kIoBoardRegTxFreqMsb + 1),
              "IO board frequency bank count must span Msb..Lsb exactly");
std::array<Cc, kIoBoardTxFreqBanks> ccIoBoardTxFrequency(std::uint64_t hz) noexcept;

inline constexpr std::uint8_t kIoBoardRegInputPins = 6;
inline constexpr std::uint32_t kIoBoardStatusReadData =
    (std::uint32_t(kI2cCookieRead) << 24)
    | (std::uint32_t(kI2cStopAtEnd | kIoBoardI2cAddr) << 16)
    | (std::uint32_t(kIoBoardRegInputPins) << 8);

struct IoBoardStatus {
    std::uint8_t inputPins = 0;
    std::uint8_t antennaTuner = 0;
    std::uint8_t fault = 0;
    std::uint8_t firmwareMajor = 0;

    [[nodiscard]] constexpr bool receiving() const noexcept { return (inputPins & 0x01) != 0; }
    [[nodiscard]] constexpr bool input(int n) const noexcept
    {
        return n >= 1 && n <= 5 && ((inputPins >> n) & 0x01) != 0;
    }
    [[nodiscard]] constexpr bool fromBoard() const noexcept
    {
        return (inputPins & 0xC0) == 0 && firmwareMajor != 0;
    }
};

[[nodiscard]] constexpr IoBoardStatus decodeIoBoardStatus(std::uint32_t replyData) noexcept
{
    return {static_cast<std::uint8_t>(replyData & 0xFF),
            static_cast<std::uint8_t>((replyData >> 8) & 0xFF),
            static_cast<std::uint8_t>((replyData >> 16) & 0xFF),
            static_cast<std::uint8_t>((replyData >> 24) & 0xFF)};
}

Cc ccRegister(int addr, std::uint32_t data) noexcept;

inline Cc withRespRqst(Cc cc, bool request) noexcept
{
    cc[0] = static_cast<std::uint8_t>(request ? (cc[0] | kC0RespRqstBit)
                                              : (cc[0] & ~kC0RespRqstBit));
    return cc;
}

inline Cc withMox(Cc cc, bool keyed) noexcept
{
    cc[0] = static_cast<std::uint8_t>(keyed ? (cc[0] | kC0MoxBit)
                                            : (cc[0] & ~kC0MoxBit));
    return cc;
}

void ep2WriteTxIq(std::array<std::uint8_t, kUsbPacketSize>& pkt,
                  std::span<const std::complex<float>> iq) noexcept;

void ep2WriteTxAudio(std::array<std::uint8_t, kUsbPacketSize>& pkt,
                     std::span<const std::int16_t> audio) noexcept;

inline constexpr int kTxSamplesPerPacket = 126;

struct Ep6Response {
    bool ack = false;
    int raddr = 0;
    bool ptt = false;
    bool dot = false;
    std::uint32_t data = 0;
};

std::optional<Ep6Response> parseEp6Response(const std::uint8_t* frame) noexcept;

struct Hl2Telemetry {
    std::optional<int>  firmwareVersion;
    std::optional<bool> adcOverload;
    std::optional<bool> txInhibited;

    std::optional<int>  txFifoFillMsbs;
    std::optional<bool> txFifoRecovery;
    std::optional<int>  temperatureRaw;
    std::optional<int>  forwardPowerRaw;
    std::optional<int>  reversePowerRaw;
    std::optional<int>  biasCurrentRaw;
    bool ptt = false;

    int adcSamples = 0;
    int adcOverloadSamples = 0;
    int adcWindowMs = 0;
    std::uint64_t psAdcGeneration = 0;

    std::optional<int> forwardPowerPeakRaw;
    int forwardPowerSamples = 0;
    int forwardPowerSkipped = 0;
    std::optional<int> reversePowerPeakRaw;

    void apply(const Ep6Response& r) noexcept;
};

[[nodiscard]] constexpr bool isNonMeasurementRaddr1(const Ep6Response& r) noexcept
{
    return !r.ack && r.raddr == 0x01 && (r.data >> 16) == 0;
}

struct ForwardPowerWindow {
    std::optional<int> peak;
    int samples = 0;
    int skipped = 0;
    std::optional<int> reversePeak;

    void observe(const Ep6Response& r) noexcept
    {
        if (r.ack)
            return;
        if (r.raddr == 0x02) {
            const int rev = static_cast<int>((r.data >> 16) & 0xFFFF);
            if (!reversePeak || rev > *reversePeak)
                reversePeak = rev;
            return;
        }
        if (r.raddr != 0x01)
            return;
        if (isNonMeasurementRaddr1(r)) {
            ++skipped;
            return;
        }
        const int v = static_cast<int>(r.data & 0xFFFF);
        if (!peak || v > *peak)
            peak = v;
        ++samples;
    }
    void clear() noexcept
    {
        peak.reset();
        samples = 0;
        skipped = 0;
        reversePeak.reset();
    }
};

struct KeyedSwrGate {
    static constexpr double kRelease = 0.9;
    static constexpr double kMinFraction = 0.7;
    static constexpr int kKeyOnWindows = 2;
    double envelope = 0.0;
    int keyOnWindowsLeft = kKeyOnWindows;
    bool accept(int forwardCounts) noexcept
    {
        envelope = std::max(envelope * kRelease, static_cast<double>(forwardCounts));
        if (keyOnWindowsLeft > 0) {
            --keyOnWindowsLeft;
            return false;
        }
        return forwardCounts >= envelope * kMinFraction;
    }
    void reset() noexcept
    {
        envelope = 0.0;
        keyOnWindowsLeft = kKeyOnWindows;
    }
};

double directionalWatts(int raw) noexcept;

double detectorVolts(int raw) noexcept;

inline constexpr int kMinForwardCountsForSwr = 320;

inline constexpr double kMeasuredReverseFloorCounts = 3.41;

[[nodiscard]] constexpr std::optional<int> adcClipRatePercent(
    int samples, int overloadSamples, int minSamples = 4) noexcept
{
    if (samples <= 0 || samples < minSamples) {
        return std::nullopt;
    }
    const int over = overloadSamples < 0 ? 0
                   : (overloadSamples > samples ? samples : overloadSamples);
    return (over * 200 + samples) / (samples * 2);
}

std::optional<double> swrFromRaw(int forwardRaw, int reverseRaw) noexcept;

std::array<std::uint8_t, 64> metisCommand(std::uint8_t cmd) noexcept;
inline constexpr std::uint8_t kRunWatchdogDisable = 0x80;

inline constexpr std::uint8_t kRunWideSpectrum = 0x02;

inline std::array<std::uint8_t, 64> metisStart(bool watchdogEnabled = true) noexcept
{
    return metisCommand(static_cast<std::uint8_t>(
        0x01 | (watchdogEnabled ? 0x00 : kRunWatchdogDisable)));
}
inline std::array<std::uint8_t, 64> metisStop(bool watchdogEnabled = true) noexcept
{
    return metisCommand(static_cast<std::uint8_t>(
        0x00 | (watchdogEnabled ? 0x00 : kRunWatchdogDisable)));
}

inline std::array<std::uint8_t, 64> metisRunCommand(bool wideSpectrum,
                                                    bool watchdogEnabled = true) noexcept
{
    return metisCommand(static_cast<std::uint8_t>(
        0x01 | (wideSpectrum ? kRunWideSpectrum : 0x00)
             | (watchdogEnabled ? 0x00 : kRunWatchdogDisable)));
}

std::array<std::uint8_t, 63> discoveryRequest() noexcept;

struct DiscoveryReply {
    std::array<std::uint8_t, 6> mac{};
    std::uint8_t gatewareVersion = 0;
    std::optional<std::uint8_t> gatewareMinor;
    std::uint8_t boardId = 0;
    bool streaming = false;
    std::uint8_t numRx = 0;
    [[nodiscard]] bool isHermesLite2() const noexcept { return boardId == 0x06; }

    std::optional<std::uint32_t> responseData;
    std::optional<bool> extCwKey;
    std::optional<bool> ptt;
    std::optional<bool> paExtTr;
    std::optional<bool> paIntTr;
    std::optional<bool> txOn;
    std::optional<bool> cwOn;
    std::optional<int>  adcClipCount;
    std::optional<int>  temperatureRaw;
    std::optional<int>  forwardPowerRaw;
    std::optional<int>  reversePowerRaw;
    std::optional<int>  biasCurrentRaw;
    std::optional<int>  txFifoFillMsbs;
    std::optional<bool> txFifoRecovery;
    std::optional<int>  txBufferLatencyMs;
    std::optional<int>  pttHangTimeMs;
};
std::optional<DiscoveryReply> parseDiscoveryReply(std::span<const std::uint8_t> pkt) noexcept;

std::string gatewareVersionText(const DiscoveryReply& reply);

enum class GatewareBoard : int { Unknown = 0, SquareSdr2, Square3 };
inline constexpr std::uint8_t kGatewareMinorSquareSdr2 = 52;
inline constexpr std::uint8_t kGatewareMinorSquare3 = 53;

[[nodiscard]] constexpr GatewareBoard boardForGatewareMinor(
    std::optional<std::uint8_t> minor) noexcept
{
    if (!minor) {
        return GatewareBoard::Unknown;
    }
    switch (*minor) {
    case kGatewareMinorSquareSdr2: return GatewareBoard::SquareSdr2;
    case kGatewareMinorSquare3:    return GatewareBoard::Square3;
    default:                       return GatewareBoard::Unknown;
    }
}

[[nodiscard]] constexpr const char* gatewareBoardName(GatewareBoard board) noexcept
{
    switch (board) {
    case GatewareBoard::SquareSdr2: return "SQUARE SDR 2";
    case GatewareBoard::Square3:    return "SQUARE 3";
    case GatewareBoard::Unknown:    return nullptr;
    }
    return nullptr;
}

[[nodiscard]] constexpr const char* boardIdFor(GatewareBoard board) noexcept
{
    switch (board) {
    case GatewareBoard::SquareSdr2: return "square-sdr-2";
    case GatewareBoard::Square3:    return "square-3";
    case GatewareBoard::Unknown:    return "hl2";
    }
    return "hl2";
}

std::string gatewareVersionLabel(const DiscoveryReply& reply);

std::optional<std::uint8_t> gatewareMinorFromVersionText(std::string_view text) noexcept;
std::optional<std::uint8_t> gatewareMajorFromVersionText(std::string_view text) noexcept;

std::array<std::uint8_t, kUsbPacketSize> ep2Packet(std::uint32_t seq, const Cc& a,
                                                   const Cc& b) noexcept;

std::optional<std::uint32_t> ep6Seq(std::span<const std::uint8_t> pkt) noexcept;

int ep6Samples(std::span<const std::uint8_t> pkt,
               std::vector<std::complex<float>>& out) noexcept;

int ep6SamplesMulti(std::span<const std::uint8_t> pkt,
                    std::span<std::vector<std::complex<float>>> out) noexcept;

int ep6SamplesMulti(std::span<const std::uint8_t> pkt,
                    std::span<std::vector<std::complex<float>>> out,
                    std::vector<std::int16_t>& mic) noexcept;

[[nodiscard]] constexpr double hl2TemperatureCelsius(int raw) noexcept
{
    return (3.26 * (static_cast<double>(raw) / 4096.0) - 0.5) / 0.01;
}

[[nodiscard]] constexpr double hl2PaCurrentAmps(int raw) noexcept
{
    return (3.26 * (static_cast<double>(raw) / 4096.0)) / 50.0 / 0.04
           * (1270.0 / 1000.0);
}

inline constexpr std::size_t kEp4SamplesPerPacket = 512;
inline constexpr int         kEp4PacketsPerBlock  = 4;
inline constexpr int         kEp4BlockSamples     = 2048;
inline constexpr int         kEp4FullScale        = 2048;
inline constexpr double      kAdcSampleRateHz     = 76.8e6;
inline constexpr std::uint32_t kEp4SeqModulus = 1u << 20;
inline constexpr std::uint32_t kEp4SeqForwardGapMax = kEp4SeqModulus / 2;

struct Ep4SeqStep {
    std::uint32_t drops = 0;
    bool rewind = false;
};

constexpr Ep4SeqStep ep4SeqStep(std::uint32_t expected, std::uint32_t got) noexcept
{
    Ep4SeqStep step;
    const std::uint32_t gap = (got - expected) & (kEp4SeqModulus - 1);
    if (gap == 0)
        return step;
    if (gap < kEp4SeqForwardGapMax)
        step.drops = gap;
    else
        step.rewind = true;
    return step;
}

inline constexpr double kEp4PacketsPerSecond1Rx = 380.95238095238096;
inline constexpr double kEp4PacketsPerSecond3Rx = 320.0;

inline constexpr double kEp4BlockIntervalMs =
    1000.0 * kEp4PacketsPerBlock / kEp4PacketsPerSecond1Rx;
inline constexpr double kEp4BlockIntervalSlowestMs =
    1000.0 * kEp4PacketsPerBlock / kEp4PacketsPerSecond3Rx;

constexpr double ep6PacketIntervalMs(int sampleRateHz, int numRx) noexcept
{
    const double pps = ep6PacketsPerSecond(sampleRateHz, numRx);
    return pps > 0.0 ? 1000.0 / pps : 0.0;
}

inline constexpr int kEp4ArmingEp6Packets = 160;

constexpr int ep4CeilToInt(double v) noexcept
{
    const int t = static_cast<int>(v);
    return (v > static_cast<double>(t)) ? t + 1 : t;
}

constexpr int bandscopeGuardMs(int sampleRateHz, int numRx) noexcept
{
    const double byBlock  = 10.0 * kEp4BlockIntervalSlowestMs;
    const double byPacket = kEp4ArmingEp6Packets * ep6PacketIntervalMs(sampleRateHz, numRx);
    return ep4CeilToInt(byBlock > byPacket ? byBlock : byPacket);
}

static_assert(bandscopeGuardMs(48000, 1) == 420,
              "48 kHz / 1 RX must clear the measured 129-packet (0.339 s) arming delay");
static_assert(bandscopeGuardMs(384000, 1) == 125,
              "384 kHz / 1 RX falls back to the block-interval term");

inline constexpr double kEp4FloorDbfs = -72.25;

struct Ep4Stats {
    int    samples        = 0;
    int    peakAbs        = 0;
    double sumSquares     = 0.0;
    double sum            = 0.0;
    int    clippedSamples = 0;
    [[nodiscard]] double peakDbfs() const noexcept;
    [[nodiscard]] double rmsDbfs()  const noexcept;
    [[nodiscard]] std::optional<double> crestDb() const noexcept;
    [[nodiscard]] double dcDbfs() const noexcept;
    [[nodiscard]] double meanCodes() const noexcept;
    void merge(const Ep4Stats& other) noexcept;
};

std::optional<std::uint32_t> ep4Seq(std::span<const std::uint8_t> pkt) noexcept;

int ep4Samples(std::span<const std::uint8_t> pkt, std::vector<float>& out) noexcept;

std::optional<Ep4Stats> ep4Stats(std::span<const std::uint8_t> pkt) noexcept;

}
