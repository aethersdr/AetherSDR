// The HL2 companion-board (AK4951) microphone as a transmit source (#7869).
// Socket-free: EP6 packets are built in memory, MetisClient takes them through
// its own datagram handler, and Hl2Backend is default-constructed and never
// connected. Four layers, each with its own claim:
//   1. the EP6 decode returns the 2-byte mic word of every round for numRx 1..4,
//      and the IQ it returns is identical to the mic-less decode;
//   2. the decimator undoes the gateware's sample-and-hold at 96/192/384 kHz;
//   3. a 1 kHz tone at a known level arrives at 24 kHz at the level the MIC
//      slider sets, through decode -> decimate -> resample, and at the TX DSP
//      input (TX:MICPEAK) through the backend;
//   4. the source choice: MIC is offered and accepted only with the AK4951,
//      and with PC selected nothing changes;
//   5. through RadioModel's key-on: only the operator's voice over admits the
//      codec, and a non-voice over refuses it from engagement on;
//   6. the +20 dB mic boost is offered, sent and stored only with the AK4951.

#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/Hl2CodecMic.h"
#include "core/backends/hl2/Hl2HardwareOptions.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/MetisProtocol.h"
#include "core/backends/ModelControlRequest.h"
#include "core/backends/RadioCapabilities.h"
#include "core/backends/TransmitDelta.h"
#include "core/AppSettings.h"
#include "core/HostTransmitPolicy.h"
#include "gui/TxAudioPathPolicy.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

namespace AetherSDR::hl2 {
struct MetisClientTestAccess {
    static void setStreaming(MetisClient& c) { c.m_running = true; }
    static void feedDatagram(MetisClient& c, std::span<const std::uint8_t> bytes)
    {
        c.handleDatagram(bytes);
    }
    static Cc driveBank(const MetisClient& c) { return c.txDriveBank(); }
};
}

namespace AetherSDR::hl2 {
struct Hl2CodecMicTestAccess {
    static void setHardware(Hl2Backend& b, Hl2HardwareOptions::Codec codec)
    {
        Hl2HardwareOptions next = b.m_hw;
        next.codec = codec;
        b.applyHardwareOptions(next, false);
    }
    static MicSource source(const Hl2Backend& b) { return b.m_micSource; }
    static bool metisBoostBit(Hl2Backend& b)
    {
        bool on = false;
        QMetaObject::invokeMethod(b.m_metis, [&on, m = b.m_metis] {
            on = (MetisClientTestAccess::driveBank(*m)[2] & kTxDriveMicBoost) != 0;
        }, Qt::BlockingQueuedConnection);
        return on;
    }
    static void setSerial(Hl2Backend& b, const QString& serial) { b.m_radioSerial = serial; }
    static void reloadHardware(Hl2Backend& b) { b.loadHardwareOptions(std::nullopt); }
    static bool storedBoost(const Hl2Backend& b) { return b.m_hw.codecMicBoost; }
    static bool metisCapture(Hl2Backend& b)
    {
        bool on = false;
        QMetaObject::invokeMethod(b.m_metis, [&on, m = b.m_metis] { on = m->codecMicCapture(); },
                                  Qt::BlockingQueuedConnection);
        return on;
    }
    static void setKeyed(Hl2Backend& b, bool keyed) { b.m_keyed = keyed; }
    static bool keyed(const Hl2Backend& b) { return b.m_keyed; }
    static void startSession(Hl2Backend& b)
    {
        QMetaObject::invokeMethod(b.m_metis, [m = b.m_metis] {
            MetisClientTestAccess::setStreaming(*m);
        }, Qt::BlockingQueuedConnection);
    }
    static bool configureTxDsp(Hl2Backend& b)
    {
        bool ok = false;
        QMetaObject::invokeMethod(b.m_txDsp, [&ok, dsp = b.m_txDsp] {
            std::string err;
            ok = dsp->configure(Hl2TxDsp::Config{}, &err);
        }, Qt::BlockingQueuedConnection);
        return ok;
    }
    static bool resamplerPrimed(const Hl2Backend& b) { return b.m_codecMicResamplerPrimed; }
    static void codecMic(Hl2Backend& b, const std::vector<float>& mono48) { b.onCodecMic(mono48); }
    static void drainTxDsp(Hl2Backend& b)
    {
        QMetaObject::invokeMethod(b.m_txDsp, [] {}, Qt::BlockingQueuedConnection);
        QCoreApplication::processEvents();
    }
};
}

