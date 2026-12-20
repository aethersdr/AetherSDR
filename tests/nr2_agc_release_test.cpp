// NR2 after a wanted signal ends: the receiver-AGC release, strong-speech
// decision-directed memory, replies that follow a release, live estimator
// switching, and speech after a common-mode noise rise.

#include "spectral_nr_fixtures.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <utility>
#include <vector>

namespace {

using namespace spectral_nr_fixtures;

void test_post_speech_noise_reacquisition()
{
    // Radio AGC commonly exposes a louder broadband noise floor as speech
    // ends. OSMS should recognize that speech-to-noise transition at its next
    // guarded sub-window; otherwise the noise audibly blooms, then fades only
    // when the full minimum-statistics window rotates out the stale floor.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int speechStart = 3 * sampleRate;
    constexpr int speechEnd = 5 * sampleRate;
    constexpr int totalSamples = 8 * sampleRate;
    std::vector<float> input(totalSamples);

    std::uint32_t randomState = 0x62726561u;
    for (int i = 0; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * (static_cast<double>(randomState) / 4294967295.0) - 1.0;
        // A 6 dB AGC noise-floor rise (2x amplitude, 4x power) is large enough
        // to expose a stale estimate. A sustained broadband rise should be
        // adopted at a sub-window boundary rather than after the full window.
        const double noiseAmplitude = i < speechEnd ? 0.035 : 0.070;
        double sample = noiseAmplitude * white;
        if (i >= speechStart && i < speechEnd) {
            const double t = static_cast<double>(i - speechStart) / sampleRate;
            const double envelope = 0.55 + 0.45 * std::sin(
                2.0 * std::numbers::pi * 2.4 * t)
                                      * std::sin(
                2.0 * std::numbers::pi * 2.4 * t);
            sample += envelope * (
                0.26 * std::sin(2.0 * std::numbers::pi * 180.0 * t)
              + 0.12 * std::sin(2.0 * std::numbers::pi * 720.0 * t)
              + 0.06 * std::sin(2.0 * std::numbers::pi * 1440.0 * t));
        }
        input[i] = static_cast<float>(sample);
    }

    const std::vector<float> output = processWithGeometry(
        input, fftSize, 4, 73, 0.00f, true, 2, 0.90f, 0, false, 0.35f);
    const std::vector<float> defaultFloorOutput = processWithGeometry(
        input, fftSize, 4, 73, 0.10f, true, 2, 0.90f, 0, false, 0.35f);
    const double immediateGainDb = rmsGainDb(
        input, output,
        speechEnd + sampleRate / 10,
        speechEnd + 3 * sampleRate / 10,
        fftSize);
    const double earlyGainDb = rmsGainDb(
        input, output,
        speechEnd + 3 * sampleRate / 10,
        speechEnd + sampleRate / 2,
        fftSize);
    const double reacquiredGainDb = rmsGainDb(
        input, output,
        speechEnd + 3 * sampleRate / 4,
        speechEnd + sampleRate,
        fftSize);
    const double settledGainDb = rmsGainDb(
        input, output,
        speechEnd + 2 * sampleRate,
        speechEnd + 5 * sampleRate / 2,
        fftSize);
    const double remainingBloomDb = reacquiredGainDb - settledGainDb;
    const double defaultFloorImmediateGainDb = rmsGainDb(
        input, defaultFloorOutput,
        speechEnd + sampleRate / 10,
        speechEnd + 3 * sampleRate / 10,
        fftSize);
    const double defaultFloorSettledGainDb = rmsGainDb(
        input, defaultFloorOutput,
        speechEnd + 2 * sampleRate,
        speechEnd + 5 * sampleRate / 2,
        fftSize);

    std::printf(" post-speech: 0.10-0.30 s %+.2f dB, 0.30-0.50 s %+.2f dB, "
                "at 0.75 s %+.2f dB, settled %+.2f dB, remaining bloom %.2f dB\n",
                immediateGainDb, earlyGainDb, reacquiredGainDb,
                settledGainDb, remainingBloomDb);
    std::printf(" default floor: early %+.2f dB, settled %+.2f dB\n",
                defaultFloorImmediateGainDb, defaultFloorSettledGainDb);
    report("post_speech_reacquisition: no brief release spike",
           immediateGainDb - settledGainDb < 3.0
               && earlyGainDb - settledGainDb < 3.0);
    report("post_speech_reacquisition: broadband floor is reacquired within one second",
           remainingBloomDb < 3.0);
    report("post_speech_reacquisition: default floor has no brief release spike",
           defaultFloorImmediateGainDb - defaultFloorSettledGainDb < 3.0);
}

void test_strong_speech_release_memory()
{
    // Keep the receiver noise floor constant so this isolates decision-directed
    // gain memory from the separate AGC/noise-floor-rise case above. A strong
    // voice must not leave speech-open bins passing extra static for seconds.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int speechStart = 4 * sampleRate;
    constexpr int speechEnd = 6 * sampleRate;
    constexpr int totalSamples = 10 * sampleRate;
    std::vector<float> input(totalSamples);
    std::uint32_t randomState = 0x766f6963u;
    for (int i = 0; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0;
        double sample = 0.035 * white;
        if (i >= speechStart && i < speechEnd) {
            const double t = static_cast<double>(i - speechStart) / sampleRate;
            sample += 0.60 * std::sin(2.0 * std::numbers::pi * 180.0 * t)
                    + 0.28 * std::sin(2.0 * std::numbers::pi * 540.0 * t)
                    + 0.16 * std::sin(2.0 * std::numbers::pi * 1080.0 * t)
                    + 0.10 * std::sin(2.0 * std::numbers::pi * 2160.0 * t);
        }
        input[i] = static_cast<float>(sample);
    }

    const std::vector<float> output = processWithGeometry(
        input, fftSize, 4, 73, 0.10f, true, 2, 0.90f, 0, false, 0.35f);
    const double baselineGainDb = rmsGainDb(
        input, output, 3 * sampleRate, speechStart - sampleRate / 4,
        fftSize);
    const double immediateGainDb = rmsGainDb(
        input, output,
        speechEnd + sampleRate / 10,
        speechEnd + 3 * sampleRate / 10,
        fftSize);
    const double halfSecondGainDb = rmsGainDb(
        input, output,
        speechEnd + sampleRate / 2,
        speechEnd + 4 * sampleRate / 5,
        fftSize);
    const double settledGainDb = rmsGainDb(
        input, output,
        speechEnd + 2 * sampleRate,
        speechEnd + 5 * sampleRate / 2,
        fftSize);

    std::printf(" strong release: baseline %+.2f dB, 0.10-0.30 s %+.2f dB, "
                "0.50-0.80 s %+.2f dB, settled %+.2f dB\n",
                baselineGainDb, immediateGainDb, halfSecondGainDb,
                settledGainDb);
    report("post_speech_memory: strong voice does not leave a multi-second static tail",
           immediateGainDb - settledGainDb < 3.0
               && halfSecondGainDb - settledGainDb < 2.0);
    report("post_speech_memory: suppression returns close to the pre-speech baseline",
           immediateGainDb - baselineGainDb < 3.0);
}

void test_radio_agc_release_static_level()
{
    // A strong received voice can temporarily lower the radio's AGC gain. As
    // the AGC releases, the raw broadband floor rises and then decays over a
    // couple of seconds. NR2 should hold the audible residual near its prior
    // level instead of applying a fixed gain floor to that transient rise.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int speechStart = 3 * sampleRate;
    constexpr int speechEnd = 5 * sampleRate;
    constexpr int totalSamples = 9 * sampleRate;
    std::vector<float> input(totalSamples);
    std::uint32_t randomState = 0x61676372u;
    for (int i = 0; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0;
        double noiseAmplitude = 0.035;
        if (i >= speechEnd) {
            const double releaseSeconds =
                static_cast<double>(i - speechEnd) / sampleRate;
            noiseAmplitude *= 1.0 + std::exp(-releaseSeconds / 0.70);
        }
        double sample = noiseAmplitude * white;
        if (i >= speechStart && i < speechEnd) {
            const double t = static_cast<double>(i - speechStart) / sampleRate;
            sample += 0.55 * std::sin(2.0 * std::numbers::pi * 190.0 * t)
                    + 0.25 * std::sin(2.0 * std::numbers::pi * 760.0 * t)
                    + 0.12 * std::sin(2.0 * std::numbers::pi * 1520.0 * t);
        }
        input[i] = static_cast<float>(sample);
    }

    const std::vector<float> output = processWithGeometry(
        input, fftSize, 4, 73, 0.10f, true, 2, 0.90f, 0, false, 0.35f);
    const double baselineDbfs = outputRmsDbfs(
        output, 2 * sampleRate, speechStart - sampleRate / 4, fftSize);
    const double immediateDbfs = outputRmsDbfs(
        output,
        speechEnd + sampleRate / 10,
        speechEnd + 3 * sampleRate / 10,
        fftSize);
    const double oneSecondDbfs = outputRmsDbfs(
        output,
        speechEnd + 7 * sampleRate / 10,
        speechEnd + sampleRate,
        fftSize);
    const double settledDbfs = outputRmsDbfs(
        output,
        speechEnd + 5 * sampleRate / 2,
        speechEnd + 3 * sampleRate,
        fftSize);

    std::printf(" AGC release residual: baseline %.2f dBFS, 0.10-0.30 s %.2f dBFS, "
                "0.70-1.00 s %.2f dBFS, settled %.2f dBFS\n",
                baselineDbfs, immediateDbfs, oneSecondDbfs, settledDbfs);
    report("post_speech_agc: residual static does not surge after strong speech",
           immediateDbfs - baselineDbfs < 2.0
               && oneSecondDbfs - baselineDbfs < 2.0);
    report("post_speech_agc: settled residual returns to baseline",
           std::abs(settledDbfs - baselineDbfs) < 1.0);
}

void test_wideband_strong_station_release()
{
    // A strong communications signal can occupy most of the passband once
    // receiver filtering and AGC are included. Model that with a dense voiced
    // harmonic spectrum, followed by a large broadband AGC-release burst that
    // decays over roughly two seconds. The static must not stay loud for
    // seconds after the speech ends.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int speechStart = 3 * sampleRate;
    constexpr int speechEnd = 5 * sampleRate;
    constexpr int totalSamples = 10 * sampleRate;
    std::vector<float> input(totalSamples);
    std::uint32_t randomState = 0x77696465u;
    for (int i = 0; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0;
        double noiseAmplitude = 0.025;
        if (i >= speechEnd) {
            const double releaseSeconds =
                static_cast<double>(i - speechEnd) / sampleRate;
            noiseAmplitude *= 1.0 + 3.0 * std::exp(-releaseSeconds / 1.25);
        }
        double sample = noiseAmplitude * white;
        if (i >= speechStart && i < speechEnd) {
            const double t = static_cast<double>(i - speechStart) / sampleRate;
            const double f0 = 105.0 + 15.0 * std::sin(
                2.0 * std::numbers::pi * 0.7 * t);
            const double envelope = 0.65 + 0.35 * std::sin(
                2.0 * std::numbers::pi * 2.9 * t)
                                      * std::sin(
                2.0 * std::numbers::pi * 2.9 * t);
            for (int harmonic = 2; harmonic * f0 < 4200.0; ++harmonic) {
                sample += envelope * 0.16 / std::sqrt(harmonic)
                        * std::sin(2.0 * std::numbers::pi
                                   * harmonic * f0 * t);
            }
        }
        input[i] = static_cast<float>(sample);
    }

    const std::vector<float> output = processWithGeometry(
        input, fftSize, 4, 73, 0.10f, true, 2, 0.90f, 0, false, 0.35f);
    const double speechFlatness = meanSpectralFlatness(
        input, speechStart + sampleRate, speechEnd);
    const double releaseFlatness = meanSpectralFlatness(
        input, speechEnd, speechEnd + sampleRate);
    const double baselineDbfs = outputRmsDbfs(
        output, 2 * sampleRate, speechStart - sampleRate / 4, fftSize);
    const double immediateDbfs = outputRmsDbfs(
        output,
        speechEnd + sampleRate / 10,
        speechEnd + 35 * sampleRate / 100,
        fftSize);
    const double oneSecondDbfs = outputRmsDbfs(
        output,
        speechEnd + sampleRate,
        speechEnd + 3 * sampleRate / 2,
        fftSize);
    const double settledDbfs = outputRmsDbfs(
        output,
        speechEnd + 7 * sampleRate / 2,
        speechEnd + 4 * sampleRate,
        fftSize);

    std::printf(" wideband input flatness: speech %.4f, release %.4f\n",
                speechFlatness, releaseFlatness);
    std::printf(" wideband release residual: baseline %.2f dBFS, "
                "0.10-0.35 s %.2f dBFS, 1.0-1.5 s %.2f dBFS, "
                "settled %.2f dBFS\n",
                baselineDbfs, immediateDbfs, oneSecondDbfs, settledDbfs);
    report("wideband_release: no multi-second static surge after a strong station",
           immediateDbfs - baselineDbfs < 2.0
               && oneSecondDbfs - baselineDbfs < 2.0);
    report("wideband_release: settled residual returns near baseline",
           std::abs(settledDbfs - baselineDbfs) < 1.5);
}

void test_npe_switch_transients()
{
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int blockSize = 128;
    double worstDifference = 0.0;
    int worstMethod = -1;
    int worstSwitchSecond = -1;
    double worstAmplitude = 0.0;

    const auto measureSwitch = [&](int method, int switchSecond,
                                   double amplitude) {
        const int switchSample = switchSecond * sampleRate;
        const int totalSamples = (switchSecond + 3) * sampleRate;
        std::vector<float> input(totalSamples);
        std::uint32_t randomState = 0x73776974u
                                  + static_cast<std::uint32_t>(switchSecond * 31)
                                  + static_cast<std::uint32_t>(amplitude * 1000.0);
        for (float& sample : input) {
            randomState = 1664525u * randomState + 1013904223u;
            sample = static_cast<float>(amplitude * (
                2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0));
        }

        SpectralNR switched(fftSize, sampleRate, 4);
        switched.setGainMethod(2);
        switched.setGainFloor(0.0f);
        switched.setGainSmooth(0.90f);
        SpectralNR reference(fftSize, sampleRate, 4);
        reference.setGainMethod(2);
        reference.setGainFloor(0.0f);
        reference.setGainSmooth(0.90f);
        reference.setNpeMethod(method);
        std::vector<float> switchedOutput(input.size());
        std::vector<float> referenceOutput(input.size());
        for (int offset = 0; offset < totalSamples; offset += blockSize) {
            if (offset == switchSample) {
                switched.setNpeMethod(method);
            }
            const int count = std::min(blockSize, totalSamples - offset);
            switched.process(input.data() + offset,
                             switchedOutput.data() + offset, count);
            reference.process(input.data() + offset,
                              referenceOutput.data() + offset, count);
        }
        const double switchedImmediate = rmsGainDb(
            input, switchedOutput,
            switchSample + sampleRate / 10,
            switchSample + 3 * sampleRate / 10,
            fftSize);
        const double referenceImmediate = rmsGainDb(
            input, referenceOutput,
            switchSample + sampleRate / 10,
            switchSample + 3 * sampleRate / 10,
            fftSize);
        return std::pair{switchedImmediate, referenceImmediate};
    };

    for (const int method : {1, 2}) {
        for (const int switchSecond : {2, 3, 4}) {
            for (const double amplitude : {0.02, 0.08}) {
                const auto [switchedImmediate, referenceImmediate] = measureSwitch(
                    method, switchSecond, amplitude);
                const double difference = std::abs(
                    switchedImmediate - referenceImmediate);
                std::printf(" %s switch at %d s, amplitude %.2f: "
                            "switched %+.2f dB, always-selected %+.2f dB, "
                            "delta %.2f dB\n",
                            method == 1 ? "MMSE" : "NSTAT", switchSecond,
                            amplitude, switchedImmediate, referenceImmediate,
                            difference);
                if (difference > worstDifference) {
                    worstDifference = difference;
                    worstMethod = method;
                    worstSwitchSecond = switchSecond;
                    worstAmplitude = amplitude;
                }
            }
        }
    }
    std::printf(" worst live switch: %s at %d s, amplitude %.2f, delta %.2f dB\n",
                worstMethod == 1 ? "MMSE" : "NSTAT", worstSwitchSecond,
                worstAmplitude, worstDifference);
    report("npe_switch: live methods stay warm across timing and level",
           worstDifference < 4.0);
}

void test_quick_reply_after_speech_release()
{
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int firstSpeechStart = 3 * sampleRate;
    constexpr int firstSpeechEnd = 5 * sampleRate;
    constexpr int secondSpeechStart = firstSpeechEnd + 3 * sampleRate / 10;
    constexpr int secondSpeechEnd = 7 * sampleRate;
    constexpr int totalSamples = 8 * sampleRate;
    std::vector<float> clean(totalSamples, 0.0f);
    std::vector<float> input(totalSamples, 0.0f);
    std::uint32_t randomState = 0x71756963u;
    double phase = 0.0;
    for (int i = 0; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0;
        const bool firstSpeech = i >= firstSpeechStart && i < firstSpeechEnd;
        const bool secondSpeech = i >= secondSpeechStart && i < secondSpeechEnd;
        const double noiseAmplitude =
            i >= firstSpeechEnd && i < secondSpeechStart ? 0.070 : 0.035;
        if (firstSpeech || secondSpeech) {
            phase += 2.0 * std::numbers::pi * 175.0 / sampleRate;
            clean[i] = static_cast<float>(
                0.25 * std::sin(phase)
              + 0.12 * std::sin(2.0 * phase)
              + 0.06 * std::sin(4.0 * phase));
        }
        input[i] = clean[i] + static_cast<float>(noiseAmplitude * white);
    }

    const std::vector<float> output = processWithGeometry(
        input, fftSize, 4, 73, 0.00f, true, 2, 0.90f, 0, false, 0.35f);
    const double firstGainDb = projectedSignalGainDb(
        clean, output,
        firstSpeechStart + sampleRate,
        firstSpeechEnd - sampleRate / 5,
        fftSize);
    const double replyGainDb = projectedSignalGainDb(
        clean, output,
        secondSpeechStart + sampleRate / 10,
        secondSpeechStart + 4 * sampleRate / 10,
        fftSize);
    std::printf(" quick reply: first speech %+.2f dB, reply onset %+.2f dB\n",
                firstGainDb, replyGainDb);
    report("post_speech_release: a quick reply clears the release guard",
           replyGainDb >= firstGainDb - 3.0);
}

void test_weak_reply_after_speech_release()
{
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int firstSpeechStart = 3 * sampleRate;
    constexpr int firstSpeechEnd = 5 * sampleRate;
    constexpr int secondSpeechStart = firstSpeechEnd + 3 * sampleRate / 10;
    constexpr int secondSpeechEnd = 6 * sampleRate;
    constexpr int totalSamples = 7 * sampleRate;
    std::vector<float> clean(totalSamples, 0.0f);
    std::vector<float> input(totalSamples, 0.0f);
    std::vector<float> steadyNoiseInput(totalSamples, 0.0f);
    std::uint32_t randomState = 0x7765616bu;
    double phase = 0.0;
    for (int i = 0; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * static_cast<double>(randomState) / 4294967295.0 - 1.0;
        const bool firstSpeech = i >= firstSpeechStart && i < firstSpeechEnd;
        const bool secondSpeech = i >= secondSpeechStart && i < secondSpeechEnd;
        const double noiseAmplitude = i >= firstSpeechEnd ? 0.070 : 0.035;
        if (firstSpeech || secondSpeech) {
            phase += 2.0 * std::numbers::pi * 175.0 / sampleRate;
            const double speechScale = secondSpeech ? 0.18 : 1.0;
            clean[i] = static_cast<float>(speechScale * (
                0.25 * std::sin(phase)
              + 0.12 * std::sin(2.0 * phase)
              + 0.06 * std::sin(4.0 * phase)));
        }
        input[i] = clean[i] + static_cast<float>(noiseAmplitude * white);
        steadyNoiseInput[i] = static_cast<float>(0.070 * white)
                            + (secondSpeech ? clean[i] : 0.0f);
    }

    const std::vector<float> output = processWithGeometry(
        input, fftSize, 4, 73, 0.00f, true, 2, 0.90f, 0, false, 0.35f);
    const std::vector<float> steadyNoiseOutput = processWithGeometry(
        steadyNoiseInput, fftSize, 4, 73, 0.00f, true, 2, 0.90f,
        0, false, 0.35f);
    const double firstGainDb = projectedSignalGainDb(
        clean, output,
        firstSpeechStart + sampleRate,
        firstSpeechEnd - sampleRate / 5,
        fftSize);
    const double replyGainDb = projectedSignalGainDb(
        clean, output,
        secondSpeechStart + sampleRate / 10,
        secondSpeechStart + 4 * sampleRate / 10,
        fftSize);
    const double steadyNoiseGainDb = projectedSignalGainDb(
        clean, steadyNoiseOutput,
        secondSpeechStart + sampleRate / 10,
        secondSpeechStart + 4 * sampleRate / 10,
        fftSize);
    std::printf(" weak reply: strong speech %+.2f dB, reply %+.2f dB, "
                "steady-noise control %+.2f dB\n",
                firstGainDb, replyGainDb, steadyNoiseGainDb);
    report("post_speech_release: release does not add weak-speech attenuation",
           replyGainDb >= steadyNoiseGainDb - 3.0);
}

void test_silence_recovery_weak_reply_with_carrier()
{
    // A carrier can legitimately keep one bin ambiguous after the recovered
    // noise floor is stable. The validity map must still be reversible in
    // other bins so a later non-tonal reply is not held under the residual
    // cap merely because the global recovery context remains active.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int signalStart = 3 * sampleRate;
    constexpr int initialSpeechEnd = 5 * sampleRate;
    constexpr int replyStart = 7 * sampleRate;
    constexpr int replyEnd = 10 * sampleRate;
    constexpr int totalSamples = 12 * sampleRate;
    std::vector<float> reply(totalSamples, 0.0f);
    std::vector<float> recoveredInput(totalSamples, 0.0f);
    std::vector<float> releasedCarrierControl(totalSamples, 0.0f);
    std::uint32_t noiseState = 0x63617272u;
    std::uint32_t replyState = 0x7265706cu;
    const double noiseAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 2800.0 / sampleRate);
    const double replyAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 2400.0 / sampleRate);
    double filteredNoise = 0.0;
    double filteredReply = 0.0;
    double carrierPhase = 0.0;
    double speechPhase = 0.0;
    for (int i = 0; i < totalSamples; ++i) {
        noiseState = 1664525u * noiseState + 1013904223u;
        replyState = 1664525u * replyState + 1013904223u;
        const double whiteNoise =
            2.0 * static_cast<double>(noiseState) / 4294967295.0 - 1.0;
        const double whiteReply =
            2.0 * static_cast<double>(replyState) / 4294967295.0 - 1.0;
        filteredNoise += noiseAlpha * (whiteNoise - filteredNoise);
        filteredReply += replyAlpha * (whiteReply - filteredReply);
        carrierPhase += 2.0 * std::numbers::pi * 1150.0 / sampleRate;
        speechPhase += 2.0 * std::numbers::pi * 180.0 / sampleRate;
        const double carrier = 0.08 * std::sin(carrierPhase);
        const double noise = 0.030 * filteredNoise;
        double initialSpeech = 0.0;
        if (i >= signalStart && i < initialSpeechEnd) {
            initialSpeech = 0.20 * std::sin(speechPhase)
                + 0.10 * std::sin(2.0 * speechPhase)
                + 0.05 * std::sin(4.0 * speechPhase);
        }
        if (i >= replyStart && i < replyEnd) {
            const double t = static_cast<double>(i - replyStart) / sampleRate;
            const double syllabicEnvelope = 0.45 + 0.55
                * std::sin(2.0 * std::numbers::pi * 2.7 * t)
                * std::sin(2.0 * std::numbers::pi * 2.7 * t);
            const double f0 = 135.0 + 12.0 * std::sin(
                2.0 * std::numbers::pi * 0.43 * t);
            double replySample = 0.025 * filteredReply;
            for (int harmonic = 1; harmonic * f0 < 2800.0; ++harmonic) {
                replySample += 0.055 / std::sqrt(harmonic)
                    * std::sin(2.0 * std::numbers::pi * harmonic * f0 * t);
            }
            reply[i] = static_cast<float>(
                syllabicEnvelope * replySample);
        }
        const float active = static_cast<float>(
            noise + carrier + initialSpeech + reply[i]);
        if (i >= signalStart) {
            recoveredInput[i] = active;
            releasedCarrierControl[i] = static_cast<float>(
                noise + (i < initialSpeechEnd ? carrier : 0.0)
                + initialSpeech + reply[i]);
        }
    }

    double worstReplyDeltaDb = 0.0;
    for (const int npeMethod : {0, 1, 2}) {
        const std::vector<float> recoveredOutput = processWithGeometry(
            recoveredInput, fftSize, 4, 73, 0.00f, true, 2, 0.85f,
            npeMethod, false, 0.20f);
        const std::vector<float> controlOutput = processWithGeometry(
            releasedCarrierControl, fftSize, 4, 73, 0.00f, true, 2, 0.85f,
            npeMethod, false, 0.20f);
        const double recoveredGainDb = projectedSignalGainDb(
            reply, recoveredOutput, replyStart + sampleRate / 2,
            replyEnd - sampleRate / 2, fftSize);
        const double controlGainDb = projectedSignalGainDb(
            reply, controlOutput, replyStart + sampleRate / 2,
            replyEnd - sampleRate / 2, fftSize);
        const double replyDeltaDb = recoveredGainDb - controlGainDb;
        const char* methodName = npeMethod == 0 ? "OSMS"
            : npeMethod == 1 ? "MMSE" : "NSTAT";
        std::printf(" carrier reply %s: gain %+.2f/%+.2f dB, delta %+.2f dB\n",
                    methodName, recoveredGainDb, controlGainDb, replyDeltaDb);
        worstReplyDeltaDb = std::min(worstReplyDeltaDb, replyDeltaDb);
    }
    report("mixed_reseed: carrier does not lock out a later non-tonal reply",
           worstReplyDeltaDb > -3.0);
}

