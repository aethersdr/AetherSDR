#include "core/backends/hl2/MetisProtocol.h"
#include "core/backends/hl2/Hl2BandMemoryPolicy.h"
#include "core/backends/hl2/Hl2RxGainDuringTx.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR::hl2 {

namespace {

inline std::int32_t decode24be(const std::uint8_t* p) noexcept
{
    std::int32_t v = (std::int32_t(p[0]) << 16) | (std::int32_t(p[1]) << 8) | std::int32_t(p[2]);
    if (v & 0x00800000)
        v |= static_cast<std::int32_t>(0xFF000000u);
    return v;
}

inline bool isEp6Header(std::span<const std::uint8_t> pkt) noexcept
{
    return pkt.size() >= kUsbPacketSize && pkt[0] == 0xEF && pkt[1] == 0xFE
        && pkt[2] == 0x01 && pkt[3] == 0x06;
}

inline bool isEp4Header(std::span<const std::uint8_t> pkt) noexcept
{
    return pkt.size() >= kUsbPacketSize && pkt[0] == 0xEF && pkt[1] == 0xFE
        && pkt[2] == 0x01 && pkt[3] == 0x04;
}

inline int decodeEp4Code(const std::uint8_t* p) noexcept
{
    const unsigned w = static_cast<unsigned>(p[0])
                     | (static_cast<unsigned>(p[1]) << 8);
    int code = static_cast<int>((w >> 4) & 0x0FFFu);
    if (code & 0x800)
        code -= 0x1000;
    return code;
}

inline std::uint32_t readBe32(const std::uint8_t* p) noexcept
{
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16)
         | (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}

constexpr std::uint8_t kSync = 0x7F;

}

int sampleRateHz(SampleRate rate) noexcept
{
    switch (rate) {
    case SampleRate::R48k:  return 48000;
    case SampleRate::R96k:  return 96000;
    case SampleRate::R192k: return 192000;
    case SampleRate::R384k: return 384000;
    }
    return 48000;
}

std::uint8_t ocFilterByteForHz(double hz) noexcept
{
    const double mhz = hz / 1.0e6;
    if (mhz < 1.6)   return kOcNone;
    if (mhz < 2.5)   return kOcLpf160;
    if (mhz < 4.5)   return kOcHpfAmBc | kOcLpf80;
    if (mhz < 8.5)   return kOcHpfAmBc | kOcLpf60_40;
    if (mhz < 16.5)  return kOcHpfAmBc | kOcLpf30_20;
    if (mhz < 22.5)  return kOcHpfAmBc | kOcLpf17_15;
    if (mhz <= 30.0) return kOcHpfAmBc | kOcLpf12_10;
    return kOcNone;
}

const char* ocFilterName(std::uint8_t oc) noexcept
{
    switch (static_cast<std::uint8_t>(oc & 0x7F)) {
    case kOcNone:                       return "none (bypass)";
    case kOcLpf160:                     return "160m LPF";
    case kOcHpfAmBc | kOcLpf80:         return "HPF + 80m LPF";
    case kOcHpfAmBc | kOcLpf60_40:      return "HPF + 60/40m LPF";
    case kOcHpfAmBc | kOcLpf30_20:      return "HPF + 30/20m LPF";
    case kOcHpfAmBc | kOcLpf17_15:      return "HPF + 17/15m LPF";
    case kOcHpfAmBc | kOcLpf12_10:      return "HPF + 12/10m LPF";
    default:                            return "custom";
    }
}

Cc ccConfig(SampleRate rate, int numRx, std::uint8_t ocFilterByte,
            bool dither, bool random) noexcept
{
    const auto c1 = static_cast<std::uint8_t>((static_cast<std::uint8_t>(rate) & 0x03) | kConfigMercury);
    if (numRx < 1) numRx = 1;
    if (numRx > kMaxReceivers) numRx = kMaxReceivers;
    const auto c2 = static_cast<std::uint8_t>((ocFilterByte & 0x7F) << 1);
    const auto c4 = static_cast<std::uint8_t>(kConfigDuplex | (((numRx - 1) & 0x0F) << 3));
    const auto c3 = static_cast<std::uint8_t>((dither ? kConfigDither : 0u)
                                            | (random ? kConfigRandom : 0u));
    return {kC0Config, c1, c2, c3, c4};
}

