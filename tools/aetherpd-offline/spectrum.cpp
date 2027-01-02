// Offline AetherPD comparison using the shipping TX Linearity estimator.
#include "core/txlinearity/ImdAnalyzer.h"

#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdio>
#include <iostream>

int main()
{
    using namespace AetherSDR::txlin;
    static_assert(std::endian::native == std::endian::little && sizeof(float) == 4);
    constexpr int kSize = 16384;
    TxSpectrumAnalyzer analyzer(kSize, WindowKind::BlackmanHarris7);
    std::array<std::complex<float>, kSize> frame;
    for (int window = 0; window < 4; ++window) {
        if (std::fread(frame.data(), sizeof(frame[0]), kSize, stdin) != kSize) {
            return 1;
        }
        for (const auto& sample : frame) {
            if (!std::isfinite(std::abs(sample))) {
                return 1;
            }
        }
        if (!analyzer.accumulate(frame)) {
            return 1;
        }
    }
    if (std::getchar() != EOF || std::ferror(stdin)) {
        return 1;
    }
    // No ADC overload indication is available from a raw file.
    const LinearityResult result = measureTwoTone(analyzer, 48000, {}, false);
    if (!result.valid || result.products.size() != 6) {
        std::cerr << result.invalidReason << '\n';
        return 1;
    }
    std::cout.precision(12);
    std::cout << result.tone1.freqHz << ' ' << result.tone2.freqHz << ' '
              << result.tone1.powerDb << ' ' << result.tone2.powerDb << ' '
              << result.noiseFloorDb << '\n';
    for (const ImdProduct& product : result.products) {
        std::cout << product.order << ' ' << product.upper << ' '
                  << product.dbcPerTone << ' ' << product.limitedByNoiseFloor << '\n';
    }
}
