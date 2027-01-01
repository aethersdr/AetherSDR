#include "core/ClientClarity.h"
#include "core/ClientComp.h"
#include "core/ClientCompOffState.h"
#include "core/ClientEq.h"
#include "core/ClientFinalLimiter.h"
#include "core/ClientPudu.h"
#include "core/ClientQuindarTone.h"
#include "core/ClientReverb.h"
#include "core/ClientTube.h"
#include "core/ClientTxTestTone.h"
#include "core/RNNoiseFilter.h"
#include "core/Resampler.h"
#include "core/ClientCfc.h"
#include "core/ClientMultiband.h"
#include "core/TxChainLayout.h"
#include "core/TxProcessingPolicy.h"
#include "core/TxVoiceProcessor.h"

#include <QByteArray>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using AetherSDR::ClientCfc;
using AetherSDR::ClientMultiband;
using AetherSDR::ClientTube;
using AetherSDR::RNNoiseFilter;
using AetherSDR::Resampler;
using AetherSDR::TxVoiceProcessor;

namespace AetherSDR {

class TxVoiceProcessorTestAccess
{
public:
    // The 48 kHz block exactly as egress received it on the last call.
    static const QByteArray& preEgress48(const TxVoiceProcessor& processor)
    {
        return processor.m_work48;
    }
};

} // namespace AetherSDR

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-68s %s\n",
                ok ? "[ OK ]" : "[FAIL]",
                name,
                detail.c_str());
    if (!ok) {
        ++g_failed;
    }
}

QByteArray makeCanonicalTone(int frames, int sampleRate, float frequencyHz)
{
    QByteArray result(
        frames * 2 * static_cast<int>(sizeof(int16_t)), Qt::Uninitialized);
    auto* samples = reinterpret_cast<int16_t*>(result.data());
    constexpr double kTwoPi = 6.28318530717958647692;
    for (int frame = 0; frame < frames; ++frame) {
        const float value = 0.25f * static_cast<float>(
            std::sin(kTwoPi * frequencyHz * frame / sampleRate));
        const int16_t quantized = static_cast<int16_t>(value * 32767.0f);
        samples[frame * 2] = quantized;
        samples[frame * 2 + 1] = quantized;
    }
    return result;
}

std::vector<float> makeFloatStereoTone(
    int frames, int sampleRate, float frequencyHz)
{
    std::vector<float> result(static_cast<size_t>(frames * 2));
    constexpr double kTwoPi = 6.28318530717958647692;
    for (int frame = 0; frame < frames; ++frame) {
        const float sample = 0.25f * static_cast<float>(
            std::sin(kTwoPi * frequencyHz * frame / sampleRate));
        result[static_cast<size_t>(frame * 2)] = sample;
        result[static_cast<size_t>(frame * 2 + 1)] = sample;
    }
    return result;
}

double leftChannelRms(const QByteArray& floatStereo, int skipFrames)
{
    const auto* samples = reinterpret_cast<const float*>(
        floatStereo.constData());
    const int frames = floatStereo.size()
        / (2 * static_cast<int>(sizeof(float)));
    if (!samples || frames <= skipFrames) {
        return 0.0;
    }

    double sumSquares = 0.0;
    for (int frame = skipFrames; frame < frames; ++frame) {
        const double sample = samples[frame * 2];
        sumSquares += sample * sample;
    }
    return std::sqrt(sumSquares / (frames - skipFrames));
}

double transportToneRms(float frequencyHz)
{
    constexpr int kInputFrames = 48000;
    constexpr int kSettlingOutputFrames = 4000;
    const std::vector<float> input = makeFloatStereoTone(
        kInputFrames, TxVoiceProcessor::kDspRate, frequencyHz);

    TxVoiceProcessor processor;
    QByteArray transportOutput;
    if (!processor.prepare(TxVoiceProcessor::kDspRate, kInputFrames)
        || !processor.processFloat48(
            input.data(), kInputFrames, transportOutput)) {
        return 0.0;
    }
    return leftChannelRms(
        processor.transportFloat32Stereo(), kSettlingOutputFrames);
}

double capturedTransportToneRms(int inputRate, float frequencyHz)
{
    const int inputFrames = inputRate * 2;
    TxVoiceProcessor processor;
    QByteArray inputOutput = makeCanonicalTone(
        inputFrames, inputRate, frequencyHz);
    if (!processor.prepare(inputRate, inputFrames)
        || !processor.processCapturedInt16(inputOutput)) {
        return 0.0;
    }

    // Measure the final second so both SRCs are in steady state and every
    // integer-Hz test tone spans an exact number of cycles.
    return leftChannelRms(
        processor.transportFloat32Stereo(),
        TxVoiceProcessor::kTransportRate);
}

double capturedNormalizedToneRms(int inputRate, float frequencyHz)
{
    const int inputFrames = inputRate * 2;
    TxVoiceProcessor processor;
    processor.setMeasurementCaptureEnabled(true);
    QByteArray inputOutput = makeCanonicalTone(
        inputFrames, inputRate, frequencyHz);
    if (!processor.prepare(inputRate, inputFrames)
        || !processor.processCapturedInt16(inputOutput)) {
        return 0.0;
    }

    return leftChannelRms(
        processor.normalizedFloat48Stereo(), TxVoiceProcessor::kDspRate);
}

double leftChannelToneMagnitude(const QByteArray& floatStereo,
                                int sampleRate,
                                float frequencyHz,
                                int startFrame,
                                int analysisFrames)
{
    const auto* samples = reinterpret_cast<const float*>(
        floatStereo.constData());
    const int availableFrames = floatStereo.size()
        / (2 * static_cast<int>(sizeof(float)));
    if (!samples || startFrame < 0 || analysisFrames <= 0
        || startFrame + analysisFrames > availableFrames) {
        return 0.0;
    }

    constexpr double kTwoPi = 6.28318530717958647692;
    double inPhase = 0.0;
    double quadrature = 0.0;
    for (int frame = 0; frame < analysisFrames; ++frame) {
        const double phase = kTwoPi * frequencyHz * frame / sampleRate;
        const double sample = samples[(startFrame + frame) * 2];
        inPhase += sample * std::cos(phase);
        quadrature += sample * std::sin(phase);
    }
    return 2.0 * std::hypot(inPhase, quadrature) / analysisFrames;
}

bool finiteFloatBuffer(const QByteArray& bytes)
{
    const auto* samples = reinterpret_cast<const float*>(bytes.constData());
    const int count = bytes.size() / static_cast<int>(sizeof(float));
    for (int index = 0; index < count; ++index) {
        if (!std::isfinite(samples[index])) {
            return false;
        }
    }
    return true;
}

bool duplicatedStereo(const QByteArray& bytes, bool floatSamples)
{
    const int sampleBytes = floatSamples
        ? static_cast<int>(sizeof(float))
        : static_cast<int>(sizeof(int16_t));
    const int frames = bytes.size() / (2 * sampleBytes);
    if (floatSamples) {
        const auto* samples = reinterpret_cast<const float*>(bytes.constData());
        for (int frame = 0; frame < frames; ++frame) {
            if (samples[frame * 2] != samples[frame * 2 + 1]) {
                return false;
            }
        }
    } else {
        const auto* samples = reinterpret_cast<const int16_t*>(bytes.constData());
        for (int frame = 0; frame < frames; ++frame) {
            if (samples[frame * 2] != samples[frame * 2 + 1]) {
                return false;
            }
        }
    }
    return true;
}

uint64_t packedSingleStage(TxVoiceProcessor::Stage stage)
{
    return static_cast<uint64_t>(stage);
}

void testFixedRateContract()
{
    report("DSP rate is pinned to 48 kHz", TxVoiceProcessor::kDspRate == 48000);
    report("transport rate remains 24 kHz",
           TxVoiceProcessor::kTransportRate == 24000);
    report("TX voice SRC transition profile is 12 percent",
           TxVoiceProcessor::kVoiceSrcTransitionBandPercent == 12.0);
}

void testVoiceSrcBandwidthAndAliasRejection()
{
    const double referenceRms = transportToneRms(1000.0f);
    const double tenKhzRms = transportToneRms(10000.0f);
    const double tenKhzGainDb = 20.0 * std::log10(
        std::max(tenKhzRms / referenceRms, 1.0e-15));

    report("voice SRC remains within 0.1 dB through 10 kHz",
           referenceRms > 0.0 && std::abs(tenKhzGainDb) <= 0.1,
           "gainDb=" + std::to_string(tenKhzGainDb));

    double worstAliasDb = -300.0;
    for (const float frequencyHz : {
             14000.0f, 16000.0f, 18000.0f, 20000.0f, 22000.0f}) {
        const double aliasRms = transportToneRms(frequencyHz);
        const double aliasDb = 20.0 * std::log10(
            std::max(aliasRms / referenceRms, 1.0e-15));
        worstAliasDb = std::max(worstAliasDb, aliasDb);
    }
    report("aliases folding into 0-10 kHz remain below -100 dB",
           referenceRms > 0.0 && worstAliasDb <= -100.0,
           "worstAliasDb=" + std::to_string(worstAliasDb));
}

