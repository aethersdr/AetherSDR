#pragma once

#include "core/txlinearity/CaptureRing.h"
#include <array>
#include <atomic>
#include <complex>
#include <cstdint>
#include <memory>
#include <span>

namespace AetherSDR {
class DesktopPd final {
public:
    using Block = std::array<std::complex<float>, 128>;
    using Audio = std::array<float, 128>;
    enum class State { Idle, Bypass, Acquiring, Equalizing, Learning, Correcting, Degraded, Fault };
    enum class LossPolicy { BenchAbort, AudioBypass };
    struct SampleBlock {
        std::uint64_t session{}, index{};
        std::int64_t arrivalNs{};
        Block iq{};
    };
    struct Status {
        State state{};
        double delay{}, coherence{}, residual{};
        int fits{}, flags{}, fullBins{};
        unsigned rejected{};
        bool held{};          // the curve of an earlier key is applied
        int relearned{};      // times this key lost the feedback and started over
        double peakFeedback{};  // of full scale, this key
    };
    struct Live {
        bool lower{};
        double txMinusCenterHz{};
        int feedbackRateHz{48000};   // 48, 96 or 192 kHz
        bool learn{true};
        int lowHz{200}, highHz{2800};   // of the audio that is transmitted
    };

    // Single processing worker, single key lifetime. No device or PTT authority.
    DesktopPd();
    ~DesktopPd();
    bool start(std::uint64_t session, bool lower, double txMinusCenterHz, bool learn,
               LossPolicy policy = LossPolicy::BenchAbort);
    // Only simulated ordinary operation may crossfade. Bench faults abort.
    bool lostFeedback(std::uint64_t session);
    bool observe(std::uint64_t session, bool radioApd, bool nativePd, bool rad2, bool pathChanged);
    bool process(std::uint64_t session, std::int64_t arrivalNs, const Audio& mic, SampleBlock& drive);
    bool feedback(const SampleBlock& raw);

    // Live operation: many keys on one path, feedback whenever it arrives. What
    // was learned is kept from a clean unkey to the next key and replaced once
    // that key's own feedback has been fitted. Lost or mismatched feedback fades
    // to uncorrected audio and starts learning again; it never stops the audio.
    bool startLive(const Live& live);
    // The path changed (frequency, antenna, power, slice): nothing learned holds.
    void forget();
    // Off: the audio goes out uncorrected, after a fade. On: learns anew.
    void setLearning(bool on);
    bool beginKey(std::uint64_t session);
    void endKey(bool clean);
    // Full scale 1.0, in the order received. `gap`: samples are missing before it.
    void feedbackIq(std::span<const std::complex<float>> iq, bool gap);
    void stop();
    Status status() const;
    bool readMonitor(std::uint64_t session, SampleBlock& out)
    {
        while (session && m_visible.load() == session && m_monitor.pop(out)) {
            if (out.session == m_visible.load()) {
                return true;
            }
        }
        out = {};
        return false;
    }
    std::size_t monitorDrops() const { return m_monitor.dropped(); }

private:
    std::uint64_t m_lastSession{};
    std::atomic<std::uint64_t> m_visible{};
    struct Engine;
    std::unique_ptr<Engine> m_engine;
    txlin::CaptureRing<SampleBlock> m_monitor{16};
};
}
