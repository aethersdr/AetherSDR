#include "core/tnc/AetherAx25LibmodemShim.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25AudioCapture.h"
#include "core/tnc/KissFraming.h"
#include "core/Resampler.h"

#include "bitstream.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QStringList>
#include <QTemporaryDir>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <random>
#include <vector>

using namespace AetherSDR;
namespace lm = aether_libmodem_core;

namespace {

int g_failed = 0;
constexpr double kPi = 3.14159265358979323846;

struct ReplayAudio {
    std::vector<float> samples;
    int sampleRate{0};
};

void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok)
        ++g_failed;
}

QVector<quint8> toQtBits(const std::vector<uint8_t>& bits)
{
    QVector<quint8> out;
    out.reserve(static_cast<qsizetype>(bits.size()));
    for (uint8_t bit : bits)
        out.append(bit ? 1 : 0);
    return out;
}

lm::packet knownPacket()
{
    return lm::packet("N0CALL-9", "APRS",
                      {"WIDE1-1", "WIDE2-1"},
                      "hello world");
}

lm::packet fixedAprsTestPacket()
{
    return lm::packet("KI6BCJ-1", "APDW18",
                      {},
                      "!3644.00N\\11947.00W-KI6BCJ HF APRS test via Direwolf 300 baud");
}

lm::packet fixedVhf1200AprsTestPacket()
{
    return lm::packet("KK7GWY-9", "APDW18",
                      {"WIDE1-1", "WIDE2-1"},
                      "!4742.00N/12217.00W>2m APRS via AetherModem 1200 baud");
}

QByteArray sinePcm(int sampleRate, double frequencyHz, double amplitude)
{
    QByteArray pcm;
    pcm.resize(sampleRate * static_cast<int>(sizeof(float)));
    auto* samples = reinterpret_cast<float*>(pcm.data());
    for (int i = 0; i < sampleRate; ++i) {
        samples[i] = static_cast<float>(
            amplitude * std::sin(2.0 * kPi * frequencyHz * static_cast<double>(i)
                                 / static_cast<double>(sampleRate)));
    }
    return pcm;
}

std::vector<float> afskPcmFromBits(const std::vector<uint8_t>& bits,
                                   const Ax25DemodConfig& config,
                                   double amplitude = 0.5)
{
    const int samplesPerSymbol = config.sampleRate / config.baud;
    std::vector<float> samples;
    samples.reserve(bits.size() * static_cast<size_t>(samplesPerSymbol));

    double phase = 0.0;
    for (uint8_t bit : bits) {
        const double frequency = bit ? config.markHz : config.spaceHz;
        const double phaseStep = 2.0 * kPi * frequency / static_cast<double>(config.sampleRate);
        for (int i = 0; i < samplesPerSymbol; ++i) {
            samples.push_back(static_cast<float>(amplitude * std::sin(phase)));
            phase += phaseStep;
            if (phase >= 2.0 * kPi)
                phase -= 2.0 * kPi;
        }
    }
    return samples;
}

std::vector<float> monoFromStereoFloat32(const QByteArray& pcm)
{
    const auto* src = reinterpret_cast<const float*>(pcm.constData());
    const int samples = pcm.size() / static_cast<int>(sizeof(float));
    const int frames = samples / 2;
    std::vector<float> mono;
    mono.reserve(static_cast<size_t>(frames));
    for (int i = 0; i < frames; ++i)
        mono.push_back((src[i * 2] + src[i * 2 + 1]) * 0.5f);
    return mono;
}

quint16 readLe16(const char* bytes)
{
    return static_cast<quint16>(static_cast<unsigned char>(bytes[0]))
        | (static_cast<quint16>(static_cast<unsigned char>(bytes[1])) << 8);
}

quint32 readLe32(const char* bytes)
{
    return static_cast<quint32>(static_cast<unsigned char>(bytes[0]))
        | (static_cast<quint32>(static_cast<unsigned char>(bytes[1])) << 8)
        | (static_cast<quint32>(static_cast<unsigned char>(bytes[2])) << 16)
        | (static_cast<quint32>(static_cast<unsigned char>(bytes[3])) << 24);
}

bool loadMonoFloatWav(const QString& path, ReplayAudio& audio, QString& error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = QStringLiteral("cannot open %1").arg(path);
        return false;
    }

    const QByteArray bytes = file.readAll();
    if (bytes.size() < 44
        || bytes.mid(0, 4) != QByteArrayLiteral("RIFF")
        || bytes.mid(8, 4) != QByteArrayLiteral("WAVE")) {
        error = QStringLiteral("not a RIFF/WAVE file");
        return false;
    }

    quint16 format = 0;
    quint16 channels = 0;
    quint16 bitsPerSample = 0;
    int sampleRate = 0;
    const char* data = nullptr;
    qsizetype dataBytes = 0;

    qsizetype pos = 12;
    while (pos + 8 <= bytes.size()) {
        const QByteArray chunkId = bytes.mid(pos, 4);
        const quint32 chunkBytes = readLe32(bytes.constData() + pos + 4);
        pos += 8;
        if (pos + static_cast<qsizetype>(chunkBytes) > bytes.size()) {
            error = QStringLiteral("truncated WAVE chunk");
            return false;
        }

        if (chunkId == QByteArrayLiteral("fmt ")) {
            if (chunkBytes < 16) {
                error = QStringLiteral("short fmt chunk");
                return false;
            }
            const char* fmt = bytes.constData() + pos;
            format = readLe16(fmt);
            channels = readLe16(fmt + 2);
            sampleRate = static_cast<int>(readLe32(fmt + 4));
            bitsPerSample = readLe16(fmt + 14);
        } else if (chunkId == QByteArrayLiteral("data")) {
            data = bytes.constData() + pos;
            dataBytes = static_cast<qsizetype>(chunkBytes);
        }

        pos += static_cast<qsizetype>(chunkBytes);
        if (chunkBytes & 1u)
            ++pos;
    }

    if (format != 3 || channels != 1 || bitsPerSample != 32) {
        error = QStringLiteral("expected mono IEEE-float 32-bit WAV, got format=%1 channels=%2 bits=%3")
            .arg(format)
            .arg(channels)
            .arg(bitsPerSample);
        return false;
    }
    if (!data || dataBytes <= 0 || dataBytes % static_cast<qsizetype>(sizeof(float)) != 0) {
        error = QStringLiteral("missing or invalid data chunk");
        return false;
    }

    audio.sampleRate = sampleRate;
    audio.samples.resize(static_cast<size_t>(dataBytes / static_cast<qsizetype>(sizeof(float))));
    std::memcpy(audio.samples.data(), data, static_cast<size_t>(dataBytes));
    return true;
}

void printReplayDiagnostics(const char* label,
                            const Ax25DecoderDiagnostics& diagnostics,
                            qsizetype frameCount)
{
    std::printf(
        "%s: frames=%lld rms=%.1f dBFS peak=%.1f dBFS clip=%.2f%% "
        "tone%.0f=%.1f dBFS tone%.0f=%.1f dBFS dTone=%.1f dB "
        "gate=%s gateRms=%.1f dBFS gateFloor=%.1f dBFS gateResets=%llu "
        "lanes=%d symbols=%d conf=%.2f ones=%.1f%% starts=%llu hdlc=%llu ax25=%llu ok=%llu reject=%llu "
        "short=%llu badFcs=%llu malformed=%llu last=%s bytes=%d bits=%d fcs=%s/%s\n",
        label,
        static_cast<long long>(frameCount),
        diagnostics.rmsDbfs,
        diagnostics.peakDbfs,
        diagnostics.clippedPercent,
        diagnostics.markToneHz,
        diagnostics.markToneDbfs,
        diagnostics.spaceToneHz,
        diagnostics.spaceToneDbfs,
        diagnostics.markMinusSpaceDb,
        diagnostics.receiveGateOpen ? "open" : "idle",
        diagnostics.receiveGateRmsDbfs,
        diagnostics.receiveGateFloorDbfs,
        static_cast<unsigned long long>(diagnostics.receiveGateResets),
        diagnostics.decodeLanes,
        diagnostics.demodSymbols,
        diagnostics.averageConfidence,
        diagnostics.onesPercent,
        static_cast<unsigned long long>(diagnostics.hdlcFrameStarts),
        static_cast<unsigned long long>(diagnostics.hdlcFrameCandidates),
        static_cast<unsigned long long>(diagnostics.plausibleAx25Candidates),
        static_cast<unsigned long long>(diagnostics.framesAccepted),
        static_cast<unsigned long long>(diagnostics.decodeRejected),
        static_cast<unsigned long long>(diagnostics.rejectTooShort),
        static_cast<unsigned long long>(diagnostics.rejectBadFcs),
        static_cast<unsigned long long>(diagnostics.rejectMalformed),
        qPrintable(diagnostics.lastRejectReason),
        diagnostics.lastRejectFrameBytes,
        diagnostics.lastRejectFrameBits,
        qPrintable(diagnostics.lastRejectActualFcs.isEmpty() ? QStringLiteral("-") : diagnostics.lastRejectActualFcs),
        qPrintable(diagnostics.lastRejectExpectedFcs.isEmpty() ? QStringLiteral("-") : diagnostics.lastRejectExpectedFcs));
}

