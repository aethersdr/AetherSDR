#include "core/TxProcessingSettings.h"

#include "core/RadioSettingsScope.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QtGlobal>

#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {

constexpr QLatin1String kPhaseRotator("phaseRotator");
constexpr QLatin1String kEq("eq");
constexpr QLatin1String kLeveler("leveler");
constexpr QLatin1String kCfc("cfc");
constexpr QLatin1String kCompressor("compressor");
constexpr QLatin1String kCessb("cessb");
constexpr QLatin1String kWanted("wanted");
constexpr QLatin1String kBands("bands");
constexpr QLatin1String kPoints("points");
constexpr QLatin1String kHz("hz");

bool within(double v, double lo, double hi)
{
    return std::isfinite(v) && v >= lo && v <= hi;
}

// Reads the fields of one function. `ok` goes false on the first field that is
// present with the wrong type, and stays false.
struct Reader {
    QJsonObject obj;
    bool ok = true;

    QJsonValue value(QLatin1String key) const { return obj.value(key); }
    void read(QLatin1String key, bool& out)
    {
        const QJsonValue v = value(key);
        if (v.isUndefined())
            return;
        if (v.isBool())
            out = v.toBool();
        else
            ok = false;
    }
    void read(QLatin1String key, double& out)
    {
        const QJsonValue v = value(key);
        if (v.isUndefined())
            return;
        if (v.isDouble())
            out = v.toDouble();
        else
            ok = false;
    }
    void read(QLatin1String key, int& out)
    {
        double d = out;
        read(key, d);
        if (!within(d, -1.0e6, 1.0e6) || d != std::floor(d))
            ok = false;
        else
            out = static_cast<int>(d);
    }
    // The elements of a list field; nullopt-like `present` false keeps the
    // default list. A non-list, or a list of non-objects, is refused.
    QJsonArray list(QLatin1String key, bool& present)
    {
        const QJsonValue v = value(key);
        present = !v.isUndefined();
        if (present && !v.isArray())
            ok = false;
        return v.toArray();
    }
};

Reader readerFor(const QJsonObject& doc, QLatin1String name)
{
    Reader r;
    const QJsonValue v = doc.value(name);
    if (v.isObject())
        r.obj = v.toObject();
    else
        r.ok = v.isUndefined();
    return r;
}

// An element must carry `hz`; a point list with implied frequencies is noise.
Reader elementReader(const QJsonValue& v)
{
    Reader r;
    r.ok = v.isObject() && v.toObject().contains(kHz);
    r.obj = v.toObject();
    return r;
}

template <typename T>
T accept(const Reader& r, const T& v, QLatin1String name, const QString& invalid,
         QStringList* issues)
{
    if (r.ok && invalid.isEmpty())
        return v;
    if (issues) {
        issues->append(QStringLiteral("%1: %2").arg(
            name, r.ok ? invalid : QStringLiteral("field of the wrong type")));
    }
    return T{};
}

// Nested object read-modify-write: fields not set by `fill` stay as they were.
template <typename Fill>
void update(QJsonObject& doc, QLatin1String name, const Fill& fill)
{
    QJsonObject obj = doc.value(name).toObject();
    fill(obj);
    doc.insert(name, obj);
}

}  // namespace

QString TxProcessingSettings::validate(const PhaseRotator& v)
{
    if (!within(v.cornerHz, kMinCornerHz, kMaxCornerHz))
        return QStringLiteral("corner out of range");
    if (v.stages < kMinRotatorStages || v.stages > kMaxRotatorStages)
        return QStringLiteral("stage count out of range");
    return {};
}

QString TxProcessingSettings::validate(const Eq& v)
{
    if (!within(v.preampDb, -kMaxEqPreampDb, kMaxEqPreampDb))
        return QStringLiteral("preamp out of range");
    if (v.bands.size() < static_cast<std::size_t>(kMinEqBands)
        || v.bands.size() > static_cast<std::size_t>(kMaxEqBands))
        return QStringLiteral("band count out of range");
    for (std::size_t i = 0; i < v.bands.size(); ++i) {
        if (!within(v.bands[i].hz, 0.0, kDspRateHz / 2.0))
            return QStringLiteral("band frequency out of range");
        if (!within(v.bands[i].gainDb, -kMaxEqGainDb, kMaxEqGainDb))
            return QStringLiteral("band gain out of range");
        if (i > 0 && v.bands[i].hz <= v.bands[i - 1].hz)
            return QStringLiteral("band frequencies not rising");
    }
    return {};
}

QString TxProcessingSettings::validate(const Leveler& v)
{
    if (!within(v.maxGainDb, 0.0, kMaxLevelerGainDb))
        return QStringLiteral("max gain out of range");
    if (v.attackMs < kMinLevelerAttackMs || v.attackMs > kMaxLevelerAttackMs)
        return QStringLiteral("attack out of range");
    if (v.decayMs < kMinLevelerDecayMs || v.decayMs > kMaxLevelerDecayMs)
        return QStringLiteral("decay out of range");
    return {};
}

