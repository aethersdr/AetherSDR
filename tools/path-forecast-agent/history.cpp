#include "history.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr long long kClockSkew = 10 * 60;
constexpr std::uint64_t kMinuteMask = (std::uint64_t{1} << 60) - 1;
constexpr std::array kBands{160, 80, 60, 40, 30, 20, 17, 15, 12, 10, 6};

std::uint32_t crc32(std::string_view s)
{
    std::uint32_t c = ~0u;
    for (unsigned char ch : s) {
        c ^= ch;
        for (int i = 0; i < 8; i++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
    }
    return ~c;
}

char upper(char c) { return c >= 'a' && c <= 'z' ? char(c - 32) : c; }

std::string upper_trimmed(std::string_view s)
{
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    std::string out(s);
    std::ranges::transform(out, out.begin(), upper);
    return out;
}

// Receive-only stations report under free-form names, so this checks the
// characters rather than the shape of a callsign.
std::string normal_call(std::string_view s)
{
    std::string call = upper_trimmed(s);
    if (call.size() < 3 || call.size() > 20) return {};
    bool letters = false;
    for (std::size_t i = 0; i < call.size(); i++) {
        char c = call[i];
        bool letter = c >= 'A' && c <= 'Z';
        if (!letter && !(c >= '0' && c <= '9') && !(i && (c == '/' || c == '_' || c == '-'))) return {};
        letters |= letter;
    }
    return letters ? call : std::string();
}

std::string normal_locator(std::string_view s)
{
    std::string loc = upper_trimmed(s);
    if (loc.size() < 4 || loc.size() > 10 || loc.size() % 2) return {};
    for (std::size_t i = 0; i < loc.size(); i++) {
        bool digits = i / 2 % 2 == 1;
        char last = digits ? '9' : (i < 2 ? 'R' : 'X');
        if (loc[i] < (digits ? '0' : 'A') || loc[i] > last) return {};
    }
    return loc.substr(0, 6);
}

// An odd name is no reason to lose the report, so it only loses its mode.
std::string normal_mode(std::string_view s)
{
    std::string mode = upper_trimmed(s);
    bool ok = mode.size() <= 20 && mode != "-"
        && std::ranges::all_of(mode, [](char c) { return c >= ' ' && c <= '~'; });
    return ok ? mode : std::string();
}

bool merge(ReportValue &into, const ReportValue &from)
{
    ReportValue old = into;
    into.minutes |= from.minutes;
    if (from.snr) into.snr = std::max(into.snr.value_or(*from.snr), *from.snr);
    if (from.locator.size() > into.locator.size()) into.locator = from.locator;
    return into.minutes != old.minutes || into.snr != old.snr || into.locator != old.locator;
}

std::string hex(std::uint64_t v)
{
    char b[20];
    auto r = std::to_chars(b, b + sizeof b, v, 16);
    return {b, r.ptr};
}

std::string finish(std::string line)
{
    char crc[12];
    std::snprintf(crc, sizeof crc, "\t%08x\n", crc32(line));
    return line + crc;
}

std::string row(const ReportKey &k, const ReportValue &v)
{
    return finish("R\t" + std::to_string(k.hour) + '\t' + std::to_string(k.band) + '\t' + k.own + '\t' + k.far
                  + '\t' + (k.mode.empty() ? "-" : k.mode) + '\t' + hex(v.minutes) + '\t'
                  + (v.snr ? std::to_string(*v.snr) : "-") + '\t' + v.locator);
}

std::string row(const CoverageKey &k, std::uint64_t minutes)
{
    return finish("C\t" + std::to_string(k.hour) + '\t' + std::to_string(k.kind) + '\t' + std::to_string(k.band)
                  + '\t' + k.own + '\t' + (k.mode.empty() ? "-" : k.mode) + '\t' + hex(minutes));
}

template <typename T>
bool number(std::string_view s, T &out, int base = 10)
{
    auto r = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

bool write_all(int fd, std::string_view s)
{
    while (!s.empty()) {
        ssize_t n = write(fd, s.data(), s.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        s.remove_prefix(std::size_t(n));
    }
    return true;
}

} // namespace

int band_of(double hz)
{
    struct Edge { int band; double low, high; };
    // 60 m is wider in other countries than the US channels.
    static constexpr Edge kEdges[] = {
        {160, 1.8, 2.0}, {80, 3.5, 4.0}, {60, 5.0, 5.5}, {40, 7.0, 7.3}, {30, 10.1, 10.15}, {20, 14.0, 14.35},
        {17, 18.068, 18.168}, {15, 21.0, 21.45}, {12, 24.89, 24.99}, {10, 28.0, 29.7}, {6, 50.0, 54.0}};
    double mhz = hz / 1e6;
    for (const Edge &e : kEdges)
        if (mhz >= e.low && mhz <= e.high) return e.band;
    return 0;
}

bool History::in_range(long long hour, long long now) const
{
    return hour > 0 && hour <= (now + kClockSkew) / 3600 && hour >= now / 3600 - kDays * 24;
}

bool History::add(const ReportKey &key, const ReportValue &value, long long now)
{
    ReportKey k{key.hour, key.band, normal_call(key.own), normal_call(key.far), normal_mode(key.mode)};
    ReportValue v{normal_locator(value.locator), value.minutes, value.snr};
    if (!in_range(k.hour, now) || std::ranges::find(kBands, k.band) == kBands.end() || k.own.empty()
        || k.far.empty() || k.own == k.far || v.locator.empty() || !v.minutes || (v.minutes & ~kMinuteMask)
        || (v.snr && (*v.snr < -60 || *v.snr > 100)))
        return false;
    auto [it, added] = reports_.try_emplace(k, v);
    if (!added && !merge(it->second, v)) return true;
    changes_++;
    // Only what is new: rows of the file are merged when it is read.
    auto [pending, fresh] = new_reports_.try_emplace(k, v);
    if (!fresh) merge(pending->second, v);
    if (reports_.size() > kMaxReports) {
        reports_.erase(reports_.begin(), std::next(reports_.begin(), kDropReports));
        rewrite_ = true;
    }
    return true;
}

bool History::add(const CoverageKey &key, std::uint64_t minutes, long long now)
{
    CoverageKey k{key.hour, key.kind, key.band, normal_call(key.own), normal_mode(key.mode)};
    if (!in_range(k.hour, now) || k.kind < FeedConnected || k.kind > RadioWatched || k.own.empty() || !minutes
        || (minutes & ~kMinuteMask) || (k.band && std::ranges::find(kBands, k.band) == kBands.end()))
        return false;
    std::uint64_t &have = coverage_[k];
    if ((have | minutes) != have) {
        have |= minutes;
        new_coverage_[k] |= minutes;
    }
    return true;
}

// A row past its time is not damaged, but it has to leave the file.
bool History::past(long long hour, long long now)
{
    if (in_range(hour, now)) return false;
    rewrite_ = true;
    return true;
}

bool History::add_line(std::string_view line, long long now)
{
    std::size_t end = line.rfind('\t');
    std::uint32_t crc = 0;
    if (end == std::string_view::npos || line.size() - end != 9 || !number(line.substr(end + 1), crc, 16)
        || crc != crc32(line.substr(0, end)))
        return false;
    line = line.substr(0, end);
    std::vector<std::string_view> f;
    for (std::size_t at = 0;;) {
        std::size_t tab = line.find('\t', at);
        f.push_back(line.substr(at, tab - at));
        if (tab == std::string_view::npos) break;
        at = tab + 1;
    }
    std::uint64_t minutes = 0;
    if (f[0] == "R" && f.size() == 9) {
        ReportKey k;
        ReportValue v;
        int snr = 0;
        if (!number(f[1], k.hour) || !number(f[2], k.band) || !number(f[6], v.minutes, 16)
            || (f[7] != "-" && !number(f[7], snr)))
            return false;
        k.own = f[3];
        k.far = f[4];
        k.mode = f[5];
        if (f[7] != "-") v.snr = snr;
        v.locator = f[8];
        return add(k, v, now) || past(k.hour, now);
    }
    if (f[0] == "C" && f.size() == 7) {
        CoverageKey k;
        if (!number(f[1], k.hour) || !number(f[2], k.kind) || !number(f[3], k.band) || !number(f[6], minutes, 16))
            return false;
        k.own = f[4];
        k.mode = f[5];
        return add(k, minutes, now) || past(k.hour, now);
    }
    return false;
}

void History::load(long long now)
{
    FILE *f = std::fopen(path_.c_str(), "re");
    if (!f) {
        unreadable_ = save_failed_ = errno != ENOENT;
        return;
    }
    char *line = nullptr;
    std::size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) {
        bool whole = line[n - 1] == '\n';
        if (!whole) rewrite_ = true;  // or the next row would continue this one
        if (!add_line({line, std::size_t(n - whole)}, now)) damaged_++;
    }
    unreadable_ = save_failed_ = std::ferror(f) != 0;
    std::free(line);
    std::fclose(f);
    new_reports_.clear();
    new_coverage_.clear();
}

void History::prune(long long now)
{
    long long first = now / 3600 - kDays * 24;
    changes_++;
    std::erase_if(reports_, [first](const auto &r) { return r.first.hour < first; });
    std::erase_if(coverage_, [first](const auto &c) { return c.first.hour < first; });
    std::erase_if(new_reports_, [first](const auto &r) { return r.first.hour < first; });
    std::erase_if(new_coverage_, [first](const auto &c) { return c.first.hour < first; });
}

std::string History::text() const
{
    std::string out;
    for (const auto &[k, v] : reports_) out += row(k, v);
    for (const auto &[k, v] : coverage_) out += row(k, v);
    return out;
}

bool History::rewrite()
{
    std::string tmp = path_ + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    // Synced before the rename: a radio can lose power at any moment.
    bool ok = write_all(fd, text()) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path_.c_str())) {
        unlink(tmp.c_str());
        return false;
    }
    int dir = open(path_.substr(0, path_.rfind('/') + 1).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) {
        fsync(dir);
        close(dir);
    }
    return true;
}

