#include "core/SpectralNR.h"

#include <QCoreApplication>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <vector>

using AetherSDR::SpectralNR;

namespace {

constexpr int kSampleRate = 24000;
constexpr int kFftSize = 1024;
constexpr int kBlockSamples = 73;
constexpr std::array kEstimators{"OSMS", "MMSE", "NSTAT"};
int failures = 0;

void check(bool result, const char* method, const char* claim)
{
    std::printf("[%s] %s: %s\n", result ? "PASS" : "FAIL", method, claim);
    failures += !result;
}

std::vector<float> noise(int count, std::uint32_t seed)
{
    std::vector<float> result(count);
    for (float& sample : result) {
        seed = 1664525u * seed + 1013904223u;
        sample = static_cast<float>(2.0 * seed / 4294967295.0 - 1.0);
    }
    return result;
}

struct GainControls {
    float floor = 0.10f;
    float maximum = 1.0f;
};

std::vector<float> process(const std::vector<float>& input, int estimator, float smoothing,
                           GainControls gain = {}, int changeAt = 0, float qspp = 0.35f)
{
    SpectralNR filter(kFftSize, kSampleRate, 4);
    filter.setGainMethod(2);
    filter.setNpeMethod(estimator);
    filter.setQspp(qspp);
    filter.setAeFilter(true);
    filter.setGainSmooth(smoothing);

    std::vector<float> output(input.size());
    const int samples = static_cast<int>(input.size());
    bool applied = false;
    for (int offset = 0; offset < samples; offset += kBlockSamples) {
        if (!applied && offset >= changeAt) {
            filter.setGainFloor(gain.floor);
            filter.setGainMax(gain.maximum);
            applied = true;
        }
        filter.process(input.data() + offset, output.data() + offset,
                       std::min(kBlockSamples, samples - offset));
    }
    return output;
}

double levelDbfs(const std::vector<float>& samples, double start, double end, int delay = kFftSize)
{
    const int first = static_cast<int>(start * kSampleRate) + delay;
    const int last = static_cast<int>(end * kSampleRate) + delay;
    double energy = 0;
    for (int i = first; i < last; ++i) {
        energy += static_cast<double>(samples[i]) * samples[i];
    }
    return 10.0 * std::log10(energy / (last - first));
}

void gradualGainRise()
{
    std::vector<float> input = noise(12 * kSampleRate, 0x636d6f64u);
    for (int i = 0; i < static_cast<int>(input.size()); ++i) {
        const double seconds = static_cast<double>(i) / kSampleRate;
        const double small = std::clamp((seconds - 3.25) / 2.5, 0.0, 1.0);
        const double large = std::clamp((seconds - 6.0) / 2.5, 0.0, 1.0);
        input[i] *= static_cast<float>(0.030 * (1.0 + 0.35 * small) * (1.0 + 0.48 * large));
    }

    const double inputBaseline = levelDbfs(input, 2.0, 2.5, 0);
    const double smallRise = levelDbfs(input, 5.0, 5.5, 0) - inputBaseline;
    const double inputRise = levelDbfs(input, 10.0, 10.5, 0) - inputBaseline;
    check(smallRise > 2.0 && smallRise < 2.5, "fixture", "the first input rise exceeds 2 dB");
    check(inputRise > 5.5 && inputRise < 6.5, "fixture", "input noise rises by roughly 6 dB");
    for (const int estimator : {0, 1}) {
        const auto output = process(input, estimator, 0.90f);
        const double baseline = levelDbfs(output, 2.0, 2.5);
        const double small = levelDbfs(output, 5.0, 5.5) - baseline;
        const double large = levelDbfs(output, 10.0, 10.5) - baseline;
        const char* method = kEstimators[estimator];
        std::printf("%s gradual gain rise: input %+.2f / %+.2f dB, residual %+.2f / %+.2f dB\n",
                    method, smallRise, inputRise, small, large);
        check(std::isfinite(small) && small < 1.0, method,
              "the first gradual rise keeps the residual increase below 1 dB");
        check(std::isfinite(large) && large < 3.0, method,
              "the 6 dB rise keeps the residual increase below 3 dB");
    }
}

void returnToInitialGain()
{
    constexpr int segmentSamples = 4 * kSampleRate;
    const auto repeatedNoise = noise(segmentSamples, 0x686c686cu);
    std::vector<float> input;
    input.reserve(5 * segmentSamples);
    for (const float amplitude : {0.04f, 0.02f, 0.04f, 0.02f, 0.04f}) {
        for (const float sample : repeatedNoise) {
            input.push_back(amplitude * sample);
        }
    }
    for (const int estimator : {0, 1, 2}) {
        const auto output = process(input, estimator, 0.90f);
        const double initial = levelDbfs(output, 2.0, 3.5);
        const double first = levelDbfs(output, 10.0, 11.5) - initial;
        const double second = levelDbfs(output, 18.0, 19.5) - initial;
        const char* method = kEstimators[estimator];
        std::printf("%s return to initial gain: residual %+.3f / %+.3f dB\n", method, first, second);
        check(std::isfinite(first) && std::isfinite(second) && first < 0.25 && second < 0.25, method,
              "repeated returns to the initial gain keep settled residual increases below 0.25 dB");
    }
}

void briefReturnToInitialGain()
{
    // A short gain dip lets the return transient pass before a settled-level measurement.
    constexpr int warmupSamples = 4 * kSampleRate;
    constexpr int quietSamples = kSampleRate;
    constexpr double returnTime = static_cast<double>(warmupSamples + quietSamples) / kSampleRate;
    const auto repeatedNoise = noise(warmupSamples, 0x686c686cu);
    std::vector<float> input(warmupSamples + quietSamples + kSampleRate);
    for (int i = 0; i < static_cast<int>(input.size()); ++i) {
        const bool quiet = i >= warmupSamples && i < warmupSamples + quietSamples;
        input[i] = (quiet ? 0.02f : 0.04f) * repeatedNoise[i % warmupSamples];
    }

    for (const int estimator : {0, 1, 2}) {
        const auto output = process(input, estimator, 0.90f);
        const double initial = levelDbfs(output, 3.0, 3.8);
        const double early = levelDbfs(output, returnTime + 0.025, returnTime + 0.125) - initial;
        const double settled = levelDbfs(output, returnTime + 0.425, returnTime + 0.725) - initial;
        const char* method = kEstimators[estimator];
        std::printf("%s brief return to initial gain: residual %+.3f / %+.3f dB\n",
                    method, early, settled);
        check(std::isfinite(early) && early < 1.0, method,
              "a brief gain return raises early residual noise by less than 1 dB");
        check(std::isfinite(settled) && std::abs(settled) < 1.0, method,
              "residual noise settles within 1 dB of the initial level after a brief gain return");
    }
}

std::vector<float> steppedNoise(std::uint32_t seed)
{
    std::vector<float> input = noise(11 * kSampleRate, seed);
    for (int i = 0; i < static_cast<int>(input.size()); ++i) {
        input[i] *= i < 7 * kSampleRate ? 0.025f : 0.050f;
    }
    return input;
}

void residualReferenceUsesLiveControls()
{
    const auto input = steppedNoise(0x6f726465u);
    constexpr GainControls gain{0.12f, 0.70f};
    for (const int estimator : {0, 1}) {
        const auto preset = process(input, estimator, 0.85f, gain, 0, 0.20f);
        const auto changed = process(input, estimator, 0.85f, gain, 4 * kSampleRate, 0.20f);
        const double difference = std::abs(levelDbfs(preset, 9.0, 10.0)
                                           - levelDbfs(changed, 9.0, 10.0));
        const char* method = kEstimators[estimator];
        std::printf("%s live gain controls: residual difference %.3f dB\n", method, difference);
        check(difference < 0.5, method,
              "setting gain controls during receive converges to the preset residual level");
    }
}

void gainSmoothingPreservesResidualReference()
{
    const auto input = steppedNoise(0x736d6f6fu);
    for (const int estimator : {0, 1}) {
        const auto normal = process(input, estimator, 0.85f);
        const auto maximum = process(input, estimator, 0.9999f);
        const double excess = levelDbfs(maximum, 9.0, 10.0) - levelDbfs(normal, 9.0, 10.0);
        const char* method = kEstimators[estimator];
        std::printf("%s maximum gain smoothing: residual excess %+.3f dB\n", method, excess);
        check(std::isfinite(excess) && excess < 0.50, method,
              "maximum gain smoothing preserves the AGC residual limit");
    }
}

void filteredNoiseAfterSpeech()
{
    constexpr int speechStart = 3 * kSampleRate;
    constexpr int speechEnd = 5 * kSampleRate;
    constexpr int releaseStart = speechEnd + kSampleRate / 8;
    constexpr double turn = 2.0 * std::numbers::pi;
    const double lowPassAlpha = 1.0 - std::exp(-turn * 3000.0 / kSampleRate);
    const double highPassAlpha = 1.0 - std::exp(-turn * 200.0 / kSampleRate);
    std::array<double, 4> lowPass{};
    double lowFrequency = 0.0;
    std::vector<float> input = noise(10 * kSampleRate, 0x66696c74u);
    for (int i = 0; i < static_cast<int>(input.size()); ++i) {
        double value = input[i];
        for (double& pass : lowPass) {
            pass += lowPassAlpha * (value - pass);
            value = pass;
        }
        lowFrequency += highPassAlpha * (value - lowFrequency);
        double sample = 0.025 * 2.5 * (value - lowFrequency);
        if (i >= releaseStart) {
            const double seconds = static_cast<double>(i - releaseStart) / kSampleRate;
            sample *= 1.0 + 3.0 * std::exp(-seconds / 1.25);
        }
        if (i >= speechStart && i < speechEnd) {
            const double seconds = static_cast<double>(i - speechStart) / kSampleRate;
            const double pitch = 105.0 + 15.0 * std::sin(turn * 0.7 * seconds);
            for (int harmonic = 2; harmonic * pitch < 3000.0; ++harmonic) {
                sample += 0.16 * std::sin(turn * harmonic * pitch * seconds) / std::sqrt(harmonic);
            }
        }
        input[i] = static_cast<float>(sample);
    }
    for (const int estimator : {0, 1, 2}) {
        const auto output = process(input, estimator, 0.90f);
        const double baseline = levelDbfs(output, 2.0, 2.75);
        const double immediate = levelDbfs(output, 5.20, 5.45) - baseline;
        const double later = levelDbfs(output, 6.0, 6.5) - baseline;
        const char* method = kEstimators[estimator];
        std::printf("%s filtered noise after speech: residual %+.2f / %+.2f dB\n",
                    method, immediate, later);
        check(std::isfinite(immediate) && std::isfinite(later) && immediate < 2.0 && later < 2.0,
              method, "the delayed filtered noise rise after speech stays below 2 dB");
    }
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    gradualGainRise();
    returnToInitialGain();
    briefReturnToInitialGain();
    residualReferenceUsesLiveControls();
    gainSmoothingPreservesResidualReference();
    filteredNoiseAfterSpeech();
    return failures == 0 ? 0 : 1;
}
