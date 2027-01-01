// Checks the forecast engine as built here, and prints its exact answers so that
// two builds can be compared. Compiles with qtlite and with Qt.
//
//   engine_test check FIXTURES            the checks of path_forecast_model_test.cpp
//   engine_test fixture FIXTURES          prints the answers for the fixture
//   engine_test make SEED REPORTS STATIONS PERCENT   prints a made-up history
//   engine_test dump WEIGHTS HISTORY      prints the answers for such a history
//   engine_test history HISTORY           prints the engine's view of it
//   engine_test solar                     prints solarFrom() over its range
//   engine_test time WEIGHTS HISTORY forecast|grid   time and peak memory
//
// From the root of the repository, with T=tools/path-forecast-agent:
//
//     zig c++ -std=c++23 -O2 -ffp-contract=off -I$T/qtlite -Isrc -Isrc/core $T/engine_test.cpp
//         $T/forecast.cpp src/core/PathForecast.cpp src/core/PathForecastModel.cpp -o engine_test
//     ./engine_test check tests/fixtures/path_forecast
//
// Without -ffp-contract=off the check fails: see CMakeLists.txt.
//
// An answer is one line: its kind, a tab, and the bits of the float in hex.
#include "forecast.h"

#include "core/PathForecast.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using namespace AetherSDR;

namespace forecast {
PathForecastHistory historyFrom(const std::vector<Rec> &records, double ownLat, double ownLon,
                                long long issueHour);
}

namespace {

int failures = 0;

#define CHECK(condition)                                              \
    do {                                                              \
        if (!(condition)) {                                           \
            std::printf("FAILED line %d: %s\n", __LINE__, #condition); \
            ++failures;                                               \
        }                                                             \
    } while (false)

std::string readAll(const std::string &path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::fprintf(stderr, "cannot read %s\n", path.c_str());
        std::exit(2);
    }
    return {std::istreambuf_iterator<char>(file), {}};
}

QByteArray bytesOf(const std::string &text)
{
    return QByteArray(text.data(), static_cast<qsizetype>(text.size()));
}

std::shared_ptr<const PathForecastModel> modelFrom(const std::string &bytes)
{
    QString error;
    auto model = PathForecastModel::fromBytes(bytesOf(bytes), &error);
    if (!model) {
        std::fprintf(stderr, "weights: %s\n", error.toStdString().c_str());
        std::exit(2);
    }
    return model;
}

void put(const char *kind, float value)
{
    std::printf("%s\t%08" PRIx32 "\n", kind, std::bit_cast<std::uint32_t>(value));
}

void put(const char *kind, const QVector<PathForecastValue> &values)
{
    const std::string name(kind);
    for (const PathForecastValue &value : values) {
        put((name + " chance").c_str(), value.chance);
        put((name + " snr").c_str(), value.snrDb);
    }
}

void putInputs(const QVector<float> &inputs)
{
    for (int i = 0; i < inputs.size(); ++i) {
        put((std::string("input ") + PathForecastModel::inputName(i)).c_str(), inputs[i]);
    }
}

// --- The fixture -----------------------------------------------------------

std::string fromBase64(const std::string &text)
{
    static const std::string digits =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    std::uint32_t bits = 0;
    int count = 0;
    for (const char c : text) {
        const std::size_t digit = digits.find(c);
        if (digit == std::string::npos) {
            break;
        }
        bits = bits << 6 | static_cast<std::uint32_t>(digit);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out += static_cast<char>(bits >> count & 0xff);
        }
    }
    return out;
}

QString idOf(qint64 receiver)
{
    return QString::fromLatin1(("Q" + std::to_string(receiver)).c_str());
}

struct Query {
    PathForecastPlace place;
    int band = 0;
    qint64 hour = 0;
    double chance = 0.0;
    double snrDb = 0.0;
};

struct Case {
    PathForecastStation station;
    PathForecastHistory history;
    PathForecastSolar solar;
    qint64 issue = 0;
    std::vector<Query> queries;
    std::string inputs;  // floats, one row per query

    std::shared_ptr<const PathForecast> prepare(
        const std::shared_ptr<const PathForecastModel> &model,
        const std::atomic_bool *cancel = nullptr) const
    {
        return PathForecast::prepare(model, station, history, issue, solar, cancel);
    }
};

struct Fixture {
    std::string weights;
    std::vector<std::string> names;
    std::vector<Case> cases;
};

