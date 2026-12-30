#pragma once

// AetherTX clarity: makes SSB speech easier to understand at equal peak power.
// A small causal network sets per-band gains every hop, then a phase rotator
// and an envelope clip-and-filter loop raise the average level under the same
// peak. It bounds the envelope of the SSB signal the radio builds, not just
// the audio's sample peaks, so it runs after the voice chain, ahead of Final
// Output; a look-ahead limiter holds the ceiling. The signal
// path is core/dsp/ClarityEngine.h, the weight file and delay budget
// docs/architecture/tx-clarity.md.
//
// Call process() for every block, enabled or not: disabled and faded out it
// returns at once with the audio untouched and undelayed. Enabling mid-stream
// fills the stage behind the unprocessed audio, clipped at the ceiling, and
// then crossfades; disabling crossfades back. `bypass` leaves the stage out of
// a block without touching the operator's switch, with the same fades. A caller
// that skips blocks instead would hear the audio held from before them.
// A lowered output level takes at most 5 ms to reach. Enabled at the start of
// a stream (after prepare() or reset()) it is in the path from the first
// sample, so nothing passes above the ceiling, and its delay comes out as
// silence.

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

#include <QByteArray>
#include <QString>

namespace AetherSDR {

class ClarityEngine;
struct ClarityModel;

class ClientClarity {
public:
    static constexpr double kSampleRate = 48000.0;
    static constexpr float kDefaultAmount = 0.75f;
    static constexpr float kMinOutputDb = -12.0f;
    static constexpr float kMaxOutputDb = 0.0f;
    static constexpr float kDefaultOutputDb = -1.0f;

    // Amount sets the drive into the clip loop as well as the band gains: this
    // maps it to a fraction (in dB) of the drive the weights were trained with,
    // linearly between points. At 0 there is neither gain nor drive.
    struct DrivePoint {
        float amount;
        float driveFraction;
    };
    static constexpr std::array<DrivePoint, 2> kDriveCurve{{{0.0f, 0.0f}, {1.0f, 1.0f}}};
    [[nodiscard]] static float driveFraction(float amount) noexcept;

    ClientClarity();
    ~ClientClarity();
    ClientClarity(const ClientClarity&) = delete;
    ClientClarity& operator=(const ClientClarity&) = delete;

    // Owner thread, never concurrently with process(). Only 48 kHz is
    // supported; at any other rate the stage stays bypassed.
    void prepare(double sampleRate);

    // Any thread but the audio thread; safe beside process(). A file path or a
    // Qt resource path. On failure logs a warning, returns false and leaves the
    // stage as it was: bypassed, or running the weights it has. New weights
    // crossfade in.
    bool loadWeights(const QString& path);
    bool loadWeights(const QByteArray& bytes, const QString& name);
    bool hasWeights() const noexcept;
    // Would process() do anything if enabled: weights, 48 kHz and an engine.
    bool isReady() const noexcept { return latencyFrames() > 0; }

    void setEnabled(bool on) noexcept;
    bool isEnabled() const noexcept;
    void setAmount(float amount) noexcept;      // 0..1
    float amount() const noexcept;
    void setOutputDb(float db) noexcept;        // -12..0, the envelope ceiling
    float outputDb() const noexcept;

    // Audio thread, in place; channels 1 or 2 (the mic is duplicated mono, so
    // the left channel is processed and copied to the right).
    void process(float* interleaved, int frames, int channels, bool bypass = false) noexcept;
    // Any thread: the next process() starts a new stream from silence.
    void reset() noexcept;

    // The delay process() adds while enabled, in 48 kHz frames; 0 while it has
    // no weights. The phase rotator's own delay, which varies with frequency,
    // is not in it.
    int latencyFrames() const noexcept;

    // The largest SSB-envelope sample since the last call, in dBFS, after the
    // output ceiling (-120 when nothing has been processed).
    float takeEnvelopePeakDb() noexcept;

    // Frees engines the audio thread has finished with. loadWeights() does too.
    void collectRetiredEngines();
    static int liveEngineCount() noexcept;

private:
    static constexpr int kRetireSlots = 4;
    static constexpr int kCrossfadeSamples = 240;  // 5 ms

    static ClarityEngine* buildEngine(std::shared_ptr<const ClarityModel> model);
    static void destroyEngine(ClarityEngine* engine);
    bool retire(ClarityEngine* engine) noexcept;
    bool hasRetireSlot() const noexcept;
    void applyParameters(ClarityEngine* engine) noexcept;
    void adoptPending() noexcept;
    void setActive(ClarityEngine* engine) noexcept;

    std::atomic<bool> m_enabled{false};
    std::atomic<float> m_amount{kDefaultAmount};
    std::atomic<float> m_outputDb{kDefaultOutputDb};
    std::atomic<std::uint64_t> m_version{1};
    std::atomic<bool> m_resetRequested{false};
    std::atomic<bool> m_restartRequested{false};
    std::atomic<bool> m_hasWeights{false};
    std::atomic<int> m_latencyFrames{0};
    std::atomic<float> m_envelopePeak{0.0f};

    // Serializes prepare() and loadWeights(); the audio thread never takes it.
    std::mutex m_ownerMutex;
    std::shared_ptr<const ClarityModel> m_model;
    bool m_prepared{false};

    // The audio thread owns m_active and m_next; other threads hand engines
    // over through m_pending and take them back through m_retired.
    ClarityEngine* m_active{nullptr};
    ClarityEngine* m_next{nullptr};
    std::atomic<ClarityEngine*> m_pending{nullptr};
    std::array<std::atomic<ClarityEngine*>, kRetireSlots> m_retired{};

    // Audio thread.
    std::uint64_t m_appliedVersion{0};
    bool m_running{false};      // the enabled state last seen
    bool m_streamStart{true};   // no sample since prepare() or reset()
    int m_fill{0};              // samples until m_active's output is good
    int m_wet{0};               // 0 (dry) .. kCrossfadeSamples (processed)
    int m_nextFill{0};
    int m_nextMix{0};
    double m_gain{1.0};
    double m_gainTarget{1.0};
};

}  // namespace AetherSDR