using namespace AetherSDR;
using namespace AetherSDR::hl2;

static int g_failures = 0;

static void check(bool cond, const char* what)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    } else {
        std::printf("ok   %s\n", what);
    }
}

static void put24be(std::uint8_t* p, int v)
{
    const auto u = static_cast<std::uint32_t>(v) & 0xFFFFFFu;
    p[0] = static_cast<std::uint8_t>(u >> 16);
    p[1] = static_cast<std::uint8_t>(u >> 8);
    p[2] = static_cast<std::uint8_t>(u);
}

static std::vector<std::uint8_t> makeEp6(int numRx, std::uint32_t seq, int firstRound,
                                         const std::function<std::int16_t(int)>& mic)
{
    std::vector<std::uint8_t> pkt(kUsbPacketSize, 0);
    pkt[0] = 0xEF; pkt[1] = 0xFE; pkt[2] = 0x01; pkt[3] = 0x06;
    pkt[4] = static_cast<std::uint8_t>(seq >> 24);
    pkt[5] = static_cast<std::uint8_t>(seq >> 16);
    pkt[6] = static_cast<std::uint8_t>(seq >> 8);
    pkt[7] = static_cast<std::uint8_t>(seq);
    const std::size_t rb = ep6RoundBytes(numRx);
    int round = firstRound;
    for (std::size_t fs : {std::size_t{8}, std::size_t{8 + kFrameSize}}) {
        pkt[fs] = pkt[fs + 1] = pkt[fs + 2] = 0x7F;
        std::uint8_t* payload = pkt.data() + fs + 8;
        for (std::size_t k = 0; k + rb <= kFramePayload; k += rb, ++round) {
            for (int rx = 0; rx < numRx; ++rx) {
                std::uint8_t* s = payload + k + static_cast<std::size_t>(rx) * kRxIqBytes;
                put24be(s, 1000 * rx + round);
                put24be(s + 3, -(1000 * rx + round));
            }
            const auto w = static_cast<std::uint16_t>(mic(round));
            payload[k + rb - 2] = static_cast<std::uint8_t>(w >> 8);
            payload[k + rb - 1] = static_cast<std::uint8_t>(w & 0xFF);
        }
    }
    return pkt;
}

static std::int16_t toneAt48k(int n48, double amplitude)
{
    const double v = amplitude * std::sin(2.0 * std::numbers::pi * 1000.0 * n48 / 48000.0);
    return static_cast<std::int16_t>(std::lround(v * 32767.0));
}

static double rmsDb(std::span<const float> x)
{
    double acc = 0.0;
    for (float v : x) {
        acc += static_cast<double>(v) * v;
    }
    return 10.0 * std::log10(acc / static_cast<double>(x.size()));
}

