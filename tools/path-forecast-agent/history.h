// The saved history of who reported the operator's signal, and of the minutes
// in which a report could have come in. The rules are those of AetherSDR's
// PathReportStore; the file format is in README.md. Not thread-safe.
#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

struct ReportKey {
    long long hour = 0;
    int band = 0;
    std::string own, far, mode;
    auto operator<=>(const ReportKey &) const = default;
};
struct ReportValue {
    std::string locator;
    std::uint64_t minutes = 0;  // bit n: minute n of the hour
    std::optional<int> snr;     // the best
};

enum CoverageKind { FeedConnected = 0, Transmitted = 1, RadioWatched = 2 };
struct CoverageKey {
    long long hour = 0;
    int kind = 0;
    int band = 0;  // of a transmission; 0 if unknown
    std::string own, mode;
    auto operator<=>(const CoverageKey &) const = default;
};

int band_of(double hz);  // meters, 160 to 6; 0 for anything else

class History {
public:
    static constexpr int kDays = 30;
    static constexpr std::size_t kMaxReports = 200'000;
    // Dropped at once when there are more: each time costs a rewrite of the file.
    static constexpr std::size_t kDropReports = 10'000;

    explicit History(std::string path) : path_(std::move(path)) {}

    // Adds what is saved. A file that cannot be read is never overwritten.
    void load(long long now);
    // False for a report that is out of range or not valid.
    bool add(const ReportKey &key, const ReportValue &value, long long now);
    bool add(const CoverageKey &key, std::uint64_t minutes, long long now);
    // One line of the file format, without its end. False if it is damaged. A row
    // past its time is not kept, and the next save() rewrites the file without it.
    bool add_line(std::string_view line, long long now);
    // Appends what is new; rewrites the file about once a day to drop old rows.
    bool save(long long now);
    bool clear();
    std::string text() const;  // the whole history in the file format

    const std::map<ReportKey, ReportValue> &reports() const { return reports_; }
    const std::map<CoverageKey, std::uint64_t> &coverage() const { return coverage_; }
    unsigned long long changes() const { return changes_; }  // goes up with each
    int damaged_lines() const { return damaged_; }
    bool save_failed() const { return save_failed_; }

private:
    bool in_range(long long hour, long long now) const;
    bool past(long long hour, long long now);
    void prune(long long now);
    bool rewrite();

    std::string path_;
    std::map<ReportKey, ReportValue> reports_, new_reports_;
    std::map<CoverageKey, std::uint64_t> coverage_, new_coverage_;
    unsigned long long changes_ = 0;
    int damaged_ = 0;
    bool save_failed_ = false;
    bool unreadable_ = false;
    bool rewrite_ = false;
    long long rewritten_day_ = 0;
};
