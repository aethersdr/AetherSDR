// Per-radio RX level calibration for the HL2 (#7842).
//
// Part A pins the arithmetic: a measured full scale moves the S-meter and the
// pan offset together, holds a constant signal at one dBm across an LNA change,
// and leaves the AGC ceiling alone. Part B pins the path from the radio-scoped
// store to Hl2Backend's reference at connect, and the levelcal.* verbs. Part C
// pins the radio-swap clear on one reused backend, Part D the calibrate success
// path through a receiver built without a wire.
// Socket-free: the boardMaxRx connect skips discovery; nothing is keyed.

#include "TestDspBuildWait.h"
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/RadioSettingsScope.h"
#include "core/backends/RadioCapabilities.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/Hl2DbReference.h"
#include "core/backends/hl2/Hl2LevelCal.h"
#include "core/backends/hl2/Hl2RxDsp.h"

#include <QCoreApplication>
#include <QObject>
#include <QString>
#include <QVariant>
#include <QVariantMap>

#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>

namespace AetherSDR::hl2 {
struct Hl2LevelCalTestAccess {
    // One receiver with a DSP object, no connect and no wire (the
    // hl2_session_memory_test seam), and this radio's identity.
    static int bringUpOneReceiver(Hl2Backend& b, const QString& serial)
    {
        b.m_radioSerial = serial;
        b.m_boardMaxRx = Hl2Backend::kAssumedBoardMaxRx;
        b.buildReceivers(1);
        const Hl2Backend::Receiver* r = b.rx(0);
        const auto* ids = b.m_ids.byDdc(0);
        return (r && r->dsp && ids) ? ids->uiNumber : -1;
    }
    // A reading through the production path: Hl2RxDsp::meterUpdate -> backend.
    static void meter(Hl2Backend& b, float dbfs)
    {
        emit b.rx(0)->dsp->meterUpdate(dbfs);
    }
    static void setKeyed(Hl2Backend& b, bool on) { b.m_keyed = on; }
    static void setTxTail(Hl2Backend& b, bool on) { b.m_txTailPending = on; }
    static void setOverload(Hl2Backend& b, FrontEndLevel level)
    {
        b.m_lastFrontEndOverload.level = level;
    }
    static double smoothed(Hl2Backend& b) { return b.rx(0)->sMeter.value(); }
};
}

using namespace AetherSDR;
using hl2::Hl2DbReference;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::fprintf(stderr, "%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) {
        ++g_failures;
    }
}

bool near(double a, double b, double tol = 1e-9)
{
    return std::fabs(a - b) < tol;
}

// ---------------------------------------------------------------------------
// PART A — the arithmetic, on Hl2DbReference and Hl2LevelCal alone.
// ---------------------------------------------------------------------------
void partA_arithmetic()
{
    Hl2DbReference ref;
    check(near(ref.fullScaleDbm(), Hl2DbReference::kFullScaleDbmAtZeroGain) && !ref.isCalibrated(),
          "absent a measurement: derived +3 dBm, not calibrated");

    // #7842's report: a -73 dBm (S9) generator reads S7, 12 dB low.
    ref.setLnaGainDb(Hl2DbReference::kDefaultLnaGainDb);
    const double dbfs = -73.0 - 12.0 - ref.offsetDb();      // what the ADC delivers
    const double readBefore = ref.toDbm(dbfs);
    check(near(readBefore, -85.0), "uncalibrated, the signal reads -85 dBm");

    const std::optional<double> fs =
        Hl2LevelCal::fullScaleFromReading(ref.fullScaleDbm(), -73.0, readBefore);
    check(fs && near(*fs, Hl2DbReference::kFullScaleDbmAtZeroGain + 12.0),
          "calibrating to -73 dBm raises full scale by the 12 dB shortfall");

    const double agcBefore = ref.agcCeilingDb(65);
    const double lnaOffsetBefore = ref.lnaOffsetDb();
    ref.setFullScaleDbm(*fs);
    check(ref.isCalibrated(), "a measured figure calibrates the reference");
    check(near(ref.toDbm(dbfs), -73.0), "the S-meter now reads the generator's -73 dBm");
    check(near(dbfs + ref.offsetDb(), ref.toDbm(dbfs)),
          "the pan offset moved by the same amount as the meter");
    check(near(ref.agcCeilingDb(65), agcBefore) && near(ref.lnaOffsetDb(), lnaOffsetBefore),
          "the AGC ceiling (lnaOffsetDb only) does not move with the calibration");

    // The same antenna signal after an LNA change: the ADC sees the gain step.
    for (const double gain : {-12.0, 0.0, 6.0, 33.0, 48.0}) {
        const double dbfsAtGain = dbfs + (gain - Hl2DbReference::kDefaultLnaGainDb);
        Hl2DbReference moved = ref;
        moved.setLnaGainDb(gain);
        check(near(moved.toDbm(dbfsAtGain), -73.0),
              "after calibration an LNA change keeps a constant signal at -73 dBm");
    }

    check(!Hl2LevelCal::fullScaleFromReading(3.0, -73.0, -73.0 - 21.0),
          "a reading more than 20 dB off is refused, not clamped");
    check(!Hl2LevelCal::fullScaleFromReading(3.0, -73.0, -73.0 + 21.0),
          "in either direction");
    check(!Hl2LevelCal::fullScaleFromReading(3.0, -73.0,
                                             std::numeric_limits<double>::quiet_NaN()),
          "a non-finite reading is refused");

    ref.clearFullScaleDbm();
    check(near(ref.fullScaleDbm(), Hl2DbReference::kFullScaleDbmAtZeroGain) && !ref.isCalibrated(),
          "a reset restores the derived +3 dBm and clears isCalibrated()");
}