Fixture readFixture(const std::string &folder)
{
    const auto list = [](const QJsonObject &in, const char *key) {
        return in.value(QLatin1String(key)).toArray();
    };
    const auto whole = [](const QJsonValue &value) { return static_cast<int>(value.toInteger()); };
    Fixture fixture{readAll(folder + "/weights.bin"), {}, {}};
    const QJsonObject root =
        QJsonDocument::fromJson(bytesOf(readAll(folder + "/forecast.json"))).object();
    for (const QJsonValue &name : list(root, "names")) {
        fixture.names.push_back(name.toString().toStdString());
    }
    for (const QJsonValue &value : list(root, "cases")) {
        const QJsonObject in = value.toObject();
        const QJsonArray station = list(in, "station");
        const QJsonArray solar = list(in, "solar");
        Case c;
        c.station = {station.at(0).toDouble(), station.at(1).toDouble(), station.at(2).toDouble()};
        c.solar = {solar.at(0).toDouble(), solar.at(1).toDouble(), solar.at(2).toDouble()};
        c.issue = in.value(QLatin1String("issue")).toInteger();
        for (const QJsonValue &item : list(in, "receivers")) {
            const QJsonArray r = item.toArray();
            c.history.receivers.append(
                {idOf(c.history.receivers.size()), r.at(0).toDouble(), r.at(1).toDouble()});
        }
        for (const QJsonValue &item : list(in, "air")) {
            const QJsonArray a = item.toArray();
            c.history.airHours.append({whole(a.at(0)), c.issue + a.at(1).toInteger(), whole(a.at(2))});
        }
        for (const QJsonValue &item : list(in, "reports")) {
            const QJsonArray r = item.toArray();
            c.history.reports.append(
                {whole(r.at(0)), whole(r.at(1)), c.issue + r.at(2).toInteger(), r.at(3).toDouble()});
        }
        for (const QJsonValue &item : list(in, "queries")) {
            const QJsonArray q = item.toArray();
            const qint64 receiver = q.at(0).toInteger();
            const auto index = static_cast<qsizetype>(c.queries.size());
            c.queries.push_back({{q.at(1).toDouble(), q.at(2).toDouble(),
                                  receiver < 0 ? QString() : idOf(receiver)},
                                 whole(q.at(3)),
                                 c.issue + q.at(4).toInteger(),
                                 list(in, "chance").at(index).toDouble(),
                                 list(in, "snr").at(index).toDouble()});
        }
        c.inputs = fromBase64(in.value(QLatin1String("inputs")).toString().toStdString());
        fixture.cases.push_back(c);
    }
    if (fixture.cases.size() < 5) {
        std::fprintf(stderr, "forecast.json did not load\n");
        std::exit(2);
    }
    return fixture;
}

void matchesPython(const Fixture &fixture, const std::shared_ptr<const PathForecastModel> &model)
{
    double worstChance = 0.0;
    double worstSnr = 0.0;
    double worstInput = 0.0;
    int queries = 0;
    const std::size_t count = fixture.names.size();
    CHECK(count == PathForecastInput::Count);
    for (std::size_t k = 0; k < count; ++k) {
        CHECK(fixture.names[k] == PathForecastModel::inputName(static_cast<int>(k)));
    }
    for (const Case &c : fixture.cases) {
        const auto forecast = c.prepare(model);
        CHECK(forecast);
        CHECK(c.inputs.size() == c.queries.size() * count * 4);
        if (!forecast || c.inputs.size() != c.queries.size() * count * 4) {
            return;
        }
        for (std::size_t i = 0; i < c.queries.size(); ++i, ++queries) {
            const Query &q = c.queries[i];
            const QVector<float> actual = forecast->inputs(q.place, q.band, q.hour);
            CHECK(actual.size() == static_cast<qsizetype>(count));
            for (std::size_t k = 0; k < count && !actual.isEmpty(); ++k) {
                const float want = std::bit_cast<float>(
                    qFromLittleEndian<quint32>(c.inputs.data() + (i * count + k) * 4));
                const double off = std::abs(double{actual[static_cast<qsizetype>(k)]} - want)
                    / std::max(1.0, std::abs(double{want}));
                CHECK(off < 1e-5);
                worstInput = std::max(worstInput, off);
            }
            const QVector<PathForecastValue> table = forecast->pathTable(q.place, q.hour, 1);
            CHECK(table.size() == PathForecast::kBandCount);
            if (table.isEmpty()) {
                return;
            }
            const PathForecastValue v = table[PathForecast::bandIndex(q.band)];
            CHECK(std::abs(v.chance - q.chance) < 1e-6);
            CHECK(std::abs(v.snrDb - q.snrDb) < 1e-5);
            worstChance = std::max(worstChance, std::abs(v.chance - q.chance));
            worstSnr = std::max(worstSnr, std::abs(v.snrDb - q.snrDb));
        }
    }
    std::printf("%d queries, largest difference: chance %.2g, SNR %.2g dB, input %.2g\n", queries,
                worstChance, worstSnr, worstInput);
}