Cc ccRxFreq(int rxIndex, std::uint32_t hz) noexcept
{
    if (rxIndex < 0) rxIndex = 0;
    if (rxIndex > 6) rxIndex = 6;
    const auto c0 = static_cast<std::uint8_t>(kC0Rx1Freq + (rxIndex << 1));
    return {c0,
            static_cast<std::uint8_t>((hz >> 24) & 0xFF),
            static_cast<std::uint8_t>((hz >> 16) & 0xFF),
            static_cast<std::uint8_t>((hz >> 8) & 0xFF),
            static_cast<std::uint8_t>(hz & 0xFF)};
}

Cc ccRx1Freq(std::uint32_t hz) noexcept
{
    return ccRxFreq(0, hz);
}

Cc ccRxGain(int db) noexcept
{
    const int code = clampDb(kLnaGainMinDb, db, kLnaGainMaxDb) - kLnaGainMinDb;
    return {kC0AdcGain, 0x00, 0x00, 0x00, static_cast<std::uint8_t>(0x40 | code)};
}

Cc ccGain(int db, bool pureSignal) noexcept
{
    Cc b = ccRxGain(db);
    if (pureSignal)
        b[2] |= kGainPureSignal;
    return b;
}

Cc ccAdcAssign() noexcept
{
    return {kC0AdcAssignOrTxGain, 0x00, 0x00, 0x00, 0x00};
}

Cc ccTxLnaGain(int rxGainDb, bool pureSignal) noexcept
{
    Cc b = ccAdcAssign();
    if (rxGainDuringTxEngaged(rxGainDb, pureSignal)) {
        const int code = kRxGainDuringTxCapDb - kLnaGainMinDb;
        b[3] = static_cast<std::uint8_t>(0x80 | 0x40 | code);
    }
    return b;
}

Cc ccRegister(int addr, std::uint32_t data) noexcept
{
    const auto c0 = static_cast<std::uint8_t>((addr & kMaxRegisterAddress) << 1);
    return {c0,
            static_cast<std::uint8_t>((data >> 24) & 0xFF),
            static_cast<std::uint8_t>((data >> 16) & 0xFF),
            static_cast<std::uint8_t>((data >> 8) & 0xFF),
            static_cast<std::uint8_t>(data & 0xFF)};
}

Cc ccPipelineReset() noexcept
{
    return {kC0Sync, 0x00, 0x00, 0x00, 0x80};
}

Cc ccTxFreq(std::uint32_t hz) noexcept
{
    return {kC0TxFreq,
            static_cast<std::uint8_t>((hz >> 24) & 0xFF),
            static_cast<std::uint8_t>((hz >> 16) & 0xFF),
            static_cast<std::uint8_t>((hz >> 8) & 0xFF),
            static_cast<std::uint8_t>(hz & 0xFF)};
}

Cc ccTxDrive(int level, bool paEnable, bool atuTune, bool micBoost) noexcept
{
    if (level < 0) level = 0;
    if (level > kTxDriveMax) level = kTxDriveMax;
    const auto c2 = static_cast<std::uint8_t>((paEnable ? 0x08 : 0x00)
                                            | (atuTune ? 0x10 : 0x00)
                                            | (micBoost ? kTxDriveMicBoost : 0x00));
    return {kC0TxDrive, static_cast<std::uint8_t>(level), c2, 0x00, 0x00};
}

Cc ccCwSidetoneVolume(int volume, bool cwxEnable, int pttDelayMs) noexcept
{
    volume = std::clamp(volume, 0, kSidetoneVolumeMax);
    pttDelayMs = std::clamp(pttDelayMs, 0, 255);
    return {kC0CwConfig, static_cast<std::uint8_t>(cwxEnable ? 0x01 : 0x00),
            static_cast<std::uint8_t>(volume), static_cast<std::uint8_t>(pttDelayMs), 0x00};
}

