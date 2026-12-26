#include "OmPowerCalibration.h"
#include <iostream>
int main() {
    using namespace AetherSDR::OmPowerCalibration;
    const auto points = defaults(3500);
    for (const auto& [raw, watts] : reference3500) {
        const auto r = convert(raw,points);
        if (!r || r->watts != watts || r->extrapolated) return 1;
    }
    int previous = -1;
    for (int raw=0; raw<=127; ++raw) {
        const auto r=convert(raw,points);
        if (!r || r->watts<previous || r->extrapolated!=(raw>92) || convert(raw,2500)) return 2;
        previous=r->watts;
    }
    if (convert(-1,3500) || convert(128,3500) || convert(64,3500)->watts!=1270 || convert(110,3500)->watts!=4164) return 3;
    std::cout << "Calibration: 27 reference points, 128 raw values and invalid inputs passed\n";
}