QString TxProcessingSettings::validate(const Cfc& v)
{
    if (!within(v.precompDb, 0.0, kMaxCfcPrecompDb))
        return QStringLiteral("precomp out of range");
    if (!within(v.postEqPreDb, -kMaxCfcPostEqDb, kMaxCfcPostEqDb))
        return QStringLiteral("post-EQ gain out of range");
    if (v.points.size() < static_cast<std::size_t>(kMinCfcPoints)
        || v.points.size() > static_cast<std::size_t>(kMaxCfcPoints))
        return QStringLiteral("point count out of range");
    for (std::size_t i = 0; i < v.points.size(); ++i) {
        const CfcPoint& p = v.points[i];
        if (!std::isfinite(p.hz) || p.hz <= 0.0 || p.hz >= kDspRateHz / 2.0)
            return QStringLiteral("point frequency out of range");
        if (!within(p.compressDb, 0.0, kMaxCfcCompressDb))
            return QStringLiteral("point compression out of range");
        if (!within(p.postEqDb, -kMaxCfcPostEqDb, kMaxCfcPostEqDb))
            return QStringLiteral("point post-EQ out of range");
        if (i > 0 && p.hz <= v.points[i - 1].hz)
            return QStringLiteral("point frequencies not rising");
    }
    return {};
}

QString TxProcessingSettings::validate(const Compressor& v)
{
    return within(v.gainDb, 0.0, kMaxCompressorGainDb) ? QString()
                                                       : QStringLiteral("gain out of range");
}

QString TxProcessingSettings::validate() const
{
    const std::pair<QLatin1String, QString> all[] = {
        {kPhaseRotator, validate(phaseRotator)}, {kEq, validate(eq)},
        {kLeveler, validate(leveler)},           {kCfc, validate(cfc)},
        {kCompressor, validate(compressor)},
    };
    for (const auto& [name, why] : all) {
        if (!why.isEmpty())
            return QStringLiteral("%1: %2").arg(name, why);
    }
    return {};
}

TxProcessingSettings TxProcessingSettings::fromJson(const QJsonObject& doc, QStringList* issues)
{
    TxProcessingSettings out;
    {
        Reader r = readerFor(doc, kPhaseRotator);
        PhaseRotator v;
        r.read(kWanted, v.wanted);
        r.read(QLatin1String("cornerHz"), v.cornerHz);
        r.read(QLatin1String("stages"), v.stages);
        out.phaseRotator = accept(r, v, kPhaseRotator, validate(v), issues);
    }
    {
        Reader r = readerFor(doc, kEq);
        Eq v;
        r.read(kWanted, v.wanted);
        r.read(QLatin1String("preampDb"), v.preampDb);
        bool present = false;
        const QJsonArray bands = r.list(kBands, present);
        if (present)
            v.bands.clear();
        for (const QJsonValue& e : bands) {
            Reader er = elementReader(e);
            EqBand b;
            er.read(kHz, b.hz);
            er.read(QLatin1String("gainDb"), b.gainDb);
            r.ok = r.ok && er.ok;
            v.bands.push_back(b);
        }
        out.eq = accept(r, v, kEq, validate(v), issues);
    }
    {
        Reader r = readerFor(doc, kLeveler);
        Leveler v;
        r.read(kWanted, v.wanted);
        r.read(QLatin1String("maxGainDb"), v.maxGainDb);
        r.read(QLatin1String("attackMs"), v.attackMs);
        r.read(QLatin1String("decayMs"), v.decayMs);
        out.leveler = accept(r, v, kLeveler, validate(v), issues);
    }
    {
        Reader r = readerFor(doc, kCfc);
        Cfc v;
        r.read(kWanted, v.wanted);
        r.read(QLatin1String("precompDb"), v.precompDb);
        r.read(QLatin1String("postEqEnabled"), v.postEqEnabled);
        r.read(QLatin1String("postEqPreDb"), v.postEqPreDb);
        bool present = false;
        const QJsonArray points = r.list(kPoints, present);
        if (present)
            v.points.clear();
        for (const QJsonValue& e : points) {
            Reader er = elementReader(e);
            CfcPoint p;
            er.read(kHz, p.hz);
            er.read(QLatin1String("compressDb"), p.compressDb);
            er.read(QLatin1String("postEqDb"), p.postEqDb);
            r.ok = r.ok && er.ok;
            v.points.push_back(p);
        }
        out.cfc = accept(r, v, kCfc, validate(v), issues);
    }
    {
        Reader r = readerFor(doc, kCompressor);
        Compressor v;
        r.read(kWanted, v.wanted);
        r.read(QLatin1String("gainDb"), v.gainDb);
        out.compressor = accept(r, v, kCompressor, validate(v), issues);
    }
    {
        Reader r = readerFor(doc, kCessb);
        Cessb v;
        r.read(kWanted, v.wanted);
        out.cessb = accept(r, v, kCessb, QString(), issues);
    }
    return out;
}

