#include "forecast.h"

#include "core/MaidenheadLocator.h"
#include "core/PathForecast.h"

#include <algorithm>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace forecast {

using AetherSDR::MaidenheadLocator;
using AetherSDR::PathForecast;
using AetherSDR::PathForecastArea;
using AetherSDR::PathForecastGrid;
using AetherSDR::PathForecastHistory;
using AetherSDR::PathForecastModel;
using AetherSDR::PathForecastValue;

static_assert(kBands == PathForecast::kBandMeters);
static_assert(kLastLead == PathForecast::kMaxLeadHours);
static_assert(kHistoryHours == PathForecastHistory::kHours);

struct Weights {
    std::shared_ptr<const PathForecastModel> model;
};

struct Forecast::Data {
    Station station;
    int receivers = 0;
    std::shared_ptr<const PathForecast> engine;
    std::shared_ptr<const PathForecastGrid> grid;
};

namespace {

void setError(std::string *error, const std::string &reason)
{
    if (error) {
        *error = reason;
    }
}

} // namespace

// The rule of PathForecastConditions::from. tests/path_forecast_agent_test.cpp
// compares the two.
Solar solarFrom(int flux, int dailyFlux, int aIndex, double kIndex)
{
    // Kp in thirds to ap, as published by GFZ Potsdam.
    static constexpr std::array<int, 28> kApOfKpThirds{
        0,  2,  3,  4,  5,  6,  7,  9,  12,  15,  18,  22,  27,  32,
        39, 48, 56, 67, 80, 94, 111, 132, 154, 179, 207, 236, 300, 400};
    Solar found;
    const int known = flux > 0 ? flux : dailyFlux;
    if (known > 0 && known <= 1000) {
        found.f107 = known;
        found.f107Known = true;
    }
    if (aIndex >= 0 && aIndex <= 400) {
        found.dailyAp = aIndex;
        found.dailyApKnown = true;
    }
    if (kIndex >= 0.0 && kIndex <= 9.0) {
        found.latestK = kIndex;
        found.ap3h = kApOfKpThirds[static_cast<std::size_t>(std::lround(kIndex * 3.0))];
    }
    return found;
}

bool locate(const std::string &locator, double &lat, double &lon)
{
    const bool ascii = std::ranges::all_of(locator, [](char c) { return c > 0 && c <= '~'; });
    return ascii && MaidenheadLocator::toLatLon(QString::fromLatin1(locator.c_str()), lat, lon);
}

std::shared_ptr<const Weights> readWeights(const void *bytes, std::size_t size,
                                           std::string *error)
{
    QString reason;
    auto model = PathForecastModel::fromBytes(
        QByteArray(static_cast<const char *>(bytes), static_cast<qsizetype>(size)), &reason);
    if (!model) {
        setError(error, reason.toStdString());
        return nullptr;
    }
    return std::make_shared<const Weights>(Weights{std::move(model)});
}

// The rule of PathReportStore::forecastHistory, compared in the same test.
PathForecastHistory historyFrom(const std::vector<Rec> &records, double ownLat, double ownLon,
                                long long issueHour)
{
    std::vector<const Rec *> used;
    for (const Rec &rec : records) {
        if (PathForecast::bandIndex(rec.band) >= 0 && rec.hour < issueHour
            && rec.hour >= issueHour - kHistoryHours) {
            used.push_back(&rec);
        }
    }
    // The engine adds in this order, and a sum of doubles depends on it.
    std::ranges::stable_sort(used, {}, [](const Rec *rec) {
        return std::tuple<int, long long, const std::string &>(PathForecast::bandIndex(rec->band),
                                                               rec->hour, rec->far);
    });

    struct Known {
        const Rec *place;  // the longest locator, then the latest
        int kept = -1;
    };
    std::vector<Known> known;
    std::unordered_map<std::string, int> indexOf;
    std::vector<PathForecastHistory::AirHour> airHours;
    std::vector<PathForecastHistory::Report> reports;
    for (const Rec *rec : used) {
        if (airHours.empty() || airHours.back().bandMeters != rec->band
            || airHours.back().hour != rec->hour) {
            airHours.push_back({rec->band, rec->hour, 0});
        }
        const auto [it, isNew] = indexOf.try_emplace(rec->far, static_cast<int>(known.size()));
        const int index = it->second;
        if (isNew) {
            known.push_back({rec});
        } else if (const Rec *place = known[index].place;
                   rec->locator.size() > place->locator.size()
                   || (rec->locator.size() == place->locator.size() && rec->hour > place->hour)) {
            known[index].place = rec;
        }
        const std::optional<double> snrDb =
            rec->hasSnr ? std::optional<double>(rec->snr) : std::nullopt;
        // The model knows no modes: several count as one report.
        if (!reports.empty() && reports.back().receiver == index
            && reports.back().bandMeters == rec->band && reports.back().hour == rec->hour) {
            reports.back().snrDb = std::max(reports.back().snrDb, snrDb);
            continue;
        }
        ++airHours.back().listeners;
        reports.push_back({index, rec->band, rec->hour, snrDb});
    }

    PathForecastHistory history;
    for (Known &station : known) {
        PathForecastHistory::Receiver receiver;
        if (locate(station.place->locator, receiver.lat, receiver.lon)
            && PathForecastHistory::distanceKm(ownLat, ownLon, receiver.lat, receiver.lon)
                > PathForecastHistory::kMinDistanceKm) {
            station.kept = static_cast<int>(history.receivers.size());
            receiver.id = QString::fromLatin1(station.place->far.c_str());
            history.receivers.append(receiver);
        }
    }
    history.airHours.reserve(static_cast<qsizetype>(airHours.size()));
    for (const PathForecastHistory::AirHour &air : airHours) {
        history.airHours.append(air);
    }
    history.reports.reserve(static_cast<qsizetype>(reports.size()));
    for (PathForecastHistory::Report &report : reports) {
        report.receiver = known[report.receiver].kept;
        if (report.receiver >= 0) {
            history.reports.append(report);
        }
    }
    return history;
}

