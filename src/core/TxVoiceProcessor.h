#pragma once

#include "ClientComp.h"
#include "TxChainLayout.h"
#include "TxStripFacts.h"

#include <QByteArray>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace AetherSDR {

class ClientCfc;
class ClientMultiband;
class ClientClarity;
class ClientEq;
class ClientFinalLimiter;
class ClientPudu;
class ClientQuindarTone;
class ClientReverb;
class ClientTube;
class ClientTxTestTone;
class RNNoiseFilter;
class Resampler;
class TxVoiceProcessorTestAccess;

// Headless, backend-independent TX voice rate-domain processor. AudioEngine
// remains responsible for capture normalization, mode routing, metering, and
// transport. This class makes the canonical 48 kHz float DSP island explicit
// and returns the existing 24 kHz stereo int16 voice-output representation.
// It is the final PCM boundary for Flex remote_audio_tx; host-modulating
// backends currently consume the same seam and may convert onward.
class TxVoiceProcessor {
public:
    static constexpr int kDspRate = 48000;
    static constexpr int kTransportRate = 24000;
    static constexpr int kChannels = 2;
    static constexpr int kMaxStages = TxChainLayout::kSlots;
    // Voice only: preserve the supported 10 kHz modulation passband while
    // avoiding the delay of r8brain's general-purpose 2% transition profile.
    static constexpr double kVoiceSrcTransitionBandPercent = 12.0;

    enum class Stage : uint8_t {
        None = 0,
        // Retired: AetherTX has no gate (RN2 replaces it). The value stays so
        // packed orders saved before keep their numbering; a Gate slot is
        // skipped.
        Gate = 1,
        Eq = 2,
        DeEss = 3,  // retired, as Gate: AetherTX has no de-esser
        Comp = 4,
        Tube = 5,
        Enh = 6,
        Reverb = 7,
        Cfc = 8,
        Multiband = 9,
    };

    struct Processors {
        using EqTap = void (*)(void* context, const float* stereo, int frames);

        ClientEq* eq{nullptr};
        ClientComp* comp{nullptr};
        ClientTube* tube{nullptr};
        ClientPudu* pudu{nullptr};
        ClientReverb* reverb{nullptr};
        ClientCfc* cfc{nullptr};
        ClientMultiband* multiband{nullptr};
        ClientFinalLimiter* finalLimiter{nullptr};
        ClientTxTestTone* testTone{nullptr};
        // RNNoiseFilter is deliberately absent: it is the one processor whose
        // owner can retire it while the audio thread is running, so it is
        // published through setRnnoise() alone rather than copied in as part
        // of a struct assignment.
        ClientQuindarTone* quindar{nullptr};
        EqTap eqTap{nullptr};
        void* eqTapContext{nullptr};
        // Not a chain stage: it bounds the envelope of everything ahead of it,
        // so it runs after the chain whatever the order.
        ClientClarity* clarity{nullptr};
    };

    TxVoiceProcessor();
    ~TxVoiceProcessor();

    TxVoiceProcessor(const TxVoiceProcessor&) = delete;
    TxVoiceProcessor& operator=(const TxVoiceProcessor&) = delete;

    // Call outside the realtime callback when the capture format changes.
    // maxInputFrames sizes the normal realtime working set; an unusually
    // large capture callback is still processed rather than discarded.
    bool prepare(int inputRate, int maxInputFrames);
    // Runs on the thread that processes blocks, because it clears the
    // published RNNoise filter in place.
    void reset();

    void setProcessors(const Processors& processors) noexcept;
    void setStageOrder(uint64_t packedStages) noexcept;
    uint64_t stageOrder() const noexcept;
    void setRnnoiseEnabled(bool enabled) noexcept;
    bool rnnoiseEnabled() const noexcept;
    // Non-owning association, published with release semantics because the
    // owner writes it from its own thread while the audio thread reads it
    // every block. The owner must pass nullptr before the RNNoiseFilter can
    // stop being reachable; AudioEngine does that at its ownership seam and
    // then keeps the object alive, so a racing acquire load that still sees
    // the old pointer dereferences a live filter rather than freed memory.
    void setRnnoise(RNNoiseFilter* rnnoise) noexcept;
    // Any thread may ask. The next block that runs RNNoise clears the filter
    // in place first, so nothing but the processing thread writes filter
    // state that a running block can be reading.
    void requestRnnoiseReset() noexcept;
    void setMicGain(float gain) noexcept;
    float micGain() const noexcept;
    void setMeasurementCaptureEnabled(bool enabled) noexcept;

