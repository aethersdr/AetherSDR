#include "models/MeterModel.h"
#include "core/MeterObservationWindow.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) ++g_failed;
}

bool nearlyEqual(float a, float b)
{
    return std::fabs(a - b) < 0.01f;
}

qint16 rawDb(float db)
{
    return static_cast<qint16>(std::lround(db * 128.0f));
}

MeterDef txMeter(int index, const QString& name, const QString& unit = QStringLiteral("dB"),
                 int sourceIndex = 8)
{
    MeterDef def;
    def.index = index;
    def.source = "TX-";
    def.sourceIndex = sourceIndex;
    def.name = name;
    def.unit = unit;
    def.low = 0.0;
    def.high = 25.0;
    return def;
}

MeterDef slcMeter(int index, int sliceIndex)
{
    MeterDef def;
    def.index = index;
    def.source = "SLC";
    def.sourceIndex = sliceIndex;
    def.name = "LEVEL";
    def.unit = "dBm";
    def.low = -150.0;
    def.high = 20.0;
    return def;
}

// ---------------------------------------------------------------------------
// #5852: the second receiver's S-meter.
//
// Hl2Backend::sliceMeterName publishes receiver N>0 as "SLC<N>:LEVEL", and
// IRadioBackend::meterUpdate carries no sourceIndex field, so the index has to
// survive the trip inside the id. Two joints, and the bug is that BOTH were
// open: the name had no definition, and nothing carried the index even if it
// had. Fixing either alone is worse than fixing neither —
//
//   * a definition whose SOURCE is the string "SLC1" is accepted and appears in
//     allMeters(), but defineMeter() keys its per-slice cache on
//     `source == "SLC"` exactly, so the cache gains no key and nothing fires.
//     It looks fixed and changes nothing (testSlc1SourceNeverKeysTheSliceCache).
//   * corrected definitions with the index left unsent resolve through
//     findMeter()'s sourceIndex<0 match-any, which returns the FIRST matching
//     definition — so every receiver's reading lands on the lowest one. That is
//     a plausible wrong number replacing an honest absence, which is why the
//     "must not reach receiver 0" half below is the assertion that matters.

using SliceLevel = std::pair<int, float>;

// The tests below record every sLevelChanged the model emits, so they can
// assert on what did NOT arrive as well as on what did.
bool sawSlice(const std::vector<SliceLevel>& seen, int slice)
{
    return std::any_of(seen.begin(), seen.end(),
                       [slice](const SliceLevel& s) { return s.first == slice; });
}

void testSuffixedSliceMeterIdReachesItsOwnReceiver()
{
    MeterModel model;
    // Exactly what Hl2Backend declares: receiver 0 keeps meter index 1 and
    // sourceIndex 0; receiver 1 takes an index from the per-receiver band.
    model.defineMeter(slcMeter(1, 0));
    model.defineMeter(slcMeter(101, 1));

    QObject ctx;
    std::vector<SliceLevel> seen;
    QObject::connect(&model, &MeterModel::sLevelChanged, &ctx,
                     [&seen](int slice, float dbm) { seen.emplace_back(slice, dbm); });

    QString source;
    QString name;
    int sourceIndex = -1;
    const bool split = MeterModel::splitMeterId(QStringLiteral("SLC1:LEVEL"),
                                                &source, &name, &sourceIndex);
    report("SLC1:LEVEL splits into source SLC, name LEVEL and index 1",
           split && source == QStringLiteral("SLC")
               && name == QStringLiteral("LEVEL") && sourceIndex == 1);

    const bool accepted = model.updateValueByName(source, name, -73.0f, sourceIndex);
    report("the second receiver's level is accepted at all", accepted);
    report("the second receiver's level reaches the second receiver",
           seen.size() == 1 && seen.front().first == 1
               && nearlyEqual(seen.front().second, -73.0f));
    // The half that a "receiver 1 got something" test would pass without.
    report("the second receiver's level never reaches the first",
           !sawSlice(seen, 0));
    report("the first receiver's meter holds no value from the second",
           model.valueAgeMs(1) < 0);
}

void testBareSliceMeterIdStillReachesTheFirstReceiver()
{
    MeterModel model;
    model.defineMeter(slcMeter(1, 0));
    model.defineMeter(slcMeter(101, 1));

    QObject ctx;
    std::vector<SliceLevel> seen;
    QObject::connect(&model, &MeterModel::sLevelChanged, &ctx,
                     [&seen](int slice, float dbm) { seen.emplace_back(slice, dbm); });

    QString source;
    QString name;
    int sourceIndex = 99;
    const bool split = MeterModel::splitMeterId(QStringLiteral("SLC:LEVEL"),
                                                &source, &name, &sourceIndex);
    report("SLC:LEVEL keeps its bare source and asks for match-any",
           split && source == QStringLiteral("SLC")
               && name == QStringLiteral("LEVEL") && sourceIndex == -1);

    model.updateValueByName(source, name, -101.0f, sourceIndex);
    report("the bare name still reaches the first receiver",
           seen.size() == 1 && seen.front().first == 0
               && nearlyEqual(seen.front().second, -101.0f));
    report("the bare name does not reach the second receiver",
           !sawSlice(seen, 1));
}

void testUnsuffixedSourcesKeepMatchAnyResolution()
{
    // The regression this fix could have caused. Every single-instance meter
    // sends a source with no digits and relies on match-any to find a
    // definition whose sourceIndex is whatever the backend chose — 8 here,
    // which is what a TX waveform meter carries. Stripping or defaulting that
    // to 0 would strand it.
    MeterModel model;
    // Source "TX", not the helper's "TX-": this is the plain transmit meter
    // Hl2Backend and IcomCivBackend publish, and its sourceIndex is 8 here so
    // that match-any is doing real work rather than agreeing with a default.
    MeterDef fwd = txMeter(2, QStringLiteral("FWDPWR"), QStringLiteral("Watts"), 8);
    fwd.source = QStringLiteral("TX");
    model.defineMeter(fwd);

    QString source;
    QString name;
    int sourceIndex = 0;
    const bool split = MeterModel::splitMeterId(QStringLiteral("TX:FWDPWR"),
                                                &source, &name, &sourceIndex);
    report("TX:FWDPWR is unchanged by the split and stays match-any",
           split && source == QStringLiteral("TX")
               && name == QStringLiteral("FWDPWR") && sourceIndex == -1);
    // updateValueByName returns false for an undefined meter, so a true here IS
    // the resolution: findMeter matched sourceIndex 8 from an id carrying none.
    report("an indexless id still resolves a definition with a nonzero index",
           model.updateValueByName(source, name, 5.0f, sourceIndex));
    report("and the same id with a wrong explicit index would not",
           !model.updateValueByName(source, name, 5.0f, 0));
}

void testSlc1SourceNeverKeysTheSliceCache()
{
    // Why "add a def for SLC1" is not the fix. The definition is accepted, the
    // value is accepted, and the receiver is still not reachable.
    MeterModel model;
    MeterDef bad = slcMeter(101, 0);
    bad.source = QStringLiteral("SLC1");
    model.defineMeter(bad);

    QObject ctx;
    std::vector<SliceLevel> seen;
    QObject::connect(&model, &MeterModel::sLevelChanged, &ctx,
                     [&seen](int slice, float dbm) { seen.emplace_back(slice, dbm); });

    report("a definition whose source is SLC1 is accepted",
           model.findMeter(QStringLiteral("SLC1"), QStringLiteral("LEVEL")) == 101);
    report("and its value is accepted",
           model.updateValueByName(QStringLiteral("SLC1"), QStringLiteral("LEVEL"), -73.0f));
    report("but no receiver ever hears it",
           seen.empty());
}

void testMeterIdSplitEdges()
{
    QString source;
    QString name;
    int sourceIndex = -1;

    report("a multi-digit suffix parses whole",
           MeterModel::splitMeterId(QStringLiteral("SLC12:LEVEL"), &source, &name, &sourceIndex)
               && source == QStringLiteral("SLC") && sourceIndex == 12);

    sourceIndex = -1;
    report("digits in the NAME are left alone",
           MeterModel::splitMeterId(QStringLiteral("RAD:+13.8A"), &source, &name, &sourceIndex)
               && source == QStringLiteral("RAD")
               && name == QStringLiteral("+13.8A") && sourceIndex == -1);

    sourceIndex = -1;
    report("an all-digit source is not a source with an index",
           MeterModel::splitMeterId(QStringLiteral("12:LEVEL"), &source, &name, &sourceIndex)
               && source == QStringLiteral("12") && sourceIndex == -1);

    report("an id with no colon is refused",
           !MeterModel::splitMeterId(QStringLiteral("SWR"), &source, &name, &sourceIndex));
    report("an id with an empty source is refused",
           !MeterModel::splitMeterId(QStringLiteral(":LEVEL"), &source, &name, &sourceIndex));
    report("an id with an empty name is refused",
           !MeterModel::splitMeterId(QStringLiteral("SLC:"), &source, &name, &sourceIndex));
}

// WITHDRAWING A METER THAT WAS NEVER DEFINED MUST DO NOTHING AT ALL.
//
// Backends withdraw defensively, over a set of receivers rather than over a set
// of declarations: Hl2Backend's trim loop withdraws for every receiver at or
// past the failure without knowing which of their chains got far enough to
// declare anything. So removeMeter() is reached with indices nothing defines,
// and it is reached that way on the ordinary paths, not only in error handling.
//
// Both halves below are consequences a consumer can see, not internal state.
// The signal is the one the amplifier panel, the telemetry adapter and the DSP
// applets hear; the manifest context is what decides which slice the NEXT TX
// waveform definition belongs to, and removeMeter() resets it unconditionally,
// so a stray withdrawal landing between an SLC block and its TX block moved
// that block to the source-index fallback.
void testWithdrawingAnUndeclaredMeterChangesNothing()
{
    MeterModel model;
    int removals = 0;
    QObject::connect(&model, &MeterModel::meterRemoved, &model,
                     [&removals](int) { ++removals; });

    model.defineMeter(slcMeter(12, 0));
    model.removeMeter(4242);   // never declared, by any backend, ever
    report("withdrawing an undeclared meter announces nothing", removals == 0);
    report("withdrawing an undeclared meter leaves the declared ones alone",
           model.findMeter(QStringLiteral("SLC"), QStringLiteral("LEVEL"), 0) == 12);

    // The context half. Same shape as testMixedSourceTxWaveformMetersUseManifest
    // SliceContext: slice 1's TX block declares itself with source index 9, which
    // no arithmetic maps to slice 1 -- only the SLC block in front of it does.
    // The stray withdrawal sits exactly where a defensive teardown would put it.
    model.defineMeter(txMeter(20, "COMPPEAK", "dB", 0));
    model.defineMeter(slcMeter(30, 1));
    model.removeMeter(4242);
    model.defineMeter(txMeter(38, "COMPPEAK", "dB", 9));

    model.setActiveTxSlice(1);
    model.updateValues({38}, {rawDb(8.0f)});
    report("a stray withdrawal does not break the SLC -> TX manifest context",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 8.0f));

    // And the guard has not made removeMeter() deaf to real withdrawals.
    model.removeMeter(30);
    report("a declared meter is still withdrawn, and still announced",
           removals == 1
               && model.findMeter(QStringLiteral("SLC"), QStringLiteral("LEVEL"), 1) < 0);
}

// These tests keep active-slice routing and direct COMPPEAK coverage. They
// intentionally do not preserve the old AFTEREQ/SC_MIC derivation cases:
// adjacent TX audio meters are diagnostics only and must not synthesize
// compression when COMPPEAK is absent.
void testAdjacentMetersDoNotSynthesizeCompression()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(22, "SC_MIC", "dBFS"));
    model.defineMeter(txMeter(27, "AFTEREQ", "dBFS"));
    model.setActiveTxSlice(0);

    model.updateValues({22, 27}, {rawDb(-10.0f), rawDb(-12.0f)});

    report("adjacent TX audio meters do not synthesize compression",
           !model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 0.0f));
}

void testCompPeakDirectlyExposesCompression()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(28, "COMPPEAK"));
    model.setActiveTxSlice(0);

    model.updateValues({28}, {rawDb(12.5f)});

    report("COMPPEAK directly exposes radio compression",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 12.5f));
}

void testCompPeakClampsToGaugeRange()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(28, "COMPPEAK"));
    model.setActiveTxSlice(0);

    model.updateValues({28}, {rawDb(40.0f)});
    const bool clampsHigh = model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 25.0f);

    model.updateValues({28}, {rawDb(-6.0f)});
    const bool clampsLow = model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 0.0f);

    report("direct COMPPEAK clamps to the compression gauge range",
           clampsHigh && clampsLow);
}

void testActiveTxSliceSelectsCompPeak()
{
    MeterModel model;
    model.defineMeter(slcMeter(15, 0));
    model.defineMeter(txMeter(23, "COMPPEAK", "dB", 8));
    model.defineMeter(slcMeter(37, 1));
    model.defineMeter(txMeter(45, "COMPPEAK", "dB", 9));

    model.setActiveTxSlice(0);
    model.updateValues({23}, {rawDb(12.0f)});
    report("active TX slice 0 uses its COMPPEAK meter",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 12.0f));

    model.updateValues({45}, {rawDb(20.0f)});
    report("inactive COMPPEAK meter is ignored",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 12.0f));

    model.setActiveTxSlice(1);
    report("changing active TX slice clears stale compression",
           !model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 0.0f));

    model.updateValues({45}, {rawDb(20.0f)});
    report("active TX slice 1 uses its COMPPEAK meter",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 20.0f));
}

void testZeroSourceCompPeakUsesSliceContext()
{
    MeterModel model;
    model.defineMeter(slcMeter(14, 0));
    model.defineMeter(txMeter(20, "COMPPEAK", "dB", 0));
    model.defineMeter(slcMeter(32, 1));
    model.defineMeter(txMeter(44, "COMPPEAK", "dB", 0));

    model.setActiveTxSlice(1);
    model.updateValues({20}, {rawDb(8.0f)});
    report("inactive zero-source COMPPEAK meter is ignored",
           !model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 0.0f));

    model.updateValues({44}, {rawDb(15.0f)});
    report("zero-source COMPPEAK meter follows active slice context",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 15.0f));
}

