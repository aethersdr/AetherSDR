#include "TxVoiceProcessor.h"

#include "ClientComp.h"
#include "ClientEq.h"
#include "ClientFinalLimiter.h"
#include "ClientPudu.h"
#include "ClientQuindarTone.h"
#include "ClientReverb.h"
#include "ClientCfc.h"
#include "ClientLeveler.h"
#include "ClientCessb.h"
#include "ClientMbLimiter.h"
#include "ClientTube.h"
#include "ClientTxTestTone.h"
#include "RNNoiseFilter.h"
#include "Resampler.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

TxVoiceProcessor::TxVoiceProcessor() = default;
TxVoiceProcessor::~TxVoiceProcessor() = default;

bool TxVoiceProcessor::prepare(int inputRate, int maxInputFrames)
{
    if (inputRate <= 0 || maxInputFrames <= 0) {
        return false;
    }

    m_inputRate = inputRate;
    m_maxInputFrames = maxInputFrames;
    if (inputRate != kDspRate) {
        m_inputResampler = std::make_unique<Resampler>(
            inputRate,
            kDspRate,
            maxInputFrames,
            kVoiceSrcTransitionBandPercent);
    } else {
        m_inputResampler.reset();
    }

    m_maxDspFrames = static_cast<int>(
        std::ceil(static_cast<double>(maxInputFrames) * kDspRate / inputRate)) + 32;
    m_egressResampler = std::make_unique<Resampler>(
        kDspRate,
        kTransportRate,
        m_maxDspFrames,
        kVoiceSrcTransitionBandPercent);

    m_inputMono.reserve(static_cast<size_t>(maxInputFrames));
    m_egressMono.reserve(static_cast<size_t>(m_maxDspFrames));
    m_resampledMono48.reserve(m_maxDspFrames * static_cast<int>(sizeof(float)));
    m_resampled24.reserve(
        (m_maxDspFrames / 2 + 32) * static_cast<int>(sizeof(float)));
    m_rnnoiseOutput48.reserve(
        m_maxDspFrames * kChannels * static_cast<int>(sizeof(float)));
    m_work48.reserve(m_maxDspFrames * kChannels * static_cast<int>(sizeof(float)));
    m_normalized48.reserve(m_work48.capacity());
    m_postStrip48.reserve(m_work48.capacity());
    m_transportFloat.reserve(
        (m_maxDspFrames / 2 + 32) * kChannels * static_cast<int>(sizeof(float)));
    prepareProcessors();
    m_prepared = true;
    reset();
    return true;
}

void TxVoiceProcessor::prepareProcessors()
{
    if (m_processors.eq) {
        m_processors.eq->prepare(kDspRate);
    }
    if (m_processors.comp) {
        m_processors.comp->prepare(kDspRate);
    }
    if (m_processors.tube) {
        m_processors.tube->prepare(kDspRate);
    }
    if (m_processors.pudu) {
        m_processors.pudu->prepare(kDspRate);
    }
    if (m_processors.cfc) {
        m_processors.cfc->prepare(kDspRate);
    }
    if (m_processors.leveler) {
        m_processors.leveler->prepare(kDspRate);
    }
    if (m_processors.mbLimiter) {
        m_processors.mbLimiter->prepare(kDspRate);
    }
    if (m_processors.cessb) {
        m_processors.cessb->prepare(kDspRate);
    }
    if (m_processors.reverb) {
        m_processors.reverb->prepare(kDspRate);
    }
    if (m_processors.finalLimiter) {
        m_processors.finalLimiter->prepare(kDspRate);
    }
    if (m_processors.testTone) {
        m_processors.testTone->prepare(kDspRate);
    }
    if (m_processors.quindar) {
        m_processors.quindar->prepare(kDspRate);
    }
}