int replayCapture(const QString& path)
{
    ReplayAudio audio;
    QString error;
    if (!loadMonoFloatWav(path, audio, error)) {
        std::fprintf(stderr, "Replay load failed: %s\n", qPrintable(error));
        return 2;
    }

    std::printf("Replaying %s: %zu mono float samples at %d Hz\n",
                qPrintable(path),
                audio.samples.size(),
                audio.sampleRate);

    // Sweep every profile and polarity so a single capture (e.g. a real 2m
    // APRS recording) is scored against HF 300 and VHF 1200 in one pass.
    for (Ax25ModemProfile profile : {Ax25ModemProfile::Hf300, Ax25ModemProfile::Vhf1200}) {
        for (Ax25TonePolarity polarity : {Ax25TonePolarity::Normal, Ax25TonePolarity::Inverted}) {
            AetherAx25LibmodemShim shim;
            shim.configure(ax25DemodConfigForProfile(profile, polarity));
            QVector<Ax25DecodedFrame> frames;
            QVector<double> frameTimesSeconds;
            constexpr int chunkSamples = 1024;
            for (size_t offset = 0; offset < audio.samples.size(); offset += chunkSamples) {
                const int count = static_cast<int>(
                    std::min<size_t>(chunkSamples, audio.samples.size() - offset));
                const auto chunkFrames = shim.processMonoFloat(audio.samples.data() + offset,
                                                               count,
                                                               audio.sampleRate);
                frames += chunkFrames;
                for (qsizetype i = 0; i < chunkFrames.size(); ++i) {
                    frameTimesSeconds.append(
                        static_cast<double>(offset + static_cast<size_t>(count))
                        / static_cast<double>(audio.sampleRate));
                }
            }
            const auto diagnostics = shim.diagnosticsSnapshot();
            const QString label = QStringLiteral("%1 %2")
                .arg(ax25ModemProfileName(profile),
                     polarity == Ax25TonePolarity::Normal
                         ? QStringLiteral("Normal")
                         : QStringLiteral("Reverse"));
            printReplayDiagnostics(qPrintable(label),
                                   diagnostics,
                                   frames.size());
            for (qsizetype i = 0; i < frames.size(); ++i) {
                const auto& frame = frames.at(i);
                std::printf("  %.1fs phase=%d %s > %s%s  %s\n",
                            frameTimesSeconds.value(i, 0.0),
                            frame.decodePhaseOffsetSamples,
                            qPrintable(frame.source),
                            qPrintable(frame.destination),
                            qPrintable(frame.path.isEmpty()
                                ? QString()
                                : QStringLiteral(",") + frame.path.join(QStringLiteral(","))),
                            qPrintable(frame.payloadText.isEmpty() ? frame.payloadHex : frame.payloadText));
            }
        }
    }

    return 0;
}

void testConstructsWithHf300Config()
{
    AetherAx25LibmodemShim shim;
    const auto cfg = shim.config();
    report("default profile is HF 300", cfg.profile == Ax25ModemProfile::Hf300);
    report("default sample rate", cfg.sampleRate == 24000);
    report("default baud", cfg.baud == 300);
    report("default tones", cfg.markHz == 1600.0 && cfg.spaceHz == 1800.0);
    report("HF profile uses multi-offset + multi-slicer bank",
           shim.diagnosticsSnapshot().decodeLanes == ax25DemodLaneCount(cfg)
           && shim.diagnosticsSnapshot().decodeLanes == 70);
}

void testVhf1200ProfileConfig()
{
    AetherAx25LibmodemShim shim;
    shim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200));
    const auto cfg = shim.config();
    report("VHF profile is retained", cfg.profile == Ax25ModemProfile::Vhf1200);
    report("VHF sample rate", cfg.sampleRate == 24000);
    report("VHF baud", cfg.baud == 1200);
    report("VHF tones", cfg.markHz == 1200.0 && cfg.spaceHz == 2200.0);
    // Default VhfMode::APlus uses shared-frontend multi-profile slicer banks.
    report("VHF profile default APlus lane count matches config",
           shim.diagnosticsSnapshot().decodeLanes == ax25DemodLaneCount(cfg)
           && shim.diagnosticsSnapshot().decodeLanes == 27);
    report("VHF description names profile", shim.demodDescription().contains(QStringLiteral("1200 baud VHF")));
}

void testKnownGoodBitstreamDecodes()
{
    AetherAx25LibmodemShim shim;
    lm::ax25_bitstream_converter converter;
    const auto bits = converter.encode(knownPacket(), 6, 2);
    const auto frames = shim.processRecoveredBitsForTest(toQtBits(bits));
    const auto diagnostics = shim.diagnosticsSnapshot();

    report("known-good AX.25 bitstream emits one frame", frames.size() == 1);
    report("known-good AX.25 bitstream records one HDLC start", diagnostics.hdlcFrameStarts == 1);
    report("known-good AX.25 bitstream records one HDLC candidate", diagnostics.hdlcFrameCandidates == 1);
    report("known-good AX.25 bitstream records one AX.25-like candidate", diagnostics.plausibleAx25Candidates == 1);
    if (frames.isEmpty())
        return;
    const auto& frame = frames.first();
    report("decoded source", frame.source == QStringLiteral("N0CALL-9"));
    report("decoded destination", frame.destination == QStringLiteral("APRS"));
    report("decoded path", frame.path == QStringList({QStringLiteral("WIDE1-1"), QStringLiteral("WIDE2-1")}));
    report("decoded UI frame", frame.isUiFrame && frame.control == 0x03 && frame.pid == 0xf0);
    report("decoded payload", frame.payloadText == QStringLiteral("hello world"));
    report("decoded FCS accepted", frame.fcsOk);
}

void testSyntheticHf300AfskLoopbackDecodes()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Hf300);

    AetherAx25LibmodemShim shim;
    shim.configure(cfg);

    const auto frameBytes = lm::ax25::encode_frame(fixedAprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 80, 8);
    const auto audio = afskPcmFromBits(bits, cfg);
    const auto frames = shim.processMonoFloat(audio.data(),
                                              static_cast<int>(audio.size()),
                                              cfg.sampleRate);
    const auto diagnostics = shim.diagnosticsSnapshot();

    report("synthetic 300 baud AFSK loopback emits one frame", frames.size() == 1);
    report("synthetic 300 baud AFSK loopback has no clipping", diagnostics.clippedPercent == 0.0);
    report("synthetic 300 baud AFSK loopback produced symbols", diagnostics.demodSymbols > 0);
    if (frames.isEmpty())
        return;

    const auto& frame = frames.first();
    report("synthetic loopback source", frame.source == QStringLiteral("KI6BCJ-1"));
    report("synthetic loopback destination", frame.destination == QStringLiteral("APDW18"));
    report("synthetic loopback has no path", frame.path.isEmpty());
    report("synthetic loopback UI frame", frame.isUiFrame && frame.control == 0x03 && frame.pid == 0xf0);
    report("synthetic loopback payload",
           frame.payloadText == QStringLiteral("!3644.00N\\11947.00W-KI6BCJ HF APRS test via Direwolf 300 baud"));
}

void testSyntheticVhf1200AfskLoopbackDecodes()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);

    AetherAx25LibmodemShim shim;
    shim.configure(cfg);

    const auto frameBytes = lm::ax25::encode_frame(fixedVhf1200AprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 80, 8);
    const auto audio = afskPcmFromBits(bits, cfg);
    const auto frames = shim.processMonoFloat(audio.data(),
                                              static_cast<int>(audio.size()),
                                              cfg.sampleRate);
    const auto diagnostics = shim.diagnosticsSnapshot();

    report("synthetic 1200 baud AFSK loopback emits one frame", frames.size() == 1);
    report("synthetic 1200 baud AFSK loopback runs the decode bank", diagnostics.decodeLanes > 1);
    report("synthetic 1200 baud AFSK loopback produced symbols", diagnostics.demodSymbols > 0);
    report("synthetic 1200 baud AFSK loopback has no clipping", diagnostics.clippedPercent == 0.0);
    if (frames.isEmpty())
        return;

    const auto& frame = frames.first();
    report("synthetic 1200 loopback source", frame.source == QStringLiteral("KK7GWY-9"));
    report("synthetic 1200 loopback destination", frame.destination == QStringLiteral("APDW18"));
    report("synthetic 1200 loopback path",
           frame.path == QStringList({QStringLiteral("WIDE1-1"), QStringLiteral("WIDE2-1")}));
    report("synthetic 1200 loopback UI frame", frame.isUiFrame && frame.control == 0x03 && frame.pid == 0xf0);
    report("synthetic 1200 loopback payload",
           frame.payloadText == QStringLiteral("!4742.00N/12217.00W>2m APRS via AetherModem 1200 baud"));
}