// ---------------------------------------------------------------------------
// PART B — store -> backend at connect, and the levelcal.* verbs.
// ---------------------------------------------------------------------------
struct Reply {
    bool ok = false;
    bool error = false;
    QVariantMap map;
    QString reason;
};

Reply ask(hl2::Hl2Backend& backend, const QString& verb, const QVariant& arg = {})
{
    Reply r;
    const auto a = QObject::connect(&backend, &IRadioBackend::extensionResult, &backend,
                                    [&r](quint64 id, const QVariant& v) {
        if (id == 42) {
            r.ok = true;
            r.map = v.toMap();
        }
    });
    const auto b = QObject::connect(&backend, &IRadioBackend::extensionError, &backend,
                                    [&r](quint64 id, const QString& reason) {
        if (id == 42) {
            r.error = true;
            r.reason = reason;
        }
    });
    backend.invokeExtension(QStringLiteral("hl2"), verb, 42, arg);
    QObject::disconnect(a);
    QObject::disconnect(b);
    return r;
}

void connectTo(hl2::Hl2Backend& backend, const QString& serial)
{
    RadioConnectRequest request;
    request.host = QStringLiteral("192.0.2.1");
    request.serial = serial;
    request.params.insert(QStringLiteral("boardMaxRx"), 4);
    backend.connectRadio(request);
}

double squelchPanOffset(const hl2::Hl2Backend& backend)
{
    const auto sql = backend.capabilities().squelchLevelScale;
    return sql ? sql->offsetDb : std::numeric_limits<double>::quiet_NaN();
}

bool panCalibrated(const hl2::Hl2Backend& backend)
{
    const auto amp = backend.capabilities().panAmplitude;
    return amp && amp->calibratedDbm;
}