Forecast::Forecast(std::unique_ptr<const Data> data) : m_data(std::move(data)) {}
Forecast::~Forecast() = default;

std::shared_ptr<const Forecast> Forecast::prepare(std::shared_ptr<const Weights> weights,
                                                  const Station &station,
                                                  const std::vector<Rec> &records,
                                                  long long issueHour, const Solar &solar,
                                                  const std::atomic_bool *cancel,
                                                  std::string *error)
{
    if (!weights) {
        setError(error, "no weights");
        return nullptr;
    }
    auto data = std::make_unique<Data>();
    data->station = station;
    {
        const PathForecastHistory history =
            historyFrom(records, station.lat, station.lon, issueHour);
        data->receivers = static_cast<int>(history.receivers.size());
        QString reason;
        data->engine = PathForecast::prepare(
            weights->model, {station.lat, station.lon, station.powerDbm}, history, issueHour,
            {solar.f107, solar.dailyAp, solar.ap3h}, cancel, &reason);
        if (!data->engine) {
            setError(error, reason.toStdString());
            return nullptr;
        }
    }
    data->grid = PathForecastGrid::prepare(data->engine, kColumns, kRows, cancel);
    if (!data->grid) {
        setError(error, "canceled");  // nothing else can stop a grid of this size
        return nullptr;
    }
    return std::shared_ptr<const Forecast>(new Forecast(std::move(data)));
}

long long Forecast::issueHour() const { return m_data->engine->issueHour(); }
int Forecast::receivers() const { return m_data->receivers; }

std::vector<float> Forecast::map(int band, long long hour, const std::atomic_bool *cancel) const
{
    std::vector<float> chances;
    for (const PathForecastValue &value : m_data->grid->values(band, hour, cancel)) {
        chances.push_back(value.chance);
    }
    return chances;
}

Place Forecast::place(double lat, double lon, const std::atomic_bool *cancel) const
{
    Place found;
    if (!(std::abs(lat) <= 90.0 && std::abs(lon) <= 180.0)) {  // also NaN
        return found;
    }
    found.distanceKm =
        PathForecastHistory::distanceKm(m_data->station.lat, m_data->station.lon, lat, lon);
    if (found.distanceKm <= PathForecastHistory::kMinDistanceKm) {
        found.valid = true;
        found.tooClose = true;
        return found;
    }
    const PathForecastArea area =
        m_data->engine->areaTable(lat, lon, firstHour(), kPlaceHours, cancel);
    if (area.values.size() != static_cast<qsizetype>(kBands.size()) * kPlaceHours) {
        return found;
    }
    found.valid = true;
    found.receivers = area.receivers;
    for (std::size_t band = 0; band < kBands.size(); ++band) {
        for (int hour = 0; hour < kPlaceHours; ++hour) {
            found.chance[band][static_cast<std::size_t>(hour)] =
                area.values[static_cast<qsizetype>(band) * kPlaceHours + hour].chance;
        }
    }
    return found;
}

} // namespace forecast
