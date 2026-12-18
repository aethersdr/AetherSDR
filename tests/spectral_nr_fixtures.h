#pragma once

// Shared fixtures for the SpectralNR measurement tests: deterministic signal
// builders, the block-wise processing loop and the level metrics. Each test
// executable reports with report() and exits non-zero when any check failed.

#include "core/SpectralNR.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <vector>

namespace spectral_nr_fixtures {

using AetherSDR::SpectralNR;

inline int g_failed = 0;

inline void report(const char* name, bool ok, const char* detail = nullptr)
{
    std::printf("%s %-70s%s\n",
                ok ? "[ OK ]" : "[FAIL]",
                name,
                detail ? detail : "");
    if (!ok) ++g_failed;
}

inline std::vector<float> processWithGeometry(const std::vector<float>& input,
                                              int fftSize,
                                              int overlap,
                                              int blockSamples,
                                              float gainFloor = 0.00f,
                                              bool aeFilter = true,
                                              int gainMethod = 2,
                                              float gainSmooth = 0.85f,
                                              int npeMethod = 0,
                                              bool useLegacyGainMethods = false,
                                              float qSpp = 0.20f)
{
    SpectralNR nr(fftSize, 24000, overlap, useLegacyGainMethods);
    nr.setGainMethod(gainMethod);
    nr.setNpeMethod(npeMethod);
    nr.setGainFloor(gainFloor);
    nr.setAeFilter(aeFilter);
    nr.setGainSmooth(gainSmooth);
    nr.setQspp(qSpp);

    std::vector<float> output(input.size());
    int offset = 0;
    while (offset < static_cast<int>(input.size())) {
        const int count = std::min(blockSamples,
                                   static_cast<int>(input.size()) - offset);
        nr.process(input.data() + offset, output.data() + offset, count);
        offset += count;
    }
    return output;
}

struct GeometryMetrics {
    double noiseAttenuationDb{0.0};
    double onsetSpeechGainDb{0.0};
    double speechGainDb{0.0};
    double outputSnrDb{0.0};
    double residualFlatness{0.0};
};

inline double meanSpectralFlatness(const std::vector<float>& samples,
                                   int firstSample,
                                   int lastSample)
{
    constexpr int frameSize = 512;
    constexpr int frameStride = 1024;
    constexpr int firstBin = 2;
    constexpr int lastBin = 128;
    double flatnessSum = 0.0;
    int frameCount = 0;
    for (int frameStart = firstSample;
         frameStart + frameSize <= lastSample;
         frameStart += frameStride) {
        double logPowerSum = 0.0;
        double powerSum = 0.0;
        int binCount = 0;
        for (int k = firstBin; k <= lastBin; ++k) {
            double real = 0.0;
            double imag = 0.0;
            for (int n = 0; n < frameSize; ++n) {
                const double window = 0.5 * (1.0 - std::cos(
                    2.0 * std::numbers::pi * n / frameSize));
                const double phase = 2.0 * std::numbers::pi * k * n / frameSize;
                const double value = window * samples[frameStart + n];
                real += value * std::cos(phase);
                imag -= value * std::sin(phase);
            }
            const double power = std::max(real * real + imag * imag, 1e-20);
            logPowerSum += std::log(power);
            powerSum += power;
            ++binCount;
        }
        const double geometricMean = std::exp(logPowerSum / binCount);
        const double arithmeticMean = powerSum / binCount;
        flatnessSum += geometricMean / std::max(arithmeticMean, 1e-20);
        ++frameCount;
    }
    return flatnessSum / std::max(frameCount, 1);
}

inline GeometryMetrics measureGeometry(int fftSize,
                                       int overlap,
                                       float gainFloor = 0.00f,
                                       bool aeFilter = true,
                                       int gainMethod = 2,
                                       float gainSmooth = 0.85f,
                                       int npeMethod = 0,
                                       bool useLegacyGainMethods = false,
                                       float qSpp = 0.20f,
                                       float speechScale = 1.0f)
{
    constexpr int sampleRate = 24000;
    constexpr int durationSeconds = 12;
    constexpr int speechStart = 4 * sampleRate;
    const int totalSamples = durationSeconds * sampleRate;
    std::vector<float> clean(totalSamples, 0.0f);
    std::vector<float> noise(totalSamples, 0.0f);
    std::vector<float> input(totalSamples, 0.0f);

    std::uint32_t randomState = 0x4e523232u;
    double phase = 0.0;
    for (int i = 0; i < totalSamples; ++i) {
        randomState = 1664525u * randomState + 1013904223u;
        const double white =
            2.0 * (static_cast<double>(randomState) / 4294967295.0) - 1.0;
        noise[i] = static_cast<float>(0.10 * white);

        if (i >= speechStart) {
            const double t = static_cast<double>(i - speechStart) / sampleRate;
            const double f0 = 135.0 + 18.0 * std::sin(2.0 * std::numbers::pi * 0.65 * t);
            phase += 2.0 * std::numbers::pi * f0 / sampleRate;
            const double syllable = 0.25 + 0.75 * std::pow(
                0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * 2.7 * t), 2.0);
            clean[i] = static_cast<float>(speechScale * syllable * (
                0.22 * std::sin(phase)
              + 0.12 * std::sin(2.0 * phase)
              + 0.07 * std::sin(3.0 * phase)));
        }
        input[i] = clean[i] + noise[i];
    }

