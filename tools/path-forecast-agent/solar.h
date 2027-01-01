// NOAA's solar flux, A index and K index, from the files AetherSDR reads
// (src/core/PropForecastClient.cpp), over HTTPS and nothing else.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

// https.zig. The length of the body, or a negative code from the list below.
extern "C" int aether_https_get(const char* url, char* out, size_t cap, int timeout_ms);

enum : int {
    kHttpsInternal = -1,
    kHttpsBadUrl = -2,
    kHttpsDns = -3,
    kHttpsConnect = -4,
    kHttpsTimeout = -5,
    kHttpsCertDates = -6,
    kHttpsCertHost = -7,
    kHttpsCertUntrusted = -8,
    kHttpsTls = -9,
    kHttpsHttp = -10,
    kHttpsTooLarge = -11,
    kHttpsRedirect = -12,
    kHttpsRootsExpired = -13,
};

struct SolarValue {
    double value = 0.0;
    bool known = false;
    int64_t fetched = 0;  // Unix seconds
};

struct SolarValues {
    SolarValue f107;      // solar flux, sfu
    SolarValue ap;        // A index of the day before
    SolarValue k;         // the last 3-hour K index
    std::string problem;  // why a value may be missing or old; empty when all is well
    bool asked = false;   // a first fetch has ended, well or not
};

struct WwvBulletin {
    double k = 0.0;
    int a = 0;
    int flux = 0;
};

// wwv.txt counts only when it has all three values, as in the app.
bool parseWwv(std::string_view text, WwvBulletin& out);
// The flux in the last row of daily-solar-indices.txt, 0 when there is none.
int parseDailyFlux(std::string_view text);

class SolarClient {
public:
    using Get = std::function<int(const char* url, char* out, size_t cap, int timeoutMs)>;
    using Clock = std::function<int64_t()>;

    // A test passes its own source and clocks.
    explicit SolarClient(Get get = {}, Clock monotonicMs = {}, Clock unixSeconds = {});

    // Fetches when it is time to, otherwise returns at once. Blocks for 40 s at
    // most: call it from one thread that may wait.
    void poll();
    int64_t msUntilDue() const;

    // What is known now. From any thread; never waits for a fetch.
    SolarValues values() const;

private:
    struct Held {
        SolarValue shown;
        int64_t atMs = 0;
    };

    int fetch(const char* url, std::string& body) const;
    void store(Held& held, double value, bool inRange, int64_t nowMs, int64_t unixNow);
    static SolarValue fresh(const Held& held, int64_t maxAgeMs, int64_t nowMs);

    Get m_get;
    Clock m_monotonicMs;
    Clock m_unixSeconds;
    mutable std::mutex m_mutex;
    Held m_f107;
    Held m_ap;
    Held m_k;
    std::string m_problem;
    bool m_asked = false;
    int64_t m_dueMs = 0;
    int m_failures = 0;
};