static double goertzelPower(std::span<const float> x, double hz, double fs)
{
    const double w = 2.0 * std::numbers::pi * hz / fs;
    const double c = 2.0 * std::cos(w);
    double s1 = 0.0;
    double s2 = 0.0;
    for (float v : x) {
        const double s0 = v + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
}

static std::vector<float> wirePath(int rxRateHz, int numRx, double amplitude, int micLevel,
                                   int packets)
{
    CodecMicDecimator decimator;
    decimator.setRxRate(rxRateHz);
    CodecMicResampler resampler;
    const int hold = codecMicDecimation(rxRateHz);
    const int rounds = ep6SamplesPerPacket(numRx);
    std::vector<float> out24;
    for (int p = 0; p < packets; ++p) {
        const auto pkt = makeEp6(numRx, static_cast<std::uint32_t>(p), p * rounds,
                                 [&](int r) { return toneAt48k(r / hold, amplitude); });
        std::vector<std::vector<std::complex<float>>> iq(static_cast<std::size_t>(numRx));
        std::vector<std::int16_t> mic;
        ep6SamplesMulti(pkt, iq, mic);
        std::vector<float> mono48;
        decimator.push(mic, mono48);
        const std::vector<float> chunk = resampler.process(mono48, codecMicGain(micLevel));
        out24.insert(out24.end(), chunk.begin(), chunk.end());
    }
    return out24;
}

static void decodeRounds()
{
    for (int numRx = 1; numRx <= 4; ++numRx) {
        const auto pkt = makeEp6(numRx, 7, 0, [numRx](int r) {
            return static_cast<std::int16_t>((r * 257 + numRx * 31) * (r % 2 ? -1 : 1));
        });
        std::vector<std::vector<std::complex<float>>> plain(static_cast<std::size_t>(numRx));
        std::vector<std::vector<std::complex<float>>> withMic(static_cast<std::size_t>(numRx));
        std::vector<std::int16_t> mic;
        const int r0 = ep6SamplesMulti(pkt, plain);
        const int r1 = ep6SamplesMulti(pkt, withMic, mic);
        const int expectRounds = ep6SamplesPerPacket(numRx);
        char what[160];
        std::snprintf(what, sizeof what, "numRx=%d: %d rounds and one mic word per round",
                      numRx, expectRounds);
        check(r0 == expectRounds && r1 == expectRounds
                  && static_cast<int>(mic.size()) == expectRounds, what);
        bool same = true;
        for (std::size_t r = 0; r < mic.size(); ++r) {
            const int i = static_cast<int>(r);
            same = same && mic[r] == static_cast<std::int16_t>((i * 257 + numRx * 31) * (i % 2 ? -1 : 1));
        }
        std::snprintf(what, sizeof what, "numRx=%d: each mic word is the round's own, big-endian, signed", numRx);
        check(same, what);
        std::snprintf(what, sizeof what, "numRx=%d: IQ with the mic sink equals IQ without it", numRx);
        check(plain == withMic, what);
    }
}

static void decimation()
{
    check(codecMicDecimation(48000) == 1 && codecMicDecimation(96000) == 2
              && codecMicDecimation(192000) == 4 && codecMicDecimation(384000) == 8,
          "decimation is the RX rate over 48 kHz");
    for (const int rate : {48000, 96000, 192000, 384000}) {
        const int hold = codecMicDecimation(rate);
        CodecMicDecimator d;
        d.setRxRate(rate);
        std::vector<std::int16_t> held;
        for (int n = 0; n < 500; ++n) {
            for (int h = 0; h < hold; ++h) {
                held.push_back(static_cast<std::int16_t>(n * 13 - 3000));
            }
        }
        std::vector<float> out;
        std::size_t at = 0;
        const std::size_t chunks[] = {37, 126, 61};
        for (std::size_t k = 0; at < held.size(); ++k) {
            const std::size_t n = std::min(chunks[k % 3], held.size() - at);
            d.push(std::span<const std::int16_t>(held).subspan(at, n), out);
            at += n;
        }
        bool exact = out.size() == 500;
        for (std::size_t n = 0; exact && n < out.size(); ++n) {
            exact = out[n] == static_cast<float>(static_cast<int>(n) * 13 - 3000) / 32768.0f;
        }
        char what[120];
        std::snprintf(what, sizeof what,
                      "%d Hz: one sample per held 48 kHz word, across odd chunk boundaries", rate);
        check(exact, what);
    }
}

static void levelAndRate()
{
    const double amp = 0.1;
    for (const auto& [rate, numRx] : {std::pair{48000, 1}, std::pair{96000, 2},
                                      std::pair{192000, 3}, std::pair{384000, 4}}) {
        const int packets = 48000 * codecMicDecimation(rate) / ep6SamplesPerPacket(numRx) / 2;
        const std::vector<float> full = wirePath(rate, numRx, amp, 100, packets);
        const std::vector<float> half = wirePath(rate, numRx, amp, 50, packets);
        const std::size_t expect = static_cast<std::size_t>(packets)
            * static_cast<std::size_t>(ep6SamplesPerPacket(numRx)) / codecMicDecimation(rate) / 2;
        char what[160];
        std::snprintf(what, sizeof what, "%d Hz x%d: 24 kHz out, half the 48 kHz count (%zu of %zu)",
                      rate, numRx, full.size(), expect);
        check(full.size() <= expect + 1 && full.size() + expect / 100 >= expect, what);
        const std::span<const float> settled(full.data() + 2400, full.size() - 2400);
        const double want = 20.0 * std::log10(amp / std::sqrt(2.0));
        std::snprintf(what, sizeof what, "%d Hz x%d: 1 kHz at %.2f dBFS RMS arrives at %.2f",
                      rate, numRx, want, rmsDb(settled));
        check(std::abs(rmsDb(settled) - want) < 0.1, what);
        const double at1k = goertzelPower(settled, 1000.0, kCodecMicTxRateHz);
        const double at2k = goertzelPower(settled, 2000.0, kCodecMicTxRateHz);
        const double at500 = goertzelPower(settled, 500.0, kCodecMicTxRateHz);
        std::snprintf(what, sizeof what, "%d Hz x%d: the tone is at 1 kHz on the 24 kHz clock",
                      rate, numRx);
        check(at1k > 1e4 * at2k && at1k > 1e4 * at500, what);
        const std::span<const float> halfSettled(half.data() + 2400, half.size() - 2400);
        std::snprintf(what, sizeof what, "%d Hz x%d: MIC slider 50 is -6.02 dB", rate, numRx);
        check(std::abs(rmsDb(halfSettled) - rmsDb(settled) + 6.0206) < 0.01, what);
    }
    check(codecMicGain(0) == 0.0 && codecMicGain(100) == 1.0 && codecMicGain(150) == 1.0
              && codecMicGain(-5) == 0.0,
          "MIC slider is an attenuator: 0 mutes, 100 is unity, never a boost");
}

static void sourcePolicy()
{
    check(micInputNames(false) == QStringList{QStringLiteral("PC")},
          "no codec: PC is the only input");
    check(micInputNames(true) == (QStringList{QStringLiteral("PC"), QStringLiteral("MIC")}),
          "AK4951: PC and MIC");
    check(micSourceFor(u"PC", false) == MicSource::Pc && micSourceFor(u"pc", true) == MicSource::Pc,
          "PC is always accepted");
    check(micSourceFor(u"MIC", true) == MicSource::Codec, "MIC with the codec selects it");
    check(!micSourceFor(u"MIC", false).has_value(), "MIC without the codec is refused");
    check(!micSourceFor(u"BAL", true).has_value() && !micSourceFor(u"ACC", true).has_value(),
          "Flex connectors are refused");

    for (const auto origin : {TxAudioSource::Microphone, TxAudioSource::ClientLeveled,
                              TxAudioSource::EngineGenerated}) {
        check(hostBlockPasses(MicSource::Pc, origin, true)
                  && hostBlockPasses(MicSource::Pc, origin, false),
              "PC selected: every host block passes, as before");
    }
    check(!hostBlockPasses(MicSource::Codec, TxAudioSource::Microphone, true),
          "MIC selected: the PC microphone is not a second producer");
    check(hostBlockPasses(MicSource::Codec, TxAudioSource::Microphone, false),
          "MIC selected: modem and playback audio still pass");
    check(hostBlockPasses(MicSource::Codec, TxAudioSource::ClientLeveled, true)
              && hostBlockPasses(MicSource::Codec, TxAudioSource::EngineGenerated, false),
          "MIC selected: TCI/DAX and WSPR still pass");

    check(!codecMicFeeds(MicSource::Pc, true, false, 1000, -1),
          "PC selected: the codec never feeds");
    check(!codecMicFeeds(MicSource::Codec, false, false, 1000, -1),
          "unkeyed: the codec never feeds");
    check(codecMicFeeds(MicSource::Codec, true, false, 1000, -1),
          "keyed with MIC: the codec feeds");
    check(!codecMicFeeds(MicSource::Codec, true, true, 1000, -1),
          "another source owns the over, no block from it yet: the codec stays off");
    check(!codecMicFeeds(MicSource::Codec, true, true, 1000, 1000 - 10 * kCodecMicYieldMs),
          "another source owns the over, silent for longer than 200 ms: still off");
    check(!codecMicFeeds(MicSource::Codec, true, false, 1000, 1000 - kCodecMicYieldMs + 1),
          "another source's block in the last 200 ms: the codec yields");
    check(codecMicFeeds(MicSource::Codec, true, false, 1000, 1000 - kCodecMicYieldMs),
          "200 ms after another source's block, no source owning the over: the codec feeds");

    using Ptt = TransmitModel::PttSource;
    for (const Ptt voice : {Ptt::Mox, Ptt::Footswitch}) {
        check(TransmitModel::radioMicrophoneMayFeed(voice, QStringLiteral("USB"))
                  && TransmitModel::radioMicrophoneMayFeed(voice, QStringLiteral("FM")),
              "MOX/PTT or a footswitch in a voice mode: the codec may feed");
        for (const char* mode : {"DIGU", "DIGL", "CW", "RTTY", "DFM", ""}) {
            check(!TransmitModel::radioMicrophoneMayFeed(voice, QString::fromLatin1(mode)),
                  "an operator key in a data, CW or unknown mode: the codec may not feed");
        }
    }
    for (const Ptt other : {Ptt::TciHardware, Ptt::Tune, Ptt::Dax, Ptt::Atu, Ptt::Wspr, Ptt::Cat}) {
        check(!TransmitModel::radioMicrophoneMayFeed(other, QStringLiteral("USB")),
              "TCI, TUNE, DAX, ATU, WSPR and CAT overs: the codec may not feed, even in USB");
    }
}

static void metisCapture()
{
    MetisClient client(nullptr);
    MetisClientTestAccess::setStreaming(client);
    client.setLocalCodec(true);
    client.setSampleRate(SampleRate::R96k);
    QSignalSpy mic(&client, &MetisClient::codecMicReady);
    QSignalSpy iq(&client, &MetisClient::iqBlocksReady);
    const int rounds = ep6SamplesPerPacket(1);
    const auto word = [](int r) { return static_cast<std::int16_t>((r / 2) * 3 - 500); };

    for (int p = 0; p < 8; ++p) {
        MetisClientTestAccess::feedDatagram(
            client, makeEp6(1, static_cast<std::uint32_t>(p), p * rounds, word));
    }
    check(iq.count() == 8 && mic.isEmpty(), "capture off: IQ flows, no mic is decoded");

    client.setCodecMicCapture(true);
    for (int p = 8; p <= 15; ++p) {
        MetisClientTestAccess::feedDatagram(
            client, makeEp6(1, static_cast<std::uint32_t>(p), p * rounds, word));
    }
    std::vector<float> got;
    for (const auto& args : mic) {
        const auto block = args.at(0).value<std::vector<float>>();
        check(block.size() >= kCodecMicEmitSamples, "buffered: no block under 5 ms is emitted");
        got.insert(got.end(), block.begin(), block.end());
    }
    bool exact = !got.empty();
    for (std::size_t n = 0; exact && n < got.size(); ++n) {
        const int r = 8 * rounds + static_cast<int>(n) * 2;
        exact = got[n] == static_cast<float>(word(r)) / 32768.0f;
    }
    check(iq.count() == 16 && exact, "capture on at 96 kHz: every second round, in order");

    client.setLocalCodec(false);
    mic.clear();
    for (int p = 16; p < 24; ++p) {
        MetisClientTestAccess::feedDatagram(
            client, makeEp6(1, static_cast<std::uint32_t>(p), p * rounds, word));
    }
    check(mic.isEmpty(), "no codec declared: capture is ignored");
}

static bool waitFor(const std::function<bool()>& done)
{
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < 3000) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    return done();
}

