#include "core/tnc/AetherAx25LibmodemShim.h"

#include "core/LogManager.h"
#include "core/tnc/Ax25FrameFormatter.h"
#include "core/tnc/Ax25LinkTiming.h"
#include "core/tnc/HdlcCodec.h"

#include "bitstream.h"

#include "AetherAFSKDemod.h"

#include <QDateTime>
#include <QVarLengthArray>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace AetherSDR {

namespace lm = aether_libmodem_core;

namespace {

double toDbfs(double value)
{
    constexpr double kFloor = 1.0e-6;
    return 20.0 * std::log10(std::max(value, kFloor));
}

constexpr double kPi = 3.14159265358979323846;
constexpr double kReceiveGateOpenRiseDb = 3.0;
constexpr double kReceiveGateCloseRiseDb = 1.0;
constexpr double kReceiveGateMinimumDbfs = -32.0;
constexpr double kReceiveGateFloorTauSeconds = 1.0;
constexpr double kReceiveGateCloseSeconds = 3.0;
constexpr double kDcdHangSeconds = 0.15;
// Clock-based carrier detect: the channel is busy while this many lanes track a
// modem's bit clock. Band noise measures above 0.41 in this lane rank, while a
// packet that can still be decoded stays below 0.25 (VHF) or 0.37 (HF).
constexpr float kVhfClockLockJitter = 0.32f;
constexpr int kVhfClockLockLanes = 7;
constexpr float kHfClockLockJitter = 0.39f;
constexpr int kHfClockLockLanes = 8;
constexpr float kHfClockJitterSymbols = 60.0f;
// Bit stuffing keeps a packet from ever going eight bits without a transition.
// Power-line noise does, although its pulses can line up with the bit clock, so a
// lane that saw such a gap this recently does not count as locked.
constexpr int kIdleLockoutBits = 128;
// No frame this receiver accepts runs longer than this between flags.
constexpr int kMaxBitsWithoutFlag = static_cast<int>(HdlcCodec::kMaxRawBits);
constexpr double kDuplicateSuppressSeconds = 0.10;
constexpr int kTxPreambleFlags = ax25::kAx25Hf300PreambleFlags;
constexpr int kVhf1200TxPreambleFlags = ax25::kAx25Vhf1200PreambleFlags;
constexpr int kTxPostambleFlags = ax25::kAx25TxPostambleFlags;
constexpr int kTxVitaPacketFrames = 128;
constexpr double kTxAfskAmplitude = 0.35;
constexpr double kTxRampSeconds = 0.003;

// VHF 1200 space-gain slicers: 0.0f (independent per-tone AGC normalization for
// extreme twist & mobile flutter) + 9 geometric Dire Wolf A+ multipliers (0.5..4.0).
constexpr std::array<float, 10> kVhf1200SpaceGains = {
    0.0f,
    0.500000f, 0.648420f, 0.840896f, 1.090508f, 1.414214f,
    1.834008f, 2.378414f, 3.084422f, 4.000000f
};

// VHF 1200 quadrature FM discriminator DC-offset slicers (normalized half-shift units).
constexpr std::array<float, 7> kVhf1200FmDcOffsets = {
    -0.24f, -0.14f, -0.06f, 0.0f, 0.06f, 0.14f, 0.24f
};

// HF 300 frequency-offset bank covering +-100 Hz SSB mistuning & Doppler in 25 Hz steps.
constexpr std::array<double, 9> kHf300FreqOffsetsHz = {
    -100.0, -75.0, -50.0, -25.0, 0.0, 25.0, 50.0, 75.0, 100.0
};

// HF 300 per-offset slicers: -1.0f (fast QSB-tracking AGC), 0.0f (standard AGC),
// + symmetric +-6 dB selective-fading gains.
constexpr std::array<float, 7> kHf300SpaceGains = {
    -1.0f, 0.0f, 0.50f, 0.707107f, 1.0f, 1.414214f, 2.0f
};

// HF 300 quadrature FM discriminator DC offsets covering +-75 Hz (half-shift = 100 Hz).
constexpr std::array<float, 7> kHf300FmDcOffsets = {
    -0.75f, -0.50f, -0.25f, 0.0f, 0.25f, 0.50f, 0.75f
};

QString fcsToString(const std::array<uint8_t, 2>& fcs)
{
    return QStringLiteral("%1%2")
        .arg(fcs[1], 2, 16, QLatin1Char('0'))
        .arg(fcs[0], 2, 16, QLatin1Char('0'))
        .toUpper();
}

QString framePreviewHex(const uint8_t* bytes, size_t byteCount)
{
    const qsizetype previewBytes = static_cast<qsizetype>(std::min<size_t>(byteCount, 24));
    QByteArray preview(reinterpret_cast<const char*>(bytes), previewBytes);
    return QString::fromLatin1(preview.toHex(' ')).toUpper();
}

QString addressToString(const lm::address& address)
{
    QString text = QString::fromLatin1(address.text.data(), static_cast<int>(address.text_length));
    if (address.ssid != 0) {
        text.append(QStringLiteral("-%1").arg(address.ssid));
    }
    return text;
}

QByteArray frameSignature(const Ax25DecodedFrame& frame)
{
    // Exact on-air bytes (address..info, no FCS) preserve C-bits, H-bits,
    // control/P/F, PID, and payload so digipeated copies and P/F pairs never collide.
    if (!frame.ax25FrameNoFcs.isEmpty()) {
        return frame.ax25FrameNoFcs;
    }
    QByteArray signature;
    signature += frame.source.toUtf8();
    signature += '\0';
    signature += frame.destination.toUtf8();
    signature += '\0';
    signature += frame.path.join(QLatin1Char(',')).toUtf8();
    signature += '\0';
    signature += static_cast<char>(frame.control);
    signature += static_cast<char>(frame.pid);
    signature += '\0';
    signature += frame.payload;
    return signature;
}

// Parse a verified AX.25 frame (address..info, WITHOUT the 2-byte FCS).
// Accepts up to 512 bytes including FCS, non-standard PIDs and printable
// callsign characters. Only the one-byte mod-8 control is interpreted.
bool parseExactCrcAx25Frame(const uint8_t* frameNoFcs,
                            size_t len,
                            double quality,
                            int tagOffset,
                            Ax25DecodedFrame& out)
{
    // Minimum valid AX.25 frame without FCS: 14 address + 1 control = 15 bytes.
    if (!frameNoFcs || len < 15) {
        return false;
    }

    auto parseAddr = [](const uint8_t* p, QString& textOut, bool& isLastOut) -> bool {
        // Callsign bytes 0..5 carry 7-bit ASCII shifted left by 1 bit.
        char raw[6];
        for (int i = 0; i < 6; ++i) {
            const uint8_t ch = static_cast<uint8_t>(p[i] >> 1);
            if (ch < 0x20u || ch > 0x7Eu) {
                return false;
            }
            raw[i] = static_cast<char>(ch);
        }
        int end = 6;
        while (end > 0 && raw[end - 1] == ' ') {
            --end;
        }
        int start = 0;
        while (start < end && raw[start] == ' ') {
            ++start;
        }
        if (end <= start) {
            return false;
        }
        textOut = QString::fromLatin1(raw + start, end - start);
        const int ssid = (p[6] >> 1) & 0x0F;
        if (ssid != 0) {
            textOut.append(QStringLiteral("-%1").arg(ssid));
        }
        isLastOut = (p[6] & 0x01u) != 0u;
        return true;
    };

    bool destLast = false;
    QString destStr;
    if (!parseAddr(frameNoFcs, destStr, destLast) || destLast) {
        return false;
    }

    bool srcLast = false;
    QString srcStr;
    if (!parseAddr(frameNoFcs + 7, srcStr, srcLast)) {
        return false;
    }

    size_t pos = 14;
    QStringList path;
    bool foundLast = srcLast;
    int hopCount = 0;
    while (!foundLast && pos + 7 < len && hopCount < 8) {
        QString hopStr;
        if (!parseAddr(frameNoFcs + pos, hopStr, foundLast)) {
            return false;
        }
        path.append(hopStr);
        pos += 7;
        ++hopCount;
    }
    if (!foundLast || pos >= len) {
        return false;
    }

    const uint8_t control = frameNoFcs[pos++];
    uint8_t pid = 0;
    const lm::ax25::frame_type ftype = lm::ax25::get_frame_type(control);
    const bool isIOrUi = (ftype == lm::ax25::frame_type::i || ftype == lm::ax25::frame_type::ui);
    if (isIOrUi) {
        if (pos >= len) {
            return false;
        }
        pid = frameNoFcs[pos++];
    }

    QByteArray payload;
    if (pos < len) {
        payload = QByteArray(reinterpret_cast<const char*>(frameNoFcs + pos),
                             static_cast<qsizetype>(len - pos));
    }

    out = Ax25DecodedFrame{};
    out.timestampUtc = QDateTime::currentDateTimeUtc();
    out.source = srcStr;
    out.destination = destStr;
    out.path = path;
    out.control = control;
    out.pid = pid;
    out.payload = payload;
    out.payloadText = Ax25FrameFormatter::payloadText(out.payload);
    out.payloadHex = Ax25FrameFormatter::payloadHex(out.payload);
    out.isUiFrame = (control == 0x03 && pid == 0xF0);
    out.fcsOk = true;
    out.confidenceOrQuality = quality;
    out.decodePhaseOffsetSamples = tagOffset;
    out.ax25FrameNoFcs = QByteArray(reinterpret_cast<const char*>(frameNoFcs),
                                    static_cast<qsizetype>(len));
    return true;
}

// Additional payload plausibility guard for FCS-repaired frames (bitsFlipped >= 1).
// Exact frames bypass this check. A one-bit repair permits binary I-frames.
// UI and two-bit repairs use a printable-text check with a Mic-E exception.
bool isPlausibleRepairedPayload(const Ax25DecodedFrame& frame, int bitsFlipped)
{
    if (bitsFlipped <= 0) {
        return true;
    }
    // Only apply printable-text / Mic-E payload check to UI frames (and 2-bit I-frames).
    if (!frame.isUiFrame && bitsFlipped < 2) {
        return true;
    }
    const QByteArray& pl = frame.payload;
    if (pl.isEmpty()) {
        return true;
    }

    const uint8_t b0 = static_cast<uint8_t>(pl.at(0));
    const bool isMicE = (b0 == '`' || b0 == '\'' || b0 == 0x1Cu || b0 == 0x1Du) && pl.size() >= 9;
    if (isMicE) {
        // Mic-E fixed header (bytes 0..8) uses 0x1C..0x7F; trailing comment is ASCII/0x7F/CR/LF.
        for (qsizetype i = 0; i < pl.size(); ++i) {
            const uint8_t b = static_cast<uint8_t>(pl.at(i));
            if (i < 9) {
                if (b < 0x1Cu || b > 0x7Fu) {
                    return false;
                }
            } else {
                const bool ok = (b >= 0x20u && b <= 0x7Fu) || b == '\r' || b == '\n' || b == '\t';
                if (!ok) {
                    return false;
                }
            }
        }
        return true;
    }

    for (qsizetype i = 0; i < pl.size(); ++i) {
        const uint8_t b = static_cast<uint8_t>(pl.at(i));
        const bool ok = (b >= 0x20u && b <= 0x7Eu) || b == '\r' || b == '\n' || b == '\t';
        if (!ok) {
            return false;
        }
    }
    return true;
}

Ax25TransmitFrame toTransmitFrame(const lm::packet& packet)
{
    Ax25TransmitFrame out;
    out.source = QString::fromStdString(packet.from);
    out.destination = QString::fromStdString(packet.to);
    for (const auto& path : packet.path) {
        out.path.append(QString::fromStdString(path));
    }
    out.payload = QByteArray(packet.data.data(), static_cast<qsizetype>(packet.data.size()));
    out.payloadText = Ax25FrameFormatter::payloadText(out.payload);
    out.payloadHex = Ax25FrameFormatter::payloadHex(out.payload);
    return out;
}

QString normalizedDefaultAddress(QString address, const QString& fallback)
{
    address = address.trimmed().toUpper();
    if (address.isEmpty()) {
        address = fallback;
    }
    lm::address parsed;
    if (lm::try_parse_address(address.toStdString(), parsed)) {
        return QString::fromStdString(lm::to_string(parsed, true));
    }
    return fallback;
}

std::optional<lm::packet> packetFromTransmitText(const QString& text,
                                                 const QString& defaultSource,
                                                 const QString& defaultDestination,
                                                 QString& error)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        error = QStringLiteral("enter text to transmit");
        return std::nullopt;
    }

    lm::packet packet;
    const std::string monitorText = trimmed.toStdString();
    if (trimmed.contains(QLatin1Char('>')) && trimmed.contains(QLatin1Char(':'))) {
        if (lm::try_decode_packet(monitorText, packet)) {
            return packet;
        }
        error = QStringLiteral("invalid monitor syntax; use SRC>DST,path:payload");
        return std::nullopt;
    }

    const QString source = normalizedDefaultAddress(defaultSource, QStringLiteral("NOCALL"));
    const QString destination = normalizedDefaultAddress(defaultDestination, QStringLiteral("APRS"));
    packet = lm::packet(source.toStdString(),
                        destination.toStdString(),
                        {},
                        text.toStdString());
    return packet;
}

