#include "core/backends/flex/FlexPdPackets.h"
#include "core/backends/flex/CommandParser.h"
#include "core/backends/flex/FlexDesktopPd.h"
#include "core/backends/flex/FlexPdWorker.h"
#include "core/backends/flex/FlexWaveformStream.h"
#include "core/TxVoiceProcessor.h"
#include <cstring>
#include "core/txlinearity/ImdAnalyzer.h"
#include "core/aetherpd/PdFeedback.h"
#include "core/txlinearity/LiveAnalyzer.h"
#include <QByteArrayView>
#include <QtEndian>
#include <QCryptographicHash>
#include <QFile>
#include <QCoreApplication>
#include <QNetworkDatagram>
#include <QUdpSocket>
#include <QHostAddress>
#include <optional>
#include <algorithm>
#include <string_view>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <source_location>
#include <span>
#include <thread>
#include <vector>

namespace {
using namespace AetherSDR;
using namespace AetherSDR::txlin;
using Packet = FlexPdPackets::Packet;
using Complex = std::complex<double>;
constexpr double kTurn = 2 * std::numbers::pi;
constexpr quint32 kTx = 0x84000001, kIq = 0x20000001;
constexpr int kSize = 16384;
constexpr int kFrames = 4;

void check(bool ok, std::source_location where = std::source_location::current())
{
    if (!ok) {
        std::cerr << "failed line " << where.line() << '\n';
        std::exit(1);
    }
}

// Offline timings use a fixed sample count. Sort only after processing ends.
class Timings {
public:
    explicit Timings(int count) : m_ns(count) {}

    void record(int index, std::chrono::steady_clock::time_point start)
    {
        const auto elapsed = std::chrono::steady_clock::now() - start;
        m_ns[index] = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    }

    void report(std::string_view label)
    {
        std::ranges::sort(m_ns);
        const size_t count = m_ns.size();
        const auto late = std::ranges::lower_bound(m_ns, 5333333);
        std::cout << label << " ns p50 " << m_ns[count / 2] << " p95 " << m_ns[count * 95 / 100]
                  << " p99 " << m_ns[count * 99 / 100] << " max " << m_ns.back()
                  << " missed " << (m_ns.end() - late) << '\n';
    }

private:
    std::vector<qint64> m_ns;
};

// Optional socket fixture. Both peers are local ephemeral endpoints. No
// address, port or radio discovery option is accepted.
class Loopback {
public:
    Loopback()
    {
        check(m_peer.bind(QHostAddress(QHostAddress::LocalHost), 0));
        check(m_host.bind(QHostAddress(QHostAddress::LocalHost), 0));
    }
    void transfer(Packet& packet, bool outbound)
    {
        QUdpSocket& sender = outbound ? m_host : m_peer;
        QUdpSocket& receiver = outbound ? m_peer : m_host;
        const auto start = std::chrono::steady_clock::now();
        const auto bytes = qint64(packet.size());
        check(sender.writeDatagram(reinterpret_cast<const char*>(packet.data()), bytes,
                                   QHostAddress::LocalHost, receiver.localPort()) == bytes);
        check(receiver.hasPendingDatagrams() || receiver.waitForReadyRead(100));
        check(receiver.pendingDatagramSize() == bytes);
        QHostAddress host;
        quint16 port{};
        Packet arrived{};
        check(receiver.readDatagram(reinterpret_cast<char*>(arrived.data()), bytes, &host, &port) == bytes);
        check(host.isLoopback() && port == sender.localPort() && packet == arrived);
        packet = arrived;
        const auto elapsed = std::chrono::steady_clock::now() - start;
        m_max = std::max(m_max, std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed));
        ++m_packets;
    }
    void report() const
    {
        std::cout << "loopback datagrams " << m_packets << " worst transfer ns " << m_max.count() << '\n';
    }

private:
    QUdpSocket m_host, m_peer;
    std::chrono::nanoseconds m_max{};
    int m_packets{};
};

Packet packet(int index, bool iq)
{
    Packet data{};
    auto* p = data.data();
    const quint64 stamp = quint64(index) * 128 * 1000000000000ULL / (iq ? 48000 : 24000);
    qToBigEndian<quint32>(0x18600107u | ((index & 15) << 16), p);
    qToBigEndian<quint32>(iq ? kIq : kTx, p + 4);
    qToBigEndian<quint32>(0x1c2d, p + 8);
    qToBigEndian<quint32>(iq ? 0x534c02e4 : 0x534c03e3, p + 12);
    qToBigEndian<quint32>(100 + stamp / 1000000000000ULL, p + 16);
    qToBigEndian<quint64>(stamp % 1000000000000ULL, p + 20);
    return data;
}

void ownership()
{
    for (bool independent : {false, true}) {
        PdFeedback owner;
        PdFeedback::Path path{7, 2, 3, 0, independent, false, true, true};
        const PdFeedback::Receiver original{10, 1, 15, 0, 192000, false, false};
        path.radioApd = PdFeedback::RadioApd::Disabled;
        check(!owner.prepare(path, original));
        path.lan = true;
        if (!independent) {
            check(!owner.prepare(path, original));
            path.borrowAllowed = true;
        }
        path.externalAmp = true;
        check(!owner.prepare(path, original));
        path.postAmp = true;
        path.nativeActive = true;
        check(!owner.prepare(path, original));
        path.nativeActive = false;
        path.radioApd = PdFeedback::RadioApd::Unknown;
        check(!owner.prepare(path, original));
        path.radioApd = PdFeedback::RadioApd::Enabled;
        check(!owner.prepare(path, original));
        path.radioApd = independent ? PdFeedback::RadioApd::Disabled : PdFeedback::RadioApd::Unsupported;
        path.waveformBusy = true;
        check(!owner.prepare(path, original));
        path.waveformBusy = false;
        const auto wanted = owner.prepare(path, original);
        check(wanted && !owner.ready(7, original) && owner.ready(7, *wanted));
        check(!owner.prepare(path, original));
        check(!owner.release(6, *wanted, true));
        check(!owner.release(7, *wanted, false));
        auto changed = *wanted;
        changed.gain = 20;
        auto expected = original;
        expected.gain = 20;
        check(owner.release(7, changed, true) == expected);
    }

    DesktopPd engine;
    check(engine.start(1, false, 0, false));
    DesktopPd::SampleBlock block;
    check(engine.process(1, 0, {}, block));
    DesktopPd::SampleBlock raw{1, 0, 10};
    raw.iq.fill({.5f, -.25f});
    check(engine.feedback(raw));
    {
        IqStreamCapture capture(2, "synthetic");
        LiveMonitor live;
        live.setStepped();
        live.setRunning(true);
        OnAirRecorder recorder;
        PdMonitorReader reader(1, 2, {LiveMode::Voice, 0, 200, 2800});
        int frames = 0;
        capture.setFrameCallback([&](const CaptureFrame& frame) {
            check(frame.feedback.front() == std::complex<float>(.25f, -.125f));
            check(frame.sampleRateHz == 48000 && frame.centerFreqHz == 7150000);
            ++frames;
        });
        check(capture.start({48000, 128, 7150000}));
        capture.setGateOpen(true);
        check(reader.drain(engine, capture, live, recorder) == 1 && frames == 1);
    }
    raw.index = 1;
    check(engine.feedback(raw));
    engine.stop();
    check(!engine.readMonitor(1, block));
    check(!engine.start(1, false, 0, false));
}