void TxProcessingSettings::mergeInto(QJsonObject& doc, const TxProcessingSettings& next)
{
    const TxProcessingSettings was = fromJson(doc);
    if (next.phaseRotator != was.phaseRotator) {
        update(doc, kPhaseRotator, [&v = next.phaseRotator](QJsonObject& o) {
            o[kWanted] = v.wanted;
            o[QLatin1String("cornerHz")] = v.cornerHz;
            o[QLatin1String("stages")] = v.stages;
        });
    }
    if (next.eq != was.eq) {
        update(doc, kEq, [&v = next.eq](QJsonObject& o) {
            o[kWanted] = v.wanted;
            o[QLatin1String("preampDb")] = v.preampDb;
            QJsonArray bands;
            for (const EqBand& b : v.bands)
                bands.append(QJsonObject{{kHz, b.hz}, {QLatin1String("gainDb"), b.gainDb}});
            o[kBands] = bands;
        });
    }
    if (next.leveler != was.leveler) {
        update(doc, kLeveler, [&v = next.leveler](QJsonObject& o) {
            o[kWanted] = v.wanted;
            o[QLatin1String("maxGainDb")] = v.maxGainDb;
            o[QLatin1String("attackMs")] = v.attackMs;
            o[QLatin1String("decayMs")] = v.decayMs;
        });
    }
    if (next.cfc != was.cfc) {
        update(doc, kCfc, [&v = next.cfc](QJsonObject& o) {
            o[kWanted] = v.wanted;
            o[QLatin1String("precompDb")] = v.precompDb;
            o[QLatin1String("postEqEnabled")] = v.postEqEnabled;
            o[QLatin1String("postEqPreDb")] = v.postEqPreDb;
            QJsonArray points;
            for (const CfcPoint& p : v.points) {
                points.append(QJsonObject{{kHz, p.hz},
                                          {QLatin1String("compressDb"), p.compressDb},
                                          {QLatin1String("postEqDb"), p.postEqDb}});
            }
            o[kPoints] = points;
        });
    }
    if (next.compressor != was.compressor) {
        update(doc, kCompressor, [&v = next.compressor](QJsonObject& o) {
            o[kWanted] = v.wanted;
            o[QLatin1String("gainDb")] = v.gainDb;
        });
    }
    if (next.cessb != was.cessb) {
        update(doc, kCessb, [&v = next.cessb](QJsonObject& o) { o[kWanted] = v.wanted; });
    }
}

TxProcessingSettings TxProcessingSettings::load(const RadioSettingsScope& scope,
                                                LoadStatus* status, QStringList* issues)
{
    const auto done = [status](LoadStatus s) {
        if (status)
            *status = s;
        return TxProcessingSettings{};
    };
    if (!scope.isValid() || scope.radioId().isEmpty())
        return done(LoadStatus::NoSerial);
    int version = 0;
    AppSettings::FeatureReadStatus read = AppSettings::FeatureReadStatus::Unavailable;
    const QJsonObject doc = scope.featureExact(QLatin1String(kFeature), &version, &read);
    if (read == AppSettings::FeatureReadStatus::Missing)
        return done(LoadStatus::Missing);
    // Before Corrupt: a newer schema may not parse as this build expects.
    if (version > kSchemaVersion) {
        qWarning("TxProcessingSettings: stored schema %d is newer than %d; all stages off",
                 version, kSchemaVersion);
        return done(LoadStatus::NewerSchema);
    }
    if (read != AppSettings::FeatureReadStatus::Present)
        return done(LoadStatus::Unreadable);
    if (status)
        *status = LoadStatus::Loaded;
    return fromJson(doc, issues);
}

TxProcessingSettings::SaveResult TxProcessingSettings::save(const RadioSettingsScope& scope,
                                                            const TxProcessingSettings& next)
{
    // An empty radio_id row is the family-wide default for every HL2.
    if (!scope.isValid() || scope.radioId().isEmpty())
        return SaveResult::NoSerial;
    if (const QString why = next.validate(); !why.isEmpty()) {
        qWarning("TxProcessingSettings: not saving, %s", qPrintable(why));
        return SaveResult::Invalid;
    }
    int version = 0;
    AppSettings::FeatureReadStatus read = AppSettings::FeatureReadStatus::Unavailable;
    const QJsonObject before = scope.featureExact(QLatin1String(kFeature), &version, &read);
    if (version > kSchemaVersion) {
        qWarning("TxProcessingSettings: not overwriting schema %d", version);
        return SaveResult::NewerSchema;
    }
    if (read == AppSettings::FeatureReadStatus::Corrupt
        || read == AppSettings::FeatureReadStatus::Unavailable) {
        qWarning("TxProcessingSettings: not overwriting an unreadable document");
        return SaveResult::Unreadable;
    }
    QJsonObject doc = before;
    mergeInto(doc, next);
    if (doc == before)
        return SaveResult::Unchanged;
    if (!scope.setFeature(QLatin1String(kFeature), kSchemaVersion, doc)) {
        qWarning("TxProcessingSettings: settings did not persist");
        return SaveResult::WriteFailed;
    }
    AppSettings::instance().save();
    return SaveResult::Saved;
}

}  // namespace AetherSDR