static void backendSelection()
{
    using Access = Hl2CodecMicTestAccess;
    using Field = TransmitControlRequest::Field;
    Hl2Backend b;

    check(!b.capabilities().hasSelectableMicInputs && !b.capabilities().micInputSet,
          "bare HL2: no selectable inputs");
    check(b.requestTransmitControl({Field::MicInput, QStringLiteral("MIC")})
              == ReceiveDispatch::Unsupported,
          "bare HL2: MIC is refused");
    check(b.requestTransmitControl({Field::MicInput, QStringLiteral("PC")})
              == ReceiveDispatch::LocalOnly,
          "bare HL2: PC is accepted");
    check(!Access::metisCapture(b), "bare HL2 with PC: MetisClient decodes no mic");

    Access::setHardware(b, Hl2HardwareOptions::Codec::SquareSdr2);
    check(!b.capabilities().hasSelectableMicInputs
              && b.requestTransmitControl({Field::MicInput, QStringLiteral("MIC")})
                     == ReceiveDispatch::Unsupported,
          "SquareSDR 2 codec: no mic path is claimed");

    Access::setHardware(b, Hl2HardwareOptions::Codec::Ak4951);
    const RadioCapabilities caps = b.capabilities();
    check(caps.hasSelectableMicInputs && caps.micInputSet
              && caps.micInputSet->inputs
                     == (QStringList{QStringLiteral("PC"), QStringLiteral("MIC")}),
          "AK4951: PC and MIC are declared");
    check(Access::source(b) == MicSource::Pc && !Access::metisCapture(b),
          "AK4951 declared: still PC until the operator chooses MIC");
    check(b.requestTransmitControl({Field::MicInput, QStringLiteral("MIC")})
              == ReceiveDispatch::LocalOnly,
          "AK4951: MIC is accepted");
    check(Access::source(b) == MicSource::Codec && Access::metisCapture(b),
          "MIC selected: MetisClient captures the codec words");

    QSignalSpy deltas(&b, &IRadioBackend::transmitChanged);
    Access::setHardware(b, Hl2HardwareOptions::Codec::None);
    bool toldPc = false;
    for (const auto& args : deltas) {
        const auto d = args.at(0).value<TransmitDelta>();
        toldPc = toldPc || d.micSelection == QStringLiteral("PC");
    }
    check(Access::source(b) == MicSource::Pc && !Access::metisCapture(b) && toldPc,
          "codec removed while MIC selected: back to PC, and the model is told");
}