// ONE modulator, however many receivers: the gauge must follow transmit.
//
// The HL2 shape — a single SLC def at sourceIndex 0 and a single implicit-source
// COMPPEAK, which defineMeter() therefore files under implicit slice 0. Move
// transmit to the second receiver (the VFO widget, the RX applet and the
// cycle-TX shortcut all do) and m_activeTxSlice becomes 1, the by-slice lookup
// misses, and the compression gauge went dead for a compressor that was still
// working (#4609 review). Delete the single-implicit-entry fallback in
// compPeakIndexForActiveTxSlice() and this fails.
void testSingleImplicitCompPeakFollowsTransmitToAnySlice()
{
    MeterModel model;
    model.defineMeter(slcMeter(1, 0));
    model.defineMeter(txMeter(8, "COMPPEAK", "dB", 0));

    model.setActiveTxSlice(0);
    model.updateValues({8}, {rawDb(6.0f)});
    report("a single implicit COMPPEAK resolves on the manifest's own slice",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 6.0f));

    model.setActiveTxSlice(1);
    model.updateValues({8}, {rawDb(9.0f)});
    report("a single implicit COMPPEAK follows transmit onto another slice",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 9.0f));
}

// ...and the fallback stays narrow. A radio that declares COMPPEAK per
// TX-waveform slice is answering "which transmitter" for itself, so an implicit
// meter alongside it must not be volunteered for a slice it was not filed under
// — that would point the gauge at the wrong transmitter, which is worse than a
// gauge that reads zero.
void testImplicitCompPeakIsNotVolunteeredWhenAnExplicitMapExists()
{
    MeterModel model;
    model.defineMeter(slcMeter(15, 0));
    model.defineMeter(txMeter(23, "COMPPEAK", "dB", 8));   // explicit, slice 0
    model.defineMeter(slcMeter(37, 1));

    model.setActiveTxSlice(1);
    model.updateValues({23}, {rawDb(12.0f)});
    report("an explicit per-waveform COMPPEAK map is never second-guessed",
           !model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 0.0f));
}

void testSparseSliceIdsUseManifestDerivedWaveformBase()
{
    MeterModel model;
    model.defineMeter(slcMeter(37, 1));
    model.defineMeter(txMeter(45, "COMPPEAK", "dB", 9));

    model.setActiveTxSlice(1);
    model.updateValues({45}, {rawDb(18.0f)});

    report("sparse slice IDs use manifest-derived TX waveform base",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 18.0f));
}

void testAfterEqAndScMicDoNotAffectCompression()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(22, "SC_MIC", "dBFS"));
    model.defineMeter(txMeter(27, "AFTEREQ", "dBFS"));
    model.defineMeter(txMeter(28, "COMPPEAK"));
    model.setActiveTxSlice(0);

    model.updateValues({22, 27, 28}, {rawDb(-80.0f), rawDb(-40.0f), rawDb(7.0f)});

    report("AFTEREQ and SC_MIC do not derive or override direct COMPPEAK",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 7.0f));
}

void testRemovingCompPeakMarksCompressionUnavailable()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(28, "COMPPEAK"));
    model.setActiveTxSlice(0);

    model.updateValues({28}, {rawDb(10.0f)});
    model.removeMeter(28);

    report("removing COMPPEAK marks compression unavailable",
           !model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 0.0f));
}

void testRemovingAdjacentMetersDoesNotClearCompPeak()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(22, "SC_MIC", "dBFS"));
    model.defineMeter(txMeter(27, "AFTEREQ", "dBFS"));
    model.defineMeter(txMeter(28, "COMPPEAK"));
    model.setActiveTxSlice(0);

    model.updateValues({28}, {rawDb(11.0f)});
    model.removeMeter(22);
    model.removeMeter(27);

    report("removing adjacent TX audio meters does not clear COMPPEAK",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 11.0f));
}

// THE UNIT CONTRACT. This model used to interpret a meter purely by NAME and
// apply a unit it assumed, so a backend publishing its radio's honest unit was
// silently mis-rendered. Both cases below reproduce a live IC-705 defect.
// hasMicPeakMeter() is what MainWindow's mic-gauge visibility follows, and it
// flips LATE — the meter list arrives after the connect edge. RadioModel
// re-publishes capabilities on that transition, so the predicate has to be
// honest in both directions or the gauge sticks.
void testMicPeakAvailabilityTracksTheMeterList()
{
    MeterModel model;
    report("no mic-peak meter before the radio declares one", !model.hasMicPeakMeter());

    model.defineMeter(slcMeter(10, 0));
    report("an unrelated meter does not make one appear", !model.hasMicPeakMeter());

    model.defineMeter(txMeter(31, "MICPEAK", "dBFS"));
    report("MICPEAK makes it available", model.hasMicPeakMeter());

    model.removeMeter(31);
    report("and removing it makes it unavailable again", !model.hasMicPeakMeter());
}

void testForwardPowerHonoursItsDeclaredUnit()
{
    // Watts, declared. 5 W must stay 5 W.
    {
        MeterModel model;
        model.defineMeter(txMeter(8, "FWDPWR", "Watts"));
        // NOT rawDb(): only the dB-family units are scaled by 128 on the way
        // in, so a Watts meter's raw value IS its value.
        model.updateValues({8}, {5});
        report("a FWDPWR meter declared in Watts is NOT converted from dBm",
               nearlyEqual(model.fwdPowerInstant(), 5.0f));
        // The old behaviour, pinned so the fix cannot silently regress: read as
        // dBm, 5 becomes 10^(5/10)/1000 = 0.00316 W and the gauge never moves.
        report("and the pre-fix dBm reading really was ~0.003 W",
               std::pow(10.0f, 5.0f / 10.0f) / 1000.0f < 0.01f);
    }
    // dBm stays the default for every backend that predates the field.
    {
        MeterModel model;
        model.defineMeter(txMeter(8, "FWDPWR", "dBm"));
        model.updateValues({8}, {rawDb(50.0f)});
        report("a FWDPWR meter declared in dBm still converts to watts",
               nearlyEqual(model.fwdPowerInstant(), 100.0f));
    }
    {
        MeterModel model;
        model.defineMeter(txMeter(8, "FWDPWR", QString{}));
        model.updateValues({8}, {50});
        report("an undeclared unit is treated as dBm, as it always was",
               nearlyEqual(model.fwdPowerInstant(), 100.0f));
    }
}

// REFPWR was missed when FWDPWR and ALC were fixed, and MeterSurfaces.h already
// advertised this consumer as accepting Watts — so the join reported a
// watts-declaring backend as unit-agreeing while the value was still converted
// from dBm. The diagnostic vouching for the bug is worse than the bug.
void testReflectedPowerHonoursItsDeclaredUnit()
{
    {
        MeterModel model;
        model.defineMeter(txMeter(8, "FWDPWR", "Watts"));
        model.defineMeter(txMeter(9, "REFPWR", "Watts"));
        model.updateValues({8, 9}, {10, 1});
        report("a REFPWR meter declared in Watts is NOT converted from dBm",
               nearlyEqual(model.reflectedPower(), 1.0f));
    }
    {
        MeterModel model;
        model.defineMeter(txMeter(8, "FWDPWR", "dBm"));
        model.defineMeter(txMeter(9, "REFPWR", "dBm"));
        model.updateValues({8, 9}, {rawDb(50.0f), rawDb(36.0206f)});
        report("and a dBm one still converts, as every existing backend expects",
               nearlyEqual(model.reflectedPower(), 4.0f));
    }
}

void testPercentDirectionalPowerNeverBecomesWatts()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "Percent"));
    model.defineMeter(txMeter(9, "REFPWR", "Percent"));
    model.defineMeter(txMeter(10, "SWR", "SWR"));
    model.updateValues({8, 9, 10}, {56, 40, rawDb(1.5f)});
    report("a FWDPWR meter declared in Percent is not converted from dBm",
           nearlyEqual(model.fwdPowerInstant(), 0.0f) && nearlyEqual(model.fwdPower(), 0.0f));
    report("a Percent FWDPWR is not offered as live watts", !model.fwdPowerIfLive());
    report("a REFPWR meter declared in Percent is not converted from dBm",
           nearlyEqual(model.reflectedPower(), 0.0f));
    report("a Percent REFPWR is not a measured reflected power",
           !model.hasRecentReflectedPower(2000));
    report("the native percent reading is preserved", nearlyEqual(model.value(8), 56.0f));
    report("SWR stays live beside a non-zero Percent FWDPWR", model.swrIfLive().has_value());
    model.updateValues({8}, {0});
    report("SWR is withdrawn beside a zero Percent FWDPWR", !model.swrIfLive());
}

void testAlcPercentIsMappedOntoTheGaugeRange()
{
    // The ALC consumers are a -20..0 dBFS gauge. A radio running its own ALC
    // reports a percentage of ITS full scale; handed over raw it pins the gauge
    // and stays there, which is what "ALC is completely pegged" looked like.
    MeterModel model;
    model.defineMeter(txMeter(11, "ALC", "Percent"));
    model.setActiveTxSlice(0);

    float alc = 999.0f;
    QObject::connect(&model, &MeterModel::swAlcChanged, [&alc](float v) { alc = v; });

    model.updateValues({11}, {0});
    report("0 % ALC lands at the gauge floor", nearlyEqual(alc, -20.0f));

    model.updateValues({11}, {50});
    report("50 % ALC lands mid-scale", nearlyEqual(alc, -10.0f));
    report("canonical ALC retains50percent and its own timestamp",
           nearlyEqual(model.alcValue(), 50.0f) && model.alcUnit() == "Percent"
               && model.alcUpdatedAtMs() > 0);

    model.updateValues({11}, {100});
    report("100 % ALC lands at the gauge ceiling", nearlyEqual(alc, 0.0f));

    // A dBFS backend must be untouched — this is a mapping for radios that
    // cannot speak dBFS, not a reinterpretation of the ones that can.
    MeterModel dbfs;
    dbfs.defineMeter(txMeter(11, "ALC", "dBFS"));
    dbfs.setActiveTxSlice(0);
    float passthrough = 999.0f;
    QObject::connect(&dbfs, &MeterModel::swAlcChanged,
                     [&passthrough](float v) { passthrough = v; });
    dbfs.updateValues({11}, {rawDb(-6.0f)});
    report("a dBFS ALC meter passes through unchanged", nearlyEqual(passthrough, -6.0f));
    report("canonical Flex/HL2 ALC retains dBFS",
           nearlyEqual(dbfs.alcValue(), -6.0f) && dbfs.alcUnit() == "dBFS");
}

void testActiveTxSliceSelectsAlcAndItsUnit()
{
    MeterModel model;
    model.defineMeter(slcMeter(15, 0));
    model.defineMeter(txMeter(23, "ALC", "dBFS", 8));
    model.defineMeter(slcMeter(37, 1));
    model.defineMeter(txMeter(45, "ALC", "Percent", 9));

    model.setActiveTxSlice(0);
    model.updateValues({23}, {rawDb(-6.0f)});
    report("active TX slice 0 uses its ALC meter and dBFS unit",
           nearlyEqual(model.swAlc(), -6.0f));
    report("native ALC resolves active slice A's value, unit and timestamp",
           nearlyEqual(model.alcValue(), -6.0f) && model.alcUnit() == "dBFS"
               && model.alcUpdatedAtMs() == model.valueUpdatedAtMs(23));
    const qint64 activeTimestamp = model.alcUpdatedAtMs();

    model.updateValues({45}, {50});
    report("inactive ALC meter is ignored", nearlyEqual(model.swAlc(), -6.0f));
    report("inactive native ALC cannot change the selected value or freshness",
           nearlyEqual(model.alcValue(), -6.0f) && model.alcUnit() == "dBFS"
               && model.alcUpdatedAtMs() == activeTimestamp);

    model.setActiveTxSlice(1);
    report("changing active TX slice clears stale ALC", nearlyEqual(model.swAlc(), -20.0f));
    report("native ALC clears stale samples in the newly selected unit",
           nearlyEqual(model.alcValue(), 0.0f) && model.alcUnit() == "Percent"
               && model.alcUpdatedAtMs() == 0);

    model.updateValues({45}, {50});
    report("active TX slice 1 uses its ALC meter and Percent unit",
           nearlyEqual(model.swAlc(), -10.0f));
    report("native ALC resolves active slice B's percent sample",
           nearlyEqual(model.alcValue(), 50.0f) && model.alcUnit() == "Percent"
               && model.alcUpdatedAtMs() == model.valueUpdatedAtMs(45));
    model.defineMeter(txMeter(45, "ALC", "dBFS", 9));
    report("a changed native unit invalidates the old sample",
           nearlyEqual(model.alcValue(), -20.0f) && model.alcUnit() == "dBFS"
               && model.alcUpdatedAtMs() == 0);
    model.updateValues({45}, {rawDb(-3)});
    model.removeMeter(45);
    report("removing active native ALC clears value, unit and timestamp",
           nearlyEqual(model.alcValue(), -20.0f) && model.alcUnit().isEmpty()
               && model.alcUpdatedAtMs() == 0);
    model.clear();
    report("disconnect does not retain a native ALC sample", model.alcUpdatedAtMs() == 0);
}

void testMixedSourceAlcUsesManifestSliceContext()
{
    // FLEX-8400M fw 4.2.18 declares slice A's TX waveform block with num=0,
    // then slice B's with num=9. Source-index arithmetic cannot map that pair;
    // the preceding SLC block is the radio's stable association.
    MeterModel model;
    model.defineMeter(slcMeter(12, 0));
    model.defineMeter(txMeter(22, "ALC", "dBFS", 0));
    model.defineMeter(slcMeter(30, 1));
    model.defineMeter(txMeter(40, "ALC", "dBFS", 9));

    model.setActiveTxSlice(1);
    model.updateValues({22}, {rawDb(-3.0f)});
    report("8400M slice B ignores slice A's zero-source ALC",
           nearlyEqual(model.swAlc(), -20.0f));

    model.updateValues({40}, {rawDb(-6.4f)});
    report("8400M slice B resolves ALC from manifest context",
           nearlyEqual(model.swAlc(), -6.4f));
}