    const std::vector<float> output =
        processWithGeometry(input, fftSize, overlap, 73, gainFloor,
                            aeFilter, gainMethod, gainSmooth, npeMethod,
                            useLegacyGainMethods, qSpp);

    double noiseInEnergy = 0.0;
    double noiseOutEnergy = 0.0;
    for (int i = 2 * sampleRate; i < speechStart - fftSize; ++i) {
        const double inSample = input[i];
        const double outSample = output[i + fftSize];
        noiseInEnergy += inSample * inSample;
        noiseOutEnergy += outSample * outSample;
    }

    double cleanEnergy = 0.0;
    double outputCleanDot = 0.0;
    for (int i = 6 * sampleRate; i < 10 * sampleRate; ++i) {
        const double cleanSample = clean[i];
        cleanEnergy += cleanSample * cleanSample;
        outputCleanDot += output[i + fftSize] * cleanSample;
    }
    const double speechGain = outputCleanDot / std::max(cleanEnergy, 1e-20);

    double onsetCleanEnergy = 0.0;
    double onsetOutputCleanDot = 0.0;
    for (int i = speechStart + fftSize;
         i < speechStart + sampleRate / 2;
         ++i) {
        const double cleanSample = clean[i];
        onsetCleanEnergy += cleanSample * cleanSample;
        onsetOutputCleanDot += output[i + fftSize] * cleanSample;
    }
    const double onsetSpeechGain = onsetOutputCleanDot
        / std::max(onsetCleanEnergy, 1e-20);

    double residualEnergy = 0.0;
    for (int i = 6 * sampleRate; i < 10 * sampleRate; ++i) {
        const double residual = output[i + fftSize] - speechGain * clean[i];
        residualEnergy += residual * residual;
    }

    GeometryMetrics metrics;
    metrics.noiseAttenuationDb = 10.0 * std::log10(
        std::max(noiseOutEnergy, 1e-20) / std::max(noiseInEnergy, 1e-20));
    metrics.onsetSpeechGainDb = 20.0 * std::log10(
        std::max(std::abs(onsetSpeechGain), 1e-20));
    metrics.speechGainDb = 20.0 * std::log10(std::max(std::abs(speechGain), 1e-20));
    metrics.outputSnrDb = 10.0 * std::log10(
        std::max(speechGain * speechGain * cleanEnergy, 1e-20)
        / std::max(residualEnergy, 1e-20));
    metrics.residualFlatness = meanSpectralFlatness(
        output, 2 * sampleRate + fftSize, speechStart);
    return metrics;
}

inline double rmsGainDb(const std::vector<float>& input,
                        const std::vector<float>& output,
                        int firstSample,
                        int lastSample,
                        int latencySamples)
{
    double inputEnergy = 0.0;
    double outputEnergy = 0.0;
    for (int i = firstSample; i < lastSample; ++i) {
        inputEnergy += static_cast<double>(input[i]) * input[i];
        outputEnergy += static_cast<double>(output[i + latencySamples])
                      * output[i + latencySamples];
    }
    return 10.0 * std::log10(
        std::max(outputEnergy, 1e-20) / std::max(inputEnergy, 1e-20));
}

inline double outputRmsDbfs(const std::vector<float>& output,
                            int firstSample,
                            int lastSample,
                            int latencySamples)
{
    double energy = 0.0;
    for (int i = firstSample; i < lastSample; ++i) {
        energy += static_cast<double>(output[i + latencySamples])
                * output[i + latencySamples];
    }
    const double meanEnergy = energy / std::max(1, lastSample - firstSample);
    return 10.0 * std::log10(std::max(meanEnergy, 1e-20));
}

inline double projectedSignalGainDb(const std::vector<float>& clean,
                                    const std::vector<float>& output,
                                    int firstSample,
                                    int lastSample,
                                    int latencySamples)
{
    double cleanEnergy = 0.0;
    double outputCleanDot = 0.0;
    for (int i = firstSample; i < lastSample; ++i) {
        cleanEnergy += static_cast<double>(clean[i]) * clean[i];
        outputCleanDot += static_cast<double>(output[i + latencySamples]) * clean[i];
    }
    const double gain = outputCleanDot / std::max(cleanEnergy, 1e-20);
    return 20.0 * std::log10(std::max(std::abs(gain), 1e-20));
}

inline double projectedResidualDbfs(const std::vector<float>& clean,
                                    const std::vector<float>& output,
                                    int firstSample,
                                    int lastSample,
                                    int latencySamples)
{
    double cleanEnergy = 0.0;
    double outputCleanDot = 0.0;
    for (int i = firstSample; i < lastSample; ++i) {
        cleanEnergy += static_cast<double>(clean[i]) * clean[i];
        outputCleanDot += static_cast<double>(output[i + latencySamples])
                        * clean[i];
    }
    const double gain = outputCleanDot / std::max(cleanEnergy, 1e-20);
    double residualEnergy = 0.0;
    for (int i = firstSample; i < lastSample; ++i) {
        const double residual = output[i + latencySamples] - gain * clean[i];
        residualEnergy += residual * residual;
    }
    const double meanResidual = residualEnergy
        / std::max(1, lastSample - firstSample);
    return 10.0 * std::log10(std::max(meanResidual, 1e-20));
}

} // namespace spectral_nr_fixtures