void testCapturedRateSrcBandwidthAndAliasRejection()
{
    const double reference24 = capturedTransportToneRms(24000, 1000.0f);
    const double tenKhz24 = capturedTransportToneRms(24000, 10000.0f);
    const double gain24Db = 20.0 * std::log10(
        std::max(tenKhz24 / reference24, 1.0e-15));
    report("24 -> 48 -> 24 path remains within 0.1 dB through 10 kHz",
           reference24 > 0.0 && std::abs(gain24Db) <= 0.1,
           "gainDb=" + std::to_string(gain24Db));

    const double reference441 = capturedTransportToneRms(44100, 1000.0f);
    const double tenKhz441 = capturedTransportToneRms(44100, 10000.0f);
    const double gain441Db = 20.0 * std::log10(
        std::max(tenKhz441 / reference441, 1.0e-15));
    report("44.1 -> 48 -> 24 path remains within 0.1 dB through 10 kHz",
           reference441 > 0.0 && std::abs(gain441Db) <= 0.1,
           "gainDb=" + std::to_string(gain441Db));

    const double normalizedReference441 =
        capturedNormalizedToneRms(44100, 1000.0f);
    const double normalizedTenKhz441 =
        capturedNormalizedToneRms(44100, 10000.0f);
    const double normalizedGain441Db = 20.0 * std::log10(
        std::max(normalizedTenKhz441 / normalizedReference441, 1.0e-15));
    report("44.1 -> 48 normalization remains within 0.1 dB through 10 kHz",
           normalizedReference441 > 0.0
               && std::abs(normalizedGain441Db) <= 0.1,
           "gainDb=" + std::to_string(normalizedGain441Db));

    // A 6 kHz tone sampled at 24 kHz has an interpolation image at 18 kHz
    // after expansion to 48 kHz. Use the exact four-sample-period tone so
    // int16 source quantization cannot set the rejection floor.
    constexpr int kInputRate = 24000;
    constexpr int kInputFrames = kInputRate * 2;
    constexpr int kAnalysisFrames = TxVoiceProcessor::kDspRate;
    TxVoiceProcessor imageProcessor;
    imageProcessor.setMeasurementCaptureEnabled(true);
    QByteArray imageInputOutput = makeCanonicalTone(
        kInputFrames, kInputRate, 6000.0f);
    const bool imageProcessed = imageProcessor.prepare(
        kInputRate, kInputFrames)
        && imageProcessor.processCapturedInt16(imageInputOutput);
    const QByteArray& normalized = imageProcessor.normalizedFloat48Stereo();
    const int normalizedFrames = normalized.size()
        / (2 * static_cast<int>(sizeof(float)));
    const int analysisStart = normalizedFrames - kAnalysisFrames;
    const double fundamentalMagnitude = leftChannelToneMagnitude(
        normalized, TxVoiceProcessor::kDspRate, 6000.0f,
        analysisStart, kAnalysisFrames);
    const double imageMagnitude = leftChannelToneMagnitude(
        normalized, TxVoiceProcessor::kDspRate, 18000.0f,
        analysisStart, kAnalysisFrames);
    const double imageDb = 20.0 * std::log10(
        std::max(imageMagnitude / fundamentalMagnitude, 1.0e-15));
    report("24 -> 48 interpolation image remains below -100 dB",
           imageProcessed && fundamentalMagnitude > 0.0 && imageDb <= -100.0,
           "imageDb=" + std::to_string(imageDb));

    // 14.7 kHz is exactly one third of 44.1 kHz, giving an int16-periodic
    // stop-band probe without broadband quantization residue. If it survived
    // the serial SRCs it would fold to 9.3 kHz at the 24 kHz transport rate.
    const double alias441 = capturedTransportToneRms(44100, 14700.0f);
    const double alias441Db = 20.0 * std::log10(
        std::max(alias441 / reference441, 1.0e-15));
    report("44.1 -> 48 -> 24 alias probe remains below -100 dB",
           reference441 > 0.0 && alias441Db <= -100.0,
           "aliasDb=" + std::to_string(alias441Db));
}

void testVoiceSrcLatencyBudgets()
{
    struct ExpectedLatency {
        int inputRate;
        int frames48;
        int budgetFrames48;
    };
    constexpr ExpectedLatency kExpected[] = {
        {48000, 394, 960},
        {44100, 615, 960},
        {24000, 788, 960},
        // Low-rate capture remains supported for macOS Bluetooth/HFP and the
        // Windows fallback ladder. These ratios require longer interpolation
        // filters than the common 24/44.1/48 kHz device rates.
        {16000, 1240, 1440},
        {8000, 2104, 2160},
    };

    bool exact = true;
    bool commonRatesWithinTwentyMs = true;
    bool withinRateSpecificBudgets = true;
    std::string detail;
    for (const ExpectedLatency expected : kExpected) {
        TxVoiceProcessor processor;
        const bool prepared = processor.prepare(expected.inputRate, 1024);
        const int frames = processor.latencyFrames();
        exact = prepared && frames == expected.frames48 && exact;
        if (expected.inputRate >= 24000) {
            commonRatesWithinTwentyMs = prepared && frames <= 960
                && commonRatesWithinTwentyMs;
        }
        withinRateSpecificBudgets = prepared
            && frames <= expected.budgetFrames48
            && withinRateSpecificBudgets;
        detail += std::to_string(expected.inputRate) + "Hz="
            + std::to_string(frames) + " ";
    }

    report("SRC group delay is reported for every capture rate", exact, detail);
    report("24/44.1/48 kHz serial SRC delay remains below 20 ms",
           commonRatesWithinTwentyMs,
           detail);
    report("supported low-rate SRC delays remain within documented budgets",
           withinRateSpecificBudgets,
           detail);
}

void testReusableBuffersPreserveCapacity()
{
    constexpr int kFrames = 480;
    std::vector<float> input(kFrames, 0.0f);
    Resampler resampler(48000, 24000, kFrames,
                        TxVoiceProcessor::kVoiceSrcTransitionBandPercent);
    QByteArray output;
    output.reserve(16384);
    const qsizetype reservedCapacity = output.capacity();
    const int outputFrames = resampler.process(input.data(), kFrames, output);

    report("reusable SRC output preserves caller reservation",
           outputFrames == kFrames / 2
               && output.capacity() >= reservedCapacity,
           "reserved=" + std::to_string(reservedCapacity)
               + " capacity=" + std::to_string(output.capacity()));

    constexpr int kPreparedFrames = 1024;
    TxVoiceProcessor processor;
    const bool prepared = processor.prepare(48000, kPreparedFrames);
    const qsizetype normalizedCapacity =
        processor.normalizedFloat48Stereo().capacity();
    const qsizetype postStripCapacity =
        processor.postChannelStripFloat48Stereo().capacity();
    const qsizetype transportFloatCapacity =
        processor.transportFloat32Stereo().capacity();
    const bool reservationsSurvivedPrepare = prepared
        && normalizedCapacity >= kPreparedFrames * 2 * static_cast<int>(sizeof(float))
        && postStripCapacity >= kPreparedFrames * 2 * static_cast<int>(sizeof(float))
        && transportFloatCapacity > 0;

    processor.reset();
    report("TX prepare and reset preserve realtime buffer reservations",
           reservationsSurvivedPrepare
               && processor.normalizedFloat48Stereo().capacity()
                   >= normalizedCapacity
               && processor.postChannelStripFloat48Stereo().capacity()
                   >= postStripCapacity
               && processor.transportFloat32Stereo().capacity()
                   >= transportFloatCapacity);
}

void testCapturedTransportUsesCallerOwnedStorage()
{
    constexpr int kFrames = 480;
    TxVoiceProcessor processor;
    const bool prepared = processor.prepare(48000, kFrames);

    QByteArray firstBlock = makeCanonicalTone(kFrames, 48000, 997.0f);
    const char* const firstInputStorage = firstBlock.constData();
    const bool firstProcessed = processor.processCapturedInt16(firstBlock);
    const bool firstStorageReused = firstBlock.constData() == firstInputStorage;

    // Model the queued monitor/recorder consumers that retain the completed
    // block after the audio callback returns.
    const QByteArray retainedFirstBlock = firstBlock;

    QByteArray secondBlock = makeCanonicalTone(kFrames, 48000, 1201.0f);
    const char* const secondInputStorage = secondBlock.constData();
    const bool secondProcessed = processor.processCapturedInt16(secondBlock);
    const bool secondStorageReused = secondBlock.constData() == secondInputStorage;

    report("captured transport reuses unique caller-owned input storage",
           prepared && firstProcessed && secondProcessed
               && firstStorageReused && secondStorageReused);
    report("retained transport output does not affect the next callback buffer",
           !retainedFirstBlock.isEmpty()
               && retainedFirstBlock.constData() != secondBlock.constData());
}

void testResamplerResetRestoresFreshState()
{
    constexpr int kFrames = 960;
    const std::vector<float> history = makeFloatStereoTone(
        kFrames, TxVoiceProcessor::kDspRate, 317.0f);
    const std::vector<float> probe = makeFloatStereoTone(
        kFrames, TxVoiceProcessor::kDspRate, 997.0f);
    std::vector<float> historyMono(kFrames);
    std::vector<float> probeMono(kFrames);
    for (int frame = 0; frame < kFrames; ++frame) {
        historyMono[static_cast<size_t>(frame)] =
            history[static_cast<size_t>(frame * 2)];
        probeMono[static_cast<size_t>(frame)] =
            probe[static_cast<size_t>(frame * 2)];
    }

    Resampler resetInstance(48000, 24000, kFrames);
    resetInstance.processMonoToStereo(historyMono.data(), kFrames);
    resetInstance.reset();
    const QByteArray afterReset = resetInstance.processMonoToStereo(
        probeMono.data(), kFrames);

    Resampler freshInstance(48000, 24000, kFrames);
    const QByteArray freshOutput = freshInstance.processMonoToStereo(
        probeMono.data(), kFrames);
    constexpr int kStereoFloatFrameBytes =
        2 * static_cast<int>(sizeof(float));
    const int resetFrames = afterReset.size() / kStereoFloatFrameBytes;
    const int freshFrames = freshOutput.size() / kStereoFloatFrameBytes;

    report("resampler reset restores fresh deterministic stream state",
           resetFrames == freshFrames && afterReset == freshOutput,
           "resetFrames=" + std::to_string(resetFrames)
               + " freshFrames=" + std::to_string(freshFrames));
}

void test48kBypassAndMeasurementBoundaries()
{
    TxVoiceProcessor processor;
    processor.setMeasurementCaptureEnabled(true);
    const bool prepared = processor.prepare(48000, 1024);
    QByteArray transportOutput = makeCanonicalTone(480, 48000, 1000.0f);
    const bool processed = processor.processCapturedInt16(transportOutput);

    report("48 kHz processor prepares", prepared);
    report("48 kHz block processes", processed);
    report("normalized measurement contains 480 stereo float frames",
           processor.normalizedFloat48Stereo().size()
               == 480 * 2 * static_cast<int>(sizeof(float)));
    report("post-strip measurement contains 480 stereo float frames",
           processor.postChannelStripFloat48Stereo().size()
               == 480 * 2 * static_cast<int>(sizeof(float)));
    report("egress contains 240 stereo float frames",
           processor.transportFloat32Stereo().size()
               == 240 * 2 * static_cast<int>(sizeof(float)));
    report("egress contains 240 stereo int16 frames",
           transportOutput.size()
               == 240 * 2 * static_cast<int>(sizeof(int16_t)));
    report("bypass output remains finite",
           finiteFloatBuffer(processor.transportFloat32Stereo()));
    report("mono voice remains duplicated stereo through egress",
           duplicatedStereo(processor.transportFloat32Stereo(), true)
               && duplicatedStereo(transportOutput, false));
}