// Each file record starts with a big-endian monotonic nanosecond timestamp
// and a 32-bit byte count. Never feed uncalibrated receive samples to a PA.
void replayIq(const QString& path)
{
    QFile file(path);
    check(file.open(QIODevice::ReadOnly));
    std::optional<FlexPdPackets> wire;
    QCryptographicHash digest(QCryptographicHash::Sha256);
    qint64 last = -1;
    quint64 packets = 0, blocks = 0, pairs = 0;
    double peak = 0;
    while (!file.atEnd()) {
        const QByteArray metadata = file.read(12);
        check(metadata.size() == 12 && ++packets <= 1000000);
        const qint64 arrival = qFromBigEndian<qint64>(metadata.constData());
        const quint32 length = qFromBigEndian<quint32>(metadata.constData() + 8);
        check(arrival >= 0 && arrival >= last && length >= 36 && length <= 4096);
        last = arrival;
        const QByteArray data = file.read(length);
        check(data.size() == length);
        const auto* bytes = reinterpret_cast<const unsigned char*>(data.constData());
        if (!wire) {
            const quint32 stream = qFromBigEndian<quint32>(bytes + 4);
            check(stream != 0);
            wire.emplace(1, kTx, stream);
        }
        check(wire->feedback(1, {bytes, length}, arrival, 0, [&](const DesktopPd::SampleBlock& block) {
            check(block.index == blocks && block.session == 1);
            ++blocks;
            std::array<char, 128 * 8> output{};
            for (size_t i = 0; i < block.iq.size(); ++i) {
                const auto value = block.iq[i];
                peak = std::max(peak, std::abs(Complex(value)));
                qToLittleEndian(std::bit_cast<quint32>(value.real()), output.data() + i * 8);
                qToLittleEndian(std::bit_cast<quint32>(value.imag()), output.data() + i * 8 + 4);
            }
            digest.addData(QByteArrayView(output.data(), output.size()));
            return true;
        }));
        pairs += (length - 28 - ((bytes[0] & 4) ? 4 : 0)) / 8;
    }
    check(packets >= 2 && blocks > 0 && pairs / 128 == blocks && peak > 0);
    std::cout << "RX packets " << packets << " pairs " << pairs << " blocks " << blocks
              << " tail " << pairs % 128 << " raw peak " << peak << " complete block SHA256 "
              << digest.result().toHex().constData() << '\n';
}

void feedbackBoundaries()
{
    constexpr int kPairs = 176;
    const auto makeFrame = [](int index) {
        std::array<unsigned char, 32 + 8 * kPairs> data{};
        const Packet source = packet(index, true);
        std::copy_n(source.begin(), 28, data.begin());
        qToBigEndian<quint32>(0x1c600000u | ((index & 15) << 16) | (data.size() / 4), data.data());
        qToBigEndian<quint64>(quint64(index) * kPairs * 1000000000000ULL / 48000, data.data() + 20);
        for (int i = 0; i < kPairs; ++i) {
            const float sample = float(index * kPairs + i) / 4096;
            qToLittleEndian(std::bit_cast<quint32>(sample), data.data() + 28 + i * 8);
            qToLittleEndian(std::bit_cast<quint32>(-sample), data.data() + 32 + i * 8);
        }
        return data;
    };
    FlexPdPackets wire(1, kTx, kIq);
    size_t n = 0;
    const auto consume = [&](const DesktopPd::SampleBlock& block) {
        check(block.session == 1 && block.index == n / 128);
        check(block.arrivalNs == qint64(n / kPairs) * 3666667);
        for (const auto& value : block.iq) {
            const float sample = float(n++) / 4096;
            check(value.real() == sample && value.imag() == -sample);
        }
        return true;
    };
    for (int i = 0; i < 17; ++i) {
        check(wire.feedback(1, makeFrame(i), i * 3666667LL, 0, consume));
    }
    check(n == 23 * 128);
    check(!wire.feedback(1, makeFrame(18), 66000000, 0, consume));
    check(!wire.feedback(1, makeFrame(17), 67000000, 0, consume));
    n = 0;
    FlexPdPackets stale(1, kTx, kIq);
    check(stale.feedback(1, makeFrame(0), 0, 22000000, consume));
    check(!stale.feedback(1, makeFrame(1), 3666667, 0, consume));
    check(n == 128);
}

