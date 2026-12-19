// NR2 common-mode (receiver AGC) tracking: sub-dB and stochastic level
// changes, reseeding after exact silence, and the guards that keep tones and
// speech from being treated as a broadband noise rise.

#include "spectral_nr_fixtures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

namespace {

using namespace spectral_nr_fixtures;

void test_subtle_common_mode_agc_invariance()
{
    // AGC-T can move the post-demodulated noise floor by less than a decibel.
    // Repeating exactly the same noise realization at each level isolates that
    // coherent gain change from ordinary finite-window RMS variance. Alternating
    // raised and baseline segments also exposes slow reference absorption.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int segmentSeconds = 4;
    constexpr int segmentSamples = segmentSeconds * sampleRate;
    constexpr int warmupSamples = 8 * sampleRate;
    constexpr std::array<double, 4> riseDb = {0.10, 0.25, 0.50, 1.00};
    constexpr int segmentCount = 2 * static_cast<int>(riseDb.size()) + 1;
    constexpr int totalSamples = warmupSamples
        + segmentCount * segmentSamples;
    const double lowPassAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 3000.0 / sampleRate);
    const double highPassAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 200.0 / sampleRate);

    for (const bool colored : {false, true}) {
        std::vector<float> repeatedNoise(segmentSamples);
        std::uint32_t randomState = colored ? 0x7362616eu : 0x7363616cu;
        double lowPass1 = 0.0;
        double lowPass2 = 0.0;
        double lowPass3 = 0.0;
        double lowPass4 = 0.0;
        double lowFrequency = 0.0;
        for (int i = 0; i < segmentSamples; ++i) {
            randomState = 1664525u * randomState + 1013904223u;
            const double white =
                2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0;
            lowPass1 += lowPassAlpha * (white - lowPass1);
            lowPass2 += lowPassAlpha * (lowPass1 - lowPass2);
            lowPass3 += lowPassAlpha * (lowPass2 - lowPass3);
            lowPass4 += lowPassAlpha * (lowPass3 - lowPass4);
            lowFrequency += highPassAlpha * (lowPass4 - lowFrequency);
            const double noise = colored
                ? 2.5 * (lowPass4 - lowFrequency)
                : white;
            repeatedNoise[i] = static_cast<float>(0.030 * noise);
        }

        std::vector<float> input(totalSamples);
        for (int i = 0; i < warmupSamples; ++i) {
            input[i] = repeatedNoise[i % segmentSamples];
        }
        for (int segment = 0; segment < segmentCount; ++segment) {
            const bool raised = segment % 2 != 0;
            const double amplitudeScale = raised
                ? std::pow(10.0, riseDb[(segment - 1) / 2] / 20.0)
                : 1.0;
            for (int i = 0; i < segmentSamples; ++i) {
                input[warmupSamples + segment * segmentSamples + i] =
                    static_cast<float>(amplitudeScale * repeatedNoise[i]);
            }
        }

        double worstSteadyExcess = 0.0;
        double worstReturnError = 0.0;
        for (const int npeMethod : {0, 1, 2}) {
            const std::vector<float> output = processWithGeometry(
                input, fftSize, 4, 73, 0.10f, true, 2, 0.90f,
                npeMethod, false, 0.35f);
            const char* methodName = npeMethod == 0 ? "OSMS"
                : npeMethod == 1 ? "MMSE" : "NSTAT";
            for (int rise = 0; rise < static_cast<int>(riseDb.size()); ++rise) {
                const int beforeStart = warmupSamples
                    + (2 * rise) * segmentSamples;
                const int raisedStart = warmupSamples
                    + (2 * rise + 1) * segmentSamples;
                const int afterStart = warmupSamples
                    + (2 * rise + 2) * segmentSamples;
                const int measureOffset = 2 * sampleRate;
                const int measureEndOffset = 7 * sampleRate / 2;
                const double beforeDbfs = outputRmsDbfs(
                    output, beforeStart + measureOffset,
                    beforeStart + measureEndOffset, fftSize);
                const double raisedDbfs = outputRmsDbfs(
                    output, raisedStart + measureOffset,
                    raisedStart + measureEndOffset, fftSize);
                const double afterDbfs = outputRmsDbfs(
                    output, afterStart + measureOffset,
                    afterStart + measureEndOffset, fftSize);
                const double baselineDbfs = 0.5 * (beforeDbfs + afterDbfs);
                const double steadyExcess = raisedDbfs - baselineDbfs;
                const double returnError = afterDbfs - beforeDbfs;
                std::printf(" subtle AGC %-7s %s %+.2f dB: residual %+.3f dB, "
                            "return %+.3f dB\n",
                            colored ? "colored" : "white", methodName,
                            riseDb[rise], steadyExcess, returnError);
                const double allowedExcess = std::min(
                    0.50, std::max(0.12, 0.70 * riseDb[rise]));
                worstSteadyExcess = std::max(
                    worstSteadyExcess, steadyExcess - allowedExcess);
                worstReturnError = std::max(
                    worstReturnError, std::abs(returnError));
            }
        }
        const std::string prefix = colored
            ? "subtle_agc: colored" : "subtle_agc: white";
        report((prefix + " coherent rises preserve the residual target").c_str(),
               worstSteadyExcess <= 0.0);
        report((prefix + " level returns do not drift the residual target").c_str(),
               worstReturnError < 0.25);
    }
}