// Not even rounding noise: the trees may split right at 0.
void aDayOffTheAirIsExactlyNoDifference(const Fixture &fixture,
                                        const std::shared_ptr<const PathForecastModel> &model)
{
    Case c = fixture.cases[3];
    for (int variant = 0; variant < 20; ++variant) {
        for (PathForecastHistory::AirHour &air : c.history.airHours) {
            CHECK(c.issue - air.hour > 24);
            air.listeners = 1 + variant * 3 + static_cast<int>(air.hour % 7);
        }
        const auto forecast = c.prepare(model);
        CHECK(forecast);
        for (const int band : PathForecast::kBandMeters) {
            CHECK(forecast && forecast->inputs({0, 0, {}}, band, c.issue)[PathForecastInput::KDay]
                      == 0.0f);
        }
    }
}

void gridMatchesSinglePathsAndCancels(const Fixture &fixture,
                                      const std::shared_ptr<const PathForecastModel> &model)
{
    const Case &c = fixture.cases[2];
    const auto forecast = c.prepare(model);
    const auto grid = PathForecastGrid::prepare(forecast, 12, 6);
    CHECK(grid);
    if (!grid) {
        return;
    }
    const QVector<PathForecastValue> cells = grid->values(20, c.issue + 5);
    CHECK(cells.size() == 72);
    int known = 0;
    for (int i = 0; i < cells.size(); ++i) {
        const PathForecastArea area =
            forecast->areaTable(75.0 - 30.0 * (i / 12), -165.0 + 30.0 * (i % 12), c.issue);
        CHECK(area.values.size() == 9 * 24);
        CHECK(cells[i].chance == area.values[4 * 24 + 5].chance);
        CHECK(cells[i].snrDb == area.values[4 * 24 + 5].snrDb);
        known += area.receivers > 0 ? 1 : 0;
    }
    CHECK(known > 0 && known < cells.size());

    const std::atomic_bool canceled{true};
    CHECK(!c.prepare(model, &canceled));
    CHECK(!PathForecastGrid::prepare(forecast, 12, 6, &canceled));
    CHECK(grid->values(20, c.issue, &canceled).isEmpty());
    CHECK(forecast->pathTable({0, 0, {}}, c.issue, 24, &canceled).isEmpty());
    CHECK(forecast->areaTable(75.0, 0.0, c.issue, 24, &canceled).values.isEmpty());
}

// An area is as good as its best receiver, on whichever band it reported.
void areaTakesItsBestKnownReceiver(const Fixture &fixture,
                                   const std::shared_ptr<const PathForecastModel> &model)
{
    Case c = fixture.cases[2];
    // Two receivers moved next to each other, one with reports on 80 m only.
    QVector<PathForecastHistory::Report> kept;
    std::set<int> reported;
    for (const PathForecastHistory::Report &report : c.history.reports) {
        reported.insert(report.receiver);
        if (report.receiver != 2 || report.bandMeters == 80) {
            kept.append(report);
        }
    }
    CHECK(reported.contains(0) && reported.contains(2));
    c.history.reports = kept;
    for (int i = 0; i < c.history.receivers.size(); ++i) {
        c.history.receivers[i].lat = -60.0;
        c.history.receivers[i].lon = -150.0 + 5.0 * i;
    }
    c.history.receivers[0].lat = 36.0;
    c.history.receivers[0].lon = 138.0;
    c.history.receivers[2].lat = 36.0 + 499.0 / 111.195;  // north of the place
    c.history.receivers[2].lon = 138.0;
    const auto forecast = c.prepare(model);
    CHECK(forecast);
    if (!forecast) {
        return;
    }
    const PathForecastArea area = forecast->areaTable(36.0, 138.0, c.issue + 1);
    CHECK(area.receivers == 2);
    const auto one = forecast->pathTable({0, 0, idOf(0)}, c.issue + 1);
    const auto other = forecast->pathTable({0, 0, idOf(2)}, c.issue + 1);
    int wins = 0;
    for (int i = 0; i < area.values.size(); ++i) {
        const PathForecastValue &best = other[i].chance > one[i].chance ? other[i] : one[i];
        wins += other[i].chance > one[i].chance ? 1 : 0;
        CHECK(area.values[i].chance == best.chance);
        CHECK(area.values[i].snrDb == best.snrDb);
    }
    CHECK(wins > 0 && wins < area.values.size());

    // 2 km further south, the second one is too far away.
    CHECK(forecast->areaTable(35.98, 138.0, c.issue + 1).receivers == 1);
    const PathForecastArea unknown = forecast->areaTable(0.0, 60.0, c.issue + 1);
    CHECK(unknown.receivers == 0);
    CHECK(unknown.values[0].chance
          == forecast->pathTable({0.0, 60.0, {}}, c.issue + 1)[0].chance);
    CHECK(forecast->areaTable(std::numeric_limits<double>::quiet_NaN(), 0.0, c.issue + 1)
              .values.isEmpty());
}