void TxVoiceProcessor::reset()
{
    m_ditherState = kDitherSeed;
    m_overStarted = false;
    m_overRan = 0;
    m_blockSkipped.store(m_radioHeld.load(std::memory_order_relaxed), std::memory_order_relaxed);
    if (m_inputResampler) {
        m_inputResampler->reset();
    }
    if (m_egressResampler) {
        m_egressResampler->reset();
    }
    if (m_processors.eq) {
        m_processors.eq->reset();
    }
    if (m_processors.comp) {
        m_processors.comp->reset();
    }
    if (m_processors.tube) {
        m_processors.tube->reset();
    }
    if (m_processors.pudu) {
        m_processors.pudu->reset();
    }
    if (m_processors.cfc) {
        m_processors.cfc->reset();
    }
    if (m_processors.leveler) {
        m_processors.leveler->reset();
    }
    if (m_processors.mbLimiter) {
        m_processors.mbLimiter->reset();
    }
    if (m_processors.cessb) {
        m_processors.cessb->reset();
    }
    if (m_processors.reverb) {
        m_processors.reverb->reset();
    }
    if (m_processors.finalLimiter) {
        m_processors.finalLimiter->reset();
    }
    if (m_processors.testTone) {
        m_processors.testTone->reset();
    }
    if (m_processors.quindar) {
        m_processors.quindar->reset();
    }
    if (auto* rnnoise = m_rnnoise.load(std::memory_order_acquire);
        rnnoiseEnabled() && rnnoise) {
        // This clear also answers any request made before it.
        m_rnnoiseResetPending.store(false, std::memory_order_relaxed);
        rnnoise->clearState();
    }
    m_work48.resize(0);
    m_resampledMono48.resize(0);
    m_resampled24.resize(0);
    m_rnnoiseOutput48.resize(0);
    m_normalized48.resize(0);
    m_postStrip48.resize(0);
    m_transportFloat.resize(0);
}

void TxVoiceProcessor::setProcessors(const Processors& processors) noexcept
{
    m_processors = processors;
    if (m_prepared) {
        prepareProcessors();
    }
}

void TxVoiceProcessor::setStageOrder(uint64_t packedStages) noexcept
{
    m_packedStages.store(packedStages, std::memory_order_release);
}

uint64_t TxVoiceProcessor::stageOrder() const noexcept
{
    return m_packedStages.load(std::memory_order_acquire);
}

void TxVoiceProcessor::setRnnoiseEnabled(bool enabled) noexcept
{
    m_rnnoiseEnabled.store(enabled, std::memory_order_release);
}

bool TxVoiceProcessor::rnnoiseEnabled() const noexcept
{
    return m_rnnoiseEnabled.load(std::memory_order_acquire);
}

void TxVoiceProcessor::setRnnoise(RNNoiseFilter* rnnoise) noexcept
{
    m_rnnoise.store(rnnoise, std::memory_order_release);
}

void TxVoiceProcessor::requestRnnoiseReset() noexcept
{
    m_rnnoiseResetPending.store(true, std::memory_order_release);
}

void TxVoiceProcessor::setMicGain(float gain) noexcept
{
    m_micGain.store(std::isfinite(gain) ? std::clamp(gain, 0.0f, 1.0f) : 1.0f,
                    std::memory_order_relaxed);
}

float TxVoiceProcessor::micGain() const noexcept
{
    return m_micGain.load(std::memory_order_relaxed);
}

void TxVoiceProcessor::setMeasurementCaptureEnabled(bool enabled) noexcept
{
    m_captureMeasurements = enabled;
    if (!enabled) {
        m_normalized48.resize(0);
        m_postStrip48.resize(0);
    }
}

bool TxVoiceProcessor::processCapturedInt16(QByteArray& canonicalInputOutput)
{
    if (!m_prepared || canonicalInputOutput.isEmpty()) {
        return false;
    }
    const int inputFrames = canonicalInputOutput.size()
        / (kChannels * static_cast<int>(sizeof(int16_t)));
    if (inputFrames <= 0) {
        return false;
    }

    // m_maxInputFrames is the expected callback size used for preparation and
    // steady-state allocation. Device callbacks can exceed it after a
    // scheduling stall; the stateful resamplers already process such input in
    // bounded chunks, and the scratch buffers may grow for this exceptional
    // case. Process the delayed audio now instead of creating a silent hole.

    const auto* input = reinterpret_cast<const int16_t*>(
        canonicalInputOutput.constData());
    m_inputMono.resize(static_cast<size_t>(inputFrames));
    for (int frame = 0; frame < inputFrames; ++frame) {
        m_inputMono[static_cast<size_t>(frame)] = input[frame * 2] / 32768.0f;
    }

    return processCapturedMono(inputFrames, canonicalInputOutput);
}