void testMixedSourceTxWaveformMetersUseManifestSliceContext()
{
    MeterModel model;
    model.defineMeter(slcMeter(12, 0));
    model.defineMeter(txMeter(18, "SC_MIC", "dBFS", 0));
    model.defineMeter(txMeter(20, "COMPPEAK", "dB", 0));
    model.defineMeter(txMeter(21, "SC_FILT_1", "dBFS", 0));
    model.defineMeter(txMeter(24, "SC_FILT_2", "dBFS", 0));
    model.defineMeter(slcMeter(30, 1));
    model.defineMeter(txMeter(36, "SC_MIC", "dBFS", 9));
    model.defineMeter(txMeter(38, "COMPPEAK", "dB", 9));
    model.defineMeter(txMeter(39, "SC_FILT_1", "dBFS", 9));
    model.defineMeter(txMeter(42, "SC_FILT_2", "dBFS", 9));

    model.setActiveTxSlice(1);
    model.updateValues({36, 38, 39, 42},
                       {rawDb(-12.0f), rawDb(8.0f), rawDb(-9.0f), rawDb(-15.0f)});

    report("8400M slice B resolves COMPPEAK from manifest context",
           model.hasCompressionMeterValue() && nearlyEqual(model.compPeak(), 8.0f));
    report("8400M slice B resolves TX filter levels from manifest context",
           model.hasTxFilterLevels() && nearlyEqual(model.scFilt1(), -9.0f)
               && nearlyEqual(model.scFilt2(), -15.0f));
}

void testZeroSourceAlcUsesSliceContext()
{
    MeterModel model;
    model.defineMeter(slcMeter(14, 0));
    model.defineMeter(txMeter(20, "ALC", "dBFS", 0));
    model.defineMeter(slcMeter(32, 1));
    model.defineMeter(txMeter(44, "ALC", "dBFS", 0));

    model.setActiveTxSlice(1);
    model.updateValues({20}, {rawDb(-4.0f)});
    report("inactive zero-source ALC meter is ignored", nearlyEqual(model.swAlc(), -20.0f));

    model.updateValues({44}, {rawDb(-12.0f)});
    report("zero-source ALC meter follows active slice context",
           nearlyEqual(model.swAlc(), -12.0f));
}

void testSingleImplicitAlcFollowsTransmitToAnySlice()
{
    MeterModel model;
    model.defineMeter(slcMeter(1, 0));
    model.defineMeter(txMeter(8, "ALC", "dBFS", 0));

    model.setActiveTxSlice(1);
    model.updateValues({8}, {rawDb(-9.0f)});
    report("a single implicit ALC follows transmit onto another slice",
           nearlyEqual(model.swAlc(), -9.0f));

    model.removeMeter(8);
    report("removing the active ALC meter clears its value",
           nearlyEqual(model.swAlc(), -20.0f));
}

void testTxMeterRedefinitionsPreserveTheirSlice()
{
    for (bool implicit : {false, true}) {
        MeterModel model;
        const QStringList names{"ALC", "COMPPEAK", "SC_MIC", "SC_FILT_1", "SC_FILT_2"};
        for (int slice = 0; slice < 2; ++slice) {
            model.defineMeter(slcMeter(10 + 20 * slice, slice));
            for (int i = 0; i < names.size(); ++i) {
                model.defineMeter(txMeter(20 + 20 * slice + i, names[i],
                                          names[i] == "COMPPEAK" ? "dB" : "dBFS",
                                          implicit ? 0 : 8 + slice));
            }
        }
        model.setActiveTxSlice(1);
        // A profile re-announces A's definitions after B's SLC context. The
        // same meter identity must retain its original ownership and units
        // must still update. No synthetic radio or socket is involved.
        for (int i = 0; i < names.size(); ++i) {
            model.defineMeter(txMeter(20 + i, names[i],
                                      names[i] == "ALC" ? "Percent"
                                          : names[i] == "COMPPEAK" ? "dB" : "dBFS",
                                      implicit ? 0 : 8));
        }
        model.updateValues({20, 21, 22, 23, 24, 40, 41, 42, 43, 44},
                           {50, rawDb(3), rawDb(-3), rawDb(-4), rawDb(-5),
                            rawDb(-8), rawDb(12), rawDb(-10), rawDb(-11), rawDb(-12)});
        report("A's redefinition cannot replace B's ALC/compression/filter ownership",
               nearlyEqual(model.swAlc(), -8) && nearlyEqual(model.compPeak(), 12)
                   && nearlyEqual(model.scMic(), -10) && nearlyEqual(model.scFilt1(), -11)
                   && nearlyEqual(model.scFilt2(), -12));
        model.setActiveTxSlice(0);
        model.updateValues({20}, {50});
        report("a redefined ALC unit updates without changing its slice",
               nearlyEqual(model.swAlc(), -10));
        model.removeMeter(40);
        model.setActiveTxSlice(1);
        model.updateValues({20}, {50});
        report("a redefinition leaves no duplicate slice alias for an ALC meter",
               implicit ? nearlyEqual(model.swAlc(), -10)
                        : nearlyEqual(model.swAlc(), -20));
    }
}

// TX:ALCGAIN — how hard the ALC is working, which is the quantity TX:ALC does
// NOT carry. Hl2TxDsp::processAudioBlock says why in its own words: a post-ALC
// level meter "sits pinned near the target by definition and tells the operator
// nothing — it reports the ALC's success, not their input level."
//
// Routed exactly like ALC and COMPPEAK, because a gain is a property of ONE
// transmitter and a radio may publish a TX waveform block per active slice. The
// difference from swAlc is the conversion: there is none. TX:ALC accepts dBFS
// or Percent because Icom reports a percentage of its own full scale; nothing
// in the tree reports a GAIN in anything but dB, so a mapping here would be
// inventing a second unit to be wrong about.
void testAlcGainIsRoutedAndConvertedByNobody()
{
    MeterModel model;
    report("ALC gain starts at unity with no sample behind it",
           nearlyEqual(model.alcGainDb(), 0.0f) && !model.hasAlcGainValue());

    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(21, "ALCGAIN", "dB", 8));
    model.setActiveTxSlice(0);

    float emitted = 999.0f;
    int emissions = 0;
    QObject::connect(&model, &MeterModel::alcGainChanged, [&](float db) {
        emitted = db;
        ++emissions;
    });

    model.updateValues({21}, {rawDb(18.5f)});
    report("an ALCGAIN sample reaches the accessor and the signal unconverted",
           nearlyEqual(model.alcGainDb(), 18.5f) && nearlyEqual(emitted, 18.5f)
               && emissions == 1 && model.hasAlcGainValue());

    // Reduction is the other half of the same meter, and it is what an operator
    // driving the chain too hard needs to see.
    model.updateValues({21}, {rawDb(-6.0f)});
    report("a NEGATIVE ALC gain is carried, not floored",
           nearlyEqual(model.alcGainDb(), -6.0f) && emissions == 2);

    // 0 dB IS A READING — the ALC is holding at unity — so it must be
    // distinguishable from "nothing has ever been fed". That is the same
    // distinction hasSupplyVoltage() and hasCompressionMeterValue() draw, and
    // for the same reason: without it the initialiser renders as a measurement.
    model.updateValues({21}, {rawDb(0.0f)});
    report("unity gain is a value, not a silence",
           nearlyEqual(model.alcGainDb(), 0.0f) && model.hasAlcGainValue()
               && emissions == 3);
}

// Both reset paths, plus undefine. A gain must never outlive the meter it
// describes: a stranded +30 dB on a gauge after a slice change or a disconnect
// is precisely the stuck-needle reading a meter inventory cannot tell from a
// live one.
void testAlcGainClearsOnEveryPathThatInvalidatesIt()
{
    // Path 1 — the active TX slice moves to a transmitter this reading does not
    // describe.
    {
        MeterModel model;
        model.defineMeter(slcMeter(10, 0));
        model.defineMeter(txMeter(21, "ALCGAIN", "dB", 8));
        model.defineMeter(slcMeter(30, 1));
        model.defineMeter(txMeter(41, "ALCGAIN", "dB", 9));
        model.setActiveTxSlice(0);
        model.updateValues({21}, {rawDb(12.0f)});

        int emissions = 0;
        QObject::connect(&model, &MeterModel::alcGainChanged,
                         [&](float) { ++emissions; });
        model.setActiveTxSlice(1);
        report("a TX slice change clears the ALC gain and says so",
               nearlyEqual(model.alcGainDb(), 0.0f) && !model.hasAlcGainValue()
                   && emissions == 1);
        // THE NO-OP CONTRACT, PINNED WHERE IT CAN ACTUALLY FAIL.
        //
        // This used to re-select slice 1 and assert no second emission. That
        // could not fail twice over: setActiveTxSlice() early-returns on an
        // unchanged index so clearAlcGainState() is never reached, and there is
        // no fresh sample by then so it would return false anyway
        // (aethersdr-agent, #5636 review).
        //
        // Removing an inactive meter must bypass clearAlcGainState() even
        // when the active meter has a live sample.
        model.setActiveTxSlice(0);
        model.updateValues({21}, {rawDb(12.0f)});
        const int before = emissions;
        report("the active ALC gain is live again before the removal",
               model.hasAlcGainValue() && nearlyEqual(model.alcGainDb(), 12.0f));
        model.removeMeter(41);   // the INACTIVE slice-9 ALCGAIN
        report("removing an inactive ALCGAIN meter emits no clear",
               emissions == before);
        report("and leaves the active reading standing",
               model.hasAlcGainValue() && nearlyEqual(model.alcGainDb(), 12.0f));
    }

    // Path 2 — disconnect.
    {
        MeterModel model;
        model.defineMeter(slcMeter(10, 0));
        model.defineMeter(txMeter(21, "ALCGAIN", "dB", 8));
        model.setActiveTxSlice(0);
        model.updateValues({21}, {rawDb(12.0f)});
        model.clear();
        report("disconnect resets the ALC gain to unity with no sample behind it",
               nearlyEqual(model.alcGainDb(), 0.0f) && !model.hasAlcGainValue());
    }

    // Path 3 — the radio withdraws the meter.
    {
        MeterModel model;
        model.defineMeter(slcMeter(10, 0));
        model.defineMeter(txMeter(21, "ALCGAIN", "dB", 8));
        model.setActiveTxSlice(0);
        model.updateValues({21}, {rawDb(12.0f)});

        int emissions = 0;
        QObject::connect(&model, &MeterModel::alcGainChanged,
                         [&](float) { ++emissions; });
        int removals = 0;
        QObject::connect(&model, &MeterModel::meterRemoved, [&](int index) {
            ++removals;
            report("meterRemoved subscribers see the withdrawn definition and routing gone",
                   index == 21 && model.meterDef(index) == nullptr
                       && !model.hasAlcGainMeter() && !model.hasAlcGainValue());
        });
        model.removeMeter(21);
        report("meter withdrawal notifies subscribers exactly once", removals == 1);
        report("removing the active ALCGAIN meter clears the gain and says so",
               nearlyEqual(model.alcGainDb(), 0.0f) && !model.hasAlcGainValue()
                   && emissions == 1);
    }
}

// The HL2's actual declaration, in its actual order. Every case above uses the
// Flex shape ("TX-", sourceIndex 8) because that is where the per-slice routing
// rules came from, and a meter that routes correctly there can still be
// unreachable on a one-transmitter radio: this backend declares source "TX"
// with sourceIndex 0, and it interleaves a RAD meter between the SLC block and
// the TX ones, which ENDS the manifest slice context. So the registration falls
// through to the implicit-slice path, and the reading is only visible because
// the resolver volunteers a single implicit modulator.
//
// That is a chain of three defaults, none of them stated at the declaration
// site, and getting any of them wrong publishes a meter the operator never
// sees — the 2->3 gap MeterSurfaces.h calls "completely invisible: nothing is
// wrong anywhere you would think to look."
void testHl2StyleDeclarationReachesTheAlcGainAccessor()
{
    MeterModel model;
    const auto hl2Meter = [](int index, const QString& name, const QString& unit) {
        MeterDef def;
        def.index = index;
        def.source = "TX";
        def.sourceIndex = 0;
        def.name = name;
        def.unit = unit;
        return def;
    };
    MeterDef slc;
    slc.index = 1;
    slc.source = "SLC";
    slc.sourceIndex = 0;
    slc.name = "LEVEL";
    slc.unit = "dBm";
    MeterDef paTemp;
    paTemp.index = 5;
    paTemp.source = "RAD";
    paTemp.sourceIndex = 0;
    paTemp.name = "PATEMP";
    paTemp.unit = "degC";

    model.defineMeter(slc);
    model.defineMeter(paTemp);                         // ends the SLC context
    model.defineMeter(hl2Meter(7, "ALC", "dBFS"));
    model.defineMeter(hl2Meter(8, "COMPPEAK", "dB"));
    model.defineMeter(hl2Meter(9, "ALCGAIN", "dB"));
    model.setActiveTxSlice(0);

    // Through updateValueByName, which is the entry point a backend that
    // decodes its own telemetry actually uses — meterUpdate("TX:ALCGAIN", db)
    // is split on the colon and arrives here.
    report("an HL2-shaped TX:ALCGAIN declaration is reachable by name",
           model.updateValueByName(QStringLiteral("TX"), QStringLiteral("ALCGAIN"),
                                   14.0f));
    report("...and its value reaches the accessor unconverted",
           nearlyEqual(model.alcGainDb(), 14.0f) && model.hasAlcGainValue());
    report("...without disturbing the ALC level meter beside it",
           nearlyEqual(model.swAlc(), -20.0f));
}

