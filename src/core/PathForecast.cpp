#include "PathForecast.h"

#include <QHash>

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>
#include <numbers>
#include <set>
#include <utility>

namespace AetherSDR {

using namespace PathForecastInput;

namespace {

constexpr double kRad = std::numbers::pi / 180.0;
constexpr double kEarthRadiusKm = 6371.0;
constexpr double kPoleLat = 80.8 * kRad;  // geomagnetic dipole pole, epoch 2025
constexpr double kPoleLon = -72.8 * kRad;
constexpr std::array<double, 7> kFractions{0.0, 0.17, 0.33, 0.5, 0.67, 0.83, 1.0};

// In kBandMeters order.
constexpr std::array<double, PathForecast::kBandCount> kMegahertz{
    3.57, 5.29, 7.04, 10.14, 14.10, 18.11, 21.10, 24.93, 28.13};
constexpr std::array<int, PathForecast::kBandCount> kBandKeys{3, 5, 7, 10, 14, 18, 21, 24, 28};

constexpr double kSecondsPerHour = 3600.0;
constexpr int kHoursPerWeek = 168;
constexpr int kSmoothReach = 3;  // hours of day on either side
constexpr qint64 kNever = -1'000'000;  // the hour of something that never happened
constexpr double kNeighborKm = 700.0;
constexpr int kMaxGridSide = 360;
constexpr qint64 kMaxHour = 10'000'000;  // keeps hour arithmetic exact in a double

bool isCanceled(const std::atomic_bool* cancel)
{
    return cancel && cancel->load(std::memory_order_relaxed);
}

double logistic(double z)
{
    return 1.0 / (1.0 + std::exp(-z));
}

double logit(double p)
{
    const double clipped = std::clamp(p, 1e-4, 1 - 1e-4);
    return std::log(clipped / (1 - clipped));
}

double logRatio(double observed, double expected, double k)
{
    return std::log((observed + k) / (expected + k));
}

// Halves with every hour of day away from the target.
double slotWeight(int offset)
{
    return 1.0 / (1 << std::abs(offset));
}

template <typename T>
double smoothAt(const std::array<T, 24>& hours, int hourOfDay)
{
    double sum = 0.0;
    for (int o = -kSmoothReach; o <= kSmoothReach; ++o) {
        sum += slotWeight(o) * hours[(hourOfDay - o + 24) % 24];
    }
    return sum;
}

template <typename Table>
Table smoothed(const Table& table)
{
    Table out{};
    for (size_t b = 0; b < table.size(); ++b) {
        for (int h = 0; h < 24; ++h) {
            out[b][h] = smoothAt(table[b], h);
        }
    }
    return out;
}

// Days count half as much for every week they are old.
double dayWeight(int daysAgo)
{
    static const std::array<double, 32> weights = [] {
        std::array<double, 32> w{};
        for (size_t d = 0; d < w.size(); ++d) {
            w[d] = std::pow(0.5, static_cast<double>(d) / 7.0);
        }
        return w;
    }();
    return weights[daysAgo];
}

double weighDays(quint32 days, double weight)
{
    double sum = 0.0;
    for (; days != 0; days &= days - 1) {
        sum += dayWeight(std::countr_zero(days)) * weight;
    }
    return sum;
}

} // namespace

int PathForecast::bandIndex(int bandMeters)
{
    const auto it = std::ranges::find(kBandMeters, bandMeters);
    return it == kBandMeters.end()
        ? -1
        : static_cast<int>(std::distance(kBandMeters.begin(), it));
}

PathForecast::Vec PathForecast::unitVector(double lat, double lon)
{
    return {std::cos(lat) * std::cos(lon), std::cos(lat) * std::sin(lon), std::sin(lat)};
}

bool PathForecast::validPlace(double lat, double lon)
{
    return std::abs(lat) <= 90.0 && std::abs(lon) <= 180.0;  // false for NaN
}

static double dot(const auto& a, const auto& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

PathForecast::HourContext PathForecast::hourContext(qint64 hour)
{
    // Direction of the point on Earth with the sun overhead.
    const auto sunVector = [](double epoch) {
        const double d = epoch / 86400.0 - 10957.5;
        const double g = (357.529 + 0.98560028 * d) * kRad;
        const double q = 280.459 + 0.98564736 * d;
        const double l = (q + 1.915 * std::sin(g) + 0.020 * std::sin(2 * g)) * kRad;
        const double e = (23.439 - 3.6e-7 * d) * kRad;
        const double ra = std::atan2(std::cos(e) * std::sin(l), std::cos(l));
        const double gmst = (18.697374558 + 24.06570982441908 * d) * 15 * kRad;
        double angle = std::fmod(gmst - ra, 2 * std::numbers::pi);
        if (angle < 0.0) {
            angle += 2 * std::numbers::pi;
        }
        return unitVector(std::asin(std::sin(e) * std::sin(l)), -angle);
    };
    const double t = static_cast<double>(hour) * kSecondsPerHour + 1800.0;  // mid-hour
    const double phase =
        2 * std::numbers::pi * std::fmod(t / 86400.0, 365.2425) / 365.2425;
    return {hour, sunVector(t), sunVector(t - 3 * kSecondsPerHour),
            sunVector(t + kSecondsPerHour), sunVector(t + 3 * kSecondsPerHour),
            std::sin(phase), std::cos(phase)};
}

void PathForecast::fillPathInputs(Row& row, const Vec& b, int band, const HourContext& hour,
                                  const PathForecastSolar& solar) const
{
    static const Vec pole = unitVector(kPoleLat, kPoleLon);
    const auto put = [&row](Index input, double value) {
        row[input] = static_cast<float>(value);
    };
    const Vec& a = m_position;
    const double w = std::acos(std::clamp(dot(a, b), -1.0, 1.0));
    const double s = std::max(std::sin(w), 1e-6);

    std::array<double, kFractions.size()> el{};  // sine of the sun's elevation
    std::array<double, kFractions.size()> ml{};  // geomagnetic latitude
    Vec mid;
    double sum = 0.0;
    int lit = 0;
    for (size_t i = 0; i < kFractions.size(); ++i) {
        const double u = std::sin((1 - kFractions[i]) * w) / s;
        const double v = std::sin(kFractions[i] * w) / s;
        const Vec p{u * a.x + v * b.x, u * a.y + v * b.y, u * a.z + v * b.z};
        el[i] = dot(p, hour.sunNow);
        ml[i] = std::abs(std::asin(std::clamp(dot(p, pole), -1.0, 1.0))) / kRad;
        sum += el[i];
        lit += el[i] > -0.1 ? 1 : 0;
        if (i == 3) {
            mid = p;
        }
    }

    const double distance = w * kEarthRadiusKm;
    put(Freq, kMegahertz[band]);
    put(Dist, distance);
    put(Hops, std::ceil(distance / 3000.0));
    put(ElTx, el[0]);
    put(ElRx, el[6]);
    put(ElMid, el[3]);
    put(ElA, el[1]);
    put(ElB, el[5]);
    put(ElMin, *std::ranges::min_element(el));
    put(ElMax, *std::ranges::max_element(el));
    put(ElMean, sum / static_cast<double>(el.size()));
    put(DayFrac, lit / static_cast<double>(el.size()));
    put(ElMid3, dot(mid, hour.sun3hAgo));
    put(ElMid1, dot(mid, hour.sunIn1h));
    put(ElTx3, dot(a, hour.sun3hAgo));
    put(ElRx3, dot(b, hour.sun3hAgo));
    put(MlMax, *std::ranges::max_element(ml));
    put(MlMid, ml[3]);
    put(MlTx, ml[0]);
    put(MlRx, ml[6]);
    const double midLat = std::asin(std::clamp(mid.z, -1.0, 1.0)) / kRad;
    put(MidLat, midLat);
    put(SSin, hour.seasonSin);
    put(SCos, hour.seasonCos);
    put(Hemi, hour.seasonCos * (midLat > 0.0 ? 1.0 : (midLat < 0.0 ? -1.0 : 0.0)));

    const double ownLat = m_station.lat * kRad;
    const double cosLat = std::max(std::cos(ownLat), 1e-6);
    const double east = (a.x * b.y - a.y * b.x) / cosLat;
    const double north =
        b.z * std::cos(ownLat) - std::sin(ownLat) * ((a.x * b.x + a.y * b.y) / cosLat);
    const double r = std::hypot(east, north) + 1e-9;
    put(AzE, east / r);
    put(AzN, north / r);
    put(F107, solar.f107);
    put(Ap24, solar.dailyAp);
    put(Ap3, solar.ap3h);
    put(Power, m_station.powerDbm);
}

// Expected log(1 + stations reporting the operator) in an hour on the air.
double PathForecast::reach(int band, const HourContext& hour) const
{
    std::array<float, ReachCount> row{};
    const auto put = [&row](ReachIndex input, double value) {
        row[input] = static_cast<float>(value);
    };
    put(SunSine, dot(m_position, hour.sunNow));
    put(SunSineMinus3h, dot(m_position, hour.sun3hAgo));
    put(SunSinePlus3h, dot(m_position, hour.sunIn3h));
    put(ReachLat, m_station.lat);
    put(ReachLon, m_station.lon);
    put(ReachFreqKey, kBandKeys[band]);
    put(ReachPower, m_station.powerDbm);
    put(ReachF107, m_tableSolar.f107);
    put(ReachAp24, m_tableSolar.dailyAp);
    put(ReachSSin, hour.seasonSin);
    put(ReachSCos, hour.seasonCos);
    return m_model->score(PathForecastModel::Reach, row.data());
}

// A value every 3 hours of day, linear in between.
static double betweenTableHours(const std::array<double, 8>& values, int hourOfDay)
{
    const int i = hourOfDay / 3;
    const double w = (hourOfDay % 3) / 3.0;
    return values[i] * (1 - w) + values[(i + 1) % 8] * w;
}

PathForecast::Target PathForecast::makeTarget(double lat, double lon, int receiver) const
{
    Target target;
    target.lat = lat;
    target.lon = lon;
    target.position = unitVector(lat * kRad, lon * kRad);
    target.receiver = receiver;
    const Receiver* past = receiver >= 0 ? &m_receivers[receiver] : nullptr;
    Row row{};
    for (int b = 0; b < kBandCount; ++b) {
        if (!m_onBand[b]) {
            continue;  // every use is multiplied by hours on the air
        }
        std::array<double, 8> table{};
        for (size_t i = 0; i < table.size(); ++i) {
            fillPathInputs(row, target.position, b, m_tableHours[i], m_tableSolar);
            table[i] = logistic(m_model->score(PathForecastModel::Chance, row.data()));
        }
        for (int h = 0; h < kDayHours; ++h) {
            target.chance[b][h] = static_cast<float>(betweenTableHours(table, h));
            const double chance = target.chance[b][h];
            for (int w = 0; w < WeightingCount; ++w) {
                target.expected[w][b] += m_air[w][b][h] * chance;
            }
            const double reports = past ? past->smoothReports[Flat][b][h] : 0.0;
            const double usual = (reports + .5 * chance) / (m_smoothAir[Flat][b][h] + .5);
            for (int w = 0; w < kWindowCount; ++w) {
                target.windowExpected[w][b] += m_windowAir[w][b][h] * usual;
            }
        }
    }
    return target;
}

void PathForecast::addNeighbors(Target& target) const
{
    // No cutoff for far receivers: the trained model tells a tiny sum from none.
    for (size_t i = 0; i < m_neighbors.size(); ++i) {
        const Neighbor& neighbor = m_neighbors[i];
        if (static_cast<int>(i) == target.receiver) {
            continue;
        }
        const double cosine = std::clamp(dot(target.position, neighbor.position), -1.0, 1.0);
        const double z = std::acos(cosine) * kEarthRadiusKm / kNeighborKm;
        const double weight = std::exp(-.5 * (z * z));
        for (int w = 0; w < kWindowCount; ++w) {
            for (int b = 0; b < kBandCount; ++b) {
                target.nearReports[w][b] += weight * neighbor.reports[w][b];
                target.nearExpected[w][b] += weight * neighbor.expected[w][b];
            }
        }
    }
}

bool PathForecast::readHistory(const PathForecastHistory& history,
                               const std::atomic_bool* cancel, QString* error)
{
    const auto fail = [error](const char* reason) {
        if (error) {
            *error = QString::fromLatin1(reason);
        }
        return false;
    };
    const auto inWindow = [this](qint64 hour) {
        return hour < m_issueHour && hour >= m_issueHour - PathForecastHistory::kHours;
    };

    m_lastAir.fill(kNever);
    std::set<qint64> airHours;
    std::vector<const PathForecastHistory::AirHour*> onAir;
    for (const PathForecastHistory::AirHour& air : history.airHours) {
        const int b = bandIndex(air.bandMeters);
        if (b < 0 || air.listeners < 1) {
            return fail("invalid hour on the air");
        }
        if (!inWindow(air.hour)) {
            continue;
        }
        const int h = static_cast<int>(air.hour % kDayHours);
        const qint64 age = m_issueHour - air.hour;
        const quint32 day = quint32{1} << ((age - 1) / kDayHours);
        if (m_airDays[b][h] & day) {
            return fail("repeated hour on the air");
        }
        m_airDays[b][h] |= day;
        m_air[Flat][b][h] += 1.0;
        m_air[Recent][b][h] += std::pow(0.5, static_cast<double>(age) / 72.0);
        for (int w = 0; w < kWindowCount; ++w) {
            m_windowAir[w][b][h] += age <= kWindowHours[w] ? 1.0 : 0.0;
        }
        m_onBand[b] = true;
        m_airHours[b] += 1.0;
        m_lastAir[b] = std::max(m_lastAir[b], air.hour);
        airHours.insert(air.hour);
        onAir.push_back(&air);
    }
    m_distinctAirHours = static_cast<int>(airHours.size());
    m_spanDays = airHours.empty()
        ? 0.0
        : static_cast<double>(m_issueHour - *airHours.begin()) / kDayHours;
    quint32 anyDays = 0;
    for (int b = 0; b < kBandCount; ++b) {
        quint32 days = 0;
        for (const quint32 hourDays : m_airDays[b]) {
            days |= hourDays;
        }
        m_airBandDays[b] = std::popcount(days);
        anyDays |= days;
    }
    m_airDayCount = std::popcount(anyDays);
    for (int w = 0; w < WeightingCount; ++w) {
        m_smoothAir[w] = smoothed(m_air[w]);
    }

    // Reports, first as plain sums in the slots.
    std::vector<int> indexOf(history.receivers.size(), -1);
    std::vector<const PathForecastHistory::Report*> signalReports;
    for (const PathForecastHistory::Report& report : history.reports) {
        const int b = bandIndex(report.bandMeters);
        if (b < 0 || report.receiver < 0 || report.receiver >= history.receivers.size()
            || (report.snrDb && !(std::abs(*report.snrDb) <= 200.0))) {
            return fail("invalid report");
        }
        if (!inWindow(report.hour)) {
            continue;
        }
        const int h = static_cast<int>(report.hour % kDayHours);
        const qint64 age = m_issueHour - report.hour;
        const quint32 day = quint32{1} << ((age - 1) / kDayHours);
        if (!(m_airDays[b][h] & day)) {
            return fail("report outside the hours on the air");
        }
        int& index = indexOf[report.receiver];
        if (index < 0) {
            index = static_cast<int>(m_receivers.size());
            m_receivers.emplace_back().lastHour.fill(kNever);
            m_receiverIds.append(history.receivers[report.receiver].id);
        }
        Receiver& receiver = m_receivers[index];
        if (receiver.days[b][h] & day) {
            return fail("repeated report");
        }
        receiver.days[b][h] |= day;
        receiver.bandDays[b] |= day;
        receiver.anyDays |= day;
        receiver.lastHour[b] = std::max(receiver.lastHour[b], report.hour);
        receiver.smoothReports[Flat][b][h] += 1.0;
        receiver.smoothReports[Recent][b][h] += std::pow(0.5, static_cast<double>(age) / 72.0);
        for (int w = 0; w < kWindowCount; ++w) {
            receiver.windowReports[w][b] += age <= kWindowHours[w] ? 1.0 : 0.0;
        }
        if (report.snrDb) {
            signalReports.push_back(&report);
        }
    }
    for (Receiver& receiver : m_receivers) {
        for (int w = 0; w < WeightingCount; ++w) {
            for (int b = 0; b < kBandCount; ++b) {
                for (const double slot : receiver.smoothReports[w][b]) {
                    receiver.reports[w][b] += slot;
                }
            }
            receiver.smoothReports[w] = smoothed(receiver.smoothReports[w]);
        }
    }

    // Climatology of every receiver heard from, and the station's ratios to it.
    m_heard.resize(m_receivers.size());
    for (size_t i = 0; i < indexOf.size(); ++i) {
        const PathForecastHistory::Receiver& place = history.receivers[i];
        if (!validPlace(place.lat, place.lon)) {
            return fail("invalid receiver location");
        }
        if (indexOf[i] < 0) {
            continue;
        }
        if (isCanceled(cancel)) {
            return fail("canceled");
        }
        m_heard[indexOf[i]] = makeTarget(place.lat, place.lon, indexOf[i]);
    }
    m_neighbors.reserve(m_heard.size());
    for (size_t i = 0; i < m_heard.size(); ++i) {
        m_neighbors.push_back({m_heard[i].position, m_receivers[i].windowReports,
                               m_heard[i].windowExpected});
    }
    for (int w = 0; w < WeightingCount; ++w) {
        double allReports = 0.0;
        double allExpected = 0.0;
        for (int b = 0; b < kBandCount; ++b) {
            double reports = 0.0;
            double expected = 0.0;
            for (size_t i = 0; i < m_heard.size(); ++i) {
                reports += m_receivers[i].reports[w][b];
                expected += m_heard[i].expected[w][b];
            }
            m_bandRatio[w][b] = logRatio(reports, expected, 3);
            allReports += reports;
            allExpected += expected;
        }
        m_allRatio[w] = logRatio(allReports, allExpected, 3);
    }
    for (int w = 0; w < kWindowCount; ++w) {
        double allReports = 0.0;
        double allExpected = 0.0;
        for (int b = 0; b < kBandCount; ++b) {
            double reports = 0.0;
            double expected = 0.0;
            for (size_t i = 0; i < m_heard.size(); ++i) {
                reports += m_receivers[i].windowReports[w][b];
                expected += m_heard[i].windowExpected[w][b];
            }
            m_windowBandRatio[w][b] = logRatio(reports, expected, 2);
            allReports += reports;
            allExpected += expected;
        }
        m_windowAllRatio[w] = logRatio(allReports, allExpected, 3);
    }

    // Signal against the climatology, shrunk from station to band to path.
    std::vector<double> offsets;
    offsets.reserve(signalReports.size());
    std::vector<std::array<std::optional<std::array<double, 8>>, kBandCount>> signalTables(
        m_receivers.size());
    double offsetSum = 0.0;
    std::array<double, kBandCount> bandSum{};
    for (const PathForecastHistory::Report* report : signalReports) {
        if (isCanceled(cancel)) {
            return fail("canceled");
        }
        const int b = bandIndex(report->bandMeters);
        const int h = static_cast<int>(report->hour % kDayHours);
        const int index = indexOf[report->receiver];
        std::optional<std::array<double, 8>>& table = signalTables[index][b];
        if (!table) {
            table.emplace();
            Row row{};
            for (size_t i = 0; i < table->size(); ++i) {
                fillPathInputs(row, m_heard[index].position, b, m_tableHours[i], m_tableSolar);
                (*table)[i] = m_model->score(PathForecastModel::Signal, row.data());
            }
        }
        const double usual = static_cast<float>(betweenTableHours(*table, h));
        const double offset = *report->snrDb - usual;
        const double weight =
            std::pow(0.5, static_cast<double>(m_issueHour - report->hour) / 120.0);
        offsets.push_back(offset);
        offsetSum += offset;
        bandSum[b] += offset;
        ++m_bandOffsetCount[b];
        Receiver& receiver = m_receivers[index];
        receiver.offsetSum[b] += offset;
        ++receiver.offsetCount[b];
        receiver.smoothOffset[b][h] += offset * weight;
        receiver.smoothOffsetWeight[b][h] += weight;
    }
    m_offsetCount = static_cast<int>(offsets.size());
    m_stationOffset = offsetSum / (m_offsetCount + 5);
    for (int b = 0; b < kBandCount; ++b) {
        m_bandOffset[b] = (bandSum[b] + 10 * m_stationOffset) / (m_bandOffsetCount[b] + 10);
    }
    for (size_t i = 0; i < offsets.size(); ++i) {
        Receiver& receiver = m_receivers[indexOf[signalReports[i]->receiver]];
        receiver.pathOffsetSum +=
            offsets[i] - m_bandOffset[bandIndex(signalReports[i]->bandMeters)];
        ++receiver.pathOffsetCount;
    }
    for (Receiver& receiver : m_receivers) {
        receiver.smoothOffset = smoothed(receiver.smoothOffset);
        receiver.smoothOffsetWeight = smoothed(receiver.smoothOffsetWeight);
    }

    // Stations reporting the operator, against what a typical station gets.
    if (!onAir.empty()) {
        double sum = 0.0;
        std::array<double, kBandCount> sums{};
        std::array<double, kBandCount> daySums{};
        std::array<int, kBandCount> dayCounts{};
        QHash<qint64, HourContext> contexts;
        for (const PathForecastHistory::AirHour* air : onAir) {
            auto context = contexts.constFind(air->hour);
            if (context == contexts.constEnd()) {
                context = contexts.insert(air->hour, hourContext(air->hour));
            }
            const int b = bandIndex(air->bandMeters);
            const double gain = std::log1p(air->listeners) - reach(b, *context);
            sum += gain;
            sums[b] += gain;
            if (m_issueHour - air->hour <= 24) {
                daySums[b] += gain;
                ++dayCounts[b];
            }
        }
        m_stationReach = sum / static_cast<double>(onAir.size() + 3);
        for (int b = 0; b < kBandCount; ++b) {
            m_bandReach[b] = (sums[b] + 4 * m_stationReach) / (m_airHours[b] + 4);
            // Exactly the band's own value without an hour on the air today: the
            // trees may split right at a difference of 0.
            m_dayReach[b] = dayCounts[b] > 0
                ? (daySums[b] + 3 * m_bandReach[b]) / (dayCounts[b] + 3)
                : m_bandReach[b];
        }
    }
    return true;
}

std::shared_ptr<const PathForecast> PathForecast::prepare(
    std::shared_ptr<const PathForecastModel> model, const PathForecastStation& station,
    const PathForecastHistory& history, qint64 issueHour, const PathForecastSolar& solar,
    const std::atomic_bool* cancel, QString* error)
{
    const auto within = [](double value, double low, double high) {
        return value >= low && value <= high;  // false for NaN
    };
    if (!model || !validPlace(station.lat, station.lon)
        || !within(station.powerDbm, -60.0, 90.0) || !within(solar.f107, 1.0, 1000.0)
        || !within(solar.dailyAp, 0.0, 400.0) || !within(solar.ap3h, 0.0, 400.0)
        || issueHour < PathForecastHistory::kHours || issueHour > kMaxHour) {
        if (error) {
            *error = QStringLiteral("invalid station, issue hour or solar values");
        }
        return nullptr;
    }

    const std::shared_ptr<PathForecast> forecast(new PathForecast);
    forecast->m_model = std::move(model);
    forecast->m_station = station;
    forecast->m_position = unitVector(station.lat * kRad, station.lon * kRad);
    forecast->m_issueHour = issueHour;
    forecast->m_solar = solar;
    // Half to even, as numpy rounds.
    forecast->m_tableSolar = {std::nearbyint(solar.f107 / 20) * 20, 7.0, 6.0};
    const qint64 tableDay = issueHour / kHoursPerWeek * kHoursPerWeek + 72;
    for (size_t i = 0; i < forecast->m_tableHours.size(); ++i) {
        forecast->m_tableHours[i] = hourContext(tableDay + static_cast<qint64>(i) * 3);
    }
    if (!forecast->readHistory(history, cancel, error)) {
        return nullptr;
    }
    return forecast;
}

bool PathForecast::validHour(qint64 hour) const
{
    return hour >= m_issueHour && hour <= m_issueHour + kMaxLeadHours;
}

bool PathForecast::validHours(qint64 firstHour, int hours) const
{
    return hours >= 1 && hours <= kMaxLeadHours + 1 && validHour(firstHour)
        && validHour(firstHour + hours - 1);
}

std::vector<int> PathForecast::receiversNear(const Vec& position) const
{
    static const double closest = std::cos(kAreaKm / kEarthRadiusKm);
    std::vector<int> near;
    for (size_t i = 0; i < m_heard.size(); ++i) {
        if (dot(position, m_heard[i].position) >= closest) {
            near.push_back(static_cast<int>(i));
        }
    }
    return near;
}

std::optional<PathForecast::Target> PathForecast::targetFor(
    const PathForecastPlace& place) const
{
    const qsizetype known =
        place.receiverId.isEmpty() ? -1 : m_receiverIds.indexOf(place.receiverId);
    if (known < 0 && !validPlace(place.lat, place.lon)) {
        return std::nullopt;
    }
    Target target = known >= 0 ? m_heard[known] : makeTarget(place.lat, place.lon, -1);
    addNeighbors(target);
    return target;
}

void PathForecast::fillInputs(Row& row, const Target& target, int b,
                              const HourContext& hour) const
{
    static const Receiver nobody = [] {
        Receiver r;
        r.lastHour.fill(kNever);
        return r;
    }();
    const Receiver& past = target.receiver >= 0 ? m_receivers[target.receiver] : nobody;
    const auto put = [&row](int input, double value) {
        row[input] = static_cast<float>(value);
    };
    const int h = static_cast<int>(hour.hour % kDayHours);

    fillPathInputs(row, target.position, b, hour, m_solar);
    const double chance = logistic(m_model->score(PathForecastModel::Chance, row.data()));
    const double signal = m_model->score(PathForecastModel::Signal, row.data());
    put(P0, logit(chance));
    put(S0, signal);
    put(Lead, static_cast<double>(hour.hour - m_issueHour));
    put(NAir, m_distinctAirHours);
    put(Span, m_spanDays);

    // Own reports against the climatology, flat and weighted to recent hours.
    double flatBandLogRatio = 0.0;
    for (int w = 0; w < WeightingCount; ++w) {
        const int shift = w * (LrPathR - LrPathF);
        const double air = m_smoothAir[w][b][h];
        const double reports = past.smoothReports[w][b][h];
        double expected = 0.0;
        for (int o = -kSmoothReach; o <= kSmoothReach; ++o) {
            const int slot = (h - o + kDayHours) % kDayHours;
            expected += slotWeight(o) * (m_air[w][b][slot] * target.chance[b][slot]);
        }
        const double bandReports = past.reports[w][b];
        const double bandExpected = target.expected[w][b];
        double allReports = 0.0;
        double allExpected = 0.0;
        for (int i = 0; i < kBandCount; ++i) {
            allReports += past.reports[w][i];
            allExpected += target.expected[w][i];
        }
        const double bandRatio = (bandReports + 1) / (bandExpected + 1);
        const double pathRatio = (allReports + 1) / (allExpected + 1);
        const double prior = std::clamp(
            chance * ((bandReports + 2 * std::min(pathRatio, 3.0)) / (bandExpected + 2)),
            0.0, 1.0);
        put(LrPathF + shift, std::log(pathRatio));
        put(LrPbandF + shift, std::log(bandRatio));
        put(LrSlotF + shift, logRatio(reports, expected, .5));
        put(A1F + shift, air);
        put(R1F + shift, (reports + .05) / (air + .3));
        put(EbF + shift, logit((reports + prior) / (air + 1)));
        put(AvgF + shift, logit((reports + .4 * chance) / (air + .4)));
        if (w == Flat) {
            flatBandLogRatio = std::log(bandRatio);
            put(R0, (std::popcount(past.days[b][h]) + .02) / (m_air[Flat][b][h] + .2));
            put(OPath, allReports);
            put(OPband, bandReports);
            put(PbRate, (bandReports + .1) / (m_airHours[b] + 1));
        }
    }
    put(LrBandF, m_bandRatio[Flat][b]);
    put(LrAllF, m_allRatio[Flat]);
    put(LrBandR, m_bandRatio[Recent][b]);
    put(LrAllR, m_allRatio[Recent]);

    // The last hours against the usual pattern: station, path and neighbors.
    enum Window { Last1h, Last3h, Last6h, Last24h };
    for (const auto [w, first] : {std::pair{Last24h, NowBand24}, std::pair{Last6h, NowBand6},
                                  std::pair{Last3h, NowBand3}}) {
        double reports = 0.0;
        double expected = 0.0;
        for (int i = 0; i < kBandCount; ++i) {
            reports += past.windowReports[w][i];
            expected += target.windowExpected[w][i];
        }
        put(first, m_windowBandRatio[w][b]);
        put(first + 1, m_windowAllRatio[w]);
        put(first + 2, logRatio(past.windowReports[w][b], target.windowExpected[w][b], .5));
        put(first + 3, logRatio(reports, expected, .5));
    }
    for (const auto [w, input] : {std::pair{Last1h, NearLr1}, std::pair{Last3h, NearLr3},
                                  std::pair{Last24h, NearLr24}}) {
        put(input, logRatio(target.nearReports[w][b], target.nearExpected[w][b], 1));
    }

    const auto age = [this](qint64 last) {
        return static_cast<double>(std::min<qint64>(m_issueHour - last, 999));
    };
    const bool everOnBand = m_onBand[b];
    put(AgeAir, age(m_lastAir[b]));
    put(AgeHeard, age(past.lastHour[b]));
    put(HeardLast, everOnBand ? (past.lastHour[b] == m_lastAir[b] ? 1.0 : 0.0) : -1.0);
    put(AgeAny, age(*std::ranges::max_element(past.lastHour)));

    // Own hours on the air, only on days when the receiver was known to be up.
    double hits = 0.0;
    double bandDays = 0.0;
    double anyDays = 0.0;
    double sameHour = 0.0;
    for (int o = -kSmoothReach; o <= kSmoothReach; ++o) {
        const int slot = (h + o + kDayHours) % kDayHours;
        const quint32 air = m_airDays[b][slot];
        quint32 upThatHour = 0;
        for (int i = 0; i < kBandCount; ++i) {
            upThatHour |= past.days[i][slot];
        }
        bandDays += weighDays(air & past.bandDays[b], slotWeight(o));
        anyDays += weighDays(air & past.anyDays, slotWeight(o));
        sameHour += weighDays(air & upThatHour, slotWeight(o));
        hits += weighDays(air & past.days[b][slot], slotWeight(o));
    }
    const double prior =
        .4 * std::clamp(chance * std::exp(std::clamp(flatBandLogRatio, -2.0, 2.0)), 0.0, .95);
    for (const auto [input, hours] : {std::pair{UpUb, bandDays}, std::pair{UpUa, anyDays},
                                      std::pair{UpUh, sameHour}}) {
        put(input, logit((hits + prior) / (hours + .4)));
        put(input + 1, hours);
    }
    put(UbFr, (std::popcount(past.bandDays[b]) + .1) / (m_airBandDays[b] + .5));
    const int lastSlot = static_cast<int>((m_issueHour - 1) % kDayHours);
    put(H1, (m_airDays[b][lastSlot] & 1u) ? (past.days[b][lastSlot] & 1u ? 1.0 : 0.0) : -1.0);
    const int daysHeard = std::popcount(past.anyDays);
    put(DaysH, daysHeard);
    put(DayFr, (daysHeard + .1) / (m_airDayCount + .5));

    const double pathOffset =
        past.pathOffsetSum / (past.pathOffsetCount + 2) + m_bandOffset[b];
    const double pathBandOffset =
        (past.offsetSum[b] + 3 * pathOffset) / (past.offsetCount[b] + 3);
    const double slotOffset = (past.smoothOffset[b][h] + 1.5 * pathBandOffset)
        / (past.smoothOffsetWeight[b][h] + 1.5);
    put(GSt, m_stationOffset);
    put(GBand, m_bandOffset[b]);
    put(GPath, pathOffset);
    put(GPband, pathBandOffset);
    put(GSlot, slotOffset);
    put(GN, std::min(m_offsetCount, 999));
    put(GNb, std::min(m_bandOffsetCount[b], 999));
    put(SExp, signal + slotOffset);
    put(KSt, m_stationReach);
    put(KBand, m_bandReach[b]);
    put(KDay, m_dayReach[b] - m_bandReach[b]);
}

PathForecastValue PathForecast::evaluate(const Target& target, int band,
                                         const HourContext& hour) const
{
    Row row{};
    fillInputs(row, target, band, hour);
    return {static_cast<float>(
                logistic(m_model->score(PathForecastModel::OwnChance, row.data()))),
            static_cast<float>(m_model->score(PathForecastModel::OwnSignal, row.data()))};
}

QVector<PathForecastValue> PathForecast::pathTable(const PathForecastPlace& place,
                                                   qint64 firstHour, int hours,
                                                   const std::atomic_bool* cancel) const
{
    if (!validHours(firstHour, hours)) {
        return {};
    }
    const std::optional<Target> target = targetFor(place);
    if (!target) {
        return {};
    }
    QVector<PathForecastValue> table(static_cast<qsizetype>(kBandCount) * hours);
    for (int i = 0; i < hours; ++i) {
        const HourContext hour = hourContext(firstHour + i);
        for (int b = 0; b < kBandCount; ++b) {
            if (isCanceled(cancel)) {
                return {};
            }
            table[static_cast<qsizetype>(b) * hours + i] = evaluate(*target, b, hour);
        }
    }
    return table;
}

PathForecastArea PathForecast::areaTable(double lat, double lon, qint64 firstHour, int hours,
                                         const std::atomic_bool* cancel) const
{
    if (!validPlace(lat, lon) || !validHours(firstHour, hours)) {
        return {};
    }
    const std::vector<int> near = receiversNear(unitVector(lat * kRad, lon * kRad));
    if (near.empty()) {
        return {0, pathTable({lat, lon, {}}, firstHour, hours, cancel)};
    }
    std::vector<HourContext> contexts;
    for (int i = 0; i < hours; ++i) {
        contexts.push_back(hourContext(firstHour + i));
    }
    PathForecastArea area{static_cast<int>(near.size()),
                          QVector<PathForecastValue>(qsizetype{kBandCount} * hours, {-1.0f, 0.0f})};
    for (const int index : near) {
        if (isCanceled(cancel)) {
            return {};
        }
        Target target = m_heard[index];
        addNeighbors(target);
        for (int b = 0; b < kBandCount; ++b) {
            for (int i = 0; i < hours; ++i) {
                const PathForecastValue value = evaluate(target, b, contexts[i]);
                PathForecastValue& best = area.values[qsizetype{b} * hours + i];
                if (value.chance > best.chance) {
                    best = value;
                }
            }
        }
    }
    return area;
}

QVector<float> PathForecast::inputs(const PathForecastPlace& place, int bandMeters,
                                    qint64 hour) const
{
    const int band = bandIndex(bandMeters);
    const std::optional<Target> target = targetFor(place);
    if (band < 0 || !validHour(hour) || !target) {
        return {};
    }
    Row row{};
    fillInputs(row, *target, band, hourContext(hour));
    return QVector<float>(row.begin(), row.end());
}

std::shared_ptr<const PathForecastGrid> PathForecastGrid::prepare(
    std::shared_ptr<const PathForecast> forecast, int columns, int rows,
    const std::atomic_bool* cancel)
{
    if (!forecast || columns < 1 || columns > kMaxGridSide || rows < 1
        || rows > kMaxGridSide) {
        return nullptr;
    }
    const std::shared_ptr<PathForecastGrid> grid(new PathForecastGrid);
    grid->m_columns = columns;
    grid->m_rows = rows;
    grid->m_near.reserve(static_cast<size_t>(rows) * columns);
    for (int row = 0; row < rows; ++row) {
        const double lat = 90.0 - (row + 0.5) * 180.0 / rows;
        for (int column = 0; column < columns; ++column) {
            if (isCanceled(cancel)) {
                return nullptr;
            }
            const double lon = -180.0 + (column + 0.5) * 360.0 / columns;
            grid->m_near.push_back(
                forecast->receiversNear(PathForecast::unitVector(lat * kRad, lon * kRad)));
            if (grid->m_near.back().empty()) {
                grid->m_new.push_back(forecast->makeTarget(lat, lon, -1));
                forecast->addNeighbors(grid->m_new.back());
            }
        }
    }
    grid->m_known = forecast->m_heard;
    for (PathForecast::Target& receiver : grid->m_known) {
        if (isCanceled(cancel)) {
            return nullptr;
        }
        forecast->addNeighbors(receiver);
    }
    grid->m_forecast = std::move(forecast);
    return grid;
}

QVector<PathForecastValue> PathForecastGrid::values(int bandMeters, qint64 hour,
                                                    const std::atomic_bool* cancel) const
{
    const int band = PathForecast::bandIndex(bandMeters);
    if (band < 0 || !m_forecast->validHour(hour)) {
        return {};
    }
    const PathForecast::HourContext context = PathForecast::hourContext(hour);
    std::vector<PathForecastValue> known;
    known.reserve(m_known.size());
    for (const PathForecast::Target& receiver : m_known) {
        if (isCanceled(cancel)) {
            return {};
        }
        known.push_back(m_forecast->evaluate(receiver, band, context));
    }
    QVector<PathForecastValue> found;
    found.reserve(static_cast<qsizetype>(m_near.size()));
    auto next = m_new.cbegin();
    for (const std::vector<int>& near : m_near) {
        if (isCanceled(cancel)) {
            return {};
        }
        if (near.empty()) {
            found.append(m_forecast->evaluate(*next++, band, context));
            continue;
        }
        const int best = *std::ranges::max_element(
            near, {}, [&known](int index) { return known[index].chance; });
        found.append(known[best]);
    }
    return found;
}

} // namespace AetherSDR