void measureStereoFloatPcm(const QByteArray& pcm, double& rmsDbfs, double& peakDbfs)
{
    const int sampleCount = pcm.size() / static_cast<int>(sizeof(float));
    if (sampleCount <= 0) {
        rmsDbfs = -120.0;
        peakDbfs = -120.0;
        return;
    }

    const auto* samples = reinterpret_cast<const float*>(pcm.constData());
    double sumSquares = 0.0;
    double peak = 0.0;
    for (int i = 0; i < sampleCount; ++i) {
        const double sample = std::isfinite(samples[i])
            ? std::clamp(static_cast<double>(samples[i]), -1.0, 1.0)
            : 0.0;
        sumSquares += sample * sample;
        peak = std::max(peak, std::abs(sample));
    }
    rmsDbfs = toDbfs(std::sqrt(sumSquares / static_cast<double>(sampleCount)));
    peakDbfs = toDbfs(peak);
}

int txPreambleFlagsForProfile(Ax25ModemProfile profile)
{
    return profile == Ax25ModemProfile::Vhf1200 ? kVhf1200TxPreambleFlags : kTxPreambleFlags;
}

bool initTxResult(const Ax25DemodConfig& cfg, Ax25TransmitResult& result)
{
    result.sampleRate = cfg.sampleRate;
    result.baud = cfg.baud;
    result.polarity = cfg.polarity;
    result.markHz = cfg.markHz;
    result.spaceHz = cfg.spaceHz;
    result.preambleFlags = ax25EffectiveTxPreambleFlags(cfg);
    result.postambleFlags = kTxPostambleFlags;
    result.vitaPacketFrames = kTxVitaPacketFrames;

    if (cfg.sampleRate <= 0 || cfg.baud <= 0 || cfg.sampleRate % cfg.baud != 0) {
        result.error = QStringLiteral("unsupported TX sample-rate/baud combination: %1 Hz / %2 baud")
            .arg(cfg.sampleRate)
            .arg(cfg.baud);
        return false;
    }
    return true;
}

void renderBitsToResult(const std::vector<uint8_t>& bits,
                        const Ax25DemodConfig& cfg,
                        Ax25TransmitResult& result)
{
    result.bitCount = static_cast<int>(bits.size());
    const int samplesPerSymbol = cfg.sampleRate / cfg.baud;
    const int payloadFrames = static_cast<int>(bits.size()) * samplesPerSymbol;
    const int paddedFrames = ((payloadFrames + kTxVitaPacketFrames - 1) / kTxVitaPacketFrames)
        * kTxVitaPacketFrames;
    result.audioFrames = paddedFrames;
    result.durationSeconds = static_cast<double>(paddedFrames) / static_cast<double>(cfg.sampleRate);
    result.stereoFloat32Pcm.resize(paddedFrames * 2 * static_cast<int>(sizeof(float)));

    const double mark = cfg.polarity == Ax25TonePolarity::Inverted ? cfg.spaceHz : cfg.markHz;
    const double space = cfg.polarity == Ax25TonePolarity::Inverted ? cfg.markHz : cfg.spaceHz;
    const int rampFrames = std::min(payloadFrames / 4,
                                    static_cast<int>(std::round(kTxRampSeconds * cfg.sampleRate)));
    double phase = 0.0;
    int frameIndex = 0;
    auto* dst = reinterpret_cast<float*>(result.stereoFloat32Pcm.data());
    for (uint8_t bit : bits) {
        const double frequency = bit ? mark : space;
        const double phaseStep = 2.0 * kPi * frequency / static_cast<double>(cfg.sampleRate);
        for (int i = 0; i < samplesPerSymbol; ++i) {
            double env = 1.0;
            if (rampFrames > 1) {
                if (frameIndex < rampFrames) {
                    env = 0.5 * (1.0 - std::cos(kPi * static_cast<double>(frameIndex) / static_cast<double>(rampFrames)));
                } else if (frameIndex >= payloadFrames - rampFrames) {
                    const int rem = payloadFrames - 1 - frameIndex;
                    env = 0.5 * (1.0 - std::cos(kPi * static_cast<double>(rem) / static_cast<double>(rampFrames)));
                }
            }
            const float sample = static_cast<float>(kTxAfskAmplitude * env * std::sin(phase));
            dst[frameIndex * 2] = sample;
            dst[frameIndex * 2 + 1] = sample;
            ++frameIndex;
            phase += phaseStep;
            if (phase >= 2.0 * kPi) {
                phase -= 2.0 * kPi;
            }
        }
    }
    while (frameIndex < paddedFrames) {
        dst[frameIndex * 2] = 0.0f;
        dst[frameIndex * 2 + 1] = 0.0f;
        ++frameIndex;
    }
    measureStereoFloatPcm(result.stereoFloat32Pcm, result.rmsDbfs, result.peakDbfs);
}

void logTxSummary(const Ax25TransmitResult& result, const QString& via)
{
    qCInfo(lcAx25).noquote()
        << QStringLiteral("AX.25 TX packetized via=%1 SRC=%2 DST=%3 PATH=%4 payloadBytes=%5 "
                          "frameBytes=%6 bits=%7 samples=%8 duration=%9s levelRms=%10dBFS "
                          "levelPeak=%11dBFS baud=%12 mark=%13 space=%14 polarity=%15 "
                          "preamble=%16 postamble=%17")
            .arg(via,
                 result.frame.source,
                 result.frame.destination,
                 result.frame.path.join(QStringLiteral(",")))
            .arg(result.frame.payload.size())
            .arg(result.frameBytes)
            .arg(result.bitCount)
            .arg(result.audioFrames)
            .arg(result.durationSeconds, 0, 'f', 2)
            .arg(result.rmsDbfs, 0, 'f', 1)
            .arg(result.peakDbfs, 0, 'f', 1)
            .arg(result.baud)
            .arg(result.markHz, 0, 'f', 0)
            .arg(result.spaceHz, 0, 'f', 0)
            .arg(result.polarity == Ax25TonePolarity::Normal
                 ? QStringLiteral("Normal")
                 : QStringLiteral("Reverse"))
            .arg(result.preambleFlags)
            .arg(result.postambleFlags);
}

Ax25TransmitFrame transmitFrameFromBytes(const QByteArray& ax25NoFcs)
{
    Ax25TransmitFrame out;
    lm::address from;
    lm::address to;
    std::array<lm::address, 8> path = {};
    std::array<uint8_t, 256> data = {};
    uint8_t control = 0;
    uint8_t pid = 0;
    const auto* begin = reinterpret_cast<const uint8_t*>(ax25NoFcs.constData());
    const auto* end = begin + ax25NoFcs.size();

    auto [pathOut, dataOut, parsed] = lm::ax25::try_decode_frame_no_fcs(
        begin, end, from, to, path.begin(), data.begin(), data.size(), control, pid);
    if (!parsed) {
        out.payloadHex = QString::fromLatin1(ax25NoFcs.toHex(' ')).toUpper();
        return out;
    }

    out.source = addressToString(from);
    out.destination = addressToString(to);
    for (auto it = path.begin(); it != pathOut; ++it) {
        out.path.append(addressToString(*it));
    }
    out.control = control;
    out.pid = pid;
    const auto dataLength = static_cast<qsizetype>(std::distance(data.begin(), dataOut));
    out.payload = QByteArray(reinterpret_cast<const char*>(data.data()), dataLength);
    out.payloadText = Ax25FrameFormatter::payloadText(out.payload);
    out.payloadHex = Ax25FrameFormatter::payloadHex(out.payload);
    return out;
}

} // namespace

Ax25DemodConfig ax25DemodConfigForProfile(Ax25ModemProfile profile, Ax25TonePolarity polarity, VhfMode vhfMode)
{
    Ax25DemodConfig config;
    config.profile = profile;
    config.sampleRate = 24000;
    config.polarity = polarity;
    config.vhfMode = vhfMode;

    switch (profile) {
    case Ax25ModemProfile::Hf300:
        config.baud = 300;
        config.markHz = 1600.0;
        config.spaceHz = 1800.0;
        break;
    case Ax25ModemProfile::Vhf1200:
        config.baud = 1200;
        config.markHz = 1200.0;
        config.spaceHz = 2200.0;
        break;
    }

    return config;
}

QString ax25ModemProfileName(Ax25ModemProfile profile)
{
    switch (profile) {
    case Ax25ModemProfile::Hf300:
        return QStringLiteral("300 baud HF");
    case Ax25ModemProfile::Vhf1200:
        return QStringLiteral("1200 baud VHF");
    }
    return QStringLiteral("AX.25");
}

