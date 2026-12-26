#include "core/OmPowerCatProtocol.h"
#include <cstdio>
using AetherSDR::OmPower::catFrequencyReply;
int main() {
    int failures = 0;
    auto check = [&](bool yes, const char* text) { if (!yes) { std::printf("FAIL: %s\n", text); ++failures; } };
    check(catFrequencyReply("FA;", 14200000) == "FA00014200000;", "20m");
    check(catFrequencyReply("FA;", 7100000) == "FA00007100000;", "40m");
    check(catFrequencyReply("FA;", 1800000) == "FA00001800000;", "low end");
    check(catFrequencyReply("FA;", 29700000) == "FA00029700000;", "high end");
    for (auto cmd : {"TX;", "RX;", "FA00014200000;", "FB;", "IF;", "FA", "FA;;"})
        check(!catFrequencyReply(cmd, 14200000), "read only FA query");
    for (auto f : {0, 1799999, 29700001, 50000000}) check(!catFrequencyReply("FA;", f), "invalid/out-of-band frequency");
    std::printf("CAT: %d failures\n", failures);
    return failures != 0;
}