void partB_storeAndVerbs()
{
    const QString measured = QStringLiteral("AA:BB:CC:DD:78:42");
    const QString fresh = QStringLiteral("AA:BB:CC:DD:78:43");
    const RadioSettingsScope measuredScope(QStringLiteral("hl2"), measured);
    const RadioSettingsScope freshScope(QStringLiteral("hl2"), fresh);
    check(Hl2LevelCal::saveFullScaleDbm(measuredScope, 15.0), "a measured figure is stored");
    check(!Hl2LevelCal::loadFullScaleDbm(freshScope), "the other radio has none");

    // One backend per connect here; Part C covers a second connect on the
    // same instance.
    const auto stored = [&measuredScope] {
        return Hl2LevelCal::loadFullScaleDbm(measuredScope)
            .value_or(std::numeric_limits<double>::quiet_NaN());
    };

    {
        hl2::Hl2Backend backend;
        // Unconnected: no identity, so nothing may be written (it would become
        // the family-wide row every HL2 inherits).
        check(ask(backend, QStringLiteral("levelcal.set"), 9.0).error,
              "levelcal.set without a radio identity is refused");
    }

    double sqlUncal = 0.0;
    {
        hl2::Hl2Backend backend;
        connectTo(backend, fresh);
        const Reply r = ask(backend, QStringLiteral("levelcal.get"));
        check(r.ok && near(r.map.value(QStringLiteral("fullScaleDbm")).toDouble(), 3.0)
                  && !r.map.value(QStringLiteral("calibrated")).toBool(),
              "a radio with no stored figure connects on the derived +3 dBm, uncalibrated");
        check(near(backend.displayOffsetDb(), 3.0 - backend.lnaEffectiveDb()),
              "its meter offset is 3 - LNA");
        check(!panCalibrated(backend), "and the pan is not declared calibrated");
        sqlUncal = squelchPanOffset(backend);
        backend.disconnectRadio();
    }

    hl2::Hl2Backend backend;
    connectTo(backend, measured);
    Reply r = ask(backend, QStringLiteral("levelcal.get"));
    check(r.ok && near(r.map.value(QStringLiteral("fullScaleDbm")).toDouble(), 15.0)
              && r.map.value(QStringLiteral("calibrated")).toBool(),
          "the stored figure is applied at connect and marks the radio calibrated");
    check(near(backend.displayOffsetDb(), 15.0 - backend.lnaEffectiveDb()),
          "the S-meter offset carries the stored full scale");
    check(near(squelchPanOffset(backend) - sqlUncal, 12.0),
          "the pan-axis squelch scale moves by the same 12 dB");
    check(!panCalibrated(backend), "but the pan is not declared calibrated: it reads a carrier 6 dB high");

    // No meter reading has arrived on a socket-free backend.
    r = ask(backend, QStringLiteral("levelcal.calibrate"),
            QVariantMap{{QStringLiteral("knownDbm"), -73.0}, {QStringLiteral("slice"), 0}});
    check(r.error && !r.ok, "levelcal.calibrate without an S-meter reading is refused");
    check(near(stored(), 15.0), "and stores nothing");

    check(ask(backend, QStringLiteral("levelcal.set"), 40.0).error,
          "a full scale outside the plausible range is refused");

    int capsChanged = 0;
    const auto caps = QObject::connect(&backend, &IRadioBackend::capabilitiesChanged, &backend,
                                       [&capsChanged] { ++capsChanged; });
    r = ask(backend, QStringLiteral("levelcal.set"), 9.5);
    check(r.ok && near(r.map.value(QStringLiteral("fullScaleDbm")).toDouble(), 9.5),
          "levelcal.set applies a typed figure");
    check(near(stored(), 9.5), "and persists it for this radio");
    check(!Hl2LevelCal::loadFullScaleDbm(freshScope), "and for no other radio");
    check(capsChanged > 0, "and republishes the capabilities that carry it");

    r = ask(backend, QStringLiteral("levelcal.reset"));
    QObject::disconnect(caps);
    check(r.ok && near(r.map.value(QStringLiteral("fullScaleDbm")).toDouble(), 3.0)
              && !r.map.value(QStringLiteral("calibrated")).toBool(),
          "levelcal.reset returns to the derived default, uncalibrated");
    check(!Hl2LevelCal::loadFullScaleDbm(measuredScope), "and removes the stored figure");
    check(!panCalibrated(backend), "and the pan is still not declared calibrated");
    backend.disconnectRadio();
}

// ---------------------------------------------------------------------------
// PART C — a second radio on the SAME backend instance. RadioModel reuses the
// backend for a same-family connect, so this is the radio-swap path. A
// disconnect in the same turn supersedes the DSP build (hl2_backend_session_
// scope_test's seam): MetisClient::start() never runs and nothing binds.
// ---------------------------------------------------------------------------
void partC_swapOnOneBackend()
{
    const QString measured = QStringLiteral("AA:BB:CC:DD:78:44");
    const QString fresh = QStringLiteral("AA:BB:CC:DD:78:45");
    check(Hl2LevelCal::saveFullScaleDbm(RadioSettingsScope(QStringLiteral("hl2"), measured), 15.0),
          "radio A has a measured figure");

    hl2::Hl2Backend backend;
    int finished = 0;
    QObject::connect(&backend, &hl2::Hl2Backend::dspSetupFinished, &backend,
                     [&finished] { ++finished; });

    connectTo(backend, measured);
    check(ask(backend, QStringLiteral("levelcal.get")).map.value(QStringLiteral("calibrated")).toBool(),
          "radio A connects calibrated");
    backend.disconnectRadio();
    check(test::awaitDspBuild("hl2_level_cal_test", [&] { return finished >= 1; }),
          "radio A's superseded DSP build finishes");

    connectTo(backend, fresh);
    const Reply r = ask(backend, QStringLiteral("levelcal.get"));
    check(r.ok && near(r.map.value(QStringLiteral("fullScaleDbm")).toDouble(), 3.0)
              && !r.map.value(QStringLiteral("calibrated")).toBool(),
          "radio B on the same backend does not inherit radio A's full scale");
    check(near(backend.displayOffsetDb(), 3.0 - backend.lnaEffectiveDb()),
          "radio B's meter offset is the derived 3 - LNA");
    check(!panCalibrated(backend), "radio B's pan is not declared calibrated");
    backend.disconnectRadio();
    test::awaitDspBuild("hl2_level_cal_test", [&] { return finished >= 2; });
}