struct AetherAx25LibmodemShim::Impl {
    Ax25DemodConfig config;

    struct DecodeLane {
        int tagOffset{0}; // Hz offset (HF) or slicer index (VHF)
        HdlcCodec hdlcCodec;
        double lastQuality{0.0};
        // Exact 8-bit-aligned consecutive 0x7E flag detector for CSMA channelBusy().
        // Requiring >= 4 aligned flags (32 bits, 0x7E7E7E7E) prevents open-squelch
        // FM white noise from pinning channelBusy() true across 27/70 parallel lanes,
        // while locking within ~27 ms (VHF) / ~107 ms (HF) on real AX.25 preambles.
        uint8_t dcdPrevNrzi{0};
        uint8_t dcdShift{0};
        int dcdBitsSinceFlag{0};
        int dcdBitsSinceIdle{0};
        int dcdAlignedFlags{0};
        bool dcdLocked{false};
    };

    struct BankGroup {
        std::unique_ptr<AetherDemod::AetherAFSKBank> afskBank;
        std::unique_ptr<AetherDemod::AetherFmDiscBank> fmBank;
        std::vector<DecodeLane> slicers;
    };

    struct RecentFrame {
        QByteArray signature;
        quint64 sampleIndex{0};
    };

    struct FailedCandidate {
        quint64 sampleIndex{0};
        int tagOffset{0};
        double quality{0.0};
        uint8_t prevNrzi{0};
        std::vector<uint8_t> rawBits;
        std::vector<float> rawConf;
    };

    struct PendingExact {
        quint64 sampleIndex{0};
        Ax25DecodedFrame frame;
    };

    bool useHfDecimation{false};
    AetherDemod::DecimatingBpf hfDecimator;
    std::vector<BankGroup> banks;
    size_t diagBankIndex{0};
    size_t diagSlicerIndex{0};
    int totalLaneCount{0};

    std::atomic<bool> txBlanking{false};
    std::atomic<bool> channelBusyFlag{false};
    int dcdHangSamples{0};

    quint64 totalAudioSamplesProcessed{0};
    quint64 currentDecodeSampleIndex{0};
    quint64 lastAcceptedSampleIndex{0};
    bool hasAcceptedFrame{false};
    std::vector<RecentFrame> recentFrames;
    std::vector<PendingExact> pendingExact;
    std::vector<FailedCandidate> pendingFailed;
    quint64 totalHdlcFrameStarts{0};
    quint64 lastHdlcFrameStartSampleIndex{0};
    quint64 totalHdlcFrameCandidates{0};
    quint64 totalPlausibleAx25Candidates{0};
    quint64 totalFramesAccepted{0};
    quint64 totalDecodeRejected{0};
    quint64 totalRejectTooShort{0};
    quint64 totalRejectBadFcs{0};
    quint64 totalRejectMalformed{0};
    QString lastRejectReason;
    QString lastRejectPreviewHex;
    QString lastRejectActualFcs;
    QString lastRejectExpectedFcs;
    int lastRejectFrameBits{0};
    int lastRejectFrameBytes{0};
    bool receiveGateOpen{false};
    bool receiveGateFloorInitialized{false};
    int receiveGateIdleSamples{0};
    int receiveGateSampleRate{0};
    quint64 receiveGateResets{0};
    double receiveGateRmsDbfs{-120.0};
    double receiveGateFloorDbfs{-120.0};
    bool diagnosticsLoggingEnabled{false};

    struct TonePowerMeter {
        double frequencyHz{0.0};
        double coefficient{0.0};
        double q1{0.0};
        double q2{0.0};
        int sampleRate{0};

        void configure(double frequency, int rate)
        {
            if (frequencyHz == frequency && sampleRate == rate) {
                return;
            }
            frequencyHz = frequency;
            sampleRate = rate;
            if (sampleRate <= 0 || frequencyHz <= 0.0) {
                coefficient = 0.0;
                reset();
                return;
            }
            const double omega = 2.0 * kPi * frequencyHz / static_cast<double>(sampleRate);
            coefficient = 2.0 * std::cos(omega);
            reset();
        }

        void reset()
        {
            q1 = 0.0;
            q2 = 0.0;
        }

        void record(double sample)
        {
            const double q0 = sample + coefficient * q1 - q2;
            q2 = q1;
            q1 = q0;
        }

        double amplitude(int sampleCount) const
        {
            if (sampleCount <= 0 || sampleRate <= 0 || frequencyHz <= 0.0) {
                return 0.0;
            }
            const double power = std::max(0.0, q1 * q1 + q2 * q2 - coefficient * q1 * q2);
            return 2.0 * std::sqrt(power) / static_cast<double>(sampleCount);
        }
    };

    struct DiagnosticsWindow {
        int sampleRate{0};
        int audioSamples{0};
        double sumSquares{0.0};
        double peak{0.0};
        int clippedSamples{0};
        int demodSymbols{0};
        int oneBits{0};
        double confidenceSum{0.0};
        TonePowerMeter markTone;
        TonePowerMeter spaceTone;
    } diagnosticsWindow;

    Impl()
    {
        configure(config);
    }

    void addAfskBank(const AetherDemod::BankProfileConfig& cfg, int tagOffset)
    {
        BankGroup& grp = banks.emplace_back();
        grp.afskBank = std::make_unique<AetherDemod::AetherAFSKBank>(cfg);
        grp.slicers.resize(grp.afskBank->slicerCount());
        for (size_t i = 0; i < grp.slicers.size(); ++i) {
            grp.slicers[i].tagOffset = tagOffset;
        }
        totalLaneCount += static_cast<int>(grp.slicers.size());
    }

    void addFmDiscBank(const AetherDemod::FmDiscBankConfig& cfg, int tagOffset)
    {
        BankGroup& grp = banks.emplace_back();
        grp.fmBank = std::make_unique<AetherDemod::AetherFmDiscBank>(cfg);
        grp.slicers.resize(grp.fmBank->slicerCount());
        for (size_t i = 0; i < grp.slicers.size(); ++i) {
            grp.slicers[i].tagOffset = tagOffset;
        }
        totalLaneCount += static_cast<int>(grp.slicers.size());
    }

    void configure(const Ax25DemodConfig& next)
    {
        config = next;
        banks.clear();
        totalLaneCount = 0;
        useHfDecimation = false;
        diagBankIndex = 0;
        diagSlicerIndex = 0;

        const double mark = config.polarity == Ax25TonePolarity::Inverted
            ? config.spaceHz
            : config.markHz;
        const double space = config.polarity == Ax25TonePolarity::Inverted
            ? config.markHz
            : config.spaceHz;

        if (config.profile == Ax25ModemProfile::Hf300) {
            const int decim = std::max(1, config.sampleRate / 6000);
            const int decimRate = config.sampleRate / decim;
            if (decim > 1) {
                const double fLow = std::max(100.0, std::min(mark, space) - 400.0);
                const double fHigh = std::min(0.45 * decimRate, std::max(mark, space) + 400.0);
                const int decTaps = 32 * decim + 1;
                hfDecimator = AetherDemod::DecimatingBpf(
                    fLow, fHigh, decTaps, config.sampleRate, decim,
                    AetherDemod::WindowType::Blackman);
                useHfDecimation = true;
            }

            const std::vector<float> hfGains(kHf300SpaceGains.begin(), kHf300SpaceGains.end());
            for (size_t idx = 0; idx < kHf300FreqOffsetsHz.size(); ++idx) {
                const double offsetHz = kHf300FreqOffsetsHz[idx];
                AetherDemod::BankProfileConfig bcfg;
                bcfg.fMark = mark + offsetHz;
                bcfg.fSpace = space + offsetHz;
                bcfg.bitrate = config.baud;
                bcfg.sampleRate = decimRate;
                bcfg.usePrefilter = !useHfDecimation;
                bcfg.prefilterBaud = 0.60f;
                bcfg.prefilterLenSym = 6.0f;
                bcfg.prefilterWindow = AetherDemod::WindowType::Cosine;
                bcfg.useRaisedCosine = false;
                bcfg.lpfCutoffBaud = 0.48f;
                bcfg.lpfLenSym = 4.5f;
                bcfg.lpfWindow = AetherDemod::WindowType::Cosine;
                bcfg.agcFastTauSym = 0.05f;
                bcfg.agcSlowTauSym = 120.0f;
                bcfg.agcQuickDecaySym = 20.0f;
                bcfg.pllLockedInertia = 0.72f;
                bcfg.pllSearchingInertia = 0.45f;
                bcfg.clockJitterSym = kHfClockJitterSymbols;
                bcfg.spaceGains = hfGains;
                if (offsetHz == 0.0) {
                    diagBankIndex = banks.size();
                    diagSlicerIndex = 4; // spaceGain = 1.0
                }
                addAfskBank(bcfg, static_cast<int>(offsetHz));
            }

            // Complementary quadrature FM discriminator bank for HF selective fading
            AetherDemod::FmDiscBankConfig fmCfg;
            fmCfg.fMark = mark;
            fmCfg.fSpace = space;
            fmCfg.bitrate = config.baud;
            fmCfg.sampleRate = decimRate;
            fmCfg.usePrefilter = !useHfDecimation;
            fmCfg.iqLpfHz = 240.0f;
            fmCfg.iqLpfLenSym = 2.5f;
            fmCfg.postLpfBaud = 0.50f;
            fmCfg.postLpfLenSym = 3.5f;
            fmCfg.postLpfWindow = AetherDemod::WindowType::Hamming;
            fmCfg.pllLockedInertia = 0.72f;
            fmCfg.pllSearchingInertia = 0.45f;
            fmCfg.clockJitterSym = kHfClockJitterSymbols;
            fmCfg.dcOffsets.assign(kHf300FmDcOffsets.begin(), kHf300FmDcOffsets.end());
            addFmDiscBank(fmCfg, 0);
        } else {
            if (config.vhfMode == VhfMode::A) {
                AetherDemod::BankProfileConfig bcfg;
                bcfg.fMark = mark;
                bcfg.fSpace = space;
                bcfg.bitrate = config.baud;
                bcfg.sampleRate = config.sampleRate;
                bcfg.usePrefilter = true;
                bcfg.prefilterBaud = 0.155f;
                bcfg.prefilterLenSym = 383.0f * 1200.0f / 44100.0f;
                bcfg.prefilterWindow = AetherDemod::WindowType::Truncated;
                bcfg.useRaisedCosine = true;
                bcfg.lpfCutoffBaud = 0.50f;
                bcfg.lpfLenSym = 2.80f;
                bcfg.rcRolloff = 0.20f;
                bcfg.agcFastTauSym = 0.03f;
                bcfg.agcSlowTauSym = 180.0f;
                bcfg.pllLockedInertia = 0.74f;
                bcfg.pllSearchingInertia = 0.50f;
                bcfg.spaceGains = {0.0f};
                addAfskBank(bcfg, 0);
            } else if (config.vhfMode == VhfMode::APlus) {
                const std::vector<float> vhfGains(kVhf1200SpaceGains.begin(), kVhf1200SpaceGains.end());

                // Profile A+: classic narrow RC LPF (strong noise rejection)
                {
                    AetherDemod::BankProfileConfig bcfg;
                    bcfg.fMark = mark;
                    bcfg.fSpace = space;
                    bcfg.bitrate = config.baud;
                    bcfg.sampleRate = config.sampleRate;
                    bcfg.usePrefilter = true;
                    bcfg.prefilterBaud = 0.155f;
                    bcfg.prefilterLenSym = 383.0f * 1200.0f / 44100.0f;
                    bcfg.prefilterWindow = AetherDemod::WindowType::Truncated;
                    bcfg.useRaisedCosine = true;
                    bcfg.lpfCutoffBaud = 0.50f;
                    bcfg.lpfLenSym = 2.80f;
                    bcfg.rcRolloff = 0.20f;
                    bcfg.agcFastTauSym = 0.03f;
                    bcfg.agcSlowTauSym = 180.0f;
                    bcfg.pllLockedInertia = 0.74f;
                    bcfg.pllSearchingInertia = 0.50f;
                    bcfg.spaceGains = vhfGains;
                    diagBankIndex = banks.size();
                    diagSlicerIndex = 4; // ~1.09 gain
                    addAfskBank(bcfg, 0);
                }

                // Profile E+: cosine-windowed BPF + wider LPF (wide 600 Hz eye opening)
                {
                    AetherDemod::BankProfileConfig bcfg;
                    bcfg.fMark = mark;
                    bcfg.fSpace = space;
                    bcfg.bitrate = config.baud;
                    bcfg.sampleRate = config.sampleRate;
                    bcfg.usePrefilter = true;
                    bcfg.prefilterBaud = 0.22f;
                    bcfg.prefilterLenSym = 8.0f;
                    bcfg.prefilterWindow = AetherDemod::WindowType::Cosine;
                    bcfg.useRaisedCosine = false;
                    bcfg.lpfCutoffBaud = 0.66f;
                    bcfg.lpfLenSym = 3.2f;
                    bcfg.lpfWindow = AetherDemod::WindowType::Cosine;
                    bcfg.agcFastTauSym = 0.03f;
                    bcfg.agcSlowTauSym = 140.0f;
                    bcfg.pllLockedInertia = 0.76f;
                    bcfg.pllSearchingInertia = 0.50f;
                    bcfg.spaceGains = vhfGains;
                    addAfskBank(bcfg, 1);
                }

                // Profile F+: quadrature FM discriminator (amplitude/picket-fence immune)
                {
                    AetherDemod::FmDiscBankConfig fmCfg;
                    fmCfg.fMark = mark;
                    fmCfg.fSpace = space;
                    fmCfg.bitrate = config.baud;
                    fmCfg.sampleRate = config.sampleRate;
                    fmCfg.usePrefilter = true;
                    fmCfg.prefilterBaud = 0.25f;
                    fmCfg.prefilterLenSym = 8.0f;
                    fmCfg.prefilterWindow = AetherDemod::WindowType::Cosine;
                    fmCfg.iqLpfHz = 850.0f;
                    fmCfg.iqLpfLenSym = 2.5f;
                    fmCfg.postLpfBaud = 0.62f;
                    fmCfg.postLpfLenSym = 3.0f;
                    fmCfg.postLpfWindow = AetherDemod::WindowType::Hamming;
                    fmCfg.pllLockedInertia = 0.78f;
                    fmCfg.pllSearchingInertia = 0.50f;
                    fmCfg.dcOffsets.assign(kVhf1200FmDcOffsets.begin(), kVhf1200FmDcOffsets.end());
                    addFmDiscBank(fmCfg, 2);
                }
            }
        }

        resetDecoderState(true, true);

        qCInfo(lcAx25).noquote()
            << QStringLiteral("modem configured: %1 sampleRate=%2Hz baud=%3 samplesPerSymbol=%4 "
                              "mark=%5Hz space=%6Hz polarity=%7 lanes=%8")
                   .arg(ax25ModemProfileName(config.profile))
                   .arg(config.sampleRate)
                   .arg(config.baud)
                   .arg(config.baud > 0 ? config.sampleRate / config.baud : 0)
                   .arg(mark, 0, 'f', 0)
                   .arg(space, 0, 'f', 0)
                   .arg(config.polarity == Ax25TonePolarity::Inverted
                        ? QStringLiteral("Reverse")
                        : QStringLiteral("Normal"))
                   .arg(totalLaneCount);
    }