void test_stochastic_low_depth_agc_breathing()
{
    // Live receiver noise is stochastic rather than an exactly repeated FFT
    // realization. A slow, sub-dB high state must not create a positive
    // residual-noise bloom at the NR2 output.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int totalSamples = 24 * sampleRate;
    constexpr double breathingDb = 0.50;
    constexpr double breathingHz = 0.25;
    std::vector<float> input(totalSamples);
    std::uint32_t randomState = 0x62726561u;
    for (int i = 0; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0;
        const double phase = 2.0 * std::numbers::pi * breathingHz * i
            / sampleRate;
        const double amplitude = 0.030 * std::pow(
            10.0, breathingDb * std::sin(phase) / 20.0);
        input[i] = static_cast<float>(amplitude * white);
    }

    double worstOutputSwingDb = -std::numeric_limits<double>::infinity();
    for (const int npeMethod : {0, 1, 2}) {
        const std::vector<float> output = processWithGeometry(
            input, fftSize, 4, 73, 0.10f, true, 2, 0.90f,
            npeMethod, false, 0.35f);
        double highEnergy = 0.0;
        double lowEnergy = 0.0;
        int highCount = 0;
        int lowCount = 0;
        for (int i = 8 * sampleRate; i < totalSamples - fftSize; ++i) {
            const double phase = 2.0 * std::numbers::pi * breathingHz * i
                / sampleRate;
            const double modulation = std::sin(phase);
            const double sample = output[i + fftSize];
            if (modulation >= 0.70) {
                highEnergy += sample * sample;
                ++highCount;
            } else if (modulation <= -0.70) {
                lowEnergy += sample * sample;
                ++lowCount;
            }
        }
        const double outputSwingDb = 10.0 * std::log10(
            std::max(highEnergy / std::max(highCount, 1), 1e-20)
            / std::max(lowEnergy / std::max(lowCount, 1), 1e-20));
        const char* methodName = npeMethod == 0 ? "OSMS"
            : npeMethod == 1 ? "MMSE" : "NSTAT";
        std::printf(" stochastic breathing %s: output swing %+.3f dB\n",
                    methodName, outputSwingDb);
        worstOutputSwingDb = std::max(worstOutputSwingDb, outputSwingDb);
    }
    report("continuous_agc: stochastic sub-dB high states do not bloom",
           worstOutputSwingDb < 0.50);
}