Cc ccCwSidetonePitch(int hz, int cwHangTimeMs) noexcept
{
    hz = std::clamp(hz, kSidetoneMinHz, kSidetoneMaxHz);
    cwHangTimeMs = std::clamp(cwHangTimeMs, 0, 0x3FF);
    return {kC0CwHangPitch, static_cast<std::uint8_t>((cwHangTimeMs >> 2) & 0xFF),
            static_cast<std::uint8_t>(cwHangTimeMs & 0x03),
            static_cast<std::uint8_t>((hz >> 4) & 0xFF), static_cast<std::uint8_t>(hz & 0x0F)};
}

int sidetoneVolumeFor(bool sidetoneOn, int monitorGainPercent) noexcept
{
    if (!sidetoneOn) {
        return 0;
    }
    const int gain = std::clamp(monitorGainPercent, 0, 100);
    return (gain * kSidetoneVolumeMax + 50) / 100;
}

Cc ccCwKeyer(const CwKeyerSettings& keyer, int weight) noexcept
{
    const int wpm = std::clamp(keyer.speedWpm, kKeyerMinWpm, kKeyerMaxWpm);
    weight = std::clamp(weight, kKeyerMinWeight, kKeyerMaxWeight);
    const int mode = !keyer.iambic ? 0b00 : (keyer.iambicMode == 0 ? 0b01 : 0b10);
    return {kC0CwKeyer, 0x00, static_cast<std::uint8_t>(keyer.swapPaddles ? 0x40 : 0x00),
            static_cast<std::uint8_t>((mode << 6) | wpm), static_cast<std::uint8_t>(weight)};
}

Cc ccTxDriveForRoute(TxRoute route, int level, bool txAllowed, bool atuTune,
                     bool micBoost) noexcept
{
    const int applied = txAllowed ? level : 0;
    return ccTxDrive(applied, route == TxRoute::Ant && applied > 0, atuTune, micBoost);
}

Cc ccI2c2Write(std::uint8_t chip, std::uint8_t reg, std::uint8_t data) noexcept
{
    return {kC0I2c2,
            kI2cCookieWrite,
            static_cast<std::uint8_t>(kI2cStopAtEnd | (chip & 0x7F)),
            reg,
            data};
}

Cc ccI2c1Write(std::uint8_t chip, std::uint8_t reg, std::uint8_t data) noexcept
{
    return {kC0I2c1,
            kI2cCookieWrite,
            static_cast<std::uint8_t>(kI2cStopAtEnd | (chip & 0x7F)),
            reg,
            data};
}

std::array<Cc, kVersaClockCl1Banks> versaClockCl1Banks(bool externalRef) noexcept
{
    static constexpr std::uint8_t kOn[kVersaClockCl1Banks * 2] = {
        0x10, 0xc0, 0x13, 0x03, 0x10, 0x40, 0x2d, 0x01, 0x2e, 0x20, 0x22, 0x03,
        0x23, 0x00, 0x24, 0x00, 0x25, 0x00, 0x19, 0x00, 0x1A, 0x00, 0x1B, 0x00,
        0x18, 0x00, 0x17, 0x12, 0x62, 0x3b, 0x2c, 0x00, 0x31, 0x81, 0x3d, 0x09,
        0x3e, 0x00, 0x32, 0x00, 0x33, 0x00, 0x34, 0x00, 0x35, 0x00, 0x63, 0x01,
    };
    static constexpr std::uint8_t kOff[kVersaClockCl1Banks * 2] = {
        0x10, 0xc0, 0x13, 0x00, 0x10, 0x80, 0x2d, 0x01, 0x2e, 0x10, 0x22, 0x00,
        0x23, 0x00, 0x24, 0x00, 0x25, 0x00, 0x19, 0x00, 0x1A, 0x00, 0x1B, 0x00,
        0x18, 0x40, 0x17, 0x04, 0x62, 0x5b, 0x2c, 0x00, 0x31, 0x00, 0x3d, 0x00,
        0x3e, 0x00, 0x32, 0x00, 0x33, 0x00, 0x34, 0x00, 0x35, 0x00, 0x63, 0x00,
    };
    const std::uint8_t* table = externalRef ? kOn : kOff;
    std::array<Cc, kVersaClockCl1Banks> out{};
    for (std::size_t i = 0; i < kVersaClockCl1Banks; ++i) {
        out[i] = ccI2c1Write(kVersaClockI2cAddr, table[2 * i], table[2 * i + 1]);
    }
    return out;
}