    void resetDecoderState(bool clearCounters, bool clearDiagnostics)
    {
        if (useHfDecimation) {
            hfDecimator.reset();
        }
        for (BankGroup& grp : banks) {
            if (grp.afskBank) {
                grp.afskBank->reset();
            }
            if (grp.fmBank) {
                grp.fmBank->reset();
            }
            for (DecodeLane& lane : grp.slicers) {
                lane.hdlcCodec.reset();
                lane.lastQuality = 0.0;
                lane.dcdPrevNrzi = 0;
                lane.dcdShift = 0;
                lane.dcdBitsSinceFlag = 0;
                lane.dcdAlignedFlags = 0;
                lane.dcdLocked = false;
                lane.dcdBitsSinceIdle = 0;
            }
        }
        dcdHangSamples = 0;
        channelBusyFlag.store(false, std::memory_order_relaxed);

        if (clearCounters) {
            totalAudioSamplesProcessed = 0;
            currentDecodeSampleIndex = 0;
            lastAcceptedSampleIndex = 0;
            hasAcceptedFrame = false;
            recentFrames.clear();
            pendingExact.clear();
            pendingFailed.clear();
            totalHdlcFrameStarts = 0;
            lastHdlcFrameStartSampleIndex = 0;
            totalHdlcFrameCandidates = 0;
            totalPlausibleAx25Candidates = 0;
            totalFramesAccepted = 0;
            totalDecodeRejected = 0;
            totalRejectTooShort = 0;
            totalRejectBadFcs = 0;
            totalRejectMalformed = 0;
            lastRejectReason.clear();
            lastRejectPreviewHex.clear();
            lastRejectActualFcs.clear();
            lastRejectExpectedFcs.clear();
            lastRejectFrameBits = 0;
            lastRejectFrameBytes = 0;
            receiveGateOpen = false;
            receiveGateFloorInitialized = false;
            receiveGateIdleSamples = 0;
            receiveGateSampleRate = 0;
            receiveGateResets = 0;
            receiveGateRmsDbfs = -120.0;
            receiveGateFloorDbfs = -120.0;
        }

        if (clearDiagnostics) {
            diagnosticsWindow = {};
        }
    }

    double measureBlockRmsDbfs(const float* samples, int sampleCount) const
    {
        if (!samples || sampleCount <= 0) {
            return -120.0;
        }

        double sumSquares = 0.0;
        for (int i = 0; i < sampleCount; ++i) {
            const float sample = std::isfinite(samples[i])
                ? std::clamp(samples[i], -1.0f, 1.0f)
                : 0.0f;
            sumSquares += static_cast<double>(sample) * static_cast<double>(sample);
        }

        return toDbfs(std::sqrt(sumSquares / static_cast<double>(sampleCount)));
    }

    void updateReceiveGate(const float* samples, int sampleCount, int sampleRate)
    {
        receiveGateRmsDbfs = measureBlockRmsDbfs(samples, sampleCount);

        if (sampleRate != receiveGateSampleRate) {
            receiveGateSampleRate = sampleRate;
            receiveGateFloorInitialized = false;
            receiveGateOpen = false;
            receiveGateIdleSamples = 0;
        }

        if (!receiveGateFloorInitialized) {
            receiveGateFloorDbfs = receiveGateRmsDbfs;
            receiveGateFloorInitialized = true;
        }

        // Normalize floor tracking alpha to a 1.0 s time constant regardless of block size.
        const double blockSeconds = static_cast<double>(std::max(1, sampleCount))
            / static_cast<double>(std::max(1, sampleRate));
        const double floorAlpha = 1.0 - std::exp(-blockSeconds / kReceiveGateFloorTauSeconds);

        if (!receiveGateOpen) {
            const bool packetLike = receiveGateRmsDbfs >= kReceiveGateMinimumDbfs
                && receiveGateRmsDbfs >= receiveGateFloorDbfs + kReceiveGateOpenRiseDb;

            if (packetLike) {
                receiveGateOpen = true;
                receiveGateIdleSamples = 0;
                ++receiveGateResets;
                if (diagnosticsLoggingEnabled) {
                    qCDebug(lcAx25).nospace()
                        << "receive gate opened: rms="
                        << QString::number(receiveGateRmsDbfs, 'f', 1) << "dBFS floor="
                        << QString::number(receiveGateFloorDbfs, 'f', 1) << "dBFS opens="
                        << receiveGateResets;
                }
                return;
            }

            receiveGateFloorDbfs =
                (1.0 - floorAlpha) * receiveGateFloorDbfs
                + floorAlpha * receiveGateRmsDbfs;
            return;
        }

        const bool quiet = receiveGateRmsDbfs < kReceiveGateMinimumDbfs
            || receiveGateRmsDbfs <= receiveGateFloorDbfs + kReceiveGateCloseRiseDb;
        if (quiet) {
            receiveGateIdleSamples += sampleCount;
        } else {
            receiveGateIdleSamples = 0;
        }

        const int closeSamples = static_cast<int>(
            kReceiveGateCloseSeconds * static_cast<double>(std::max(1, sampleRate)));
        if (receiveGateIdleSamples >= closeSamples) {
            receiveGateOpen = false;
            receiveGateIdleSamples = 0;
            receiveGateFloorDbfs = receiveGateRmsDbfs;
            // Do NOT reset demodulators or HDLC codecs here: weak packets (< -32 dBFS),
            // open-squelch FM bursts, and >3 s HF frames must never be wiped mid-packet.
            if (diagnosticsLoggingEnabled) {
                qCDebug(lcAx25).nospace()
                    << "receive gate closed: rms="
                    << QString::number(receiveGateRmsDbfs, 'f', 1) << "dBFS floor="
                    << QString::number(receiveGateFloorDbfs, 'f', 1) << "dBFS";
            }
        }
    }

    bool clockLocked() const noexcept
    {
        const bool hf = config.profile == Ax25ModemProfile::Hf300;
        const float maxJitter = hf ? kHfClockLockJitter : kVhfClockLockJitter;
        const int needed = std::min(hf ? kHfClockLockLanes : kVhfClockLockLanes, totalLaneCount);
        int locked = 0;
        for (const BankGroup& grp : banks) {
            for (size_t i = 0; i < grp.slicers.size(); ++i) {
                const float jitter = grp.afskBank ? grp.afskBank->slicerClockJitter(i)
                                                  : grp.fmBank->slicerClockJitter(i);
                const DecodeLane& lane = grp.slicers[i];
                // The lock lasts one frame past the last flag or quiet spell.
                if (jitter < maxJitter && lane.dcdBitsSinceIdle >= kIdleLockoutBits
                    && std::min(lane.dcdBitsSinceFlag, lane.dcdBitsSinceIdle) <= kMaxBitsWithoutFlag) {
                    ++locked;
                }
            }
        }
        return needed > 0 && locked >= needed;
    }

