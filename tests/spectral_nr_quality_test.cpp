// SpectralNR output quality on a deterministic speech-in-noise clip: FFT
// geometry, default profiles, musical-noise controls, and that each gain
// method, voice threshold and noise estimator changes the result.

#include "spectral_nr_fixtures.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace {

using namespace spectral_nr_fixtures;

void test_geometry_quality_comparison()
{
    const GeometryMetrics current = measureGeometry(256, 2);
    const GeometryMetrics compact = measureGeometry(512, 4);
    const GeometryMetrics lowerLatency = measureGeometry(1024, 4);
    const GeometryMetrics equivalent = measureGeometry(2048, 4);
    const GeometryMetrics largest = measureGeometry(4096, 4);

    std::printf("       256/2: noise %+.2f dB, speech %+.2f dB, output SNR %+.2f dB\n",
                current.noiseAttenuationDb, current.speechGainDb, current.outputSnrDb);
    std::printf("       512/4: noise %+.2f dB, speech %+.2f dB, output SNR %+.2f dB\n",
                compact.noiseAttenuationDb, compact.speechGainDb,
                compact.outputSnrDb);
    std::printf("      1024/4: noise %+.2f dB, speech %+.2f dB, output SNR %+.2f dB\n",
                lowerLatency.noiseAttenuationDb, lowerLatency.speechGainDb,
                lowerLatency.outputSnrDb);
    std::printf("      2048/4: noise %+.2f dB, speech %+.2f dB, output SNR %+.2f dB\n",
                equivalent.noiseAttenuationDb, equivalent.speechGainDb,
                equivalent.outputSnrDb);
    std::printf("      4096/4: noise %+.2f dB, speech %+.2f dB, output SNR %+.2f dB\n",
                largest.noiseAttenuationDb, largest.speechGainDb,
                largest.outputSnrDb);

    report("geometry_quality: 1024/4 improves deterministic output SNR over 256/2",
           lowerLatency.outputSnrDb > current.outputSnrDb);
    const double bestLargeGeometrySpeech = std::max(
        equivalent.speechGainDb, largest.speechGainDb);
    report("geometry_quality: 1024/4 stays within 1 dB of larger geometries",
           lowerLatency.speechGainDb >= bestLargeGeometrySpeech - 1.0);
}

void test_default_parameter_profiles()
{
    struct Profile {
        const char* name;
        float gainFloor;
        float gainSmooth;
        int npeMethod;
        float qSpp;
    };
    const Profile profiles[] = {
        {"default",   0.00f, 0.85f, 0, 0.20f},
        {"former",    0.10f, 0.85f, 0, 0.20f},
        {"threshold", 0.00f, 0.85f, 0, 0.35f},
        {"floor",     0.05f, 0.85f, 0, 0.20f},
        {"balanced",  0.05f, 0.85f, 0, 0.35f},
        {"smoother",  0.05f, 0.90f, 0, 0.35f},
        {"MMSE",      0.05f, 0.85f, 1, 0.35f},
        {"maximum",   0.00f, 0.85f, 1, 0.35f},
    };

    GeometryMetrics current;
    GeometryMetrics former;
    for (const Profile& profile : profiles) {
        const GeometryMetrics metrics = measureGeometry(
            1024, 4, profile.gainFloor, true, 2, profile.gainSmooth,
            profile.npeMethod, false, profile.qSpp);
        if (profile.name == std::string_view("default")) {
            current = metrics;
        } else if (profile.name == std::string_view("former")) {
            former = metrics;
        }
        std::printf(" profile %-9s: noise %+.2f dB, onset %+.2f dB, "
                    "speech %+.2f dB, SNR %+.2f dB, flatness %.4f\n",
                    profile.name, metrics.noiseAttenuationDb,
                    metrics.onsetSpeechGainDb, metrics.speechGainDb,
                    metrics.outputSnrDb, metrics.residualFlatness);
    }

    report("default_profile: current settings preserve speech onset",
           current.onsetSpeechGainDb > -12.0);
    report("default_profile: zero Naturalness adds at least 4 dB noise suppression",
           current.noiseAttenuationDb < former.noiseAttenuationDb - 4.0);
    report("default_profile: zero Naturalness preserves speech onset within 1 dB",
           current.onsetSpeechGainDb > former.onsetSpeechGainDb - 1.0);

    const GeometryMetrics weakCurrent = measureGeometry(
        1024, 4, 0.00f, true, 2, 0.85f, 0, false, 0.20f, 0.25f);
    const GeometryMetrics weakFormer = measureGeometry(
        1024, 4, 0.10f, true, 2, 0.85f, 0, false, 0.20f, 0.25f);
    std::printf(" weak current : onset %+.2f dB, speech %+.2f dB, SNR %+.2f dB\n",
                weakCurrent.onsetSpeechGainDb, weakCurrent.speechGainDb,
                weakCurrent.outputSnrDb);
    std::printf(" weak former  : onset %+.2f dB, speech %+.2f dB, SNR %+.2f dB\n",
                weakFormer.onsetSpeechGainDb, weakFormer.speechGainDb,
                weakFormer.outputSnrDb);
    report("default_profile: zero Naturalness preserves weak-speech onset within 1 dB",
           weakCurrent.onsetSpeechGainDb > weakFormer.onsetSpeechGainDb - 1.0);
}

