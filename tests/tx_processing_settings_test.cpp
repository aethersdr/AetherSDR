// The per-radio `TxProcessing` document: everything off by default, every range
// refused just outside and accepted just inside, invalid functions load as off,
// and the store rules (no serial, newer schema, unreadable, unknown fields).
// Socket-free; a private settings profile.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/RadioSettingsScope.h"
#include "core/SettingsDatabase.h"
#include "core/SettingsPaths.h"
#include "core/TxProcessingSettings.h"

#include <QCoreApplication>
#include <QJsonArray>

#include <cstdio>
#include <limits>
#include <utility>

using namespace AetherSDR;
using S = TxProcessingSettings;
using Load = S::LoadStatus;
using Save = S::SaveResult;

namespace {
int g_failures = 0;
int g_checks = 0;

void check(bool ok, const QString& what)
{
    ++g_checks;
    if (!ok) {
        std::printf("[FAIL] %s\n", qPrintable(what));
        ++g_failures;
    }
}

constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

// One field of one function: accepted at `lo` and `hi`, refused at `below`,
// `above` and (a double) at NaN and infinity.
template <typename Fn, typename T>
void range(const char* name, T Fn::*field, T lo, T hi, T below, T above)
{
    const auto valid = [field](T v) {
        Fn fn;
        fn.*field = v;
        return S::validate(fn).isEmpty();
    };
    check(valid(lo) && valid(hi), QString("%1 accepts its ends").arg(name));
    check(!valid(below), QString("%1 refuses below").arg(name));
    check(!valid(above), QString("%1 refuses above").arg(name));
    if constexpr (std::is_floating_point_v<T>) {
        check(!valid(kNan) && !valid(kInf) && !valid(-kInf),
              QString("%1 refuses non-finite").arg(name));
    }
}

std::vector<S::EqBand> eqBands(int n)
{
    std::vector<S::EqBand> v;
    for (int i = 0; i < n; ++i)
        v.push_back({100.0 * i, 0.0});
    return v;
}
std::vector<S::CfcPoint> cfcPoints(int n)
{
    std::vector<S::CfcPoint> v;
    for (int i = 0; i < n; ++i)
        v.push_back({100.0 * (i + 1), 0.0, 0.0});
    return v;
}

void ranges()
{
    check(S{}.validate().isEmpty(), "the defaults are valid");
    range("corner", &S::PhaseRotator::cornerHz, 50.0, 2000.0, 49.9, 2000.1);
    range("rotator stages", &S::PhaseRotator::stages, 1, 16, 0, 17);
    range("eq preamp", &S::Eq::preampDb, -24.0, 24.0, -24.1, 24.1);
    range("leveler gain", &S::Leveler::maxGainDb, 0.0, 20.0, -0.1, 20.1);
    range("leveler attack", &S::Leveler::attackMs, 1, 10, 0, 11);
    range("leveler decay", &S::Leveler::decayMs, 1, 5000, 0, 5001);
    range("cfc precomp", &S::Cfc::precompDb, 0.0, 16.0, -0.1, 16.1);
    range("cfc post-EQ pre", &S::Cfc::postEqPreDb, -24.0, 24.0, -24.1, 24.1);
    range("compressor gain", &S::Compressor::gainDb, 0.0, 20.0, -0.1, 20.1);

    const auto eqOk = [](std::vector<S::EqBand> b) {
        S::Eq e;
        e.bands = std::move(b);
        return S::validate(e).isEmpty();
    };
    check(!eqOk(eqBands(0)) && !eqOk(eqBands(3)), "under 4 bands is refused, WDSP ignores it");
    check(eqOk(eqBands(4)) && eqOk(eqBands(64)), "4..64 bands");
    check(!eqOk(eqBands(65)), "65 bands refused");
    const auto eqWith = [&eqOk](S::EqBand last) {
        auto b = eqBands(4);
        b.back() = last;
        return eqOk(std::move(b));
    };
    check(eqWith({24000.0, 24.0}) && eqWith({24000.0, -24.0}), "EQ reaches fs/2 and +/-24 dB");
    check(!eqWith({24000.1, 0.0}), "EQ above fs/2 refused");
    check(!eqWith({1000.0, 24.1}) && !eqWith({1000.0, -24.1}) && !eqWith({1000.0, kNan})
              && !eqWith({kNan, 0.0}), "EQ gain and frequency bounded");
    check(!eqWith({200.0, 0.0}), "a repeated EQ frequency refused");
    check(!eqWith({150.0, 0.0}), "EQ frequencies out of order refused");
    auto negative = eqBands(4);
    negative.front().hz = -1.0;
    check(!eqOk(negative), "a negative EQ frequency refused");

    const auto cfcOk = [](std::vector<S::CfcPoint> p) {
        S::Cfc c;
        c.points = std::move(p);
        return S::validate(c).isEmpty();
    };
    check(!cfcOk(cfcPoints(0)), "no CFC point refused");
    check(cfcOk(cfcPoints(1)) && cfcOk(cfcPoints(64)), "1..64 CFC points");
    check(!cfcOk(cfcPoints(65)), "65 CFC points refused");
    check(cfcOk({{23999.9, 16.0, 24.0}}) && cfcOk({{0.1, 0.0, -24.0}}), "CFC ends accepted");
    check(!cfcOk({{24000.0, 0.0, 0.0}}), "a CFC point AT fs/2 refused: WDSP outputs NaN");
    check(!cfcOk({{24001.0, 0.0, 0.0}}) && !cfcOk({{0.0, 0.0, 0.0}})
              && !cfcOk({{kNan, 0.0, 0.0}}), "CFC frequency bounded");
    check(!cfcOk({{100.0, -0.1, 0.0}}) && !cfcOk({{100.0, 16.1, 0.0}})
              && !cfcOk({{100.0, kNan, 0.0}}), "CFC compression bounded");
    check(!cfcOk({{100.0, 0.0, 24.1}}) && !cfcOk({{100.0, 0.0, -24.1}})
              && !cfcOk({{100.0, 0.0, kNan}}), "CFC post-EQ bounded");
    check(!cfcOk({{200.0, 0.0, 0.0}, {200.0, 0.0, 0.0}})
              && !cfcOk({{200.0, 0.0, 0.0}, {100.0, 0.0, 0.0}}), "CFC frequencies must rise");

    // The whole document is refused when any function is.
    S s;
    s.phaseRotator.stages = 0;
    check(s.validate().startsWith("phaseRotator"), "validate() names the rotator");
    s = {};
    s.eq.bands.clear();
    check(s.validate().startsWith("eq"), "validate() names the EQ");
    s = {};
    s.leveler.attackMs = 0;
    check(s.validate().startsWith("leveler"), "validate() names the leveler");
    s = {};
    s.cfc.points.clear();
    check(s.validate().startsWith("cfc"), "validate() names the CFC");
    s = {};
    s.compressor.gainDb = 99;
    check(s.validate().startsWith("compressor"), "validate() names the compressor");
}

bool allOff(const S& s)
{
    return !s.phaseRotator.wanted && !s.eq.wanted && !s.leveler.wanted && !s.cfc.wanted
        && !s.compressor.wanted && !s.cessb.wanted;
}

S everyFieldMoved()
{
    S s;
    s.phaseRotator = {true, 400.0, 6};
    s.eq = {true, -3.0, {{0.0, 1.0}, {500.0, 2.0}, {5000.0, -3.0}, {20000.0, 0.5}, {24000.0, 0.0}}};
    s.leveler = {true, 12.5, 4, 750};
    s.cfc = {true, 3.5, true, -2.0, {{300.0, 5.0, 1.0}, {2500.0, 8.0, -1.0}}};
    s.compressor = {true, 7.0};
    s.cessb = {true};
    return s;
}

QJsonObject whole(const S& s)
{
    QJsonObject doc;
    S::mergeInto(doc, s);
    return doc;
}

void json()
{
    check(allOff(S{}), "a new document has every function off");
    check(S::fromJson({}) == S{}, "an empty document is the defaults");
    const S moved = everyFieldMoved();
    check(moved.validate().isEmpty(), "the round-trip fixture is valid");
    check(S::fromJson(whole(moved)) == moved, "every field round trips");
    check(whole(S{}).isEmpty(), "defaults write nothing");

    // A single field of each function, the rest absent: defaults fill in.
    const S partial = S::fromJson({{"leveler", QJsonObject{{"wanted", true}}}});
    S want;
    want.leveler.wanted = true;
    check(partial == want, "an absent field takes its default");

    // Every stored field, spoiled in turn: its function loads off and is named,
    // every other function still loads.
    const QJsonObject good = whole(moved);
    check(good.size() == 6, "six functions stored");
    const QJsonValue bad[] = {QJsonValue("x"), QJsonValue(QJsonValue::Null), QJsonValue(-1.0e9),
                              QJsonValue(QJsonObject{}), QJsonValue(QJsonArray{"x"})};
    for (auto f = good.begin(); f != good.end(); ++f) {
        QStringList spots = f.value().toObject().keys();
        for (const QString& key : std::as_const(spots)) {
            for (const QJsonValue& v : bad) {
                QJsonObject doc = good;
                QJsonObject fn = f.value().toObject();
                fn[key] = v;
                doc[f.key()] = fn;
                QStringList issues;
                const S got = S::fromJson(doc, &issues);
                QJsonObject rest = good;
                rest.remove(f.key());
                check(got == S::fromJson(rest) && issues.size() == 1
                          && issues.value(0).startsWith(f.key()),
                      QString("%1.%2 spoiled: that function off, the others kept")
                          .arg(f.key(), key));
            }
        }
        // The function itself is not an object.
        QJsonObject doc = good;
        doc[f.key()] = 5;
        QStringList issues;
        check(S::fromJson(doc, &issues) != moved && issues.size() == 1,
              f.key() + " not an object: off");
    }
    // An element without a frequency, and a fraction where a count belongs.
    QJsonObject doc = good;
    QJsonObject eq = doc["eq"].toObject();
    QJsonArray bands = eq["bands"].toArray();
    bands[0] = QJsonObject{{"gainDb", 1.0}};
    eq["bands"] = bands;
    doc["eq"] = eq;
    check(S::fromJson(doc).eq == S::Eq{}, "a band without hz: the EQ is off");
    doc = good;
    QJsonObject lev = doc["leveler"].toObject();
    lev["attackMs"] = 1.5;
    doc["leveler"] = lev;
    check(S::fromJson(doc).leveler == S::Leveler{}, "a fractional attack: the leveler is off");

    // Unknown fields, top level and nested, survive a change to that function.
    doc = good;
    doc["futureStage"] = QJsonObject{{"wanted", true}};
    lev = doc["leveler"].toObject();
    lev["hangMs"] = 250;
    doc["leveler"] = lev;
    S next = moved;
    next.leveler.decayMs = 900;
    S::mergeInto(doc, next);
    check(doc["futureStage"].toObject()["wanted"].toBool()
              && doc["leveler"].toObject()["hangMs"].toInt() == 250
              && doc["leveler"].toObject()["decayMs"].toInt() == 900,
          "unknown fields survive");
    // A function this build cannot read is left as stored until it is changed.
    QJsonObject spoiled = good;
    QJsonObject cfc = spoiled["cfc"].toObject();
    cfc["precompDb"] = "loud";
    spoiled["cfc"] = cfc;
    S loaded = S::fromJson(spoiled);
    loaded.compressor.gainDb = 1.0;
    S::mergeInto(spoiled, loaded);
    check(spoiled["cfc"].toObject() == cfc, "an unreadable function is not rewritten");
}

void store()
{
    const QString family = QStringLiteral("hl2");
    const RadioSettingsScope a(family, QStringLiteral("AA:BB:CC:DD:EE:01"));
    const RadioSettingsScope b(family, QStringLiteral("AA:BB:CC:DD:EE:02"));
    const RadioSettingsScope nobody(family, QString());
    const QString feature = QLatin1String(S::kFeature);
    Load status = Load::Loaded;

    check(S::load(a, &status) == S{} && status == Load::Missing, "nothing stored: defaults");
    check(S::save(a, S{}) == Save::Unchanged, "saving the defaults writes no row");
    S::load(a, &status);
    check(status == Load::Missing, "and indeed no row exists");

    const S moved = everyFieldMoved();
    check(S::save(a, moved) == Save::Saved, "saved");
    check(S::load(a, &status) == moved && status == Load::Loaded, "loaded back");
    check(S::save(a, moved) == Save::Unchanged, "an identical save is no write");
    check(S::load(b, &status) == S{} && status == Load::Missing, "the other radio is untouched");

    // No serial: neither write nor read, and a family-wide row turns nothing on.
    check(S::save(nobody, moved) == Save::NoSerial, "no serial: refused");
    check(nobody.featureExact(feature).isEmpty(), "and no family-wide row appeared");
    check(S::save(RadioSettingsScope::anonymousRadio(family), moved) == Save::NoSerial,
          "an anonymous radio has no row of its own either");
    check(S::save(RadioSettingsScope(), moved) == Save::NoSerial, "no family: refused");
    check(nobody.setFeature(feature, S::kSchemaVersion, whole(moved)), "a family row planted");
    check(S::load(nobody, &status) == S{} && status == Load::NoSerial, "no serial: all off");
    check(S::load(b, &status) == S{} && status == Load::Missing,
          "a family-wide row does not switch processing on for a radio");
    check(nobody.removeFeature(feature), "family row removed");

    // Invalid settings never reach the store.
    S invalid = moved;
    invalid.cfc.points.back().hz = 24000.0;
    check(S::save(a, invalid) == Save::Invalid && S::load(a) == moved, "invalid refused");

    // Unknown fields survive a save through the store.
    QJsonObject doc = a.featureExact(feature);
    doc["futureStage"] = 7;
    check(a.setFeature(feature, S::kSchemaVersion, doc), "a future field planted");
    S next = moved;
    next.cessb.wanted = false;
    check(S::save(a, next) == Save::Saved && a.featureExact(feature)["futureStage"].toInt() == 7,
          "a future field survives a save");

    // A newer schema: all off, not overwritten.
    check(b.setFeature(feature, S::kSchemaVersion + 1, whole(moved)), "a newer row planted");
    check(S::load(b, &status) == S{} && status == Load::NewerSchema, "newer schema: all off");
    check(S::save(b, next) == Save::NewerSchema, "newer schema: refused");
    int version = 0;
    check(b.featureExact(feature, &version) == whole(moved) && version == S::kSchemaVersion + 1,
          "and the newer row is intact");

    // A row that does not parse: all off, not overwritten.
    const QString rawId = QStringLiteral("AA:BB:CC:DD:EE:03");
    {
        SettingsDatabase raw;
        check(raw.open(SettingsPaths::databasePath())
                  && raw.upsertRadioFeature(family, rawId, feature, S::kSchemaVersion, "{not json"),
              "a corrupt row planted");
        raw.close();
    }
    const RadioSettingsScope c(family, rawId);
    check(S::load(c, &status) == S{} && status == Load::Unreadable, "corrupt row: all off");
    check(S::save(c, next) == Save::Unreadable, "corrupt row: not overwritten");
}
}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-tx-processing-settings"));
    if (!profile.isValid())
        return 1;
    QCoreApplication app(argc, argv);
    ranges();
    json();
    // Before the store is loaded a write must be refused, not lost.
    const RadioSettingsScope early(QStringLiteral("hl2"), QStringLiteral("AA:BB:CC:DD:EE:09"));
    check(S::save(early, everyFieldMoved()) == Save::Unreadable, "no open store: refused");
    Load status = Load::Loaded;
    check(S::load(early, &status) == S{} && status == Load::Unreadable, "no open store: all off");
    AppSettings::instance().load();
    store();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