    void updateChannelBusy(int sampleCount, int sampleRate)
    {
        if (txBlanking.load(std::memory_order_relaxed)) {
            for (BankGroup& grp : banks) {
                if (grp.afskBank) {
                    grp.afskBank->resetClockJitter();
                } else if (grp.fmBank) {
                    grp.fmBank->resetClockJitter();
                }
                for (DecodeLane& lane : grp.slicers) {
                    lane.dcdAlignedFlags = 0;
                    lane.dcdLocked = false;
                }
            }
            dcdHangSamples = 0;
            channelBusyFlag.store(false, std::memory_order_relaxed);
            return;
        }

        // True HDLC carrier detect only (never broadband RMS receiveGateOpen,
        // which stays open indefinitely on open-squelch FM white noise).
        // Require >= 2 locked lanes when running a multi-lane bank so a single
        // outlier lane lingering on post-packet noise cannot hold CSMA busy.
        const int requiredLockedLanes = (totalLaneCount >= 4) ? 2 : 1;
        int lockedLanes = 0;
        for (const BankGroup& grp : banks) {
            for (const DecodeLane& lane : grp.slicers) {
                if (lane.dcdLocked) {
                    ++lockedLanes;
                    if (lockedLanes >= requiredLockedLanes) {
                        break;
                    }
                }
            }
            if (lockedLanes >= requiredLockedLanes) {
                break;
            }
        }
        // The flag lock catches a preamble, and the clock lock holds through
        // damaged frames and catches a transmission joined partway.
        bool active = (lockedLanes >= requiredLockedLanes) || clockLocked();
        if (!active && hasAcceptedFrame) {
            const quint64 recentWindow = static_cast<quint64>(
                std::max(1, sampleCount));
            if (totalAudioSamplesProcessed >= lastAcceptedSampleIndex
                && (totalAudioSamplesProcessed - lastAcceptedSampleIndex) <= recentWindow) {
                active = true;
            }
        }

        if (active) {
            dcdHangSamples = static_cast<int>(kDcdHangSeconds * static_cast<double>(std::max(1, sampleRate)));
            channelBusyFlag.store(true, std::memory_order_relaxed);
        } else if (dcdHangSamples > 0) {
            dcdHangSamples = std::max(0, dcdHangSamples - sampleCount);
            channelBusyFlag.store(dcdHangSamples > 0, std::memory_order_relaxed);
        } else {
            channelBusyFlag.store(false, std::memory_order_relaxed);
        }
    }

    bool candidateHasAx25Structure(const uint8_t* frameBytes,
                                   size_t frameBytesSize,
                                   uint8_t& control,
                                   uint8_t& pid,
                                   size_t& pathCount,
                                   size_t& dataLength) const
    {
        if (frameBytesSize < 2) {
            return false;
        }

        lm::address from;
        lm::address to;
        std::array<lm::address, 8> path = {};
        std::array<uint8_t, 512> data = {};
        control = 0;
        pid = 0;

        auto [pathOut, dataOut, parsed] = lm::ax25::try_decode_frame_no_fcs(
            frameBytes,
            frameBytes + frameBytesSize - 2,
            from,
            to,
            path.begin(),
            data.begin(),
            data.size(),
            control,
            pid);
        if (!parsed) {
            return false;
        }

        pathCount = static_cast<size_t>(std::distance(path.begin(), pathOut));
        dataLength = static_cast<size_t>(std::distance(data.begin(), dataOut));

        const std::array<uint8_t, 2> acceptedFcs = {0, 0};
        return lm::ax25::validate_frame(
            from,
            to,
            path.begin(),
            pathOut,
            data.begin(),
            dataOut,
            control,
            pid,
            acceptedFcs,
            acceptedFcs);
    }

    bool recordReject(const DecodeLane& lane,
                      size_t frameBytesSize,
                      const std::array<uint8_t, 2>& actualFcs,
                      const std::array<uint8_t, 2>& expectedFcs)
    {
        ++totalDecodeRejected;
        lastRejectFrameBits = lane.hdlcCodec.frameSizeBits();
        lastRejectFrameBytes = static_cast<int>(frameBytesSize);
        lastRejectPreviewHex = framePreviewHex(lane.hdlcCodec.frameData(), frameBytesSize);
        lastRejectActualFcs = frameBytesSize >= 17 ? fcsToString(actualFcs) : QString();
        lastRejectExpectedFcs = frameBytesSize >= 17 ? fcsToString(expectedFcs) : QString();

        if (frameBytesSize < 17) {
            ++totalRejectTooShort;
            lastRejectReason = QStringLiteral("too-short");
            return false;
        }

        uint8_t control = 0;
        uint8_t pid = 0;
        size_t pathCount = 0;
        size_t dataLength = 0;
        const bool ax25Like = candidateHasAx25Structure(
            lane.hdlcCodec.frameData(), frameBytesSize, control, pid, pathCount, dataLength);

        if (actualFcs != expectedFcs) {
            if (ax25Like) {
                ++totalRejectBadFcs;
                lastRejectReason = QStringLiteral("bad-fcs ctrl=%1 pid=%2 path=%3 data=%4")
                    .arg(control, 2, 16, QLatin1Char('0'))
                    .arg(pid, 2, 16, QLatin1Char('0'))
                    .arg(pathCount)
                    .arg(dataLength)
                    .toUpper();
                return true;
            }
            ++totalRejectMalformed;
            lastRejectReason = QStringLiteral("malformed+bad-fcs");
            return false;
        }

        ++totalRejectMalformed;
        lastRejectReason = QStringLiteral("malformed");
        return false;
    }

    HdlcCodec::FcsFixLevel effectiveFixLevel() const noexcept
    {
        if (config.fcsFixLevel <= 0) {
            return HdlcCodec::FcsFixLevel::None;
        }
        if (config.fcsFixLevel == 1) {
            return HdlcCodec::FcsFixLevel::Single;
        }
        return HdlcCodec::FcsFixLevel::Double;
    }

    std::optional<Ax25DecodedFrame> processBit(DecodeLane& lane,
                                               uint8_t bit,
                                               double quality,
                                               bool collectFailedForRepair)
    {
        lane.lastQuality = 0.95 * lane.lastQuality + 0.05 * quality;
        const bool wasInFrame = lane.hdlcCodec.inFrame();

        const uint8_t tone = bit ? 1u : 0u;
        const uint8_t nrz = (tone == lane.dcdPrevNrzi) ? 1u : 0u;
        lane.dcdPrevNrzi = tone;
        lane.dcdShift = static_cast<uint8_t>((lane.dcdShift >> 1) | (nrz << 7));
        ++lane.dcdBitsSinceFlag;
        lane.dcdBitsSinceIdle = lane.dcdShift == 0xFF ? 0 : lane.dcdBitsSinceIdle + 1;
        if (lane.dcdShift == 0x7E) {
            if (lane.dcdBitsSinceFlag == 8) {
                ++lane.dcdAlignedFlags;
            } else {
                lane.dcdAlignedFlags = 1;
            }
            lane.dcdBitsSinceFlag = 0;
            if (lane.dcdAlignedFlags >= 4) {
                lane.dcdLocked = true;
            }
        } else if (lane.dcdShift == 0xFE || lane.dcdShift == 0xFF) {
            lane.dcdAlignedFlags = 0;
            lane.dcdLocked = false;
        } else if (lane.dcdBitsSinceFlag > kMaxBitsWithoutFlag) {
            lane.dcdAlignedFlags = 0;
            lane.dcdLocked = false;
        }

        const bool frameComplete = lane.hdlcCodec.processBit(
            tone, static_cast<float>(quality));

        if (lane.hdlcCodec.searching()) {
            lane.dcdAlignedFlags = 0;
            lane.dcdLocked = false;
        } else if (frameComplete) {
            if (lane.hdlcCodec.fcsValid()) {
                lane.dcdLocked = true;
                lane.dcdBitsSinceFlag = 0;
            } else {
                // Invalid-FCS closure drops DCD immediately so post-packet noise
                // cannot linger in InFrame/InPreamble holding CSMA busy.
                lane.dcdAlignedFlags = 0;
                lane.dcdLocked = false;
            }
        }

        if (lane.hdlcCodec.inFrame() && !wasInFrame) {
            const quint64 symSamples = static_cast<quint64>(
                std::max(1, config.sampleRate / std::max(1, config.baud)));
            if (totalHdlcFrameStarts == 0
                || currentDecodeSampleIndex > lastHdlcFrameStartSampleIndex + symSamples) {
                lastHdlcFrameStartSampleIndex = currentDecodeSampleIndex;
                ++totalHdlcFrameStarts;
            }
        }

        if (!frameComplete) {
            return std::nullopt;
        }

        ++totalHdlcFrameCandidates;

        const size_t frameSize = lane.hdlcCodec.frameSize();
        const uint8_t* frameBytes = lane.hdlcCodec.frameData();
        const auto actualFcs = lane.hdlcCodec.actualFcs();
        const auto expectedFcs = lane.hdlcCodec.expectedFcs();

        if (!lane.hdlcCodec.fcsValid()) {
            const bool ax25Like = recordReject(lane, frameSize, actualFcs, expectedFcs);
            if (ax25Like) {
                ++totalPlausibleAx25Candidates;
            }
            if (collectFailedForRepair
                && config.fcsFixLevel > 0
                && lane.hdlcCodec.rawNrziBitCount() >= 136
                && lane.hdlcCodec.rawNrziBitCount() <= 3000) {
                FailedCandidate cand;
                cand.sampleIndex = currentDecodeSampleIndex;
                cand.tagOffset = lane.tagOffset;
                cand.quality = lane.lastQuality;
                cand.prevNrzi = lane.hdlcCodec.frameStartPrevNrzi();
                const size_t rawCount = lane.hdlcCodec.rawNrziBitCount();
                cand.rawBits.assign(lane.hdlcCodec.rawNrziBits(),
                                    lane.hdlcCodec.rawNrziBits() + rawCount);
                cand.rawConf.assign(lane.hdlcCodec.rawBitConfidences(),
                                    lane.hdlcCodec.rawBitConfidences() + rawCount);
                pendingFailed.push_back(std::move(cand));
            }
            return std::nullopt;
        }

        Ax25DecodedFrame decodedFrame;
        if (frameSize < 17
            || !parseExactCrcAx25Frame(frameBytes, frameSize - 2, lane.lastQuality,
                                       lane.tagOffset, decodedFrame)) {
            if (recordReject(lane, frameSize, actualFcs, expectedFcs)) {
                ++totalPlausibleAx25Candidates;
            }
            return std::nullopt;
        }

        ++totalPlausibleAx25Candidates;
        return decodedFrame;
    }