bool TxVoiceProcessor::processCapturedFloat32(QByteArray& canonicalInputOutput)
{
    if (!m_prepared || canonicalInputOutput.isEmpty()) {
        return false;
    }
    const int inputFrames = canonicalInputOutput.size()
        / (kChannels * static_cast<int>(sizeof(float)));
    if (inputFrames <= 0) {
        return false;
    }

    // Float input is used as-is (no scaling or rounding); the Int16 route gets
    // here via /32768.0f. Scrub non-finite samples here: unlike Int16 input this
    // can carry NaN/Inf, and processCapturedMono() runs the stateful ingress
    // resampler before processWorkBuffer()'s egress scrub, so one NaN would poison
    // it permanently. Public method, so don't rely on the engine's finiteOrZero().
    const auto* input = reinterpret_cast<const float*>(
        canonicalInputOutput.constData());
    m_inputMono.resize(static_cast<size_t>(inputFrames));
    for (int frame = 0; frame < inputFrames; ++frame) {
        const float sample = input[frame * 2];
        m_inputMono[static_cast<size_t>(frame)] =
            std::isfinite(sample) ? sample : 0.0f;
    }

    return processCapturedMono(inputFrames, canonicalInputOutput);
}

bool TxVoiceProcessor::processCapturedMono(int inputFrames,
                                           QByteArray& transportInt16Output)
{
    const float* mono48Samples = m_inputMono.data();
    int frames48 = inputFrames;
    if (m_inputResampler) {
        frames48 = m_inputResampler->process(
            m_inputMono.data(), inputFrames, m_resampledMono48);
        mono48Samples = reinterpret_cast<const float*>(
            m_resampledMono48.constData());
    }
    if (frames48 <= 0) {
        return false;
    }

    m_work48.resize(frames48 * kChannels * static_cast<int>(sizeof(float)));
    auto* work = reinterpret_cast<float*>(m_work48.data());
    for (int frame = 0; frame < frames48; ++frame) {
        work[frame * 2] = mono48Samples[frame];
        work[frame * 2 + 1] = mono48Samples[frame];
    }
    return processWorkBuffer(frames48, transportInt16Output);
}

bool TxVoiceProcessor::processFloat48(const float* interleavedStereo,
                                      int frames,
                                      QByteArray& transportInt16Output)
{
    if (!m_prepared || !interleavedStereo || frames <= 0
        || frames > m_maxDspFrames) {
        return false;
    }
    m_work48.resize(frames * kChannels * static_cast<int>(sizeof(float)));
    std::copy_n(interleavedStereo, frames * kChannels,
                reinterpret_cast<float*>(m_work48.data()));
    return processWorkBuffer(frames, transportInt16Output);
}

