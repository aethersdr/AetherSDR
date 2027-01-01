#pragma once

#include "core/dsp/LiveSnapshot.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace AetherSDR {

// The tube's newest audio, for a display, about 27 ms of it: each sample that
// went in and what process() made of it, before the Output trim.
struct TubeLive {
    static constexpr int kPoints = 640;
    static constexpr int kPointRate = 24000;

    std::uint32_t updates{0};  // counts up while the stage processes audio
    float pointRate{0.0f};     // points per second
    float driveDb{0.0f};       // the highest drive applied since the last update
    std::array<float, kPoints> input{};  // oldest first
    std::array<float, kPoints> output{};
};

// Client-side TX tube saturator (#1661), after Ableton's Dynamic Tube:
//   Model A - soft tanh (gentle)
//   Model B - hard clip + tanh hybrid (odd harmonics)
//   Model C - asymmetric (bias-dominant, even harmonics)
// An input envelope follower modulates drive (Envelope/Attack/Release); a pre-tilt
// Tone filter and Dry/Wet mix. UI thread writes atomics + bumps a version; the
// audio thread recaches per block. No locks, allocations or exceptions.
class ClientTube {
public:
    enum class Model : uint8_t {
        A = 0,   // soft tanh
        B = 1,   // hard clip + tanh hybrid
        C = 2,   // asymmetric
    };

    ClientTube();
    ~ClientTube() = default;

    ClientTube(const ClientTube&)            = delete;
    ClientTube& operator=(const ClientTube&) = delete;

    // Audio owner only; never concurrently with process(). GUI rate reads
    // and parameter setters remain safe while a new producer is prepared.
    void prepare(double sampleRate);

    void setEnabled(bool on) noexcept;
    bool isEnabled() const noexcept;

    void  setModel(Model m) noexcept;
    Model model() const noexcept;

    // Core drive + asymmetry.
    void  setDriveDb(float db) noexcept;             // 0..24 dB
    float driveDb() const noexcept;
    void  setBiasAmount(float v) noexcept;           // 0..1 (0 = symmetric)
    float biasAmount() const noexcept;

    // Pre-shaper tone: simple tilt filter.  -1 = all dark (cut HF
    // before saturation), +1 = all bright (boost HF into the
    // shaper), 0 = flat.
    void  setTone(float v) noexcept;                 // -1..+1
    float tone() const noexcept;

    // Output trim + parallel mix.
    void  setOutputGainDb(float db) noexcept;        // -24..+24 dB
    float outputGainDb() const noexcept;
    void  setDryWet(float v) noexcept;               // 0..1 (0 = dry, 1 = wet)
    float dryWet() const noexcept;

    // Dynamic drive modulation via input envelope.  Bipolar:
    //   0     = static drive (no modulation)
    //   +1    = louder input pushes drive higher (normal)
    //   -1    = louder input REDUCES drive (reverse / ducking)
    // Reverse envelope is a classic tube-preamp trick for keeping
    // loud passages clean while adding harmonic warmth on quiet ones.
    void  setEnvelopeAmount(float v) noexcept;       // -1..+1
    float envelopeAmount() const noexcept;
    // Fixed at kAttackMs — no surface offers it any more. It only shapes the
    // envelope follower, and the follower only reaches the output through
    // `envAmount * envLin`: at the default envelope amount of 0 this changed
    // nothing at all, and when the modulation is turned up it is the release
    // that carries the character. The setter stays for the per-slice mirror
    // in RxClientEffects, which copies whatever the master holds.
    static constexpr float kAttackMs = 5.0f;
    void  setAttackMs(float ms) noexcept;            // 0.1..30 ms
    float attackMs() const noexcept;
    void  setReleaseMs(float ms) noexcept;           // 10..500 ms
    float releaseMs() const noexcept;

    // Audio thread — process in place.  channels must be 1 or 2.
    void process(float* interleaved, int frames, int channels) noexcept;

    // Audio thread — flush envelope + tone-filter state.
    void reset() noexcept;