    void resolvePendingFrames(QVector<Ax25DecodedFrame>& frames)
    {
        const quint64 burstGuardSamples = static_cast<quint64>(
            std::max(1, config.sampleRate * 30 / 1000)); // 30 ms burst window

        auto nearAccepted = [&](quint64 sampleIdx) -> bool {
            if (!hasAcceptedFrame) {
                return false;
            }
            const quint64 gap = sampleIdx >= lastAcceptedSampleIndex
                ? sampleIdx - lastAcceptedSampleIndex
                : lastAcceptedSampleIndex - sampleIdx;
            if (gap <= burstGuardSamples) {
                return true;
            }
            for (const RecentFrame& r : recentFrames) {
                const quint64 rg = sampleIdx >= r.sampleIndex
                    ? sampleIdx - r.sampleIndex
                    : r.sampleIndex - sampleIdx;
                if (rg <= burstGuardSamples) {
                    return true;
                }
            }
            return false;
        };

        // 1. Always emit exact 0-error frames first.
        std::sort(pendingExact.begin(), pendingExact.end(),
                  [](const PendingExact& a, const PendingExact& b) {
                      return a.sampleIndex < b.sampleIndex;
                  });
        for (const PendingExact& pe : pendingExact) {
            currentDecodeSampleIndex = pe.sampleIndex;
            if (shouldEmitFrame(pe.frame)) {
                lastAcceptedSampleIndex = pe.sampleIndex;
                hasAcceptedFrame = true;
                frames.append(pe.frame);
            }
        }
        pendingExact.clear();

        if (pendingFailed.empty() || config.fcsFixLevel <= 0) {
            pendingFailed.clear();
            return;
        }

        const HdlcCodec::FcsFixLevel fixLevel = effectiveFixLevel();
        std::sort(pendingFailed.begin(), pendingFailed.end(),
                  [](const FailedCandidate& a, const FailedCandidate& b) {
                      return a.sampleIndex < b.sampleIndex;
                  });

        // 2. Group failed candidates by burst (~30 ms) and try single-lane repair
        //    (highest quality first) followed by cross-lane soft combining.
        size_t start = 0;
        while (start < pendingFailed.size()) {
            size_t end = start + 1;
            const quint64 groupStartSample = pendingFailed[start].sampleIndex;
            while (end < pendingFailed.size()
                   && pendingFailed[end].sampleIndex - groupStartSample <= burstGuardSamples) {
                ++end;
            }

            if (nearAccepted(groupStartSample)) {
                start = end;
                continue;
            }

            // Try Stage 1 (Single) across all candidates in this burst before
            // escalating to Stage 2 (Double), so a 1-bit fix always beats a 2-bit fix.
            bool burstRepaired = false;
            auto tryRepairGroup = [&](HdlcCodec::FcsFixLevel level) -> bool {
                for (size_t idx = start; idx < end; ++idx) {
                    const FailedCandidate& cand = pendingFailed[idx];
                    const HdlcCodec::FcsRepairResult repaired = HdlcCodec::tryRepairRawNrzi(
                        cand.rawBits.data(), cand.rawConf.data(),
                        cand.rawBits.size(), cand.prevNrzi, level);
                    if (repaired.ok && repaired.frameSize >= 17) {
                        Ax25DecodedFrame decoded;
                        if (parseExactCrcAx25Frame(repaired.frameData.data(),
                                                   repaired.frameSize - 2,
                                                   cand.quality,
                                                   cand.tagOffset,
                                                   decoded)
                            && isPlausibleRepairedPayload(decoded, repaired.bitsFlipped)) {
                            currentDecodeSampleIndex = cand.sampleIndex;
                            if (shouldEmitFrame(decoded)) {
                                lastAcceptedSampleIndex = cand.sampleIndex;
                                hasAcceptedFrame = true;
                                frames.append(decoded);
                            }
                            return true;
                        }
                    }
                }
                return false;
            };

            // Stage 1: single raw-bit flip across burst lanes
            burstRepaired = tryRepairGroup(HdlcCodec::FcsFixLevel::Single);

            // Cross-lane soft combining across length-matched candidates in this burst
            if (!burstRepaired && (end - start) >= 2) {
                // Find the most common raw bit length among candidates in this burst
                size_t bestLen = 0;
                size_t bestCount = 0;
                for (size_t i = start; i < end; ++i) {
                    const size_t len = pendingFailed[i].rawBits.size();
                    size_t cnt = 0;
                    for (size_t j = start; j < end; ++j) {
                        if (pendingFailed[j].rawBits.size() == len) {
                            ++cnt;
                        }
                    }
                    if (cnt > bestCount) {
                        bestCount = cnt;
                        bestLen = len;
                    }
                }
                if (bestCount >= 2 && bestLen >= 136 && bestLen <= HdlcCodec::kMaxRawBits) {
                    std::vector<float> llr(bestLen, 0.0f);
                    std::vector<uint8_t> combBits(bestLen, 0u);
                    std::vector<float> combConf(bestLen, 0.0f);
                    uint8_t refPrevNrzi = 0;
                    bool haveRef = false;
                    quint64 combSampleIndex = groupStartSample;
                    int combTag = 0;
                    double combQuality = 0.0;
                    int contributors = 0;
                    for (size_t i = start; i < end; ++i) {
                        const FailedCandidate& c = pendingFailed[i];
                        if (c.rawBits.size() != bestLen) {
                            continue;
                        }
                        if (!haveRef) {
                            refPrevNrzi = c.prevNrzi;
                            combSampleIndex = c.sampleIndex;
                            combTag = c.tagOffset;
                            haveRef = true;
                        }
                        const bool invert = (c.prevNrzi != refPrevNrzi);
                        for (size_t k = 0; k < bestLen; ++k) {
                            const uint8_t b = invert ? (c.rawBits[k] ^ 1u) : c.rawBits[k];
                            const float w = std::max(c.rawConf[k], 0.02f);
                            llr[k] += b ? w : -w;
                        }
                        combQuality = std::max(combQuality, c.quality);
                        ++contributors;
                    }
                    if (contributors >= 2) {
                        const float invContrib = 1.0f / static_cast<float>(contributors);
                        for (size_t k = 0; k < bestLen; ++k) {
                            combBits[k] = (llr[k] >= 0.0f) ? 1u : 0u;
                            combConf[k] = std::min(std::fabs(llr[k]) * invContrib, 1.0f);
                        }
                        const HdlcCodec::FcsRepairResult repaired = HdlcCodec::tryRepairRawNrzi(
                            combBits.data(), combConf.data(), bestLen, refPrevNrzi, fixLevel);
                        if (repaired.ok && repaired.frameSize >= 17) {
                            Ax25DecodedFrame decoded;
                            if (parseExactCrcAx25Frame(repaired.frameData.data(),
                                                       repaired.frameSize - 2,
                                                       combQuality,
                                                       combTag,
                                                       decoded)
                                && isPlausibleRepairedPayload(decoded, repaired.bitsFlipped)) {
                                currentDecodeSampleIndex = combSampleIndex;
                                if (shouldEmitFrame(decoded)) {
                                    lastAcceptedSampleIndex = combSampleIndex;
                                    hasAcceptedFrame = true;
                                    frames.append(decoded);
                                }
                                burstRepaired = true;
                            }
                        }
                    }
                }
            }

            // Stage 2: Double (adjacent + confidence-gated pair) if still unrecovered
            if (!burstRepaired && fixLevel == HdlcCodec::FcsFixLevel::Double) {
                tryRepairGroup(HdlcCodec::FcsFixLevel::Double);
            }

            start = end;
        }
        pendingFailed.clear();
    }

    bool shouldEmitFrame(const Ax25DecodedFrame& frame)
    {
        const QByteArray signature = frameSignature(frame);
        const quint64 duplicateWindowSamples = static_cast<quint64>(
            std::round(static_cast<double>(std::max(1, config.sampleRate)) * kDuplicateSuppressSeconds));

        auto sampleGap = [&](quint64 a) -> quint64 {
            return currentDecodeSampleIndex >= a
                ? currentDecodeSampleIndex - a
                : a - currentDecodeSampleIndex;
        };

        recentFrames.erase(std::remove_if(recentFrames.begin(),
                                          recentFrames.end(),
                                          [&](const RecentFrame& recent) {
                                              return sampleGap(recent.sampleIndex) > duplicateWindowSamples;
                                          }),
                           recentFrames.end());

        const auto duplicate = std::find_if(recentFrames.begin(),
                                            recentFrames.end(),
                                            [&](const RecentFrame& recent) {
                                                return recent.signature == signature
                                                    && sampleGap(recent.sampleIndex) <= duplicateWindowSamples;
                                            });
        if (duplicate != recentFrames.end()) {
            return false;
        }

        recentFrames.push_back({signature, currentDecodeSampleIndex});
        ++totalFramesAccepted;
        return true;
    }

    void recordAudioSample(float sample, int sampleRate)
    {
        if (diagnosticsWindow.audioSamples == 0) {
            diagnosticsWindow.markTone.configure(config.markHz, sampleRate);
            diagnosticsWindow.spaceTone.configure(config.spaceHz, sampleRate);
        }
        diagnosticsWindow.sumSquares += static_cast<double>(sample) * static_cast<double>(sample);
        diagnosticsWindow.peak = std::max(diagnosticsWindow.peak, std::abs(static_cast<double>(sample)));
        if (std::abs(sample) >= 0.98f) {
            ++diagnosticsWindow.clippedSamples;
        }
        diagnosticsWindow.markTone.record(sample);
        diagnosticsWindow.spaceTone.record(sample);
        ++diagnosticsWindow.audioSamples;
    }

    void recordDemodSymbol(uint8_t bit, double confidence)
    {
        ++diagnosticsWindow.demodSymbols;
        diagnosticsWindow.oneBits += bit ? 1 : 0;
        diagnosticsWindow.confidenceSum += confidence;
    }