// 6. The +20 dB mic boost: refused without the AK4951, sent with it, kept per
// radio across a reload, and cleared on the wire when the codec goes away.
static void backendMicBoost()
{
    using Access = Hl2CodecMicTestAccess;
    using Field = TransmitControlRequest::Field;
    Hl2Backend b;
    Access::setSerial(b, QStringLiteral("00:1C:C0:00:78:69"));

    check(b.requestTransmitControl({Field::MicBoost, true}) == ReceiveDispatch::Unsupported
              && !Access::metisBoostBit(b),
          "bare HL2: mic boost refused, bit clear");
    check(!micBoostSelectable(b.capabilities()), "bare HL2: the boost toggle is dimmed");
    Access::setHardware(b, Hl2HardwareOptions::Codec::SquareSdr2);
    check(b.requestTransmitControl({Field::MicBoost, true}) == ReceiveDispatch::Unsupported
              && !micBoostSelectable(b.capabilities()),
          "SquareSDR 2: mic boost refused and dimmed");

    Access::setHardware(b, Hl2HardwareOptions::Codec::Ak4951);
    check(micBoostSelectable(b.capabilities()), "AK4951: the boost toggle is offered");
    check(!Access::metisBoostBit(b), "AK4951 declared: boost off until asked");
    check(b.requestTransmitControl({Field::MicBoost, true}) == ReceiveDispatch::LocalOnly
              && Access::metisBoostBit(b),
          "AK4951: mic boost accepted and on the drive bank");

    Access::reloadHardware(b);
    check(Access::storedBoost(b) && Access::metisBoostBit(b),
          "the boost is stored for this radio and survives a reload");

    QSignalSpy deltas(&b, &IRadioBackend::transmitChanged);
    Access::setHardware(b, Hl2HardwareOptions::Codec::None);
    bool toldOff = false;
    for (const auto& args : deltas) {
        const auto d = args.at(0).value<TransmitDelta>();
        toldOff = toldOff || d.micBoost == std::optional<bool>{false};
    }
    check(!Access::metisBoostBit(b) && toldOff,
          "codec removed: the bit leaves the wire and the model is told");
    check(b.requestTransmitControl({Field::MicBoost, false}) == ReceiveDispatch::Unsupported,
          "codec removed: mic boost refused again");

    Access::setHardware(b, Hl2HardwareOptions::Codec::Ak4951);
    check(Access::metisBoostBit(b), "AK4951 again: the stored boost returns");
    b.requestTransmitControl({Field::MicBoost, false});
    check(!Access::metisBoostBit(b), "boost switched off: bit clear");
}

