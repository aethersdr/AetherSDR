// FFT FPS, the dBm range and the waterfall rate's declared owner in the
// per-radio ClientDisplay document, against the real settings store: round trip, declared ownership read off real
// backends, refusals, schema, coexistence with other tables, the pending-write
// key.
// SOURCE TEXT, last block only: the order and presence of the save and restore
// calls inside MainWindow methods, which link into no test.

#include "TestSettingsProfile.h"
#include "core/ClientDisplaySettings.h"
#include "core/DbmRangePlausibility.h"
#include "core/backends/RadioCapabilities.h"
#include "core/backends/anan/AnanBackend.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/sim/SimBackend.h"
#ifdef AETHER_BACKEND_RTL
#include "core/backends/rtl/RtlSdrBackend.h"
#endif
#include "gui/DeferredSettingsWrites.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonObject>
#include <QRegularExpression>

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>

using namespace AetherSDR;
using CDS = AetherSDR::ClientDisplaySettings;

static int g_failed = 0;
static void check(bool ok, const char* name)
{
    if (!ok) {
        ++g_failed;
        std::fprintf(stderr, "FAIL: %s\n", name);
    }
}

static QString readSource(const char* relative)
{
    QFile file(QStringLiteral(AETHER_SOURCE_DIR) + QLatin1Char('/')
               + QLatin1String(relative));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

// Source-text order. indexOf() is -1 for an absent literal, which compares as
// "before" anything: both literals must be present for an order to hold.
static bool precedes(const QString& text, const char* first, const char* second)
{
    const qsizetype a = text.indexOf(QLatin1String(first));
    const qsizetype b = text.indexOf(QLatin1String(second));
    return a >= 0 && b >= 0 && a < b;
}

// `second` occurs after `first`, starting fewer than `maxGap` characters on.
static bool followsWithin(const QString& text, const char* first,
                          const char* second, qsizetype maxGap)
{
    const qsizetype a = text.indexOf(QLatin1String(first));
    const qsizetype b = a < 0 ? -1 : text.indexOf(QLatin1String(second), a);
    return a >= 0 && b > a && b - a < maxGap;
}

// The block that opens at the first '{' at or after `from`, braces included;
// empty when there is none.
static QString blockAt(const QString& text, qsizetype from)
{
    const qsizetype open = from < 0 ? -1 : text.indexOf(QLatin1Char('{'), from);
    int depth = 0;
    for (qsizetype i = open; open >= 0 && i < text.size(); ++i) {
        if (text.at(i) == QLatin1Char('{')) {
            ++depth;
        } else if (text.at(i) == QLatin1Char('}') && --depth == 0) {
            return text.mid(open, i - open + 1);
        }
    }
    return {};
}

static bool sameRange(const std::optional<CDS::DbmRange>& got, float min, float max)
{
    return got && got->minDbm == min && got->maxDbm == max;
}

// One family's declaration against the real store. An opt-in family stores and
// reads back; an opt-out family neither writes nor reads, and a document already
// under its identity comes through byte for byte.
static void checkDeclaredOwner(const RadioCapabilities& caps, const char* family,
                               bool expectFps, bool expectRange, bool expectRate)
{
    const QString feature = QStringLiteral("ClientDisplay");
    const QByteArray name(family);
    const auto label = [&name](const char* what) -> QByteArray {
        return name + QByteArrayLiteral(": ") + QByteArray(what);
    };
    const bool ownsFps = caps.clientPersistsPanFrameRate();
    const bool ownsRange = caps.clientPersistsDbmRange();
    check(ownsFps == expectFps, label("FFT FPS owner as declared").constData());
    check(ownsRange == expectRange, label("dBm range owner as declared").constData());
    const bool ownsRate = caps.clientPersistsPanWaterfallRate();
    check(ownsRate == expectRate, label("waterfall rate owner as declared").constData());
    const bool ownsNothing = !expectFps && !expectRange && !expectRate;

    const RadioSettingsScope fresh(QString::fromLatin1(family), QStringLiteral("OWNER"));
    CDS::saveFftFps(fresh, 0, ownsFps, 12);
    CDS::saveDbmRange(fresh, 0, ownsRange, -122.19f, -2.19f);
    check((CDS::fftFps(fresh, 0, ownsFps) == 12) == expectFps,
          label("FFT FPS is stored and restored only by its owner").constData());
    check(sameRange(CDS::dbmRange(fresh, 0, ownsRange), -122.19f, -2.19f) == expectRange,
          label("the dBm range is stored and restored only by its owner").constData());
    CDS::saveWaterfallRate(fresh, 0, ownsRate, 63);
    check((CDS::waterfallRate(fresh, 0, ownsRate) == 63) == expectRate,
          label("the waterfall rate is stored and restored only by its owner").constData());
    if (ownsNothing) {
        check(fresh.featureExact(feature).isEmpty(),
              label("no document is created").constData());
    }
    fresh.removeFeature(feature);

    // A document that already holds all three rows (another build, another owner).
    const RadioSettingsScope held(QString::fromLatin1(family), QStringLiteral("HELD"));
    const QJsonObject before{
        {QStringLiteral("fftFps"), QJsonObject{{QStringLiteral("0"), 30}}},
        {QStringLiteral("waterfallRates"), QJsonObject{{QStringLiteral("0"), 41}}},
        {QStringLiteral("dbmRanges"),
         QJsonObject{{QStringLiteral("0"), QJsonObject{{QStringLiteral("min"), -110.0},
                                                       {QStringLiteral("max"), -20.0}}}}}};
    check(held.setFeature(feature, 1, before), label("held fixture stored").constData());
    check((CDS::fftFps(held, 0, ownsFps) == 30) == expectFps,
          label("a held FFT FPS is read only by its owner").constData());
    check(sameRange(CDS::dbmRange(held, 0, ownsRange), -110.0f, -20.0f) == expectRange,
          label("a held dBm range is read only by its owner").constData());
    check((CDS::waterfallRate(held, 0, ownsRate) == 41) == expectRate,
          label("a held waterfall rate is read only by its owner").constData());
    CDS::saveFftFps(held, 0, ownsFps, 12);
    CDS::saveDbmRange(held, 0, ownsRange, -122.19f, -2.19f);
    CDS::saveWaterfallRate(held, 0, ownsRate, 63);
    check((CDS::waterfallRate(held, 0, true) == 63) == expectRate,
          label("a held waterfall rate is rewritten only by its owner").constData());
    check((held.featureExact(feature) == before) == ownsNothing,
          label("a held document is rewritten only by its owner").constData());
    check(held.removeFeature(feature), label("held fixture removed").constData());
}

int main(int argc, char** argv)
{
    // Before QCoreApplication: the backends constructed below read AppSettings.
    TestSettingsProfile profile(QStringLiteral("client-display-pan-settings"));
    if (!profile.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    const QString feature = QStringLiteral("ClientDisplay");
    const RadioSettingsScope a(QStringLiteral("hl2"), QStringLiteral("A"));
    const RadioSettingsScope b(QStringLiteral("hl2"), QStringLiteral("B"));
    const RadioSettingsScope flex(QStringLiteral("flex"), QStringLiteral("A"));
    const RadioSettingsScope unknown(QStringLiteral("hl2"), {});

    // 1. Round trip, per pan slot and per radio. The observed values.
    check(!CDS::fftFps(a, 0, true) && !CDS::dbmRange(a, 0, true),
          "nothing stored reads as unconfigured, not as a default");
    CDS::saveFftFps(a, 0, true, 12);
    CDS::saveDbmRange(a, 0, true, -122.19f, -2.19f);
    check(CDS::fftFps(a, 0, true) == 12, "FFT FPS 12 comes back as 12");
    check(sameRange(CDS::dbmRange(a, 0, true), -122.19f, -2.19f),
          "the dBm range -122.19..-2.19 comes back exactly");

    CDS::saveFftFps(a, 1, true, 30);
    check(CDS::fftFps(a, 1, true) == 30 && CDS::fftFps(a, 0, true) == 12,
          "pan slots are separate");
    check(!CDS::dbmRange(a, 1, true),
          "a slot that stored one field has not stored the other");
    check(!CDS::fftFps(b, 0, true) && !CDS::dbmRange(b, 0, true),
          "radio identities are separate");
    check(!CDS::fftFps(a, -1, true), "a negative pan slot reads nothing");

    // The boundaries of the Display panel's sliders are themselves storable.
    CDS::saveFftFps(b, 2, true, CDS::kFftFpsMin);
    check(CDS::fftFps(b, 2, true) == CDS::kFftFpsMin, "the slider minimum round-trips");
    CDS::saveFftFps(b, 2, true, CDS::kFftFpsMax);
    check(CDS::fftFps(b, 2, true) == CDS::kFftFpsMax, "the slider maximum round-trips");
    check(b.removeFeature(feature), "fixture row removed");

    // 2. A radio that owns its display state: no write, no restore.
    CDS::saveFftFps(flex, 0, false, 12);
    CDS::saveDbmRange(flex, 0, false, -122.19f, -2.19f);
    check(flex.featureExact(feature).isEmpty(),
          "a radio-owned FFT FPS and dBm range are never saved");
    check(!CDS::fftFps(a, 0, false) && !CDS::dbmRange(a, 0, false),
          "and never restored, even from a document that holds them");
    CDS::saveFftFps(unknown, 0, true, 12);
    CDS::saveDbmRange(unknown, 0, true, -122.19f, -2.19f);
    check(unknown.featureExact(feature).isEmpty(),
          "an unknown identity never writes the family default");

    // 3. Who owns FFT FPS, the dBm range and the waterfall rate: each backend's
    // own declaration, read through the accessors the wiring calls. The HL2
    // opts in to all three, the ANAN to the range and the rate; every backend
    // with no radio-side display engine owns the rate, and a Flex owns none.
    {
        hl2::Hl2Backend hl2Backend;
        checkDeclaredOwner(hl2Backend.capabilities(), "hl2", true, true, true);
        icom::IcomCivBackend icomBackend;
        const RadioCapabilities icomCaps = icomBackend.capabilities();
        checkDeclaredOwner(icomCaps, "icom", false, false, true);
        anan::AnanBackend ananBackend;
        checkDeclaredOwner(ananBackend.capabilities(), "anan", false, true, true);
        SimBackend simBackend;
        checkDeclaredOwner(simBackend.capabilities(), "sim", false, false, true);
#ifdef AETHER_BACKEND_RTL
        rtl::RtlSdrBackend rtlBackend;
        checkDeclaredOwner(rtlBackend.capabilities(), "rtl", false, false, true);
#endif
        FlexBackend flexBackend;
        checkDeclaredOwner(flexBackend.capabilities(), "flex", false, false, false);
        checkDeclaredOwner(RadioCapabilities{}, "undeclared", false, false, false);

        // Engaged with false is a stated "no": nothing stored, nothing restored.
        RadioCapabilities declinedRate;
        declinedRate.panWaterfallRateShaping = PanWaterfallRateShaping{false};
        checkDeclaredOwner(declinedRate, "rate-declined", false, false, false);
        RadioCapabilities ownedRate;
        ownedRate.panWaterfallRateShaping = PanWaterfallRateShaping{true};
        checkDeclaredOwner(ownedRate, "rate-owned", false, false, true);

        // The rate has its own record: owning it leaves FFT FPS undeclared.
        check(icomCaps.panWaterfallRateShaping.has_value()
                  && !icomCaps.panFrameRateShaping.has_value(),
              "the waterfall rate owner does not engage the FFT FPS record");

        // Absolute bins and no declaration own nothing: bins are not the
        // declaration.
        RadioCapabilities undeclaredRange;
        PanAmplitudeModel absoluteOnly;
        absoluteOnly.binsAbsolute = true;
        undeclaredRange.panAmplitude = absoluteOnly;
        check(undeclaredRange.panBinsAbsolute() && !undeclaredRange.clientPersistsDbmRange(),
              "absolute bins without a range owner own nothing");

        // The range declaration counts only with absolute bins.
        RadioCapabilities relative;
        PanAmplitudeModel amplitude;
        amplitude.clientPersistsDbmRange = true;
        relative.panAmplitude = amplitude;
        check(!relative.clientPersistsDbmRange(),
              "a range owner declared over relative bins owns nothing");
        amplitude.binsAbsolute = true;
        relative.panAmplitude = amplitude;
        check(relative.clientPersistsDbmRange(),
              "control: the same declaration over absolute bins does");
    }

    // 4. Refused on the way in ...
    CDS::saveFftFps(a, 0, true, CDS::kFftFpsMin - 1);
    CDS::saveFftFps(a, 0, true, CDS::kFftFpsMax + 1);
    CDS::saveDbmRange(a, 0, true, -1882.0f, -1792.0f);   // the IC-9700 ratchet
    CDS::saveDbmRange(a, 0, true, -100.0f, -95.0f);      // 5 dB: below the minimum
    CDS::saveDbmRange(a, 0, true, -40.0f, -130.0f);      // inverted
    CDS::saveDbmRange(a, 0, true, std::numeric_limits<float>::quiet_NaN(), -40.0f);
    check(CDS::fftFps(a, 0, true) == 12
              && sameRange(CDS::dbmRange(a, 0, true), -122.19f, -2.19f),
          "out-of-range writes leave the stored values alone");
    // ... and on the way out: a row damaged or hand-edited behind our back.
    {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();
        QJsonObject doc = a.featureExact(feature);
        doc.insert(QStringLiteral("fftFps"),
                   QJsonObject{{QStringLiteral("0"), 12.5},
                               {QStringLiteral("1"), 400},
                               {QStringLiteral("2"), QStringLiteral("12")}});
        doc.insert(QStringLiteral("dbmRanges"),
                   QJsonObject{
                       {QStringLiteral("0"), QJsonObject{{QStringLiteral("min"), -1882.0},
                                                         {QStringLiteral("max"), -1792.0}}},
                       {QStringLiteral("1"), QJsonObject{{QStringLiteral("min"), -130.0}}},
                       {QStringLiteral("2"), QStringLiteral("-130..-40")},
                       {QStringLiteral("3"), QJsonObject{{QStringLiteral("min"), -1e308},
                                                         {QStringLiteral("max"), -40.0}}},
                       {QStringLiteral("4"), QJsonObject{{QStringLiteral("min"), -130.0},
                                                         {QStringLiteral("max"), 1e308}}},
                       {QStringLiteral("5"), QJsonObject{{QStringLiteral("min"), 1e308},
                                                         {QStringLiteral("max"), 0.0}}},
                       {QStringLiteral("6"), QJsonObject{{QStringLiteral("min"), nan},
                                                         {QStringLiteral("max"), -40.0}}},
                       {QStringLiteral("7"), QJsonObject{{QStringLiteral("min"), -inf},
                                                         {QStringLiteral("max"), -40.0}}},
                       {QStringLiteral("8"), QJsonObject{{QStringLiteral("min"), -130.0},
                                                         {QStringLiteral("max"), inf}}},
                       {QStringLiteral("9"), QJsonObject{{QStringLiteral("min"), -180.0000001},
                                                         {QStringLiteral("max"), -90.0}}}});
        check(a.setFeature(feature, 1, doc), "damaged fixture stored");
        check(!CDS::fftFps(a, 0, true), "a fractional FPS is rejected");
        check(!CDS::fftFps(a, 1, true), "an out-of-range FPS is rejected");
        check(!CDS::fftFps(a, 2, true), "a string FPS is rejected");
        check(!CDS::dbmRange(a, 0, true), "an implausible stored range is rejected");
        check(!CDS::dbmRange(a, 1, true), "a range missing its max is rejected");
        check(!CDS::dbmRange(a, 2, true), "a range that is not an object is rejected");
        // Stored doubles no float holds, through the real store and reader.
        check(!CDS::dbmRange(a, 3, true), "a stored min of -1e308 is rejected");
        check(!CDS::dbmRange(a, 4, true), "a stored max of 1e308 is rejected");
        check(!CDS::dbmRange(a, 5, true), "a stored min of 1e308 is rejected");
        check(!CDS::dbmRange(a, 6, true), "a stored NaN is rejected");
        check(!CDS::dbmRange(a, 7, true), "a stored -inf is rejected");
        check(!CDS::dbmRange(a, 8, true), "a stored +inf is rejected");
        check(sameRange(CDS::dbmRange(a, 9, true), -180.0f, -90.0f),
              "a stored double that narrows onto the bound still reads");
        check(a.removeFeature(feature), "damaged fixture removed");
    }

    // 5. A newer schema is not ours to read or replace.
    {
        const QJsonObject future{
            {QStringLiteral("fftFps"), QJsonObject{{QStringLiteral("0"), 30}}}};
        check(b.setFeature(feature, 2, future), "future fixture stored");
        CDS::saveFftFps(b, 0, true, 12);
        CDS::saveDbmRange(b, 0, true, -122.19f, -2.19f);
        check(!CDS::fftFps(b, 0, true), "future schema not interpreted");
        check(b.featureExact(feature) == future, "future schema not overwritten");
        check(b.removeFeature(feature), "future fixture removed");
    }

    // 6. One document, several tables, no schema bump.
    {
        // The waterfall rate plus a table this build does not read: neither
        // writer may drop the other's rows.
        const QJsonObject foreignAverages{
            {QStringLiteral("0"), QJsonObject{{QStringLiteral("average"), 40},
                                              {QStringLiteral("weighted"), true}}}};
        const QJsonObject older{
            {QStringLiteral("waterfallRates"), QJsonObject{{QStringLiteral("0"), 60}}},
            {QStringLiteral("fftAverages"), foreignAverages}};
        check(b.setFeature(feature, 1, older), "older-build fixture stored");
        CDS::saveFftFps(b, 0, true, 12);
        CDS::saveDbmRange(b, 0, true, -122.19f, -2.19f);
        check(CDS::waterfallRate(b, 0, true) == 60,
              "the waterfall rate survives the new tables being written");
        check(b.featureExact(feature).value(QStringLiteral("fftAverages")).toObject()
                  == foreignAverages,
              "a table this build does not know survives too, untouched");
        // And the other way: the waterfall writer, unchanged, keeps ours.
        CDS::saveWaterfallRate(b, 0, true, 73);
        check(CDS::waterfallRate(b, 0, true) == 73, "waterfall rate rewritten");
        check(CDS::fftFps(b, 0, true) == 12
                  && sameRange(CDS::dbmRange(b, 0, true), -122.19f, -2.19f),
              "the new tables survive the waterfall rate being written");
        int version = 0;
        b.featureExact(feature, &version);
        check(version == 1, "the document is still schema 1");
    }

    // 7. Two fields of one pan inside one deferral window.
    {
        const RadioSettingsScope c(QStringLiteral("hl2"), QStringLiteral("C"));
        const QString rateKey = CDS::pendingWriteKey(c, 0, "waterfallRate");
        const QString fpsKey = CDS::pendingWriteKey(c, 0, "fftFps");
        check(rateKey != fpsKey, "two fields of one pan have two keys");
        check(CDS::pendingWriteKey(c, 0, "fftFps") != CDS::pendingWriteKey(c, 1, "fftFps"),
              "two pans have two keys");
        check(CDS::pendingWriteKey(c, 0, "fftFps") != CDS::pendingWriteKey(a, 0, "fftFps"),
              "two radios have two keys");
        DeferredSettingsWrites pending;
        pending.schedule(rateKey, [c] { CDS::saveWaterfallRate(c, 0, true, 60); });
        pending.schedule(fpsKey, [c] { CDS::saveFftFps(c, 0, true, 12); });
        pending.schedule(fpsKey, [c] { CDS::saveFftFps(c, 0, true, 14); });
        pending.flush();
        check(CDS::waterfallRate(c, 0, true) == 60,
              "the waterfall rate was not replaced by the FPS edit beside it");
        check(CDS::fftFps(c, 0, true) == 14,
              "and the later of two FPS edits is the one stored");
    }

    // 7b. Per-pan spot marker visibility (#5711). Always client-owned;
    //     three ruling tests: round-trip + per-pan isolation, missing/non-bool
    //     reads as nullopt (default is applied by the caller via value_or), and
    //     coexistence with the other tables in the same document.
    {
        const RadioSettingsScope sp0(QStringLiteral("flex"), QStringLiteral("SPOTS-0"));
        const RadioSettingsScope sp1(QStringLiteral("flex"), QStringLiteral("SPOTS-1"));

        // Missing entry → nullopt.
        check(!CDS::spotMarkersOnPan(sp0, 0),
              "spot markers: missing entry reads as nullopt");
        check(!CDS::spotMarkersOnPan(sp0, 1),
              "spot markers: missing pan-1 entry reads as nullopt");

        // Round-trip false and true.
        CDS::saveSpotMarkersOnPan(sp0, 0, false);
        check(CDS::spotMarkersOnPan(sp0, 0) == false,
              "spot markers: false round-trips");
        CDS::saveSpotMarkersOnPan(sp0, 0, true);
        check(CDS::spotMarkersOnPan(sp0, 0) == true,
              "spot markers: true round-trips");

        // Per-pan isolation: writing pan 0 does not touch pan 1.
        CDS::saveSpotMarkersOnPan(sp0, 0, false);
        check(!CDS::spotMarkersOnPan(sp0, 1),
              "spot markers: pan 0 write does not touch pan 1");
        CDS::saveSpotMarkersOnPan(sp0, 1, true);
        check(CDS::spotMarkersOnPan(sp0, 0) == false
                  && CDS::spotMarkersOnPan(sp0, 1) == true,
              "spot markers: pan 0 and pan 1 are isolated");

        // Per-radio isolation.
        check(!CDS::spotMarkersOnPan(sp1, 0),
              "spot markers: radio identities are isolated");

        // Non-bool stored value → nullopt (hand-edited or future format).
        {
            QJsonObject doc = sp0.featureExact(feature);
            QJsonObject markers = doc.value(QStringLiteral("spotMarkers")).toObject();
            markers.insert(QStringLiteral("2"), 42);    // number, not bool
            markers.insert(QStringLiteral("3"), QStringLiteral("true"));  // string
            doc.insert(QStringLiteral("spotMarkers"), markers);
            check(sp0.setFeature(feature, 1, doc), "non-bool spot-markers fixture stored");
            check(!CDS::spotMarkersOnPan(sp0, 2),
                  "spot markers: a stored number is rejected");
            check(!CDS::spotMarkersOnPan(sp0, 3),
                  "spot markers: a stored string is rejected");
        }

        // Schema ≠ 1 → nullopt.
        {
            const QJsonObject future{{QStringLiteral("spotMarkers"),
                                      QJsonObject{{QStringLiteral("0"), false}}}};
            check(sp1.setFeature(feature, 2, future), "future spot-markers fixture stored");
            check(!CDS::spotMarkersOnPan(sp1, 0),
                  "spot markers: future schema reads as nullopt");
            check(sp1.featureExact(feature) == future,
                  "spot markers: future schema not overwritten");
            CDS::saveSpotMarkersOnPan(sp1, 0, true);
            check(sp1.featureExact(feature) == future,
                  "spot markers: future schema refuses our write");
            check(sp1.removeFeature(feature), "future spot-markers fixture removed");
        }

        // Coexistence: writing spotMarkers does not drop fftFps, and vice versa.
        {
            const RadioSettingsScope co(QStringLiteral("flex"), QStringLiteral("COEX"));
            CDS::saveFftFps(co, 0, true, 30);
            CDS::saveSpotMarkersOnPan(co, 0, false);
            check(CDS::fftFps(co, 0, true) == 30,
                  "spot markers: writing spotMarkers preserves fftFps in the same document");
            check(CDS::spotMarkersOnPan(co, 0) == false,
                  "spot markers: spotMarkers survives fftFps being present");
            CDS::saveFftFps(co, 0, true, 25);
            check(CDS::spotMarkersOnPan(co, 0) == false,
                  "spot markers: writing fftFps preserves spotMarkers");
            check(co.removeFeature(feature), "coexistence fixture removed");
        }

        // pendingWriteKey is unique across fields and pans.
        check(CDS::pendingWriteKey(sp0, 0, "spotMarkers")
                  != CDS::pendingWriteKey(sp0, 0, "fftFps"),
              "spot markers: pendingWriteKey differs from fftFps key");
        check(CDS::pendingWriteKey(sp0, 0, "spotMarkers")
                  != CDS::pendingWriteKey(sp0, 1, "spotMarkers"),
              "spot markers: pendingWriteKey differs across pan slots");
    }

    // The shared plausibility predicate, at the edges the store relies on.
    check(dbmRangeLooksPlausible(-130.0f, -40.0f), "the pan model's default is plausible");
    check(!dbmRangeLooksPlausible(-202.0f, -112.0f), "past -180 dBm is not");
    check(!dbmRangeLooksPlausible(-100.0f, -95.0f), "5 dB of range is not");
    // Which stored doubles may be narrowed to float at all.
    check(!dbmNarrowsToFloat(1e308) && !dbmNarrowsToFloat(-1e308),
          "a finite double past float's range is not narrowed");
    check(dbmNarrowsToFloat(static_cast<double>(std::numeric_limits<float>::max())),
          "float's own maximum is");
    check(dbmNarrowsToFloat(std::numeric_limits<double>::quiet_NaN())
              && dbmNarrowsToFloat(std::numeric_limits<double>::infinity()),
          "NaN and infinity convert as themselves; the plausibility test refuses them");

    // 8. SOURCE TEXT: call order inside MainWindow methods no test can construct.
    {
        const QString wiring = readSource("src/gui/MainWindow_Wiring.cpp");
        const QString session = readSource("src/gui/MainWindow_Session.cpp");
        check(!wiring.isEmpty() && !session.isEmpty(), "the two sources were read");

        // Controls for the two order helpers: an absent literal is no order.
        check(precedes(QStringLiteral("ab"), "a", "b") && !precedes(QStringLiteral("ba"), "a", "b")
                  && !precedes(QStringLiteral("b"), "a", "b") && !precedes(QStringLiteral("a"), "a", "b"),
              "control: precedes() needs both literals, in order");
        check(followsWithin(QStringLiteral("a.b"), "a", "b", 3)
                  && !followsWithin(QStringLiteral("a.b"), "a", "b", 2)
                  && !followsWithin(QStringLiteral("a."), "a", "b", 3)
                  && !followsWithin(QStringLiteral(".b"), "a", "b", 3),
              "control: followsWithin() needs both literals, inside the gap");

        // Restore, then seed: the request reads the widget.
        check(wiring.contains(QStringLiteral("ClientDisplaySettings::fftFps(")),
              "pan wiring reads the stored FFT FPS");
        check(precedes(wiring, "sw->setFftFps(*savedFps);",
                       "m_radioModel.requestPanDisplayRates(panId, sw->fftFps(),"),
              "pan wiring restores FFT FPS into the widget BEFORE it seeds the shaper");

        // The slider, the clone and the reset each save. Whole call statements:
        // the definition, a comment naming the function and a further call site
        // leave these alone; removing one of the three fails its own check.
        check(wiring.contains(QStringLiteral(
                  "scheduleClientFftFpsSave(tsw->panIndex(), v);")),
              "the FPS slider saves the operator's value on each pan it sets");
        check(wiring.contains(QStringLiteral(
                  "scheduleClientFftFpsSave(dst->panIndex(), src->fftFps());")),
              "Clone to all Pans saves each pan's FFT FPS");
        check(wiring.contains(QStringLiteral(
                  "scheduleClientFftFpsSave(sw->panIndex(), 25);")),
              "Reset to Defaults saves the default FFT FPS");
        // Anchored to each loop: the two loops share the guard's text, so an
        // unanchored order check would let one loop's guard stand in for the
        // other's.
        check(followsWithin(wiring, "scheduleClientFftFpsSave(tsw->panIndex(), v);",
                            "if (m_adaptiveThrottleActive) {\n                continue;", 200),
              "the slider saves before the adaptive-throttle return, so the cap cannot drop it");
        check(followsWithin(wiring, "scheduleClientWaterfallRateSave(tsw->panIndex(), clampedRate);",
                            "if (m_adaptiveThrottleActive) {\n                continue;", 300),
              "the waterfall rate saves before the adaptive-throttle return");
        // Link Rates (#6799): only a refused turn-on reloads from the store. A
        // failed turn-off must hold for the session, or the operator could not
        // unlink while the store is failing.
        check(followsWithin(wiring, "void MainWindow::setLinkPanDisplayRates(bool on)",
                            "if (on && !saved && scope.hasRadioIdentity()) {\n        reloadLinkPanDisplayRates();", 700),
              "a refused Link Rates turn-on reloads from the store; a failed turn-off holds");
        // Link Rates (#6799): both operator handlers go through the target list,
        // so a refactor cannot quietly drop the fan-out from one of them.
        check(followsWithin(wiring, "connect(menu, &SpectrumOverlayMenu::fftFpsChanged,",
                            "for (auto* target : displayRateTargets(applet)) {", 600),
              "the FPS slider applies to every pan displayRateTargets() returns");
        check(followsWithin(wiring, "const auto applyWaterfallLineDuration = [this, applet, sw](int rate) {",
                            "for (auto* target : displayRateTargets(applet)) {", 2500),
              "the waterfall rate applies to every pan displayRateTargets() returns");
        // #7578: a write to a pan whose band change is in flight is held and
        // applied when it settles. Each Link loop holds a non-source target
        // before touching its widget or the radio, and the source's own move
        // supersedes what was held for it.
        const auto linkLoop = [&wiring](const char* handler) {
            const QString body = blockAt(wiring, wiring.indexOf(QLatin1String(handler)));
            return blockAt(body, body.indexOf(QLatin1String("for (auto* target : displayRateTargets(applet))")));
        };
        const auto holdsFirst = [](const QString& loop, const char* field, const char* value, const char* widget) {
            const QString supersede = QStringLiteral("if (target == applet) {\n                "
                "m_radioModel.supersedeHeldPanDisplayWrite(target->panId(), PanDisplayField::%1);").arg(QLatin1String(field));
            const qsizetype hold = loop.indexOf(QStringLiteral("} else if (m_radioModel.holdPanDisplayWrite(target->panId(), "
                "PanDisplayField::%1,").arg(QLatin1String(field)));
            const qsizetype heldBlock = loop.indexOf(QLatin1String(value), hold);
            const QString skip = blockAt(loop, heldBlock);
            const qsizetype set = loop.indexOf(QLatin1String(widget));
            const qsizetype request = loop.indexOf(QLatin1String("m_radioModel.requestPanDisplayRates("));
            return loop.contains(supersede) && hold > 0 && heldBlock > hold
                && skip.simplified() == QLatin1String("{ continue; }")
                && hold < set && set < request;
        };
        check(holdsFirst(linkLoop("connect(menu, &SpectrumOverlayMenu::fftFpsChanged,"),
                         "FrameRate", "v)) {", "tsw->setFftFps(v);"),
              "Link Rates holds the FPS for a pan whose band change is in flight");
        check(holdsFirst(linkLoop("const auto applyWaterfallLineDuration = [this, applet, sw](int rate) {"),
                         "WaterfallRate", "clampedRate)) {", "tsw->setWfLineDuration(clampedRate);"),
              "Link Rates holds the waterfall rate for a pan whose band change is in flight");

        // Clone: every radio-side write sits in the live branch of one of the
        // two `if (hold)` blocks, and the held branches only hold.
        const QString clone = blockAt(wiring, wiring.indexOf(QLatin1String(
            "MainWindow::DisplayClone MainWindow::cloneDisplaySettingsToAllPans(")));
        check(clone.contains(QLatin1String("const bool hold = m_radioModel.holdsPanDisplayWrites(targetPanId);")),
              "Clone asks the model whether the target's radio-side values must wait");
        QString outsideLive = clone;
        QStringList held;
        QStringList live;
        for (qsizetype at = clone.indexOf(QLatin1String("if (hold) {")); at >= 0;
             at = clone.indexOf(QLatin1String("if (hold) {"), at + 1)) {
            const QString holdBlock = blockAt(clone, at);
            const qsizetype elseAt = clone.indexOf(holdBlock, at) + holdBlock.size();
            const QString liveBlock = clone.mid(elseAt).trimmed().startsWith(QLatin1String("else {"))
                ? blockAt(clone, elseAt) : QString();
            held.append(holdBlock);
            live.append(liveBlock);
            if (!liveBlock.isEmpty()) {
                outsideLive.remove(liveBlock);
            }
        }
        // Code tokens only: the clone's comments name these calls too.
        outsideLive.remove(QRegularExpression(QStringLiteral("//[^\\n]*")));
        const auto holdsOnly = [](const QString& block, std::initializer_list<const char*> fields) {
            bool ok = !block.isEmpty() && !block.contains(QLatin1String("request"))
                && !block.contains(QLatin1String("setWaterfall")) && !block.contains(QLatin1String("dst->"));
            for (const char* field : fields) {
                ok = ok && block.contains(QStringLiteral("m_radioModel.holdPanDisplayWrite(targetPanId, "
                    "PanDisplayField::%1,").arg(QLatin1String(field)));
            }
            return ok;
        };
        check(held.size() == 2 && live.size() == 2,
              "Clone has two hold blocks, each with a live branch");
        check(held.size() == 2 && holdsOnly(held.at(0), {"Average", "WeightedAverage", "FrameRate"})
                  && holdsOnly(held.at(1), {"WaterfallColorGain", "WaterfallBlackLevel", "WaterfallRate"}),
              "Clone holds FFT FPS, averaging, waterfall rate, gain and black level, and only holds");
        check(live.size() == 2 && live.at(0).contains(QLatin1String("m_radioModel.requestPanAverage(targetPanId,"))
                  && live.at(0).contains(QLatin1String("{PanDisplayField::WeightedAverage, src->fftWeightedAvg()}"))
                  && live.at(0).contains(QLatin1String("m_radioModel.requestPanDisplayRates(targetPanId, src->fftFps(),"))
                  && live.at(1).contains(QLatin1String("m_radioModel.setWaterfallColorGainFor(targetPanId,"))
                  && live.at(1).contains(QLatin1String("m_radioModel.setWaterfallBlackLevelFor(targetPanId,"))
                  && live.at(1).contains(QLatin1String("m_radioModel.requestPanDisplayRates(targetPanId, /*fps=*/0,")),
              "Clone's live branches carry its radio-side writes");
        check(!outsideLive.contains(QLatin1String("requestPanAverage("))
                  && !outsideLive.contains(QLatin1String("requestPanDisplayRates("))
                  && !outsideLive.contains(QLatin1String("PanDisplayField::WeightedAverage, src"))
                  && !outsideLive.contains(QLatin1String("setWaterfallColorGainFor("))
                  && !outsideLive.contains(QLatin1String("setWaterfallBlackLevelFor(")),
              "Clone sends no radio-side value outside the live branches");
        check(clone.contains(QLatin1String("result.held += hold ? 1 : 0;"))
                  && followsWithin(wiring, "if (clone.held > 0) {",
                                   "Radio display values wait on %n panadapter(s) until the band change ", 300),
              "Clone's confirmation says how many pans are still waiting");

        // The release: on settle, before the cap, by the live controls' rules.
        const QString mainWindow = readSource("src/gui/MainWindow.cpp");
        const QString settle = blockAt(mainWindow, mainWindow.indexOf(QLatin1String(
            "connect(&m_radioModel, &RadioModel::panBandSettled,")));
        check(settle.indexOf(QLatin1String("applyHeldPanDisplayWrites(panId);")) >= 0
                  && settle.indexOf(QLatin1String("applyHeldPanDisplayWrites(panId);"))
                      < settle.indexOf(QLatin1String("m_radioModel.sendAdaptiveCapToPan(")),
              "a settled band change applies the held writes, then the cap");
        const QString apply = blockAt(wiring, wiring.indexOf(QLatin1String(
            "void MainWindow::applyHeldPanDisplayWrites(const QString& panId)")));
        check(apply.contains(QLatin1String("m_radioModel.takeHeldPanDisplayWrites(panId)"))
                  && apply.contains(QLatin1String("if (held.isEmpty() || profileLoadRadioStateWritesHeld()) {\n"
                                                  "        return;"))
                  && apply.contains(QLatin1String("if ((waterfall && kiwi) || !held.contains(field)) {"))
                  && apply.contains(QLatin1String("if ((fps || wfRate) && !m_adaptiveThrottleActive) {\n"
                                                  "        m_radioModel.requestPanDisplayRates(panId,"))
                  && apply.contains(QLatin1String("m_radioModel.requestPanAverage(panId, *average)"))
                  && apply.contains(QLatin1String("m_radioModel.setWaterfallColorGainFor(panId, *gain,"))
                  && apply.contains(QLatin1String("m_radioModel.setWaterfallBlackLevelFor(panId, *black)")),
              "the held writes go out under the profile-load, throttle and Kiwi rules");
        const QString reset = blockAt(wiring, wiring.indexOf(QLatin1String(
            "connect(menu, &SpectrumOverlayMenu::displaySettingsReset,")));
        for (const char* field : {"FrameRate", "WaterfallRate", "Average", "WeightedAverage",
                                  "WaterfallColorGain", "WaterfallBlackLevel"}) {
            check(reset.contains(QStringLiteral("m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), "
                                                "PanDisplayField::%1);").arg(QLatin1String(field))),
                  "Reset to Defaults supersedes every value held for its pan");
        }
        // A direct edit of Clone's other held fields supersedes before the
        // widget takes it, so a refused request cannot leave the held value.
        const auto supersedesFirst = [&wiring](const char* signal, const char* field, const char* widget) {
            const QString handler = blockAt(wiring, wiring.indexOf(
                QStringLiteral("connect(menu, &SpectrumOverlayMenu::%1,").arg(QLatin1String(signal))));
            const qsizetype supersede = handler.indexOf(QStringLiteral(
                "m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::%1);")
                    .arg(QLatin1String(field)));
            return supersede > 0 && supersede < handler.indexOf(QLatin1String(widget));
        };
        check(supersedesFirst("fftAverageChanged", "Average", "sw->setFftAverage(v);"),
              "an FFT averaging edit supersedes the value held for its pan");
        check(supersedesFirst("fftWeightedAverageChanged", "WeightedAverage", "sw->setFftWeightedAvg(on);"),
              "a weighted average edit supersedes the value held for its pan");
        check(supersedesFirst("wfColorGainChanged", "WaterfallColorGain", "sw->setWfColorGain(v);"),
              "a waterfall gain edit supersedes the value held for its pan");
        check(supersedesFirst("wfBlackLevelChanged", "WaterfallBlackLevel", "sw->setWfBlackLevel(v);"),
              "a black level edit supersedes the value held for its pan");

        // The dBm range: both operator gestures adopt, both primes restore.
        check(wiring.count(QStringLiteral("adoptClientOwnedDbmRange(applet->panId()")) >= 3,
              "scale request, drag (no echo) and drag (echo) adopt the range");
        check(followsWithin(wiring, "restoreClientOwnedDbmRange(pan, sw->panIndex());",
                            "sw->setDbmRange(pan->minDbm(), pan->maxDbm());", 120),
              "pan wiring restores the range into the model, then primes from it");
        check(followsWithin(session, "restoreClientOwnedDbmRange(pan, sw->panIndex());",
                            "sw->setDbmRange(pan->minDbm(), pan->maxDbm());", 120),
              "the reconnect path does the same");

        // Declared ownership: one predicate per field, and the save and the
        // restore of each field both go through it.
        check(followsWithin(wiring, "bool MainWindow::clientPersistsFftFps() const",
                            "m_radioModel.backendCapabilities().clientPersistsPanFrameRate();",
                            160),
              "the FFT FPS predicate reads the backend's declaration");
        check(wiring.contains(QStringLiteral(
                  "if (!clientPersistsFftFps() || !scope.hasRadioIdentity() || panIndex < 0) {")),
              "the FFT FPS save asks that predicate");
        check(followsWithin(wiring, "if (clientPersistsFftFps()) {",
                            "sw->setFftFps(*savedFps);", 220),
              "and so does the FFT FPS restore");
        check(followsWithin(wiring, "bool MainWindow::clientPersistsWaterfallRate() const",
                            "return m_radioModel.shapesDisplayRatesLocally()\n"
                            "        && m_radioModel.backendCapabilities()"
                            ".clientPersistsPanWaterfallRate();",
                            70),
              "the waterfall rate predicate reads the backend's declaration");
        check(wiring.contains(QStringLiteral(
                  "const bool clientOwns = clientPersistsWaterfallRate();\n"
                  "    if (!clientOwns || !scope.hasRadioIdentity() || panIndex < 0) {")),
              "the waterfall rate save asks that predicate");
        check(wiring.contains(QStringLiteral(
                  "ClientDisplaySettings::saveWaterfallRate(scope, panIndex, clientOwns, rate);")),
              "and hands the store that answer");
        check(followsWithin(wiring, "if (clientPersistsWaterfallRate()) {",
                            "sw->setWfLineDuration(*savedRate);", 220),
              "and so does the waterfall rate restore");
        check(wiring.count(QStringLiteral("ClientDisplaySettings::waterfallRate(")) == 1
                  && wiring.count(QStringLiteral("ClientDisplaySettings::saveWaterfallRate(")) == 1,
              "the waterfall rate has one stored read and one stored write");
        // Every build, also one without librtlsdr: the RTL declaration as text.
        check(QRegularExpression(QStringLiteral(
                  R"(c\.panWaterfallRateShaping\s*=\s*PanWaterfallRateShaping\{\s*true\s*\};)"))
                  .match(readSource("src/core/backends/rtl/RtlSdrBackend.cpp"))
                  .hasMatch(),
              "the RTL backend declares the client the waterfall rate owner");
        check(followsWithin(wiring, "bool MainWindow::clientOwnsPanDbmRange() const",
                            "m_radioModel.backendCapabilities().clientPersistsDbmRange();",
                            160),
              "the dBm range predicate reads the backend's declaration");
        check(wiring.contains(QStringLiteral(
                  "if (!clientOwnsPanDbmRange() || !dbmRangeLooksPlausible(minDbm, maxDbm)) {")),
              "adopting and saving the range asks that predicate");
        check(wiring.contains(QStringLiteral("if (!pan || !clientOwnsPanDbmRange()) {")),
              "and so does the range restore");

        // Automatic moves of the range are never adopted or stored. The 2D
        // auto-floor returns before the adopt; the 3D floor resync after a zoom
        // is sent like any request and skips only the adopt.
        const QString widget = readSource("src/gui/SpectrumWidget.cpp");
        const QString widgetHeader = readSource("src/gui/SpectrumWidget.h");
        check(!widget.isEmpty() && !widgetHeader.isEmpty(), "the widget sources were read");
        check(widget.count(QStringLiteral("emit dbmRangeChangeRequested(")) == 3,
              "the widget requests a range from three sites: 3D resync, auto-floor, arrows");
        check(widget.contains(QStringLiteral(
                  "m_emittingDssZoomFloorDbmRange = true;\n"
                  "        emit dbmRangeChangeRequested(\n"
                  "            requestedRange.minDbm, requestedRange.maxDbm);\n"
                  "        m_emittingDssZoomFloorDbmRange = false;")),
              "the 3D floor resync marks its own request, and only while it emits");
        check(widget.count(QStringLiteral("m_emittingDssZoomFloorDbmRange = true;")) == 1,
              "no other request carries that mark: the arrows stay an operator edit");
        check(widgetHeader.contains(QStringLiteral(
                  "bool emittingDssZoomFloorDbmRange() const {\n"
                  "        return m_emittingDssZoomFloorDbmRange;")),
              "the mark is read through one accessor");
        check(wiring.contains(QStringLiteral(
                  "if (!sw->emittingDssZoomFloorDbmRange()) {\n"
                  "            adoptClientOwnedDbmRange(applet->panId(), sw->panIndex(), minDbm, maxDbm);")),
              "the 3D floor resync is not adopted or stored");
        check(wiring.count(QStringLiteral("emittingDssZoomFloorDbmRange")) == 1,
              "and the mark gates nothing else: the request is still sent");
        check(precedes(wiring, "sendDbmRangeCommand(minDbm, maxDbm);\n",
                       "if (!sw->emittingDssZoomFloorDbmRange()) {"),
              "the send comes before the mark is read");
        check(followsWithin(wiring, "const bool localOnly = profileLoadHeld || autoFloorChange;",
                            "sw->setDbmRange(minDbm, maxDbm);\n            return;", 520)
                  && precedes(wiring, "const bool localOnly = profileLoadHeld || autoFloorChange;",
                              "adoptClientOwnedDbmRange(applet->panId(), sw->panIndex(), minDbm, maxDbm);"),
              "a 2D auto-floor move returns before the adopt");

        // Spot markers (#5711). Three ruling checks (widget declared above).
        //
        // 1. Two-gate truth table: both draw sites carry the full pan flag;
        //    the three mouse paths each carry it too. The draw gate includes
        //    S-History; the mouse paths do not (S-History labels have no click
        //    rects). The anchored strings verify the complete expression at
        //    each site so removing the flag from any one site turns a check red.
        // The frequencyPainter draw gate spans two lines on Windows (CRLF), so
        // we use followsWithin instead of an \n-containing string literal.
        check(widget.count(QStringLiteral(
                  "(m_showSpots || m_showSHistory || m_showSHistoryQrm) && m_spotMarkersOnPan) {")) == 1
                  && followsWithin(widget,
                                   "(m_showSpots || m_showSHistory || m_showSHistoryQrm) && m_spotMarkersOnPan) {",
                                   "drawSpotMarkers(frequencyPainter, specRect);", 100)
                  && widget.count(QStringLiteral(
                         "(m_showSpots || m_showSHistory || m_showSHistoryQrm) && m_spotMarkersOnPan) "
                         "drawSpotMarkers(p, specRect);")) == 1
                  && widget.count(QStringLiteral("drawSpotMarkers(frequencyPainter, specRect);"))
                         + widget.count(QStringLiteral("drawSpotMarkers(p, specRect);")) == 2,
              "spot markers: both draw sites, and only they, carry the pan flag");
        check(widget.count(QStringLiteral("if (m_showSpots && m_spotMarkersOnPan) {")) == 1
                  && widget.count(QStringLiteral(
                         "if (m_showSpots && m_spotMarkersOnPan && ev->button() == Qt::LeftButton) {")) == 1
                  && widget.count(QStringLiteral(
                         "if (!foundCursor && m_showSpots && m_spotMarkersOnPan) {")) == 1,
              "spot markers: the crosshair, click-to-tune and hover gates carry the pan flag");

        // 2. Per-pan isolation: the setter emits a signal and the wiring
        //    connects it to the per-pan save, not a broadcast.
        // Exactly one emit: the setter's. The restore (loadSpotMarkersOnPan)
        // must not emit, or a reconnect would schedule a save of what it read.
        check(widget.count(QStringLiteral(
                  "emit spotMarkersOnPanChanged(on);")) == 1,
              "spot markers: setter emits spotMarkersOnPanChanged");
        check(wiring.contains(QStringLiteral(
                  "connect(sw, &SpectrumWidget::spotMarkersOnPanChanged")),
              "spot markers: wiring connects spotMarkersOnPanChanged");
        check(wiring.contains(QStringLiteral(
                  "scheduleClientSpotMarkersOnPanSave(sw->panIndex(), on);")),
              "spot markers: save carries the pan index, not a broadcast");

        // 3. Persistence: the restore uses loadSpotMarkersOnPan, is outside
        //    the shapesDisplayRatesLocally() block (backend-agnostic), and
        //    applies value_or(true) so the default is on.
        // Restore spans three lines; use followsWithin to stay CRLF-safe.
        check(wiring.contains(QStringLiteral("sw->loadSpotMarkersOnPan("))
                  && followsWithin(wiring, "sw->loadSpotMarkersOnPan(",
                                   "sw->panIndex()).value_or(true));", 150),
              "spot markers: restore uses loadSpotMarkersOnPan with value_or(true)");
        // The rate-shaping block closes between its last request and the
        // restore, so the restore cannot slip back inside that block.
        const qsizetype rateBlockLast = wiring.indexOf(QStringLiteral(
            "m_radioModel.requestLocalPanWeightedAverage(panId, sw->fftWeightedAvg());"));
        const qsizetype spotRestore = wiring.indexOf(QStringLiteral("sw->loadSpotMarkersOnPan("));
        check(rateBlockLast >= 0 && spotRestore > rateBlockLast
                  && wiring.mid(rateBlockLast, spotRestore - rateBlockLast).contains(QLatin1Char('}')),
              "spot markers: restore is outside the shapesDisplayRatesLocally() block");
    }

    if (g_failed) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failed);
    }
    return g_failed ? 1 : 0;
}