bool History::save(long long now)
{
    if (unreadable_) return false;
    long long day = now / 86400;
    if (rewrite_ || (rewritten_day_ && day != rewritten_day_)) {
        prune(now);
        save_failed_ = !rewrite();
        if (save_failed_) return false;
        rewrite_ = false;
    } else if (!new_reports_.empty() || !new_coverage_.empty()) {
        std::string rows;
        for (const auto &[k, v] : new_reports_) rows += row(k, v);
        for (const auto &[k, v] : new_coverage_) rows += row(k, v);
        int fd = open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        struct stat before {};
        bool ok = fd >= 0 && fstat(fd, &before) == 0;
        if (ok && !(write_all(fd, rows) && fsync(fd) == 0)) {
            ok = false;
            // Half a row would spoil the next one.
            if (ftruncate(fd, before.st_size)) rewrite_ = true;
        }
        if (fd >= 0) close(fd);
        save_failed_ = !ok;
        if (!ok) return false;
    }
    rewritten_day_ = day;
    new_reports_.clear();
    new_coverage_.clear();
    return true;
}

bool History::clear()
{
    if (unlink(path_.c_str()) && errno != ENOENT) return false;
    unlink((path_ + ".tmp").c_str());
    int dir = open(path_.substr(0, path_.rfind('/') + 1).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) {
        fsync(dir);
        close(dir);
    }
    reports_.clear();
    new_reports_.clear();
    coverage_.clear();
    new_coverage_.clear();
    changes_++;
    damaged_ = 0;
    save_failed_ = unreadable_ = rewrite_ = false;
    return true;
}