void testAlcClearsToPresentationFloor()
{
    for (const QString& unit : {QStringLiteral("dBFS"), QStringLiteral("Percent")}) {
        MeterModel model;
        report("ALC starts at the presentation floor", nearlyEqual(model.swAlc(), -20));
        model.defineMeter(slcMeter(10, 0));
        model.defineMeter(txMeter(20, "ALC", unit, 8));
        model.defineMeter(slcMeter(30, 1));
        model.defineMeter(txMeter(40, "ALC", unit, 9));
        model.setActiveTxSlice(1);
        model.updateValues({40}, {unit == "Percent" ? qint16(50) : rawDb(-8)});
        float emitted = 999;
        int emissions = 0;
        QObject::connect(&model, &MeterModel::swAlcChanged, [&](float value) {
            emitted = value;
            ++emissions;
        });
        model.setActiveTxSlice(0);
        report("a TX slice change emits the empty ALC presentation value",
               emissions == 1 && nearlyEqual(emitted, -20));
        model.setActiveTxSlice(0);
        report("re-selecting the TX slice does not emit another clear", emissions == 1);
        model.updateValues({20}, {unit == "Percent" ? qint16(50) : rawDb(-8)});
        model.removeMeter(20);
        report("active ALC removal emits the empty presentation value",
               emissions == 3 && nearlyEqual(emitted, -20));
        model.clear();
        report("disconnect resets ALC to the presentation floor", nearlyEqual(model.swAlc(), -20));
    }
}

void testTxMeterIdentityReuseAndContextLifetime()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(20, "ALC", "dBFS", 8));
    model.defineMeter(slcMeter(30, 1));
    model.defineMeter(txMeter(40, "ALC", "dBFS", 9));
    model.setActiveTxSlice(1);
    model.updateValues({40}, {rawDb(-8)});
    MeterDef replacement = txMeter(40, "UNRELATED", "dBFS", 9);
    model.defineMeter(replacement);
    model.updateValues({40}, {rawDb(-3)});
    report("an index reused for another meter cannot keep its ALC route",
           nearlyEqual(model.swAlc(), -20));
    model.removeMeter(30);
    model.removeMeter(10);
    model.removeMeter(20);
    model.removeMeter(40);
    model.defineMeter(txMeter(60, "ALC", "dBFS", 8));
    model.defineMeter(txMeter(80, "ALC", "dBFS", 9));
    model.setActiveTxSlice(0);
    model.updateValues({60, 80}, {rawDb(-6), rawDb(-12)});
    report("removed SLC context cannot poison a later context-free explicit map",
           nearlyEqual(model.swAlc(), -6));
    model.setActiveTxSlice(1);
    model.updateValues({60, 80}, {rawDb(-6), rawDb(-12)});
    report("context-free explicit ALC resolves the second slice", nearlyEqual(model.swAlc(), -12));

    MeterModel repurposed;
    repurposed.defineMeter(slcMeter(10, 0));
    repurposed.defineMeter(txMeter(20, "ALC", "dBFS", 0));
    repurposed.defineMeter(txMeter(40, "SC_MIC", "dBFS", 0));
    repurposed.defineMeter(slcMeter(30, 1));
    repurposed.defineMeter(txMeter(40, "ALC", "dBFS", 9));
    repurposed.setActiveTxSlice(1);
    repurposed.updateValues({20, 40}, {rawDb(-6), rawDb(-12)});
    report("repurposing an ID retains the incoming definition's SLC context",
           nearlyEqual(repurposed.swAlc(), -12));
}

void testExplicitAlcIsNotVolunteeredToAnotherSlice()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(20, "ALC", "dBFS", 8));
    model.defineMeter(slcMeter(30, 1));
    model.setActiveTxSlice(1);
    model.updateValues({20}, {rawDb(-3)});
    report("a lone explicitly associated ALC is not assigned to another slice",
           nearlyEqual(model.swAlc(), -20));
}

void testImplicitModulatorBeforeTxSelectionAndUnrelatedContext()
{
    MeterModel implicit;
    implicit.defineMeter(txMeter(20, "ALC", "dBFS", 0));
    implicit.defineMeter(txMeter(21, "COMPPEAK", "dB", 0));
    implicit.updateValues({20, 21}, {rawDb(-8), rawDb(6)});
    report("one implicit modulator can publish before a TX slice is selected",
           nearlyEqual(implicit.swAlc(), -8) && nearlyEqual(implicit.compPeak(), 6));
    MeterModel separate;
    separate.defineMeter(slcMeter(10, 1));
    MeterDef unrelated;
    unrelated.index = 15;
    unrelated.source = "RAD";
    unrelated.name = "PATEMP";
    unrelated.unit = "degC";
    separate.defineMeter(unrelated);
    separate.defineMeter(txMeter(20, "ALC", "dBFS", 8));
    separate.defineMeter(txMeter(40, "ALC", "dBFS", 9));
    separate.setActiveTxSlice(1);
    // The legacy fallback's base is 8 - min(SLC=1); slice 1 resolves source 8.
    separate.updateValues({20, 40}, {rawDb(-6), rawDb(-12)});
    report("an unrelated manifest block ends SLC context before explicit fallback",
           nearlyEqual(separate.swAlc(), -6));
}

void testDirectionalPowerUsesDirectReflectedMeter()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));
    model.defineMeter(txMeter(9, "REFPWR", "dBm"));
    model.defineMeter(txMeter(10, "SWR", "SWR"));

    bool emitted = false;
    bool reflectedPowerMeasured = false;
    float forwardWatts = 0.0f;
    float reflectedWatts = 0.0f;
    float swr = 0.0f;
    QObject::connect(&model, &MeterModel::directionalPowerMetersChanged,
                     [&emitted, &forwardWatts, &reflectedWatts, &swr,
                      &reflectedPowerMeasured](float forward, float reflected,
                                               float ratio, bool /*swrValid*/,
                                               bool measured) {
        emitted = true;
        forwardWatts = forward;
        reflectedWatts = reflected;
        swr = ratio;
        reflectedPowerMeasured = measured;
    });

    model.updateValues({8, 9, 10},
                       {rawDb(50.0f), rawDb(36.0206f), rawDb(1.5f)});

    report("REFPWR is converted from dBm to measured watts",
           emitted && reflectedPowerMeasured
               && nearlyEqual(forwardWatts, 100.0f)
               && nearlyEqual(reflectedWatts, 4.0f)
               && nearlyEqual(model.reflectedPower(), 4.0f)
               && nearlyEqual(swr, 1.5f)
               && model.hasRecentReflectedPower(500));

    model.removeMeter(9);
    emitted = false;
    reflectedPowerMeasured = true;
    model.updateValues({8, 10}, {rawDb(50.0f), rawDb(1.5f)});

    report("missing REFPWR requests calculated fallback",
           emitted && !reflectedPowerMeasured
               && nearlyEqual(model.reflectedPower(), 0.0f)
               && !model.hasRecentReflectedPower(500));

    model.clear();
    report("disconnect clears reflected-power state",
           nearlyEqual(model.reflectedPower(), 0.0f)
               && model.reflectedPowerUpdatedAtMs() == 0);
}

void testNativeSwrRemainsRadioProvidedAtLowPower()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));
    model.defineMeter(txMeter(10, "SWR", "SWR"));

    float emittedSwr = 0.0f;
    QObject::connect(&model, &MeterModel::txMetersChanged,
                     [&emittedSwr](float, float swr) {
        emittedSwr = swr;
    });

    model.updateValues({8, 10}, {rawDb(6.1f), rawDb(1.0859375f)});

    report("MeterModel preserves the radio-native SWR sample at low power",
           nearlyEqual(model.fwdPowerInstant(), 0.004f)
               && nearlyEqual(model.swr(), 1.0859375f)
               && nearlyEqual(emittedSwr, 1.0859375f));
}

// #4540: the fast-attack/slow-decay smoothing on FWDPWR is right during a
// transmission and wrong at the end of one. A radio with no carrier reports
// 0 dBm = 0.001 W, and an exponential decay converges on that rather than
// reaching it, so the display kept claiming forward power after unkey.
void testForwardPowerSnapsToZeroWhenTheCarrierStops()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));

    // Transmitting: ~36.5 dBm is about 4.5 W, the level measured on the bench.
    model.updateValues({8}, {rawDb(36.5f)});
    const bool keyed = model.fwdPower() > 1.0f;

    // Unkey. The radio reports 0 dBm — NOT a small power, no power.
    model.updateValues({8}, {rawDb(0.0f)});

    report("MeterModel drops forward power to zero on the first no-carrier sample",
           keyed && nearlyEqual(model.fwdPower(), 0.0f));
}

// The decay is what made this visible on the bench: without the fix the reading
// was still 3.45 W 200 ms after unkey and took ~2.9 s to fall away. Feeding
// several no-carrier samples reproduces exactly that window.
void testForwardPowerDoesNotLingerAcrossRepeatedNoCarrierSamples()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));

    model.updateValues({8}, {rawDb(36.5f)});
    for (int i = 0; i < 5; ++i) {
        model.updateValues({8}, {rawDb(0.0f)});
    }

    report("MeterModel reports no forward power while the carrier is absent",
           nearlyEqual(model.fwdPower(), 0.0f));
}

// The smoothing must survive for real readings — this is a display filter that
// exists for a reason (#980), and the fix must not flatten it.
void testForwardPowerStillSmoothsRealReadings()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));

    const ReceiveReceipt now = ReceiveReceipt::now();
    model.updateValuesWithReceiptForTest({8}, {36.5f},
                                         {now.monotonicNs - 50'000'000, now.utcMs - 50});
    const float first = model.fwdPower();
    model.updateValuesWithReceiptForTest({8}, {30.0f}, now);

    // Slow-decay smoothing means the displayed value must LAG the new reading,
    // sitting between the two rather than snapping to the lower one.
    const float after = model.fwdPower();
    report("MeterModel still smooths a genuine drop in forward power",
           first > 4.0f && after < first && after > 1.5f);
}

// The threshold has to catch the no-carrier floor WITHOUT swallowing a genuine
// low-power reading, so pin the boundary from the other side: a value just above
// kNoCarrierWatts must stay on the smoothed path rather than snapping to zero.
//
// 0.7 dBm is ~0.00117 W — a hair above the 0.0011 W threshold, and the closest a
// real reading can plausibly sit to it. If a future change widens the threshold
// this is the test that fails.
void testForwardPowerJustAboveTheThresholdStaysSmoothed()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));

    const ReceiveReceipt now = ReceiveReceipt::now();
    model.updateValuesWithReceiptForTest({8}, {36.5f},
                                         {now.monotonicNs - 50'000'000, now.utcMs - 50});
    const float keyed = model.fwdPower();
    model.updateValuesWithReceiptForTest({8}, {0.7f}, now);

    // Smoothed, so it must LAG rather than snap: still well above zero after one
    // sample. A snap-to-zero here would mean the threshold had eaten a real
    // reading.
    const float after = model.fwdPower();
    report("MeterModel keeps smoothing a reading just above the no-carrier floor",
           keyed > 4.0f && after > 0.01f);
}

void feedReceivedMeter(MeterModel& model, quint16 id, float value,
                       qint64 monotonicNs, qint64 utcMs,
                       const ReceiveDataLease& lease)
{
    ReceiveMeterBatch batch;
    batch.lease = lease;
    batch.receipt = {monotonicNs, utcMs};
    batch.samples.append(ReceiveMeterSample{id, value, lease});
    model.updateReceivedValues(batch);
}

void testForwardPowerDtSmoothingMatchesFlex20Hz()
{
    const auto epoch = std::make_shared<ReceiveDataEpoch>();
    epoch->active.store(true, std::memory_order_release);
    const ReceiveDataLease lease(epoch);

    const qint64 baseNs = receiveMonotonicNs() - 5'000'000'000LL;
    const qint64 baseMs = QDateTime::currentMSecsSinceEpoch() - 5000;
    constexpr qint64 kFlexDtNs = 50'000'000LL;

    // FlexRadio dBm meter at 20 Hz (dt = 50 ms).
    MeterModel flexDbm;
    flexDbm.defineMeter(txMeter(8, "FWDPWR", "dBm"));
    const float dbm20W = 10.0f * std::log10(20.0f * 1000.0f);
    const float dbm100W = 10.0f * std::log10(100.0f * 1000.0f);

    feedReceivedMeter(flexDbm, 8, dbm20W, baseNs, baseMs, lease);
    const float seeded = flexDbm.fwdPower();

    feedReceivedMeter(flexDbm, 8, dbm100W, baseNs + kFlexDtNs, baseMs + 50, lease);
    const float afterAttack = flexDbm.fwdPower();
    const double attackAlpha =
        static_cast<double>(afterAttack - seeded) / static_cast<double>(flexDbm.fwdPowerInstant() - seeded);

    feedReceivedMeter(flexDbm, 8, dbm20W, baseNs + 2 * kFlexDtNs, baseMs + 100, lease);
    const float afterDecay = flexDbm.fwdPower();
    const double decayAlpha =
        static_cast<double>(afterAttack - afterDecay)
        / static_cast<double>(afterAttack - flexDbm.fwdPowerInstant());

    report("Flex 20 Hz (dt=50 ms) attack alpha matches legacy 0.50 within 1e-6",
           std::fabs(attackAlpha - 0.50) < 1e-6);
    report("Flex 20 Hz (dt=50 ms) decay alpha matches legacy 0.15 within 1e-6",
           std::fabs(decayAlpha - 0.15) < 1e-6);

    // Multi-step 20 Hz trajectory must match fixed-alpha recurrence bit-for-bit.
    MeterModel flexWatts;
    flexWatts.defineMeter(txMeter(8, "FWDPWR", "Watts"));
    const std::vector<float> sequence = {20.0f, 100.0f, 100.0f, 100.0f, 20.0f, 20.0f, 20.0f};
    float legacyExpected = 0.0f;
    bool exactMatch = true;
    for (std::size_t i = 0; i < sequence.size(); ++i) {
        const float w = sequence[i];
        feedReceivedMeter(flexWatts, 8, w,
                          baseNs + static_cast<qint64>(i) * kFlexDtNs,
                          baseMs + static_cast<qint64>(i) * 50, lease);
        if (i == 0) {
            legacyExpected = w;
        } else {
            const float legacyAlpha = (w > legacyExpected) ? 0.5f : 0.15f;
            legacyExpected = legacyAlpha * w + (1.0f - legacyAlpha) * legacyExpected;
        }
        if (std::fabs(flexWatts.fwdPower() - legacyExpected) > 1e-5f) {
            exactMatch = false;
        }
    }
    report("Flex 20 Hz multi-step attack/decay trajectory has zero regression", exactMatch);
}

