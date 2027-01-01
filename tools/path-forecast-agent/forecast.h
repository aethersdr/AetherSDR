// The path forecast for the agent, without any Qt name. Runs the engine of
// src/core/PathForecast*.cpp. Hours are whole hours since the Unix epoch.
#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace forecast {

inline constexpr std::array<int, 9> kBands{80, 60, 40, 30, 20, 17, 15, 12, 10};
inline constexpr int kColumns = 90;
inline constexpr int kRows = 36;
inline constexpr int kPlaceHours = 24;
inline constexpr int kLastLead = 48;          // hours after the issue hour
inline constexpr int kHistoryHours = 28 * 24;  // used before the issue hour

// A report of the operator by a far station in one hour, one band and one mode.
struct Rec {
    long long hour = 0;
    int band = 0;  // meters
    // As the history keeps them: checked, and in capitals.
    std::string far, locator;
    int snr = 0;  // the best of the hour, if hasSnr
    bool hasSnr = false;
};

// The values the forecast runs on, and which of them were really known.
struct Solar {
    double f107 = 100.0;
    double dailyAp = 7.0;
    double ap3h = 6.0;
    bool f107Known = false;
    bool dailyApKnown = false;
    double latestK = -1.0;  // negative: unknown
};
// Quiet values for what is unknown (negative) or out of range. `flux` is WWV's;
// `dailyFlux`, from the daily indices, is used without it. `aIndex` is WWV's, of
// the day before, and `kIndex` the last 3-hour K.
Solar solarFrom(int flux, int dailyFlux, int aIndex, double kIndex);

// The center of a locator of 4 or 6 characters, in any case. False if invalid.
bool locate(const std::string &locator, double &lat, double &lon);

struct Station {
    double lat = 0.0;
    double lon = 0.0;
    double powerDbm = 23.0;
};

struct Weights;  // immutable, for any number of forecasts
// Copies what it needs of the file. nullptr with a reason if it is damaged. The
// file has no checksum of its own: check its hash first.
std::shared_ptr<const Weights> readWeights(const void *bytes, std::size_t size,
                                           std::string *error);

struct Place {
    bool valid = false;  // false: canceled, or no such place
    bool tooClose = false;  // outside what the forecast knows: no chances
    int receivers = 0;   // of the history within 500 km
    double distanceKm = 0.0;
    std::array<std::array<float, kPlaceHours>, kBands.size()> chance{};  // 0-1, by kBands
};

// The forecast at one issue hour, for the whole map. Immutable: any thread may
// ask it. Every call stops early once `cancel` is true.
class Forecast {
public:
    // Takes several seconds on a radio, and map() and place() up to a few: call
    // them from a worker. `records` are the reports of the operator's
    // present callsign only. Any order will do, except that the modes of one
    // station, band and hour must come sorted by name. Those out of time or on
    // other bands are left out here. nullptr with a reason, which is "canceled"
    // after a cancel.
    static std::shared_ptr<const Forecast> prepare(std::shared_ptr<const Weights> weights,
                                                   const Station &station,
                                                   const std::vector<Rec> &records,
                                                   long long issueHour, const Solar &solar,
                                                   const std::atomic_bool *cancel,
                                                   std::string *error);
    ~Forecast();

    long long issueHour() const;
    long long firstHour() const { return issueHour() + 1; }  // of a place
    int receivers() const;  // of the history, farther than 500 km

    // Chances of 0-1, kRows rows from north to south, west to east from 180 W.
    // Empty if canceled, on another band, or outside issueHour to + kLastLead.
    std::vector<float> map(int band, long long hour,
                           const std::atomic_bool *cancel = nullptr) const;
    Place place(double lat, double lon, const std::atomic_bool *cancel = nullptr) const;

private:
    struct Data;
    explicit Forecast(std::unique_ptr<const Data> data);
    std::unique_ptr<const Data> m_data;
};

inline int wholePercent(float chance) { return static_cast<int>(std::lround(chance * 100.0)); }
inline double tenthPercent(float chance) { return std::round(chance * 1000.0) / 10.0; }

} // namespace forecast