static void backendFeedsTxDsp()
{
    using Access = Hl2CodecMicTestAccess;
    using Field = TransmitControlRequest::Field;
    Hl2Backend b;
    TxTestAuthority authority;
    Access::setHardware(b, Hl2HardwareOptions::Codec::Ak4951);
    check(Access::configureTxDsp(b), "TX DSP configured for the feed test");
    Access::setKeyed(b, true);
    b.setRadioMicrophoneContext(authority.context);

    std::vector<float> tone48(4800);
    for (std::size_t n = 0; n < tone48.size(); ++n) {
        tone48[n] = static_cast<float>(toneAt48k(static_cast<int>(n), 0.1)) / 32768.0f;
    }
    QSignalSpy meters(&b, &IRadioBackend::meterUpdate);
    const auto micPeaks = [&meters] {
        std::vector<float> out;
        for (const auto& args : meters) {
            if (args.at(0).toString() == QStringLiteral("TX:MICPEAK")) {
                out.push_back(args.at(1).toFloat());
            }
        }
        return out;
    };

    Access::codecMic(b, tone48);
    Access::drainTxDsp(b);
    QCoreApplication::processEvents();
    check(micPeaks().empty(), "PC selected: codec samples never reach the TX DSP");

    b.requestTransmitControl({Field::MicInput, QStringLiteral("MIC")});
    b.setMicGain(100);
    for (int i = 0; i < 4; ++i) {
        Access::codecMic(b, tone48);
    }
    Access::drainTxDsp(b);
    check(waitFor([&] { return micPeaks().size() >= 4; }), "MIC selected: TX:MICPEAK is published");
    const std::vector<float> unity = micPeaks();
    std::printf("     TX:MICPEAK at slider 100: %.3f dBFS\n", unity.back());
    check(std::abs(unity.back() - 20.0f * std::log10(0.1f)) < 0.3f,
          "the tone reaches the TX DSP input at -20 dBFS peak");

    meters.clear();
    b.setMicGain(50);
    for (int i = 0; i < 4; ++i) {
        Access::codecMic(b, tone48);
    }
    Access::drainTxDsp(b);
    check(waitFor([&] { return micPeaks().size() >= 4; }), "slider 50: TX:MICPEAK is published");
    const std::vector<float> halved = micPeaks();
    check(std::abs(halved.back() - unity.back() + 6.02f) < 0.3f,
          "the MIC slider attenuates the codec mic by 6 dB at 50");

    meters.clear();
    b.setHostMicrophoneHeld(true);
    b.setRadioMicrophoneContext(authority.context);
    for (int i = 0; i < 4; ++i) {
        Access::codecMic(b, tone48);
    }
    Access::drainTxDsp(b);
    QCoreApplication::processEvents();
    check(micPeaks().empty() && !Access::resamplerPrimed(b),
          "keyed with MIC while another source owns the over, before its first block: "
          "nothing reaches the TX DSP");
    b.setHostMicrophoneHeld(false);
    for (int i = 0; i < 4; ++i) {
        Access::codecMic(b, tone48);
    }
    Access::drainTxDsp(b);
    check(waitFor([&] { return micPeaks().size() >= 4; }),
          "the other source releases the over: the codec feeds again");

    meters.clear();
    Access::setKeyed(b, false);
    Access::codecMic(b, tone48);
    Access::drainTxDsp(b);
    QCoreApplication::processEvents();
    check(micPeaks().empty(), "unkeyed: the codec feeds nothing");

    meters.clear();
    Access::setKeyed(b, true);
    b.setRadioMicrophoneContext({});
    Access::codecMic(b, tone48);
    Access::drainTxDsp(b);
    QCoreApplication::processEvents();
    check(micPeaks().empty() && !Access::resamplerPrimed(b),
          "no admitted transmit context: the codec feeds nothing, not even the resampler");
    Access::setKeyed(b, false);
}