void testForwardPowerCadenceTransitions()
{
    const auto epoch = std::make_shared<ReceiveDataEpoch>();
    epoch->active.store(true, std::memory_order_release);
    const ReceiveDataLease lease(epoch);

    const qint64 baseNs = receiveMonotonicNs() - 5'000'000'000LL;
    const qint64 baseMs = QDateTime::currentMSecsSinceEpoch() - 5000;

    {
        MeterModel ic9700;
        ic9700.defineMeter(txMeter(8, "FWDPWR", "Watts"));
        feedReceivedMeter(ic9700, 8, 20.0f, baseNs, baseMs, lease);
        const float seed = ic9700.fwdPower();
        feedReceivedMeter(ic9700, 8, 100.0f, baseNs + 200'000'000, baseMs + 200, lease);
        const float rise = ic9700.fwdPower();
        feedReceivedMeter(ic9700, 8, 20.0f, baseNs + 400'000'000, baseMs + 400, lease);
        report("IC-9700 at 200 ms passes 20 / 100 / 20 W directly",
               seed == 20.0f && rise == 100.0f && ic9700.fwdPower() == 20.0f);
        report("activity trend stays independent of the direct IC-9700 gauge",
               nearlyEqual(ic9700.fwdPowerTrend(), 54.0f)
                   && ic9700.fwdPowerInstant() == 20.0f);
    }

    {
        constexpr qint64 kDtNs = 100'000'000LL;
        MeterModel directModel;
        directModel.defineMeter(txMeter(8, "FWDPWR", "Watts"));
        feedReceivedMeter(directModel, 8, 5.0f, baseNs, baseMs, lease);
        feedReceivedMeter(directModel, 8, 100.0f, baseNs + kDtNs, baseMs + 100, lease);
        const float afterRise = directModel.fwdPower();
        feedReceivedMeter(directModel, 8, 10.0f, baseNs + 2 * kDtNs, baseMs + 200, lease);
        const float afterFall = directModel.fwdPower();
        report("100 ms samples pass rising and partial falling steps directly",
               std::fabs(afterRise - 100.0f) < 1e-5f
                   && std::fabs(afterFall - 10.0f) < 1e-5f);
    }

    {
        constexpr qint64 kDtNs = 214'000'000LL;

        MeterModel model;
        model.defineMeter(txMeter(8, "FWDPWR", "Watts"));
        feedReceivedMeter(model, 8, 1.0f, baseNs, baseMs, lease);
        feedReceivedMeter(model, 8, 100.0f, baseNs + kDtNs, baseMs + 214, lease);
        const float afterRise = model.fwdPower();
        feedReceivedMeter(model, 8, 25.0f, baseNs + 2 * kDtNs, baseMs + 428, lease);
        const float afterFall = model.fwdPower();
        report("214 ms samples pass rising and partial falling steps directly",
               std::fabs(afterRise - 100.0f) < 1e-5f
                   && std::fabs(afterFall - 25.0f) < 1e-5f);
    }

    {
        MeterModel flexJitter;
        flexJitter.defineMeter(txMeter(8, "FWDPWR", "Watts"));
        // Establish 50 ms fast cadence first.
        feedReceivedMeter(flexJitter, 8, 20.0f, baseNs, baseMs, lease);
        feedReceivedMeter(flexJitter, 8, 100.0f, baseNs + 50'000'000LL, baseMs + 50, lease);
        const float after50 = flexJitter.fwdPower(); // 60.0 W
        // Single 100 ms jitter gap during decay stays on the smooth Flex wall-clock IIR.
        feedReceivedMeter(flexJitter, 8, 10.0f, baseNs + 150'000'000LL, baseMs + 150, lease);
        const double expectedSmooth =
            10.0 + (60.0 - 10.0) * std::exp(-0.100 / (-0.050 / std::log(1.0 - 0.15)));
        report("single 100 ms jitter spike on established 20 Hz Flex stream stays smoothed",
               std::fabs(after50 - 60.0f) < 1e-5f
                   && std::fabs(flexJitter.fwdPower() - expectedSmooth) < 1e-3);
        // Sustained slow cadence (2nd consecutive >= 80 ms sample) switches cleanly to direct.
        feedReceivedMeter(flexJitter, 8, 80.0f, baseNs + 250'000'000LL, baseMs + 250, lease);
        report("sustained slow cadence switches cleanly to direct pass-through",
               std::fabs(flexJitter.fwdPower() - 80.0f) < 1e-5f);
    }

    // Reset on unkey (zero) and clear(): receipt clock & cadence state do not leak across overs.
    {
        MeterModel resetModel;
        resetModel.defineMeter(txMeter(8, "FWDPWR", "Watts"));
        feedReceivedMeter(resetModel, 8, 100.0f, baseNs, baseMs, lease);
        feedReceivedMeter(resetModel, 8, 0.0f, baseNs + 50'000'000LL, baseMs + 50, lease);
        const bool droppedToZero = nearlyEqual(resetModel.fwdPower(), 0.0f);

        // New over 2 seconds later at 50 ms cadence must start cleanly.
        const qint64 over2Ns = baseNs + 2'000'000'000LL;
        feedReceivedMeter(resetModel, 8, 20.0f, over2Ns, baseMs + 2000, lease);
        feedReceivedMeter(resetModel, 8, 100.0f, over2Ns + 50'000'000LL, baseMs + 2050, lease);
        const double alphaOver2 = (resetModel.fwdPower() - 20.0) / 80.0;
        report("FWDPWR receipt clock resets cleanly on unkey zero",
               droppedToZero && std::fabs(alphaOver2 - 0.50) < 1e-6);

        resetModel.clear();
        resetModel.defineMeter(txMeter(8, "FWDPWR", "Watts"));
        feedReceivedMeter(resetModel, 8, 20.0f, baseNs, baseMs, lease);
        feedReceivedMeter(resetModel, 8, 100.0f, baseNs + 50'000'000LL, baseMs + 50, lease);
        const double alphaAfterClear = (resetModel.fwdPower() - 20.0) / 80.0;
        report("FWDPWR receipt clock resets cleanly on disconnect clear()",
               std::fabs(alphaAfterClear - 0.50) < 1e-6);
    }
}

void testForwardPowerIntervalBoundaries()
{
    const auto step = [](qint64 gapNs) {
        MeterModel model;
        model.defineMeter(txMeter(8, "FWDPWR", "Watts"));
        const ReceiveReceipt now = ReceiveReceipt::now();
        model.updateValuesWithReceiptForTest({8}, {20.0f},
                                             {now.monotonicNs - gapNs, now.utcMs - gapNs / 1'000'000});
        model.updateValuesWithReceiptForTest({8}, {100.0f}, now);
        return model.fwdPower();
    };
    // One 50 ms attack halves the remaining distance to the new sample.
    const double afterOneMs = 100.0 - 80.0 * std::pow(0.5, 1.0 / 50.0);
    report("sub-millisecond intervals use the 1 ms attack",
           std::fabs(step(1) - afterOneMs) < 1e-4
               && std::fabs(step(1'000'000) - afterOneMs) < 1e-4);
    const double beforeCutoff = 100.0 - 80.0 * std::pow(0.5, 79.999999 / 50.0);
    report("first slow gap bypasses at exactly 80 ms",
           std::fabs(step(79'999'999) - beforeCutoff) < 1e-4
               && step(80'000'000) == 100.0f);
}

void testForwardPowerTrendLifetime()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "Watts"));
    model.defineMeter(txMeter(9, "SWR", "SWR"));
    model.updateValues({8}, {20});
    model.updateValues({8}, {100});
    model.updateValues({9}, {rawDb(3.0f)});
    report("SWR alone cannot advance the forward-power trend",
           nearlyEqual(model.fwdPowerTrend(), 60.0f));
    model.removeMeter(8);
    report("withdrawing FWDPWR clears the activity trend", model.fwdPowerTrend() == 0.0f);
    model.defineMeter(txMeter(8, "FWDPWR", "Watts"));
    model.updateValues({8}, {5});
    report("the next definition seeds its own trend", model.fwdPowerTrend() == 5.0f);
    model.clear();
    report("disconnect clears the activity trend", model.fwdPowerTrend() == 0.0f);
}

void testForwardPowerZeroTimestampPreservesLegacySmoothing()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "Watts"));
    const qint64 utcMs = QDateTime::currentMSecsSinceEpoch();
    const ReceiveReceipt zeroReceipt{0, utcMs};

    model.updateValuesWithReceiptForTest({8}, {20.0f}, zeroReceipt);
    const float seeded = model.fwdPower();

    model.updateValuesWithReceiptForTest({8}, {100.0f}, zeroReceipt);
    const float afterAttack = model.fwdPower();
    const double attackAlpha = (afterAttack - seeded) / (100.0 - seeded);

    model.updateValuesWithReceiptForTest({8}, {20.0f}, zeroReceipt);
    const float afterDecay = model.fwdPower();
    const double decayAlpha = (afterAttack - afterDecay) / (afterAttack - 20.0);

    model.updateValuesWithReceiptForTest({8}, {0.0f}, zeroReceipt);

    report("legacy zero-timestamp callers preserve 0.50 attack and 0.15 decay",
           nearlyEqual(seeded, 20.0f)
               && std::fabs(attackAlpha - 0.50) < 1e-6
               && std::fabs(decayAlpha - 0.15) < 1e-6
               && nearlyEqual(model.fwdPower(), 0.0f));

    // Equal monotonic timestamps also fall back cleanly to legacy alpha, and
    // extreme gaps on an established fast stream clamp safely to 2.0 s without NaN/inf.
    MeterModel edgeModel;
    edgeModel.defineMeter(txMeter(8, "FWDPWR", "Watts"));
    const qint64 t0 = receiveMonotonicNs() - 15'000'000'000LL;
    edgeModel.updateValuesWithReceiptForTest({8}, {20.0f}, {t0, utcMs - 15000});
    edgeModel.updateValuesWithReceiptForTest({8}, {100.0f}, {t0, utcMs - 15000});
    const double equalTsAlpha = (edgeModel.fwdPower() - 20.0) / 80.0;

    // Establish fast cadence (50 ms) then hit a single 10 s gap -> clamps to 2.0 s.
    edgeModel.updateValuesWithReceiptForTest({8}, {60.0f}, {t0 + 50'000'000LL, utcMs - 14950});
    edgeModel.updateValuesWithReceiptForTest({8}, {10.0f},
                                             {t0 + 10'050'000'000LL, utcMs - 4950});
    const double expectedClampedDecay =
        10.0 + (60.0 - 10.0) * std::exp(-2.0 / (-0.050 / std::log(1.0 - 0.15)));
    report("equal timestamps fall back to legacy alpha and huge dt clamps to 2.0 s",
           std::fabs(equalTsAlpha - 0.50) < 1e-6
               && std::isfinite(edgeModel.fwdPower())
               && std::fabs(edgeModel.fwdPower() - expectedClampedDecay) < 1e-3);
}

// Find a meter entry by name in the allMeters() array.
QJsonObject meterNamed(const QJsonArray& all, const QString& name)
{
    for (const auto& v : all) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("name")).toString() == name)
            return o;
    }
    return {};
}

// #4533: SWR is derived from forward/reflected power, so once the TX meters go
// stale it is a leftover from the previous transmit, not a measurement. Showing
// it as live sends the operator hunting a non-existent antenna fault.
void testSwrIsLiveWhileTxMetersAreFresh()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));
    model.defineMeter(txMeter(10, "SWR", "SWR"));

    model.updateValues({8, 10}, {rawDb(30.0f), rawDb(2.88f)});

    const QJsonObject swr = meterNamed(model.allMeters(), QStringLiteral("SWR"));
    report("MeterModel reports SWR as live immediately after a TX sample",
           swr.value(QStringLiteral("has_value")).toBool()
               && nearlyEqual(static_cast<float>(swr.value(QStringLiteral("value")).toDouble()),
                              2.88f)
               && model.swrIfLive().has_value());
}

// The GUI reads SWR from the SIGNALS, not from allMeters(). Gating only the
// array left the displayed value untouched — an HL2 showed 255.99 on screen
// while the meter list correctly reported no value. Assert the signals too.
void testStaleSwrIsNotEmittedToConsumers()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));
    model.defineMeter(txMeter(10, "SWR", "SWR"));

    float txSwr = -1.0f;
    float dirSwr = -1.0f;
    bool txSwrValid = false;
    bool dirSwrValid = false;
    QObject::connect(&model, &MeterModel::txMetersChanged,
                     [&txSwr, &txSwrValid](float, float swr, bool valid) {
        txSwr = swr; txSwrValid = valid;
    });
    QObject::connect(&model, &MeterModel::directionalPowerMetersChanged,
                     [&dirSwr, &dirSwrValid](float, float, float swr,
                                             bool valid, bool) {
        dirSwr = swr; dirSwrValid = valid;
    });

    // A real transmit — forward power AND a ratio in the same packet. Both
    // signals must carry the measured value.
    model.updateValues({8, 10}, {rawDb(36.5f), rawDb(2.5f)});
    const bool liveOk = nearlyEqual(txSwr, 2.5f) && nearlyEqual(dirSwr, 2.5f);

    // Now the case that reached the screen: the carrier stops, so forward power
    // reads 0 dBm, and the radio keeps chattering a saturated SWR — 255.99, the
    // ratio of two noise samples — with no power behind it.
    model.updateValues({8, 10}, {rawDb(0.0f), rawDb(255.99f)});

    report("MeterModel does not emit a saturated SWR with no forward power (txMetersChanged)",
           liveOk && txSwr < 100.0f && !txSwrValid);
    report("MeterModel does not emit a saturated SWR with no forward power (directional)",
           liveOk && dirSwr < 100.0f && !dirSwrValid);
}