void faults()
{
    DesktopPd::Audio audio{};
    DesktopPd::SampleBlock block{};
    Packet result{};
    const auto accept = [](const DesktopPd::SampleBlock&) { return true; };
    for (int index : {0, 2, 3}) {
        FlexPdPackets wire(1, kTx, kIq);
        check(wire.feedback(1, packet(0, true), 1, 0, accept));
        check(!wire.feedback(1, packet(index, true), 2, 0, accept));
        check(!wire.clockPacket(1, packet(0, false), 3, 0));
    }
    FlexPdPackets queued(1, kTx, kIq);
    check(!queued.clockPacket(1, packet(0, false), 1, 5333333));
    FlexPdPackets nearDeadline(1, kTx, kIq);
    check(nearDeadline.clockPacket(1, packet(0, false), 1000, 5000000));
    check(!nearDeadline.rawReturn({1, 0, 1000}, 10, 0, result, 401000));
    FlexPdPackets delayed(1, kTx, kIq);
    check(delayed.feedback(1, packet(0, true), 0, 0, accept));
    check(!delayed.feedback(1, packet(1, true), 26000000, 0, accept));
    FlexPdPackets paused(1, kTx, kIq);
    check(paused.clockPacket(1, packet(0, false), 1000, 0));
    check(!paused.rawReturn({1, 0, 1000}, 10, 20652852000, result, 20653852));
    check(!paused.clockPacket(1, packet(1, false), 20653853, 0));
    FlexPdPackets stale(1, kTx, kIq);
    check(!stale.clockPacket(1, packet(0, false), 1, 25000001));
    FlexPdPackets wire(1, kTx, kIq);
    check(wire.clockPacket(1, packet(0, false), 1, 0));
    wire.close();
    check(!wire.rawReturn({1, 0, 1}, 10, 0, result, 10));
    DesktopPd first, other;
    check(first.start(1, false, 0, true));
    check(!other.start(2, false, 0, true));
    for (int i = 0; i < 8; ++i) {
        check(first.process(1, i, audio, block));
    }
    check(!first.process(1, 9, audio, block));
    check(first.status().state == DesktopPd::State::Fault);
    first.stop();
    check(!first.process(1, 10, audio, block));
    check(other.start(2, false, 0, true));
    check(!other.process(1, 10, audio, block));
    check(!other.observe(2, false, false, true, false));
    check(!other.process(2, 11, audio, block));
    other.stop();
    check(other.start(3, false, 0, true, DesktopPd::LossPolicy::AudioBypass));
    check(other.observe(3, false, false, false, true));
    check(other.status().state == DesktopPd::State::Degraded);
    check(!other.observe(3, false, true, false, false));
    other.stop();
    check(other.start(4, false, 0, true, DesktopPd::LossPolicy::AudioBypass));
    FlexPdPackets ordinary(4, kTx, kIq, &other);
    check(!ordinary.feedback(4, packet(0, true), 1, 25000001, accept));
    check(other.status().state == DesktopPd::State::Degraded);
    check(!ordinary.feedback(4, packet(0, true), 2, 0, accept));
    check(ordinary.clockPacket(4, packet(0, false), 3, 0));
    check(other.process(4, 3, audio, block));
    check(ordinary.rawReturn(block, 10, 0, result, 4));
    other.stop();
    for (bool strict : {false, true}) {
        const int key = strict ? 6 : 5;
        check(other.start(key, false, 0, true, strict ? DesktopPd::LossPolicy::BenchAbort
                                                      : DesktopPd::LossPolicy::AudioBypass));
        check(other.process(key, 1, audio, block));
        block.iq.back() = {1.f, 0.f};
        check(!other.feedback(block));
        check(other.status().state == (strict ? DesktopPd::State::Fault : DesktopPd::State::Degraded));
        other.stop();
    }
}

void speechReport(std::span<const std::complex<float>> signal, bool lower)
{
    LiveAnalyzer analyzer;
    LiveConfig config;
    config.source = LiveSource::RadioOutput;
    config.sampleRateHz = 24000;
    config.passband = {LiveMode::Voice, 0, lower ? -2900. : 100., lower ? -100. : 2900.};
    analyzer.configure(config);
    txlin::LiveSnapshot report;
    unsigned seed = 13;
    std::array<std::complex<float>, 800> block;
    const auto noise = [&] {
        seed = seed * 1664525u + 1013904223u;
        return float(((seed >> 8) / 16777216. - .5) * .00002);
    };
    for (size_t frame = 0; frame < 60 + signal.size() / block.size(); ++frame) {
        if (frame == 60) {
            analyzer.setKeyed(true);
        }
        for (size_t i = 0; i < block.size(); ++i) {
            block[i] = {noise(), noise()};
            if (frame >= 60) {
                block[i] += signal[(frame - 60) * block.size() + i];
            }
        }
        const auto now = 1000000 + frame * 1000 / 30;
        analyzer.push(block, now);
        analyzer.snapshot(now, 1. / 30, report);
    }
    std::cout << "speech valid " << report.figuresValid << " occupied " << report.occupiedHz()
              << " average " << report.averageDbfs << " floor " << report.noiseFloorDb << '\n';
    for (const auto& side : {report.lower, report.upper}) {
        std::cout << "side valid " << side.valid << " shoulder " << side.shoulderDb
                  << " adjacent valid " << side.adjacentValid << " adjacent " << side.adjacentDb
                  << " floor limited " << side.limitedByFloor << " contaminated " << side.otherSignals << '\n';
    }
    check(report.figuresValid);
}

// Two waveform slots of synthetic buffering allow the modeled PA to produce
// samples before their scheduled delivery. This is not a measured TX delay.
class PairedDelivery {
public:
    void append(const Packet& packet)
    {
        check(m_pending + 128 <= m_bytes.size() / 8);
        std::memcpy(m_bytes.data() + m_pending * 8, packet.data() + 28, 128 * 8);
        m_pending += 128;
        m_peak = std::max(m_peak, m_pending);
    }

    void deliverBefore(qint64 next, std::span<const qint64> times, FlexPdPackets& wire, DesktopPd& engine)
    {
        while (m_index < times.size() && times[m_index] < next) {
            check(m_pending >= kPairs);
            std::array<unsigned char, 32 + kPairs * 8> frame{};
            const Packet header = packet(int(m_index), true);
            std::copy_n(header.begin(), 28, frame.begin());
            qToBigEndian<quint32>(0x1c600000u | ((m_index & 15) << 16) | frame.size() / 4, frame.data());
            const quint64 ps = m_index * kPairs * 1000000000000ULL / 48000;
            qToBigEndian<quint32>(100 + ps / 1000000000000ULL, frame.data() + 16);
            qToBigEndian<quint64>(ps % 1000000000000ULL, frame.data() + 20);
            std::copy_n(m_bytes.begin(), kPairs * 8, frame.begin() + 28);
            check(wire.feedback(42, frame, 1000000 + times[m_index], 2000,
                                [&](const DesktopPd::SampleBlock& block) { return engine.feedback(block); }));
            ++m_index;
            m_pending -= kPairs;
            std::memmove(m_bytes.data(), m_bytes.data() + kPairs * 8, m_pending * 8);
        }
    }

