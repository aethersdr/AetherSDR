#pragma once

#include "core/dsp/LiveSnapshot.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace AetherSDR {

class ClientPhaseRotator;

// What the compressor did to the last moments of audio, for a display: one
// entry per kHopMs, written by process() from the numbers it applied. The
// newest entry is recent[(hops - 1) % kHops].
struct CompLive {
    static constexpr int kHops = 48;
    static constexpr int kHopMs = 5;

    struct Hop {
        float inputDb;     // peak on the curve's input axis, so after Drive
        float detectorDb;  // the envelope's highest: where the voice sat on the curve
        float gainDb;      // the curve's gain there, 0 or less
        float outputDb;    // peak after makeup and the limiter
        float limiterDb;   // the limiter's largest reduction, 0 or less
    };

    std::uint32_t hops{0};     // counts up while the stage processes audio
    std::uint32_t curveOn{0};  // 0: only the rest of the stage ran
    std::array<Hop, kHops> recent{};
};

// Client-side TX compressor (#1661): feed-forward, soft-knee static curve with an
// attack/release envelope follower, plus a brickwall peak limiter on the output.
// Stereo-linked: envelope from max(|L|, |R|), same gain on both channels. UI
// thread writes atomics + bumps a version; the audio thread recaches once per
// block. No locks, allocations or exceptions in process().
class ClientComp {
public:
    ClientComp();
    ~ClientComp();

    ClientComp(const ClientComp&)            = delete;
    ClientComp& operator=(const ClientComp&) = delete;

    // Audio owner — call before first process() and on sample-rate change.
    // Never call concurrently with process(); parameter setters remain atomic.
    void prepare(double sampleRate);

    // Main thread — global enable / bypass. Lock-free. process() then leaves the
    // curve out; AetherTX leaves out the whole stage (TxVoiceProcessor).
    void setEnabled(bool on) noexcept;
    bool isEnabled() const noexcept;

    // Core compressor parameters.
    void  setThresholdDb(float db) noexcept;
    float thresholdDb() const noexcept;
    void  setRatio(float ratio) noexcept;        // 1.0 = bypass, 20.0 = limiter
    float ratio() const noexcept;
    void  setAttackMs(float ms) noexcept;
    float attackMs() const noexcept;
    void  setReleaseMs(float ms) noexcept;
    float releaseMs() const noexcept;
    void  setKneeDb(float db) noexcept;
    float kneeDb() const noexcept;
    void  setMakeupDb(float db) noexcept;
    float makeupDb() const noexcept;

    // Brickwall limiter on the output.  Ceiling in dBFS (negative).
    void  setLimiterEnabled(bool on) noexcept;
    bool  limiterEnabled() const noexcept;
    void  setLimiterCeilingDb(float db) noexcept;
    float limiterCeilingDb() const noexcept;

    // Pre-comp Drive (#2887). Linear gain in dB applied BEFORE the
    // compressor sees the signal. Pushes more material across the
    // threshold so the comp engages harder, raising RMS while the
    // existing limiter holds peaks. 0 dB = bypass.
    void  setDriveDb(float db) noexcept;          // 0 .. 18 dB
    float driveDb() const noexcept;

    // Pre-comp phase rotator (#2887). Cascade of N second-order all-pass
    // filters at staggered audio centres — symmetrizes asymmetric voice
    // peaks so the harder compression and downstream limiting don't
    // sound trashy. 0 = off (bypass), 4 = broadcast default, 6 = max.
    void  setPhaseRotatorStages(int stages) noexcept;
    int   phaseRotatorStages() const noexcept;

    // Audio thread — process in place.  channels must be 1 or 2.
    void process(float* interleaved, int frames, int channels) noexcept;
    // The same, with parts left out for this block while the radio holds the
    // function (TxVoiceProcessor::setRadioHeldFunctions): `skipRotator` skips
    // the phase rotator, `skipCompression` the drive and the curve (the
    // limiter, a full-scale guard, still runs). Both false = process() above.
    void process(float* interleaved, int frames, int channels,
                 bool skipRotator, bool skipCompression) noexcept;

    // One block's switches, read once. A caller that decides from them what
    // the block runs (TxVoiceProcessor: suppression and TxStripFacts) passes
    // the same snapshot to process(), so a control flipped from the UI between
    // the decision and the processing cannot make them disagree. Audio thread:
    // re-caches the parameters first, so the snapshot and the cached curve
    // belong to one version.
    struct BlockControls {
        bool enabled = false;          // the compressor curve
        float ratio = 1.0f;
        float makeupDb = 0.0f;
        float driveDb = 0.0f;
        int phaseRotatorStages = 0;
        bool limiterEnabled = false;
    };
    BlockControls blockControls() noexcept;
    void process(float* interleaved, int frames, int channels, const BlockControls& controls,
                 bool skipRotator, bool skipCompression) noexcept;
    // Tests only: called at the end of every blockControls(), so a test can
    // flip a switch between a caller's read and its processing (T-OWN-10).
    using BlockControlsHookForTest = void (*)(void* context, ClientComp& comp);
    void setBlockControlsHookForTest(BlockControlsHookForTest hook, void* context) noexcept
    {
        m_blockControlsHook = hook;
        m_blockControlsHookContext = context;
    }