// A connect request (SABM) is the SHORTEST possible AX.25 frame: dest(7) +
// src(7) + control(1) = 15 bytes, no PID/info, = 17 bytes with FCS. That is the
// worst case for the decoder's minimum-length gate, and it is exactly what a TNC
// sends to open a PMS session.
//
// Regression guard: the bitstream decoder previously rejected frames < 18 bytes,
// which silently dropped every no-PID U-frame (SABM/DISC/UA/DM) at exactly 17 —
// so a PMS/BBS could never be reached in connected mode even with perfect audio.
// The gate is now < 17. This test fails if that off-by-one ever returns.
void testSabmConnectFrameLoopbackDecodes()
{
    using AetherSDR::ax25::Address;
    using AetherSDR::ax25::Frame;
    using AetherSDR::ax25::FrameType;

    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    AetherAx25LibmodemShim shim;
    shim.configure(cfg);

    const Address dest{QStringLiteral("KI6BCJ"), 10, false, false};
    const Address src{QStringLiteral("KI6BCJ"), 7, false, false};
    const Frame sabm = Frame::makeU(dest, src, FrameType::SABM,
                                    /*pollFinal=*/true, /*command=*/true);
    const QByteArray sabmNoFcs = sabm.encode();
    report("SABM encodes to the minimum 15-byte frame", sabmNoFcs.size() == 15);

    const auto tx = shim.buildTransmitAudioFromFrame(sabmNoFcs);
    report("SABM TX builds audio", tx.ok && !tx.stereoFloat32Pcm.isEmpty());
    if (!tx.ok)
        return;

    // One-shot feed, same as the other synthetic loopback tests — the SABM now
    // decodes directly once the < 17 length gate is correct.
    const auto monoTx = monoFromStereoFloat32(tx.stereoFloat32Pcm);
    const auto frames = shim.processMonoFloat(monoTx.data(),
                                              static_cast<int>(monoTx.size()),
                                              cfg.sampleRate);
    report("SABM loopback emits one frame", frames.size() == 1);
    if (frames.isEmpty())
        return;
    const auto& frame = frames.first();
    report("SABM loopback FCS accepted", frame.fcsOk);
    report("SABM loopback is not a UI frame", !frame.isUiFrame);
    // Control 0x2F (SABM) with the poll bit (0x10) set = 0x3F.
    report("SABM loopback control byte is SABM+P", frame.control == 0x3F);
    report("SABM loopback destination", frame.destination == QStringLiteral("KI6BCJ-10"));
    report("SABM loopback source", frame.source == QStringLiteral("KI6BCJ-7"));

    // And confirm our own decoder parses the recovered on-air bytes back to a
    // SABM, i.e. the full path a caller's connect takes into the PMS data link.
    const auto parsed = Frame::decode(frame.ax25FrameNoFcs);
    report("SABM loopback re-parses as a Frame", parsed.has_value());
    if (parsed)
        report("SABM loopback parses as FrameType::SABM", parsed->type == FrameType::SABM);
}

void testChunkedVhf1200ReplayDecodes()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    const auto frameBytes = lm::ax25::encode_frame(fixedVhf1200AprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 80, 8);
    const auto packetAudio = afskPcmFromBits(bits, cfg);

    // Near-silent lead-in so the receive gate has a floor to open against, then
    // the burst, fed in 1024-sample chunks exactly like the live RX audio tap.
    std::vector<float> audio(static_cast<size_t>(cfg.sampleRate), 0.002f);
    audio.insert(audio.end(), packetAudio.begin(), packetAudio.end());

    AetherAx25LibmodemShim shim;
    shim.configure(cfg);

    QVector<Ax25DecodedFrame> frames;
    constexpr int chunkSamples = 1024;
    for (size_t offset = 0; offset < audio.size(); offset += chunkSamples) {
        const int count = static_cast<int>(
            std::min<size_t>(chunkSamples, audio.size() - offset));
        frames += shim.processMonoFloat(audio.data() + offset, count, cfg.sampleRate);
    }

    const auto diagnostics = shim.diagnosticsSnapshot();
    report("chunked 1200 replay receive gate opened", diagnostics.receiveGateResets > 0);
    report("chunked 1200 replay emits one frame", frames.size() == 1);
    if (frames.isEmpty())
        return;
    report("chunked 1200 replay source", frames.first().source == QStringLiteral("KK7GWY-9"));
    report("chunked 1200 replay path",
           frames.first().path == QStringList({QStringLiteral("WIDE1-1"), QStringLiteral("WIDE2-1")}));
    report("chunked 1200 replay payload",
           frames.first().payloadText == QStringLiteral("!4742.00N/12217.00W>2m APRS via AetherModem 1200 baud"));
}

void testTransmitRawPayloadBuildsLoopbackAudio()
{
    AetherAx25LibmodemShim txShim;
    txShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Hf300));

    const Ax25TransmitResult tx = txShim.buildTransmitAudio(
        QStringLiteral("hello from AetherModem"),
        QStringLiteral("N0CALL-9"));
    report("TX raw payload packetizes", tx.ok);
    if (!tx.ok)
        return;
    report("TX raw source", tx.frame.source == QStringLiteral("N0CALL-9"));
    report("TX raw destination defaults APRS", tx.frame.destination == QStringLiteral("APRS"));
    report("TX raw payload preserved", tx.frame.payloadText == QStringLiteral("hello from AetherModem"));
    report("TX raw stereo PCM generated", !tx.stereoFloat32Pcm.isEmpty() && tx.audioFrames > 0);
    report("TX raw audio padded to VITA packet frames", (tx.audioFrames % tx.vitaPacketFrames) == 0);
    report("TX raw waveform has sane level", tx.peakDbfs < -6.0 && tx.peakDbfs > -12.0);

    const std::vector<float> mono = monoFromStereoFloat32(tx.stereoFloat32Pcm);
    AetherAx25LibmodemShim rxShim;
    rxShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Hf300));
    const auto frames = rxShim.processMonoFloat(mono.data(),
                                                static_cast<int>(mono.size()),
                                                tx.sampleRate);
    report("TX raw loopback decodes", frames.size() == 1);
    if (frames.isEmpty())
        return;
    report("TX raw loopback source", frames.first().source == QStringLiteral("N0CALL-9"));
    report("TX raw loopback payload", frames.first().payloadText == QStringLiteral("hello from AetherModem"));
}

void testTransmitMonitorSyntaxBuildsLoopbackAudio()
{
    AetherAx25LibmodemShim txShim;
    txShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Hf300));

    const Ax25TransmitResult tx = txShim.buildTransmitAudio(
        QStringLiteral("KI6BCJ-1>APDW18,WIDE1-1:!3644.00N\\11947.00W-Test TX"),
        QStringLiteral("N0CALL"));
    report("TX monitor syntax packetizes", tx.ok);
    if (!tx.ok)
        return;
    report("TX monitor source", tx.frame.source == QStringLiteral("KI6BCJ-1"));
    report("TX monitor destination", tx.frame.destination == QStringLiteral("APDW18"));
    report("TX monitor path", tx.frame.path == QStringList({QStringLiteral("WIDE1-1")}));

    const std::vector<float> mono = monoFromStereoFloat32(tx.stereoFloat32Pcm);
    AetherAx25LibmodemShim rxShim;
    rxShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Hf300));
    const auto frames = rxShim.processMonoFloat(mono.data(),
                                                static_cast<int>(mono.size()),
                                                tx.sampleRate);
    report("TX monitor loopback decodes", frames.size() == 1);
    if (frames.isEmpty())
        return;
    report("TX monitor loopback destination", frames.first().destination == QStringLiteral("APDW18"));
    report("TX monitor loopback path", frames.first().path == QStringList({QStringLiteral("WIDE1-1")}));
    report("TX monitor loopback payload", frames.first().payloadText == QStringLiteral("!3644.00N\\11947.00W-Test TX"));
}

void testTransmitVhf1200LoopbackDecodes()
{
    AetherAx25LibmodemShim txShim;
    txShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200));

    const Ax25TransmitResult tx = txShim.buildTransmitAudio(
        QStringLiteral("KK7GWY-9>APDW18,WIDE1-1:!4742.00N/12217.00W>2m APRS TX"),
        QStringLiteral("KK7GWY"));
    report("VHF 1200 TX packetizes", tx.ok);
    if (!tx.ok)
        return;
    report("VHF 1200 TX reports 1200 baud", tx.baud == 1200);
    report("VHF 1200 TX uses Bell 202 tones", tx.markHz == 1200.0 && tx.spaceHz == 2200.0);
    report("VHF 1200 TX stereo PCM generated", !tx.stereoFloat32Pcm.isEmpty() && tx.audioFrames > 0);
    report("VHF 1200 TX padded to VITA packet frames", (tx.audioFrames % tx.vitaPacketFrames) == 0);
    report("VHF 1200 TX waveform has sane level", tx.peakDbfs < -6.0 && tx.peakDbfs > -12.0);

    // TXDELAY optimization: VHF 1200 emits a shorter preamble than HF 300.
    AetherAx25LibmodemShim hfShim;
    hfShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Hf300));
    const Ax25TransmitResult hfTx = hfShim.buildTransmitAudio(
        QStringLiteral("hello"), QStringLiteral("KK7GWY"));
    report("VHF 1200 TX uses a shorter preamble than HF 300",
           hfTx.ok && tx.preambleFlags > 0 && tx.preambleFlags < hfTx.preambleFlags);

    const std::vector<float> mono = monoFromStereoFloat32(tx.stereoFloat32Pcm);
    AetherAx25LibmodemShim rxShim;
    rxShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200));
    const auto frames = rxShim.processMonoFloat(mono.data(),
                                                static_cast<int>(mono.size()),
                                                tx.sampleRate);
    report("VHF 1200 TX loopback decodes", frames.size() == 1);
    if (frames.isEmpty())
        return;
    report("VHF 1200 TX loopback source", frames.first().source == QStringLiteral("KK7GWY-9"));
    report("VHF 1200 TX loopback destination", frames.first().destination == QStringLiteral("APDW18"));
    report("VHF 1200 TX loopback path",
           frames.first().path == QStringList({QStringLiteral("WIDE1-1")}));
    report("VHF 1200 TX loopback payload",
           frames.first().payloadText == QStringLiteral("!4742.00N/12217.00W>2m APRS TX"));
}