    void processBankSamples(size_t bankIdx,
                            BankGroup& grp,
                            const float* samples,
                            int count,
                            quint64 sampleBase,
                            int sampleStride)
    {
        AetherDemod::BankBitResult ready[AetherDemod::AetherAFSKBank::kMaxSlicers];
        const bool isDiagBank = (bankIdx == diagBankIndex);

        if (grp.afskBank) {
            auto& bank = *grp.afskBank;
            for (int i = 0; i < count; ++i) {
                const int nReady = bank.processSample(samples[i], ready);
                if (nReady <= 0) {
                    continue;
                }
                const quint64 sampleIdx = sampleBase
                    + static_cast<quint64>(i) * static_cast<quint64>(sampleStride);
                for (int r = 0; r < nReady; ++r) {
                    const size_t sIdx = ready[r].slicerIndex;
                    DecodeLane& lane = grp.slicers[sIdx];
                    currentDecodeSampleIndex = sampleIdx;
                    if (isDiagBank && sIdx == diagSlicerIndex) {
                        recordDemodSymbol(ready[r].bit, static_cast<double>(ready[r].confidence));
                    }
                    if (auto decoded = processBit(lane, ready[r].bit,
                                                  static_cast<double>(ready[r].confidence), true)) {
                        pendingExact.push_back({sampleIdx, std::move(*decoded)});
                    }
                    bank.setSlicerDataDetect(
                        sIdx, lane.hdlcCodec.inPreamble() || lane.hdlcCodec.inFrame());
                }
            }
        } else if (grp.fmBank) {
            auto& bank = *grp.fmBank;
            for (int i = 0; i < count; ++i) {
                const int nReady = bank.processSample(samples[i], ready);
                if (nReady <= 0) {
                    continue;
                }
                const quint64 sampleIdx = sampleBase
                    + static_cast<quint64>(i) * static_cast<quint64>(sampleStride);
                for (int r = 0; r < nReady; ++r) {
                    const size_t sIdx = ready[r].slicerIndex;
                    DecodeLane& lane = grp.slicers[sIdx];
                    currentDecodeSampleIndex = sampleIdx;
                    if (isDiagBank && sIdx == diagSlicerIndex) {
                        recordDemodSymbol(ready[r].bit, static_cast<double>(ready[r].confidence));
                    }
                    if (auto decoded = processBit(lane, ready[r].bit,
                                                  static_cast<double>(ready[r].confidence), true)) {
                        pendingExact.push_back({sampleIdx, std::move(*decoded)});
                    }
                    bank.setSlicerDataDetect(
                        sIdx, lane.hdlcCodec.inPreamble() || lane.hdlcCodec.inFrame());
                }
            }
        }
    }

    Ax25DecoderDiagnostics makeDiagnostics(int sampleRate) const
    {
        Ax25DecoderDiagnostics diagnostics;
        diagnostics.sampleRate = sampleRate;
        diagnostics.audioSamples = diagnosticsWindow.audioSamples;

        if (diagnosticsWindow.audioSamples > 0) {
            const double rms = std::sqrt(diagnosticsWindow.sumSquares
                                         / static_cast<double>(diagnosticsWindow.audioSamples));
            diagnostics.rmsDbfs = toDbfs(rms);
            diagnostics.peakDbfs = toDbfs(diagnosticsWindow.peak);
            diagnostics.clippedPercent = 100.0 * static_cast<double>(diagnosticsWindow.clippedSamples)
                / static_cast<double>(diagnosticsWindow.audioSamples);
        }
        diagnostics.markToneHz = config.markHz;
        diagnostics.spaceToneHz = config.spaceHz;
        diagnostics.markToneDbfs = diagnosticsWindow.audioSamples > 0
            ? toDbfs(diagnosticsWindow.markTone.amplitude(diagnosticsWindow.audioSamples))
            : -120.0;
        diagnostics.spaceToneDbfs = diagnosticsWindow.audioSamples > 0
            ? toDbfs(diagnosticsWindow.spaceTone.amplitude(diagnosticsWindow.audioSamples))
            : -120.0;
        diagnostics.markMinusSpaceDb = diagnostics.markToneDbfs - diagnostics.spaceToneDbfs;
        diagnostics.receiveGateRmsDbfs = receiveGateRmsDbfs;
        diagnostics.receiveGateFloorDbfs = receiveGateFloorDbfs;
        diagnostics.receiveGateOpen = receiveGateOpen;
        diagnostics.receiveGateResets = receiveGateResets;
        diagnostics.decodeLanes = totalLaneCount;
        diagnostics.demodSymbols = diagnosticsWindow.demodSymbols;
        diagnostics.averageConfidence = diagnosticsWindow.demodSymbols > 0
            ? diagnosticsWindow.confidenceSum / static_cast<double>(diagnosticsWindow.demodSymbols)
            : 0.0;
        diagnostics.onesPercent = diagnosticsWindow.demodSymbols > 0
            ? 100.0 * static_cast<double>(diagnosticsWindow.oneBits)
                / static_cast<double>(diagnosticsWindow.demodSymbols)
            : 0.0;
        diagnostics.searching = true;
        diagnostics.inPreamble = false;
        diagnostics.inFrame = false;
        diagnostics.aborted = false;
        diagnostics.currentFrameBits = 0;
        diagnostics.lastFrameBits = 0;
        diagnostics.preambleFlags = 0;
        for (const BankGroup& grp : banks) {
            for (const DecodeLane& lane : grp.slicers) {
                diagnostics.searching = diagnostics.searching && lane.hdlcCodec.searching();
                diagnostics.inPreamble = diagnostics.inPreamble || lane.hdlcCodec.inPreamble();
                diagnostics.inFrame = diagnostics.inFrame || lane.hdlcCodec.inFrame();
                diagnostics.aborted = diagnostics.aborted || lane.hdlcCodec.aborted();
                diagnostics.currentFrameBits = std::max(diagnostics.currentFrameBits,
                                                        lane.hdlcCodec.bitstreamSize());
                diagnostics.lastFrameBits = std::max(diagnostics.lastFrameBits,
                                                     lane.hdlcCodec.frameSizeBits());
                diagnostics.preambleFlags = std::max(diagnostics.preambleFlags,
                                                     lane.hdlcCodec.preambleCount());
            }
        }
        diagnostics.hdlcFrameStarts = totalHdlcFrameStarts;
        diagnostics.hdlcFrameCandidates = totalHdlcFrameCandidates;
        diagnostics.plausibleAx25Candidates = totalPlausibleAx25Candidates;
        diagnostics.framesAccepted = totalFramesAccepted;
        diagnostics.decodeRejected = totalDecodeRejected;
        diagnostics.rejectTooShort = totalRejectTooShort;
        diagnostics.rejectBadFcs = totalRejectBadFcs;
        diagnostics.rejectMalformed = totalRejectMalformed;
        diagnostics.lastRejectReason = lastRejectReason;
        diagnostics.lastRejectPreviewHex = lastRejectPreviewHex;
        diagnostics.lastRejectActualFcs = lastRejectActualFcs;
        diagnostics.lastRejectExpectedFcs = lastRejectExpectedFcs;
        diagnostics.lastRejectFrameBits = lastRejectFrameBits;
        diagnostics.lastRejectFrameBytes = lastRejectFrameBytes;

        return diagnostics;
    }

    std::optional<Ax25DecoderDiagnostics> takeDiagnosticsIfReady(int sampleRate)
    {
        diagnosticsWindow.sampleRate = sampleRate;
        if (diagnosticsWindow.audioSamples < std::max(1, sampleRate)) {
            return std::nullopt;
        }

        Ax25DecoderDiagnostics diagnostics = makeDiagnostics(diagnosticsWindow.sampleRate);
        diagnosticsWindow = {};
        return diagnostics;
    }
};

AetherAx25LibmodemShim::AetherAx25LibmodemShim(QObject* parent)
    : QObject(parent)
    , m_impl(std::make_unique<Impl>())
{
    qRegisterMetaType<AetherSDR::Ax25DecodedFrame>("AetherSDR::Ax25DecodedFrame");
    qRegisterMetaType<AetherSDR::Ax25DecoderDiagnostics>("AetherSDR::Ax25DecoderDiagnostics");
}

AetherAx25LibmodemShim::~AetherAx25LibmodemShim() = default;

Ax25DemodConfig AetherAx25LibmodemShim::config() const
{
    return m_impl->config;
}

void AetherAx25LibmodemShim::configure(const Ax25DemodConfig& config)
{
    m_impl->configure(config);
    emit statusChanged();
}

void AetherAx25LibmodemShim::reset()
{
    m_impl->resetDecoderState(true, true);
    emit statusChanged();
}

void AetherAx25LibmodemShim::setDiagnosticsLoggingEnabled(bool enabled)
{
    m_impl->diagnosticsLoggingEnabled = enabled;
}

bool AetherAx25LibmodemShim::diagnosticsLoggingEnabled() const
{
    return m_impl->diagnosticsLoggingEnabled;
}

bool AetherAx25LibmodemShim::channelBusy() const noexcept
{
    return !m_impl->txBlanking.load(std::memory_order_relaxed)
        && m_impl->channelBusyFlag.load(std::memory_order_relaxed);
}

void AetherAx25LibmodemShim::setTxBlanking(bool active) noexcept
{
    m_impl->txBlanking.store(active, std::memory_order_relaxed);
    if (active) {
        m_impl->channelBusyFlag.store(false, std::memory_order_relaxed);
    }
}

QVector<Ax25DecodedFrame> AetherAx25LibmodemShim::processMonoFloat(const float* samples,
                                                                   int sampleCount,
                                                                   int sampleRate)
{
    QVector<Ax25DecodedFrame> frames;
    if (!samples || sampleCount <= 0 || m_impl->banks.empty()) {
        return frames;
    }

    if (sampleRate != m_impl->config.sampleRate) {
        return frames;
    }

    m_impl->updateReceiveGate(samples, sampleCount, sampleRate);

    QVarLengthArray<float, 2048> norm(sampleCount);
    for (int i = 0; i < sampleCount; ++i) {
        norm[i] = std::isfinite(samples[i]) ? std::clamp(samples[i], -1.0f, 1.0f) : 0.0f;
        m_impl->recordAudioSample(norm[i], sampleRate);
    }

    const quint64 baseIndex = m_impl->totalAudioSamplesProcessed;
    m_impl->totalAudioSamplesProcessed += static_cast<quint64>(sampleCount);

    if (m_impl->useHfDecimation) {
        const int decim = m_impl->hfDecimator.decimFactor();
        QVarLengthArray<float, 1024> decimated;
        decimated.reserve(sampleCount / decim + 2);
        quint64 firstDecimIndex = baseIndex;
        bool haveFirst = false;
        for (int i = 0; i < sampleCount; ++i) {
            float y = 0.0f;
            if (m_impl->hfDecimator.processSample(norm[i], y)) {
                if (!haveFirst) {
                    firstDecimIndex = baseIndex + static_cast<quint64>(i);
                    haveFirst = true;
                }
                decimated.append(y);
            }
        }
        if (!decimated.isEmpty()) {
            for (size_t b = 0; b < m_impl->banks.size(); ++b) {
                m_impl->processBankSamples(
                    b, m_impl->banks[b], decimated.constData(), decimated.size(),
                    firstDecimIndex, decim);
            }
        }
    } else {
        for (size_t b = 0; b < m_impl->banks.size(); ++b) {
            m_impl->processBankSamples(
                b, m_impl->banks[b], norm.constData(), sampleCount,
                baseIndex, 1);
        }
    }

    m_impl->resolvePendingFrames(frames);
    m_impl->updateChannelBusy(sampleCount, sampleRate);
    return frames;
}