void test_sustained_speech_after_common_mode_rise()
{
    // An AGC gain change followed by several seconds of dense speech must not
    // be mistaken for scaled noise and fade toward silence, which a short
    // speech burst cannot reveal. Voiced and aperiodic speech energy run long
    // enough to catch that state drift.
    constexpr int sampleRate = 24000;
    constexpr int fftSize = 1024;
    constexpr int riseStart = 3 * sampleRate;
    constexpr int speechStart = 4 * sampleRate;
    constexpr int speechEnd = 12 * sampleRate;
    constexpr int totalSamples = 14 * sampleRate;
    std::vector<float> clean(totalSamples, 0.0f);
    std::vector<float> input(totalSamples, 0.0f);
    std::vector<float> raisedControl(totalSamples, 0.0f);
    std::vector<float> bandNoiseSignal(totalSamples, 0.0f);
    std::uint32_t noiseState = 0x61676373u;
    std::uint32_t speechState = 0x73706565u;
    const double lowPassAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 3000.0 / sampleRate);
    const double highPassAlpha = 1.0 - std::exp(
        -2.0 * std::numbers::pi * 200.0 / sampleRate);
    double lowPass1 = 0.0;
    double lowPass2 = 0.0;
    double lowPass3 = 0.0;
    double lowPass4 = 0.0;
    double lowFrequency = 0.0;
    for (int i = 0; i < totalSamples; ++i) {
        noiseState = 1664525u * noiseState + 1013904223u;
        speechState = 1664525u * speechState + 1013904223u;
        const double whiteNoise =
            2.0 * static_cast<double>(noiseState) / 4294967295.0 - 1.0;
        lowPass1 += lowPassAlpha * (whiteNoise - lowPass1);
        lowPass2 += lowPassAlpha * (lowPass1 - lowPass2);
        lowPass3 += lowPassAlpha * (lowPass2 - lowPass3);
        lowPass4 += lowPassAlpha * (lowPass3 - lowPass4);
        lowFrequency += highPassAlpha * (lowPass4 - lowFrequency);
        const double bandNoise = 2.5 * (lowPass4 - lowFrequency);
        bandNoiseSignal[i] = static_cast<float>(bandNoise);
        const double aperiodic =
            2.0 * static_cast<double>(speechState) / 4294967295.0 - 1.0;
        const double noiseAmplitude = i < riseStart ? 0.003 : 0.030;
        if (i >= speechStart && i < speechEnd) {
            const double t = static_cast<double>(i - speechStart) / sampleRate;
            const double f0 = 115.0 + 18.0 * std::sin(
                2.0 * std::numbers::pi * 0.37 * t);
            const double envelope = 0.72 + 0.28 * std::sin(
                2.0 * std::numbers::pi * 2.3 * t)
                * std::sin(2.0 * std::numbers::pi * 2.3 * t);
            double speech = 0.055 * aperiodic;
            for (int harmonic = 2; harmonic * f0 < 3000.0; ++harmonic) {
                speech += 0.12 / std::sqrt(harmonic)
                    * std::sin(2.0 * std::numbers::pi * harmonic * f0 * t);
            }
            clean[i] = static_cast<float>(envelope * speech);
        }
        input[i] = clean[i]
            + static_cast<float>(noiseAmplitude * bandNoise);
        raisedControl[i] = clean[i]
            + static_cast<float>(0.030 * bandNoise);
    }

    constexpr double kWeakSpeechScale = 0.20;
    std::vector<float> weakClean(totalSamples, 0.0f);
    std::vector<float> weakInput(totalSamples, 0.0f);
    std::vector<float> weakControl(totalSamples, 0.0f);
    for (int i = 0; i < totalSamples; ++i) {
        weakClean[i] = static_cast<float>(kWeakSpeechScale * clean[i]);
        const double noiseAmplitude = i < riseStart ? 0.003 : 0.030;
        weakInput[i] = weakClean[i]
            + static_cast<float>(noiseAmplitude * bandNoiseSignal[i]);
        weakControl[i] = weakClean[i]
            + static_cast<float>(0.030 * bandNoiseSignal[i]);
    }

    double worstRelativeFadeDb = 0.0;
    double worstSpeechDeltaDb = 0.0;
    double worstLateGainDb = 0.0;
    double worstResidualRiseDb = 0.0;
    double worstWeakRelativeFadeDb = 0.0;
    double worstWeakSpeechDeltaDb = 0.0;
    for (const int npeMethod : {0, 1, 2}) {
        const std::vector<float> output = processWithGeometry(
            input, fftSize, 4, 73, 0.00f, true, 2, 0.90f,
            npeMethod, false, 0.35f);
        const std::vector<float> controlOutput = processWithGeometry(
            raisedControl, fftSize, 4, 73, 0.00f, true, 2, 0.90f,
            npeMethod, false, 0.35f);
        const std::vector<float> weakOutput = processWithGeometry(
            weakInput, fftSize, 4, 73, 0.00f, true, 2, 0.90f,
            npeMethod, false, 0.35f);
        const std::vector<float> weakControlOutput = processWithGeometry(
            weakControl, fftSize, 4, 73, 0.00f, true, 2, 0.90f,
            npeMethod, false, 0.35f);
        const double earlyGainDb = projectedSignalGainDb(
            clean, output, speechStart + sampleRate / 2,
            speechStart + 3 * sampleRate / 2, fftSize);
        const double lateGainDb = projectedSignalGainDb(
            clean, output, speechEnd - 3 * sampleRate / 2,
            speechEnd - sampleRate / 2, fftSize);
        const double controlEarlyGainDb = projectedSignalGainDb(
            clean, controlOutput, speechStart + sampleRate / 2,
            speechStart + 3 * sampleRate / 2, fftSize);
        const double controlLateGainDb = projectedSignalGainDb(
            clean, controlOutput, speechEnd - 3 * sampleRate / 2,
            speechEnd - sampleRate / 2, fftSize);
        const double relativeFadeDb = (lateGainDb - earlyGainDb)
            - (controlLateGainDb - controlEarlyGainDb);
        const double speechDeltaDb = std::min(
            earlyGainDb - controlEarlyGainDb,
            lateGainDb - controlLateGainDb);
        const double baselineResidualDb = outputRmsDbfs(
            output, 2 * sampleRate, riseStart - sampleRate / 4, fftSize);
        const double postSpeechResidualDb = outputRmsDbfs(
            output, speechEnd + sampleRate / 2,
            speechEnd + 3 * sampleRate / 2, fftSize);
        const double residualRiseDb = postSpeechResidualDb - baselineResidualDb;
        const double weakEarlyGainDb = projectedSignalGainDb(
            weakClean, weakOutput, speechStart + sampleRate / 2,
            speechStart + 3 * sampleRate / 2, fftSize);
        const double weakLateGainDb = projectedSignalGainDb(
            weakClean, weakOutput, speechEnd - 3 * sampleRate / 2,
            speechEnd - sampleRate / 2, fftSize);
        const double weakControlEarlyGainDb = projectedSignalGainDb(
            weakClean, weakControlOutput, speechStart + sampleRate / 2,
            speechStart + 3 * sampleRate / 2, fftSize);
        const double weakControlLateGainDb = projectedSignalGainDb(
            weakClean, weakControlOutput, speechEnd - 3 * sampleRate / 2,
            speechEnd - sampleRate / 2, fftSize);
        const double weakRelativeFadeDb =
            (weakLateGainDb - weakEarlyGainDb)
            - (weakControlLateGainDb - weakControlEarlyGainDb);
        const double weakSpeechDeltaDb = std::min(
            weakEarlyGainDb - weakControlEarlyGainDb,
            weakLateGainDb - weakControlLateGainDb);
        const char* methodName = npeMethod == 0 ? "OSMS"
            : npeMethod == 1 ? "MMSE" : "NSTAT";
        std::printf(" sustained speech %s: early %+.2f/%+.2f dB, "
                    "late %+.2f/%+.2f dB, relative drift %+.2f dB, "
                    "residual rise %+.2f dB\n",
                    methodName, earlyGainDb, controlEarlyGainDb,
                    lateGainDb, controlLateGainDb, relativeFadeDb,
                    residualRiseDb);
        std::printf(" weak sustained %s: early %+.2f/%+.2f dB, "
                    "late %+.2f/%+.2f dB, relative drift %+.2f dB\n",
                    methodName, weakEarlyGainDb, weakControlEarlyGainDb,
                    weakLateGainDb, weakControlLateGainDb,
                    weakRelativeFadeDb);
        worstRelativeFadeDb = std::min(worstRelativeFadeDb, relativeFadeDb);
        worstSpeechDeltaDb = std::min(worstSpeechDeltaDb, speechDeltaDb);
        worstLateGainDb = std::min(worstLateGainDb, lateGainDb);
        worstResidualRiseDb = std::max(worstResidualRiseDb, residualRiseDb);
        worstWeakRelativeFadeDb = std::min(
            worstWeakRelativeFadeDb, weakRelativeFadeDb);
        worstWeakSpeechDeltaDb = std::min(
            worstWeakSpeechDeltaDb, weakSpeechDeltaDb);
    }
    report("continuous_agc: sustained speech does not fade after a scale rise",
           worstRelativeFadeDb > -3.0 && worstSpeechDeltaDb > -3.0);
    report("continuous_agc: sustained speech remains intelligible after a scale rise",
           worstLateGainDb > -12.0);
    report("continuous_agc: post-speech residual stays near the pre-rise target",
           worstResidualRiseDb < 2.0);
    report("continuous_agc: weak sustained speech tracks the raised-noise control",
           worstWeakRelativeFadeDb > -3.0
               && worstWeakSpeechDeltaDb > -3.0);
}

} // namespace

int main()
{
    std::printf("\n-- NR2 post-speech noise-floor reacquisition --\n");
    test_post_speech_noise_reacquisition();
    std::printf("\n-- NR2 strong-speech decision-directed release --\n");
    test_strong_speech_release_memory();
    std::printf("\n-- NR2 receiver-AGC release residual level --\n");
    test_radio_agc_release_static_level();
    std::printf("\n-- NR2 wideband strong-station release --\n");
    test_wideband_strong_station_release();
    std::printf("\n-- NR2 live NPE switching --\n");
    test_npe_switch_transients();
    std::printf("\n-- NR2 quick reply after speech release --\n");
    test_quick_reply_after_speech_release();
    std::printf("\n-- NR2 weak reply after speech release --\n");
    test_weak_reply_after_speech_release();
    std::printf("\n-- NR2 carrier-held recovery weak reply --\n");
    test_silence_recovery_weak_reply_with_carrier();
    std::printf("\n-- NR2 sustained speech after common-mode rise --\n");
    test_sustained_speech_after_common_mode_rise();

    std::printf("\n%s: %d check(s) failed\n", g_failed == 0 ? "PASS" : "FAIL", g_failed);
    return g_failed == 0 ? 0 : 1;
}
