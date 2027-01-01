#include "gui/DStarAvailabilityGate.h"

#include <cstdio>

using namespace AetherSDR;

int main()
{
    int failures = 0;
    const auto check = [&failures](const char* scenario, bool actual, bool expected) {
        if (actual != expected) {
            std::fprintf(stderr, "FAIL: %s\n", scenario);
            ++failures;
        }
    };

    // Explicit expected outcomes, independent of the production expressions.
    struct TabCase {
        bool connected;
        bool waveforms;
        bool helper;
        bool visible;
    };
    constexpr TabCase tabCases[] = {
        {false, false, false, false}, {false, false, true, true},
        {false, true, false, false},  {false, true, true, true},
        {true, false, false, false},  {true, false, true, false},
        {true, true, false, false},   {true, true, true, true},
    };
    for (const TabCase& row : tabCases) {
        check("tab capability/build matrix",
              dstarTabAvailable(row.connected, row.waveforms, row.helper), row.visible);
    }

    if (failures == 0) {
        std::puts("PASS: D-STAR tab visibility matrix");
    }
    return failures == 0 ? 0 : 1;
}