// Every stage keeps the captured mono duplicated up to egress, so the egress
// mean is the voice itself and nothing is lost by resampling it once.
void testMicPathReachesEgressAsDuplicatedMono()
{
    using Stage = TxVoiceProcessor::Stage;

    struct VoiceStrip {
        AetherSDR::ClientEq eq;
        AetherSDR::ClientComp comp;
        ClientTube tube;
        AetherSDR::ClientPudu pudu;
        AetherSDR::ClientReverb reverb;
        AetherSDR::ClientFinalLimiter limiter;
        AetherSDR::ClientTxTestTone tone;
        AetherSDR::ClientQuindarTone quindar;
        RNNoiseFilter rnnoise{RNNoiseFilter::OutputMode::ProcessedMono,
                              RNNoiseFilter::RateDomain::Native48k};
        TxVoiceProcessor processor;

        VoiceStrip()
        {
            eq.setEnabled(true);
            AetherSDR::ClientEq::BandParams presence;
            presence.freqHz = 2200.0f;
            presence.gainDb = 7.0f;
            presence.q = 1.4f;
            eq.setBand(0, presence);
            eq.setActiveBandCount(1);
            eq.setMasterGain(0.8f);
            comp.setEnabled(true);
            comp.setPhaseRotatorStages(4);
            tube.setEnabled(true);
            tube.setDriveDb(12.0f);
            pudu.setEnabled(true);
            reverb.setEnabled(true);
            reverb.setMix(0.42f);
            limiter.setEnabled(true);
            quindar.setEnabled(true);
            processor.setProcessors({&eq, &comp, &tube, &pudu, &reverb, nullptr, nullptr, &limiter, &tone, &quindar});
            processor.setRnnoise(&rnnoise);
            processor.setRnnoiseEnabled(true);
            processor.setMicGain(0.7f);
        }
    };

    for (const int rate : {8000, 16000, 24000, 44100, 48000, 96000}) {
        VoiceStrip strip;
        const std::vector order{Stage::Tube, Stage::Eq, Stage::Comp, Stage::Enh, Stage::Reverb};
        uint64_t stages = 0;
        bool duplicated = AetherSDR::TxChainLayout::pack(order, stages)
            && strip.processor.prepare(rate, 480);
        strip.processor.setStageOrder(stages);
        qsizetype bytes = 0;

        for (int block = 0; block < 36; ++block) {
            const int frames = block % 3 == 0 ? 701 : 321;
            const bool useFloat = block % 2 == 0;
            QByteArray io;
            if (useFloat) {
                const auto samples = makeFloatStereoTone(frames, rate, 937.0f);
                io = QByteArray(reinterpret_cast<const char*>(samples.data()),
                                static_cast<qsizetype>(samples.size() * sizeof(float)));
            } else {
                io = makeCanonicalTone(frames, rate, 937.0f);
            }

            if (block == 8) {
                strip.quindar.startIntro();
            }
            if (block == 18) {
                strip.tone.setEnabled(true);
            }
            if (block == 28) {
                strip.quindar.startOutro();
            }

            const bool processed = useFloat ? strip.processor.processCapturedFloat32(io)
                                            : strip.processor.processCapturedInt16(io);
            if (!processed) {
                continue;
            }
            const QByteArray& egressInput =
                AetherSDR::TxVoiceProcessorTestAccess::preEgress48(strip.processor);
            duplicated &= !egressInput.isEmpty() && duplicatedStereo(egressInput, true)
                && duplicatedStereo(strip.processor.transportFloat32Stereo(), true)
                && duplicatedStereo(io, false);
            bytes += io.size();
        }

        report("every voice stage keeps the mic duplicated up to egress",
               duplicated && bytes > 0, std::to_string(rate) + " Hz");
    }
}

// The single egress SRC turns duplicated mono into exactly what one
// standalone voice SRC produces from that channel.
void testDuplicatedMonoEgressIsExact()
{
    constexpr int kFrames = 480;
    TxVoiceProcessor processor;
    const bool prepared = processor.prepare(TxVoiceProcessor::kDspRate, kFrames);
    Resampler reference(TxVoiceProcessor::kDspRate, TxVoiceProcessor::kTransportRate,
                        kFrames + 32, TxVoiceProcessor::kVoiceSrcTransitionBandPercent);

    bool exact = prepared;
    int compared = 0;
    for (int block = 0; block < 6; ++block) {
        const std::vector<float> input =
            makeFloatStereoTone(kFrames, TxVoiceProcessor::kDspRate, 750.0f + 211.0f * block);
        std::vector<float> mono(kFrames);
        for (int frame = 0; frame < kFrames; ++frame) {
            mono[static_cast<size_t>(frame)] = input[static_cast<size_t>(frame * 2)];
        }
        QByteArray output;
        QByteArray expected;
        exact &= processor.processFloat48(input.data(), kFrames, output);
        const int expectedFrames = reference.process(mono.data(), kFrames, expected);
        const QByteArray& transport = processor.transportFloat32Stereo();
        const auto* actual = reinterpret_cast<const float*>(transport.constData());
        const auto* wanted = reinterpret_cast<const float*>(expected.constData());
        exact &= transport.size() == expectedFrames * 2 * static_cast<int>(sizeof(float));
        for (int frame = 0; exact && frame < expectedFrames; ++frame) {
            exact &= actual[frame * 2] == wanted[frame] && actual[frame * 2 + 1] == wanted[frame];
        }
        compared += expectedFrames;
    }
    report("duplicated mono leaves egress bit-identical to one voice SRC",
           exact && compared > 0, "frames=" + std::to_string(compared));
}

void testEgressSumsStereoToMono()
{
    constexpr int kFrames = 4800;
    const std::vector<float> duplicated = makeFloatStereoTone(kFrames, 48000, 750.0f);
    std::vector<float> antiPhase = duplicated;
    std::vector<float> leftOnly = duplicated;
    for (int i = 0; i < kFrames; ++i) {
        antiPhase[2 * i + 1] = -antiPhase[2 * i];
        leftOnly[2 * i + 1] = 0.0f;
    }

    const auto run = [](const std::vector<float>& input, QByteArray& transportInt16) {
        TxVoiceProcessor processor;
        const bool processed = processor.prepare(48000, kFrames)
            && processor.processFloat48(input.data(), kFrames, transportInt16);
        return processed ? processor.transportFloat32Stereo() : QByteArray();
    };
    QByteArray duplicatedInt16;
    QByteArray antiPhaseInt16;
    QByteArray leftOnlyInt16;
    const QByteArray full = run(duplicated, duplicatedInt16);
    const QByteArray cancelled = run(antiPhase, antiPhaseInt16);
    const QByteArray half = run(leftOnly, leftOnlyInt16);

    bool silent = !cancelled.isEmpty() && !antiPhaseInt16.isEmpty();
    for (qsizetype i = 0; i < cancelled.size() / static_cast<qsizetype>(sizeof(float)); ++i) {
        silent &= reinterpret_cast<const float*>(cancelled.constData())[i] == 0.0f;
    }
    silent &= antiPhaseInt16 == QByteArray(antiPhaseInt16.size(), '\0');
    report("anti-phase stereo sums to digital silence at egress", silent);

    bool halved = leftChannelRms(full, 100) > 0.05 && half.size() == full.size();
    for (qsizetype i = 0; halved && i < full.size() / static_cast<qsizetype>(sizeof(float)); ++i) {
        halved = reinterpret_cast<const float*>(half.constData())[i]
            == 0.5f * reinterpret_cast<const float*>(full.constData())[i];
    }
    report("one-sided stereo egresses at half level on both channels",
           halved && duplicatedStereo(half, true));
}

void testDeviceRateNormalization()
{
    TxVoiceProcessor processor;
    processor.setMeasurementCaptureEnabled(true);
    const bool prepared = processor.prepare(44100, 1024);
    QByteArray transportOutput = makeCanonicalTone(441, 44100, 1000.0f);
    const bool processed = processor.processCapturedInt16(transportOutput);
    const int normalizedFrames = processor.normalizedFloat48Stereo().size()
        / (2 * static_cast<int>(sizeof(float)));
    const int transportFrames = transportOutput.size()
        / (2 * static_cast<int>(sizeof(int16_t)));

    report("44.1 kHz capture rate prepares", prepared);
    report("44.1 kHz capture block processes", processed);
    report("10 ms at 44.1 kHz normalizes to 480 frames",
           normalizedFrames == 480,
           "frames=" + std::to_string(normalizedFrames));
    report("normalized 10 ms block exits as 240 transport frames",
           transportFrames == 240,
           "frames=" + std::to_string(transportFrames));
}

void testFloat48OfflineEntryAvoidsInputQuantization()
{
    std::vector<float> input(480 * 2);
    for (int frame = 0; frame < 480; ++frame) {
        const float sample = 1.0e-6f * static_cast<float>(frame + 1);
        input[static_cast<size_t>(frame * 2)] = sample;
        input[static_cast<size_t>(frame * 2 + 1)] = -sample;
    }

    TxVoiceProcessor processor;
    processor.setMeasurementCaptureEnabled(true);
    processor.prepare(48000, 480);
    QByteArray transportOutput;
    const bool processed = processor.processFloat48(
        input.data(), 480, transportOutput);

    report("native float 48 kHz offline block processes", processed);
    report("native float entry preserves sub-int16 input values exactly",
           processor.normalizedFloat48Stereo().size()
                   == static_cast<int>(input.size() * sizeof(float))
               && std::memcmp(processor.normalizedFloat48Stereo().constData(),
                              input.data(), input.size() * sizeof(float)) == 0);
}

void testCapturedFloat32EntryAvoidsInputQuantization()
{
    constexpr int kFrames = 480;

    // Canonical duplicated-mono stereo float, every sample below one Int16 LSB
    // (1/32768 = 3.05e-5). This is what the host audio engine's float mix
    // actually holds; it is also precisely what an Int16 ingress cannot carry.
    // One Int16 LSB is 1/32768 = 3.05e-5, so every value here has to stay
    // under that or the comparison below is not testing what it claims.
    // Varying rather than constant, so this is not a degenerate DC case.
    // Below HALF an LSB (1.53e-5), not merely below one: std::lround puts
    // anything above the half-LSB point onto +/-1 rather than 0.
    const auto subLsbSample = [](int frame) {
        return 1.0e-7f * static_cast<float>((frame % 25) + 1);   // <= 2.5e-6
    };
    std::vector<float> canonical(static_cast<size_t>(kFrames) * 2);
    for (int frame = 0; frame < kFrames; ++frame) {
        const float sample = subLsbSample(frame);
        canonical[static_cast<size_t>(frame) * 2] = sample;
        canonical[static_cast<size_t>(frame) * 2 + 1] = sample;
    }
    QByteArray floatBlock(reinterpret_cast<const char*>(canonical.data()),
                          static_cast<int>(canonical.size() * sizeof(float)));

    TxVoiceProcessor floatProcessor;
    floatProcessor.setMeasurementCaptureEnabled(true);
    floatProcessor.prepare(48000, kFrames);
    const bool floatProcessed = floatProcessor.processCapturedFloat32(floatBlock);

    bool preserved = floatProcessed
        && floatProcessor.normalizedFloat48Stereo().size()
               == static_cast<int>(canonical.size() * sizeof(float));
    if (preserved) {
        const auto* got = reinterpret_cast<const float*>(
            floatProcessor.normalizedFloat48Stereo().constData());
        for (int frame = 0; frame < kFrames && preserved; ++frame) {
            preserved = got[frame * 2] == canonical[static_cast<size_t>(frame) * 2];
        }
    }
    report("captured float32 entry preserves sub-Int16 mic samples exactly", preserved);

    // The same audio as an Int16 ingress delivers it: the host engine quantizes
    // its float mix on the way out, so every one of these samples has already
    // rounded to zero before AetherSDR sees a byte of it.
    QByteArray int16Block(kFrames * 2 * static_cast<int>(sizeof(int16_t)), '\0');
    auto* quantized = reinterpret_cast<int16_t*>(int16Block.data());
    for (int frame = 0; frame < kFrames; ++frame) {
        const auto q = static_cast<int16_t>(
            std::lround(static_cast<double>(subLsbSample(frame)) * 32768.0));
        quantized[frame * 2] = q;
        quantized[frame * 2 + 1] = q;
    }

    TxVoiceProcessor int16Processor;
    int16Processor.setMeasurementCaptureEnabled(true);
    int16Processor.prepare(48000, kFrames);
    const bool int16Processed = int16Processor.processCapturedInt16(int16Block);
    bool floored = int16Processed;
    if (floored) {
        const auto* got = reinterpret_cast<const float*>(
            int16Processor.normalizedFloat48Stereo().constData());
        for (int frame = 0; frame < kFrames && floored; ++frame) {
            floored = got[frame * 2] == 0.0f;
        }
    }
    report("Int16 ingress floors those same mic samples to silence", floored);
}