void refusesBadInput(const Fixture &fixture,
                     const std::shared_ptr<const PathForecastModel> &model)
{
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    const Case &good = fixture.cases[2];
    CHECK(good.prepare(model));
    std::vector<Case> bad(9, good);
    bad[0].station.lat = nan;
    bad[1].station.powerDbm = std::numeric_limits<double>::infinity();
    bad[2].solar.f107 = nan;
    bad[3].issue = std::numeric_limits<qint64>::max();
    bad[4].history.reports[0].snrDb = nan;
    bad[5].history.reports[0].receiver = 9999;
    bad[6].history.airHours[0].bandMeters = 160;
    bad[7].history.receivers[0].lon = nan;
    bad[8].history.airHours = {};  // reports without an hour on the air
    for (const Case &c : bad) {
        CHECK(!c.prepare(model));
    }

    // A report without a signal level still counts as a report.
    Case silent = good;
    for (PathForecastHistory::Report &report : silent.history.reports) {
        report.snrDb.reset();
    }
    const auto forecast = silent.prepare(model);
    CHECK(forecast);
    if (forecast) {
        const QVector<float> in = forecast->inputs({0, 0, idOf(0)}, 20, silent.issue);
        CHECK(std::ranges::all_of(in, [](float v) { return std::isfinite(v); }));
        CHECK(in[PathForecastInput::GSt] == 0.0f);
        CHECK(in[PathForecastInput::OPath] > 0.0f);
        CHECK(forecast->pathTable({nan, 0, {}}, silent.issue).isEmpty());
        CHECK(forecast->pathTable({0, 0, {}}, silent.issue - 1).isEmpty());
        CHECK(forecast->inputs({0, 0, {}}, 160, silent.issue).isEmpty());
        CHECK(!PathForecastGrid::prepare(forecast, 1 << 20, 1 << 20));
    }
}