// The configuration the review found uncovered (#4536 blocker 1): a backend
// that declares FWDPWR but NEVER publishes it — the HL2, whose forward counts
// are uncalibrated so it deliberately sends only TX:SWR, itself gated at the
// source on real drive. Its SWR must publish as VALID on its own freshness:
// the earlier forward-power gate zeroed it forever, hiding a real mismatch on
// the one backend whose SWR is most trustworthy.
void testSwrWithoutForwardPowerBackendIsValid()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));   // declared, never sent
    model.defineMeter(txMeter(10, "SWR", "SWR"));

    float txSwr = -1.0f;
    bool  txSwrValid = false;
    QObject::connect(&model, &MeterModel::txMetersChanged,
                     [&txSwr, &txSwrValid](float, float swr, bool valid) {
        txSwr = swr; txSwrValid = valid;
    });

    // HL2 keyed into a genuine 3:1 mismatch: SWR arrives, FWDPWR never does.
    model.updateValues({10}, {rawDb(3.0f)});

    report("HL2-shaped backend (SWR, no FWDPWR ever) publishes a VALID SWR",
           txSwrValid && nearlyEqual(txSwr, 3.0f)
               && model.swrIfLive().has_value());

    // And the same reading goes ABSENT once the sample itself ages out.
    model.setLastSwrUpdateMsForTest(
        QDateTime::currentMSecsSinceEpoch() - MeterModel::kTxMeterStaleMs - 1);
    report("HL2-shaped backend SWR goes absent when the sample ages",
           !model.swrIfLive().has_value());
}

void testSwrIsSuppressedOnceTxMetersGoStale()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));
    model.defineMeter(txMeter(10, "SWR", "SWR"));

    model.updateValues({8, 10}, {rawDb(30.0f), rawDb(2.88f)});

    // Age the TX meters past the staleness window without sleeping.
    model.setLastTxMeterUpdateMsForTest(QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));
    // SWR gates on its own stamp now (#4536) — age it in step.
    model.setLastSwrUpdateMsForTest(QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));

    const QJsonObject swr = meterNamed(model.allMeters(), QStringLiteral("SWR"));
    report("MeterModel suppresses a stale SWR reading (has_value=false, age=-1)",
           swr.value(QStringLiteral("has_value")).toBool() == false
               && swr.value(QStringLiteral("value")).isNull()
               && swr.value(QStringLiteral("age_ms")).toInt() == -1
               && !model.swrIfLive().has_value());
}

// metersForSource() is a second view of the same model, and it duplicated
// allMeters()' loop WITHOUT the gate — so a `tx`-source query answered
// has_value=true for the very meter `all` reported as absent. Two views of one
// model disagreeing about one reading is the disagreement #4533 was filed about,
// so both have to answer the same way.
void testStaleSwrIsAlsoSuppressedInMetersForSource()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "dBm"));
    model.defineMeter(txMeter(10, "SWR", "SWR"));

    model.updateValues({8, 10}, {rawDb(30.0f), rawDb(2.88f)});
    model.setLastTxMeterUpdateMsForTest(QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));
    // SWR gates on its own stamp now (#4536) — age it in step.
    model.setLastSwrUpdateMsForTest(QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));

    const QJsonObject fromAll =
        meterNamed(model.allMeters(), QStringLiteral("SWR"));
    const QJsonArray txSource = model.metersForSource(QStringLiteral("TX-"), 8);
    const QJsonObject fromSource =
        meterNamed(txSource, QStringLiteral("SWR"));

    report("MeterModel suppresses a stale SWR in metersForSource too",
           // Guard against a vacuous pass: the query must actually have matched.
           !txSource.isEmpty()
               && fromSource.value(QStringLiteral("has_value")).toBool() == false
               && fromSource.value(QStringLiteral("value")).isNull()
               && fromSource.value(QStringLiteral("age_ms")).toInt() == -1
               // and the two views agree, which is the actual invariant
               && fromSource.value(QStringLiteral("has_value"))
                      == fromAll.value(QStringLiteral("has_value")));
}

// The suppression must be specific to SWR — a receive meter that has nothing to
// do with the transmit path must keep reporting while the radio is idle.
void testStaleTxMetersDoNotSuppressReceiveMeters()
{
    MeterModel model;
    model.defineMeter(slcMeter(3, 0));
    model.defineMeter(txMeter(10, "SWR", "SWR"));

    model.updateValues({3, 10}, {rawDb(-64.0f), rawDb(2.88f)});
    model.setLastTxMeterUpdateMsForTest(QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));
    // SWR gates on its own stamp now (#4536) — age it in step.
    model.setLastSwrUpdateMsForTest(QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));

    const QJsonArray all = model.allMeters();
    const QJsonObject swr = meterNamed(all, QStringLiteral("SWR"));
    const QJsonObject lvl = meterNamed(all, QStringLiteral("LEVEL"));

    report("MeterModel keeps receive meters live when the TX meters are stale",
           swr.value(QStringLiteral("has_value")).toBool() == false
               && lvl.value(QStringLiteral("has_value")).toBool() == true);
}

// The freshness flag the support-bundle snapshot publishes must agree with the
// SWR gate it is meant to explain.
//
// RadioModel::troubleshootingSnapshot() reports tx_forward_power_w (which holds
// its last smoothed value) next to tx_swr (which goes null once the TX meters
// go stale), and qualifies the pair with tx_meters_fresh. If that flag could
// ever read true while swrIfLive() returned nullopt, the caveat would be absent
// exactly when it is needed and the reader would take the held wattage for a
// live one. Both derive from hasRecentTxMeters(kTxMeterStaleMs); this pins that
// they cannot disagree. (#4533 review)
// Suppression must not LATCH. After a stale window, the next SWR sample has to
// restore liveness — that is the property an operator depends on the first time
// they key up following a long receive period, and it is the one direction the
// other tests never exercise: they start fresh and go stale, never the reverse.
//
// Without this, a regression that suppressed SWR permanently once it had aged
// out would still pass every other case here. (#4536 review)
void testSwrRecoversAfterAFreshSampleFollowsAStaleWindow()
{
    MeterModel model;
    model.defineMeter(txMeter(10, "SWR", "SWR"));

    model.updateValues({10}, {rawDb(2.88f)});
    const bool liveBefore = model.swrIfLive().has_value();

    // Age it past the window, the way a long receive period would.
    model.setLastTxMeterUpdateMsForTest(
        QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));
    model.setLastSwrUpdateMsForTest(
        QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));
    const bool suppressedWhileStale = !model.swrIfLive().has_value();
    const QJsonObject staleEntry = meterNamed(model.allMeters(), QStringLiteral("SWR"));
    const bool arrayAbsentWhileStale =
        !staleEntry.value(QStringLiteral("has_value")).toBool();

    // Key up again: one fresh sample, nothing else changed.
    model.updateValues({10}, {rawDb(1.42f)});

    const auto recovered = model.swrIfLive();
    const QJsonObject liveEntry = meterNamed(model.allMeters(), QStringLiteral("SWR"));

    report("MeterModel restores SWR liveness when a fresh sample follows a stale window",
           liveBefore && suppressedWhileStale && arrayAbsentWhileStale
               && recovered.has_value() && nearlyEqual(*recovered, 1.42f)
               && liveEntry.value(QStringLiteral("has_value")).toBool()
               && nearlyEqual(
                      static_cast<float>(liveEntry.value(QStringLiteral("value")).toDouble()),
                      1.42f));
}

void testSwrLivenessAgreesWithTxMeterFreshness()
{
    MeterModel model;
    model.defineMeter(txMeter(10, "SWR", "SWR"));
    model.updateValues({10}, {rawDb(2.88f)});

    const bool freshWhileLive = model.hasRecentTxMeters(MeterModel::kTxMeterStaleMs);
    const bool haveSwrWhileLive = model.swrIfLive().has_value();

    model.setLastTxMeterUpdateMsForTest(QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));
    // SWR gates on its own stamp now (#4536) — age it in step.
    model.setLastSwrUpdateMsForTest(QDateTime::currentMSecsSinceEpoch() - (MeterModel::kTxMeterStaleMs + 500));

    const bool freshWhenStale = model.hasRecentTxMeters(MeterModel::kTxMeterStaleMs);
    const bool haveSwrWhenStale = model.swrIfLive().has_value();

    report("MeterModel TX-meter freshness and SWR liveness agree in both directions",
           freshWhileLive && haveSwrWhileLive
               && !freshWhenStale && !haveSwrWhenStale);
}

} // namespace


// --- TX-filter taps (#4649) -------------------------------------------------

// Regression guard for the bug that would have shipped: the check used to also
// require SC_MIC, which is the PC/remote-audio entry point ONLY. A hardware mic
// (BAL/LINE/ACC) joins the chain later via the CODEC ADC and never registers
// there, so requiring it silently disabled the whole feature for every operator
// on a real microphone. The filter taps alone must be sufficient.
void testTxFilterLevelsDoNotRequireScMic()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(29, "SC_FILT_1", "dBFS"));
    model.defineMeter(txMeter(32, "SC_FILT_2", "dBFS"));
    model.setActiveTxSlice(0);

    // No SC_MIC meter defined at all, and none ever published.
    model.updateValues({29, 32}, {rawDb(-8.0f), rawDb(-70.0f)});

    report("TX filter levels are usable without SC_MIC (hardware-mic operators)",
           model.hasTxFilterLevels()
               && nearlyEqual(model.scFilt1(), -8.0f)
               && nearlyEqual(model.scFilt2(), -70.0f));
}

// SC_FILT_1 publishes at 20 fps and SC_FILT_2 at 10, so emitting on whichever
// arrives would hand a consumer one fresh value and a partner up to 100 ms old.
// Publication is tied to the slower tap; a lone SC_FILT_1 update must stay quiet.
void testTxFilterLevelsPublishOnTheSlowerTap()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(29, "SC_FILT_1", "dBFS"));
    model.defineMeter(txMeter(32, "SC_FILT_2", "dBFS"));
    model.setActiveTxSlice(0);

    int emissions = 0;
    QObject::connect(&model, &MeterModel::txFilterLevelsChanged,
                     &model, [&emissions](float, float) { ++emissions; });

    model.updateValues({29}, {rawDb(-8.0f)});          // fast tap alone
    const bool quietOnFastTap = (emissions == 0);

    model.updateValues({32}, {rawDb(-70.0f)});         // slow tap closes the pair
    const bool emitsOnSlowTap = (emissions == 1);

    report("TX filter levels publish on the slower tap only",
           quietOnFastTap && emitsOnSlowTap);
}

// A radio can publish one TX waveform meter block per active slice. Keying a
// single index per meter would be last-definition-wins, and the TX-filter check
// would silently watch some other slice's filter.
void testActiveTxSliceSelectsTxFilterTaps()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(slcMeter(11, 1));
    model.defineMeter(txMeter(29, "SC_FILT_1", "dBFS", 8));
    model.defineMeter(txMeter(32, "SC_FILT_2", "dBFS", 8));
    model.defineMeter(txMeter(59, "SC_FILT_1", "dBFS", 9));
    model.defineMeter(txMeter(62, "SC_FILT_2", "dBFS", 9));

    model.setActiveTxSlice(1);
    model.updateValues({29, 32, 59, 62},
                       {rawDb(-1.0f), rawDb(-2.0f), rawDb(-8.0f), rawDb(-70.0f)});

    report("active TX slice selects its own TX filter taps",
           model.hasTxFilterLevels()
               && nearlyEqual(model.scFilt1(), -8.0f)
               && nearlyEqual(model.scFilt2(), -70.0f));
}

// The stored levels describe one slice's chain. After a slice change a
// comparison must not straddle the two.
void testChangingActiveTxSliceDropsStaleFilterLevels()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(29, "SC_FILT_1", "dBFS", 8));
    model.defineMeter(txMeter(32, "SC_FILT_2", "dBFS", 8));
    // Declare the taps in slice A's block before moving to slice B's block.
    model.defineMeter(slcMeter(11, 1));
    model.setActiveTxSlice(0);
    model.updateValues({29, 32}, {rawDb(-8.0f), rawDb(-70.0f)});
    const bool hadLevels = model.hasTxFilterLevels();

    model.setActiveTxSlice(1);

    report("changing the active TX slice drops stale filter levels",
           hadLevels && !model.hasTxFilterLevels());
}

// Removing either tap must invalidate the pair rather than leave a level
// describing a meter that no longer exists.
void testRemovingATxFilterTapInvalidatesThePair()
{
    MeterModel model;
    model.defineMeter(slcMeter(10, 0));
    model.defineMeter(txMeter(29, "SC_FILT_1", "dBFS"));
    model.defineMeter(txMeter(32, "SC_FILT_2", "dBFS"));
    model.setActiveTxSlice(0);
    model.updateValues({29, 32}, {rawDb(-8.0f), rawDb(-70.0f)});
    const bool hadLevels = model.hasTxFilterLevels();

    model.removeMeter(32);

    report("removing a TX filter tap invalidates the pair",
           hadLevels && !model.hasTxFilterLevels());
}

void testPaCurrentIsDistinctFromTemperature()
{
    MeterModel model;
    MeterDef current;
    current.index = 90;
    current.source = "RAD";
    current.name = "PACURRENT";
    current.unit = "Amps";
    current.low = 0.0;
    current.high = 25.0;
    model.defineMeter(current);

    float published = -1.0f;
    QObject::connect(&model, &MeterModel::paCurrentChanged,
                     [&published](float amps) { published = amps; });
    model.updateValueByName("RAD", "PACURRENT", 7.5f);

    report("PA current is exposed without fabricating PA temperature",
           model.hasPaCurrentMeter() && model.hasPaCurrent()
               && nearlyEqual(model.paCurrent(), 7.5f)
               && nearlyEqual(published, 7.5f) && !model.hasPaTemp());
}