    // Input must already be canonical duplicated-stereo int16. The channel
    // selection/averaging policy remains in TxMicChannelNormalizer. On
    // success, the consumed capture block is replaced in-place with the final
    // 24 kHz stereo int16 transport block. The caller retains ownership, so a
    // queued consumer can keep that immutable block without sharing storage
    // that this processor will write on the next callback.
    bool processCapturedInt16(QByteArray& canonicalInputOutput);

    // Float32 sibling of processCapturedInt16(): input is canonical duplicated-mono
    // stereo float32 at the device rate (canonicalizeFloat32ToMonoStereo output);
    // output is the same transport Int16 as the Int16 route. Non-finite samples
    // are replaced with silence on entry (the ingress resampler is stateful); no
    // caller precondition.
    bool processCapturedFloat32(QByteArray& canonicalInputOutput);

    // Offline/test entry point for audio already in the canonical DSP domain.
    // Input is interleaved stereo float32 at exactly 48 kHz. Egress sums it to
    // mono, so both channels of the returned 24 kHz int16 transport block carry
    // (L + R) / 2. The caller owns that block.
    bool processFloat48(const float* interleavedStereo,
                        int frames,
                        QByteArray& transportInt16Output);

    const QByteArray& transportFloat32Stereo() const noexcept;
    const QByteArray& normalizedFloat48Stereo() const noexcept;
    const QByteArray& postChannelStripFloat48Stereo() const noexcept;

    // What the channel strip really ran on the last block it processed, by
    // transmit voice function (TxProcessingPolicy.h): EQ, ClientComp's phase
    // rotator, and its compression (AetherTxCompSwitches), and
    // the CFC, each the twin of a radio stage. The
    // clarity stage counts as kTxClarityFunctions. A block that did not reach
    // the strip leaves passesStrip false.
    const TxStripFacts& lastStripFacts() const noexcept { return m_lastStripFacts; }
    // Functions the radio holds to the end of the current over (bit
    // txIndex(f)): the strip skips them although the operator has them on,
    // and its facts mark them suppressed instead of ran (TxProcessingPolicy.h,
    // aetherTxSuppressed). Written from any thread, read once per block.
    void setRadioHeldFunctions(std::uint8_t mask) noexcept
    {
        m_radioHeld.store(mask, std::memory_order_relaxed);
    }
    std::uint8_t radioHeldFunctions() const noexcept
    {
        return m_radioHeld.load(std::memory_order_relaxed);
    }

    // Whether the transmit slice is in a voice mode. The clarity stage reshapes
    // the signal, so outside one it steps aside; the operator's switch stays as
    // it is. Any thread, read once per block.
    void setVoiceMode(bool voice) noexcept { m_voiceMode.store(voice, std::memory_order_relaxed); }
    bool voiceMode() const noexcept { return m_voiceMode.load(std::memory_order_relaxed); }

    // Does the clarity stage run now: switched on, ready, a voice mode, a
    // transmit filter it would not narrow, and none of its functions held by
    // the radio? Any thread.
    bool clarityRuns() const noexcept;
    // Does the CFC run now: in the chain, switched on, and not held by the
    // radio? Any thread.
    bool cfcRuns() const noexcept;
    // What the voice stages that run now hold back, in 48 kHz frames: the
    // CFC's delay and the clarity stage's. 0 outside a voice mode. Any thread.
    int voiceStageDelayFrames() const noexcept;

    // The stages above hold back audio, so what comes out right after a key-down
    // was said before it. noteKeyDown() marks the moment, ahead of the block that
    // follows it; muteBeforeKeyDown() then silences, in that block and the next
    // ones, whatever was captured earlier, and fades in over 5 ms. It works on
    // the block process...() last returned, so the caller's own taps can have the
    // audio unmuted. Without such a stage it changes nothing, and a Quindar tone
    // is never muted. Processing thread.
    void noteKeyDown() noexcept;
    void muteBeforeKeyDown(QByteArray& transportInt16) const noexcept;
    // Whether the last block's output still held audio from before the key-down.
    bool holdsAudioFromBeforeKeyDown() const noexcept;

