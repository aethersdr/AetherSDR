#include "solar.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <ctime>

namespace {

constexpr const char* kWwvUrl = "https://services.swpc.noaa.gov/text/wwv.txt";
constexpr const char* kDailyUrl = "https://services.swpc.noaa.gov/text/daily-solar-indices.txt";
constexpr int kTimeoutMs = 20 * 1000;
constexpr size_t kMaxBody = 64 * 1024;  // the files are 0.5 KB and 3 KB

constexpr int64_t kMinuteMs = 60 * 1000;
constexpr int64_t kHourMs = 60 * kMinuteMs;
constexpr int64_t kIntervalMs = kHourMs;
constexpr int64_t kFirstRetryMs = kMinuteMs;  // doubles up to the interval

// How long a value outlives the last fetch that gave it. Past that, the
// forecast's quiet value is the better guess.
constexpr int64_t kMaxAgeK = 6 * kHourMs;      // its own 3 hours and the next 3
constexpr int64_t kMaxAgeA = 24 * kHourMs;     // a daily value; storms last a day or so
constexpr int64_t kMaxAgeFlux = 72 * kHourMs;  // follows the Sun's 27-day turn

// The limits of PathForecastConditions::from().
constexpr double kMaxFlux = 1000.0;
constexpr double kMaxAp = 400.0;
constexpr double kMaxK = 9.0;

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isWord(char c) { return isDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool isSpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

size_t skipSpace(std::string_view text, size_t at)
{
    while (at < text.size() && isSpace(text[at])) { ++at; }
    return at;
}

// The number after `label` and white space. A label without one is passed over.
bool numberAfter(std::string_view text, std::string_view label, int& out)
{
    for (size_t at = text.find(label); at != text.npos; at = text.find(label, at + 1)) {
        const size_t gap = at + label.size();
        const size_t start = skipSpace(text, gap);
        if (start > gap && start < text.size() && isDigit(text[start])) {
            return std::from_chars(text.data() + start, text.data() + text.size(), out).ec
                == std::errc();
        }
    }
    return false;
}

// "2", "3.67": digits, then a point with or without more digits.
bool decimal(std::string_view text, double& out)
{
    size_t at = 0;
    double value = 0.0;
    while (at < text.size() && isDigit(text[at])) { value = value * 10.0 + (text[at++] - '0'); }
    if (at == 0 || at > 6) { return false; }
    if (at < text.size() && text[at] == '.') {
        double unit = 0.1;
        for (++at; at < text.size() && isDigit(text[at]); ++at, unit /= 10.0) {
            value += (text[at] - '0') * unit;
        }
    }
    out = value;
    return true;
}

// The last "was <number>" on the first line that has one after "K-index".
bool kIndex(std::string_view text, double& out)
{
    constexpr std::string_view label = "K-index";
    for (size_t at = text.find(label); at != text.npos; at = text.find(label, at + 1)) {
        const size_t from = at + label.size();
        const size_t end = std::min(text.find('\n', from), text.size());
        for (size_t was = text.substr(0, end).rfind("was"); was != text.npos && was >= from;
             was = text.substr(0, was).rfind("was")) {
            const size_t start = skipSpace(text, was + 3);
            if (!isWord(text[was - 1]) && start > was + 3 && start < text.size()
                && isDigit(text[start])) {
                return decimal(text.substr(start), out);
            }
        }
    }
    return false;
}

const char* problemText(int code)
{
    switch (code) {
    case kHttpsDns: return "NOAA's address could not be looked up";
    case kHttpsConnect: return "NOAA could not be reached";
    case kHttpsTimeout: return "NOAA did not answer in time";
    case kHttpsCertDates: return "NOAA's certificate is not valid at this radio's time";
    case kHttpsCertHost: return "the server that answered is not NOAA's";
    case kHttpsCertUntrusted: return "NOAA's certificate is not from an authority this version knows";
    case kHttpsRootsExpired: return "this version's certificate authorities have expired";
    case kHttpsTls: return "the secure connection to NOAA failed";
    case kHttpsHttp:
    case kHttpsTooLarge:
    case kHttpsRedirect: return "NOAA sent an unexpected answer";
    default: return "the request to NOAA could not be made";
    }
}

} // namespace

bool parseWwv(std::string_view text, WwvBulletin& out)
{
    WwvBulletin found;
    if (!kIndex(text, found.k) || !numberAfter(text, "A-index", found.a)
        || !numberAfter(text, "Solar flux", found.flux) || found.flux <= 0) {
        return false;
    }
    out = found;
    return true;
}

int parseDailyFlux(std::string_view text)
{
    while (!text.empty()) {
        const size_t cut = text.rfind('\n');
        const std::string_view line = cut == text.npos ? text : text.substr(cut + 1);
        text = cut == text.npos ? std::string_view() : text.substr(0, cut);
        if (line.empty() || line[0] == '#' || line[0] == ':') { continue; }

        // Year, month, day, flux, sunspot number, ...
        std::string_view flux;
        int fields = 0;
        for (size_t at = skipSpace(line, 0); at < line.size(); at = skipSpace(line, at)) {
            const size_t start = at;
            while (at < line.size() && !isSpace(line[at])) { ++at; }
            if (++fields == 4) { flux = line.substr(start, at - start); }
        }
        if (fields < 5) { continue; }
        int value = 0;
        const char* end = flux.data() + flux.size();
        const auto [stop, error] = std::from_chars(flux.data(), end, value);
        return error == std::errc() && stop == end && value > 0 ? value : 0;
    }
    return 0;
}

SolarClient::SolarClient(Get get, Clock monotonicMs, Clock unixSeconds)
    : m_get(get ? std::move(get) : Get(aether_https_get))
    , m_monotonicMs(monotonicMs ? std::move(monotonicMs) : Clock([] {
        return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }))
    , m_unixSeconds(unixSeconds ? std::move(unixSeconds) : Clock([] {
        return static_cast<int64_t>(std::time(nullptr));
    }))
    , m_problem("not fetched yet")
    , m_dueMs(m_monotonicMs())
{
}

int SolarClient::fetch(const char* url, std::string& body) const
{
    body.resize(kMaxBody);
    const int size = m_get(url, body.data(), body.size(), kTimeoutMs);
    body.resize(size > 0 ? static_cast<size_t>(size) : 0);
    return size;
}

void SolarClient::store(Held& held, double value, bool inRange, int64_t nowMs, int64_t unixNow)
{
    held.shown = {inRange ? value : 0.0, inRange, inRange ? unixNow : 0};
    held.atMs = nowMs;
}

SolarValue SolarClient::fresh(const Held& held, int64_t maxAgeMs, int64_t nowMs)
{
    return held.shown.known && nowMs - held.atMs < maxAgeMs ? held.shown : SolarValue();
}

int64_t SolarClient::msUntilDue() const
{
    const std::lock_guard lock(m_mutex);
    return std::max<int64_t>(0, m_dueMs - m_monotonicMs());
}

void SolarClient::poll()
{
    if (msUntilDue() > 0) { return; }

    std::string body;
    std::string problem;
    WwvBulletin wwv;
    const int size = fetch(kWwvUrl, body);
    const bool haveWwv = size >= 0 && parseWwv(body, wwv);
    if (!haveWwv) {
        problem = size < 0 ? problemText(size) : "NOAA's bulletin could not be read";
    }

    // As in the app, only the flux has another source, used while no bulletin
    // has given one.
    int flux = haveWwv ? wwv.flux : 0;
    if (!haveWwv && !values().f107.known && fetch(kDailyUrl, body) >= 0) {
        flux = parseDailyFlux(body);
    }
    if (haveWwv && (wwv.flux > kMaxFlux || wwv.a > kMaxAp || wwv.k > kMaxK)) {
        problem = "NOAA's bulletin has a value that cannot be right";
    }

    const int64_t nowMs = m_monotonicMs();
    const int64_t unixNow = m_unixSeconds();
    const std::lock_guard lock(m_mutex);
    if (haveWwv) {
        store(m_ap, wwv.a, wwv.a <= kMaxAp, nowMs, unixNow);
        store(m_k, wwv.k, wwv.k <= kMaxK, nowMs, unixNow);
    }
    if (flux > 0) { store(m_f107, flux, flux <= kMaxFlux, nowMs, unixNow); }
    m_problem = problem;
    m_asked = true;
    m_failures = haveWwv ? 0 : m_failures + 1;
    m_dueMs = nowMs + (haveWwv ? kIntervalMs
                               : std::min(kIntervalMs, kFirstRetryMs << std::min(m_failures - 1, 6)));
}

SolarValues SolarClient::values() const
{
    const std::lock_guard lock(m_mutex);
    const int64_t nowMs = m_monotonicMs();
    return {fresh(m_f107, kMaxAgeFlux, nowMs), fresh(m_ap, kMaxAgeA, nowMs),
            fresh(m_k, kMaxAgeK, nowMs), m_problem, m_asked};
}