void test_silence_to_wanted_signal_reseed()
{
    // Squelch and digital sources can deliver exact zeroes long enough for the
    // common-mode reference to mature without any usable energy. The first
    // wanted signal must seed that empty reference without being interpreted
    // as a receiver-AGC noise rise on the following frames.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int signalStart = 3 * sampleRate;
    constexpr int totalSamples = 8 * sampleRate;
    std::vector<float> speech(totalSamples, 0.0f);
    std::vector<float> tone(totalSamples, 0.0f);
    std::vector<float> noise(totalSamples, 0.0f);
    std::vector<float> narrowNoise(totalSamples, 0.0f);
    std::uint32_t noiseState = 0x73696c65u;
    const double lowPassAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 3000.0 / sampleRate);
    const double highPassAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 200.0 / sampleRate);
    double lowPass1 = 0.0;
    double lowPass2 = 0.0;
    double lowPass3 = 0.0;
    double lowPass4 = 0.0;
    double lowFrequency = 0.0;
    const double narrowAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 70.0 / sampleRate);
    double narrowBaseband = 0.0;
    double narrowPhase = 0.0;
    double speechPhase = 0.0;
    double tonePhase = 0.0;
    for (int i = signalStart; i < totalSamples; ++i) {
        noiseState = 1664525u * noiseState + 1013904223u;
        const double white =
            2.0 * static_cast<double>(noiseState) / 4294967295.0 - 1.0;
        lowPass1 += lowPassAlpha * (white - lowPass1);
        lowPass2 += lowPassAlpha * (lowPass1 - lowPass2);
        lowPass3 += lowPassAlpha * (lowPass2 - lowPass3);
        lowPass4 += lowPassAlpha * (lowPass3 - lowPass4);
        lowFrequency += highPassAlpha * (lowPass4 - lowFrequency);
        const double bandNoise = 2.5 * (lowPass4 - lowFrequency);
        narrowBaseband += narrowAlpha * (white - narrowBaseband);
        narrowPhase += 2.0 * std::numbers::pi * 1100.0 / sampleRate;
        speechPhase += 2.0 * std::numbers::pi * 180.0 / sampleRate;
        tonePhase += 2.0 * std::numbers::pi * 1150.0 / sampleRate;
        speech[i] = static_cast<float>(
            0.30 * std::sin(speechPhase)
            + 0.14 * std::sin(2.0 * speechPhase)
            + 0.07 * std::sin(4.0 * speechPhase));
        tone[i] = static_cast<float>(0.12 * std::sin(tonePhase));
        noise[i] = static_cast<float>(0.030 * bandNoise);
        narrowNoise[i] = static_cast<float>(
            0.20 * narrowBaseband * std::cos(narrowPhase));
    }

    double worstSpeechFadeDb = 0.0;
    double worstSpeechLateGainDb = 0.0;
    double worstToneFadeDb = 0.0;
    double worstToneLateGainDb = 0.0;
    double leastNoiseSuppressionDb =
        -std::numeric_limits<double>::infinity();
    double narrowNoiseGainDb[3]{};
    for (const int npeMethod : {0, 1, 2}) {
        const std::vector<float> speechOutput = processWithGeometry(
            speech, fftSize, 4, 73, 0.00f, true, 2, 0.85f,
            npeMethod, false, 0.20f);
        const std::vector<float> toneOutput = processWithGeometry(
            tone, fftSize, 4, 73, 0.00f, true, 2, 0.85f,
            npeMethod, false, 0.20f);
        const std::vector<float> noiseOutput = processWithGeometry(
            noise, fftSize, 4, 73, 0.00f, true, 2, 0.85f,
            npeMethod, false, 0.20f);
        const std::vector<float> narrowNoiseOutput = processWithGeometry(
            narrowNoise, fftSize, 4, 73, 0.00f, true, 2, 0.85f,
            npeMethod, false, 0.20f);
        const double speechEarlyGainDb = projectedSignalGainDb(
            speech, speechOutput, signalStart + sampleRate / 4,
            signalStart + 3 * sampleRate / 4, fftSize);
        const double speechLateGainDb = projectedSignalGainDb(
            speech, speechOutput, 6 * sampleRate, 7 * sampleRate, fftSize);
        const double toneEarlyGainDb = projectedSignalGainDb(
            tone, toneOutput, signalStart + sampleRate / 4,
            signalStart + 3 * sampleRate / 4, fftSize);
        const double toneLateGainDb = projectedSignalGainDb(
            tone, toneOutput, 6 * sampleRate, 7 * sampleRate, fftSize);
        const double noiseLateGainDb = outputRmsDbfs(
            noiseOutput, 6 * sampleRate, 7 * sampleRate, fftSize)
            - outputRmsDbfs(noise, 6 * sampleRate, 7 * sampleRate, 0);
        narrowNoiseGainDb[npeMethod] = outputRmsDbfs(
            narrowNoiseOutput, 6 * sampleRate, 7 * sampleRate, fftSize)
            - outputRmsDbfs(narrowNoise, 6 * sampleRate, 7 * sampleRate, 0);
        const char* methodName = npeMethod == 0 ? "OSMS"
            : npeMethod == 1 ? "MMSE" : "NSTAT";
        std::printf(" silence reseed %s: speech %+.2f/%+.2f dB, "
                    "tone %+.2f/%+.2f dB, noise %+.2f dB, narrow %+.2f dB\n",
                    methodName, speechEarlyGainDb, speechLateGainDb,
                    toneEarlyGainDb, toneLateGainDb, noiseLateGainDb,
                    narrowNoiseGainDb[npeMethod]);
        worstSpeechFadeDb = std::min(
            worstSpeechFadeDb, speechLateGainDb - speechEarlyGainDb);
        worstSpeechLateGainDb = std::min(
            worstSpeechLateGainDb, speechLateGainDb);
        worstToneFadeDb = std::min(
            worstToneFadeDb, toneLateGainDb - toneEarlyGainDb);
        worstToneLateGainDb = std::min(worstToneLateGainDb, toneLateGainDb);
        leastNoiseSuppressionDb = std::max(
            leastNoiseSuppressionDb, noiseLateGainDb);
    }
    report("continuous_agc: speech after mature silence remains audible",
           worstSpeechFadeDb > -3.0 && worstSpeechLateGainDb > -12.0);
    report("continuous_agc: tone after mature silence remains audible",
           worstToneFadeDb > -3.0 && worstToneLateGainDb > -6.0);
    report("continuous_agc: noise after mature silence re-enables suppression",
           leastNoiseSuppressionDb < -3.0);
    // NPE methods estimate the floor differently and do not promise a fixed
    // attenuation ranking. FFT/library rounding can legitimately swap MMSE
    // and NSTAT at this very low residual. The contract here is that colored
    // noise cannot bypass suppression after exact-silence recovery;
    // spectral_nr_quality_test verifies that the methods stay distinct.
    report("continuous_agc: colored noise reacquires configured suppression",
           narrowNoiseGainDb[0] < -20.0
               && narrowNoiseGainDb[1] < -20.0
               && narrowNoiseGainDb[2] < -20.0);
}

