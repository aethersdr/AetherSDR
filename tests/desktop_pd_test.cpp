#include "core/backends/flex/FlexPdPackets.h"
#include "core/txlinearity/ImdAnalyzer.h"
#include "core/aetherpd/PdFeedback.h"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <source_location>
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
        path.smartSignalActive = true;
        check(!owner.prepare(path, original));
        path.smartSignalActive = false;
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

void faults()
{
    DesktopPd::Audio audio{};
    DesktopPd::SampleBlock block{};
    Packet result{};
    for (int index : {0, 2, 3}) {
        FlexPdPackets wire(1, kTx, kIq);
        check(wire.feedback(1, packet(0, true), 1, 0, block));
        check(!wire.feedback(1, packet(index, true), 2, 0, block));
        check(!wire.microphone(1, packet(0, false), 3, 0, audio));
    }
    FlexPdPackets paused(1, kTx, kIq);
    check(paused.microphone(1, packet(0, false), 1000, 0, audio));
    check(!paused.rawReturn({1, 0, 1000}, 10, 20652852000, result, 20653852));
    check(!paused.microphone(1, packet(1, false), 20653853, 0, audio));
    FlexPdPackets stale(1, kTx, kIq);
    check(!stale.microphone(1, packet(0, false), 1, 25000001, audio));
    FlexPdPackets wire(1, kTx, kIq);
    check(wire.microphone(1, packet(0, false), 1, 0, audio));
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
}

LinearityResult simulate(bool lower, bool learn, bool brief)
{
    DesktopPd engine;
    check(engine.start(42, lower, -1000, learn, false));
    FlexPdPackets wire(42, kTx, kIq);
    std::array<Complex, 1234> delay{};
    Complex memory{};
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
    const int kStart = brief ? 1300 : 3200;
    for (int index = 0; index < kStart + kFrames * kSize / 128; ++index) {
        Packet mic = packet(index, false);
        for (int j = 0; j < 128; ++j) {
            const int t = index * 128 + j;
            seed = seed * 1664525u + 1013904223u;
            lp = .7 * lp + .3 * ((seed >> 8) / 16777216. - .5);
            if (t % 2400 == 0) {
                seed = seed * 1664525u + 1013904223u;
                env = .2 + .8 * ((seed >> 8) / 16777216.);
            }
            const double phase = kTurn * t / 24000;
            const float sample = index < (brief ? 725 : 950) ? 4 * env * lp
                : .35 * (std::cos(710 * phase) + std::cos(1900 * phase));
            qToBigEndian(std::bit_cast<quint32>(sample), mic.data() + 28 + j * 8);
        }
        DesktopPd::Audio samples{};
        const qint64 now = 1000000 + qint64(index) * 5333333;
        check(wire.microphone(42, mic, now, 1000, samples));
        check(engine.process(42, now, samples, drive));
        Packet returned{};
        check(wire.rawReturn(drive, 100 + now / 1000000000, (now % 1000000000) * 1000, returned, now + 100000));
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
                    delay[tick++ % delay.size()] = point;
                    auto* dest = feedback.data() + 28 + (tick - 1) % 128 * 8;
                    qToLittleEndian(std::bit_cast<quint32>(float(y.real())), dest);
                    qToLittleEndian(std::bit_cast<quint32>(float(y.imag())), dest + 4);
                }

            }
            DesktopPd::SampleBlock raw;
            check(wire.feedback(42, feedback, now, 2000, raw));
            check(engine.feedback(raw));
        }
        if (learn) {
            std::this_thread::sleep_for(std::chrono::milliseconds(brief ? 5 : 2));
        }
    }
    const auto status = engine.status();
    std::cout << "LSB " << lower << " learn " << learn << " delay " << status.delay
              << " residual " << status.residual << " coherence " << status.coherence << " fits " << status.fits << " flags "
              << status.flags << " state " << int(status.state) << '\n';
    check(engine.monitorDrops() > 0);
    check(!learn || (status.state == DesktopPd::State::Correcting && status.fits > 0
                     && status.flags == 0 && std::abs(status.delay - 663.5) < 2));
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
}

int main(int argc, char**)
{
    const bool brief = argc > 1;
    ownership();
    faults();
    for (bool lower : {false, true}) {
        const auto before = simulate(lower, false, brief);
        const auto after = simulate(lower, true, brief);
        check(std::abs(before.tone1.powerDb - after.tone1.powerDb) < .25);
        check(std::abs(before.tone2.powerDb - after.tone2.powerDb) < .25);
        for (size_t i = 0; i < before.products.size(); ++i) {
            const double gain = before.products[i].dbcPerTone - after.products[i].dbcPerTone;
            std::cout << "gain " << gain << "\n";
        }
    }
}
