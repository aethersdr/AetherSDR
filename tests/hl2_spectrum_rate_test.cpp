#include "core/backends/hl2/Hl2RxDsp.h"
#include "core/backends/hl2/MetisProtocol.h"

#include <QCoreApplication>
#include <QObject>

#include <algorithm>
#include <array>
#include <complex>
#include <cstdio>
#include <memory>
#include <optional>
#include <vector>

namespace AetherSDR::hl2 {

// QElapsedTimer's isValid()/start()/elapsed() shape on a timeline the test sets.
struct VirtualClock {
    qint64 nowMs = 0;
    std::optional<qint64> epochMs;

    bool isValid() const { return epochMs.has_value(); }
    void start() { epochMs = nowMs; }
    qint64 elapsed() const { return nowMs - *epochMs; }
};

struct Hl2SpectrumRateTestAccess {
    static void prepare(Hl2RxDsp& dsp, int fftSize, int sampleRate)
    {
        dsp.m_spectrum = std::make_unique<Hl2Spectrum>(fftSize, sampleRate);
    }

    static void feed(Hl2RxDsp& dsp, const std::vector<std::complex<float>>& iq,
                     VirtualClock& clock)
    {
        dsp.paceSpectrum(iq, clock);
    }
};

} // namespace AetherSDR::hl2

int main(int argc, char** argv)
{
    using namespace AetherSDR::hl2;
    QCoreApplication app(argc, argv);
    constexpr int kRequestedFps = 25;
    constexpr int kIntervalMs = 1000 / kRequestedFps;
    constexpr int kFftSize = 1024;
    constexpr std::array kSampleRates{48'000, 96'000, 192'000, 384'000};
    const std::vector<std::complex<float>> iq(kEp6BlockSamples, {0.3f, 0.0f});
    std::array<int, kSampleRates.size()> counts{};
    bool passed = true;

    for (std::size_t i = 0; i < kSampleRates.size(); ++i) {
        const int rate = kSampleRates[i];
        Hl2RxDsp dsp;
        Hl2SpectrumRateTestAccess::prepare(dsp, kFftSize, rate);
        dsp.setSpectrumRateFps(kRequestedFps);
        VirtualClock clock;
        std::vector<qint64> frames;
        QObject::connect(&dsp, &Hl2RxDsp::spectrumReady, &dsp,
                         [&](const std::vector<float>&) { frames.push_back(clock.nowMs); });

        // Replay one second of EP6-sized IQ blocks, each arriving at its
        // nominal time on the virtual clock.
        for (qint64 sample = 0; sample < rate; sample += kEp6BlockSamples) {
            clock.nowMs = 1000 * sample / rate;
            Hl2SpectrumRateTestAccess::feed(dsp, iq, clock);
        }

        const qint64 packetMs = (1000 * kEp6BlockSamples + rate - 1) / rate;
        const auto outsideInterval = [packetMs](qint64 earlier, qint64 later) {
            const qint64 gap = later - earlier;
            return gap < kIntervalMs || gap > kIntervalMs + packetMs;
        };
        counts[i] = static_cast<int>(frames.size());
        const qint64 minimumFrames = 1000 / (kIntervalMs + packetMs);
        if (counts[i] < minimumFrames || counts[i] > kRequestedFps
            || outsideInterval(0, frames.front())
            || std::adjacent_find(frames.begin(), frames.end(), outsideInterval) != frames.end()) {
            std::fprintf(stderr, "FAIL: %d Hz emitted %d frames outside the requested cadence\n",
                         rate, counts[i]);
            passed = false;
        } else {
            std::printf("%d Hz: %d frames, first at %lld ms\n", rate, counts[i],
                        static_cast<long long>(frames.front()));
        }
    }
    const auto [fewest, most] = std::minmax_element(counts.begin(), counts.end());
    if (*most - *fewest > 1) {
        std::fprintf(stderr, "FAIL: frame rate varies with the spectrum span\n");
        passed = false;
    }
    return passed ? 0 : 1;
}