void refusesDamagedWeights(const std::string &good)
{
    const auto refused = [](const std::string &bytes) {
        QString error;
        return !PathForecastModel::fromBytes(bytesOf(bytes), &error) && !error.isEmpty();
    };
    const std::size_t body = 8 + std::size_t{qFromLittleEndian<quint32>(good.data() + 4)};
    CHECK(!refused(good));
    for (std::size_t size = 0; size < good.size(); size += size < body ? 97 : 13) {
        CHECK(refused(good.substr(0, size)));
    }
    CHECK(refused(good.substr(0, good.size() - 1)));
    CHECK(refused(good + '\0'));

    const auto withHeader = [&](const std::string &header) {
        std::string size;
        for (int shift = 0; shift < 32; shift += 8) {
            size += static_cast<char>(header.size() >> shift & 0xff);
        }
        return "PFT1" + size + header + good.substr(body);
    };
    const std::string header = good.substr(8, body - 8);
    const auto replaced = [&](const std::string &from, const std::string &to) {
        std::string changed = header;
        const std::size_t at = changed.find(from);
        CHECK(at != std::string::npos);
        if (at != std::string::npos) {
            changed.replace(at, from.size(), to);
        }
        return withHeader(changed);
    };
    CHECK(!refused(replaced("\"models\"", "\"models\" ")));
    CHECK(refused(replaced("\"sun_sine\"", "\"sun_cosine\"")));
    CHECK(refused(replaced("\"hops\"", "\"dist\"")));
    CHECK(refused(replaced("\"one_open\"", "\"two_open\"")));
    CHECK(refused(replaced("\"<f4\"", "\"<f8\"")));
    CHECK(refused(replaced("\"root\", \"<i4\", ", "\"root\", \"<i4\", -")));
    CHECK(refused(replaced("\"root\", \"<i4\", ", "\"root\", \"<i4\", 9999999999999")));
    // Not JSON.
    CHECK(refused(replaced("\"models\":", "\"models\"")));
    CHECK(refused(replaced("\"models\"", "\"mod\\qels\"")));
    CHECK(refused(replaced("\"root\", ", "\"root\"  ")));
    CHECK(refused(replaced("\"root\", ", "\"root\",, ")));
    CHECK(refused(replaced("\"root\", \"<i4\", ", "\"root\", \"<i4\", 0")));
    CHECK(refused(withHeader(header + "x")));
    CHECK(refused(withHeader(header + std::string(1, '\0'))));
    CHECK(refused(withHeader(std::string(100'000, '['))));

    // The first model is "ch": 10 trees of 8 leaves.
    constexpr std::size_t trees = 10;
    constexpr std::size_t nodes = trees * 7;
    const std::size_t features = body + trees * 8;
    const std::size_t thresholds = features + nodes;
    const std::size_t left = thresholds + nodes * 4;
    const std::size_t leaves = left + nodes * 4;
    const auto patched = [&good](std::size_t at, auto value) {
        static_assert(std::endian::native == std::endian::little);
        std::string bytes = good;
        std::memcpy(bytes.data() + at, &value, sizeof(value));
        return bytes;
    };
    using Float = std::numeric_limits<float>;
    CHECK(!refused(patched(thresholds, 1.0f)));
    CHECK(refused(patched(body, qint32{1})));       // first tree
    CHECK(refused(patched(body + 4, qint32{-7})));  // second tree
    CHECK(refused(patched(body + 4, qint32{1 << 30})));
    CHECK(refused(patched(features, quint8{30})));  // no such input
    CHECK(refused(patched(thresholds, Float::quiet_NaN())));
    CHECK(refused(patched(left, qint16{0})));   // a loop
    CHECK(refused(patched(left, qint16{7})));   // the next tree
    CHECK(refused(patched(left, qint16{-9})));  // no such leaf
    CHECK(refused(patched(leaves, Float::quiet_NaN())));
    CHECK(refused(patched(leaves, Float::infinity())));
}

void printFixture(const Fixture &fixture)
{
    const auto model = modelFrom(fixture.weights);
    for (const Case &c : fixture.cases) {
        const auto forecast = c.prepare(model);
        const auto grid = PathForecastGrid::prepare(forecast, 24, 12);
        for (const Query &q : c.queries) {
            putInputs(forecast->inputs(q.place, q.band, q.hour));
            put("path", forecast->pathTable(q.place, q.hour, 1));
        }
        for (const int band : PathForecast::kBandMeters) {
            put("grid", grid->values(band, c.issue + 5));
        }
        put("area", forecast->areaTable(35.0, 137.0, c.issue + 1).values);
    }
}

// --- Made-up histories -------------------------------------------------------

// The same numbers on every machine: integers only, but for exact fractions.
class Random {
public:
    explicit Random(std::uint64_t seed) : m_state(seed) {}
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
    double between(int low, int high) { return low + below((high - low) * 1024) / 1024.0; }

private:
    std::uint64_t next()
    {
        std::uint64_t z = (m_state += 0x9e3779b97f4a7c15U);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9U;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebU;
        return z ^ (z >> 31);
    }
    std::uint64_t m_state;
};

struct Made {
    forecast::Station station;
    long long issue = 0;
    forecast::Solar solar;
    std::vector<forecast::Rec> records;
};

// One line on the station, then: hour, band, far call, mode, SNR or -, locator.
Made readMade(const std::string &path)
{
    Made made;
    std::istringstream in(readAll(path));
    in >> made.station.lat >> made.station.lon >> made.station.powerDbm >> made.issue
        >> made.solar.f107 >> made.solar.dailyAp >> made.solar.ap3h;
    std::vector<std::pair<std::string, forecast::Rec>> rows;
    forecast::Rec rec;
    std::string mode;
    std::string snr;
    while (in >> rec.hour >> rec.band >> rec.far >> mode >> snr >> rec.locator) {
        rec.hasSnr = snr != "-";
        rec.snr = rec.hasSnr ? std::atoi(snr.c_str()) : 0;
        rows.push_back({mode, rec});
    }
    if (made.issue == 0 || !in.eof()) {
        std::fprintf(stderr, "%s: damaged\n", path.c_str());
        std::exit(2);
    }
    // The rows may be in any order, but Forecast wants modes sorted.
    std::ranges::stable_sort(rows, {}, &std::pair<std::string, forecast::Rec>::first);
    for (const auto &row : rows) {
        made.records.push_back(row.second);
    }
    return made;
}

// Prints `reports` rows of stations in the parts of the world that have most of
// them, with the operator on the air in `percent` of the hours. A few stations
// hear much, and many little.
void make(std::uint64_t seed, int reports, int stations, int percent)
{
    constexpr long long issue = 494'000;
    Random random(seed);
    struct Station {
        std::string call, locator;
    };
    std::vector<Station> far;
    while (static_cast<int>(far.size()) < stations) {
        const int area = random.below(10);
        const double lat = area < 4 ? random.between(36, 60)
            : area < 7              ? random.between(25, 50)
            : area < 8              ? random.between(31, 44)
                                    : random.between(-50, 70);
        const double lon = area < 4 ? random.between(-10, 30)
            : area < 7              ? random.between(-125, -67)
            : area < 8              ? random.between(130, 145)
                                    : random.between(-180, 180);
        const int x = static_cast<int>((lon + 180) * 12);
        const int y = static_cast<int>((lat + 90) * 24);
        const auto symbol = [](char first, int n) { return static_cast<char>(first + n); };
        std::string locator{symbol('A', x / 240), symbol('A', y / 240), symbol('0', x / 24 % 10),
                            symbol('0', y / 24 % 10)};
        if (random.below(3) > 0) {
            locator += {symbol('A', x % 24), symbol('A', y % 24)};
        }
        const int n = static_cast<int>(far.size());
        far.push_back({{'Q', symbol('0', random.below(10)), symbol('A', n / 676 % 26),
                        symbol('A', n / 26 % 26), symbol('A', n % 26)},
                       locator});
    }
    std::vector<std::pair<int, int>> air;  // band, hours ago
    for (const int band : PathForecast::kBandMeters) {
        for (int ago = 1; ago <= PathForecastHistory::kHours; ++ago) {
            if (random.below(100) < percent) {
                air.push_back({band, ago});
            }
        }
    }
    std::printf("41.5 -99.25 37 %lld 143 12 9\n", issue);
    std::set<std::tuple<long long, int, std::string, std::string>> seen;
    while (static_cast<int>(seen.size()) < reports) {
        const auto [band, ago] = air[static_cast<std::size_t>(random.below(static_cast<int>(air.size())))];
        const int index = static_cast<int>(static_cast<long long>(random.below(stations))
                                           * random.below(stations) / stations);
        const Station &station = far[static_cast<std::size_t>(index)];
        const char *mode = random.below(12) == 0 ? "FT4" : "FT8";
        const std::string snr = random.below(40) == 0 ? "-" : std::to_string(random.below(39) - 28);
        if (seen.emplace(issue - ago, band, station.call, mode).second) {
            std::printf("%lld %d %s %s %s %s\n", issue - ago, band, station.call.c_str(), mode,
                        snr.c_str(), station.locator.c_str());
        }
    }
}

PathForecastHistory historyOf(const Made &made)
{
    return forecast::historyFrom(made.records, made.station.lat, made.station.lon, made.issue);
}

std::shared_ptr<const PathForecast> engineOf(const Made &made,
                                             const std::shared_ptr<const PathForecastModel> &model,
                                             const PathForecastHistory &history)
{
    QString error;
    auto engine = PathForecast::prepare(
        model, {made.station.lat, made.station.lon, made.station.powerDbm}, history, made.issue,
        {made.solar.f107, made.solar.dailyAp, made.solar.ap3h}, nullptr, &error);
    if (!engine) {
        std::fprintf(stderr, "refused: %s\n", error.toStdString().c_str());
        std::exit(1);
    }
    return engine;
}

void printMade(const std::string &weights, const std::string &path)
{
    const Made made = readMade(path);
    const PathForecastHistory history = historyOf(made);
    const auto engine = engineOf(made, modelFrom(weights), history);
    const auto grid = PathForecastGrid::prepare(engine, forecast::kColumns, forecast::kRows);
    std::string error;
    const auto agent =
        forecast::Forecast::prepare(forecast::readWeights(weights.data(), weights.size(), &error),
                                    made.station, made.records, made.issue, made.solar, nullptr,
                                    &error);
    CHECK(agent && agent->receivers() == history.receivers.size());
    if (!agent) {
        return;
    }

    Random random(7);
    for (int i = 0; i < 600; ++i) {
        PathForecastPlace place{random.between(-90, 90), random.between(-180, 180), {}};
        if (i % 2 == 1 && !history.receivers.isEmpty()) {
            const PathForecastHistory::Receiver &receiver =
                history.receivers[random.below(static_cast<int>(history.receivers.size()))];
            place = {receiver.lat, receiver.lon, receiver.id};
        }
        const qint64 hour = made.issue + random.below(PathForecast::kMaxLeadHours + 1);
        const int band = PathForecast::kBandMeters[static_cast<std::size_t>(random.below(9))];
        putInputs(engine->inputs(place, band, hour));
        put("path", engine->pathTable(place, hour, 1));
    }
    for (const int band : PathForecast::kBandMeters) {
        for (const int lead : {0, 1, 5, 24, 48}) {
            const QVector<PathForecastValue> cells = grid->values(band, made.issue + lead);
            put("grid", cells);
            const std::vector<float> map = agent->map(band, made.issue + lead);
            CHECK(static_cast<qsizetype>(map.size()) == cells.size() && map.size() == 90 * 36);
            CHECK(std::ranges::equal(map, cells, {}, {}, &PathForecastValue::chance));
        }
    }
    int near = 0;
    int empty = 0;
    int close = 0;
    for (int i = 0; i < 60; ++i) {
        const double lat = i < 30 ? random.between(30, 60) : random.between(-90, 90);
        const double lon = i < 30 ? random.between(-125, 30) : random.between(-180, 180);
        const forecast::Place place = agent->place(lat, lon);
        CHECK(place.valid);
        if (place.tooClose) {
            CHECK(place.distanceKm <= 500.0);
            ++close;
            continue;
        }
        const PathForecastArea area = engine->areaTable(lat, lon, made.issue + 1);
        put("area", area.values);
        CHECK(place.receivers == area.receivers);
        ++(area.receivers > 0 ? near : empty);
        for (int b = 0; b < 9; ++b) {
            for (int h = 0; h < 24; ++h) {
                CHECK(place.chance[static_cast<std::size_t>(b)][static_cast<std::size_t>(h)]
                      == area.values[b * 24 + h].chance);
            }
        }
    }
    CHECK(agent->place(made.station.lat, made.station.lon + 1.0).tooClose);
    CHECK(!agent->place(91.0, 0.0).valid);
    CHECK(agent->map(160, made.issue).empty() && agent->map(20, made.issue + 49).empty());
    const std::atomic_bool canceled{true};
    CHECK(agent->map(20, made.issue, &canceled).empty());
    CHECK(!agent->place(-41.0, 80.0, &canceled).valid);
    CHECK(!forecast::Forecast::prepare(
              forecast::readWeights(weights.data(), weights.size(), nullptr), made.station,
              made.records, made.issue, made.solar, &canceled, &error)
          && error == "canceled");
    std::fprintf(stderr, "%s: %lld receivers, %lld hours on the air, %lld reports; "
                         "places: %d near receivers, %d without, %d too close\n",
                 path.c_str(), static_cast<long long>(history.receivers.size()),
                 static_cast<long long>(history.airHours.size()),
                 static_cast<long long>(history.reports.size()), near, empty, close);
}

void printHistory(const PathForecastHistory &history)
{
    for (const PathForecastHistory::Receiver &r : history.receivers) {
        std::printf("receiver %s %a %a\n", r.id.toStdString().c_str(), r.lat, r.lon);
    }
    for (const PathForecastHistory::AirHour &a : history.airHours) {
        std::printf("air %d %lld %d\n", a.bandMeters, static_cast<long long>(a.hour), a.listeners);
    }
    for (const PathForecastHistory::Report &r : history.reports) {
        std::printf("report %d %d %lld %a\n", r.receiver, r.bandMeters,
                    static_cast<long long>(r.hour), r.snrDb.value_or(-999.0));
    }
}

void printSolar()
{
    const auto print = [](int flux, int daily, int a, double k) {
        const forecast::Solar s = forecast::solarFrom(flux, daily, a, k);
        std::printf("%d %d %d %a: %a %a %a %d %d %a\n", flux, daily, a, k, s.f107, s.dailyAp,
                    s.ap3h, s.f107Known, s.dailyApKnown, s.latestK);
    };
    for (const int flux : {-1, 0, 1, 148, 1000, 1001}) {
        for (const int daily : {-1, 0, 1, 90, 1000, 1001}) {
            for (const int a : {-1, 0, 7, 400, 401}) {
                print(flux, daily, a, 2.33);
            }
        }
    }
    for (int i = -64; i <= 9 * 64 + 64; ++i) {  // sixths, where thirds round, and others
        print(148, 90, 7, i / 64.0);
        print(148, 90, 7, i / 60.0);
        print(148, 90, 7, i / 100.0);
    }
    print(148, 90, 7, std::numeric_limits<double>::quiet_NaN());
}

double peakMb()
{
    std::ifstream status("/proc/self/status");
    std::string word;
    while (status >> word) {
        if (word == "VmHWM:") {
            double kb = 0.0;
            status >> kb;
            return kb / 1024.0;
        }
    }
    return -1.0;
}

template <typename Work>
void timed(const char *what, Work work)
{
    std::vector<double> took;
    for (int i = 0; i < 5; ++i) {
        const auto start = std::chrono::steady_clock::now();
        work();
        took.push_back(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count());
    }
    std::ranges::sort(took);
    std::printf("%-22s median %8.1f ms, %8.1f to %8.1f; peak so far %.1f MB\n", what, took[2],
                took[0], took[4], peakMb());
}

void measure(const std::string &weights, const std::string &path, bool withGrid)
{
    const Made made = readMade(path);
    std::shared_ptr<const PathForecastModel> model;
    std::printf("peak at start %.1f MB\n", peakMb());
    timed("weights", [&] { model = modelFrom(weights); });
    PathForecastHistory history;
    timed("history", [&] { history = historyOf(made); });
    std::shared_ptr<const PathForecast> engine;
    timed("forecast", [&] { engine = engineOf(made, model, history); });
    if (withGrid) {
        std::shared_ptr<const PathForecastGrid> grid;
        timed("grid", [&] {
            grid = PathForecastGrid::prepare(engine, forecast::kColumns, forecast::kRows);
        });
        timed("map, one hour", [&] { grid->values(20, made.issue + 5); });
    }
    timed("place near receivers", [&] { engine->areaTable(51.5, 0.0, made.issue + 1); });
    timed("place without any", [&] { engine->areaTable(-60.0, -140.0, made.issue + 1); });
}

} // namespace

int main(int argc, char **argv)
{
    const std::vector<std::string> args(argv + 1, argv + argc);
    const std::string what = args.empty() ? "" : args[0];
    if (what == "check" && args.size() == 2) {
        const Fixture fixture = readFixture(args[1]);
        const auto model = modelFrom(fixture.weights);
        matchesPython(fixture, model);
        aDayOffTheAirIsExactlyNoDifference(fixture, model);
        gridMatchesSinglePathsAndCancels(fixture, model);
        areaTakesItsBestKnownReceiver(fixture, model);
        refusesBadInput(fixture, model);
        refusesDamagedWeights(fixture.weights);
        std::printf("%d failed\n", failures);
    } else if (what == "fixture" && args.size() == 2) {
        printFixture(readFixture(args[1]));
    } else if (what == "make" && args.size() == 5) {
        make(std::strtoull(args[1].c_str(), nullptr, 10), std::atoi(args[2].c_str()),
             std::atoi(args[3].c_str()), std::atoi(args[4].c_str()));
    } else if (what == "dump" && args.size() == 3) {
        printMade(readAll(args[1]), args[2]);
    } else if (what == "history" && args.size() == 2) {
        printHistory(historyOf(readMade(args[1])));
    } else if (what == "solar" && args.size() == 1) {
        printSolar();
    } else if (what == "time" && args.size() == 4) {
        measure(readAll(args[1]), args[2], args[3] == "grid");
    } else {
        std::fprintf(stderr, "see the top of engine_test.cpp\n");
        return 2;
    }
    return failures == 0 ? 0 : 1;
}