void test_musical_noise_controls()
{
    const GeometryMetrics floor000 = measureGeometry(
        1024, 4, 0.00f, true, 2, 0.90f);
    const GeometryMetrics floor005 = measureGeometry(
        1024, 4, 0.05f, true, 2, 0.90f);
    const GeometryMetrics floor010 = measureGeometry(
        1024, 4, 0.10f, true, 2, 0.90f);
    const GeometryMetrics floor015 = measureGeometry(
        1024, 4, 0.15f, true, 2, 0.90f);
    const GeometryMetrics aeOff = measureGeometry(
        1024, 4, 0.10f, false, 2, 0.90f);

    std::printf("  floor 0.00: noise %+.2f dB, flatness %.4f\n",
                floor000.noiseAttenuationDb, floor000.residualFlatness);
    std::printf("  floor 0.05: noise %+.2f dB, flatness %.4f\n",
                floor005.noiseAttenuationDb, floor005.residualFlatness);
    std::printf("  floor 0.10: noise %+.2f dB, flatness %.4f\n",
                floor010.noiseAttenuationDb, floor010.residualFlatness);
    std::printf("  floor 0.15: noise %+.2f dB, flatness %.4f\n",
                floor015.noiseAttenuationDb, floor015.residualFlatness);
    std::printf("       AE off: noise %+.2f dB, flatness %.4f\n",
                aeOff.noiseAttenuationDb, aeOff.residualFlatness);

    report("gain_floor: higher settings retain progressively more residual noise",
           floor000.noiseAttenuationDb < floor005.noiseAttenuationDb
               && floor005.noiseAttenuationDb < floor010.noiseAttenuationDb
               && floor010.noiseAttenuationDb < floor015.noiseAttenuationDb);
    report("gain_floor: 0.10 improves residual spectral flatness over 0.05",
           floor010.residualFlatness > floor005.residualFlatness);
    report("adaptive_AE: frequency averaging improves residual spectral flatness",
           floor010.residualFlatness > aeOff.residualFlatness);
}

void test_gain_methods_are_distinct()
{
    const GeometryMetrics linear = measureGeometry(
        1024, 4, 0.10f, true, 0, 0.90f);
    const GeometryMetrics log = measureGeometry(
        1024, 4, 0.10f, true, 1, 0.90f);
    const GeometryMetrics gamma = measureGeometry(
        1024, 4, 0.10f, true, 2, 0.90f);
    const GeometryMetrics trained = measureGeometry(
        1024, 4, 0.10f, true, 3, 0.90f);
    const GeometryMetrics legacyGamma = measureGeometry(
        1024, 4, 0.10f, true, 2, 0.90f, 0, true);

    const GeometryMetrics methods[] = {linear, log, gamma, trained};
    const char* names[] = {"Linear", "Log", "Gamma", "Trained"};
    double minNoiseDb = methods[0].noiseAttenuationDb;
    double maxNoiseDb = methods[0].noiseAttenuationDb;
    double minSpeechDb = methods[0].speechGainDb;
    double maxSpeechDb = methods[0].speechGainDb;
    for (int i = 0; i < 4; ++i) {
        std::printf("  %7s: noise %+.2f dB, speech %+.2f dB, output SNR %+.2f dB\n",
                    names[i], methods[i].noiseAttenuationDb,
                    methods[i].speechGainDb, methods[i].outputSnrDb);
        minNoiseDb = std::min(minNoiseDb, methods[i].noiseAttenuationDb);
        maxNoiseDb = std::max(maxNoiseDb, methods[i].noiseAttenuationDb);
        minSpeechDb = std::min(minSpeechDb, methods[i].speechGainDb);
        maxSpeechDb = std::max(maxSpeechDb, methods[i].speechGainDb);
    }

    report("gain_methods: selections produce measurably different masks",
           maxNoiseDb - minNoiseDb > 0.5 || maxSpeechDb - minSpeechDb > 0.5);
    report("gain_methods: Gamma table path differs from Gaussian-linear path",
           std::abs(gamma.noiseAttenuationDb - linear.noiseAttenuationDb) > 0.25
               || std::abs(gamma.speechGainDb - linear.speechGainDb) > 0.25);
    report("gain_methods: original comparison mode restores legacy method 2",
           std::abs(gamma.noiseAttenuationDb
                    - legacyGamma.noiseAttenuationDb) > 0.25
               || std::abs(gamma.speechGainDb
                           - legacyGamma.speechGainDb) > 0.25);
}