bool TxVoiceProcessor::processWorkBuffer(int frames48,
                                         QByteArray& transportInt16Output)
{
    if (m_captureMeasurements) {
        m_normalized48 = m_work48;
    }

    const uint64_t packedStages = stageOrder();
    const float gain = micGain();
    const bool denoise = rnnoiseEnabled();
    auto* const rnnoise = m_rnnoise.load(std::memory_order_acquire);
    if (denoise && rnnoise && rnnoise->isValid()) {
        if (m_rnnoiseResetPending.exchange(false, std::memory_order_acquire)) {
            rnnoise->clearState();
        }
        rnnoise->process48kStereo(m_work48, m_rnnoiseOutput48);
        m_work48.swap(m_rnnoiseOutput48);
    }

    auto* work = reinterpret_cast<float*>(m_work48.data());
    if (m_processors.testTone && m_processors.testTone->isEnabled()) {
        m_processors.testTone->process(work, frames48, kChannels);
    }
    processChannelStrip(m_work48, packedStages);
    if (m_processors.mbLimiter && m_processors.mbLimiter->isEnabled()) {
        m_processors.mbLimiter->process(reinterpret_cast<float*>(m_work48.data()), frames48,
                                        kChannels);
    }
    if (m_processors.cessb && m_processors.cessb->isEnabled()) {
        // Peak control is the twin of the radio's compressor, and of its CESSB
        // while its own overshoot control is on: one clipper, never two. While
        // the radio holds its compressor (and CESSB behind it) for the over,
        // Peak control steps aside, from the same snapshot ClientComp used.
        const bool cessb = m_processors.cessb->overshootControl();
        const auto heldNow = [this](TxVoiceFunction f) { return (m_blockHeld >> txIndex(f) & 1u) != 0; };
        if (heldNow(TxVoiceFunction::Compressor) || heldNow(TxVoiceFunction::Cessb)) {
            m_lastStripFacts.markSuppressed(TxVoiceFunction::Compressor);
            if (cessb) {
                m_lastStripFacts.markSuppressed(TxVoiceFunction::Cessb);
            }
        } else {
            m_processors.cessb->process(reinterpret_cast<float*>(m_work48.data()), frames48,
                                        kChannels);
            m_lastStripFacts.markRan(TxVoiceFunction::Compressor);
            if (cessb) {
                m_lastStripFacts.markRan(TxVoiceFunction::Cessb);
            }
        }
    }
    m_overRan = m_lastStripFacts.ranMask;
    m_overStarted = true;
    if (m_captureMeasurements) {
        m_postStrip48 = m_work48;
    }

    work = reinterpret_cast<float*>(m_work48.data());
    if (gain < 0.999f) {
        for (int sample = 0; sample < frames48 * kChannels; ++sample) {
            work[sample] *= gain;
        }
    }
    if (m_processors.quindar) {
        m_processors.quindar->process(work, frames48, kChannels);
    }
    if (m_processors.finalLimiter) {
        m_processors.finalLimiter->process(work, frames48, kChannels);
    }

    // The transport carries one voice, so egress resamples the channel mean
    // once. Duplicated mono passes exactly: (x + x) * 0.5f == x for finite
    // |x| <= FLT_MAX / 2. A non-finite or overflowed mean becomes silence, so
    // a DSP failure cannot poison the stateful SRC. Finite over-range samples
    // are clipped once at the integer transport boundary below.
    m_egressMono.resize(static_cast<size_t>(frames48));
    for (int frame = 0; frame < frames48; ++frame) {
        const float mono = (work[frame * 2] + work[frame * 2 + 1]) * 0.5f;
        m_egressMono[static_cast<size_t>(frame)] = std::isfinite(mono) ? mono : 0.0f;
    }
    const int outputFrames = m_egressResampler->process(
        m_egressMono.data(), frames48, m_resampled24);
    if (outputFrames <= 0) {
        m_transportFloat.resize(0);
        transportInt16Output.resize(0);
        return false;
    }

    m_transportFloat.resize(
        outputFrames * kChannels * static_cast<int>(sizeof(float)));
    transportInt16Output.resize(
        outputFrames * kChannels * static_cast<int>(sizeof(int16_t)));
    auto* outputFloat = reinterpret_cast<float*>(m_transportFloat.data());
    auto* outputInt16 = reinterpret_cast<int16_t*>(
        transportInt16Output.data());
    const auto* resampled = reinterpret_cast<const float*>(m_resampled24.constData());
    for (int frame = 0; frame < outputFrames; ++frame) {
        const float sample = resampled[frame];
        outputFloat[frame * 2] = sample;
        outputFloat[frame * 2 + 1] = sample;
        // Advance the streaming PRNG for every frame so dither remains
        // block-partition invariant. Exact zero has no quantization error to
        // decorrelate, so preserve the transport's digital-silence code.
        const float ditherLsb = nextTpdfDitherLsb();
        const int16_t quantized = sample == 0.0f
            ? int16_t{0}
            : quantizeTransportSample(sample, ditherLsb);
        outputInt16[frame * 2] = quantized;
        outputInt16[frame * 2 + 1] = quantized;
    }
    return true;
}

uint32_t TxVoiceProcessor::nextDitherRandom24() noexcept
{
    // SplitMix64 is deterministic, allocation-free, and has no zero-state
    // trap. The upper 24 bits provide more than enough resolution for dither
    // applied at an int16 boundary.
    m_ditherState += 0x9E3779B97F4A7C15ULL;
    uint64_t mixed = m_ditherState;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D049BB133111EBULL;
    mixed ^= mixed >> 31U;
    return static_cast<uint32_t>(mixed >> 40U);
}