void testCapturedFloat32MatchesInt16ForRepresentableAudio()
{
    // Above the LSB the two routes must agree, or this change would be altering
    // ordinary audio rather than only what Int16 could not represent.
    constexpr int kFrames = 480;
    std::vector<float> canonical(static_cast<size_t>(kFrames) * 2);
    QByteArray int16Block(kFrames * 2 * static_cast<int>(sizeof(int16_t)), '\0');
    auto* pcm = reinterpret_cast<int16_t*>(int16Block.data());
    for (int frame = 0; frame < kFrames; ++frame) {
        const auto value = static_cast<int16_t>(
            std::lround(8000.0 * std::sin(0.05 * frame)));
        pcm[frame * 2] = value;
        pcm[frame * 2 + 1] = value;
        const float asFloat = value / 32768.0f;
        canonical[static_cast<size_t>(frame) * 2] = asFloat;
        canonical[static_cast<size_t>(frame) * 2 + 1] = asFloat;
    }
    QByteArray floatBlock(reinterpret_cast<const char*>(canonical.data()),
                          static_cast<int>(canonical.size() * sizeof(float)));

    TxVoiceProcessor a;
    a.prepare(48000, kFrames);
    TxVoiceProcessor b;
    b.prepare(48000, kFrames);
    const bool okFloat = a.processCapturedFloat32(floatBlock);
    const bool okInt16 = b.processCapturedInt16(int16Block);
    report("both capture routes process a representable block",
           okFloat && okInt16);
    report("float and Int16 routes agree on representable audio",
           okFloat && okInt16 && floatBlock == int16Block);
}

void testChannelStripRunsAt48k()
{
    ClientTube tube;
    tube.setEnabled(true);
    tube.setDriveDb(12.0f);
    tube.setDryWet(1.0f);

    TxVoiceProcessor processor;
    TxVoiceProcessor::Processors processors;
    processors.tube = &tube;
    processor.setProcessors(processors);
    processor.setStageOrder(packedSingleStage(TxVoiceProcessor::Stage::Tube));
    processor.setMeasurementCaptureEnabled(true);
    processor.prepare(48000, 1024);
    QByteArray transportOutput = makeCanonicalTone(480, 48000, 1000.0f);
    const bool processed = processor.processCapturedInt16(transportOutput);

    report("channel-strip block processes", processed);
    report("tube is prepared at the canonical 48 kHz rate",
           std::fabs(tube.sampleRate() - 48000.0) < 0.1);
    report("enabled tube changes the post-strip measurement",
           processor.normalizedFloat48Stereo()
               != processor.postChannelStripFloat48Stereo());
}

// A control changed mid-block, here from the EQ tap, waits for the next block.
void testVoiceControlsStayFixedWithinTheBlock()
{
    TxVoiceProcessor processor;
    ClientTube tube;
    tube.setEnabled(true);
    tube.setDriveDb(12.0f);
    TxVoiceProcessor::Processors stages;
    stages.tube = &tube;
    stages.eqTapContext = &processor;
    stages.eqTap = [](void* context, const float*, int) {
        auto& voice = *static_cast<TxVoiceProcessor*>(context);
        voice.setStageOrder(0);
        voice.setMicGain(0.0f);
    };
    processor.setProcessors(stages);
    processor.setMeasurementCaptureEnabled(true);

    const std::vector order{TxVoiceProcessor::Stage::Eq, TxVoiceProcessor::Stage::Tube};
    uint64_t packed = 0;
    const bool prepared = AetherSDR::TxChainLayout::pack(order, packed)
        && processor.prepare(48000, 4800);
    processor.setStageOrder(packed);

    const QByteArray input = makeCanonicalTone(4800, 48000, 700.0f);
    QByteArray output = input;
    const bool first = processor.processCapturedInt16(output);
    report("a stage reorder waits for the next voice block",
           prepared && first
               && processor.normalizedFloat48Stereo() != processor.postChannelStripFloat48Stereo());
    report("a mic gain change waits for the next voice block",
           first && leftChannelRms(processor.transportFloat32Stereo(), 100) > 0.01);

    processor.reset();
    output = input;
    const bool second = processor.processCapturedInt16(output);
    report("the next voice block uses the published controls after reset",
           second
               && processor.normalizedFloat48Stereo() == processor.postChannelStripFloat48Stereo()
               && leftChannelRms(processor.transportFloat32Stereo(), 100) == 0.0);
}

// A stage past the eighth slot still runs: the order is 16 four-bit slots.
// Eight retired Gate slots are pass-through; the tube sits in
// the ninth, which a one-byte-per-slot order could not hold, and a tenth
// entry shares its byte so a byte-wide decode cannot find it either.
void testNinthSlotStageRuns()
{
    ClientTube tube;
    tube.setEnabled(true);
    tube.setDriveDb(12.0f);
    tube.setDryWet(1.0f);

    std::vector<TxVoiceProcessor::Stage> order(8, TxVoiceProcessor::Stage::Gate);
    order.push_back(TxVoiceProcessor::Stage::Tube);
    // A tenth entry puts the Tube's nibble in the same byte as this Gate's,
    // so a byte-slot decode reads 0x15 (no stage) and skips the Tube.
    order.push_back(TxVoiceProcessor::Stage::Gate);
    uint64_t packed = 0;
    const bool fits = AetherSDR::TxChainLayout::pack(order, packed);

    TxVoiceProcessor processor;
    TxVoiceProcessor::Processors processors;
    processors.tube = &tube;
    processor.setProcessors(processors);
    processor.setStageOrder(packed);
    processor.setMeasurementCaptureEnabled(true);
    processor.prepare(48000, 1024);
    QByteArray transportOutput = makeCanonicalTone(480, 48000, 1000.0f);
    const bool processed = processor.processCapturedInt16(transportOutput);

    report("a ten-slot order packs", fits);
    report("a stage in the ninth slot changes the post-strip audio",
           processed
               && processor.normalizedFloat48Stereo()
                      != processor.postChannelStripFloat48Stereo());
}

// CFC in its chain slot: on, it changes the audio and its FFT length joins
// the reported latency; off, the strip passes the audio and the latency
// drops it.
void testCfcStageRunsAndBypasses()
{
    ClientCfc cfc;
    cfc.setPrecompDb(12.0f);  // a quiet tone comes out 12 dB up
    TxVoiceProcessor processor;
    TxVoiceProcessor::Processors processors;
    processors.cfc = &cfc;
    processor.setProcessors(processors);
    processor.setStageOrder(packedSingleStage(TxVoiceProcessor::Stage::Cfc));
    processor.setMeasurementCaptureEnabled(true);
    processor.prepare(48000, 1024);
    const int baseLatency = processor.latencyFrames();

    cfc.setEnabled(true);
    bool changed = false;
    for (int block = 0; block < 10; ++block) {
        QByteArray tone = makeCanonicalTone(480, 48000, 1000.0f);
        processor.processCapturedInt16(tone);
        changed = changed
                  || processor.normalizedFloat48Stereo() != processor.postChannelStripFloat48Stereo();
    }
    report("an enabled CFC changes the post-strip audio", changed);
    report("its FFT length joins the reported latency",
           processor.latencyFrames() == baseLatency + ClientCfc::kDefaultFftSize);

    cfc.setEnabled(false);
    QByteArray tone = makeCanonicalTone(480, 48000, 1000.0f);
    processor.processCapturedInt16(tone);
    report("a bypassed CFC leaves the post-strip audio alone",
           processor.normalizedFloat48Stereo() == processor.postChannelStripFloat48Stereo());
    report("and leaves the latency", processor.latencyFrames() == baseLatency);
}

// Multiband in its chain slot: on, it changes the audio without delay; off, the
// strip passes it bit for bit.
void testMultibandStageRunsAndBypasses()
{
    ClientMultiband multiband;
    multiband.setAmountPercent(100.0f);
    TxVoiceProcessor processor;
    TxVoiceProcessor::Processors processors;
    processors.multiband = &multiband;
    processor.setProcessors(processors);
    processor.setStageOrder(packedSingleStage(TxVoiceProcessor::Stage::Multiband));
    processor.setMeasurementCaptureEnabled(true);
    processor.prepare(48000, 1024);
    const int baseLatency = processor.latencyFrames();
    const auto passes = [&processor] {
        QByteArray tone = makeCanonicalTone(480, 48000, 1000.0f);
        processor.processCapturedInt16(tone);
        return processor.normalizedFloat48Stereo() == processor.postChannelStripFloat48Stereo();
    };
    report("a bypassed Multiband leaves the audio bit-identical", passes());
    multiband.setEnabled(true);
    report("an enabled Multiband changes it", !passes());
    report("and adds no latency", processor.latencyFrames() == baseLatency);
}

void testNonFiniteSamplesCannotPoisonEgressSrc()
{
    std::vector<float> input(480 * 2, 0.1f);
    input[20] = std::nanf("");
    input[51] = std::numeric_limits<float>::infinity();
    input[92] = -std::numeric_limits<float>::infinity();

    TxVoiceProcessor processor;
    processor.prepare(48000, 480);
    QByteArray transportOutput;
    const bool processed = processor.processFloat48(
        input.data(), 480, transportOutput);

    report("non-finite input block still processes", processed);
    report("non-finite samples cannot poison float transport output",
           finiteFloatBuffer(processor.transportFloat32Stereo()));
}