QVector<Ax25DecodedFrame> AetherAx25LibmodemShim::processRecoveredBitsForTest(
    const QVector<quint8>& bits,
    double quality)
{
    QVector<Ax25DecodedFrame> frames;
    if (m_impl->banks.empty() || m_impl->banks.front().slicers.empty()) {
        return frames;
    }
    auto& lane = m_impl->banks.front().slicers.front();
    for (quint8 bit : bits) {
        m_impl->currentDecodeSampleIndex++;
        if (auto decoded = m_impl->processBit(lane, bit, quality, false);
            decoded && m_impl->shouldEmitFrame(*decoded)) {
            m_impl->lastAcceptedSampleIndex = m_impl->currentDecodeSampleIndex;
            m_impl->hasAcceptedFrame = true;
            frames.append(*decoded);
        }
    }
    return frames;
}

int ax25DemodLaneCount(const Ax25DemodConfig& cfg)
{
    if (cfg.profile == Ax25ModemProfile::Hf300) {
        return static_cast<int>(
            kHf300FreqOffsetsHz.size() * kHf300SpaceGains.size()
            + kHf300FmDcOffsets.size());
    }

    switch (cfg.vhfMode) {
    case VhfMode::Off:
        return 0;
    case VhfMode::A:
        return 1;
    case VhfMode::APlus:
        return static_cast<int>(
            2 * kVhf1200SpaceGains.size() + kVhf1200FmDcOffsets.size());
    }
    return 0;
}

int ax25TxPreambleFlags(Ax25ModemProfile profile)
{
    return txPreambleFlagsForProfile(profile);
}

int ax25TxPostambleFlags()
{
    return kTxPostambleFlags;
}

int ax25EffectiveTxPreambleFlags(const Ax25DemodConfig& cfg)
{
    return cfg.txPreambleFlags > 0 ? cfg.txPreambleFlags
                                   : txPreambleFlagsForProfile(cfg.profile);
}

ax25::LinkTimingProfile ax25LinkTimingForConfig(const Ax25DemodConfig& cfg,
                                                int localTxOverheadMs)
{
    ax25::LinkTimingProfile profile = ax25::LinkTimingProfile::forBaud(cfg.baud);
    profile.preambleFlags = ax25EffectiveTxPreambleFlags(cfg);
    profile.postambleFlags = ax25TxPostambleFlags();
    if (localTxOverheadMs > 0) {
        profile.localTxOverheadMs = localTxOverheadMs;
    }
    return profile;
}

QString ax25DemodDescription(const Ax25DemodConfig& cfg)
{
    const int lanes = ax25DemodLaneCount(cfg);
    const int preamble = ax25EffectiveTxPreambleFlags(cfg);
    return QStringLiteral("%1: %2 Hz, %3 bps, mark %4 Hz, space %5 Hz, %6, %7 lane%8, "
                          "TXD %9 flags (%10 ms)%11")
        .arg(ax25ModemProfileName(cfg.profile))
        .arg(cfg.sampleRate)
        .arg(cfg.baud)
        .arg(cfg.markHz, 0, 'f', 0)
        .arg(cfg.spaceHz, 0, 'f', 0)
        .arg(cfg.polarity == Ax25TonePolarity::Normal
             ? QStringLiteral("Normal")
             : QStringLiteral("Inverted"))
        .arg(lanes)
        .arg(lanes == 1 ? QString() : QStringLiteral("s"))
        .arg(preamble)
        .arg(cfg.baud > 0 ? preamble * 8 * 1000 / cfg.baud : 0)
        .arg(cfg.txPreambleFlags > 0 ? QStringLiteral(" [override]") : QString());
}

Ax25TransmitResult ax25BuildTransmitAudio(
    const Ax25DemodConfig& cfg,
    const QString& text,
    const QString& defaultSource,
    const QString& defaultDestination)
{
    Ax25TransmitResult result;
    if (!initTxResult(cfg, result)) {
        return result;
    }

    QString error;
    const std::optional<lm::packet> maybePacket =
        packetFromTransmitText(text, defaultSource, defaultDestination, error);
    if (!maybePacket) {
        result.error = error;
        return result;
    }
    const lm::packet& packet = *maybePacket;
    result.frame = toTransmitFrame(packet);

    const lm::ax25::frame frame = lm::ax25::to_frame(packet);
    if (!lm::ax25::validate_frame(frame)) {
        result.error = QStringLiteral("invalid AX.25 address or frame fields");
        return result;
    }

    const std::vector<uint8_t> frameBytes = lm::ax25::encode_frame(packet);
    const std::vector<uint8_t> bits = lm::ax25::encode_bitstream(
        frameBytes, 0, result.preambleFlags, kTxPostambleFlags);
    result.frameBytes = static_cast<int>(frameBytes.size());
    renderBitsToResult(bits, cfg, result);
    result.ok = true;
    logTxSummary(result, QStringLiteral("text"));
    return result;
}

Ax25TransmitResult AetherAx25LibmodemShim::buildTransmitAudio(
    const QString& text,
    const QString& defaultSource,
    const QString& defaultDestination) const
{
    return ax25BuildTransmitAudio(m_impl->config, text, defaultSource, defaultDestination);
}

Ax25TransmitResult ax25BuildTransmitAudioFromFrame(
    const Ax25DemodConfig& cfg,
    const QByteArray& ax25NoFcs)
{
    Ax25TransmitResult result;
    if (!initTxResult(cfg, result)) {
        return result;
    }

    if (ax25NoFcs.size() < 15) {
        result.error = QStringLiteral("KISS frame too short: %1 bytes (need >= 15)")
            .arg(ax25NoFcs.size());
        return result;
    }

    std::vector<uint8_t> frameBytes(
        reinterpret_cast<const uint8_t*>(ax25NoFcs.constData()),
        reinterpret_cast<const uint8_t*>(ax25NoFcs.constData()) + ax25NoFcs.size());
    const std::array<uint8_t, 2> crc = lm::ax25::compute_crc(frameBytes.begin(), frameBytes.end());
    frameBytes.push_back(crc[0]);
    frameBytes.push_back(crc[1]);

    const std::vector<uint8_t> bits = lm::ax25::encode_bitstream(
        frameBytes, 0, result.preambleFlags, kTxPostambleFlags);
    result.frameBytes = static_cast<int>(frameBytes.size());
    result.frame = transmitFrameFromBytes(ax25NoFcs);
    renderBitsToResult(bits, cfg, result);
    result.ok = true;
    logTxSummary(result, QStringLiteral("kiss"));
    return result;
}

Ax25TransmitResult AetherAx25LibmodemShim::buildTransmitAudioFromFrame(
    const QByteArray& ax25NoFcs) const
{
    return ax25BuildTransmitAudioFromFrame(m_impl->config, ax25NoFcs);
}

Ax25DecoderDiagnostics AetherAx25LibmodemShim::diagnosticsSnapshot() const
{
    return m_impl->makeDiagnostics(m_impl->config.sampleRate);
}

QString AetherAx25LibmodemShim::demodDescription() const
{
    return ax25DemodDescription(m_impl->config);
}

void AetherAx25LibmodemShim::feedAudio(const QByteArray& monoFloat32Pcm, int sampleRate)
{
    const int sampleCount = monoFloat32Pcm.size() / static_cast<int>(sizeof(float));
    const auto* samples = reinterpret_cast<const float*>(monoFloat32Pcm.constData());
    const QVector<Ax25DecodedFrame> frames = processMonoFloat(samples, sampleCount, sampleRate);
    for (const auto& frame : frames) {
        qCInfo(lcAx25).noquote()
            << QStringLiteral("decoded AX.25 frame baud=%1 conf=%2 SRC=%3 DST=%4 VIA=%5 UI=%6 pid=%7 phase=%8 payload=%9")
                .arg(m_impl->config.baud)
                .arg(frame.confidenceOrQuality, 0, 'f', 2)
                .arg(frame.source,
                     frame.destination,
                     frame.path.join(QStringLiteral(",")),
                     frame.isUiFrame ? QStringLiteral("yes") : QStringLiteral("no"),
                     QStringLiteral("%1").arg(frame.pid, 2, 16, QLatin1Char('0')).toUpper(),
                     QString::number(frame.decodePhaseOffsetSamples),
                     frame.payloadText.isEmpty() ? frame.payloadHex : frame.payloadText);
        emit frameDecoded(frame);
    }
    if (auto diagnostics = m_impl->takeDiagnosticsIfReady(sampleRate)) {
        if (m_impl->diagnosticsLoggingEnabled) {
            qCDebug(lcAx25).nospace()
                << "baud=" << m_impl->config.baud
                << " sr=" << diagnostics->sampleRate
                << " rms=" << QString::number(diagnostics->rmsDbfs, 'f', 1) << "dBFS"
                << " peak=" << QString::number(diagnostics->peakDbfs, 'f', 1) << "dBFS"
                << " clip=" << QString::number(diagnostics->clippedPercent, 'f', 2) << "%"
                << " tone" << QString::number(diagnostics->markToneHz, 'f', 0)
                << "=" << QString::number(diagnostics->markToneDbfs, 'f', 1) << "dBFS"
                << " tone" << QString::number(diagnostics->spaceToneHz, 'f', 0)
                << "=" << QString::number(diagnostics->spaceToneDbfs, 'f', 1) << "dBFS"
                << " dTone=" << QString::number(diagnostics->markMinusSpaceDb, 'f', 1) << "dB"
                << " gate=" << (diagnostics->receiveGateOpen ? "open" : "idle")
                << " gateRms=" << QString::number(diagnostics->receiveGateRmsDbfs, 'f', 1) << "dBFS"
                << " gateFloor=" << QString::number(diagnostics->receiveGateFloorDbfs, 'f', 1) << "dBFS"
                << " gateResets=" << diagnostics->receiveGateResets
                << " lanes=" << diagnostics->decodeLanes
                << " symbols=" << diagnostics->demodSymbols
                << " conf=" << QString::number(diagnostics->averageConfidence, 'f', 2)
                << " ones=" << QString::number(diagnostics->onesPercent, 'f', 1) << "%"
                << " state="
                << (diagnostics->inFrame ? "frame" : diagnostics->inPreamble ? "preamble" : "search")
                << " bits=" << diagnostics->currentFrameBits
                << " starts=" << diagnostics->hdlcFrameStarts
                << " hdlc=" << diagnostics->hdlcFrameCandidates
                << " ax25=" << diagnostics->plausibleAx25Candidates
                << " ok=" << diagnostics->framesAccepted
                << " reject=" << diagnostics->decodeRejected
                << " short=" << diagnostics->rejectTooShort
                << " badFcs=" << diagnostics->rejectBadFcs
                << " malformed=" << diagnostics->rejectMalformed
                << " lastReject=" << diagnostics->lastRejectReason
                << " lastBytes=" << diagnostics->lastRejectFrameBytes
                << " lastBits=" << diagnostics->lastRejectFrameBits
                << " lastFcs="
                << diagnostics->lastRejectActualFcs << "/" << diagnostics->lastRejectExpectedFcs
                << " lastHead=" << diagnostics->lastRejectPreviewHex;
        }
        emit diagnosticsUpdated(*diagnostics);
    }
    if (!frames.isEmpty()) {
        emit statusChanged();
    }
}

} // namespace AetherSDR