float TxVoiceProcessor::nextTpdfDitherLsb() noexcept
{
    constexpr float kRandom24Scale = 1.0f / 16777216.0f;
    const int32_t first = static_cast<int32_t>(nextDitherRandom24());
    const int32_t second = static_cast<int32_t>(nextDitherRandom24());
    return static_cast<float>(first - second) * kRandom24Scale;
}

int16_t TxVoiceProcessor::quantizeTransportSample(
    float sample, float ditherLsb) noexcept
{
    const double dithered = static_cast<double>(sample) * 32768.0
        + static_cast<double>(ditherLsb);
    const double saturated = std::clamp(dithered, -32768.0, 32767.0);
    return static_cast<int16_t>(std::lround(saturated));
}

void TxVoiceProcessor::processChannelStrip(QByteArray& float48Stereo,
                                           uint64_t packedStages) noexcept
{
    auto* samples = reinterpret_cast<float*>(float48Stereo.data());
    const int frames = float48Stereo.size()
        / (kChannels * static_cast<int>(sizeof(float)));
    m_lastStripFacts = TxStripFacts{true, 0, 0};
    // What the strip skips on this block: what the radio holds for the over,
    // and, past the over's first block, a radio twin it did not run on the
    // previous one (setRadioTwinFunctions): hand-offs wait for the next over.
    const std::uint8_t twins = m_radioTwins.load(std::memory_order_relaxed);
    const std::uint8_t held = static_cast<std::uint8_t>(
        m_radioHeld.load(std::memory_order_relaxed)
        | (m_overStarted ? (twins & ~m_overRan) : 0u));
    m_blockHeld = held;
    m_blockSkipped.store(held, std::memory_order_relaxed);
    const auto radioHolds = [held](TxVoiceFunction f) {
        return (held >> txIndex(f) & 1u) != 0;
    };
    for (int index = 0; index < kMaxStages; ++index) {
        const Stage stage = TxChainLayout::slot<Stage>(packedStages, index);
        switch (stage) {
            case Stage::None:
                return;
            case Stage::Eq:
                if (m_processors.eq && m_processors.eq->isEnabled()) {
                    if (radioHolds(TxVoiceFunction::Eq)) {
                        m_lastStripFacts.markSuppressed(TxVoiceFunction::Eq);
                    } else {
                        m_processors.eq->process(samples, frames, kChannels);
                        m_lastStripFacts.markRan(TxVoiceFunction::Eq);
                    }
                }
                if (m_processors.eqTap) {
                    m_processors.eqTap(m_processors.eqTapContext, samples, frames);
                }
                break;
            case Stage::Comp:
                if (m_processors.comp) {
                    // One read of the switches for the block: whether it runs,
                    // what is suppressed, the facts and the processing itself
                    // all come from this snapshot, so a UI toggle between them
                    // cannot leave the facts saying other than what ran.
                    const ClientComp::BlockControls controls = m_processors.comp->blockControls();
                    if (!(controls.enabled || controls.driveDb > 0.0f
                          || controls.phaseRotatorStages > 0 || controls.limiterEnabled)) {
                        break;
                    }
                    const bool rotator = aetherTxRotatorRunning(controls.phaseRotatorStages);
                    const bool compression = aetherTxCompressorRunning(
                        controls.enabled, controls.driveDb, controls.limiterEnabled);
                    const bool skipRotator = rotator && radioHolds(TxVoiceFunction::PhaseRotator);
                    const bool skipCompression =
                        compression && radioHolds(TxVoiceFunction::Compressor);
                    m_processors.comp->process(samples, frames, kChannels, controls, skipRotator,
                                               skipCompression);
                    if (rotator) {
                        skipRotator ? m_lastStripFacts.markSuppressed(TxVoiceFunction::PhaseRotator)
                                    : m_lastStripFacts.markRan(TxVoiceFunction::PhaseRotator);
                    }
                    if (compression) {
                        skipCompression ? m_lastStripFacts.markSuppressed(TxVoiceFunction::Compressor)
                                        : m_lastStripFacts.markRan(TxVoiceFunction::Compressor);
                    }
                }
                break;
            case Stage::Gate:
                break;  // retired: AetherTX has no gate
            case Stage::DeEss:
                break;  // retired: AetherTX has no de-esser
            case Stage::Tube:
                if (m_processors.tube && m_processors.tube->isEnabled()) {
                    m_processors.tube->process(samples, frames, kChannels);
                }
                break;
            case Stage::Enh:
                if (m_processors.pudu && m_processors.pudu->isEnabled()) {
                    m_processors.pudu->process(samples, frames, kChannels);
                }
                break;
            case Stage::Reverb:
                if (m_processors.reverb && m_processors.reverb->isEnabled()) {
                    m_processors.reverb->process(samples, frames, kChannels);
                }
                break;
            case Stage::Cfc:
                if (m_processors.cfc && m_processors.cfc->isEnabled()) {
                    if (radioHolds(TxVoiceFunction::Cfc)) {
                        m_lastStripFacts.markSuppressed(TxVoiceFunction::Cfc);
                    } else {
                        m_processors.cfc->process(samples, frames, kChannels);
                        m_lastStripFacts.markRan(TxVoiceFunction::Cfc);
                    }
                }
                break;
            case Stage::Leveler:
                if (m_processors.leveler && m_processors.leveler->isEnabled()) {
                    if (radioHolds(TxVoiceFunction::Leveler)) {
                        m_lastStripFacts.markSuppressed(TxVoiceFunction::Leveler);
                    } else {
                        m_processors.leveler->process(samples, frames, kChannels);
                        m_lastStripFacts.markRan(TxVoiceFunction::Leveler);
                    }
                }
                break;
        }
    }
}