void test_silence_to_mixed_signal_balance()
{
    // Real receiver audio never presents isolated clean speech: the wanted
    // signal and the AGC-raised static occupy the same FFT bins. A recovery
    // path that protects speech by opening those bins can therefore preserve
    // the projection while audibly raising the residual noise. Exercise that
    // mixed condition after a mature exact-zero reference.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int signalStart = 3 * sampleRate;
    constexpr int signalEnd = 11 * sampleRate;
    constexpr int totalSamples = 14 * sampleRate;
    std::vector<float> speech(totalSamples, 0.0f);
    std::vector<float> tone(totalSamples, 0.0f);
    std::vector<float> noise(totalSamples, 0.0f);
    std::vector<float> speechAndNoise(totalSamples, 0.0f);
    std::vector<float> toneAndNoise(totalSamples, 0.0f);
    std::uint32_t randomState = 0x6d697865u;
    const double lowPassAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 3000.0 / sampleRate);
    const double highPassAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 200.0 / sampleRate);
    double lowPass1 = 0.0;
    double lowPass2 = 0.0;
    double lowPass3 = 0.0;
    double lowPass4 = 0.0;
    double lowFrequency = 0.0;
    double speechPhase = 0.0;
    double tonePhase = 0.0;
    for (int i = signalStart; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0;
        lowPass1 += lowPassAlpha * (white - lowPass1);
        lowPass2 += lowPassAlpha * (lowPass1 - lowPass2);
        lowPass3 += lowPassAlpha * (lowPass2 - lowPass3);
        lowPass4 += lowPassAlpha * (lowPass3 - lowPass4);
        lowFrequency += highPassAlpha * (lowPass4 - lowFrequency);
        noise[i] = static_cast<float>(
            0.030 * 2.5 * (lowPass4 - lowFrequency));
        if (i < signalEnd) {
            speechPhase += 2.0 * std::numbers::pi * 180.0 / sampleRate;
            tonePhase += 2.0 * std::numbers::pi * 1150.0 / sampleRate;
            speech[i] = static_cast<float>(
                0.30 * std::sin(speechPhase)
                + 0.14 * std::sin(2.0 * speechPhase)
                + 0.07 * std::sin(4.0 * speechPhase));
            tone[i] = static_cast<float>(0.12 * std::sin(tonePhase));
        }
        speechAndNoise[i] = speech[i] + noise[i];
        toneAndNoise[i] = tone[i] + noise[i];
    }

    double worstSpeechLateGainDb = 0.0;
    double worstSpeechDriftDb = 0.0;
    double worstToneLateGainDb = 0.0;
    double worstToneDriftDb = 0.0;
    double loudestConfiguredEarlyResidualDbfs =
        -std::numeric_limits<double>::infinity();
    std::array<double, 3> postSpeechDbfsByMethod{};
    std::array<double, 3> postSpeechRiseDbByMethod{};
    for (const int npeMethod : {0, 1, 2}) {
        const std::vector<float> speechOutput = processWithGeometry(
            speechAndNoise, fftSize, 4, 73, 0.00f, true, 2, 0.85f,
            npeMethod, false, 0.20f);
        const std::vector<float> toneOutput = processWithGeometry(
            toneAndNoise, fftSize, 4, 73, 0.00f, true, 2, 0.85f,
            npeMethod, false, 0.20f);
        const std::vector<float> noiseOutput = processWithGeometry(
            noise, fftSize, 4, 73, 0.00f, true, 2, 0.85f,
            npeMethod, false, 0.20f);
        const int earlyStart = signalStart + sampleRate / 4;
        const int earlyEnd = signalStart + 3 * sampleRate / 4;
        const int lateStart = signalEnd - sampleRate;
        const int lateEnd = signalEnd - sampleRate / 4;
        const int postStart = signalEnd + sampleRate / 5;
        const int postEnd = signalEnd + sampleRate / 2;
        const double speechEarlyGainDb = projectedSignalGainDb(
            speech, speechOutput, earlyStart, earlyEnd, fftSize);
        const double speechLateGainDb = projectedSignalGainDb(
            speech, speechOutput, lateStart, lateEnd, fftSize);
        const double toneEarlyGainDb = projectedSignalGainDb(
            tone, toneOutput, earlyStart, earlyEnd, fftSize);
        const double toneLateGainDb = projectedSignalGainDb(
            tone, toneOutput, lateStart, lateEnd, fftSize);
        const double speechEarlyResidualDbfs = projectedResidualDbfs(
            speech, speechOutput, earlyStart, earlyEnd, fftSize);
        const double speechLateResidualDbfs = projectedResidualDbfs(
            speech, speechOutput, lateStart, lateEnd, fftSize);
        const double toneEarlyResidualDbfs = projectedResidualDbfs(
            tone, toneOutput, earlyStart, earlyEnd, fftSize);
        const double postSpeechDbfs = outputRmsDbfs(
            speechOutput, postStart, postEnd, fftSize);
        const double noiseControlDbfs = outputRmsDbfs(
            noiseOutput, postStart, postEnd, fftSize);
        const char* methodName = npeMethod == 0 ? "OSMS"
            : npeMethod == 1 ? "MMSE" : "NSTAT";
        std::printf(" mixed balance %s: speech %+.2f/%+.2f dB, "
                    "residual %.2f/%.2f dBFS, tone %+.2f/%+.2f dB, "
                    "tone residual %.2f dBFS, post %.2f/%.2f dBFS "
                    "(%+.2f dB)\n",
                    methodName, speechEarlyGainDb, speechLateGainDb,
                    speechEarlyResidualDbfs, speechLateResidualDbfs,
                    toneEarlyGainDb, toneLateGainDb, toneEarlyResidualDbfs,
                    postSpeechDbfs, noiseControlDbfs,
                    postSpeechDbfs - noiseControlDbfs);
        worstSpeechLateGainDb = std::min(
            worstSpeechLateGainDb, speechLateGainDb);
        worstSpeechDriftDb = std::min(
            worstSpeechDriftDb, speechLateGainDb - speechEarlyGainDb);
        worstToneLateGainDb = std::min(worstToneLateGainDb, toneLateGainDb);
        worstToneDriftDb = std::min(
            worstToneDriftDb, toneLateGainDb - toneEarlyGainDb);
        if (npeMethod != 2) {
            loudestConfiguredEarlyResidualDbfs = std::max(
                loudestConfiguredEarlyResidualDbfs,
                speechEarlyResidualDbfs);
        }
        postSpeechDbfsByMethod[npeMethod] = postSpeechDbfs;
        postSpeechRiseDbByMethod[npeMethod] =
            postSpeechDbfs - noiseControlDbfs;
    }
    report("mixed_reseed: speech remains audible without late fade",
           worstSpeechLateGainDb > -3.0 && worstSpeechDriftDb > -2.0);
    report("mixed_reseed: tone remains audible without late fade",
           worstToneLateGainDb > -3.0 && worstToneDriftDb > -2.0);
    report("mixed_reseed: configured estimators retain pre-blocker quiet onset",
           loudestConfiguredEarlyResidualDbfs <= -39.25);
    // Compare against an independently seeded noise-only run so a permissive
    // absolute threshold cannot hide state-dependent release noise. Below
    // -70 dBFS the residual is inaudible, so numerical-floor differences
    // there are not amplified into a raw dB ratio.
    bool postSpeechTailBounded = true;
    for (const int npeMethod : {0, 1, 2}) {
        postSpeechTailBounded = postSpeechTailBounded
            && (postSpeechRiseDbByMethod[npeMethod] <= 3.0
                || postSpeechDbfsByMethod[npeMethod] <= -70.0);
    }
    report("mixed_reseed: post-speech residual matches control or stays below -70 dBFS",
           postSpeechTailBounded);
}