    // Audio thread — flush envelope state (e.g. on TX start).
    void reset() noexcept;
    // Audio thread — the caller leaves the stage out from here on: the meters
    // show nothing instead of the last block.
    void restMeters() noexcept;

    // UI thread — read-only snapshots of the latest detector state for
    // meters. Updated once per block on the audio thread via atomics.
    float inputPeakDb() const noexcept;       // pre-compression peak
    float outputPeakDb() const noexcept;      // post-limiter peak
    float gainReductionDb() const noexcept;   // comp GR in dB (≤ 0)
    float limiterGrDb() const noexcept;       // limiter-only GR in dB (≤ 0)
    bool  limiterActive() const noexcept;     // true while limiter is clamping

    // Any thread: the last hops. False, with `live` untouched, when there are
    // none yet.
    bool readLive(CompLive& live) const noexcept { return m_live.read(live); }

    // Grows while the stage processes audio.
    std::uint32_t liveHops() const noexcept
    {
        return m_liveHops.load(std::memory_order_relaxed);
    }

    // The static curve: the gain at detector level `envDb`, 0 dB or less.
    // process() applies this function, so a display that draws it draws what
    // is heard.
    static float curveGainDb(float envDb, float thresholdDb, float ratioInv,
                             float kneeDb) noexcept;

    // Sample rate this comp was prepared at.
    // Audio owner: mirror a presented auxiliary source into UI-facing meters.
    // Copies atomic snapshots only; parameters and processing histories stay local.
    void copyMeteringFrom(const ClientComp& source) noexcept;
    void copyLiveFrom(const ClientComp& source) noexcept;

    double sampleRate() const noexcept
    { return m_sampleRate.load(std::memory_order_relaxed); }

private:
    struct Atomics {
        std::atomic<bool>     enabled{false};
        std::atomic<float>    thresholdDb{-18.0f};
        std::atomic<float>    ratio{3.0f};
        std::atomic<float>    attackMs{20.0f};
        std::atomic<float>    releaseMs{200.0f};
        std::atomic<float>    kneeDb{6.0f};
        std::atomic<float>    makeupDb{0.0f};
        std::atomic<bool>     limEnabled{true};
        std::atomic<float>    limCeilingDb{-1.0f};
        std::atomic<float>    driveDb{0.0f};
        std::atomic<int>      phaseRotatorStages{0};
        std::atomic<uint64_t> version{0};
    };

    struct Cached {
        float thresholdDb{-18.0f};
        float ratioInv{1.0f / 3.0f};       // 1/ratio, pre-computed
        float attackCoeff{0.0f};           // 1 - exp(-1 / (fs · τ))
        float releaseCoeff{0.0f};
        float kneeDb{6.0f};
        float makeupLin{1.0f};
        bool  limEnabled{true};
        float limCeilingLin{0.891f};       // 10^(-1/20)
        float limAttackCoeff{0.0f};
        float limReleaseCoeff{0.0f};
        float driveLin{1.0f};              // 10^(driveDb / 20)
        float driveDb{0.0f};
        int   phaseRotatorStages{0};
    };

    // Meter snapshots — atomic stores on the audio thread after each
    // block, atomic loads on the UI thread for paint.
    struct Meters {
        std::atomic<float> inputPeakDb{-120.0f};
        std::atomic<float> outputPeakDb{-120.0f};
        std::atomic<float> gainReductionDb{0.0f};
        std::atomic<float> limiterGrDb{0.0f};
        std::atomic<bool>  limiterActive{false};
    };

    void recacheIfDirty() noexcept;
    float staticCurveGainDb(float envDb) const noexcept;

    // Audio owner writes in prepare(); UI reads the displayed processing rate.
    std::atomic<double> m_sampleRate{24000.0};
    Atomics  m_atomics;
    Cached   m_cached;
    Meters   m_meters;

    // Audio-thread state — accessed only from process().
    uint64_t m_lastVersion{0};
    // Linear-domain peak envelope: tracks max(|L|,|R|) with attack/release
    // ballistics. Converting to dB after smoothing gives proper peak
    // tracking — log-domain smoothing of a sine would settle ~4 dB below
    // the peak (average of log|sin|), which is wrong for a peak compressor.
    float    m_envLin{0.0f};
    float    m_limEnvLin{0.0f};       // limiter envelope (linear)

    // Pre-compressor phase rotator (#2887). Owned here so the comp's
    // Drive + Phase + threshold + ratio + ceiling all act as a single
    // PAPR-reducing block on the chain's COMP card.
    std::unique_ptr<ClientPhaseRotator> m_phaseRotator;

    void finishLiveHop(bool curveOn) noexcept;

    // The hop being measured, linear peaks.
    struct LiveHop {
        int frames{0};
        float input{0.0f};
        float detector{0.0f};
        float output{0.0f};
        float limiterDb{0.0f};
    };
    LiveHop  m_liveHop;
    int      m_liveHopFrames{120};
    CompLive m_liveScratch;
    LiveSnapshot<CompLive> m_live;
    std::atomic<std::uint32_t> m_liveHops{0};

    BlockControlsHookForTest m_blockControlsHook{nullptr};
    void* m_blockControlsHookContext{nullptr};
};

} // namespace AetherSDR