// RadioModel keys a socket-free HL2 with MIC selected and the host hold still
// false. Codec blocks arrive between engagement and any host/DAX block or hold.
static void keyOnAdmission()
{
    using Access = Hl2CodecMicTestAccess;
    using Field = TransmitControlRequest::Field;
    using Ptt = TransmitModel::PttSource;
    qunsetenv("AETHER_AUTOMATION");
    setHostOffersTransmit(true);
    RadioModel model;
    model.setBackendForTest(std::make_unique<Hl2Backend>(), QStringLiteral("hl2"));
    auto* b = static_cast<Hl2Backend*>(model.backend());
    Access::startSession(*b);
    Access::setHardware(*b, Hl2HardwareOptions::Codec::Ak4951);
    check(Access::configureTxDsp(*b), "key-on fixture: TX DSP configured");
    check(model.automationApplySliceFixture(0, QStringLiteral("A")) && model.slice(0),
          "key-on fixture: TX slice installed");
    b->requestTransmitControl({Field::MicInput, QStringLiteral("MIC")});
    b->setMicGain(100);
    model.setHostMicrophoneHeld(false);

    std::vector<float> tone48(4800);
    for (std::size_t n = 0; n < tone48.size(); ++n) {
        tone48[n] = static_cast<float>(toneAt48k(static_cast<int>(n), 0.1)) / 32768.0f;
    }
    QSignalSpy meters(b, &IRadioBackend::meterUpdate);
    const auto micPeaks = [&meters] {
        int n = 0;
        for (const auto& args : meters) {
            n += args.at(0).toString() == QStringLiteral("TX:MICPEAK") ? 1 : 0;
        }
        return n;
    };
    const auto setMode = [&model](const char* mode) {
        SliceDelta delta;
        delta.txSlice = true;
        delta.mode = QString::fromLatin1(mode);
        model.slice(0)->applyChanges(delta);
    };
    const auto codecBlocks = [&] {
        for (int i = 0; i < 4; ++i) {
            Access::codecMic(*b, tone48);
        }
        Access::drainTxDsp(*b);
        QCoreApplication::processEvents();
    };
    // Keys from `source`, feeds codec blocks, reports whether any reached the
    // TX DSP or its resampler, and unkeys.
    const auto overAdmits = [&](Ptt source, const char* mode, bool* keyed) {
        setMode(mode);
        meters.clear();
        model.setTransmit(true, source);
        *keyed = Access::keyed(*b);
        codecBlocks();
        const bool fed = micPeaks() > 0 || Access::resamplerPrimed(*b);
        model.setTransmit(false, source);
        return fed;
    };

    bool keyed = false;
    setMode("USB");
    meters.clear();
    model.setTransmit(true, Ptt::Mox);
    keyed = Access::keyed(*b);
    codecBlocks();
    check(keyed && waitFor([&] { return micPeaks() >= 4; }),
          "control: a USB MOX over keys and the codec reaches the TX DSP");
    model.setTransmit(false, Ptt::Mox);
    check(!Access::keyed(*b), "control: MOX off unkeys");

    meters.clear();
    Access::setKeyed(*b, true);
    codecBlocks();
    check(micPeaks() == 0 && !Access::resamplerPrimed(*b),
          "after a voice over, a key that hands no new context: the codec feeds nothing");
    Access::setKeyed(*b, false);

    const struct { Ptt source; const char* keys; const char* what; } refused[] = {
        {Ptt::Wspr, "precondition: the WSPR over keys the backend",
         "WSPR over, hold not yet arrived: no codec block reaches the TX DSP"},
        {Ptt::Dax, "precondition: the DAX over keys the backend",
         "DAX over, hold not yet arrived: no codec block reaches the TX DSP"},
        {Ptt::Cat, "precondition: the CAT over keys the backend",
         "CAT over: no codec block reaches the TX DSP"},
        {Ptt::TciHardware, "precondition: the TCI PTT over keys the backend",
         "TCI PTT over: no codec block reaches the TX DSP"},
    };
    for (const auto& r : refused) {
        const bool fed = overAdmits(r.source, "USB", &keyed);
        check(keyed, r.keys);
        check(!fed, r.what);
    }

    // The slice's own mode decides at key-on, not only the source.
    const bool cwFed = overAdmits(Ptt::Mox, "CW", &keyed);
    check(keyed, "precondition: a CW MOX over keys the backend");
    check(!cwFed, "CW MOX over: no codec block reaches the TX DSP");
    const bool footswitchFed = overAdmits(Ptt::Footswitch, "LSB", &keyed);
    check(keyed && footswitchFed, "LSB footswitch over: the codec feeds");
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-codec-mic-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "FAIL: could not create an isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();  // section 6 stores the boost per radio
    decodeRounds();
    decimation();
    levelAndRate();
    sourcePolicy();
    metisCapture();
    backendSelection();
    backendMicBoost();
    backendFeedsTxDsp();
    keyOnAdmission();
    std::printf("hl2_codec_mic_test: %s\n", g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? 0 : 1;
}