std::array<Cc, kIoBoardTxFreqBanks> ccIoBoardTxFrequency(std::uint64_t hz) noexcept
{
    std::array<Cc, kIoBoardTxFreqBanks> out{};
    for (std::size_t i = 0; i < kIoBoardTxFreqBanks; ++i) {
        const auto reg = static_cast<std::uint8_t>(kIoBoardRegTxFreqMsb + i);
        const unsigned shift = 8u * static_cast<unsigned>(kIoBoardRegTxFreqLsb - reg);
        out[i] = ccI2c2Write(kIoBoardI2cAddr, reg,
                             static_cast<std::uint8_t>((hz >> shift) & 0xFFu));
    }
    return out;
}

void ep2WriteTxIq(std::array<std::uint8_t, kUsbPacketSize>& pkt,
                  std::span<const std::complex<float>> iq) noexcept
{
    const std::size_t frameStarts[2] = {8, 8 + kFrameSize};
    std::size_t consumed = 0;
    for (const std::size_t fs : frameStarts) {
        std::uint8_t* payload = pkt.data() + fs + 8;
        for (std::size_t k = 0; k + kTxSampleBytes <= kFramePayload; k += kTxSampleBytes) {
            std::int16_t i = 0;
            std::int16_t q = 0;
            if (consumed < iq.size()) {
                const auto clamp = [](float v) -> std::int16_t {
                    if (!std::isfinite(v)) return 0;
                    if (v >  1.0f) v =  1.0f;
                    if (v < -1.0f) v = -1.0f;
                    return static_cast<std::int16_t>(v * 32767.0f);
                };
                i = clamp(iq[consumed].real());
                q = clamp(iq[consumed].imag());
                ++consumed;
            }
            const auto ui = static_cast<std::uint16_t>(i);
            const auto uq = static_cast<std::uint16_t>(q);
            payload[k + 4] = static_cast<std::uint8_t>((ui >> 8) & 0xFF);
            payload[k + 5] = static_cast<std::uint8_t>(ui & 0xFF);
            payload[k + 6] = static_cast<std::uint8_t>((uq >> 8) & 0xFF);
            payload[k + 7] = static_cast<std::uint8_t>(uq & 0xFF);
        }
    }
}

void ep2WriteTxAudio(std::array<std::uint8_t, kUsbPacketSize>& pkt,
                     std::span<const std::int16_t> audio) noexcept
{
    const std::size_t frameStarts[2] = {8, 8 + kFrameSize};
    std::size_t consumed = 0;
    for (const std::size_t fs : frameStarts) {
        std::uint8_t* payload = pkt.data() + fs + 8;
        for (std::size_t k = 0; k + kTxSampleBytes <= kFramePayload; k += kTxSampleBytes) {
            if (2 * consumed + 1 >= audio.size())
                return;
            const auto l = static_cast<std::uint16_t>(audio[2 * consumed]);
            const auto r = static_cast<std::uint16_t>(audio[2 * consumed + 1]);
            ++consumed;
            payload[k + 0] = static_cast<std::uint8_t>((l >> 8) & 0xFF);
            payload[k + 1] = static_cast<std::uint8_t>(l & 0xFF);
            payload[k + 2] = static_cast<std::uint8_t>((r >> 8) & 0xFF);
            payload[k + 3] = static_cast<std::uint8_t>(r & 0xFF);
        }
    }
}

std::optional<Ep6Response> parseEp6Response(const std::uint8_t* frame) noexcept
{
    if (frame[0] != kSync || frame[1] != kSync || frame[2] != kSync)
        return std::nullopt;
    const std::uint8_t c0 = frame[3];
    Ep6Response r;
    r.ack = (c0 & 0x80) != 0;
    if (r.ack) {
        r.raddr = (c0 >> 1) & 0x3F;
    } else {
        r.raddr = (c0 >> 3) & 0x0F;
        r.dot   = (c0 & 0x04) != 0;
    }
    r.ptt  = (c0 & 0x01) != 0;
    r.data = readBe32(frame + 4);
    return r;
}