void testIcomResamplerTailDrainPreservesVhfPacket()
{
    const Ax25DemodConfig config =
        ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    AetherAx25LibmodemShim txShim;
    txShim.configure(config);
    const Ax25TransmitResult tx = txShim.buildTransmitAudio(
        QStringLiteral("KI6BCJ>APZATH,WIDE1-1:=3651.25N/11952.50W-AetherSDR"),
        QStringLiteral("KI6BCJ"));
    report("Icom tail-drain test packetizes", tx.ok);
    if (!tx.ok) {
        return;
    }

    // Mirror AudioEngine's host-route int16 conversion and IcomCivBackend's
    // stereo downmix before the 24->48 kHz radio conversion.
    const auto* stereo = reinterpret_cast<const float*>(
        tx.stereoFloat32Pcm.constData());
    std::vector<float> mono;
    mono.reserve(static_cast<std::size_t>(tx.audioFrames));
    for (int frame = 0; frame < tx.audioFrames; ++frame) {
        const auto toInt16 = [](float value) {
            const float finite = std::isfinite(value) ? value : 0.0f;
            return static_cast<qint16>(
                std::clamp(finite * 32768.0f, -32768.0f, 32767.0f));
        };
        const qint16 left = toInt16(stereo[frame * 2]);
        const qint16 right = toInt16(stereo[frame * 2 + 1]);
        mono.push_back((left + right) * 0.5f / 32768.0f);
    }

    Resampler upsampler(config.sampleRate, 48000, 4096);
    QByteArray radioPcm;
    constexpr int kChunkFrames = 480;
    for (std::size_t offset = 0; offset < mono.size(); offset += kChunkFrames) {
        const int count = static_cast<int>(std::min<std::size_t>(
            kChunkFrames, mono.size() - offset));
        radioPcm.append(upsampler.process(mono.data() + offset, count));
    }
    const int withoutDrainSamples =
        radioPcm.size() / static_cast<int>(sizeof(float));
    const QByteArray tail = upsampler.drain();
    radioPcm.append(tail);
    report("Icom resampler exposes a finite-stream tail", !tail.isEmpty());
    report("Icom resampler tail covers its group delay",
           tail.size() / static_cast<int>(sizeof(float))
               >= upsampler.groupDelayInputFrames());

    // The radio path is an exact 2x conversion. Selecting each input-aligned
    // phase brings the captured 48 kHz stream back to the decoder's 24 kHz
    // contract without introducing another stateful filter or another tail.
    const auto* radioSamples = reinterpret_cast<const float*>(radioPcm.constData());
    const int radioSamplesCount =
        radioPcm.size() / static_cast<int>(sizeof(float));
    std::vector<float> replay;
    replay.reserve(static_cast<std::size_t>(radioSamplesCount / 2));
    for (int index = 0; index + 1 < radioSamplesCount; index += 2) {
        replay.push_back(radioSamples[index]);
    }

    AetherAx25LibmodemShim rxShim;
    rxShim.configure(config);
    const QVector<Ax25DecodedFrame> frames = rxShim.processMonoFloat(
        replay.data(), static_cast<int>(replay.size()), config.sampleRate);
    report("Icom resampler tail drain preserves one VHF AX.25 frame",
           frames.size() == 1);
    if (!frames.isEmpty()) {
        report("Icom tail-drain frame FCS is valid", frames.first().fcsOk);
        report("Icom tail-drain APRS payload is intact",
               frames.first().payloadText
                   == QStringLiteral("=3651.25N/11952.50W-AetherSDR"));
    }

    // Pin the failure mode that motivated the API: the undrained finite output
    // is shorter by the converter's delayed tail — and that missing tail is
    // the FCS and postamble, so the undrained stream must NOT decode. Without
    // this second half the test would pass against a drain() that returned
    // any non-empty buffer.
    report("undrained Icom output is shorter than finalized output",
           withoutDrainSamples < radioSamplesCount);
    std::vector<float> undrainedReplay;
    undrainedReplay.reserve(static_cast<std::size_t>(withoutDrainSamples / 2));
    for (int index = 0; index + 1 < withoutDrainSamples; index += 2) {
        undrainedReplay.push_back(radioSamples[index]);
    }
    AetherAx25LibmodemShim undrainedShim;
    undrainedShim.configure(config);
    const QVector<Ax25DecodedFrame> undrainedFrames = undrainedShim.processMonoFloat(
        undrainedReplay.data(), static_cast<int>(undrainedReplay.size()),
        config.sampleRate);
    report("the undrained Icom output loses the AX.25 frame (missing FCS/postamble)",
           undrainedFrames.isEmpty());
}

void testKissFramingRoundTrip()
{
    namespace k = AetherSDR::kiss;

    // Payload deliberately contains FEND (0xC0) and FESC (0xDB) so escaping runs.
    QByteArray ax25;
    ax25.append(static_cast<char>(0xC0));
    ax25.append(static_cast<char>(0x01));
    ax25.append(static_cast<char>(0xDB));
    ax25.append("HELLO");

    const QByteArray framed = k::encodeDataFrame(ax25);
    report("KISS frame is delimited by FEND",
           !framed.isEmpty()
           && static_cast<quint8>(framed.front()) == k::kFend
           && static_cast<quint8>(framed.back()) == k::kFend);
    report("KISS framing escaped the special bytes", framed.size() > ax25.size() + 3);

    k::Decoder decoder;
    const QVector<QByteArray> frames = decoder.feed(framed);
    report("KISS decoder yields exactly one frame", frames.size() == 1);
    if (!frames.isEmpty()) {
        quint8 port = 9;
        quint8 command = 9;
        QByteArray payload;
        k::splitTypeByte(frames.first(), port, command, payload);
        report("KISS decoded a data command on port 0", port == 0 && command == k::kCmdData);
        report("KISS payload round-trips through escape/unescape", payload == ax25);
    }

    // Feeding one byte at a time must reassemble identically (TCP can split).
    k::Decoder dripDecoder;
    QVector<QByteArray> dripFrames;
    for (int i = 0; i < framed.size(); ++i)
        dripFrames += dripDecoder.feed(framed.mid(i, 1));
    bool dripOk = dripFrames.size() == 1;
    if (dripOk) {
        quint8 p = 0;
        quint8 c = 0;
        QByteArray pl;
        k::splitTypeByte(dripFrames.first(), p, c, pl);
        dripOk = (pl == ax25);
    }
    report("KISS decoder reassembles across byte-split feeds", dripOk);
}

void testKissTxFromFrameLoopbackDecodes()
{
    AetherAx25LibmodemShim txShim;
    txShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200));

    // A KISS data frame carries a raw AX.25 frame with no FCS: encode a packet
    // and drop the trailing 2-byte FCS to simulate what a host app would send.
    const std::vector<uint8_t> frameWithFcs = lm::ax25::encode_frame(fixedVhf1200AprsTestPacket());
    const QByteArray ax25NoFcs(reinterpret_cast<const char*>(frameWithFcs.data()),
                               static_cast<qsizetype>(frameWithFcs.size() - 2));

    const Ax25TransmitResult tx = txShim.buildTransmitAudioFromFrame(ax25NoFcs);
    report("KISS TX-from-frame packetizes", tx.ok);
    if (!tx.ok)
        return;
    report("KISS TX-from-frame is 1200 baud", tx.baud == 1200);
    report("KISS TX-from-frame appended FCS", tx.frameBytes == ax25NoFcs.size() + 2);

    const std::vector<float> mono = monoFromStereoFloat32(tx.stereoFloat32Pcm);
    AetherAx25LibmodemShim rxShim;
    rxShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200));
    const auto frames = rxShim.processMonoFloat(mono.data(),
                                                static_cast<int>(mono.size()),
                                                tx.sampleRate);
    report("KISS TX-from-frame loopback decodes one frame", frames.size() == 1);
    if (frames.isEmpty())
        return;
    report("KISS TX loopback source", frames.first().source == QStringLiteral("KK7GWY-9"));
    report("KISS TX loopback payload",
           frames.first().payloadText
               == QStringLiteral("!4742.00N/12217.00W>2m APRS via AetherModem 1200 baud"));
    // RX raw-frame capture must round-trip back to exactly what we keyed.
    report("KISS RX raw frame bytes match the keyed frame",
           frames.first().ax25FrameNoFcs == ax25NoFcs);
}

void testMalformedTransmitMonitorSyntaxIsRejected()
{
    AetherAx25LibmodemShim txShim;
    txShim.configure(ax25DemodConfigForProfile(Ax25ModemProfile::Hf300));

    const Ax25TransmitResult tx = txShim.buildTransmitAudio(
        QStringLiteral("KI6BCJ-123>APDW18:bad source"),
        QStringLiteral("N0CALL"));
    report("malformed TX monitor syntax is rejected", !tx.ok);
    report("malformed TX monitor syntax reports error",
           tx.error.contains(QStringLiteral("invalid monitor syntax"))
           || tx.error.contains(QStringLiteral("invalid AX.25 address")));
    report("malformed TX monitor syntax emits no audio", tx.stereoFloat32Pcm.isEmpty());
}

