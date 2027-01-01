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

#include "core/dsp/ClarityEngine.h"
#include "core/dsp/ClarityLive.h"

#include <QByteArray>
#include <QString>

namespace AetherSDR {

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
    void setAmount(float amount) noexcept;      // 0..1, the current mode's
    float amount() const noexcept;
    void setOutputDb(float db) noexcept;        // -12..0, the envelope ceiling
    float outputDb() const noexcept;

    struct Band {
        int lowHz{0};
        int highHz{0};
        bool operator==(const Band&) const = default;
    };
    // The radio's transmit filter in audio Hz; high <= low means unknown. Any
    // thread but the audio thread, also while running. The stage sends
    // bandInside() of it.
    void setRadioFilter(int lowHz, int highHz);
    Band radioFilter() const noexcept;  // as set
    // Sends this band instead, until the next setRadioFilter().
    void setPassband(int lowHz, int highHz);
    Band outputBand() const noexcept;  // what the stage sends; 0, 0 without weights

    // How far down the stage sends; each mode also has an amount of its own.
    // Contest keeps the low margin below; the others send from a fixed edge, whatever the
    // radio filter's is. 50 Hz is the lowest the weights were trained with.
    enum class Mode { Contest, Dx, RagChew };
    static constexpr std::array<float, 3> kModeAmounts{kDefaultAmount, 0.60f, 0.20f};
    void setAmount(Mode mode, float amount) noexcept;
    float amount(Mode mode) const noexcept;
    void setMode(Mode mode);  // as setRadioFilter()
    Mode mode() const noexcept { return m_mode.load(std::memory_order_relaxed); }
    static constexpr int kDxLowHz = 100;
    static constexpr int kRagChewLowHz = 50;

    // The band to send through a radio filter: far enough inside its edges that
    // the filter does not rebuild the peaks the stage took off (under 0.05 dB
    // in Contest), never narrower than the weights' reference
    // band, never above maxHighHz.
    static constexpr int kFilterLowMarginHz = 115;
    static constexpr int kFilterHighMarginHz = 80;
    [[nodiscard]] static Band bandInside(Band filter, Band reference, int maxHighHz,
                                         Mode mode = Mode::Contest) noexcept;
    // False when the filter's top edge is more than kPassbandMarginHz above
    // the highest the weights can send: the stage would narrow an eSSB signal.
    static constexpr int kPassbandMarginHz = 500;
    bool coversRadioFilter() const noexcept;

    // Audio thread, in place; channels 1 or 2 (the mic is duplicated mono, so
    // the left channel is processed and copied to the right).
    void process(float* interleaved, int frames, int channels, bool bypass = false) noexcept;
    // Any thread: the next process() starts a new stream from silence.
    void reset() noexcept;

    // The delay process() adds while enabled, in 48 kHz frames; 0 while it has
    // no weights. The phase rotator's own delay, which varies with frequency,
    // is not in it.
    int latencyFrames() const noexcept;

    // Audio thread: how far back the oldest audio in the last process()'s output
    // reaches, in frames. 0 while the stage passes the audio on.
    int contentDelayFrames() const noexcept { return m_contentDelay; }

    // The largest SSB-envelope sample since the last call, in dBFS, after the
    // output ceiling (-120 when nothing has been processed).
    float takeEnvelopePeakDb() noexcept;

    // Any thread: the newest hop's gains, for a display. False, with `live`
    // untouched, when the audio thread kept writing over it. process() stores
    // it while the stage is in the audio, without a lock or an allocation;
    // `hops` standing still means nothing is running.
    bool readLive(ClarityLive& live) const noexcept;

    // Frees engines the audio thread has finished with. loadWeights() does too.
    void collectRetiredEngines();
    static int liveEngineCount() noexcept;

private:
    static constexpr int kRetireSlots = 4;
    static constexpr int kCrossfadeSamples = 240;  // 5 ms

    static ClarityEngine* buildEngine(const std::shared_ptr<const ClarityModel>& model,
                                      const ClarityPassband& passband);
    Band wantedBand() const noexcept;
    void designPassband();
    void updatePassband();
    void takePassband() noexcept;
    static void destroyEngine(ClarityEngine* engine);
    bool retire(ClarityEngine* engine) noexcept;
    bool hasRetireSlot() const noexcept;
    void applyParameters(ClarityEngine* engine) noexcept;
    void publishLive() noexcept;
    void adoptPending() noexcept;
    void setActive(ClarityEngine* engine) noexcept;

    std::atomic<bool> m_enabled{false};
    std::array<std::atomic<float>, 3> m_amounts{kModeAmounts[0], kModeAmounts[1], kModeAmounts[2]};
    std::atomic<float> m_outputDb{kDefaultOutputDb};
    std::atomic<std::uint64_t> m_version{1};
    // Low edge in the upper half, high in the lower, so a pair is read whole.
    std::atomic<std::uint64_t> m_radioFilter{0};
    std::atomic<Mode> m_mode{Mode::Contest};
    std::atomic<std::uint64_t> m_outputBand{0};
    std::atomic<int> m_maxHighHz{0};
    std::atomic<bool> m_resetRequested{false};
    std::atomic<bool> m_restartRequested{false};
    std::atomic<bool> m_hasWeights{false};
    std::atomic<int> m_latencyFrames{0};
    std::atomic<float> m_envelopePeak{0.0f};

    // A ClarityLive in atomic words behind a sequence count: odd while the
    // audio thread, the only writer, is changing them.
    struct LiveWords {
        std::atomic<std::uint32_t> sequence{0};
        std::atomic<std::uint32_t> hops{0};
        std::atomic<int> bands{0};
        std::atomic<bool> speech{false};
        std::atomic<int> lowHz{0};
        std::atomic<int> highHz{0};
        std::array<std::array<std::atomic<float>, 3>, ClarityLive::kMaxBands> band{};
    };
    LiveWords m_live;

    // Serializes prepare(), loadWeights() and the passband; the audio thread
    // never takes it.
    std::mutex m_ownerMutex;
    std::shared_ptr<const ClarityModel> m_model;
    Band m_direct;               // setPassband()'s, or 0, 0
    ClarityPassband m_design;    // for m_model
    std::uint64_t m_designs{0};
    bool m_prepared{false};

    // The audio thread owns m_active and m_next; other threads hand engines
    // over through m_pending and take them back through m_retired.
    ClarityEngine* m_active{nullptr};
    ClarityEngine* m_next{nullptr};
    std::atomic<ClarityEngine*> m_pending{nullptr};
    std::array<std::atomic<ClarityEngine*>, kRetireSlots> m_retired{};

    // The newest passband on its way to the audio thread: each side keeps one
    // slot and swaps it with the middle one, so neither waits or frees.
    struct PassbandSlot {
        const ClarityModel* model{nullptr};
        ClarityPassband passband;
    };
    static constexpr int kFreshSlot = 4;
    std::array<PassbandSlot, 3> m_slots;
    std::atomic<int> m_middleSlot{1};
    int m_ownerSlot{0};
    int m_audioSlot{2};

    // Audio thread.
    std::uint64_t m_appliedVersion{0};
    bool m_running{false};      // the enabled state last seen
    int m_contentDelay{0};
    bool m_streamStart{true};   // no sample since prepare() or reset()
    int m_fill{0};              // samples until m_active's output is good
    int m_wet{0};               // 0 (dry) .. kCrossfadeSamples (processed)
    int m_nextFill{0};
    int m_nextMix{0};
    double m_gain{1.0};
    double m_gainTarget{1.0};
    ClarityLive m_liveScratch;
};

}  // namespace AetherSDR