    void report() const
    {
        std::cout << "paired IQ packets " << m_index << " peak queued pairs " << m_peak
                  << " discarded at stop " << m_pending << '\n';
    }

private:
    static constexpr size_t kPairs = 176;
    std::array<unsigned char, 1024 * 8> m_bytes{};
    size_t m_index{}, m_pending{}, m_peak{};
};

LinearityResult simulate(bool lower, bool learn, int toneStart, const QByteArray& voice, bool stress, bool sockets,
                         std::span<const qint64> intervals, std::span<const qint64> iqTimes)
{
    DesktopPd engine;
    PdFeedback owner;
    PdFeedback::Path path{42, 2, 3, 0, true, false, true, true};
    path.lan = true;
    path.radioApd = PdFeedback::RadioApd::Disabled;
    const PdFeedback::Receiver original{10, 1, 15, 0, 192000, false, false};
    const auto requested = owner.prepare(path, original);
    check(requested && owner.ready(path.key, *requested));
    check(engine.start(path.key, lower, -1000, learn, stress ? DesktopPd::LossPolicy::AudioBypass
                                                            : DesktopPd::LossPolicy::BenchAbort));
    FlexPdPackets wire(42, kTx, kIq, &engine);
    std::optional<Loopback> link;
    if (sockets) {
        link.emplace();
    }
    std::array<Complex, 1234> delay{};
    Complex memory{}, lastSampler{};
    unsigned noiseSeed = 29;
    const auto samplerNoise = [&] {
        noiseSeed = noiseSeed * 1664525u + 1013904223u;
        return .00002 * ((noiseSeed >> 8) / 16777216. - .5);
    };
    std::array<Complex, 32> paHistory{};
    std::array<double, 32> taps{};
    for (int i = 0; i < 32; ++i) {
        const double a = std::numbers::pi * (i - 15.5);
        taps[i] = std::sin(a) / a * (.5 + .5 * std::cos(a / 16));
    }
    unsigned seed = 7;
    double lp = 0, env = .5;
    int tick = 0;
    std::vector<std::complex<float>> capture;
    DesktopPd::SampleBlock drive;
    std::array<DesktopPd::SampleBlock, 10> tail{};
    std::array<DesktopPd::Audio, 4> audioTail{};
    const bool brief = toneStart < 950;
    const int kStart = brief ? 1300 : 3200;
    const int voiceStart = kStart + kFrames * kSize / 128;
    const int end = voiceStart + int(voice.size() / 256);
    // Feed the stock PC voice processor once, outside the return deadline.
    // 24 kHz mono fixture -> canonical stereo -> 48 kHz strip -> 24 kHz PCM.
    TxVoiceProcessor voiceProcessor;
    check(voiceProcessor.prepare(24000, 128));
    voiceProcessor.setMicGain(1);
    std::vector<float> pcm;
    pcm.reserve((end + 32) * 128);
    for (int index = 0; index < end + 32 && pcm.size() < size_t(end * 128); ++index) {
        std::array<float, 256> stereo{};
        for (int j = 0; j < 128; ++j) {
            const int t = index * 128 + j;
            seed = seed * 1664525u + 1013904223u;
            lp = .7 * lp + .3 * ((seed >> 8) / 16777216. - .5);
            if (t % 2400 == 0) {
                seed = seed * 1664525u + 1013904223u;
                env = .2 + .8 * ((seed >> 8) / 16777216.);
            }
            const double phase = kTurn * t / 24000;
            float sample = index < toneStart ? 4 * env * lp
                : .35 * (std::cos(710 * phase) + std::cos(1900 * phase));
            if (index >= end) {
                sample = 0;
            } else if (index >= voiceStart) {
                sample = qFromLittleEndian<qint16>(voice.data() + (index - voiceStart) * 256 + j * 2) / 32768.f;
            }
            stereo[2*j] = stereo[2*j + 1] = std::clamp(sample, -1.f, 1.f);
        }
        QByteArray input(reinterpret_cast<const char*>(stereo.data()), sizeof(stereo));
        if (!voiceProcessor.processCapturedFloat32(input)) {
            continue;
        }
        check(input.size() % 4 == 0);
        for (qsizetype i = 0; i < input.size(); i += 4) {
            qint16 sample;
            std::memcpy(&sample, input.constData() + i, sizeof(sample));
            pcm.push_back(sample / 32768.f);
        }
    }
    check(pcm.size() >= size_t(end * 128));
    PairedDelivery paired;
    Timings dispatch(end), cycle(end);
    const auto epoch = std::chrono::steady_clock::now();
    qint64 elapsedNs = 0;
    int lateCycles = 0;
    for (int index = 0; index < end; ++index) {
        if (!intervals.empty() && index > 0) {
            elapsedNs += intervals[(index - 1) % intervals.size()];
            std::this_thread::sleep_until(epoch + std::chrono::nanoseconds(elapsedNs));
        }
        const auto cycleStart = std::chrono::steady_clock::now();
        Packet clock = packet(index, false);
        if (link) {
            link->transfer(clock, false);
        }
        DesktopPd::Audio samples{};
        std::copy_n(pcm.begin() + index * 128, 128, samples.begin());
        const qint64 jitter = stress ? (index % 3 - 1) * 200000 : 0;
        const qint64 now = 1000000 + (intervals.empty() ? qint64(index) * 5333333 + jitter : elapsedNs);
        const auto start = std::chrono::steady_clock::now();
        check(wire.clockPacket(42, clock, now, 1000));
        audioTail[index % 4] = samples;
        check(engine.process(42, now, samples, drive));
        Packet returned{};
        check(wire.rawReturn(drive, 100 + now / 1000000000, (now % 1000000000) * 1000, returned, now + 100000));
        if (link) {
            link->transfer(returned, true);
        }
        dispatch.record(index, start);
        check(qFromBigEndian<quint32>(returned.data() + 4) == kTx);
        for (int half = 0; half < 2; ++half) {
            Packet feedback = packet(index * 2 + half, true);
            for (int j = 0; j < 64; ++j) {
                const int offset = half * 64 + j;
                const auto* p = returned.data() + 28 + 8 * offset;
                const Complex x(std::bit_cast<float>(qFromBigEndian<quint32>(p)),
                                std::bit_cast<float>(qFromBigEndian<quint32>(p + 4)));
                check(x == Complex(drive.iq[offset]));
                const double power = std::norm(x);
                const Complex pa = x * std::polar(std::pow(1 + power * power, -.25),
                                                   .25 * power / (1 + power)) + .01 * memory;
                memory = power * x;
                if (index >= kStart) {
                    capture.emplace_back(pa);
                }
                std::move_backward(paHistory.begin(), paHistory.end() - 1, paHistory.end());
                paHistory[0] = pa;
                Complex interpolated{};
                for (size_t i = 0; i < taps.size(); ++i) {
                    interpolated += taps[i] * paHistory[i];
                }
                for (const Complex& point : {interpolated, paHistory[15]}) {
                    Complex y = delay[tick % delay.size()] * std::polar(.6, -kTurn * 999.95 * tick / 48000);
                    if (stress) {
                        // 0.25 ppm over this fixture stays within one ADC sample.
                        const double fraction = tick * .25e-6;
                        const Complex delayed = (1 - fraction) * y + fraction * lastSampler;
                        lastSampler = y;
                        const double phaseStep = index >= 1700 ? .04 : 0;
                        const double gain = index >= 2200 ? .98 : 1.;
                        y = delayed * std::polar(gain, phaseStep) + Complex(samplerNoise(), samplerNoise());
                    }
                    delay[tick++ % delay.size()] = point;
                    auto* dest = feedback.data() + 28 + (tick - 1) % 128 * 8;
                    qToLittleEndian(std::bit_cast<quint32>(float(y.real())), dest);
                    qToLittleEndian(std::bit_cast<quint32>(float(y.imag())), dest + 4);
                }

            }
            if (!iqTimes.empty()) {
                paired.append(feedback);
                continue;
            }
            if (link) {
                link->transfer(feedback, false);
            }
            check(wire.feedback(42, feedback, now, 2000, [&](const DesktopPd::SampleBlock& raw) {
                tail[raw.index % 10] = raw;
                return engine.feedback(raw);
            }));
        }
        if (!iqTimes.empty()) {
            paired.deliverBefore(elapsedNs + intervals[index], iqTimes, wire, engine);
        }
        cycle.record(index, cycleStart);
        if (!intervals.empty()) {
            const auto deadline = epoch + std::chrono::nanoseconds(elapsedNs + 5333333);
            lateCycles += std::chrono::steady_clock::now() >= deadline;
        } else if (learn) {
            std::this_thread::sleep_for(std::chrono::milliseconds(brief ? 5 : 2));
        }
    }
    if (link) {
        link->report();
    }
    const auto status = engine.status();
    std::cout << "LSB " << lower << " learn " << learn << " delay " << status.delay
              << " residual " << status.residual << " coherence " << status.coherence << " fits " << status.fits << " flags "
              << status.flags << " state " << int(status.state) << '\n';
    check(engine.monitorDrops() > 0);
    check(!learn || (status.state == DesktopPd::State::Correcting && status.fits > 0
                     && status.flags == 0 && std::abs(status.delay - 663.5) < 2));
    dispatch.report("dispatch");
    cycle.report("cycle");
    if (!intervals.empty()) {
        std::cout << "paced cycle misses including wakeup " << lateCycles << '\n';
        check(lateCycles == 0);
    }
    if (!voice.isEmpty()) {
        speechReport(std::span(capture).subspan(kFrames * kSize), lower);
    } else if (!iqTimes.empty()) {
        paired.report();
    } else if (learn) {
        // Keep the transport counters continuous. Slip the sampler contents by
        // one 128-sample drive block relative to the replayed last four blocks.
        const int next = kStart + kFrames * kSize / 128;
        bool accepted = true;
        for (int packet = 0; packet < 4 && accepted; ++packet) {
            const qint64 now = 1000000 + qint64(next + packet) * 5333333;
            check(engine.process(42, now, audioTail[packet], drive));
            for (int j = 0; j < 2 && accepted; ++j) {
                const int index = (next + packet) * 2 + j;
                auto raw = tail[(index - 10) % 10];
                raw.index = index;
                raw.arrivalNs = now;
                if (lower) {
                    raw.iq.fill({});
                }
                accepted = engine.feedback(raw);
            }
        }
        check(!accepted);
        if (stress) {
            check(engine.status().state == DesktopPd::State::Degraded);
            for (int i = 0; i < 16; ++i) {
                check(engine.process(42, qint64(next + 4 + i) * 5333333, audioTail[i % 4], drive));
                for (const auto& sample : drive.iq) {
                    check(std::abs(sample) <= .700001);
                }
            }
            check(!engine.observe(42, true, false, false, false));
        }
        check(engine.status().state == DesktopPd::State::Fault);
        check(!engine.process(42, 0, {}, drive));
    }
    wire.close();
    engine.stop();
    check(owner.release(path.key, *requested, true) == original);
    TxSpectrumAnalyzer analyzer(kSize, WindowKind::BlackmanHarris7);
    for (int i = 0; i < kFrames; ++i) {
        check(analyzer.accumulate(std::span(capture).subspan(i * kSize, kSize)));
    }
    const auto result = measureTwoTone(analyzer, 24000, {}, false);
    check(result.valid && result.products.size() == 6);
    for (const auto& tone : {result.tone1, result.tone2}) {
        const int image = analyzer.freqToBin(-tone.freqHz, 24000);
        const auto peak = interpolatePeak(analyzer.powerSpectrum(), image - 3, image + 3, 24000);
        check(peak.valid && peak.powerDb < tone.powerDb - 50);
    }
    check(std::abs(result.tone1.freqHz - (lower ? -1900 : 710)) < 1);
    check(std::abs(result.tone2.freqHz - (lower ? -710 : 1900)) < 1);
    std::cout << "tone " << result.tone1.powerDb << ' ' << result.tone2.powerDb << " products ";
    for (const auto& product : result.products) {
        std::cout << product.dbcPerTone << ' ';
    }
    std::cout << '\n';
    return result;
}