    // UI thread — read-only snapshots.
    float inputPeakDb() const noexcept;
    float outputPeakDb() const noexcept;
    float driveAppliedDb() const noexcept;   // dynamic instantaneous drive

    // Any thread: the newest audio. False, with `live` untouched, when there
    // was none yet.
    bool readLive(TubeLive& live) const noexcept { return m_live.read(live); }

    // Grows while the stage processes audio.
    std::uint32_t liveUpdates() const noexcept
    {
        return m_liveUpdates.load(std::memory_order_relaxed);
    }

    // The waveshaper: what comes out for `x`, the input times the drive.
    // process() applies this function, so a display that draws it draws what
    // is heard.
    static float shape(Model model, float bias, float x) noexcept;
    // The envelope moves the drive between these. A Drive set above the upper
    // one is its own ceiling.
    static constexpr float kMinDriveLin = 0.1f;
    static constexpr float kMaxDriveLin = 10.0f;

    // Audio owner: mirror a presented auxiliary source into UI-facing meters.
    // Copies atomic snapshots only; parameters and processing histories stay local.
    void copyMeteringFrom(const ClientTube& source) noexcept;
    void copyLiveFrom(const ClientTube& source) noexcept;

    double sampleRate() const noexcept
    { return m_sampleRate.load(std::memory_order_relaxed); }

private:
    struct Atomics {
        std::atomic<bool>     enabled{false};
        std::atomic<uint8_t>  model{static_cast<uint8_t>(Model::A)};
        std::atomic<float>    driveDb{0.0f};
        std::atomic<float>    biasAmount{0.0f};
        std::atomic<float>    tone{0.0f};
        std::atomic<float>    outputGainDb{0.0f};
        std::atomic<float>    dryWet{1.0f};
        std::atomic<float>    envelopeAmount{0.0f};
        std::atomic<float>    attackMs{kAttackMs};
        std::atomic<float>    releaseMs{35.0f};
        std::atomic<uint64_t> version{0};
    };

    struct Cached {
        uint8_t model{0};
        float baseDriveLin{1.0f};      // 10^(driveDb/20)
        float bias{0.0f};
        float tone{0.0f};
        float outputLin{1.0f};
        float dryWet{1.0f};
        float envAmount{0.0f};
        float attackCoeff{0.0f};
        float releaseCoeff{0.0f};
        // One-pole tilt coefficient: y = x + a*(x - y_prev)
        float toneCoeff{0.0f};
    };

    struct Meters {
        std::atomic<float> inputPeakDb{-120.0f};
        std::atomic<float> outputPeakDb{-120.0f};
        std::atomic<float> driveAppliedDb{0.0f};
    };

    void recacheIfDirty() noexcept;
    float shape(float x) const noexcept;   // waveshaper per Model + bias

    // Audio owner writes in prepare(); UI reads the displayed processing rate.
    std::atomic<double> m_sampleRate{24000.0};
    Atomics m_atomics;
    Cached  m_cached;
    Meters  m_meters;

    // Audio-thread state.
    uint64_t m_lastVersion{0};
    float    m_envLin{0.0f};          // input peak envelope, linear
    // One-pole tilt state (tone filter) per channel.  Implemented as
    // a simple HP/LP blend driven by m_cached.tone — positive tone
    // brightens, negative darkens before the shaper.
    float    m_toneStateL{0.0f};
    float    m_toneStateR{0.0f};

    void publishLive() noexcept;

    // The last points as a ring, one of every m_liveStride frames.
    std::array<float, TubeLive::kPoints> m_liveIn{};
    std::array<float, TubeLive::kPoints> m_liveOut{};
    int      m_liveAt{0};
    int      m_liveStride{1};
    int      m_liveSkip{0};
    int      m_liveNew{0};
    float    m_liveDrive{0.0f};
    TubeLive m_liveScratch;
    LiveSnapshot<TubeLive> m_live;
    std::atomic<std::uint32_t> m_liveUpdates{0};
};

} // namespace AetherSDR