void testChunkedSyntheticReplayUsesReceiveGate()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Hf300);
    const auto frameBytes = lm::ax25::encode_frame(fixedAprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 80, 8);
    const auto packetAudio = afskPcmFromBits(bits, cfg);

    std::vector<float> audio(static_cast<size_t>(cfg.sampleRate * 2), 0.002f);
    audio.insert(audio.end(), packetAudio.begin(), packetAudio.end());

    AetherAx25LibmodemShim shim;
    shim.configure(cfg);

    QVector<Ax25DecodedFrame> frames;
    constexpr int chunkSamples = 1024;
    for (size_t offset = 0; offset < audio.size(); offset += chunkSamples) {
        const int count = static_cast<int>(
            std::min<size_t>(chunkSamples, audio.size() - offset));
        frames += shim.processMonoFloat(audio.data() + offset, count, cfg.sampleRate);
    }

    const auto diagnostics = shim.diagnosticsSnapshot();
    report("chunked replay receive gate opened", diagnostics.receiveGateResets > 0);
    report("chunked replay emits one frame", frames.size() == 1);
    if (frames.isEmpty())
        return;
    report("chunked replay payload",
           frames.first().payloadText == QStringLiteral("!3644.00N\\11947.00W-KI6BCJ HF APRS test via Direwolf 300 baud"));
}

void testReplayWavLoaderFeedsShim()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Hf300);
    const auto frameBytes = lm::ax25::encode_frame(fixedAprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 80, 8);
    const auto audio = afskPcmFromBits(bits, cfg);

    QTemporaryDir directory;
    const bool opened = directory.isValid();
    report("temporary replay WAV directory created", opened);
    if (!opened)
        return;
    const QString path = directory.filePath(QStringLiteral("capture.wav"));

    const QByteArray pcm(reinterpret_cast<const char*>(audio.data()),
                         static_cast<qsizetype>(audio.size() * sizeof(float)));
    report("temporary replay WAV written",
           writeAx25Float32Wav(path, pcm, cfg.sampleRate, 1));

    ReplayAudio loaded;
    QString error;
    report("temporary replay WAV loaded", loadMonoFloatWav(path, loaded, error));
    report("temporary replay WAV sample rate", loaded.sampleRate == cfg.sampleRate);
    report("temporary replay WAV sample count", loaded.samples.size() == audio.size());

    AetherAx25LibmodemShim shim;
    shim.configure(cfg);
    const auto frames = shim.processMonoFloat(loaded.samples.data(),
                                              static_cast<int>(loaded.samples.size()),
                                              loaded.sampleRate);
    report("temporary replay WAV decodes", frames.size() == 1);
}

void testCaptureWriterSupportsTxStages()
{
    const QString captureId = QStringLiteral("20260828-201306Z");
    const QString generated = ax25AudioCapturePath(
        Ax25AudioCaptureStage::TxGenerated, captureId, 1);
    const QString postResample = ax25AudioCapturePath(
        Ax25AudioCaptureStage::TxIcomPostResample, captureId, 1);
    report("generated TX capture path is named by stage and packet",
           generated.endsWith(QStringLiteral(
               "/ax25-tx-generated-20260828-201306Z-001-float32.wav")));
    report("Icom TX capture path is named by stage and packet",
           postResample.endsWith(QStringLiteral(
               "/ax25-tx-icom-post-resample-20260828-201306Z-001-float32.wav")));
    report("capture path rejects unsafe identifier",
           ax25AudioCapturePath(Ax25AudioCaptureStage::TxGenerated,
                                QStringLiteral("../escape"), 1).isEmpty());
    report("TX capture path requires positive packet sequence",
           ax25AudioCapturePath(Ax25AudioCaptureStage::TxGenerated,
                                captureId, 0).isEmpty());

    QTemporaryDir directory;
    const bool opened = directory.isValid();
    report("temporary TX capture WAV directory created", opened);
    if (!opened) {
        return;
    }
    const QString path = directory.filePath(QStringLiteral("capture.wav"));

    const float stereoFrames[] = {
        0.25f, 0.25f,
        -0.5f, -0.5f,
    };
    const QByteArray stereoPcm(
        reinterpret_cast<const char*>(stereoFrames), sizeof(stereoFrames));
    QString error;
    report("stereo TX capture WAV written atomically",
           writeAx25Float32Wav(path, stereoPcm, 24000, 2, &error));

    QFile written(path);
    report("stereo TX capture WAV reopened", written.open(QIODevice::ReadOnly));
    const QByteArray bytes = written.readAll();
    report("stereo TX capture WAV has complete header",
           bytes.size() == 44 + stereoPcm.size()
           && bytes.mid(0, 4) == QByteArrayLiteral("RIFF")
           && bytes.mid(8, 4) == QByteArrayLiteral("WAVE"));
    report("stereo TX capture WAV declares float32 stereo 24 kHz",
           bytes.size() >= 44
           && readLe16(bytes.constData() + 20) == 3
           && readLe16(bytes.constData() + 22) == 2
           && readLe32(bytes.constData() + 24) == 24000
           && readLe16(bytes.constData() + 34) == 32);
    report("capture writer rejects frame-misaligned PCM",
           !writeAx25Float32Wav(path, QByteArray(5, '\0'), 24000, 2, &error));
}

void testBadFcsDoesNotEmit()
{
    AetherAx25LibmodemShim shim;
    std::vector<uint8_t> frameBytes = lm::ax25::encode_frame(knownPacket());
    if (!frameBytes.empty())
        frameBytes.back() ^= 0x40u;
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 6, 2);
    const auto frames = shim.processRecoveredBitsForTest(toQtBits(bits));
    const auto diagnostics = shim.diagnosticsSnapshot();
    report("bad-FCS AX.25 bitstream emits no valid frames", frames.isEmpty());
    report("bad-FCS AX.25 bitstream records one HDLC start", diagnostics.hdlcFrameStarts == 1);
    report("bad-FCS AX.25 bitstream records one HDLC candidate", diagnostics.hdlcFrameCandidates == 1);
    report("bad-FCS AX.25 bitstream records one AX.25-like candidate", diagnostics.plausibleAx25Candidates == 1);
    report("bad-FCS AX.25 bitstream is classified", diagnostics.rejectBadFcs == 1);
    report("bad-FCS diagnostics preserve expected FCS",
           diagnostics.lastRejectReason.contains(QStringLiteral("bad-fcs"), Qt::CaseInsensitive)
           && !diagnostics.lastRejectActualFcs.isEmpty()
           && !diagnostics.lastRejectExpectedFcs.isEmpty());
}

void testTooShortRejectDiagnostics()
{
    AetherAx25LibmodemShim shim;
    const std::vector<uint8_t> shortFrame = { 0x13, 0x37 };
    const auto bits = lm::ax25::encode_bitstream(shortFrame, 3, 2);
    const auto frames = shim.processRecoveredBitsForTest(toQtBits(bits));
    const auto diagnostics = shim.diagnosticsSnapshot();

    report("too-short HDLC candidate emits no valid frames", frames.isEmpty());
    report("too-short HDLC candidate records one HDLC start", diagnostics.hdlcFrameStarts == 1);
    report("too-short HDLC candidate records one HDLC candidate", diagnostics.hdlcFrameCandidates == 1);
    report("too-short HDLC candidate is not AX.25-like", diagnostics.plausibleAx25Candidates == 0);
    report("too-short HDLC candidate is classified", diagnostics.rejectTooShort == 1);
    report("too-short diagnostics include byte preview",
           diagnostics.lastRejectFrameBytes == 2
           && diagnostics.lastRejectPreviewHex == QStringLiteral("13 37"));
}

void testTonePolarityConfig()
{
    AetherAx25LibmodemShim shim;
    const QString normal = shim.demodDescription();

    auto cfg = shim.config();
    cfg.polarity = Ax25TonePolarity::Inverted;
    shim.configure(cfg);
    const QString inverted = shim.demodDescription();

    report("normal and inverted demod setup are distinct", normal != inverted);
    report("inverted config retained", shim.config().polarity == Ax25TonePolarity::Inverted);
}

void testSampleRateMismatchIsIgnored()
{
    AetherAx25LibmodemShim shim;
    const float samples[8] = {};
    const auto frames = shim.processMonoFloat(samples, 8, 48000);
    report("non-24k sample-rate input is ignored for now", frames.isEmpty());
}