// The way the application runs it: one engine over many keys, 192 kHz feedback in
// the analyzer's blocks, late by the radio's reserve and the network, and a curve
// that outlives the unkey. Returns the tones of `measureFrom` on, at 24 kHz.
struct LivePa {
    std::array<Complex, 64> history{};
    std::array<std::array<double, 64>, 8> taps{};
    std::vector<std::complex<float>> late;   // what the receiver has still to deliver
    Complex memory{};
    qint64 tick{};
    LivePa()
    {
        for (int phase = 0; phase < 8; ++phase) {
            for (int i = 0; i < 64; ++i) {
                const double x = i - 32 + phase / 8.;
                const double sinc = x == 0 ? 1 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
                taps[phase][i] = sinc * (.5 + .5 * std::cos(std::numbers::pi * x / 33));
            }
        }
    }
    Complex transmit(Complex x)
    {
        const double power = std::norm(x);
        const Complex pa = x * std::polar(std::pow(1 + power * power, -.25), .25 * power / (1 + power))
            + .01 * memory;
        memory = power * x;
        std::move_backward(history.begin(), history.end() - 1, history.end());
        history[0] = pa;
        for (int phase = 0; phase < 8; ++phase) {
            Complex y{};
            for (int i = 0; i < 64; ++i) { y += taps[phase][i] * history[i]; }
            late.emplace_back(y * std::polar(.05, -kTurn * 4999.97 * double(tick++) / 192000));
        }
        return pa;
    }
};