void testNonFiniteCapturedFloatCannotPoisonIngressSrc()
{
    // The egress guard above sits INSIDE processWorkBuffer(), which
    // processCapturedMono() reaches only after running the ingress resampler —
    // so it cannot protect that resampler's own state. processCapturedInt16()
    // structurally cannot produce a NaN; the float entry point can, which makes
    // this the one asymmetry between the two routes.
    //
    // Asserting "the output is finite" here would be decoration: the egress
    // scrub in processWorkBuffer() already guarantees that whether or not the
    // ingress is sanitized, so such a check can never fail. What a poisoned
    // ingress SRC actually costs is the audio of every LATER block, so compare
    // against a control fed the same block already scrubbed — the exact input
    // the fix turns the poisoned one into. With the fix the two runs are
    // bit-identical; without it, the poisoned SRC's state diverges.
    constexpr int kFrames = 240;   // 10 ms at 24 kHz
    std::vector<float> poison(static_cast<size_t>(kFrames) * 2, 0.1f);
    std::vector<float> scrubbed = poison;
    const auto setFrame = [](std::vector<float>& v, size_t frame, float value) {
        v[frame * 2] = value;
        v[frame * 2 + 1] = value;
    };
    setFrame(poison, 5, std::nanf(""));
    setFrame(poison, 20, std::numeric_limits<float>::infinity());
    setFrame(poison, 40, -std::numeric_limits<float>::infinity());
    setFrame(scrubbed, 5, 0.0f);
    setFrame(scrubbed, 20, 0.0f);
    setFrame(scrubbed, 40, 0.0f);

    const auto toBlock = [](const std::vector<float>& v) {
        return QByteArray(reinterpret_cast<const char*>(v.data()),
                          static_cast<int>(v.size() * sizeof(float)));
    };
    const std::vector<float> clean(static_cast<size_t>(kFrames) * 2, 0.2f);

    TxVoiceProcessor poisonedRun;
    TxVoiceProcessor controlRun;
    poisonedRun.prepare(24000, 16384);   // non-48k, so an ingress SRC exists
    controlRun.prepare(24000, 16384);

    QByteArray a1 = toBlock(poison);
    QByteArray b1 = toBlock(scrubbed);
    const bool processed = poisonedRun.processCapturedFloat32(a1)
        && controlRun.processCapturedFloat32(b1);
    report("a non-finite captured float block still processes", processed);
    report("a poisoned block matches its scrubbed twin exactly",
           poisonedRun.transportFloat32Stereo()
               == controlRun.transportFloat32Stereo());

    QByteArray a2 = toBlock(clean);
    QByteArray b2 = toBlock(clean);
    poisonedRun.processCapturedFloat32(a2);
    controlRun.processCapturedFloat32(b2);
    report("the ingress SRC survives a NaN — the NEXT block is unaffected",
           poisonedRun.transportFloat32Stereo()
                   == controlRun.transportFloat32Stereo()
               && finiteFloatBuffer(poisonedRun.transportFloat32Stereo()));
}

void testMeasurementCaptureCanBeDisabled()
{
    TxVoiceProcessor processor;
    processor.setMeasurementCaptureEnabled(false);
    processor.prepare(48000, 1024);
    QByteArray transportOutput = makeCanonicalTone(480, 48000, 1000.0f);
    processor.processCapturedInt16(transportOutput);

    report("disabled normalized tap holds no copied block",
           processor.normalizedFloat48Stereo().isEmpty());
    report("disabled post-strip tap holds no copied block",
           processor.postChannelStripFloat48Stereo().isEmpty());
    report("transport output remains available with taps disabled",
           !transportOutput.isEmpty());
}

void testBlockBoundaryContinuityAndReset()
{
    const QByteArray input = makeCanonicalTone(4800, 48000, 997.0f);

    TxVoiceProcessor whole;
    whole.prepare(48000, 4800);
    QByteArray wholeOutput = input;
    whole.processCapturedInt16(wholeOutput);

    TxVoiceProcessor blocked;
    blocked.prepare(48000, 480);
    QByteArray blockedOutput;
    constexpr int kInputBlockBytes = 480 * 2 * static_cast<int>(sizeof(int16_t));
    for (int offset = 0; offset < input.size(); offset += kInputBlockBytes) {
        QByteArray block = input.mid(offset, kInputBlockBytes);
        const bool processed = blocked.processCapturedInt16(block);
        if (!processed) {
            report("streaming blocks all produce output", false);
            return;
        }
        blockedOutput.append(block);
    }

    report("48 -> 24 SRC is invariant to 10 ms block boundaries",
           blockedOutput == wholeOutput,
           "wholeBytes=" + std::to_string(wholeOutput.size())
               + " blockedBytes=" + std::to_string(blockedOutput.size()));

    blocked.reset();
    QByteArray afterReset;
    for (int offset = 0; offset < input.size(); offset += kInputBlockBytes) {
        QByteArray block = input.mid(offset, kInputBlockBytes);
        blocked.processCapturedInt16(block);
        afterReset.append(block);
    }
    report("reset restores deterministic SRC stream state",
           afterReset == blockedOutput);
}

void testOversizedCaptureBlockIsProcessed()
{
    constexpr int kPreparedInputFrames = 1024;
    constexpr int kInputFrames = 2000;
    constexpr int kFrameBytes = 2 * static_cast<int>(sizeof(int16_t));
    const QByteArray input = makeCanonicalTone(kInputFrames, 48000, 997.0f);

    TxVoiceProcessor oversized;
    oversized.prepare(48000, kPreparedInputFrames);
    QByteArray oversizedOutput = input;
    const bool oversizedProcessed = oversized.processCapturedInt16(
        oversizedOutput);

    TxVoiceProcessor partitioned;
    partitioned.prepare(48000, kPreparedInputFrames);
    QByteArray partitionedOutput;
    QByteArray firstBlock = input.left(kPreparedInputFrames * kFrameBytes);
    const bool firstProcessed = partitioned.processCapturedInt16(firstBlock);
    partitionedOutput.append(firstBlock);
    QByteArray secondBlock = input.mid(kPreparedInputFrames * kFrameBytes);
    const bool secondProcessed = partitioned.processCapturedInt16(secondBlock);
    partitionedOutput.append(secondBlock);

    report("capture block larger than prepared size is processed",
           oversizedProcessed);
    report("oversized capture block preserves expected transport frame count",
           oversizedOutput.size()
               == (kInputFrames / 2) * kFrameBytes,
           "bytes=" + std::to_string(oversizedOutput.size()));
    report("oversized capture processing is stream-continuous",
           firstProcessed && secondProcessed
               && oversizedOutput == partitionedOutput,
           "oversizedBytes=" + std::to_string(oversizedOutput.size())
               + " partitionedBytes="
               + std::to_string(partitionedOutput.size()));
}

void testTransportTpdfDither()
{
    constexpr int kInputFrames = 48000;
    std::vector<float> silence(kInputFrames * 2, 0.0f);
    std::vector<float> subLsbProbe(kInputFrames * 2, 1.0e-9f);

    TxVoiceProcessor processor;
    processor.prepare(48000, kInputFrames);
    QByteArray silentOutput;
    const bool processed = processor.processFloat48(
        silence.data(), kInputFrames, silentOutput);
    const QByteArray floatOutput = processor.transportFloat32Stereo();
    const auto* quantized = reinterpret_cast<const int16_t*>(
        silentOutput.constData());
    const int sampleCount = silentOutput.size()
        / static_cast<int>(sizeof(int16_t));

    bool exactSilence = true;
    for (int sample = 0; sample < sampleCount; ++sample) {
        exactSilence = quantized[sample] == 0 && exactSilence;
    }

    report("silent float transport block processes", processed);
    report("dither does not alter the float transport measurement tap",
           finiteFloatBuffer(floatOutput)
               && std::all_of(
                   reinterpret_cast<const float*>(floatOutput.constData()),
                   reinterpret_cast<const float*>(floatOutput.constData())
                       + floatOutput.size() / static_cast<int>(sizeof(float)),
                   [](float sample) { return sample == 0.0f; }));
    report("exact digital silence remains the zero int16 code", exactSilence);
    report("digital silence remains duplicated stereo",
           duplicatedStereo(silentOutput, false));

    QByteArray advancedProbeOutput;
    const bool probeProcessed = processor.processFloat48(
        subLsbProbe.data(), kInputFrames, advancedProbeOutput);
    const auto* probeSamples = reinterpret_cast<const int16_t*>(
        advancedProbeOutput.constData());
    const int probeSampleCount = advancedProbeOutput.size()
        / static_cast<int>(sizeof(int16_t));
    int nonZeroProbeSamples = 0;
    int64_t probeSampleSum = 0;
    for (int sample = 0; sample < probeSampleCount; ++sample) {
        nonZeroProbeSamples += probeSamples[sample] != 0 ? 1 : 0;
        probeSampleSum += probeSamples[sample];
    }
    report("nonzero sub-LSB signal is still TPDF dithered",
           probeProcessed && nonZeroProbeSamples > probeSampleCount / 10,
           "nonZero=" + std::to_string(nonZeroProbeSamples)
               + " samples=" + std::to_string(probeSampleCount));
    report("sub-LSB TPDF remains linked across duplicated channels",
           duplicatedStereo(advancedProbeOutput, false));
    report("sub-LSB TPDF retains near-zero DC bias",
           std::abs(probeSampleSum) < probeSampleCount / 100,
           "sum=" + std::to_string(probeSampleSum));

    TxVoiceProcessor freshProcessor;
    freshProcessor.prepare(48000, kInputFrames);
    QByteArray freshProbeOutput;
    freshProcessor.processFloat48(
        subLsbProbe.data(), kInputFrames, freshProbeOutput);
    report("silent frames continue advancing the dither PRNG",
           advancedProbeOutput != freshProbeOutput);

    processor.reset();
    QByteArray resetSilentOutput;
    processor.processFloat48(silence.data(), kInputFrames, resetSilentOutput);
    QByteArray afterReset;
    processor.processFloat48(subLsbProbe.data(), kInputFrames, afterReset);
    report("reset restores deterministic TPDF stream state",
           resetSilentOutput == silentOutput
               && afterReset == advancedProbeOutput);
}

void testDitheredTransportSaturatesAtInt16Rails()
{
    constexpr int kInputFrames = 48000;
    const auto verifyRail = [](float inputSample, int16_t expectedRail) {
        std::vector<float> input(kInputFrames * 2, inputSample);
        TxVoiceProcessor processor;
        processor.prepare(48000, kInputFrames);
        QByteArray int16Bytes;
        if (!processor.processFloat48(
            input.data(), kInputFrames, int16Bytes)) {
            return false;
        }

        const QByteArray& floatBytes = processor.transportFloat32Stereo();
        const auto* floatSamples = reinterpret_cast<const float*>(
            floatBytes.constData());
        const auto* int16Samples = reinterpret_cast<const int16_t*>(
            int16Bytes.constData());
        const int sampleCount = int16Bytes.size()
            / static_cast<int>(sizeof(int16_t));
        bool testedOverRangeSample = false;
        for (int sample = 0; sample < sampleCount; ++sample) {
            const bool overRange = expectedRail > 0
                ? floatSamples[sample] >= 1.0f
                : floatSamples[sample] <= -1.0f;
            if (overRange) {
                testedOverRangeSample = true;
                if (int16Samples[sample] != expectedRail) {
                    return false;
                }
            }
        }
        return testedOverRangeSample;
    };

    report("dithered quantizer saturates positive over-range samples",
           verifyRail(100.0f, std::numeric_limits<int16_t>::max()));
    report("dithered quantizer saturates negative over-range samples",
           verifyRail(-100.0f, std::numeric_limits<int16_t>::min()));
}