void Hl2Telemetry::apply(const Ep6Response& r) noexcept
{
    ptt = r.ptt;
    if (r.ack)
        return;
    switch (r.raddr) {
    case 0x00:
        firmwareVersion = static_cast<int>(r.data & 0xFF);
        adcOverload     = (r.data & (1u << 24)) != 0;
        txInhibited     = (r.data & (1u << 25)) == 0;
        txFifoFillMsbs  = static_cast<int>((r.data >> 8) & 0x7F);
        txFifoRecovery  = ((r.data >> 15) & 0x1) != 0;
        break;
    case 0x01:
        temperatureRaw  = static_cast<int>((r.data >> 16) & 0xFFFF);
        forwardPowerRaw = static_cast<int>(r.data & 0xFFFF);
        break;
    case 0x02:
        reversePowerRaw = static_cast<int>((r.data >> 16) & 0xFFFF);
        biasCurrentRaw  = static_cast<int>(r.data & 0xFFFF);
        break;
    default:
        break;
    }
}

double directionalWatts(int raw) noexcept
{
    struct Point { double counts; double watts; };
    static constexpr Point kCurve[] = {
        {    0.000000, 0.000000 }, {   25.865385, 0.002550 },
        {  101.024540, 0.012752 }, {  265.290123, 0.050601 },
        {  647.915584, 0.216458 }, { 1196.593548, 0.665480 },
        { 1603.703226, 1.155723 }, { 2012.327160, 1.811892 },
        { 2616.772727, 3.008585 }, { 3173.818182, 4.392743 },
        { 3382.792208, 4.979133 }, { 3721.071429, 6.024751 },
        { 4093.178571, 7.289948 }, { 4502.496429, 8.820838 },
        { 4952.746071, 10.673214 },
    };
    constexpr std::size_t kN = std::size(kCurve);

    const double counts = static_cast<double>(raw);
    if (counts <= kCurve[0].counts)
        return 0.0;
    if (counts >= kCurve[kN - 1].counts) {
        const Point& a = kCurve[kN - 2];
        const Point& b = kCurve[kN - 1];
        const double slope = (b.watts - a.watts) / (b.counts - a.counts);
        return b.watts + (counts - b.counts) * slope;
    }
    for (std::size_t i = 1; i < kN; ++i) {
        if (counts <= kCurve[i].counts) {
            const Point& a = kCurve[i - 1];
            const Point& b = kCurve[i];
            const double span = b.counts - a.counts;
            if (span <= 0.0)
                return b.watts;
            return a.watts + (counts - a.counts) * (b.watts - a.watts) / span;
        }
    }
    return kCurve[kN - 1].watts;
}

double detectorVolts(int raw) noexcept
{
    const double w = directionalWatts(raw);
    return w > 0.0 ? std::sqrt(w) : 0.0;
}

std::optional<double> swrFromRaw(int forwardRaw, int reverseRaw) noexcept
{
    if (forwardRaw <= 0)
        return std::nullopt;
    const double fwd = detectorVolts(forwardRaw);
    if (!(fwd > 0.0))
        return std::nullopt;
    double rev = detectorVolts(reverseRaw < 0 ? 0 : reverseRaw);
    if (rev >= fwd)
        rev = fwd * 0.999;
    const double rho = rev / fwd;
    return (1.0 + rho) / (1.0 - rho);
}

std::array<std::uint8_t, 64> metisCommand(std::uint8_t cmd) noexcept
{
    std::array<std::uint8_t, 64> out{};
    out[0] = 0xEF; out[1] = 0xFE; out[2] = 0x04; out[3] = cmd;
    return out;
}

std::array<std::uint8_t, 63> discoveryRequest() noexcept
{
    std::array<std::uint8_t, 63> out{};
    out[0] = 0xEF; out[1] = 0xFE; out[2] = 0x02;
    return out;
}