// ---------------------------------------------------------------------------
// PART D — the calibrate success path, the only write the GUI makes, through a
// receiver built without a wire and a reading fed through Hl2RxDsp::meterUpdate.
// ---------------------------------------------------------------------------
void partD_calibrateSuccess()
{
    using Access = hl2::Hl2LevelCalTestAccess;
    const QString serial = QStringLiteral("AA:BB:CC:DD:78:46");
    const RadioSettingsScope scope(QStringLiteral("hl2"), serial);
    hl2::Hl2Backend backend;
    const int ui = Access::bringUpOneReceiver(backend, serial);
    check(ui >= 0, "a receiver with a DSP object exists without a wire");
    const QVariantMap ask73{{QStringLiteral("knownDbm"), -73.0}, {QStringLiteral("slice"), ui}};
    check(ask(backend, QStringLiteral("levelcal.calibrate"),
              QVariantMap{{QStringLiteral("knownDbm"), -73.0}, {QStringLiteral("slice"), ui + 7}})
              .error,
          "calibrate names an unknown slice as such");
    // -5 dBm: a level whose result would be in range even against the
    // smoother's unset 0.0, so only the no-reading guard can refuse it.
    check(ask(backend, QStringLiteral("levelcal.calibrate"),
              QVariantMap{{QStringLiteral("knownDbm"), -5.0}, {QStringLiteral("slice"), ui}})
              .error,
          "before the first meter reading, calibrate is refused");
    // #7842: a -73 dBm generator reads 12 dB low.
    const double offset = backend.displayOffsetDb();
    const float dbfs = static_cast<float>(-85.0 - offset);
    for (int i = 0; i < 20; ++i) {
        Access::meter(backend, dbfs);
    }
    check(near(Access::smoothed(backend), -85.0, 1e-3), "the slice reads -85 dBm");
    // State flags only: nothing is keyed and there is no wire.
    const auto refusedAndUnstored = [&] {
        return ask(backend, QStringLiteral("levelcal.calibrate"), ask73).error
               && !Hl2LevelCal::loadFullScaleDbm(scope);
    };
    Access::setKeyed(backend, true);
    check(refusedAndUnstored(), "calibrate is refused while transmitting");
    Access::setKeyed(backend, false);
    Access::setTxTail(backend, true);
    check(refusedAndUnstored(), "and during the transmit tail");
    Access::setTxTail(backend, false);
    for (const FrontEndLevel level :
         {FrontEndLevel::Marginal, FrontEndLevel::Hot, FrontEndLevel::AtFloor}) {
        Access::setOverload(backend, level);
        check(refusedAndUnstored(), "and while the converter is overloaded");
    }
    Access::setOverload(backend, FrontEndLevel::Clean);
    const Reply r = ask(backend, QStringLiteral("levelcal.calibrate"), ask73);
    check(r.ok && near(r.map.value(QStringLiteral("fullScaleDbm")).toDouble(), 15.0, 1e-3)
              && r.map.value(QStringLiteral("calibrated")).toBool(),
          "calibrate raises full scale by the 12 dB shortfall and marks it measured");
    check(near(Hl2LevelCal::loadFullScaleDbm(scope).value_or(0.0), 15.0, 1e-3),
          "and stores it for this radio");
    Access::meter(backend, dbfs);
    check(near(Access::smoothed(backend), -73.0, 1e-3),
          "the next reading of the same signal is -73 dBm, not blended with the old scale");
    check(!panCalibrated(backend), "and the pan is still not declared calibrated");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-hl2-level-cal"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    std::fprintf(stderr, "-- Part A: arithmetic\n");
    partA_arithmetic();
    std::fprintf(stderr, "-- Part B: store, connect and levelcal verbs\n");
    partB_storeAndVerbs();
    std::fprintf(stderr, "-- Part C: a second radio on the same backend\n");
    partC_swapOnOneBackend();
    std::fprintf(stderr, "-- Part D: calibrate through a socket-free receiver\n");
    partD_calibrateSuccess();

    if (g_failures == 0) {
        std::fprintf(stderr, "hl2_level_cal_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