void testRnnoiseNative48kIsland()
{
    RNNoiseFilter rnnoise(
        RNNoiseFilter::OutputMode::ProcessedMono,
        RNNoiseFilter::RateDomain::Native48k);
    TxVoiceProcessor processor;
    TxVoiceProcessor::Processors processors;
    processor.setProcessors(processors);
    processor.setRnnoise(&rnnoise);
    processor.setRnnoiseEnabled(true);
    processor.prepare(48000, 480);

    bool allProcessed = true;
    bool allSized = true;
    bool allDuplicated = true;
    for (int block = 0; block < 12; ++block) {
        QByteArray transportOutput = makeCanonicalTone(
            480, 48000, 700.0f);
        allProcessed = processor.processCapturedInt16(transportOutput)
            && allProcessed;
        allSized = transportOutput.size()
            == 240 * 2 * static_cast<int>(sizeof(int16_t)) && allSized;
        allDuplicated = duplicatedStereo(
            transportOutput, false) && allDuplicated;
    }

    report("RNNoise native 48 kHz island processes complete frames", allProcessed);
    report("RNNoise path preserves 10 ms transport framing", allSized);
    report("TX RNNoise ProcessedMono remains duplicated stereo", allDuplicated);
}

void testDisabledRnnoiseIsNotDereferencedDuringPrepare()
{
    auto rnnoise = std::make_unique<RNNoiseFilter>(
        RNNoiseFilter::OutputMode::ProcessedMono,
        RNNoiseFilter::RateDomain::Native48k);
    TxVoiceProcessor processor;
    processor.setRnnoise(rnnoise.get());
    processor.setRnnoiseEnabled(false);

    // Simulate the stale association that exposed the original ownership bug.
    // A disabled processor must not touch it while prepare() resets the graph.
    rnnoise.reset();
    const bool prepared = processor.prepare(48000, 480);
    processor.setRnnoise(nullptr);
    QByteArray transportOutput = makeCanonicalTone(480, 48000, 700.0f);
    const bool processed = processor.processCapturedInt16(transportOutput);

    report("disabled stale RNNoise association is not reset during prepare",
           prepared && processed);
}

// The latency report: RNNoise's frame, and nothing for the retired gate even
// when a saved order still carries its slot.
void testLatencyAccounting()
{
    RNNoiseFilter rnnoise(
        RNNoiseFilter::OutputMode::ProcessedMono,
        RNNoiseFilter::RateDomain::Native48k);

    TxVoiceProcessor processor;
    TxVoiceProcessor::Processors processors;
    processor.setProcessors(processors);
    processor.setRnnoise(&rnnoise);
    processor.setStageOrder(packedSingleStage(TxVoiceProcessor::Stage::Gate));
    processor.setRnnoiseEnabled(true);
    processor.prepare(48000, 480);

    report("latency report includes the RNNoise frame and no gate term",
           processor.latencyFrames() == 394 + 480,
           "frames=" + std::to_string(processor.latencyFrames()));
}

// The final limiter's look-ahead is its whole delay: the report includes it
// while the limiter is on, follows a change, and drops it while off.
void testLatencyIncludesFinalLimiterLookahead()
{
    AetherSDR::ClientFinalLimiter limiter;
    TxVoiceProcessor processor;
    TxVoiceProcessor::Processors processors;
    processors.finalLimiter = &limiter;
    processor.setProcessors(processors);
    processor.prepare(48000, 480);

    const int defaultFrames = processor.latencyFrames();
    limiter.setLookaheadMs(5.0f);
    const int fiveMs = processor.latencyFrames();
    limiter.setEnabled(false);
    const int off = processor.latencyFrames();
    report("latency includes the final limiter look-ahead while it is on",
           defaultFrames == 394 + 72 && fiveMs == 394 + 240 && off == 394,
           "default=" + std::to_string(defaultFrames) + " 5ms="
               + std::to_string(fiveMs) + " off=" + std::to_string(off));
}

// setRnnoise() is the single publication point for the one processor whose
// owner can retire it mid-stream. Pin the whole cycle: a published filter is
// used, unpublishing takes effect on the very next block without disturbing
// framing, and republishing a retained filter resumes cleanly. AudioEngine
// now keeps the RNNoiseFilter alive for its own lifetime and only unpublishes
// on disable, so this models the real ownership sequence.
void testRnnoisePublicationCycle()
{
    RNNoiseFilter rnnoise(
        RNNoiseFilter::OutputMode::ProcessedMono,
        RNNoiseFilter::RateDomain::Native48k);
    TxVoiceProcessor processor;
    processor.setRnnoise(&rnnoise);
    processor.setRnnoiseEnabled(true);
    const bool prepared = processor.prepare(48000, 480);

    const auto runBlock = [&processor]() {
        QByteArray block = makeCanonicalTone(480, 48000, 700.0f);
        const bool ok = processor.processCapturedInt16(block);
        return std::make_pair(ok, block);
    };

    bool publishedOk = true;
    for (int block = 0; block < 4; ++block) {
        publishedOk = runBlock().first && publishedOk;
    }

    // Unpublish exactly the way AudioEngine's disable path does. The filter
    // object stays alive here, matching the retain-for-lifetime ownership.
    processor.setRnnoise(nullptr);
    const auto unpublished = runBlock();

    // Re-enable exactly the way AudioEngine's enable path does.
    processor.requestRnnoiseReset();
    processor.setRnnoise(&rnnoise);
    const auto republished = runBlock();

    const int expectedBytes = 240 * 2 * static_cast<int>(sizeof(int16_t));
    report("published RNNoise association processes blocks", prepared && publishedOk);
    report("unpublished RNNoise preserves 10 ms transport framing",
           unpublished.first && unpublished.second.size() == expectedBytes
               && duplicatedStereo(unpublished.second, false),
           "bytes=" + std::to_string(unpublished.second.size()));
    report("republishing a retained RNNoise filter resumes cleanly",
           republished.first && republished.second.size() == expectedBytes
               && duplicatedStereo(republished.second, false),
           "bytes=" + std::to_string(republished.second.size()));

    // Framing alone would still pass if setRnnoise(nullptr) were ignored, so
    // prove the stage is actually out of the chain: a processor unpublished
    // before its first block must be sample-identical to one that never had a
    // filter at all. RN2's 480-frame delay line makes any leak visible.
    TxVoiceProcessor unpublishedEarly;
    unpublishedEarly.setRnnoise(&rnnoise);
    unpublishedEarly.setRnnoiseEnabled(true);
    unpublishedEarly.prepare(48000, 480);
    unpublishedEarly.setRnnoise(nullptr);

    TxVoiceProcessor neverPublished;
    neverPublished.setRnnoiseEnabled(true);
    neverPublished.prepare(48000, 480);

    bool bypassMatches = true;
    for (int block = 0; block < 6; ++block) {
        QByteArray a = makeCanonicalTone(480, 48000, 700.0f);
        QByteArray b = makeCanonicalTone(480, 48000, 700.0f);
        const bool okA = unpublishedEarly.processCapturedInt16(a);
        const bool okB = neverPublished.processCapturedInt16(b);
        bypassMatches = okA && okB && a == b && bypassMatches;
    }
    report("unpublishing removes RNNoise from the chain, not just the guard",
           bypassMatches);

    // latencyFrames() must follow the same published state, since it is the
    // accessor callers use to reason about the chain.
    processor.setRnnoise(nullptr);
    const int withoutRnnoise = processor.latencyFrames();
    processor.setRnnoise(&rnnoise);
    const int withRnnoise = processor.latencyFrames();
    report("latencyFrames() tracks the published RNNoise association",
           withRnnoise == withoutRnnoise + 480,
           "without=" + std::to_string(withoutRnnoise)
               + " with=" + std::to_string(withRnnoise));
}

// RN2's per-enable reset belongs to the thread that runs RN2. An off/on that
// lands while a block is inside the filter only asks; the next block clears
// the filter in place before using it. With no channel strip, the post-strip
// measurement is exactly what RN2 produced.
void testRnnoiseResetRunsOnTheProcessingThread()
{
    const auto native48k = [] {
        return std::make_unique<RNNoiseFilter>(
            RNNoiseFilter::OutputMode::ProcessedMono,
            RNNoiseFilter::RateDomain::Native48k);
    };
    const auto start = [](TxVoiceProcessor& processor, RNNoiseFilter* filter) {
        processor.setMeasurementCaptureEnabled(true);
        processor.setRnnoise(filter);
        processor.setRnnoiseEnabled(true);
        return processor.prepare(48000, 480);
    };
    auto reenabledFilter = native48k();
    auto keptFilter = native48k();
    auto freshFilter = native48k();
    TxVoiceProcessor reenabled;
    TxVoiceProcessor kept;
    TxVoiceProcessor fresh;
    const bool started = start(reenabled, reenabledFilter.get())
        && start(kept, keptFilter.get()) && start(fresh, freshFilter.get());

    const std::vector<float> history = makeFloatStereoTone(480, 48000, 1900.0f);
    const std::vector<float> next = makeFloatStereoTone(480, 48000, 700.0f);
    QByteArray transport;
    const bool primed = reenabled.processFloat48(history.data(), 480, transport)
        && kept.processFloat48(history.data(), 480, transport);

    // Off and on again as AudioEngine::setRn2TxEnabled() does it, with no
    // block in between.
    reenabled.setRnnoiseEnabled(false);
    reenabled.setRnnoise(nullptr);
    reenabled.requestRnnoiseReset();
    reenabled.setRnnoise(reenabledFilter.get());
    reenabled.setRnnoiseEnabled(true);

    const bool ran = reenabled.processFloat48(next.data(), 480, transport)
        && kept.processFloat48(next.data(), 480, transport)
        && fresh.processFloat48(next.data(), 480, transport);
    report("a requested RN2 reset runs before the next block uses the filter",
           started && primed && ran
               && reenabled.postChannelStripFloat48Stereo()
                   == fresh.postChannelStripFloat48Stereo());
    report("without a request, RN2 history carries into the next block",
           ran && kept.postChannelStripFloat48Stereo()
                      != fresh.postChannelStripFloat48Stereo());

    // Asking writes nothing to the filter: the owner's thread never touches
    // state that a running block may be inside.
    const auto bytes = [](const std::vector<float>& stereo) {
        return QByteArray(reinterpret_cast<const char*>(stereo.data()),
                          static_cast<int>(stereo.size() * sizeof(float)));
    };
    auto askedFilter = native48k();
    auto twinFilter = native48k();
    QByteArray asked;
    QByteArray twin;
    askedFilter->process48kStereo(bytes(history), asked);
    twinFilter->process48kStereo(bytes(history), twin);
    TxVoiceProcessor owner;
    owner.setRnnoise(askedFilter.get());
    owner.setRnnoiseEnabled(true);
    owner.requestRnnoiseReset();
    askedFilter->process48kStereo(bytes(next), asked);
    twinFilter->process48kStereo(bytes(next), twin);
    report("requesting an RN2 reset leaves the filter untouched",
           !asked.isEmpty() && asked == twin);

    // clearState() is reset() without the free and malloc.
    auto cleared = native48k();
    auto recreated = native48k();
    QByteArray clearedOut;
    QByteArray recreatedOut;
    cleared->process48kStereo(bytes(history), clearedOut);
    recreated->process48kStereo(bytes(history), recreatedOut);
    cleared->clearState();
    recreated->reset();
    cleared->process48kStereo(bytes(next), clearedOut);
    recreated->process48kStereo(bytes(next), recreatedOut);
    report("RNNoiseFilter::clearState() matches reset()",
           cleared->isValid() && !clearedOut.isEmpty() && clearedOut == recreatedOut);
}

