#include "PathForecastModel.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <numbers>

namespace AetherSDR {

namespace {

constexpr char kMagic[] = "APFM";
constexpr quint32 kFormatVersion = 1;
constexpr int kMagicBytes = 4;
constexpr int kShaBytes = 32;
constexpr int kHeaderBytes = kMagicBytes + 4 + 4 + kShaBytes;
constexpr qint64 kNodeBytes = 20;
constexpr qint64 kMaxFileBytes = 64 * 1024 * 1024;
constexpr quint32 kMaxInputs = 1024;
constexpr int kMaxGridSide = 3600;

constexpr double kRad = std::numbers::pi / 180.0;
constexpr double kEarthRadiusKm = 6371.0;
constexpr double kPoleLat = 80.8 * kRad;  // geomagnetic dipole pole, epoch 2025
constexpr double kPoleLon = -72.8 * kRad;
constexpr std::array<double, 7> kFractions{0.0, 0.17, 0.33, 0.5, 0.67, 0.83, 1.0};
constexpr qint64 kSecondsPerHour = 3600;

struct BandFrequency {
    int meters;
    double mhz;
};
constexpr std::array<BandFrequency, 9> kBands{{{80, 3.57}, {60, 5.29}, {40, 7.04},
    {30, 10.14}, {20, 14.10}, {17, 18.11}, {15, 21.10}, {12, 24.93}, {10, 28.13}}};

enum Input {
    Freq, Dist, Hops, ElTx, ElRx, ElMid, ElA, ElB, ElMin, ElMax, ElMean, DayFrac,
    ElMid3, ElMid1, ElTx3, ElRx3, MlMax, MlMid, MlTx, MlRx, MidLat, SSin, SCos,
    Hemi, AzE, AzN, F107, Ap24, Ap3, Power, InputCount
};
using Inputs = std::array<double, InputCount>;

// Names used by features.py, in Input order.
constexpr std::array<const char*, InputCount> kInputNames{
    "freq", "dist", "hops", "el_tx", "el_rx", "el_mid", "el_a", "el_b", "el_min",
    "el_max", "el_mean", "dayfrac", "el_mid3", "el_mid1", "el_tx3", "el_rx3",
    "ml_max", "ml_mid", "ml_tx", "ml_rx", "midlat", "ssin", "scos", "hemi",
    "az_e", "az_n", "f107", "ap24", "ap3", "pwr"};

struct Vec {
    double x{0.0};
    double y{0.0};
    double z{0.0};
};

Vec unitVector(double lat, double lon)
{
    return {std::cos(lat) * std::cos(lon), std::cos(lat) * std::sin(lon), std::sin(lat)};
}

double dot(const Vec& a, const Vec& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

double clampUnit(double v)
{
    return std::clamp(v, -1.0, 1.0);
}

// Direction of the point on Earth with the sun overhead.
Vec sunVector(double epoch)
{
    const double d = epoch / 86400.0 - 10957.5;
    const double g = (357.529 + 0.98560028 * d) * kRad;
    const double q = 280.459 + 0.98564736 * d;
    const double l = (q + 1.915 * std::sin(g) + 0.020 * std::sin(2 * g)) * kRad;
    const double e = (23.439 - 3.6e-7 * d) * kRad;
    const double ra = std::atan2(std::cos(e) * std::sin(l), std::cos(l));
    const double gmst = (18.697374558 + 24.06570982441908 * d) * 15 * kRad;
    return unitVector(std::asin(std::sin(e) * std::sin(l)), -(gmst - ra));
}

// Everything that does not depend on the two locations.
struct HourContext {
    Vec sunNow;
    Vec sun3hAgo;
    Vec sunIn1h;
    Vec pole;
    Inputs base{};
};

std::optional<HourContext> makeContext(const PathForecastConditions& c)
{
    const auto band = std::ranges::find(kBands, c.bandMeters, &BandFrequency::meters);
    if (band == kBands.end() || c.epochSeconds < 0 || !std::isfinite(c.powerDbm)
        || !std::isfinite(c.solar.f107) || !std::isfinite(c.solar.ap24)
        || !std::isfinite(c.solar.ap3)) {
        return std::nullopt;
    }
    const qint64 hourStart = c.epochSeconds - c.epochSeconds % kSecondsPerHour;
    const double t = static_cast<double>(hourStart) + 1800.0;  // mid-hour
    const double phase =
        2 * std::numbers::pi * std::fmod(t / 86400.0, 365.2425) / 365.2425;

    HourContext ctx;
    ctx.sunNow = sunVector(t);
    ctx.sun3hAgo = sunVector(t - 3 * 3600);
    ctx.sunIn1h = sunVector(t + 3600);
    ctx.pole = unitVector(kPoleLat, kPoleLon);
    ctx.base[Freq] = band->mhz;
    ctx.base[SSin] = std::sin(phase);
    ctx.base[SCos] = std::cos(phase);
    ctx.base[F107] = c.solar.f107;
    ctx.base[Ap24] = c.solar.ap24;
    ctx.base[Ap3] = c.solar.ap3;
    ctx.base[Power] = c.powerDbm;
    return ctx;
}

bool validLocation(double lat, double lon)
{
    return std::abs(lat) <= 90.0 && std::abs(lon) <= 180.0;  // false for NaN
}

// a = transmitter, b = receiver, fromLat = transmitter latitude in radians.
Inputs pathInputs(const HourContext& ctx, const Vec& a, const Vec& b, double fromLat)
{
    Inputs in = ctx.base;
    const double w = std::acos(clampUnit(dot(a, b)));
    const double s = std::max(std::sin(w), 1e-6);

    std::array<double, kFractions.size()> el{};
    std::array<double, kFractions.size()> ml{};
    Vec mid;
    for (size_t i = 0; i < kFractions.size(); ++i) {
        const double u = std::sin((1 - kFractions[i]) * w) / s;
        const double v = std::sin(kFractions[i] * w) / s;
        const Vec p{u * a.x + v * b.x, u * a.y + v * b.y, u * a.z + v * b.z};
        el[i] = dot(p, ctx.sunNow);
        ml[i] = std::abs(std::asin(clampUnit(dot(p, ctx.pole)))) / kRad;
        if (i == 3) {
            mid = p;
        }
    }

    in[Dist] = w * kEarthRadiusKm;
    in[Hops] = std::ceil(in[Dist] / 3000.0);
    in[ElTx] = el[0];
    in[ElA] = el[1];
    in[ElMid] = el[3];
    in[ElB] = el[5];
    in[ElRx] = el[6];
    in[ElMin] = *std::ranges::min_element(el);
    in[ElMax] = *std::ranges::max_element(el);
    double sum = 0.0;
    int lit = 0;
    for (const double e : el) {
        sum += e;
        lit += e > -0.1 ? 1 : 0;
    }
    in[ElMean] = sum / static_cast<double>(el.size());
    in[DayFrac] = lit / static_cast<double>(el.size());
    in[ElMid3] = dot(mid, ctx.sun3hAgo);
    in[ElMid1] = dot(mid, ctx.sunIn1h);
    in[ElTx3] = dot(a, ctx.sun3hAgo);
    in[ElRx3] = dot(b, ctx.sun3hAgo);
    in[MlMax] = *std::ranges::max_element(ml);
    in[MlTx] = ml[0];
    in[MlMid] = ml[3];
    in[MlRx] = ml[6];

    const double midLat = std::asin(clampUnit(mid.z)) / kRad;
    in[MidLat] = midLat;
    const double sign = midLat > 0.0 ? 1.0 : (midLat < 0.0 ? -1.0 : 0.0);
    in[Hemi] = in[SCos] * sign;

    const double cosLat = std::max(std::cos(fromLat), 1e-6);
    const double east = (a.x * b.y - a.y * b.x) / cosLat;
    const double north = b.z * std::cos(fromLat)
        - std::sin(fromLat) * (a.x * b.x + a.y * b.y) / cosLat;
    const double r = std::hypot(east, north) + 1e-9;
    in[AzE] = east / r;
    in[AzN] = north / r;
    return in;
}

std::optional<Inputs> queryInputs(const PathForecastQuery& q)
{
    if (!validLocation(q.fromLat, q.fromLon) || !validLocation(q.toLat, q.toLon)) {
        return std::nullopt;
    }
    const std::optional<HourContext> ctx = makeContext(q.conditions);
    if (!ctx) {
        return std::nullopt;
    }
    return pathInputs(*ctx, unitVector(q.fromLat * kRad, q.fromLon * kRad),
                      unitVector(q.toLat * kRad, q.toLon * kRad), q.fromLat * kRad);
}

} // namespace

std::optional<PathForecastModel> PathForecastModel::fromFile(const QString& path,
                                                             QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = file.errorString();
        }
        return std::nullopt;
    }
    return fromBytes(file.read(kMaxFileBytes + 1), error);
}