void test_voice_threshold_adjusts_gamma_prior()
{
    const GeometryMetrics threshold020 = measureGeometry(
        1024, 4, 0.00f, true, 2, 0.90f, 0, false, 0.20f);
    const GeometryMetrics threshold035 = measureGeometry(
        1024, 4, 0.00f, true, 2, 0.90f, 0, false, 0.35f);
    const GeometryMetrics threshold050 = measureGeometry(
        1024, 4, 0.00f, true, 2, 0.90f, 0, false, 0.50f);

    std::printf(" threshold 0.20: noise %+.2f dB, speech %+.2f dB\n",
                threshold020.noiseAttenuationDb, threshold020.speechGainDb);
    std::printf(" threshold 0.35: noise %+.2f dB, speech %+.2f dB\n",
                threshold035.noiseAttenuationDb, threshold035.speechGainDb);
    std::printf(" threshold 0.50: noise %+.2f dB, speech %+.2f dB\n",
                threshold050.noiseAttenuationDb, threshold050.speechGainDb);
    report("voice_threshold: higher values progressively increase Gamma suppression",
           threshold035.noiseAttenuationDb
                   < threshold020.noiseAttenuationDb - 0.25
               && threshold050.noiseAttenuationDb
                   < threshold035.noiseAttenuationDb - 0.25);
}

void test_npe_methods_are_distinct()
{
    const GeometryMetrics osms = measureGeometry(
        1024, 4, 0.10f, true, 0, 0.90f, 0);
    const GeometryMetrics mmse = measureGeometry(
        1024, 4, 0.10f, true, 0, 0.90f, 1);
    const GeometryMetrics nstat = measureGeometry(
        1024, 4, 0.10f, true, 0, 0.90f, 2);

    const GeometryMetrics methods[] = {osms, mmse, nstat};
    const char* names[] = {"OSMS", "MMSE", "NSTAT"};
    double minNoiseDb = methods[0].noiseAttenuationDb;
    double maxNoiseDb = methods[0].noiseAttenuationDb;
    double minSpeechDb = methods[0].speechGainDb;
    double maxSpeechDb = methods[0].speechGainDb;
    for (int i = 0; i < 3; ++i) {
        std::printf("  %5s: noise %+.2f dB, speech %+.2f dB, output SNR %+.2f dB\n",
                    names[i], methods[i].noiseAttenuationDb,
                    methods[i].speechGainDb, methods[i].outputSnrDb);
        minNoiseDb = std::min(minNoiseDb, methods[i].noiseAttenuationDb);
        maxNoiseDb = std::max(maxNoiseDb, methods[i].noiseAttenuationDb);
        minSpeechDb = std::min(minSpeechDb, methods[i].speechGainDb);
        maxSpeechDb = std::max(maxSpeechDb, methods[i].speechGainDb);
    }

    report("npe_methods: selections produce measurably different estimates",
           maxNoiseDb - minNoiseDb > 0.5 || maxSpeechDb - minSpeechDb > 0.5);
}

} // namespace

int main()
{
    std::printf("\n-- NR2 FFT geometry quality comparison --\n");
    test_geometry_quality_comparison();
    std::printf("\n-- NR2 default parameter profiles --\n");
    test_default_parameter_profiles();
    std::printf("\n-- NR2 musical-noise controls --\n");
    test_musical_noise_controls();
    std::printf("\n-- NR2 gain-method comparison --\n");
    test_gain_methods_are_distinct();
    std::printf("\n-- NR2 Gamma voice-threshold prior --\n");
    test_voice_threshold_adjusts_gamma_prior();
    std::printf("\n-- NR2 NPE-method comparison --\n");
    test_npe_methods_are_distinct();

    std::printf("\n%s: %d check(s) failed\n", g_failed == 0 ? "PASS" : "FAIL", g_failed);
    return g_failed == 0 ? 0 : 1;
}