// ── The clarity stage ───────────────────────────────────────────────────
// Three strips differ only in what the case sets: a compressor with its phase
// rotator, drive and limiter, an EQ, and the final limiter behind them.
struct ClarityRig {
    AetherSDR::ClientEq eq;
    AetherSDR::ClientComp comp;
    AetherSDR::ClientFinalLimiter limiter;
    AetherSDR::ClientClarity clarity;
    TxVoiceProcessor processor;

    explicit ClarityRig(bool withStage, bool enabled = false, int rotatorStages = 4)
    {
        using namespace AetherSDR;
        ClientEq::BandParams band;
        band.freqHz = 1500.0f;
        band.gainDb = 6.0f;
        band.type = ClientEq::FilterType::Peak;
        eq.prepare(TxVoiceProcessor::kDspRate);
        eq.setBand(0, band);
        eq.setActiveBandCount(1);
        eq.setEnabled(true);
        comp.setEnabled(true);
        comp.setPhaseRotatorStages(rotatorStages);
        comp.setDriveDb(6.0f);
        comp.setLimiterEnabled(true);
        limiter.setEnabled(true);
        if (withStage) {
            loaded = clarity.loadWeights(QStringLiteral(CLARITY_FIXTURE_DIR "/small.bin"));
            clarity.setEnabled(enabled);
        }
        TxVoiceProcessor::Processors p;
        p.eq = &eq;
        p.comp = &comp;
        p.finalLimiter = &limiter;
        p.clarity = withStage ? &clarity : nullptr;
        processor.setProcessors(p);
        prepared = processor.prepare(24000, 4096);
        using Stage = TxVoiceProcessor::Stage;
        uint64_t order = 0;
        prepared = AetherSDR::TxChainLayout::pack(std::vector{Stage::Eq, Stage::Comp}, order)
            && prepared;
        processor.setStageOrder(order);
    }

    // One 20 ms block of a two-tone "voice" at `amplitude`, in place.
    QByteArray run(int block, double amplitude = 0.3)
    {
        constexpr int kFrames = 480;
        QByteArray audio(kFrames * 2 * static_cast<int>(sizeof(int16_t)), Qt::Uninitialized);
        auto* s = reinterpret_cast<int16_t*>(audio.data());
        for (int i = 0; i < kFrames; ++i) {
            const double t = (block * kFrames + i) / 24000.0;
            const double x = amplitude * (std::sin(2.0 * M_PI * 500.0 * t)
                                          + std::sin(2.0 * M_PI * 1700.0 * t));
            s[2 * i] = s[2 * i + 1] = static_cast<int16_t>(x * 32767.0);
        }
        processor.processCapturedInt16(audio);
        return audio;
    }

    bool loaded{false};
    bool prepared{false};
};

double int16Rms(const QByteArray& audio)
{
    const auto* s = reinterpret_cast<const int16_t*>(audio.constData());
    const int n = audio.size() / static_cast<int>(sizeof(int16_t));
    double sum = 0.0;
    for (int i = 0; i < n; ++i) {
        sum += static_cast<double>(s[i]) * s[i];
    }
    return n > 0 ? std::sqrt(sum / n) : 0.0;
}

// Off, the strip is the one without the stage: same bytes, same delay.
void testClarityOffIsTheStripWithoutIt()
{
    ClarityRig without(false);
    ClarityRig off(true, false);
    bool same = off.loaded && without.prepared && off.prepared;
    for (int i = 0; i < 50; ++i) {
        same = same && without.run(i) == off.run(i);
    }
    report("clarity off: bytes identical to a strip without the stage", same);
    report("clarity off: latency identical to a strip without the stage",
           off.clarity.isReady()
               && without.processor.latencyFrames() == off.processor.latencyFrames());
    report("clarity off: the compressor's phase rotator still runs",
           off.processor.lastStripFacts().ran(AetherSDR::TxVoiceFunction::PhaseRotator)
               && !off.processor.lastStripFacts().ran(AetherSDR::TxVoiceFunction::Cessb));
}

// ── The Compressor's switch ─────────────────────────────────────────────
// The strip with one compressor in it, float in and float out of the stages.
struct CompRig {
    AetherSDR::ClientComp comp;
    TxVoiceProcessor processor;
    bool prepared{false};

    explicit CompRig(bool withStage = true)
    {
        TxVoiceProcessor::Processors p;
        p.comp = withStage ? &comp : nullptr;
        processor.setProcessors(p);
        prepared = processor.prepare(TxVoiceProcessor::kDspRate, 4096);
        processor.setMeasurementCaptureEnabled(true);
        processor.setStageOrder(static_cast<uint64_t>(TxVoiceProcessor::Stage::Comp));
    }
    void set(const AetherSDR::ClientCompOffState& c)
    {
        comp.setEnabled(c.enabled);
        comp.setRatio(c.ratio);
        comp.setMakeupDb(c.makeupDb);
        comp.setDriveDb(c.driveDb);
        comp.setPhaseRotatorStages(c.phaseRotatorStages);
        comp.setLimiterEnabled(c.limiterEnabled);
        comp.setLimiterCeilingDb(c.limiterCeilingDb);
    }
    std::vector<float> run(const std::vector<float>& in)
    {
        QByteArray out;
        prepared = processor.processFloat48(in.data(), static_cast<int>(in.size() / 2), out) && prepared;
        const QByteArray& f = processor.postChannelStripFloat48Stereo();
        const auto* s = reinterpret_cast<const float*>(f.constData());
        return {s, s + f.size() / static_cast<int>(sizeof(float))};
    }
};

// 10 ms of a lopsided voice-like sound: silence, quiet, and well over full scale.
std::vector<float> compInput(int block)
{
    constexpr int kFrames = 480;
    constexpr std::array<double, 5> kLevels{0.0, 0.05, 0.4, 1.4, 0.2};
    const double level = kLevels[static_cast<std::size_t>(block / 4) % kLevels.size()];
    std::vector<float> x(2 * kFrames);
    for (int i = 0; i < kFrames; ++i) {
        const double t = (block * kFrames + i) / 48000.0;
        const double v = level * (0.6 * std::sin(2.0 * M_PI * 220.0 * t)
                                  + 0.3 * std::sin(2.0 * M_PI * 440.0 * t + 0.9)
                                  + 0.1 * std::sin(2.0 * M_PI * 1900.0 * t));
        x[2 * static_cast<std::size_t>(i)] = static_cast<float>(v);
        x[2 * static_cast<std::size_t>(i) + 1] = static_cast<float>(v);
    }
    return x;
}

void testCompOffIsTheStripWithoutIt()
{
    CompRig off;
    CompRig without(false);
    off.set({.enabled = false, .driveDb = 12.0f, .phaseRotatorStages = 4,
             .limiterEnabled = true, .limiterCeilingDb = -20.0f});
    bool same = true;
    bool idle = true;
    for (int i = 0; i < 40; ++i) {
        const std::vector<float> in = compInput(i);
        const std::vector<float> out = off.run(in);
        same = same && out == in && out == without.run(in);
        const AetherSDR::TxStripFacts facts = off.processor.lastStripFacts();
        idle = idle && facts.passesStrip && facts.ranMask == 0 && facts.suppressedMask == 0;
    }
    report("compressor off: Drive, Phase and limiter are out of the audio too",
           same && off.prepared && without.prepared);
    report("compressor off: the facts name nothing of it", idle);
}

// Settings from before "off means off": the samples a stage that was off
// made then, against those the same settings make now, as migrated.
void testMigratedCompSoundsTheSame()
{
    using F = AetherSDR::TxVoiceFunction;
    bool sameAudio = true;
    bool sameFacts = true;
    int cases = 0;
    for (const float drive : {0.0f, 0.5f, 6.0f, 18.0f}) {
        for (const int phase : {0, 1, 4, 6}) {
            for (const bool limiter : {false, true}) {
                for (const float ceiling : {-1.0f, -9.5f}) {
                    for (const unsigned held : {0u, 1u << AetherSDR::txIndex(F::PhaseRotator),
                                                1u << AetherSDR::txIndex(F::Compressor)}) {
                        AetherSDR::ClientCompOffState saved{
                            .enabled = false, .ratio = 4.0f, .makeupDb = 9.0f, .driveDb = drive,
                            .phaseRotatorStages = phase, .limiterEnabled = limiter,
                            .limiterCeilingDb = ceiling};
                        if (!saved.usedWhileOff()) {
                            continue;
                        }
                        // What the strip did then with a stage that was off.
                        CompRig then;
                        then.set(saved);
                        const bool rotator = phase > 0;
                        const bool compression = drive > 0.0f && limiter;
                        const bool skipRotator =
                            rotator && (held >> AetherSDR::txIndex(F::PhaseRotator) & 1u);
                        const bool skipCompression =
                            compression && (held >> AetherSDR::txIndex(F::Compressor) & 1u);

                        saved.keepSound();
                        CompRig now;
                        now.set(saved);
                        now.processor.setRadioHeldFunctions(static_cast<std::uint8_t>(held));
                        for (int i = 0; i < 24; ++i) {
                            const std::vector<float> in = compInput(i);
                            std::vector<float> before = in;
                            then.comp.process(before.data(), 480, 2, skipRotator, skipCompression);
                            const std::vector<float> after = now.run(in);
                            sameAudio = sameAudio && now.prepared && after.size() == before.size()
                                && std::memcmp(after.data(), before.data(),
                                               before.size() * sizeof(float)) == 0;
                            const AetherSDR::TxStripFacts f = now.processor.lastStripFacts();
                            sameFacts = sameFacts
                                && f.ran(F::PhaseRotator) == (rotator && !skipRotator)
                                && f.suppressed(F::PhaseRotator) == skipRotator
                                && f.ran(F::Compressor) == (compression && !skipCompression)
                                && f.suppressed(F::Compressor) == skipCompression;
                        }
                        ++cases;
                    }
                }
            }
        }
    }
    report("a compressor that was off with Drive, Phase or a limiter: same samples as migrated",
           sameAudio && cases > 100);
    report("... and the same functions left to the radio", sameFacts);
}