std::optional<PathForecastModel> PathForecastModel::fromBytes(const QByteArray& bytes,
                                                              QString* error)
{
    const auto fail = [error](const char* reason) -> std::optional<PathForecastModel> {
        if (error) {
            *error = QString::fromLatin1(reason);
        }
        return std::nullopt;
    };

    if (bytes.size() < kHeaderBytes || bytes.size() > kMaxFileBytes
        || !bytes.startsWith(kMagic)) {
        return fail("not a path forecast weights file");
    }
    QDataStream in(bytes);
    in.setVersion(QDataStream::Qt_6_0);
    in.setByteOrder(QDataStream::LittleEndian);
    in.setFloatingPointPrecision(QDataStream::DoublePrecision);
    in.skipRawData(kMagicBytes);
    quint32 version = 0;
    quint32 payloadSize = 0;
    in >> version >> payloadSize;
    if (version != kFormatVersion) {
        return fail("unsupported weights version");
    }
    if (qint64{payloadSize} != bytes.size() - kHeaderBytes) {
        return fail("weights size mismatch");
    }
    const QByteArray payload = bytes.sliced(kHeaderBytes);
    if (QCryptographicHash::hash(payload, QCryptographicHash::Sha256)
        != bytes.sliced(kHeaderBytes - kShaBytes, kShaBytes)) {
        return fail("weights checksum mismatch");
    }
    in.skipRawData(kShaBytes);

    PathForecastModel model;
    quint32 inputCount = 0;
    quint32 treeCount = 0;
    quint32 nodeCount = 0;
    in >> inputCount >> treeCount >> nodeCount >> model.m_bias;
    // Counts are bounded by the payload before anything is allocated from them.
    if (in.status() != QDataStream::Ok || inputCount == 0 || inputCount > kMaxInputs
        || treeCount == 0 || nodeCount == 0 || treeCount > nodeCount
        || qint64{nodeCount} * kNodeBytes + qint64{treeCount} * 4 > payload.size()
        || !std::isfinite(model.m_bias)) {
        return fail("invalid weights header");
    }

    QSet<QByteArray> seen;
    for (quint32 i = 0; i < inputCount; ++i) {
        quint8 length = 0;
        in >> length;
        QByteArray name(length, Qt::Uninitialized);
        if (length == 0 || in.readRawData(name.data(), length) != length
            || seen.contains(name)) {
            return fail("invalid input name");
        }
        seen.insert(name);
        const auto known = std::ranges::find_if(
            kInputNames, [&name](const char* candidate) { return name == candidate; });
        if (known != kInputNames.end()) {
            model.m_sources.push_back(
                {true, static_cast<int>(std::distance(kInputNames.begin(), known))});
        } else {
            model.m_sources.push_back({false, static_cast<int>(model.m_extraNames.size())});
            model.m_extraNames.append(QString::fromUtf8(name));
        }
    }

    model.m_roots.resize(treeCount);
    for (quint32& root : model.m_roots) {
        in >> root;
        if (root >= nodeCount) {
            return fail("invalid tree root");
        }
    }
    model.m_nodes.resize(nodeCount);
    for (quint32 i = 0; i < nodeCount; ++i) {
        Node& node = model.m_nodes[i];
        in >> node.slot >> node.value >> node.left >> node.right;
        const bool leaf = node.slot == -1;
        // Children always follow their parent, so every walk ends.
        const bool linksOk = leaf
            || (node.slot >= 0 && node.slot < static_cast<qint32>(inputCount)
                && node.left > i && node.left < nodeCount && node.right > i
                && node.right < nodeCount);
        if (!linksOk || !std::isfinite(node.value)) {
            return fail("invalid tree node");
        }
    }
    if (in.status() != QDataStream::Ok || !in.atEnd()) {
        return fail("weights are truncated or have trailing data");
    }
    return model;
}