void testToneDiagnosticsSeparateMarkAndSpace()
{
    constexpr int sampleRate = 24000;

    AetherAx25LibmodemShim markShim;
    Ax25DecoderDiagnostics markDiagnostics;
    bool sawMarkDiagnostics = false;
    QObject::connect(&markShim, &AetherAx25LibmodemShim::diagnosticsUpdated,
                     [&markDiagnostics, &sawMarkDiagnostics](const Ax25DecoderDiagnostics& diagnostics) {
        markDiagnostics = diagnostics;
        sawMarkDiagnostics = true;
    });
    markShim.feedAudio(sinePcm(sampleRate, 1600.0, 0.5), sampleRate);
    report("mark tone diagnostics emitted", sawMarkDiagnostics);
    report("1600 Hz mark tone dominates diagnostics", markDiagnostics.markMinusSpaceDb > 15.0);
    report("1600 Hz mark tone level is plausible",
           markDiagnostics.markToneDbfs > -8.0 && markDiagnostics.markToneDbfs < -4.0);

    AetherAx25LibmodemShim spaceShim;
    Ax25DecoderDiagnostics spaceDiagnostics;
    bool sawSpaceDiagnostics = false;
    QObject::connect(&spaceShim, &AetherAx25LibmodemShim::diagnosticsUpdated,
                     [&spaceDiagnostics, &sawSpaceDiagnostics](const Ax25DecoderDiagnostics& diagnostics) {
        spaceDiagnostics = diagnostics;
        sawSpaceDiagnostics = true;
    });
    spaceShim.feedAudio(sinePcm(sampleRate, 1800.0, 0.5), sampleRate);
    report("space tone diagnostics emitted", sawSpaceDiagnostics);
    report("1800 Hz space tone dominates diagnostics", spaceDiagnostics.markMinusSpaceDb < -15.0);
    report("1800 Hz space tone level is plausible",
           spaceDiagnostics.spaceToneDbfs > -8.0 && spaceDiagnostics.spaceToneDbfs < -4.0);
}

std::vector<float> afskPcmFractional(const std::vector<uint8_t>& bits,
                                     double markHz,
                                     double spaceHz,
                                     double baud,
                                     int sampleRate,
                                     double amplitude = 0.45)
{
    const double sps = static_cast<double>(sampleRate) / baud;
    const size_t totalSamples = static_cast<size_t>(std::ceil(bits.size() * sps));
    std::vector<float> samples;
    samples.reserve(totalSamples);
    double phase = 0.0;
    for (size_t i = 0; i < totalSamples; ++i) {
        const size_t bitIdx = std::min(bits.size() - 1,
                                       static_cast<size_t>(static_cast<double>(i) / sps));
        const double freq = bits[bitIdx] ? markHz : spaceHz;
        samples.push_back(static_cast<float>(amplitude * std::sin(phase)));
        phase += 2.0 * kPi * freq / static_cast<double>(sampleRate);
        if (phase >= 2.0 * kPi) {
            phase -= 2.0 * kPi;
        }
    }
    return samples;
}

void testChannelBusyAndTxBlanking()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    AetherAx25LibmodemShim shim;
    shim.configure(cfg);

    report("channelBusy is false initially", !shim.channelBusy());

    const auto frameBytes = lm::ax25::encode_frame(fixedVhf1200AprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 30, 6);
    const auto audio = afskPcmFromBits(bits, cfg, 0.4);

    // Feed silence to establish floor, then first half of packet.
    std::vector<float> leadIn(static_cast<size_t>(cfg.sampleRate / 2), 0.0f);
    shim.processMonoFloat(leadIn.data(), static_cast<int>(leadIn.size()), cfg.sampleRate);
    report("channelBusy remains false on silence", !shim.channelBusy());

    const int half = static_cast<int>(audio.size() / 2);
    shim.processMonoFloat(audio.data(), half, cfg.sampleRate);
    report("channelBusy rises during active packet", shim.channelBusy());

    shim.setTxBlanking(true);
    report("setTxBlanking(true) forces channelBusy false", !shim.channelBusy());
    shim.processMonoFloat(audio.data() + half, static_cast<int>(audio.size()) - half, cfg.sampleRate);
    report("channelBusy stays false while blanked during audio", !shim.channelBusy());

    shim.setTxBlanking(false);
    // Feed 300 ms of silence: channelBusy must clear quickly (150 ms hang), not wait 3 s for receiveGateOpen.
    std::vector<float> quiet(static_cast<size_t>(cfg.sampleRate / 20), 0.0f);
    for (int i = 0; i < 6; ++i) {
        shim.processMonoFloat(quiet.data(), static_cast<int>(quiet.size()), cfg.sampleRate);
    }
    report("channelBusy clears within 300 ms of silence", !shim.channelBusy());

    // Open-squelch FM noise regression: 5 seconds of -13 dBFS white noise across
    // all 27 VHF lanes must NEVER pin channelBusy() true.
    std::mt19937 rng(0x5A17BEEFu);
    std::uniform_real_distribution<float> dist(-0.38f, 0.38f);
    std::vector<float> noiseBlock(static_cast<size_t>(cfg.sampleRate / 20)); // 50 ms
    int busyNoiseBlocks = 0;
    for (int b = 0; b < 100; ++b) {
        for (float& s : noiseBlock) {
            s = dist(rng);
        }
        shim.processMonoFloat(noiseBlock.data(), static_cast<int>(noiseBlock.size()), cfg.sampleRate);
        if (shim.channelBusy()) {
            ++busyNoiseBlocks;
        }
    }
    report("channelBusy stays false on 5 s of -13 dBFS open-squelch FM noise",
           busyNoiseBlocks == 0);

    // Packet arriving over open-squelch noise must assert channelBusy and then
    // release cleanly within 500 ms once the channel returns to white noise.
    shim.processMonoFloat(audio.data(), static_cast<int>(audio.size()), cfg.sampleRate);
    bool clearedOnNoise = false;
    for (int b = 0; b < 10; ++b) { // up to 500 ms
        for (float& s : noiseBlock) {
            s = dist(rng);
        }
        shim.processMonoFloat(noiseBlock.data(), static_cast<int>(noiseBlock.size()), cfg.sampleRate);
        if (!shim.channelBusy()) {
            clearedOnNoise = true;
            break;
        }
    }
    report("channelBusy clears within 500 ms after packet returns to open-squelch noise",
           clearedOnNoise);

    // HF 300 (70 lanes) must also stay clear on continuous band noise.
    AetherAx25LibmodemShim hfShim;
    const auto hfCfg = ax25DemodConfigForProfile(Ax25ModemProfile::Hf300);
    hfShim.configure(hfCfg);
    int hfBusyNoiseBlocks = 0;
    for (int b = 0; b < 60; ++b) {
        for (float& s : noiseBlock) {
            s = dist(rng);
        }
        hfShim.processMonoFloat(noiseBlock.data(), static_cast<int>(noiseBlock.size()), hfCfg.sampleRate);
        if (hfShim.channelBusy()) {
            ++hfBusyNoiseBlocks;
        }
    }
    report("HF 300 channelBusy stays false on 3 s of band noise (70 lanes)",
           hfBusyNoiseBlocks == 0);
}

std::vector<uint8_t> withFcs(const QByteArray& body)
{
    std::vector<uint8_t> frame(body.begin(), body.end());
    const auto crc = lm::ax25::compute_crc(frame.begin(), frame.end());
    frame.insert(frame.end(), crc.begin(), crc.end());
    return frame;
}

// Audio already heard by `shim` up to `from`; true when every later 20 ms block
// up to `to` reads busy.
bool busyThroughout(AetherAx25LibmodemShim& shim, const std::vector<float>& audio,
                    int sampleRate, size_t from, size_t to)
{
    const size_t block = static_cast<size_t>(sampleRate / 50);
    bool held = true;
    for (size_t off = 0; off + block <= to; off += block) {
        shim.processMonoFloat(audio.data() + off, static_cast<int>(block), sampleRate);
        held = held && (off < from || shim.channelBusy());
    }
    return held;
}

void testChannelBusyCoversTheWholeTransmission()
{
    namespace ax = AetherSDR::ax25;
    for (const auto profile : {Ax25ModemProfile::Vhf1200, Ax25ModemProfile::Hf300}) {
        const auto cfg = ax25DemodConfigForProfile(profile);
        const bool hf = profile == Ax25ModemProfile::Hf300;
        const std::string label = hf ? "HF 300: " : "VHF 1200: ";
        const size_t preamble = static_cast<size_t>(30 * 8 * cfg.sampleRate / cfg.baud);

        // A frame near the 512-byte limit that the receiver accepts.
        const auto longFrame = withFcs(ax::Frame::makeUI(
            ax::Address{QStringLiteral("APRS"), 0, false, false},
            ax::Address{QStringLiteral("W7TST"), 1, false, false},
            {}, QByteArray(480, 'K'), 0xF0).encode());
        const auto longAudio = afskPcmFromBits(
            lm::ax25::encode_bitstream(longFrame, 0, 30, 6), cfg, 0.4);
        {
            AetherAx25LibmodemShim shim;
            shim.configure(cfg);
            report((label + "channelBusy holds to the end of a 498-byte frame").c_str(),
                   busyThroughout(shim, longAudio, cfg.sampleRate, preamble, longAudio.size()));
        }

        // One transmission: a damaged frame, then three good ones behind single flags.
        const auto good = withFcs(ax::Frame::makeI(
            ax::Address{QStringLiteral("N0CALL"), 0, false, false},
            ax::Address{QStringLiteral("W7BBS"), 1, false, false},
            0, 0, false, QByteArray(hf ? 64 : 128, 'K')).encode());
        auto bad = good;
        bad.back() ^= 0x01;
        uint8_t level = 0;
        std::vector<uint8_t> tones;
        const auto append = [&](const std::vector<uint8_t>& bytes, int flags) {
            auto bits = lm::ax25::encode_bitstream(bytes, level, flags, 1);
            bits.resize(bits.size() - 8); // the next frame's first flag closes this one
            tones.insert(tones.end(), bits.begin(), bits.end());
            level = tones.back();
        };
        append(bad, 30);
        for (int i = 0; i < 3; ++i) {
            append(good, 1);
        }
        const auto burst = afskPcmFromBits(tones, cfg, 0.4);
        {
            AetherAx25LibmodemShim shim;
            shim.configure(cfg);
            report((label + "channelBusy holds through a burst whose first frame is damaged").c_str(),
                   busyThroughout(shim, burst, cfg.sampleRate, preamble, burst.size()));
        }

        // We were transmitting when the other station started, so its flags were blanked.
        {
            AetherAx25LibmodemShim shim;
            shim.configure(cfg);
            shim.setTxBlanking(true);
            const size_t block = static_cast<size_t>(cfg.sampleRate / 50);
            const size_t joined = (longAudio.size() / 3 / block) * block;
            shim.processMonoFloat(longAudio.data(), static_cast<int>(joined), cfg.sampleRate);
            shim.setTxBlanking(false);
            const std::vector<float> rest(longAudio.begin() + static_cast<std::ptrdiff_t>(joined),
                                          longAudio.end());
            const size_t settle = static_cast<size_t>(cfg.sampleRate * (hf ? 0.5 : 0.2));
            report((label + "channelBusy detects a transmission joined partway").c_str(),
                   busyThroughout(shim, rest, cfg.sampleRate, settle, rest.size()));

            // The same, after a closed squelch that outlasted the longest frame.
            AetherAx25LibmodemShim quiet;
            quiet.configure(cfg);
            std::vector<float> opening(static_cast<size_t>(cfg.sampleRate * (hf ? 20 : 6)), 0.0f);
            const size_t opens = opening.size();
            opening.insert(opening.end(), rest.begin(), rest.end());
            report((label + "channelBusy detects a transmission when a closed squelch opens").c_str(),
                   busyThroughout(quiet, opening, cfg.sampleRate, opens + settle, opening.size()));
        }
    }
}