void testCompSwitchDoesNotClick()
{
    CompRig rig;
    const AetherSDR::ClientCompOffState settings{
        .enabled = true, .ratio = 1.0f, .makeupDb = 12.0f, .driveDb = 0.0f,
        .phaseRotatorStages = 0, .limiterEnabled = true, .limiterCeilingDb = -1.0f};
    rig.set(settings);
    // 100 Hz at 0.2: 0.0026 a sample at most, 0.0104 with the 12 dB.
    const auto tone = [](int block) {
        std::vector<float> x(2 * 128);
        for (int i = 0; i < 128; ++i) {
            const double t = (block * 128 + i) / 48000.0;
            x[2 * static_cast<std::size_t>(i)] = x[2 * static_cast<std::size_t>(i) + 1] =
                static_cast<float>(0.2 * std::cos(2.0 * M_PI * 100.0 * t));
        }
        return x;
    };
    double worst = 0.0;
    double last = 0.0;
    bool loudAtOnce = false;
    bool passesWhenOff = false;
    bool meterMoved = false;
    bool meterRests = false;
    for (int block = 0; block < 60; ++block) {
        // Off at the crest of the tone, where a cut would be largest; then on.
        if (block == 15) rig.comp.setEnabled(false);
        if (block == 30) rig.comp.setEnabled(true);
        const std::vector<float> in = tone(block);
        const std::vector<float> out = rig.run(in);
        if (block == 0) {
            loudAtOnce = out[0] > 0.7f;  // nothing to fade from
            last = static_cast<double>(out[0]);
        }
        for (std::size_t i = 0; i < out.size(); i += 2) {
            worst = std::max(worst, std::abs(static_cast<double>(out[i]) - last));
            last = static_cast<double>(out[i]);
        }
        if (block == 14) meterMoved = rig.comp.outputPeakDb() > -20.0f;
        if (block == 20) {
            passesWhenOff = out == in;
            meterRests = rig.comp.outputPeakDb() <= -120.0f && rig.comp.inputPeakDb() <= -120.0f;
        }
    }
    report("compressor switched while transmitting: no step in the audio", worst < 0.02,
           QString::number(worst).toStdString());
    report("... full strength from the first block of a stream", loudAtOnce);
    report("... untouched audio once it is off", passesWhenOff);
    report("... and its meters fall to rest", meterMoved && meterRests);

    // On again it starts fresh: a limiter driven hard before would hold the
    // level down for its release time.
    CompRig hot;
    hot.set(settings);
    CompRig fresh;
    fresh.set({.enabled = false, .ratio = 1.0f, .makeupDb = 12.0f});
    for (int i = 0; i < 4; ++i) {
        hot.run(std::vector<float>(2 * 480, 1.0f));
    }
    hot.comp.setEnabled(false);
    const std::vector<float> quiet(2 * 480, 0.01f);
    hot.run(quiet);
    fresh.run(quiet);
    hot.comp.setEnabled(true);
    fresh.comp.setEnabled(true);
    report("... and holds nothing from before", hot.run(quiet) == fresh.run(quiet));
}

void testClarityOnAddsItsDelayAndOwnsItsFunctions()
{
    using F = AetherSDR::TxVoiceFunction;
    ClarityRig off(true, false);
    ClarityRig on(true, true);
    bool differs = false;
    for (int i = 0; i < 50; ++i) {
        differs = (off.run(i) != on.run(i)) || differs;
    }
    report("clarity on: it is in the audio", on.loaded && differs);
    report("clarity on: latency grows by the stage's own delay",
           on.clarity.latencyFrames() > 0
               && on.processor.latencyFrames()
                   == off.processor.latencyFrames() + on.clarity.latencyFrames());
    const AetherSDR::TxStripFacts facts = on.processor.lastStripFacts();
    report("clarity on: the facts name rotator, compressor and peak control",
           facts.ran(F::PhaseRotator) && facts.ran(F::Compressor) && facts.ran(F::Cessb));

    // One rotator: the compressor's setting makes no difference to the audio.
    ClarityRig rotatorSet(true, true, 4);
    ClarityRig rotatorUnset(true, true, 0);
    bool same = true;
    for (int i = 0; i < 50; ++i) {
        same = same && rotatorSet.run(i) == rotatorUnset.run(i);
    }
    report("clarity on: the compressor's phase rotator does not run too", same);
}

// Outside a voice mode, or while the radio holds one of its functions, the
// stage leaves the audio alone and resumes without sound from before.
void testClarityStepsAside()
{
    using F = AetherSDR::TxVoiceFunction;
    ClarityRig off(true, false);
    ClarityRig digital(true, true);
    digital.processor.setVoiceMode(false);
    bool same = true;
    for (int i = 0; i < 50; ++i) {
        same = same && off.run(i) == digital.run(i);
    }
    report("clarity on, digital mode: bytes identical to off", same);
    report("clarity on, digital mode: no delay, nothing owned, switch kept",
           digital.processor.latencyFrames() == off.processor.latencyFrames()
               && !digital.processor.lastStripFacts().ran(F::Cessb)
               && digital.clarity.isEnabled());

    ClarityRig heldOff(true, false);
    ClarityRig held(true, true);
    for (AetherSDR::TxVoiceFunction f : AetherSDR::kTxClarityFunctions) {
        const auto bit = static_cast<std::uint8_t>(1u << AetherSDR::txIndex(f));
        held.processor.reset();
        heldOff.processor.reset();
        held.processor.setRadioHeldFunctions(bit);
        heldOff.processor.setRadioHeldFunctions(bit);
        bool equal = true;
        for (int i = 0; i < 20; ++i) {
            equal = equal && heldOff.run(i) == held.run(i);
        }
        const AetherSDR::TxStripFacts facts = held.processor.lastStripFacts();
        report("clarity on, function held by the radio: bytes identical to off, reported held",
               equal && facts.suppressed(f) && !facts.ran(F::Cessb)
                   && held.processor.latencyFrames() == heldOff.processor.latencyFrames());
    }

    // Loud audio, a hold, silence, then the hold ends: only silence may follow.
    ClarityRig resumed(true, true);
    for (int i = 0; i < 50; ++i) {
        resumed.run(i);
    }
    resumed.processor.setRadioHeldFunctions(AetherSDR::kTxClarityMask);
    for (int i = 50; i < 100; ++i) {
        resumed.run(i, 0.0);
    }
    resumed.processor.setRadioHeldFunctions(0);
    double loudest = 0.0;
    for (int i = 100; i < 130; ++i) {
        loudest = std::max(loudest, int16Rms(resumed.run(i, 0.0)));
    }
    report("clarity resumes after a hold without replaying old audio", loudest < 4.0,
           "loudest block RMS " + std::to_string(loudest));
}

// A transmit filter wider than the stage can send: it stays out rather than
// narrow the signal, also when the filter opens mid-transmission.
void testClarityLeavesAWideFilterAlone()
{
    using F = AetherSDR::TxVoiceFunction;
    ClarityRig off(true, false);
    ClarityRig wide(true, true);
    wide.clarity.setRadioFilter(50, 8000);
    bool same = wide.loaded;
    for (int i = 0; i < 50; ++i) {
        same = same && off.run(i) == wide.run(i);
    }
    report("clarity on, wide filter: bytes identical to off", same);
    report("clarity on, wide filter: no delay, nothing owned, switch kept",
           wide.processor.latencyFrames() == off.processor.latencyFrames()
               && !wide.processor.lastStripFacts().ran(F::Cessb) && wide.clarity.isEnabled());

    wide.clarity.setRadioFilter(100, wide.clarity.outputBand().highHz);
    bool differs = false;
    for (int i = 50; i < 100; ++i) {
        differs = (off.run(i) != wide.run(i)) || differs;
    }
    report("clarity on, filter narrowed while running: back in the audio",
           differs && wide.processor.lastStripFacts().ran(F::Cessb));
    wide.clarity.setRadioFilter(50, 7000);
    wide.run(100);
    report("clarity on, filter widened while running: out of the audio",
           !wide.processor.lastStripFacts().ran(F::Cessb)
               && wide.processor.latencyFrames() == off.processor.latencyFrames());

    wide.clarity.setRadioFilter(50, 6000);
    for (int i = 101; i < 120; ++i) {
        wide.run(i);
    }
    report("clarity runs through a 6 kHz filter, following it",
           wide.processor.lastStripFacts().ran(F::Cessb)
               && wide.clarity.outputBand().highHz == 5920);
}

} // namespace

int main()
{
    testCompOffIsTheStripWithoutIt();
    testMigratedCompSoundsTheSame();
    testCompSwitchDoesNotClick();
    testClarityOffIsTheStripWithoutIt();
    testClarityOnAddsItsDelayAndOwnsItsFunctions();
    testClarityStepsAside();
    testClarityLeavesAWideFilterAlone();
    testFixedRateContract();
    testVoiceSrcBandwidthAndAliasRejection();
    testCapturedRateSrcBandwidthAndAliasRejection();
    testVoiceSrcLatencyBudgets();
    testReusableBuffersPreserveCapacity();
    testCapturedTransportUsesCallerOwnedStorage();
    testResamplerResetRestoresFreshState();
    test48kBypassAndMeasurementBoundaries();
    testMicPathReachesEgressAsDuplicatedMono();
    testDuplicatedMonoEgressIsExact();
    testEgressSumsStereoToMono();
    testDeviceRateNormalization();
    testFloat48OfflineEntryAvoidsInputQuantization();
    testCapturedFloat32EntryAvoidsInputQuantization();
    testCapturedFloat32MatchesInt16ForRepresentableAudio();
    testChannelStripRunsAt48k();
    testVoiceControlsStayFixedWithinTheBlock();
    testNinthSlotStageRuns();
    testCfcStageRunsAndBypasses();
    testMultibandStageRunsAndBypasses();
    testNonFiniteSamplesCannotPoisonEgressSrc();
    testNonFiniteCapturedFloatCannotPoisonIngressSrc();
    testMeasurementCaptureCanBeDisabled();
    testBlockBoundaryContinuityAndReset();
    testOversizedCaptureBlockIsProcessed();
    testTransportTpdfDither();
    testDitheredTransportSaturatesAtInt16Rails();
    testRnnoiseNative48kIsland();
    testDisabledRnnoiseIsNotDereferencedDuringPrepare();
    testRnnoisePublicationCycle();
    testRnnoiseResetRunsOnTheProcessingThread();
    testLatencyAccounting();
    testLatencyIncludesFinalLimiterLookahead();

    std::printf("\n%s (%d failure%s)\n",
                g_failed == 0 ? "PASS" : "FAIL",
                g_failed,
                g_failed == 1 ? "" : "s");
    return g_failed == 0 ? 0 : 1;
}