void testConvertedPowerPreservesPrecision()
{
    MeterModel model;
    model.defineMeter(txMeter(8, "FWDPWR", "Watts"));
    float signalled = -1.0f;
    QObject::connect(&model, &MeterModel::txPeakChanged,
                     [&signalled](float watts) { signalled = watts; });
    const float watts = 100.0f / 143.0f; // IC-7300MK2 Po raw 2, below one watt.
    report("converted native power update is accepted",
           model.updateValueByName("TX-", "FWDPWR", watts, 8));
    report("sub-watt native power survives both model and signal",
           std::fabs(model.fwdPowerInstant() - watts) < 0.00001f
               && std::fabs(signalled - watts) < 0.00001f
               && model.fwdPowerUpdatedAtMs() > 0);
    const qint64 timestamp = model.fwdPowerUpdatedAtMs();
    report("non-finite converted power is rejected without a fresh timestamp",
           !model.updateValueByName("TX-", "FWDPWR",
                                    std::numeric_limits<float>::quiet_NaN(), 8)
               && !model.updateValueByName("TX-", "FWDPWR",
                                          std::numeric_limits<float>::infinity(), 8)
               && model.fwdPowerUpdatedAtMs() == timestamp
               && std::fabs(model.fwdPowerInstant() - watts) < 0.00001f);
    model.updateValues({8}, {5});
    report("legacy wire Watts remain integer-valued",
           nearlyEqual(model.fwdPowerInstant(), 5.0f));

    MeterModel flex;
    flex.defineMeter(txMeter(8, "FWDPWR", "dBm"));
    flex.updateValues({8}, {rawDb(40.0f)});
    report("Flex fixed-point dBm decoding still produces ten watts",
           nearlyEqual(flex.fwdPowerInstant(), 10.0f));
}

// The amplifier meter manifest exactly as a FLEX-8600 publishes it with a
// PGXL and a TGXL both attached (captured 2026-09-15, firmware 3.8.9 / 1.2.17):
//
//   12 src=AMP num=0x16C58EE4 nam=FWD  low=30.0 hi=63.0 unit=dBm   <- PGXL
//   13 src=AMP num=0x16C58EE4 nam=RL   low=0.3  hi=60.0 unit=dB
//   14 src=AMP num=0x16C58EE4 nam=DRV  low=10.0 hi=50.0 unit=dBm
//   15 src=AMP num=0x16C58EE4 nam=ID   low=0.0  hi=70.0 unit=Amps
//   16 src=AMP num=0x16C58EE4 nam=TEMP low=0.0  hi=100.0 unit=degC
//   17 src=AMP num=0x49BBFC97 nam=FWD  low=30.0 hi=63.0 unit=dBm   <- TGXL
//   18 src=AMP num=0x49BBFC97 nam=RL   low=0.3  hi=60.0 unit=dB
constexpr int kPgxlHandle = 0x16C58EE4;
constexpr int kTgxlHandle = 0x49BBFC97;

MeterDef ampMeter(int index, int handle, const QString& name,
                  const QString& unit, double low, double high)
{
    MeterDef def;
    def.index = index;
    def.source = "AMP";
    def.sourceIndex = handle;
    def.name = name;
    def.unit = unit;
    def.low = low;
    def.high = high;
    def.description = "External Meter";
    return def;
}

void defineAmpManifest(MeterModel& model)
{
    model.defineMeter(ampMeter(12, kPgxlHandle, "FWD",  "dBm",  30.0, 63.0));
    model.defineMeter(ampMeter(13, kPgxlHandle, "RL",   "dB",    0.3, 60.0));
    model.defineMeter(ampMeter(14, kPgxlHandle, "DRV",  "dBm",  10.0, 50.0));
    model.defineMeter(ampMeter(16, kPgxlHandle, "TEMP", "degC",  0.0, 100.0));
    model.defineMeter(ampMeter(17, kTgxlHandle, "FWD",  "dBm",  30.0, 63.0));
    model.defineMeter(ampMeter(18, kTgxlHandle, "RL",   "dB",    0.3, 60.0));
}

// The amplifier's drive meter reaches the amplifier's consumers, in watts.
void testAmplifierDriveMeterIsRouted()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    defineAmpManifest(model);

    float drive = -1.0f;
    bool valid = false;
    QObject::connect(&model, &MeterModel::ampMetersChanged,
                     [&](float, float, float, float d, bool v) { drive = d; valid = v; });

    // 40.4 dBm is what the PGXL reported at its input on a steady carrier
    // while the radio's own exciter meter read 9.8 W.
    model.updateValues({14}, {rawDb(40.4f)});
    report("amplifier drive meter is routed and converted to watts",
           valid && nearlyEqual(drive, 10.96f));
}

// Drive is absent, not zero, when the amplifier publishes no DRV meter. A
// gauge resting at 0 W would read as "no drive" rather than "not measured".
void testAmplifierDriveIsAbsentWithoutTheMeter()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    model.defineMeter(ampMeter(12, kPgxlHandle, "FWD", "dBm", 30.0, 63.0));

    bool sawValid = true;
    QObject::connect(&model, &MeterModel::ampMetersChanged,
                     [&](float, float, float, float, bool v) { sawValid = v; });

    model.updateValues({12}, {rawDb(60.0f)});
    report("drive reads absent when the amplifier publishes no DRV meter",
           !sawValid);
}

// Withdrawing the meter withdraws the reading with it: a drive figure must not
// outlive the meter it came from.
void testRemovingTheDriveMeterClearsTheReading()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    defineAmpManifest(model);
    model.updateValues({14}, {rawDb(40.4f)});

    bool valid = true;
    QObject::connect(&model, &MeterModel::ampMetersChanged,
                     [&](float, float, float, float, bool v) { valid = v; });

    model.removeMeter(14);
    model.updateValues({12}, {rawDb(60.0f)});
    report("removing the drive meter clears the drive reading", !valid);
}

// The PGXL's drain current and PA heatsink temperature reach the amplifier's
// consumers in amps and degrees Celsius. The values are ones the radio and the
// PGXL both reported during a tune on a FLEX-8600 with PGXL firmware 3.9.8.
void testAmplifierVitalsAreRouted()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    defineAmpManifest(model);
    model.defineMeter(ampMeter(15, kPgxlHandle, "ID", "Amps", 0.0, 70.0));

    float amps = -1.0f, degC = -1.0f;
    bool ampsValid = false, degCValid = false;
    QObject::connect(&model, &MeterModel::ampVitalsChanged,
                     [&](float a, bool av, bool, float t, bool tv, bool) {
                         amps = a; ampsValid = av; degC = t; degCValid = tv;
                     });

    model.updateValues({15, 16}, {qint16(19.2f * 256.0f), qint16(44.1f * 64.0f)});
    report("amplifier drain current is routed and converted to amps",
           ampsValid && nearlyEqual(amps, 19.2f));
    report("amplifier PA heatsink temperature is routed and converted to degrees Celsius",
           degCValid && nearlyEqual(degC, 44.1f));

    model.removeMeter(15);
    report("removing the drain current meter withdraws the reading",
           !ampsValid && degCValid);
}

// Each reading carries its own "arrived in this packet" flag. While only ID
// keeps arriving, TEMP is not reported as updated, so a consumer cannot restamp
// a stale heatsink temperature as fresh.
void testVitalFreshnessIsPerReading()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    defineAmpManifest(model);
    model.defineMeter(ampMeter(15, kPgxlHandle, "ID", "Amps", 0.0, 70.0));

    bool idUpdated = false, tempUpdated = false;
    QObject::connect(&model, &MeterModel::ampVitalsChanged,
                     [&](float, bool, bool iu, float, bool, bool tu) {
                         idUpdated = iu; tempUpdated = tu;
                     });

    model.updateValues({15, 16}, {qint16(19.2f * 256.0f), qint16(44.1f * 64.0f)});
    report("a packet carrying both readings marks both updated",
           idUpdated && tempUpdated);

    idUpdated = tempUpdated = false;
    model.updateValues({15}, {qint16(20.0f * 256.0f)});
    report("a packet carrying only ID marks ID updated and TEMP not",
           idUpdated && !tempUpdated);

    idUpdated = tempUpdated = false;
    model.updateValues({16}, {qint16(45.0f * 64.0f)});
    report("a packet carrying only TEMP marks TEMP updated and ID not",
           !idUpdated && tempUpdated);
}

// A tuner's ID meter, should one ever appear, must not land on the amplifier.
void testTunerDrainCurrentIsNotRoutedToTheAmplifier()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    model.defineMeter(ampMeter(19, kTgxlHandle, "ID", "Amps", 0.0, 70.0));

    bool sawValid = false;
    QObject::connect(&model, &MeterModel::ampVitalsChanged,
                     [&](float, bool av, bool, float, bool, bool) { sawValid = sawValid || av; });

    model.updateValues({19}, {qint16(3.0f * 256.0f)});
    report("a tuner's drain current meter is not routed to the amplifier", !sawValid);
}

// Nor a tuner's TEMP: on the amplifier it would also hold off the PGXL's own
// PA heatsink reading while it looked fresh.
void testTunerTemperatureIsNotRoutedToTheAmplifier()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    model.defineMeter(ampMeter(20, kTgxlHandle, "TEMP", "degC", 0.0, 100.0));

    bool sawValid = false;
    QObject::connect(&model, &MeterModel::ampVitalsChanged,
                     [&](float, bool, bool, float, bool tv, bool) { sawValid = sawValid || tv; });

    model.updateValues({20}, {qint16(40.0f * 64.0f)});
    report("a tuner's temperature meter is not routed to the amplifier", !sawValid);
}

// The two FWD meters are told apart by handle, and the manifest arrives BEFORE
// the TGXL handle is known on a cold start. The rescan in setTgxlHandle is what
// stops the tuner's FWD landing on the amplifier's gauge — without it the two
// definitions are last-match-wins and meter 17 overwrites meter 12.
void testAmpAndTunerMetersSplitByHandleAfterALateHandle()
{
    MeterModel model;
    defineAmpManifest(model);          // no TGXL handle yet
    model.defineMeter(ampMeter(15, kPgxlHandle, "ID", "Amps", 0.0, 70.0));
    model.defineMeter(ampMeter(19, kTgxlHandle, "ID", "Amps", 0.0, 70.0));
    model.defineMeter(ampMeter(20, kTgxlHandle, "TEMP", "degC", 0.0, 100.0));
    model.setTgxlHandle(kTgxlHandle);  // learned afterwards

    float ampFwd = -1.0f;
    float tunerFwd = -1.0f;
    float ampAmps = -1.0f, ampDegC = -1.0f;
    QObject::connect(&model, &MeterModel::ampVitalsChanged,
                     [&](float a, bool av, bool, float t, bool tv, bool) {
                         if (av) ampAmps = a;
                         if (tv) ampDegC = t;
                     });
    QObject::connect(&model, &MeterModel::ampMetersChanged,
                     [&](float f, float, float, float, bool) { ampFwd = f; });
    QObject::connect(&model, &MeterModel::tgxlMetersChanged,
                     [&](float f, float) { tunerFwd = f; });

    // 60.0 dBm = 1000 W through the amplifier, 59.0 dBm = 794 W past the tuner.
    model.updateValues({12, 17}, {rawDb(60.0f), rawDb(59.0f)});
    report("amplifier and tuner forward power split by handle",
           nearlyEqual(ampFwd, 1000.0f) && nearlyEqual(tunerFwd, 794.33f));

    // The same rescan covers ID and TEMP: the tuner's readings (meters 19, 20)
    // must not displace the amplifier's.
    model.updateValues({15, 19, 20, 16},
                       {qint16(19.2f * 256.0f), qint16(3.0f * 256.0f),
                        qint16(40.0f * 64.0f), qint16(44.1f * 64.0f)});
    report("amplifier and tuner drain current / temperature split by handle",
           nearlyEqual(ampAmps, 19.2f) && nearlyEqual(ampDegC, 44.1f));
}

// With a second amplifier on the radio, the PGXL's meters are the ones whose
// source index is its handle (FlexLib Radio.FindMetersByAmplifier). The other
// amplifier's are defined last here, so "not the tuner" alone would let them win.
void testOnlyTheAmplifiersOwnMetersReachIt()
{
    constexpr int kOtherAmpHandle = 0x2A7D11C3;
    float ampFwd = -1.0f, ampAmps = -1.0f, ampDegC = -1.0f;
    auto watch = [&](MeterModel& model) {
        QObject::connect(&model, &MeterModel::ampVitalsChanged,
                         [&](float a, bool av, bool, float t, bool tv, bool) {
                             if (av) ampAmps = a;
                             if (tv) ampDegC = t;
                         });
        QObject::connect(&model, &MeterModel::ampMetersChanged,
                         [&](float f, float, float, float, bool) { ampFwd = f; });
    };
    auto defineBoth = [](MeterModel& model) {
        model.defineMeter(ampMeter(12, kPgxlHandle, "FWD", "dBm", 30.0, 63.0));
        model.defineMeter(ampMeter(15, kPgxlHandle, "ID", "Amps", 0.0, 70.0));
        model.defineMeter(ampMeter(16, kPgxlHandle, "TEMP", "degC", 0.0, 100.0));
        model.defineMeter(ampMeter(21, kOtherAmpHandle, "FWD", "dBm", 30.0, 63.0));
        model.defineMeter(ampMeter(22, kOtherAmpHandle, "ID", "Amps", 0.0, 70.0));
        model.defineMeter(ampMeter(23, kOtherAmpHandle, "TEMP", "degC", 0.0, 100.0));
    };
    auto feed = [](MeterModel& model) {
        // PGXL: 1000 W, 19.2 A, 44.1 degC. The other amplifier: 501 W, 5 A, 30 degC.
        model.updateValues({12, 15, 16, 21, 22, 23},
                           {rawDb(60.0f), qint16(19.2f * 256.0f), qint16(44.1f * 64.0f),
                            rawDb(57.0f), qint16(5.0f * 256.0f), qint16(30.0f * 64.0f)});
    };

    MeterModel known;   // handle reported before the manifest
    watch(known);
    known.setAmpHandle(kPgxlHandle);
    defineBoth(known);
    feed(known);
    report("a second amplifier's meters do not reach the PGXL",
           nearlyEqual(ampFwd, 1000.0f) && nearlyEqual(ampAmps, 19.2f)
               && nearlyEqual(ampDegC, 44.1f));
    bool withdrawn = false;
    QObject::connect(&known, &MeterModel::ampVitalsChanged,
                     [&](float, bool av, bool, float, bool tv, bool) {
                         withdrawn = !av && !tv;
                     });
    known.setAmpHandle(kOtherAmpHandle);   // re-route: the old readings go
    report("a re-route withdraws the amplifier's readings until the next sample",
           withdrawn);

    ampFwd = ampAmps = ampDegC = -1.0f;
    MeterModel late;    // manifest first, handle afterwards: the rescan applies it
    watch(late);
    defineBoth(late);
    late.setAmpHandle(kPgxlHandle);
    feed(late);
    report("the amplifier's handle re-routes meters defined before it",
           nearlyEqual(ampFwd, 1000.0f) && nearlyEqual(ampAmps, 19.2f)
               && nearlyEqual(ampDegC, 44.1f));
}

