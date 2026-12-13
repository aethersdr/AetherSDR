// The connected-radio LatencyCritical hold: one activity while held however
// often set(true) is called, released once on set(false) and on destruction,
// and a failed begin retried on the next set(true). Counting hooks stand in
// for the OS; on macOS the real NSProcessInfo hooks must yield a token.
#include "core/AppActivity.h"

#include <cstdio>

using AetherSDR::ActivityHold;

namespace {
int g_failures = 0;
int g_begins = 0;
int g_ends = 0;
int g_live = 0;
bool g_beginFails = false;
int g_tokenStorage = 0;

void* countingBegin()
{
    ++g_begins;
    if (g_beginFails)
        return nullptr;
    ++g_live;
    return &g_tokenStorage;
}

void countingEnd(void* token)
{
    ++g_ends;
    --g_live;
    if (token != &g_tokenStorage) {
        std::fprintf(stderr, "FAIL: end() got a token begin() never returned\n");
        ++g_failures;
    }
}

void reset()
{
    g_begins = g_ends = g_live = 0;
    g_beginFails = false;
}

void expect(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s (begins=%d ends=%d live=%d)\n",
                     what, g_begins, g_ends, g_live);
        ++g_failures;
    }
}
} // namespace

int main()
{
    {
        reset();
        ActivityHold hold(countingBegin, countingEnd);
        expect(!hold.isHeld() && g_begins == 0, "a new hold begins nothing");
        hold.set(false);
        expect(g_ends == 0, "release while idle ends nothing");

        hold.set(true);
        expect(hold.isHeld() && g_live == 1, "connect: held");
        hold.set(true);
        expect(g_begins == 1 && g_live == 1, "double connect: still one activity");

        hold.set(false);
        expect(!hold.isHeld() && g_ends == 1 && g_live == 0, "disconnect: released");
        hold.set(false);
        expect(g_ends == 1, "double disconnect: ended once");

        hold.set(true);
        expect(hold.isHeld() && g_begins == 2 && g_live == 1, "reconnect: held again");
    }
    expect(g_live == 0 && g_ends == 2, "destruction while connected releases it");

    {
        reset();
        ActivityHold hold(countingBegin, countingEnd);
        g_beginFails = true;
        hold.set(true);
        expect(!hold.isHeld() && g_live == 0, "failed begin: not held");
        g_beginFails = false;
        hold.set(true);
        expect(hold.isHeld() && g_begins == 2 && g_live == 1, "next connect retries");
    }
    expect(g_live == 0, "retried hold released on destruction");

    {
        AetherSDR::LatencyCriticalHold real;
        real.set(true);
#ifdef Q_OS_MACOS
        expect(real.isHeld(), "macOS: NSProcessInfo returned an activity token");
#else
        expect(!real.isHeld(), "off macOS: nothing is held");
#endif
        real.set(true);
        real.set(false);
        expect(!real.isHeld(), "real hold released");
    }

    if (g_failures == 0)
        std::printf("latency_critical_hold_test: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