LinearityResult liveKey(DesktopPd& engine, LivePa& pa, int key, double seconds, bool warm, int fault)
{
    check(engine.beginKey(key));
    // 52 ms: a 40 ms reserve, the network and the converters.
    pa.late.assign(192 * 52, {});
    std::vector<std::complex<float>> capture;
    DesktopPd::SampleBlock drive;
    unsigned seed = 7 + key;
    double lp = 0, env = .5;
    const int packets = int(seconds * 24000 / 128);
    const int tones = packets - kFrames * kSize / 128;
    bool sawHeld = false, gap = false;
    for (int index = 0; index < packets; ++index) {
        DesktopPd::Audio audio{};
        for (int j = 0; j < 128; ++j) {
            const int t = index * 128 + j;
            seed = seed * 1664525u + 1013904223u;
            lp = .7 * lp + .3 * ((seed >> 8) / 16777216. - .5);
            if (t % 2400 == 0) { env = .2 + .8 * ((seed >> 8) / 16777216.); }
            const double phase = kTurn * t / 24000;
            audio[j] = float(index < tones - 75 ? std::clamp(4 * env * lp, -1., 1.)
                                                : .35 * (std::cos(710 * phase) + std::cos(1900 * phase)));
        }
        check(engine.process(key, index, audio, drive));
        for (const auto& x : drive.iq) {
            check(std::abs(x) <= .700001);
            const Complex y = pa.transmit(Complex(x));
            if (index >= tones) { capture.emplace_back(y); }
        }
        sawHeld |= engine.status().held;
        if (fault && index == packets / 3) {
            pa.late.erase(pa.late.begin(), pa.late.begin() + 512);
            gap = fault == 1;   // 2: the radio dropped it and nobody noticed
        }
        // The receiver hands over whole blocks of 512, unevenly.
        while (index % 3 && pa.late.size() >= 192 * 52 + 512) {
            engine.feedbackIq(std::span(pa.late).first(512), std::exchange(gap, false));
            pa.late.erase(pa.late.begin(), pa.late.begin() + 512);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(4500));
    }
    const auto status = engine.status();
    std::cout << "live key " << key << " state " << int(status.state) << " delay " << status.delay << " coherence "
              << status.coherence << " residual " << status.residual << " fits " << status.fits << " relearned "
              << status.relearned << " held " << sawHeld << " peak " << status.peakFeedback << '\n';
    check(sawHeld == warm);
    check(status.relearned == (fault ? 1 : 0));
    // The steady tones repeat every 2400 samples. Only the true delay will do.
    check(status.delay == 0 || std::abs(status.delay - 1310.64) < 2);
    engine.endKey(true);
    check(!engine.process(key, 0, {}, drive));
    TxSpectrumAnalyzer analyzer(kSize, WindowKind::BlackmanHarris7);
    for (int i = 0; i < kFrames; ++i) { check(analyzer.accumulate(std::span(capture).subspan(i * kSize, kSize))); }
    return measureTwoTone(analyzer, 24000, {}, false);
}

bool liveOperation()
{
    bool ok = true;
    for (bool lower : {false, true}) {
        const auto make = [&](DesktopPd& engine, bool learn) {
            check(engine.startLive({lower, -5000, 192000, learn}));
        };
        LivePa pa;
        std::optional<DesktopPd> engine(std::in_place);
        make(*engine, false);
        const auto before = liveKey(*engine, pa, 1, 4, false, 0);
        engine.emplace();
        make(*engine, true);
        const auto report = [&](const char* name, const LinearityResult& after, double wanted) {
            check(after.valid && after.products.size() == before.products.size());
            std::cout << (lower ? "LSB " : "USB ") << name << " dBc";
            double was = -200, now = -200;
            for (size_t i = 0; i < before.products.size(); ++i) {
                std::cout << ' ' << before.products[i].dbcPerTone << " -> " << after.products[i].dbcPerTone;
                was = std::max(was, before.products[i].dbcPerTone);
                now = std::max(now, after.products[i].dbcPerTone);
            }
            // The simulated amplifier's own IMD7 is -70 dBc, below what one second of
            // fits can hold. What counts here is the strongest product of any order.
            std::cout << " strongest " << was - now << " dB better" << std::endl;
            ok &= now < wanted;
        };
        report("cold", liveKey(*engine, pa, 2, 9, false, 0), -47.4);
        // Too short to learn anything: the curve of the key before does the work.
        report("warm", liveKey(*engine, pa, 3, 3, true, 0), -47.4);
        report("gap", liveKey(*engine, pa, 4, 15, true, 1), -47.4);
        report("slip", liveKey(*engine, pa, 5, 15, true, 2), -47.4);
        engine->forget();
        report("path changed", liveKey(*engine, pa, 6, 3, false, 0), 0);
    }
    return ok;
}