void testChannelBusyIgnoresOtherModes()
{
    std::mt19937 rng(0x0DDBA11u);
    std::normal_distribution<float> noise(0.0f, 0.01f);
    for (const auto profile : {Ax25ModemProfile::Vhf1200, Ax25ModemProfile::Hf300}) {
        const auto cfg = ax25DemodConfigForProfile(profile);
        const bool hf = profile == Ax25ModemProfile::Hf300;
        // A steady carrier, then 45.45 baud RTTY, both between the two tones.
        for (const bool rtty : {false, true}) {
            AetherAx25LibmodemShim shim;
            shim.configure(cfg);
            const int block = cfg.sampleRate / 50;
            const int symbol = static_cast<int>(cfg.sampleRate / 45.45);
            std::vector<float> audio(static_cast<size_t>(block));
            double phase = 0.0;
            bool mark = true;
            int n = 0;
            int busyBlocks = 0;
            for (int b = 0; b < 500; ++b) {
                for (float& s : audio) {
                    if (rtty && n++ % symbol == 0) {
                        mark = (rng() & 1u) != 0;
                    }
                    phase += 2.0 * std::numbers::pi
                        * (1700.0 + (rtty ? (mark ? -85.0 : 85.0) : 0.0)) / cfg.sampleRate;
                    s = 0.1f * static_cast<float>(std::sin(phase)) + noise(rng);
                }
                shim.processMonoFloat(audio.data(), block, cfg.sampleRate);
                busyBlocks += shim.channelBusy() ? 1 : 0;
            }
            const std::string label = std::string(hf ? "HF 300" : "VHF 1200")
                + (rtty ? ": RTTY" : ": a steady carrier") + " does not read as packet";
            report(label.c_str(), busyBlocks == 0);
        }
    }
}

// Power-line noise: a 1 ms burst in each mains cycle. At 300 baud the bursts fall
// on every third, fifth or sixth symbol, so they can look clocked.
void testPowerLineNoiseLeavesTheChannelUsable()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Hf300);
    for (const int hz : {50, 60, 100}) {
        AetherAx25LibmodemShim shim;
        shim.configure(cfg);
        std::mt19937 rng(0x60606060u);
        std::normal_distribution<float> burst(0.0f, 0.2f);
        std::normal_distribution<float> noise(0.0f, 0.002f);
        const int block = cfg.sampleRate / 50;
        std::vector<float> audio(static_cast<size_t>(block));
        qint64 n = 0;
        int busyBlocks = 0;
        constexpr int kBlocks = 60 * 50;
        for (int b = 0; b < kBlocks; ++b) {
            for (float& s : audio) {
                const bool arcing = (n++ * hz) % cfg.sampleRate < cfg.sampleRate * hz / 1000;
                s = noise(rng) + (arcing ? burst(rng) : 0.0f);
            }
            shim.processMonoFloat(audio.data(), block, cfg.sampleRate);
            busyBlocks += shim.channelBusy() ? 1 : 0;
        }
        const std::string label = "HF 300: " + std::to_string(hz)
            + " Hz power-line noise leaves the channel usable (busy "
            + std::to_string(100 * busyBlocks / kBlocks) + "%)";
        report(label.c_str(), busyBlocks < kBlocks / 4);
    }
}

void testDedupPreservesFastRetriesAndDigipeatedCopies()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    AetherAx25LibmodemShim shim;
    shim.configure(cfg);

    const auto frameBytes = lm::ax25::encode_frame(fixedVhf1200AprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 20, 4);
    const auto pktAudio = afskPcmFromBits(bits, cfg, 0.45);

    // 1. Two identical packets separated by 300 ms must BOTH decode (100 ms dedup window).
    std::vector<float> stream;
    stream.insert(stream.end(), pktAudio.begin(), pktAudio.end());
    stream.insert(stream.end(), static_cast<size_t>(cfg.sampleRate * 3 / 10), 0.0f);
    stream.insert(stream.end(), pktAudio.begin(), pktAudio.end());

    QVector<Ax25DecodedFrame> frames;
    constexpr int chunk = 2400;
    for (size_t off = 0; off < stream.size(); off += chunk) {
        const int n = static_cast<int>(std::min<size_t>(chunk, stream.size() - off));
        frames += shim.processMonoFloat(stream.data() + off, n, cfg.sampleRate);
    }
    report("dedup emits both identical frames 300 ms apart", frames.size() == 2);

    // 2. Two packets 20 ms apart differing only in digipeater H-bit (*) must BOTH decode.
    std::vector<uint8_t> frameNoH = frameBytes;
    std::vector<uint8_t> frameWithH = frameBytes;
    // Byte 20 is the SSID/H octet of the first via address (WIDE1-1).
    frameWithH[20] |= 0x80u;
    const auto newCrc = lm::ax25::compute_crc(frameWithH.begin(), frameWithH.end() - 2);
    frameWithH[frameWithH.size() - 2] = newCrc[0];
    frameWithH[frameWithH.size() - 1] = newCrc[1];

    const auto audio1 = afskPcmFromBits(lm::ax25::encode_bitstream(frameNoH, 0, 15, 4), cfg, 0.45);
    const auto audio2 = afskPcmFromBits(lm::ax25::encode_bitstream(frameWithH, 0, 15, 4), cfg, 0.45);
    std::vector<float> digiStream;
    digiStream.insert(digiStream.end(), audio1.begin(), audio1.end());
    digiStream.insert(digiStream.end(), static_cast<size_t>(cfg.sampleRate / 50), 0.0f);
    digiStream.insert(digiStream.end(), audio2.begin(), audio2.end());

    AetherAx25LibmodemShim digiShim;
    digiShim.configure(cfg);
    QVector<Ax25DecodedFrame> digiFrames;
    for (size_t off = 0; off < digiStream.size(); off += chunk) {
        const int n = static_cast<int>(std::min<size_t>(chunk, digiStream.size() - off));
        digiFrames += digiShim.processMonoFloat(digiStream.data() + off, n, cfg.sampleRate);
    }
    report("dedup preserves digipeated copy differing only in H-bit", digiFrames.size() == 2);
}

void testHf300FrequencyOffsetAndClockDrift()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Hf300);
    const auto frameBytes = lm::ax25::encode_frame(fixedAprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 40, 6);

    auto runCase = [&](const char* label, double offsetHz, double baud) {
        AetherAx25LibmodemShim shim;
        shim.configure(cfg);
        auto audio = afskPcmFractional(bits, cfg.markHz + offsetHz, cfg.spaceHz + offsetHz,
                                       baud, cfg.sampleRate, 0.45);
        audio.insert(audio.end(), static_cast<size_t>(cfg.sampleRate / 5), 0.0f);
        const auto frames = shim.processMonoFloat(audio.data(), static_cast<int>(audio.size()), cfg.sampleRate);
        report(label, frames.size() == 1 && frames.first().source == QStringLiteral("KI6BCJ-1"));
    };

    runCase("HF 300 decodes at +75 Hz SSB offset", +75.0, 300.0);
    runCase("HF 300 decodes at -75 Hz SSB offset", -75.0, 300.0);
    runCase("HF 300 decodes at +1% clock drift (303 baud)", 0.0, 303.0);
    runCase("HF 300 decodes at -1% clock drift (297 baud)", 0.0, 297.0);
}