bool PathForecastModel::supportsBand(int bandMeters)
{
    return std::ranges::find(kBands, bandMeters, &BandFrequency::meters) != kBands.end();
}

QHash<QString, double> PathForecastModel::computedInputs(const PathForecastQuery& query)
{
    QHash<QString, double> named;
    if (const std::optional<Inputs> in = queryInputs(query)) {
        for (size_t i = 0; i < in->size(); ++i) {
            named.insert(QString::fromLatin1(kInputNames[i]), (*in)[i]);
        }
    }
    return named;
}

// One value per slot; computed slots are filled in later.
std::optional<std::vector<double>> PathForecastModel::resolveExtras(
    const QHash<QString, double>& extras) const
{
    std::vector<double> values(m_sources.size(), 0.0);
    for (size_t i = 0; i < m_sources.size(); ++i) {
        if (m_sources[i].computed) {
            continue;
        }
        const auto it = extras.constFind(m_extraNames[m_sources[i].index]);
        if (it == extras.constEnd() || !std::isfinite(*it)) {
            return std::nullopt;
        }
        values[i] = *it;
    }
    return values;
}

double PathForecastModel::evaluate(const std::vector<double>& values) const
{
    double sum = m_bias;
    for (quint32 index : m_roots) {
        const Node* node = &m_nodes[index];
        while (node->slot >= 0) {
            node = &m_nodes[values[node->slot] <= node->value ? node->left : node->right];
        }
        sum += node->value;
    }
    return 1.0 / (1.0 + std::exp(-sum));
}