    int inputRate() const noexcept { return m_inputRate; }
    bool isPrepared() const noexcept { return m_prepared; }

    // Configured-path delay expressed in 48 kHz DSP frames. Includes exact
    // serial ingress/egress SRC group delay, RNNoise's nominal one-frame delay,
    // the CFC's and the clarity stage's while they run, and the final limiter's
    // look-ahead while it is enabled. RNNoise's callback-sized streaming adapter can add startup
    // silence for irregular block partitions, so its term is not an exact
    // wall-clock guarantee. Reverb pre-delay is an artistic wet-path
    // parameter rather than whole-signal latency.
    int latencyFrames() const noexcept;

private:
    friend class TxVoiceProcessorTestAccess;

    static constexpr uint64_t kDitherSeed = 0x6A09E667F3BCC909ULL;

    // Shared tail of both capture routes: m_inputMono already holds
    // inputFrames of mono float at the device rate.
    bool processCapturedMono(int inputFrames, QByteArray& transportInt16Output);
    void processChannelStrip(QByteArray& float48Stereo, uint64_t packedStages,
                             bool clarityRuns) noexcept;
    bool processWorkBuffer(int frames48, QByteArray& transportInt16Output);
    void prepareProcessors();
    // latencyFrames() without the part of the stages that hold back audio.
    int fixedLatencyFrames() const noexcept;
    void noteContentDelay(int frames48) noexcept;
    uint32_t nextDitherRandom24() noexcept;
    float nextTpdfDitherLsb() noexcept;
    void processComp(float* samples, int frames, const ClientComp::BlockControls& controls,
                     bool radioHoldsRotator, bool radioHoldsCompression,
                     bool clarityRuns) noexcept;
    static int16_t quantizeTransportSample(
        float sample, float ditherLsb) noexcept;

    int m_inputRate{kDspRate};
    int m_maxInputFrames{0};
    int m_maxDspFrames{0};
    bool m_prepared{false};
    // The owner publishes controls directly. Processing snapshots them per block.
    std::atomic<RNNoiseFilter*> m_rnnoise{nullptr};
    std::atomic<bool> m_rnnoiseEnabled{false};
    std::atomic<bool> m_rnnoiseResetPending{false};
    std::atomic<float> m_micGain{1.0f};
    std::atomic<uint64_t> m_packedStages{0};
    bool m_captureMeasurements{false};
    uint64_t m_ditherState{kDitherSeed};
    Processors m_processors;
    TxStripFacts m_lastStripFacts;
    std::atomic<std::uint8_t> m_radioHeld{0};
    std::atomic<bool> m_voiceMode{true};

    std::unique_ptr<Resampler> m_inputResampler;
    std::unique_ptr<Resampler> m_egressResampler;
    std::vector<float> m_inputMono;
    std::vector<float> m_egressMono;
    QByteArray m_resampledMono48;
    QByteArray m_resampled24;
    QByteArray m_rnnoiseOutput48;
    QByteArray m_work48;
    QByteArray m_normalized48;
    QByteArray m_postStrip48;
    QByteArray m_transportFloat;

    static constexpr int kKeyDownFadeFrames = 240;  // 5 ms
    std::int64_t m_framesIn{0};   // 48 kHz, into the strip since construction
    std::int64_t m_keyDownFrame{0};
    // How old the output of the last block is, all stages and filters together;
    // 0 without a stage that holds audio back.
    int m_contentDelay{0};
    bool m_cfcRan{false};         // in the last block
    static constexpr int kCompFadeFrames = 240;  // 5 ms
    int m_compWet{-1};            // 0 off .. kCompFadeFrames on; -1: nothing processed yet
    std::vector<float> m_compDry;
    // The last Quindar tone, on the timeline of what goes out.
    std::int64_t m_toneFrom{0};
    std::int64_t m_toneTo{0};
};

} // namespace AetherSDR