std::optional<DiscoveryReply> parseDiscoveryReply(std::span<const std::uint8_t> pkt) noexcept
{
    if (pkt.size() < 11 || pkt[0] != 0xEF || pkt[1] != 0xFE)
        return std::nullopt;
    DiscoveryReply r;
    r.streaming = (pkt[2] == 0x03);
    for (std::size_t i = 0; i < 6; ++i)
        r.mac[i] = pkt[3 + i];
    r.gatewareVersion = pkt[9];
    r.boardId = pkt[10];
    if (pkt.size() > 19)
        r.numRx = pkt[19];
    if (pkt.size() > 0x15)
        r.gatewareMinor = pkt[0x15];

    const auto be16 = [](std::span<const std::uint8_t> p, std::size_t at) {
        return static_cast<int>((std::uint32_t(p[at]) << 8) | std::uint32_t(p[at + 1]));
    };

    if (pkt.size() > 0x1a) {
        r.responseData = (std::uint32_t(pkt[0x17]) << 24) | (std::uint32_t(pkt[0x18]) << 16)
                       | (std::uint32_t(pkt[0x19]) << 8)  |  std::uint32_t(pkt[0x1a]);
    }
    if (pkt.size() > 0x1b) {
        const std::uint8_t c = pkt[0x1b];
        r.extCwKey = (c & 0x80) != 0;
        r.ptt      = (c & 0x40) != 0;
        r.paExtTr  = (c & 0x20) != 0;
        r.paIntTr  = (c & 0x10) != 0;
        r.txOn     = (c & 0x08) != 0;
        r.cwOn     = (c & 0x04) != 0;
        r.adcClipCount = static_cast<int>(c & 0x03);
    }
    if (pkt.size() > 0x23) {
        r.temperatureRaw  = be16(pkt, 0x1c);
        r.forwardPowerRaw = be16(pkt, 0x1e);
        r.reversePowerRaw = be16(pkt, 0x20);
        r.biasCurrentRaw  = be16(pkt, 0x22);
    }
    if (pkt.size() > 0x24) {
        r.txFifoRecovery = (pkt[0x24] & 0x80) != 0;
        r.txFifoFillMsbs = static_cast<int>(pkt[0x24] & 0x7F);
    }
    if (pkt.size() > 0x26)
        r.txBufferLatencyMs = static_cast<int>(pkt[0x26] & 0x7F);
    if (pkt.size() > 0x28) {
        r.pttHangTimeMs = static_cast<int>(pkt[0x28] & 0x1F);
    }
    return r;
}

std::string gatewareVersionText(const DiscoveryReply& reply)
{
    std::string text = std::to_string(reply.gatewareVersion);
    if (reply.gatewareMinor)
        text += '.' + std::to_string(*reply.gatewareMinor);
    return text;
}

namespace {

struct VersionTextParts {
    std::string_view major;
    std::optional<std::string_view> minor;
};

std::optional<VersionTextParts> splitVersionText(std::string_view text) noexcept
{
    const auto isDigits = [](std::string_view part) {
        return !part.empty() && part.size() <= 3
            && std::all_of(part.begin(), part.end(),
                           [](char c) { return c >= '0' && c <= '9'; });
    };
    const std::size_t dot = text.find('.');
    VersionTextParts parts{text.substr(0, dot), std::nullopt};
    if (dot != std::string_view::npos) {
        parts.minor = text.substr(dot + 1);
    }
    if (!isDigits(parts.major) || (parts.minor && !isDigits(*parts.minor))) {
        return std::nullopt;
    }
    return parts;
}

std::optional<std::uint8_t> versionPartByte(std::string_view digits) noexcept
{
    int value = 0;
    for (const char c : digits) {
        value = value * 10 + (c - '0');
    }
    if (value > 0xFF) {
        return std::nullopt;
    }
    return static_cast<std::uint8_t>(value);
}

}

std::optional<std::uint8_t> gatewareMinorFromVersionText(std::string_view text) noexcept
{
    const auto parts = splitVersionText(text);
    if (!parts || !parts->minor) {
        return std::nullopt;
    }
    return versionPartByte(*parts->minor);
}