std::optional<double> PathForecastModel::probability(const PathForecastQuery& query) const
{
    const std::optional<Inputs> in = queryInputs(query);
    std::optional<std::vector<double>> values = resolveExtras(query.conditions.extraInputs);
    if (!in || !values) {
        return std::nullopt;
    }
    for (size_t i = 0; i < m_sources.size(); ++i) {
        if (m_sources[i].computed) {
            (*values)[i] = (*in)[m_sources[i].index];
        }
    }
    return evaluate(*values);
}

QVector<float> PathForecastModel::probabilityGrid(const PathForecastGridQuery& query,
                                                  const std::atomic_bool* cancel) const
{
    const std::optional<HourContext> ctx = makeContext(query.conditions);
    std::optional<std::vector<double>> values = resolveExtras(query.conditions.extraInputs);
    if (!ctx || !values || !validLocation(query.stationLat, query.stationLon)
        || query.columns < 1 || query.columns > kMaxGridSide || query.rows < 1
        || query.rows > kMaxGridSide) {
        return {};
    }

    const double stationLat = query.stationLat * kRad;
    const Vec station = unitVector(stationLat, query.stationLon * kRad);
    QVector<float> grid;
    grid.reserve(static_cast<qsizetype>(query.rows) * query.columns);
    for (int row = 0; row < query.rows; ++row) {
        const double lat = (90.0 - (row + 0.5) * 180.0 / query.rows) * kRad;
        for (int column = 0; column < query.columns; ++column) {
            if (cancel && cancel->load(std::memory_order_relaxed)) {
                return {};
            }
            const double lon = (-180.0 + (column + 0.5) * 360.0 / query.columns) * kRad;
            const Vec cell = unitVector(lat, lon);
            const Inputs in = query.stationTransmits
                ? pathInputs(*ctx, station, cell, stationLat)
                : pathInputs(*ctx, cell, station, lat);
            for (size_t i = 0; i < m_sources.size(); ++i) {
                if (m_sources[i].computed) {
                    (*values)[i] = in[m_sources[i].index];
                }
            }
            grid.append(static_cast<float>(evaluate(*values)));
        }
    }
    return grid;
}

} // namespace AetherSDR