// The application's worker thread and sockets against a radio on this machine: it
// asks for audio on time, plays what it holds and goes on asking after an unkey.
bool workerOperation()
{
    QUdpSocket radio;
    if (!radio.bind(QHostAddress::LocalHost, FlexWaveformStream::kVitaOutPort)) {
        std::cout << "worker skipped: port 4991 is in use" << std::endl;
        return true;
    }
    FlexPdWorker worker;
    const quint16 port = worker.open(QHostAddress::LocalHost, QHostAddress::LocalHost);
    check(port != 0);
    worker.setStreams(0x84000000, kTx);
    check(worker.configure({false, -5000, 192000, true}));
    int phase = 0;
    worker.source = {};
    const auto speak = [&] {
        std::array<float, 128> audio{};
        for (float& x : audio) { x = float(.5 * std::sin(kTurn * 1000 * phase++ / 24000)); }
        worker.submitAudio(audio);
    };
    int answers = 0, silent = 0, count = -1;
    double positive = 0, negative = 0;
    std::vector<Complex> heard;
    const auto collect = [&] {
        while (radio.hasPendingDatagrams()) {
            QByteArray data(radio.pendingDatagramSize(), 0);
            radio.readDatagram(data.data(), data.size());
            check(data.size() == 28 + 128 * 8);
            const auto* p = reinterpret_cast<const unsigned char*>(data.constData());
            check(qFromBigEndian<quint32>(p + 4) == kTx);
            const int next = (qFromBigEndian<quint32>(p) >> 16) & 15;
            check(count < 0 || next == (count + 1) % 16);
            count = next;
            ++answers;
            double power = 0;
            for (int i = 0; i < 128; ++i) {
                const Complex x(std::bit_cast<float>(qFromBigEndian<quint32>(p + 28 + i * 8)),
                                std::bit_cast<float>(qFromBigEndian<quint32>(p + 32 + i * 8)));
                power += std::norm(x);
                heard.push_back(x);
            }
            silent += power == 0;
        }
    };
    const auto request = [&](int packets, bool audio) {
        auto next = std::chrono::steady_clock::now();
        for (int i = 0; i < packets; ++i) {
            if (audio) { speak(); }
            const Packet ask = packet(i, false);
            radio.writeDatagram(reinterpret_cast<const char*>(ask.data()), ask.size(), QHostAddress::LocalHost, port);
            std::this_thread::sleep_until(next += std::chrono::microseconds(5333));
            collect();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        collect();
    };
    request(20, true);
    check(answers == 0);   // not keyed
    worker.key(1);
    request(200, true);
    check(answers == 200 + FlexPdWorker::kReservePackets && silent >= FlexPdWorker::kReservePackets);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    const auto status = worker.status();
    std::cout << "worker answered " << status.txPackets << " worst answer ms " << status.worstAnswerMs
              << " empty " << status.emptyBlocks << " peak " << status.peakDrive << std::endl;
    check(status.keyed && status.txPackets == 200 && status.sendErrors == 0);
    for (size_t i = heard.size() - 4800; i < heard.size(); ++i) {
        positive += std::norm(heard[i]);
        negative += std::norm(heard[i] - .5 * std::polar(1., std::arg(heard[i])));
    }
    check(negative < positive * 1e-3);   // one steady amplitude: a single sideband
    worker.unkey(true);
    answers = 0;
    request(50, true);
    check(answers == 0);   // the radio goes on asking; answering would keep it on the air
    worker.key(2);
    request(10, true);
    check(answers == 10 + FlexPdWorker::kReservePackets);
    worker.close();
    answers = 0;
    request(5, true);
    check(answers == 0);
    return true;
}

// The application's session against a radio made of its status lines: who keys,
// what the slice looks like to the app, and what the radio is told.
bool sessionOperation()
{
    QUdpSocket radio;
    if (!radio.bind(QHostAddress::LocalHost, FlexWaveformStream::kVitaOutPort)) {
        std::cout << "session skipped: port 4991 is in use" << std::endl;
        return true;
    }
    constexpr quint32 kMe = 0x4f3e207e;
    FlexDesktopPd pd;
    QStringList told;
    FlexDesktopPd::Reply created;
    quint16 port = 0;
    pd.setRadio({[&](const QString& command, FlexDesktopPd::Reply reply) {
        told << command;
        if (command.startsWith("waveform create")) { created = reply; }
        if (const auto at = command.indexOf("udpport="); at > 0) { port = command.mid(at + 8).toUShort(); }
        return true;
    }, QHostAddress(QHostAddress::LocalHost), kMe});
    PredistortionStatus status;
    std::vector<SliceObservation> echoes;
    QObject::connect(&pd, &FlexDesktopPd::statusChanged, [&](const PredistortionStatus& now) { status = now; });
    QObject::connect(&pd, &FlexDesktopPd::observed, [&](const SliceObservation& now) { echoes.push_back(now); });
    PredistortionPath path;
    path.sliceId = 0;
    path.rxLowHz = 100;
    path.rxHighHz = 2800;
    path.txLowHz = 100;
    path.txHighHz = 2900;
    path.txMinusCenterHz = -5000;
    path.feedbackRateHz = 48000;
    const auto reported = [&](const QString& mode) {
        SliceObservation slice;
        slice.sliceId = 0;
        slice.values.mode = mode;
        slice.values.filterLow = 300;
        pd.mask(slice);
        return slice;
    };
    const auto engage = [&] {
        check(pd.request({PredistortionRequest::Action::Engage, path, true}));
        created(0, QStringLiteral("tx_stream_in_id=0x%1 rx_stream_in_id=0x84000000").arg(kTx, 8, 16, QLatin1Char('0')));
        const auto slice = reported(FlexDesktopPd::kMode);
        check(slice.values.mode == "USB" && slice.values.filterLow == 100);
        check(status.state == PredistortionStatus::State::Waiting);
    };
    engage();
    const auto line = pd.lineTap();
    const auto interlock = [&](const QString& body) { line(CommandParser::parseLine("S0|interlock " + body + "\n")); };
    const auto answers = [&](int packets) {
        int count = 0;
        for (int i = 0; i < packets; ++i) {
            const Packet ask = packet(i, false);
            radio.writeDatagram(reinterpret_cast<const char*>(ask.data()), ask.size(), QHostAddress::LocalHost, port);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        for (; radio.hasPendingDatagrams(); ++count) { radio.receiveDatagram(); }
        return count;
    };
    const QString mine = QStringLiteral("tx_client_handle=0x%1 ").arg(kMe, 8, 16, QLatin1Char('0'));
    check(answers(5) == 0);
    interlock("tx_client_handle=0x11111111 state=TRANSMITTING source=SW");
    check(answers(5) == 0);      // another client's
    interlock("state=READY");
    interlock(mine + "state=TRANSMITTING source=TUNE");
    check(answers(5) == 0);
    interlock("state=READY source=");
    interlock(mine + "state=PTT_REQUESTED source=SW");
    interlock("state=TRANSMITTING");
    check(answers(10) == 10 + FlexPdWorker::kReservePackets);
    // Off in the middle: this transmission goes on, and the mode stays.
    told.clear();
    check(pd.request({}));
    check(told.isEmpty() && pd.engaged() && answers(5) == 5);
    check(pd.takeMode(0, "AM") && told.isEmpty() && echoes.back().values.mode == "USB");
    interlock("state=UNKEY_REQUESTED");
    check(answers(10) == 0);
    interlock("state=READY");
    for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
         pd.engaged() && std::chrono::steady_clock::now() < end;) { QCoreApplication::processEvents(); }
    check(!pd.engaged() && told.size() == 3 && told[0] == "slice set 0 mode=USB" && told[1] == "filt 0 100 2800"
          && told[2].startsWith("waveform remove AetherPD"));
    check(reported("USB").values.filterLow == 300);
    engage();
    check(pd.takeMode(0, "LSB") && echoes.back().values.mode == "LSB" && echoes.back().values.filterLow == -2800);
    told.clear();
    check(reported("DIGU").values.mode == "DIGU" && !pd.engaged() && !status.reason.isEmpty());
    check(told.size() == 1);     // changed elsewhere: only the waveform goes
    std::cout << "session passed" << std::endl;
    return true;
}
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "session") {
        QCoreApplication app(argc, argv);
        return sessionOperation() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "worker") {
        return workerOperation() ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && std::string_view(argv[1]) == "live") {
        return liveOperation() ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 3 && std::string_view(argv[1]) == "iq") {
        replayIq(QString::fromLocal8Bit(argv[2]));
        return EXIT_SUCCESS;
    }
    const std::string_view mode = argc == 2 ? argv[1] : "";
    const bool paired = argc == 3 && std::string_view(argv[1]) == "paired";
    const bool brief = paired || mode == "short" || mode == "late";
    const int toneStart = brief ? (mode == "late" ? 725 : 650) : 950;
    QByteArray voice;
    const bool stress = argc == 2 && std::string_view(argv[1]) == "stress";
    const bool sockets = argc == 2 && std::string_view(argv[1]) == "loopback";
    std::vector<qint64> intervals, iqTimes;
    if (paired || (argc == 3 && std::string_view(argv[1]) == "cadence")) {
        QFile file(QString::fromLocal8Bit(argv[2]));
        check(file.open(QIODevice::ReadOnly) && file.size() <= 65536);
        const QByteArray data = file.read(65537);
        check(data.size() <= 65536);
        const auto items = data.simplified().split(' ');
        constexpr qsizetype kClocks = 2250;
        constexpr qsizetype kDaxPackets = 3273;
        constexpr qint64 kBufferNs = 2LL * 128 * 1000000000 / 24000;
        check(items.size() == (paired ? kClocks + kDaxPackets : 1500));
        for (qsizetype i = 0; i < items.size(); ++i) {
            bool ok = false;
            const qint64 ns = items[i].toLongLong(&ok);
            check(ok && ns >= -10000000 && ns <= 10000000);
            if (paired && i == 0) {
                check(ns == 0);
            } else if (paired && i >= kClocks) {
                check(i == kClocks || ns > 0);
                iqTimes.push_back((i == kClocks ? kBufferNs : iqTimes.back()) + ns);
            } else {
                check(ns > 0);
                intervals.push_back(ns);
            }
        }
    } else {
        check(argc <= 2);
    }
    if (argc == 2 && !brief && !stress && !sockets) {
        QFile file(QString::fromLocal8Bit(argv[1]));
        check(file.open(QIODevice::ReadOnly) && file.size() == 468502);
        const QByteArray wav = file.readAll();
        check(QCryptographicHash::hash(wav, QCryptographicHash::Sha256).toHex()
              == "0b4bc13f5489bd90dd52b2f949c373d23bafc70c8e8f5b0dcd28e19ebeec4afe");
        voice = wav.mid(46);
    }
    ownership();
    feedbackBoundaries();
    faults();
    bool qualified = true;
    for (bool lower : {false, true}) {
        const auto before = simulate(lower, false, toneStart, voice, stress, sockets, intervals, iqTimes);
        const auto after = simulate(lower, true, toneStart, voice, stress, sockets, intervals, iqTimes);
        check(std::abs(before.tone1.powerDb - after.tone1.powerDb) < .25);
        check(std::abs(before.tone2.powerDb - after.tone2.powerDb) < .25);
        for (size_t i = 0; i < before.products.size(); ++i) {
            const double gain = before.products[i].dbcPerTone - after.products[i].dbcPerTone;
            const ImdProduct& product = after.products[i];
            const double minimum = product.order == 3 ? 15 : -1;
            const bool ok = !before.products[i].limitedByNoiseFloor && !product.limitedByNoiseFloor
                && std::isfinite(gain) && gain >= minimum;
            std::cout << "IMD" << product.order << (product.upper ? " upper" : " lower")
                      << " gain " << gain << (ok ? " pass" : " FAIL") << '\n';
            qualified &= ok;
        }
    }
    return qualified ? EXIT_SUCCESS : EXIT_FAILURE;
}