const QByteArray& TxVoiceProcessor::transportFloat32Stereo() const noexcept
{
    return m_transportFloat;
}

const QByteArray& TxVoiceProcessor::normalizedFloat48Stereo() const noexcept
{
    return m_normalized48;
}

const QByteArray& TxVoiceProcessor::postChannelStripFloat48Stereo() const noexcept
{
    return m_postStrip48;
}

int TxVoiceProcessor::latencyFrames() const noexcept
{
    int frames = 0;
    if (m_inputResampler) {
        frames += static_cast<int>(std::lround(
            static_cast<double>(m_inputResampler->groupDelayInputFrames())
            * kDspRate / m_inputRate));
    }
    if (m_egressResampler) {
        frames += static_cast<int>(std::lround(
            static_cast<double>(m_egressResampler->groupDelayInputFrames())
            * kDspRate / m_egressResampler->srcRate()));
    }

    const bool denoise = rnnoiseEnabled();
    auto* const rnnoise = m_rnnoise.load(std::memory_order_acquire);
    frames += denoise && rnnoise && rnnoise->isValid() ? 480 : 0;
    if (m_processors.finalLimiter) {
        frames += m_processors.finalLimiter->latencyFrames();
    }
    if (m_processors.mbLimiter && m_processors.mbLimiter->isEnabled()) {
        frames += m_processors.mbLimiter->latencyFrames();
    }
    // A stage skipped for the radio (held for the over, or a twin waiting
    // for the next one) is not in the audio, nor is its delay.
    const std::uint8_t held = m_blockSkipped.load(std::memory_order_relaxed);
    const auto radioHolds = [held](TxVoiceFunction f) { return (held >> txIndex(f) & 1u) != 0; };
    if (m_processors.cessb && m_processors.cessb->isEnabled()
        && !radioHolds(TxVoiceFunction::Compressor) && !radioHolds(TxVoiceFunction::Cessb)) {
        frames += m_processors.cessb->latencyFrames();
    }
    for (int index = 0; index < kMaxStages; ++index) {
        const Stage stage = TxChainLayout::slot<Stage>(m_packedStages, index);
        if (stage == Stage::None) {
            break;
        }
        if (stage == Stage::Cfc && m_processors.cfc && m_processors.cfc->isEnabled()
            && !radioHolds(TxVoiceFunction::Cfc)) {
            frames += m_processors.cfc->latencyFrames();
        }
        if (stage == Stage::Leveler && m_processors.leveler
            && m_processors.leveler->isEnabled() && !radioHolds(TxVoiceFunction::Leveler)) {
            frames += m_processors.leveler->latencyFrames();
        }
    }
    return frames;
}

} // namespace AetherSDR