void testWeakPacketAfterStrongBurstNotResetByReceiveGate()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    const auto frameBytes = lm::ax25::encode_frame(fixedVhf1200AprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 30, 6);

    // Strong burst (-8 dBFS) opens gate, followed by 2.6 s quiet (0.0005),
    // then a weak distant packet (-38 dBFS, well below -32 dBFS gate floor!)
    // straddling the 3.0 s gate-close transition.
    const auto strongPkt = afskPcmFromBits(bits, cfg, 0.40);
    const auto weakPkt = afskPcmFromBits(bits, cfg, 0.018); // ~-38 dBFS RMS

    std::vector<float> stream(static_cast<size_t>(cfg.sampleRate / 2), 0.001f);
    stream.insert(stream.end(), strongPkt.begin(), strongPkt.end());
    stream.insert(stream.end(), static_cast<size_t>(cfg.sampleRate * 260 / 100), 0.0005f);
    stream.insert(stream.end(), weakPkt.begin(), weakPkt.end());
    stream.insert(stream.end(), static_cast<size_t>(cfg.sampleRate / 5), 0.0005f);

    AetherAx25LibmodemShim shim;
    shim.configure(cfg);
    QVector<Ax25DecodedFrame> frames;
    constexpr int chunk = 2400; // 100 ms blocks
    for (size_t off = 0; off < stream.size(); off += chunk) {
        const int n = static_cast<int>(std::min<size_t>(chunk, stream.size() - off));
        frames += shim.processMonoFloat(stream.data() + off, n, cfg.sampleRate);
    }
    report("weak -38 dBFS packet straddling receive-gate close still decodes", frames.size() == 2);
}

void testNativeSampleRate44100Decodes()
{
    Ax25DemodConfig cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    cfg.sampleRate = 44100;
    const auto frameBytes = lm::ax25::encode_frame(fixedVhf1200AprsTestPacket());
    const auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 30, 6);
    auto audio = afskPcmFractional(bits, cfg.markHz, cfg.spaceHz, cfg.baud, cfg.sampleRate, 0.45);
    audio.insert(audio.end(), 4410, 0.0f);

    AetherAx25LibmodemShim shim;
    shim.configure(cfg);
    const auto frames = shim.processMonoFloat(audio.data(), static_cast<int>(audio.size()), cfg.sampleRate);
    report("VHF 1200 decodes natively at 44100 Hz", frames.size() == 1);
}

void testFcsRepairAndZeroFalsePositivesOnNoise()
{
    // 1. Single corrupted raw NRZI bit in VHF audio: fixLevel=0 rejects, fixLevel=2 recovers.
    const auto frameBytes = lm::ax25::encode_frame(fixedVhf1200AprsTestPacket());
    auto bits = lm::ax25::encode_bitstream(frameBytes, 0, 30, 6);
    // Flip 1 raw NRZI tone bit right in the middle of the payload.
    const size_t flipPos = bits.size() / 2;
    bits[flipPos] ^= 1u;

    Ax25DemodConfig cfgNoFix = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    cfgNoFix.fcsFixLevel = 0;
    auto audio = afskPcmFromBits(bits, cfgNoFix, 0.45);
    audio.insert(audio.end(), 2400, 0.0f);

    AetherAx25LibmodemShim shimNoFix;
    shimNoFix.configure(cfgNoFix);
    const auto framesNoFix = shimNoFix.processMonoFloat(
        audio.data(), static_cast<int>(audio.size()), cfgNoFix.sampleRate);
    report("single raw-NRZI error rejected when fcsFixLevel=0", framesNoFix.isEmpty());

    Ax25DemodConfig cfgFix = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    cfgFix.fcsFixLevel = 2;
    AetherAx25LibmodemShim shimFix;
    shimFix.configure(cfgFix);
    const auto framesFix = shimFix.processMonoFloat(
        audio.data(), static_cast<int>(audio.size()), cfgFix.sampleRate);
    report("single raw-NRZI error recovered when fcsFixLevel=2",
           framesFix.size() == 1
           && framesFix.first().payloadText == QStringLiteral("!4742.00N/12217.00W>2m APRS via AetherModem 1200 baud"));

    // 2. Deterministic white noise (5 s @ 24 kHz) produces 0 false positives on VHF and HF.
    std::mt19937 rng(20261207u);
    std::normal_distribution<float> dist(0.0f, 0.25f);
    std::vector<float> noise(24000 * 5);
    for (float& s : noise) {
        s = std::clamp(dist(rng), -0.99f, 0.99f);
    }
    for (Ax25ModemProfile prof : {Ax25ModemProfile::Vhf1200, Ax25ModemProfile::Hf300}) {
        AetherAx25LibmodemShim nShim;
        nShim.configure(ax25DemodConfigForProfile(prof));
        QVector<Ax25DecodedFrame> nFrames;
        constexpr int chunk = 2400;
        for (size_t off = 0; off < noise.size(); off += chunk) {
            const int n = static_cast<int>(std::min<size_t>(chunk, noise.size() - off));
            nFrames += nShim.processMonoFloat(noise.data() + off, n, 24000);
        }
        report(prof == Ax25ModemProfile::Vhf1200
                   ? "VHF 1200 produces 0 false positives on white noise"
                   : "HF 300 produces 0 false positives on white noise",
               nFrames.isEmpty());
    }
}

void testLongPayloadOver256BytesDecodes()
{
    using AetherSDR::ax25::Address;
    using AetherSDR::ax25::Frame;

    const QByteArray longInfo(300, 'A');
    const Frame f = Frame::makeUI(Address{QStringLiteral("APRS"), 0, false, false},
                                  Address{QStringLiteral("W7TST"), 1, false, false},
                                  {}, longInfo, 0xF0);
    const QByteArray noFcs = f.encode();

    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    AetherAx25LibmodemShim shim;
    shim.configure(cfg);
    const auto tx = shim.buildTransmitAudioFromFrame(noFcs);
    report("300-byte payload frame builds TX audio", tx.ok);
    if (!tx.ok) {
        return;
    }
    const auto mono = monoFromStereoFloat32(tx.stereoFloat32Pcm);
    const auto frames = shim.processMonoFloat(mono.data(), static_cast<int>(mono.size()), cfg.sampleRate);
    report("300-byte payload (>256 B) exact-CRC frame decodes",
           frames.size() == 1 && frames.first().payload == longInfo);
}

void testTxRampEliminatesEndClick()
{
    const auto cfg = ax25DemodConfigForProfile(Ax25ModemProfile::Vhf1200);
    AetherAx25LibmodemShim shim;
    shim.configure(cfg);
    const auto tx = shim.buildTransmitAudio(QStringLiteral("ramp check"), QStringLiteral("N0CALL"));
    report("TX ramp check builds audio", tx.ok);
    if (!tx.ok) {
        return;
    }
    const auto mono = monoFromStereoFloat32(tx.stereoFloat32Pcm);
    int lastNonZero = -1;
    for (int i = static_cast<int>(mono.size()) - 1; i >= 0; --i) {
        if (std::fabs(mono[static_cast<size_t>(i)]) > 1e-6f) {
            lastNonZero = i;
            break;
        }
    }
    report("TX start is smoothly ramped", mono.size() > 3 && std::fabs(mono[3]) < 0.08f);
    report("TX end is smoothly ramped (no step click)",
           lastNonZero > 0 && std::fabs(mono[static_cast<size_t>(lastNonZero)]) < 0.05f);
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    const QStringList args = app.arguments();
    const int replayArg = args.indexOf(QStringLiteral("--replay-capture"));
    if (replayArg >= 0) {
        if (replayArg + 1 >= args.size()) {
            std::fprintf(stderr, "Usage: %s --replay-capture <mono-float32-wav>\n", argv[0]);
            return 2;
        }
        return replayCapture(args.at(replayArg + 1));
    }

    testConstructsWithHf300Config();
    testVhf1200ProfileConfig();
    testKnownGoodBitstreamDecodes();
    testSyntheticHf300AfskLoopbackDecodes();
    testSyntheticVhf1200AfskLoopbackDecodes();
    testSabmConnectFrameLoopbackDecodes();
    testChunkedVhf1200ReplayDecodes();
    testTransmitRawPayloadBuildsLoopbackAudio();
    testTransmitMonitorSyntaxBuildsLoopbackAudio();
    testTransmitVhf1200LoopbackDecodes();
    testIcomResamplerTailDrainPreservesVhfPacket();
    testKissFramingRoundTrip();
    testKissTxFromFrameLoopbackDecodes();
    testMalformedTransmitMonitorSyntaxIsRejected();
    testChunkedSyntheticReplayUsesReceiveGate();
    testReplayWavLoaderFeedsShim();
    testCaptureWriterSupportsTxStages();
    testBadFcsDoesNotEmit();
    testTooShortRejectDiagnostics();
    testTonePolarityConfig();
    testSampleRateMismatchIsIgnored();
    testToneDiagnosticsSeparateMarkAndSpace();
    testChannelBusyAndTxBlanking();
    testChannelBusyCoversTheWholeTransmission();
    testChannelBusyIgnoresOtherModes();
    testPowerLineNoiseLeavesTheChannelUsable();
    testDedupPreservesFastRetriesAndDigipeatedCopies();
    testHf300FrequencyOffsetAndClockDrift();
    testWeakPacketAfterStrongBurstNotResetByReceiveGate();
    testNativeSampleRate44100Decodes();
    testFcsRepairAndZeroFalsePositivesOnNoise();
    testLongPayloadOver256BytesDecodes();
    testTxRampEliminatesEndClick();

    std::printf("\n%s\n", g_failed == 0 ? "All tests passed." : "Some tests failed.");
    return g_failed == 0 ? 0 : 1;
}