void test_common_mode_speech_and_tone_guards()
{
    // Fixed noise with a tone, structured speech, and a quick reply. None is
    // a broadband common-mode scale change, so the correction must not close
    // wanted bins while their noise floor is unchanged.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int toneStart = 3 * sampleRate;
    constexpr int toneEnd = 9 * sampleRate / 2;
    constexpr int speechStart = 5 * sampleRate;
    constexpr int speechEnd = 6 * sampleRate;
    constexpr int replyStart = speechEnd + sampleRate / 4;
    constexpr int replyEnd = 8 * sampleRate;
    constexpr int totalSamples = 9 * sampleRate;
    std::vector<float> clean(totalSamples, 0.0f);
    std::vector<float> input(totalSamples, 0.0f);
    std::uint32_t randomState = 0x67756172u;
    double tonePhase = 0.0;
    double speechPhase = 0.0;
    for (int i = 0; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0;
        if (i >= toneStart && i < toneEnd) {
            tonePhase += 2.0 * std::numbers::pi * 1150.0 / sampleRate;
            clean[i] = static_cast<float>(0.24 * std::sin(tonePhase));
        }
        const bool speech = (i >= speechStart && i < speechEnd)
            || (i >= replyStart && i < replyEnd);
        if (speech) {
            speechPhase += 2.0 * std::numbers::pi * 180.0 / sampleRate;
            clean[i] += static_cast<float>(0.30 * std::sin(speechPhase)
                + 0.14 * std::sin(2.0 * speechPhase)
                + 0.07 * std::sin(4.0 * speechPhase));
        }
        input[i] = clean[i] + static_cast<float>(0.030 * white);
    }

    const std::vector<float> output = processWithGeometry(
        input, fftSize, 4, 73, 0.00f, true, 2, 0.90f, 0, false, 0.35f);
    const double toneGainDb = projectedSignalGainDb(
        clean, output, toneStart + sampleRate / 2, toneEnd - sampleRate / 4,
        fftSize);
    const double speechGainDb = projectedSignalGainDb(
        clean, output, speechStart + sampleRate / 4, speechEnd - sampleRate / 5,
        fftSize);
    const double replyGainDb = projectedSignalGainDb(
        clean, output, replyStart + sampleRate / 10, replyStart + 4 * sampleRate / 10,
        fftSize);
    std::printf(" common-mode guards: tone %+.2f dB, speech %+.2f dB, "
                "quick reply %+.2f dB\n",
                toneGainDb, speechGainDb, replyGainDb);
    report("continuous_agc: tone is not classified as common-mode noise",
           toneGainDb > -12.0);
    report("continuous_agc: unchanged-noise speech preserves a quick reply",
           replyGainDb >= speechGainDb - 3.0);

    // A tone that begins after a large receiver-gain step must also survive.
    // This is the converse of the stationary-noise test: it prevents the
    // common-mode correction from passing by simply capping every outlier.
    constexpr int steppedRiseStart = 3 * sampleRate;
    constexpr int steppedToneStart = 4 * sampleRate;
    constexpr int steppedToneEnd = 8 * sampleRate;
    std::vector<float> steppedClean(totalSamples, 0.0f);
    std::vector<float> steppedInput(totalSamples, 0.0f);
    std::vector<float> steppedControl(totalSamples, 0.0f);
    std::uint32_t steppedNoiseState = 0x746f6e65u;
    double steppedTonePhase = 0.0;
    for (int i = 0; i < totalSamples; ++i) {
        steppedNoiseState = 1664525u * steppedNoiseState + 1013904223u;
        const double steppedNoise =
            2.0 * static_cast<double>(steppedNoiseState) / 4294967295.0 - 1.0;
        if (i >= steppedToneStart && i < steppedToneEnd) {
            steppedTonePhase += 2.0 * std::numbers::pi * 1150.0 / sampleRate;
            steppedClean[i] = static_cast<float>(
                0.12 * std::sin(steppedTonePhase));
        }
        const double steppedNoiseAmplitude =
            i < steppedRiseStart ? 0.003 : 0.030;
        steppedInput[i] = steppedClean[i]
            + static_cast<float>(steppedNoiseAmplitude * steppedNoise);
        steppedControl[i] = steppedClean[i]
            + static_cast<float>(0.030 * steppedNoise);
    }

    double worstSteppedToneDeltaDb = 0.0;
    for (const int npeMethod : {0, 1, 2}) {
        const std::vector<float> steppedOutput = processWithGeometry(
            steppedInput, fftSize, 4, 73, 0.00f, true, 2, 0.90f,
            npeMethod, false, 0.35f);
        const std::vector<float> steppedControlOutput = processWithGeometry(
            steppedControl, fftSize, 4, 73, 0.00f, true, 2, 0.90f,
            npeMethod, false, 0.35f);
        const double steppedToneGainDb = projectedSignalGainDb(
            steppedClean, steppedOutput,
            steppedToneStart + sampleRate / 5,
            steppedToneEnd - sampleRate / 2, fftSize);
        const double steppedControlGainDb = projectedSignalGainDb(
            steppedClean, steppedControlOutput,
            steppedToneStart + sampleRate / 5,
            steppedToneEnd - sampleRate / 2, fftSize);
        const double steppedToneDeltaDb =
            steppedToneGainDb - steppedControlGainDb;
        const char* methodName = npeMethod == 0 ? "OSMS"
            : npeMethod == 1 ? "MMSE" : "NSTAT";
        std::printf(" stepped tone %s: gain %+.2f/%+.2f dB, delta %+.2f dB\n",
                    methodName, steppedToneGainDb, steppedControlGainDb,
                    steppedToneDeltaDb);
        worstSteppedToneDeltaDb = std::min(
            worstSteppedToneDeltaDb, steppedToneDeltaDb);
    }
    report("continuous_agc: tone after a large scale rise matches control",
           worstSteppedToneDeltaDb > -3.0);
}

} // namespace

int main()
{
    std::printf("\n-- NR2 subtle common-mode AGC invariance --\n");
    test_subtle_common_mode_agc_invariance();
    std::printf("\n-- NR2 stochastic low-depth AGC breathing --\n");
    test_stochastic_low_depth_agc_breathing();
    std::printf("\n-- NR2 mature-silence reference reseed --\n");
    test_silence_to_wanted_signal_reseed();
    std::printf("\n-- NR2 mature-silence mixed-signal balance --\n");
    test_silence_to_mixed_signal_balance();
    std::printf("\n-- NR2 common-mode speech/tone guards --\n");
    test_common_mode_speech_and_tone_guards();

    std::printf("\n%s: %d check(s) failed\n", g_failed == 0 ? "PASS" : "FAIL", g_failed);
    return g_failed == 0 ? 0 : 1;
}
