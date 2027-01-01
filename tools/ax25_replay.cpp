// ax25_replay — offline AX.25 decode diagnostic.
//
// Loads a mono float32 WAV (e.g. an AetherModem "Capture 3m" RX recording) and
// replays it through the AetherAx25LibmodemShim decoder, printing every decoded
// frame plus the final reject diagnostics. This lets us debug an on-air decode
// failure from a captured .wav with no radio in the loop.
//
// Usage: ax25_replay <capture.wav> [baud] [fixLevel]
//   capture.wav: 24 kHz mono float32, the decoder's only rate.
//   baud: 300 (HF) or 1200 (VHF). Default 1200.
//   fixLevel: 0 (exact), 1 (single) or 2 (double, default).
// Exit: 0 frames decoded, 1 load or sample-rate error, 2 usage, 3 no frames.

#include "core/tnc/AetherAx25LibmodemShim.h"
#include "Ax25ReplayWav.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QString>

#include <cstdio>
#include <vector>

using namespace AetherSDR;

namespace {

QString hex(const QByteArray& b)
{
    return QString::fromLatin1(b.toHex(' ').toUpper());
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 2 || argc > 4) {
        std::fprintf(stderr, "usage: %s <capture.wav> [baud=1200] [fixLevel=2]\n", argv[0]);
        return 2;
    }
    const QString path = QString::fromLocal8Bit(argv[1]);
    int baud = 1200;
    if (argc >= 3) {
        bool ok = false;
        baud = QString::fromLocal8Bit(argv[2]).toInt(&ok);
        if (!ok || (baud != 300 && baud != 1200)) {
            std::fprintf(stderr, "unsupported baud: %s (expected 300 or 1200)\n"
                                 "usage: %s <capture.wav> [baud=1200] [fixLevel=2]\n", argv[2], argv[0]);
            return 2;
        }
    }

    int fixLevel = 2;
    if (argc >= 4) {
        bool ok = false;
        fixLevel = QString::fromLocal8Bit(argv[3]).toInt(&ok);
        if (!ok || fixLevel < 0 || fixLevel > 2) {
            std::fprintf(stderr, "unsupported repair level: %s (expected 0, 1 or 2)\n", argv[3]);
            return 2;
        }
    }
    std::vector<float> samples;
    int sampleRate = 0;
    QString err;
    if (!Ax25ReplayWav::loadWav(path, samples, sampleRate, err)) {
        std::fprintf(stderr, "load failed: %s\n", err.toLocal8Bit().constData());
        return 1;
    }
    const Ax25ModemProfile profile =
        (baud == 300) ? Ax25ModemProfile::Hf300 : Ax25ModemProfile::Vhf1200;
    Ax25DemodConfig config = ax25DemodConfigForProfile(profile);
    config.fcsFixLevel = fixLevel;
    if (sampleRate != config.sampleRate) {
        std::fprintf(stderr, "unsupported WAV sample rate: %d Hz (decoder requires %d Hz)\n",
                     sampleRate, config.sampleRate);
        return 1;
    }

    std::printf("Loaded %zu samples @ %d Hz (%.1f s)\n",
                samples.size(), sampleRate, double(samples.size()) / sampleRate);

    // Sweep both tone polarities so a mark/space inversion (common between
    // different radios/TNCs) shows up immediately.
    int grandTotal = 0;
    for (Ax25TonePolarity polarity : {Ax25TonePolarity::Normal, Ax25TonePolarity::Inverted}) {
    AetherAx25LibmodemShim shim;  // NOLINT — block intentionally indented one level

    config.polarity = polarity;
    shim.configure(config);
    std::printf("\n##### Decoder: %s #####\n", shim.demodDescription().toLocal8Bit().constData());

    int decoded = 0;
    auto reportFrame = [&](const Ax25DecodedFrame& f) {
        ++decoded;
        const quint8 m = f.control & ~quint8(0x10); // strip P/F
        // Classified from the control byte: isUiFrame is narrower (0x03 with
        // PID 0xF0), because the decoder's repair check depends on it.
        const char* kind = ((f.control & 0x01) == 0) ? "I"
            : ((f.control & 0x03) == 0x01) ? "S"
            : (m == 0x03) ? "UI"
            : (m == 0x2F) ? "SABM"
            : (m == 0x6F) ? "SABME"
            : (m == 0x43) ? "DISC"
            : (m == 0x0F) ? "DM"
            : (m == 0x63) ? "UA"
            : (m == 0x87) ? "FRMR"
            : (m == 0xAF) ? "XID"
            : (m == 0xE3) ? "TEST"
            : "?";
        std::printf("  FRAME #%d %-5s %s > %s%s  ctrl=0x%02X pid=0x%02X fcsOk=%d len=%d\n",
                    decoded, kind,
                    f.source.toLocal8Bit().constData(),
                    f.destination.toLocal8Bit().constData(),
                    f.path.isEmpty() ? "" : (" via " + f.path.join(',')).toLocal8Bit().constData(),
                    f.control, f.pid, f.fcsOk ? 1 : 0, int(f.payload.size()));
        if (!f.payloadText.isEmpty())
            std::printf("        text: %s\n", f.payloadText.toLocal8Bit().constData());
        if (!f.ax25FrameNoFcs.isEmpty())
            std::printf("        bytes(noFcs): %s\n", hex(f.ax25FrameNoFcs).toLocal8Bit().constData());
    };

    // Count the RETURN value of processMonoFloat (the authoritative decoded-frame
    // path). NOTE: the frameDecoded *signal* is only emitted by feedAudio(), not
    // processMonoFloat() — counting the signal here would always report 0 even
    // when frames decode. (That bug originally masked the real SABM decodes.)
    const int chunk = sampleRate / 10; // ~100 ms, like the live tap
    for (size_t off = 0; off < samples.size(); off += chunk) {
        const int n = int(std::min<size_t>(chunk, samples.size() - off));
        const auto frames = shim.processMonoFloat(samples.data() + off, n, sampleRate);
        for (const auto& f : frames)
            reportFrame(f);
    }

    const Ax25DecoderDiagnostics d = shim.diagnosticsSnapshot();
    std::printf("\n=== RESULT ===\n");
    std::printf("decoded frames : %d\n", decoded);
    std::printf("hdlc starts    : %llu\n", (unsigned long long)d.hdlcFrameStarts);
    std::printf("hdlc candidates: %llu\n", (unsigned long long)d.hdlcFrameCandidates);
    std::printf("ax25-like      : %llu\n", (unsigned long long)d.plausibleAx25Candidates);
    std::printf("accepted       : %llu\n", (unsigned long long)d.framesAccepted);
    std::printf("rejected       : %llu (short=%llu badFcs=%llu malformed=%llu)\n",
                (unsigned long long)d.decodeRejected,
                (unsigned long long)d.rejectTooShort,
                (unsigned long long)d.rejectBadFcs,
                (unsigned long long)d.rejectMalformed);
    std::printf("last reject    : %s (bytes=%d bits=%d fcs=%s/%s)\n",
                d.lastRejectReason.toLocal8Bit().constData(),
                d.lastRejectFrameBytes, d.lastRejectFrameBits,
                d.lastRejectActualFcs.toLocal8Bit().constData(),
                d.lastRejectExpectedFcs.toLocal8Bit().constData());
    grandTotal += decoded;
    } // end polarity sweep

    std::printf("\n=== TOTAL decoded across both polarities: %d ===\n", grandTotal);
    return grandTotal > 0 ? 0 : 3;
}