std::optional<std::uint8_t> gatewareMajorFromVersionText(std::string_view text) noexcept
{
    const auto parts = splitVersionText(text);
    if (!parts) {
        return std::nullopt;
    }
    return versionPartByte(parts->major);
}

std::string gatewareVersionLabel(const DiscoveryReply& reply)
{
    const char* name = gatewareBoardName(boardForGatewareMinor(reply.gatewareMinor));
    return name ? std::string(name) + " gateware" : std::string("Gateware");
}

std::array<std::uint8_t, kUsbPacketSize> ep2Packet(std::uint32_t seq, const Cc& a, const Cc& b) noexcept
{
    std::array<std::uint8_t, kUsbPacketSize> pkt{};
    pkt[0] = 0xEF; pkt[1] = 0xFE; pkt[2] = 0x01; pkt[3] = 0x02;
    pkt[4] = static_cast<std::uint8_t>((seq >> 24) & 0xFF);
    pkt[5] = static_cast<std::uint8_t>((seq >> 16) & 0xFF);
    pkt[6] = static_cast<std::uint8_t>((seq >> 8) & 0xFF);
    pkt[7] = static_cast<std::uint8_t>(seq & 0xFF);
    const std::size_t frameStarts[2] = {8, 8 + kFrameSize};
    const Cc* ccs[2] = {&a, &b};
    for (int f = 0; f < 2; ++f) {
        std::uint8_t* fr = pkt.data() + frameStarts[f];
        fr[0] = kSync; fr[1] = kSync; fr[2] = kSync;
        for (std::size_t i = 0; i < 5; ++i)
            fr[3 + i] = (*ccs[f])[i];
    }
    return pkt;
}

std::optional<std::uint32_t> ep6Seq(std::span<const std::uint8_t> pkt) noexcept
{
    if (!isEp6Header(pkt))
        return std::nullopt;
    return readBe32(pkt.data() + 4);
}

namespace {

template <typename Sink, typename MicSink>
int ep6DecodeRounds(std::span<const std::uint8_t> pkt, int numRx, Sink&& sink,
                    MicSink&& micSink) noexcept
{
    if (!isEp6Header(pkt))
        return -1;
    constexpr float kInvFullScale = 1.0f / static_cast<float>(kFullScale);
    const std::size_t roundBytes = ep6RoundBytes(numRx);
    int rounds = 0;
    const std::size_t frameStarts[2] = {8, 8 + kFrameSize};
    for (const std::size_t fs : frameStarts) {
        const std::uint8_t* frame = pkt.data() + fs;
        if (frame[0] != kSync || frame[1] != kSync || frame[2] != kSync)
            continue;
        const std::uint8_t* payload = frame + 8;
        for (std::size_t k = 0; k + roundBytes <= kFramePayload; k += roundBytes) {
            for (int rx = 0; rx < numRx; ++rx) {
                const std::uint8_t* s = payload + k + static_cast<std::size_t>(rx) * kRxIqBytes;
                sink(rx,
                     static_cast<float>(decode24be(s)) * kInvFullScale,
                     static_cast<float>(decode24be(s + 3)) * kInvFullScale);
            }
            const std::uint8_t* m = payload + k + static_cast<std::size_t>(numRx) * kRxIqBytes;
            micSink(static_cast<std::int16_t>(static_cast<std::uint16_t>((m[0] << 8) | m[1])));
            ++rounds;
        }
    }
    return rounds;
}

}

int ep6Samples(std::span<const std::uint8_t> pkt, std::vector<std::complex<float>>& out) noexcept
{
    return ep6DecodeRounds(pkt, 1, [&out](int, float i, float q) { out.emplace_back(i, q); },
                           [](std::int16_t) {});
}

int ep6SamplesMulti(std::span<const std::uint8_t> pkt,
                    std::span<std::vector<std::complex<float>>> out) noexcept
{
    const int numRx = static_cast<int>(out.size());
    if (numRx < 1 || numRx > kMaxReceivers)
        return -1;
    return ep6DecodeRounds(pkt, numRx, [&out](int rx, float i, float q) {
        out[static_cast<std::size_t>(rx)].emplace_back(i, q);
    }, [](std::int16_t) {});
}