// The drive meter follows the same handle rule as FWD and RL. Only the PGXL
// publishes DRV today; a tuner-handle DRV must not reach the amplifier panel.
void testTunerHandleDriveDoesNotReachTheAmplifier()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    model.defineMeter(ampMeter(12, kPgxlHandle, "FWD", "dBm", 30.0, 63.0));
    model.defineMeter(ampMeter(19, kTgxlHandle, "DRV", "dBm", 10.0, 50.0));

    bool valid = true;
    QObject::connect(&model, &MeterModel::ampMetersChanged,
                     [&](float, float, float, float, bool v) { valid = v; });

    model.updateValues({19}, {rawDb(40.0f)});
    model.updateValues({12}, {rawDb(60.0f)});
    report("a tuner-handle drive meter never reaches the amplifier", !valid);
}

// The relay is only the live meter source when a POWER sample actually landed.
// ampMetersChanged fires for TEMP and DRV too, and a consumer that treats
// those as a power sample holds the relay "fresh" at 0 W — locking out the
// amplifier's own socket on exactly the station that needs it (#4805).
void testAmpPowerFlagTracksOnlyPowerMeters()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    defineAmpManifest(model);

    report("no amp power before any sample", !model.hasAmpPower());

    // Temperature alone is not a power sample.
    model.updateValues({16}, {rawDb(43.9f)});
    report("a temperature sample is not a power sample", !model.hasAmpPower());

    // Neither is drive.
    model.updateValues({14}, {rawDb(40.4f)});
    report("a drive sample is not a power sample", !model.hasAmpPower());

    // Forward power is.
    model.updateValues({12}, {rawDb(60.0f)});
    report("forward power sets the amp power flag", model.hasAmpPower());
}

// Withdrawing an amplifier meter has to be ANNOUNCED, not just cached away:
// the panel only ever hears about these meters through ampMetersChanged, so
// without an emit it keeps rendering the last reading of a meter that is gone.
void testWithdrawingAnAmpMeterAnnouncesItself()
{
    MeterModel model;
    model.setTgxlHandle(kTgxlHandle);
    defineAmpManifest(model);
    model.updateValues({14}, {rawDb(40.4f)});

    int emits = 0;
    bool valid = true;
    QObject::connect(&model, &MeterModel::ampMetersChanged,
                     [&](float, float, float, float, bool v) { ++emits; valid = v; });

    // No value packet afterwards — the removal alone must speak.
    model.removeMeter(14);
    report("removing the drive meter announces the loss on its own",
           emits == 1 && !valid);

    model.removeMeter(12);
    report("removing forward power clears the amp power flag",
           !model.hasAmpPower());
}

void testMeterObservationWindow()
{
    MeterObservationWindow window;
    const MeterDef power = txMeter(8, "FWDPWR", "Watts", 8);
    window.start(1000, 1000);
    window.observe(power, 900, 10.0f, 1000);
    auto meter = [&window]() {
        return window.snapshot().value("meters").toArray().first().toObject();
    };
    report("window excludes cached pre-window RF from peak",
           meter().value("peakInWindow").isNull()
               && !meter().value("receivedInWindow").toBool());
    window.observe(power, 1500, 0.6993f, 1500);
    report("fresh arrival preserves the preceding 600 ms gap",
           meter().value("maxAgeMs").toInt() == 600);
    report("window peak keeps fractional watts",
           std::fabs(meter().value("peakInWindow").toDouble() - 0.6993) < 0.00001);
    report("window reports first-sample wait separately",
           meter().value("firstSampleDelayMs").toInt() == 500);
    // A timer delayed beyond the deadline must not extend the window or
    // include the next transmission's higher peak.
    window.observe(power, 2600, 20.0f, 2600);
    report("late callback clamps age and peak to the requested window",
           meter().value("maxAgeMs").toInt() == 600
               && window.snapshot().value("observedMs").toInt() == 1000
               && meter().value("peakInWindow").toDouble() < 1.0);
    window.start(3000, 1000);
    window.observe(power, 0, 0.0f, 3000);
    window.observe(power, 0, 0.0f, 4000);
    report("unfed meter does not claim zero age or measured zero watts",
           meter().value("maxAgeMs").isNull()
               && meter().value("peakInWindow").isNull()
               && !meter().value("receivedInWindow").toBool());
    window.start(4200, 500);
    window.observe(power, 4300, 0.5f, 4300);
    window.observe(power, 4300, 15.0f, 4300);
    window.observe(power, 4300, 0.5f, 4300);
    window.observe(power, 4300, 0.5f, 4350); // later cached snapshot
    report("equal-millisecond arrivals and cache reads retain the true peak",
           nearlyEqual(meter().value("peakInWindow").toDouble(), 15.0f)
               && meter().value("firstSampleDelayMs").toInt() == 100);
    window.start(5000, 1000);
    window.observe(power, 5000, 0.5f, 5000);
    window.observe(power, 5000, 0.5f, 6500);
    report("a completely stalled stream accumulates age through deadline",
           meter().value("maxAgeMs").toInt() == 1000);
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    testSuffixedSliceMeterIdReachesItsOwnReceiver();
    testBareSliceMeterIdStillReachesTheFirstReceiver();
    testUnsuffixedSourcesKeepMatchAnyResolution();
    testSlc1SourceNeverKeysTheSliceCache();
    testMeterIdSplitEdges();
    testWithdrawingAnUndeclaredMeterChangesNothing();

    testAdjacentMetersDoNotSynthesizeCompression();
    testCompPeakDirectlyExposesCompression();
    testCompPeakClampsToGaugeRange();
    {
        MeterModel model;
        MeterDef comp = txMeter(28, "COMPPEAK");
        comp.source = "TX";
        comp.sourceIndex = 0;
        model.defineMeter(comp);
        model.setActiveTxSlice(0);
        model.setCompressionMaximumDb(30.0f);
        model.updateValueByName("TX", "COMPPEAK", 30.0f);
        report("declared30dB compression survives model and signal path", nearlyEqual(model.compPeak(),30.0f));
        model.setCompressionMaximumDb(25.0f);
        report("next default session restores25dB compression range", nearlyEqual(model.compPeak(),25.0f));
    }
    testActiveTxSliceSelectsCompPeak();
    testZeroSourceCompPeakUsesSliceContext();
    testSingleImplicitCompPeakFollowsTransmitToAnySlice();
    testImplicitCompPeakIsNotVolunteeredWhenAnExplicitMapExists();
    testSparseSliceIdsUseManifestDerivedWaveformBase();
    testAfterEqAndScMicDoNotAffectCompression();
    testRemovingCompPeakMarksCompressionUnavailable();
    testRemovingAdjacentMetersDoesNotClearCompPeak();
    testMicPeakAvailabilityTracksTheMeterList();
    testForwardPowerHonoursItsDeclaredUnit();
    testReflectedPowerHonoursItsDeclaredUnit();
    testPercentDirectionalPowerNeverBecomesWatts();
    testAlcPercentIsMappedOntoTheGaugeRange();
    testActiveTxSliceSelectsAlcAndItsUnit();
    testMixedSourceAlcUsesManifestSliceContext();
    testMixedSourceTxWaveformMetersUseManifestSliceContext();
    testZeroSourceAlcUsesSliceContext();
    testSingleImplicitAlcFollowsTransmitToAnySlice();
    testTxMeterRedefinitionsPreserveTheirSlice();
    testAlcGainIsRoutedAndConvertedByNobody();
    testAlcGainClearsOnEveryPathThatInvalidatesIt();
    testHl2StyleDeclarationReachesTheAlcGainAccessor();
    testAlcClearsToPresentationFloor();
    testTxMeterIdentityReuseAndContextLifetime();
    testExplicitAlcIsNotVolunteeredToAnotherSlice();
    testImplicitModulatorBeforeTxSelectionAndUnrelatedContext();
    testDirectionalPowerUsesDirectReflectedMeter();
    testNativeSwrRemainsRadioProvidedAtLowPower();
    testForwardPowerSnapsToZeroWhenTheCarrierStops();
    testForwardPowerDoesNotLingerAcrossRepeatedNoCarrierSamples();
    testForwardPowerStillSmoothsRealReadings();
    testForwardPowerJustAboveTheThresholdStaysSmoothed();
    testForwardPowerDtSmoothingMatchesFlex20Hz();
    testForwardPowerCadenceTransitions();
    testForwardPowerIntervalBoundaries();
    testForwardPowerTrendLifetime();
    testForwardPowerZeroTimestampPreservesLegacySmoothing();
    testSwrIsLiveWhileTxMetersAreFresh();
    testSwrIsSuppressedOnceTxMetersGoStale();
    testStaleSwrIsNotEmittedToConsumers();
    testSwrWithoutForwardPowerBackendIsValid();
    testStaleSwrIsAlsoSuppressedInMetersForSource();
    testStaleTxMetersDoNotSuppressReceiveMeters();
    testSwrRecoversAfterAFreshSampleFollowsAStaleWindow();
    testSwrLivenessAgreesWithTxMeterFreshness();

    testTxFilterLevelsDoNotRequireScMic();
    testTxFilterLevelsPublishOnTheSlowerTap();
    testActiveTxSliceSelectsTxFilterTaps();
    testChangingActiveTxSliceDropsStaleFilterLevels();
    testRemovingATxFilterTapInvalidatesThePair();
    testPaCurrentIsDistinctFromTemperature();
    testConvertedPowerPreservesPrecision();
    testMeterObservationWindow();

    testAmplifierDriveMeterIsRouted();
    testAmplifierDriveIsAbsentWithoutTheMeter();
    testRemovingTheDriveMeterClearsTheReading();
    testAmplifierVitalsAreRouted();
    testVitalFreshnessIsPerReading();
    testTunerDrainCurrentIsNotRoutedToTheAmplifier();
    testTunerTemperatureIsNotRoutedToTheAmplifier();
    testAmpAndTunerMetersSplitByHandleAfterALateHandle();
    testOnlyTheAmplifiersOwnMetersReachIt();
    testTunerHandleDriveDoesNotReachTheAmplifier();
    testAmpPowerFlagTracksOnlyPowerMeters();
    testWithdrawingAnAmpMeterAnnouncesItself();

    {
        MeterModel model;
        int absoluteReadings = 0;
        QObject::connect(&model, &MeterModel::sLevelChanged, &model,
            [&](int, float) { ++absoluteReadings; });
        MeterDef relative = slcMeter(700, 7);
        relative.unit = "dBFS";
        model.defineMeter(relative);
        model.updateValueByName("SLC", "LEVEL", -35.0f, 7);
        report("relative RF never emits calibrated dBm", absoluteReadings == 0);
        report("relative RF never enters absolute lookup", !model.sLevelForSlice(7));
        report("relative RF is available with its own reference", model.relativeLevelForSlice(7) == -35.0f);
        model.removeMeter(700);
        model.defineMeter(relative);
        report("recreated receiver cannot inherit the old reading", !model.relativeLevelForSlice(7));
        for (int id = 0; id < 8; ++id) {
            relative.index = 700 + id; relative.sourceIndex = id;
            model.defineMeter(relative);
            model.updateValueByName("SLC", "LEVEL", -20.0f - id, id);
        }
        model.removeMeter(703);
        for (int id = 0; id < 8; ++id) {
            report("relative RF stays associated with stable receiver ID",
                id == 3 ? !model.relativeLevelForSlice(id)
                        : model.relativeLevelForSlice(id) == -20.0f - id);
        }
        report("unselected receiver cannot fall back to first meter", !model.relativeLevelForSlice(-1));
        relative.unit = "dBm";
        model.defineMeter(relative);
        report("unit change cannot reinterpret an old relative sample", !model.sLevelForSlice(7));
        model.updateValueByName("SLC", "LEVEL", -73, 7);
        report("calibrated meter still publishes dBm", model.sLevelForSlice(7) == -73 && absoluteReadings == 1);
        const quint64 delayed = model.liveSignalRevision(7);
        model.defineMeter(relative);
        model.updateValueByName("SLC", "LEVEL", -85, 7);
        report("a newer sample or repeated definition preserves delayed presentation",
               delayed && model.liveSignalRevision(7) == delayed && model.sLevelForSlice(7) == -85);
        model.removeMeter(relative.index);
        report("withdrawal cancels delayed presentation", !model.liveSignalRevision(7));
        model.defineMeter(relative);
        model.updateValueByName("SLC", "LEVEL", -73, 7);
        report("reusing an ID and value cannot revive a withdrawn sample",
               model.liveSignalRevision(7) && model.liveSignalRevision(7) != delayed);
        model.clear();
        report("disconnect clears relative RF", !model.relativeLevelForSlice(7));
    }

    return g_failed == 0 ? 0 : 1;
}
