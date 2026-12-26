#include "OmPowerStatistics.h"
#include <iostream>
int main() {
    AetherSDR::OmPowerStatistics s;
    s.record(0, 100, false);
    s.record(100, 100, false);
    s.record(200, 400, true);
    auto v = s.values(200, 3000, 3000);
    if (!v[0] || !v[1] || !v[2] || !v[3] || v[0]->watts != 400 || v[1]->watts != 200 || v[2]->watts != 400 || v[3]->watts != 400 || !v[1]->extrapolated) { return 1; }
    v = s.values(800, 500, 3000);
    if (v[1] || !v[2] || v[2]->watts != 400) { return 2; }
    s.clearWindow(); v = s.values(900, 3000, 3000);
    if (v[0] || v[1] || v[2] || !v[3] || v[3]->watts != 400) { return 3; }
    s.record(1000, 0, false); v = s.values(1000, 3000, 3000);
    if (!v[0] || v[0]->watts != 0 || !v[1] || v[1]->watts != 0) { return 4; }
    s.reset(); v = s.values(1001, 3000, 3000);
    for (const auto& x : v) { if (x) { return 5; } }
    s.record(2000, 100, false);
    s.record(2100, 200, true);
    v = s.values(4099, 10000, 10000);
    if (!v[0] || !v[2] || !v[2]->extrapolated) return 6;
    v = s.values(4100, 10000, 10000);
    if (v[0] || v[1] || v[2] || !v[3] || v[3]->watts != 200) return 7;
    s.record(4200, 50, false);
    s.record(6200, 80, false);
    v = s.values(6200, 10000, 10000);
    if (!v[1] || v[1]->watts != 80 || !v[2] || v[2]->watts != 80 || !v[3] || v[3]->watts != 200) return 8;
    std::cout << "Statistics: repeated samples, independent windows, missing data, zero, MAX and reset passed\n";
}