int ep6SamplesMulti(std::span<const std::uint8_t> pkt,
                    std::span<std::vector<std::complex<float>>> out,
                    std::vector<std::int16_t>& mic) noexcept
{
    const int numRx = static_cast<int>(out.size());
    if (numRx < 1 || numRx > kMaxReceivers)
        return -1;
    return ep6DecodeRounds(pkt, numRx, [&out](int rx, float i, float q) {
        out[static_cast<std::size_t>(rx)].emplace_back(i, q);
    }, [&mic](std::int16_t sample) { mic.push_back(sample); });
}

double Ep4Stats::peakDbfs() const noexcept
{
    if (samples <= 0 || peakAbs <= 0)
        return kEp4FloorDbfs;
    return 20.0 * std::log10(static_cast<double>(peakAbs)
                             / static_cast<double>(kEp4FullScale));
}

double Ep4Stats::rmsDbfs() const noexcept
{
    if (samples <= 0 || sumSquares <= 0.0)
        return kEp4FloorDbfs;
    const double mean = sum / static_cast<double>(samples);
    const double var = std::max(0.0, sumSquares / static_cast<double>(samples)
                                         - mean * mean);
    const double rms = std::sqrt(var);
    if (rms <= 0.0)
        return kEp4FloorDbfs;
    return 20.0 * std::log10(rms / static_cast<double>(kEp4FullScale));
}

std::optional<double> Ep4Stats::crestDb() const noexcept
{
    const double peak = peakDbfs();
    const double rms  = rmsDbfs();
    if (peak <= kEp4FloorDbfs || rms <= kEp4FloorDbfs)
        return std::nullopt;
    return peak - rms;
}

double Ep4Stats::meanCodes() const noexcept
{
    if (samples <= 0)
        return 0.0;
    return sum / static_cast<double>(samples);
}

double Ep4Stats::dcDbfs() const noexcept
{
    if (samples <= 0)
        return kEp4FloorDbfs;
    const double mean = std::abs(meanCodes());
    if (mean <= 0.0)
        return kEp4FloorDbfs;
    return 20.0 * std::log10(mean / static_cast<double>(kEp4FullScale));
}

void Ep4Stats::merge(const Ep4Stats& other) noexcept
{
    samples += other.samples;
    if (other.peakAbs > peakAbs)
        peakAbs = other.peakAbs;
    sumSquares += other.sumSquares;
    sum += other.sum;
    clippedSamples += other.clippedSamples;
}

std::optional<std::uint32_t> ep4Seq(std::span<const std::uint8_t> pkt) noexcept
{
    if (!isEp4Header(pkt))
        return std::nullopt;
    return readBe32(pkt.data() + 4) & (kEp4SeqModulus - 1);
}

int ep4Samples(std::span<const std::uint8_t> pkt, std::vector<float>& out) noexcept
{
    if (!isEp4Header(pkt))
        return -1;
    constexpr float kInvFullScale = 1.0f / static_cast<float>(kEp4FullScale);
    const std::uint8_t* p = pkt.data() + 8;
    for (std::size_t i = 0; i < kEp4SamplesPerPacket; ++i)
        out.push_back(static_cast<float>(decodeEp4Code(p + 2 * i)) * kInvFullScale);
    return static_cast<int>(kEp4SamplesPerPacket);
}

std::optional<Ep4Stats> ep4Stats(std::span<const std::uint8_t> pkt) noexcept
{
    if (!isEp4Header(pkt))
        return std::nullopt;
    Ep4Stats s;
    const std::uint8_t* p = pkt.data() + 8;
    for (std::size_t i = 0; i < kEp4SamplesPerPacket; ++i) {
        const int code = decodeEp4Code(p + 2 * i);
        const int mag = code < 0 ? -code : code;
        if (mag > s.peakAbs)
            s.peakAbs = mag;
        s.sumSquares += static_cast<double>(code) * static_cast<double>(code);
        s.sum += static_cast<double>(code);
        if (code >= kEp4FullScale - 1 || code <= -kEp4FullScale)
            ++s.clippedSamples;
    }
    s.samples = static_cast<int>(kEp4SamplesPerPacket);
    return s;
}

}
