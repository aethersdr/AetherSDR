// radiocert must not report a reading it never took (#7083, #7084).
//
// Socket-free: the stages run against a RadioModel with a backend installed for
// test and an AudioEngine that is constructed and never started. The backend
// never starts a transport, so every key is refused and nothing can transmit,
// including in the one case that gives the run a TxController.

#include "core/RadioCertification.h"
#include "core/AudioEngine.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/PcmFrame.h"
#include "models/MeterModel.h"
#include "models/RadioModel.h"
#include "models/TxController.h"
#include "TestSettingsProfile.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QTimer>
#include <QVector>

#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>

namespace AetherSDR {

class RadioCertificationTestAccess {
public:
    static QJsonArray stages(const RadioCertification& cert) { return cert.m_stages; }
    static QJsonObject meterSnapshot(const RadioCertification& cert)
    {
        return cert.meterSnapshot();
    }
    static void rxSidebands(RadioCertification& cert, const RadioCertification::Options& o)
    {
        cert.stageRxSidebands(o);
    }
    static void sideband(RadioCertification& cert, const RadioCertification::Options& o)
    {
        cert.stageSideband(o);
    }
    static void lifecycle(RadioCertification& cert, const RadioCertification::Options& o)
    {
        cert.stageLifecycle(o);
    }
    static int keyRefusals(const RadioCertification& cert) { return cert.m_keyRefusals; }
    static void dspLiveness(RadioCertification& cert, const RadioCertification::Options& o)
    {
        cert.stageDspLiveness(o);
    }
    static void meterScale(RadioCertification& cert, const RadioCertification::Options& o)
    {
        cert.stageMeterScale(o);
    }
    static RadioCertification::MeterScaleReading judgeMeterScale(
        bool keyedOk, const QJsonObject& keyed, double tone)
    {
        return RadioCertification::judgeMeterScale(keyedOk, keyed, tone);
    }
};

}  // namespace AetherSDR

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool condition, const char* message)
{
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
    std::fflush(stdout);
    failures += !condition;
}

// The slice fixture installs only while disconnected, so the link is a flag.
class IdleBackend final : public hl2::Hl2Backend {
public:
    bool linked{true};
    std::optional<bool> transmitCapability;

    bool isConnected() const override { return linked; }
    RadioCapabilities capabilities() const override
    {
        RadioCapabilities caps = hl2::Hl2Backend::capabilities();
        caps.canTransmit = transmitCapability.value_or(caps.canTransmit);
        return caps;
    }
};

QJsonObject stageNamed(const RadioCertification& cert, const QString& id)
{
    for (const QJsonValue& v : RadioCertificationTestAccess::stages(cert)) {
        if (v.toObject().value(QStringLiteral("id")).toString() == id)
            return v.toObject();
    }
    return {};
}

class RfPowerProbeBackend final : public hl2::Hl2Backend {
public:
    explicit RfPowerProbeBackend(bool txCapable) : m_txCapable(txCapable) {}
    bool linked{true};
    bool isConnected() const override { return linked; }
    RadioCapabilities capabilities() const override
    {
        RadioCapabilities result = Hl2Backend::capabilities();
        result.canTransmit = m_txCapable;
        return result;
    }

private:
    bool m_txCapable;
};

void testRunRfPowerOwnership()
{
    using Phase = RadioCertification::Phase;
    const auto run = [](Phase phase, bool canTransmit, bool replaceBackend, int operatorPower) {
        QList<int> writes;
        RadioModel radio;
        radio.setBackendForTest(std::make_unique<RfPowerProbeBackend>(canTransmit), QStringLiteral("hl2"));
        auto& tx = radio.transmitModel();
        tx.setRfPower(80);

        QObject::connect(&tx, &TransmitModel::rfPowerCommandIssued, &radio,
                         [&](int power) { writes.append(power); });
        if (replaceBackend || operatorPower >= 0) {
            QTimer::singleShot(0, &radio, [&] {
                if (replaceBackend) {
                    radio.setBackendForTest(std::make_unique<RfPowerProbeBackend>(true), QStringLiteral("hl2"));
                }
                if (operatorPower >= 0) { tx.setRfPower(operatorPower); }
            });
        }
        RadioCertification cert(&radio, nullptr);
        RadioCertification::Options options;
        options.phase = phase;
        options.maxRfPowerPercent = 25;
        cert.run(options);
        return writes;
    };

    check(run(Phase::Tune, true, false, -1).isEmpty(), "tune never writes RF power");
    check(run(Phase::Rx, true, false, -1).isEmpty(), "rx never writes RF power");
    check(run(Phase::Meters, false, false, -1).isEmpty(), "RX-only meters never writes RF power");
    check(run(Phase::Tx, true, false, -1) == QList<int>{25, 80},
          "tx clamps and restores its own RF power");
    check(run(Phase::Tx, true, false, 25) == QList<int>{25, 25},
          "a same-value operator command supersedes the clamp");
    check(run(Phase::Tx, true, false, 55) == QList<int>{25, 55},
          "tx leaves a newer operator RF power intact");
    check(run(Phase::Tx, true, true, -1) == QList<int>{25},
          "tx does not restore old RF power into a replacement backend");
}

void testSidebandRfPowerOwnership()
{
    for (const bool canTransmit : {false, true}) {
        QList<int> writes;
        RadioModel radio;
        radio.setBackendForTest(std::make_unique<RfPowerProbeBackend>(canTransmit), QStringLiteral("hl2"));
        auto& tx = radio.transmitModel();
        tx.setRfPower(80);
        QObject::connect(&tx, &TransmitModel::rfPowerCommandIssued, &radio,
                         [&](int power) { writes.append(power); });
        if (canTransmit) {
            QTimer::singleShot(0, &radio, [&] { tx.setRfPower(55); });
        }
        AudioEngine audio;
        RadioCertification cert(&radio, &audio);
        RadioCertificationTestAccess::sideband(cert, {});
        check(canTransmit ? writes == QList<int>{5, 55} : writes.isEmpty(),
              canTransmit ? "sideband cleanup leaves a newer RF power intact"
                          : "RX-only sideband never writes RF power");
    }
}

void defineMeter(MeterModel& meters, int idx, const char* src, const char* name,
                 const char* unit)
{
    MeterDef d;
    d.index = idx;
    d.source = QString::fromLatin1(src);
    d.name = QString::fromLatin1(name);
    d.unit = QString::fromLatin1(unit);
    d.low = -200.0;
    d.high = 300.0;
    meters.defineMeter(d);
}

void testMeterScaleJudgement()
{
    using Access = RadioCertificationTestAccess;

    // THE REGRESSION: the HL2 runs from #7084, a leftover 255.99 marked stale.
    {
        const QJsonObject keyed{
            {QStringLiteral("micPeakDbfs"), -20.1},
            {QStringLiteral("swr"), 255.9921875},
            {QStringLiteral("swrStale"), true},
        };
        const auto r = Access::judgeMeterScale(true, keyed, -20.0);
        const QString problems = r.problems.join(QStringLiteral("; "));
        check(!problems.contains(QLatin1String("saturated")),
              "meter-scale: a stale SWR does not raise the saturation concern");
        check(r.swr.isNull(), "meter-scale: a stale SWR is published as null, not the leftover");
        check(r.swrNote.contains(QLatin1String("not measurable")),
              "meter-scale: a stale SWR says it was not measurable");
        check(r.problems.isEmpty(), "meter-scale: and a correct mic peak leaves no concern");
    }
    // Positive control: a FRESH 255.99 still reaches the guard.
    {
        const QJsonObject keyed{
            {QStringLiteral("micPeakDbfs"), -20.1},
            {QStringLiteral("swr"), 255.9921875},
        };
        const auto r = Access::judgeMeterScale(true, keyed, -20.0);
        check(r.problems.join(QStringLiteral("; ")).contains(QLatin1String("saturated")),
              "meter-scale: a fresh 255.99 still raises the saturation concern");
        check(r.swr.isDouble() && r.swr.toDouble() > 255.0,
              "meter-scale: and a fresh SWR is published as its value");
    }
    // A meter that never published at all reads the same as a stale one.
    {
        const auto r = Access::judgeMeterScale(
            true, QJsonObject{{QStringLiteral("micPeakDbfs"), -20.0}}, -20.0);
        check(r.swr.isNull() && r.problems.isEmpty(),
              "meter-scale: an absent SWR is null and not a concern");
    }
    // The same freshness rule for the mic peak.
    {
        const QJsonObject keyed{
            {QStringLiteral("micPeakDbfs"), -40.0},
            {QStringLiteral("micPeakDbfsStale"), true},
            {QStringLiteral("swr"), 1.1},
        };
        const auto r = Access::judgeMeterScale(true, keyed, -20.0);
        const QString problems = r.problems.join(QStringLiteral("; "));
        check(!problems.contains(QLatin1String("scale error")),
              "meter-scale: a stale mic peak is not judged as a scale error");
        check(problems.contains(QLatin1String("no fresh mic peak")),
              "meter-scale: a stale mic peak is reported as no fresh reading");
        check(r.micPeakDbfs.isNull(), "meter-scale: and is published as null");
    }
    {
        const QJsonObject keyed{{QStringLiteral("micPeakDbfs"), -40.0}};
        const auto r = Access::judgeMeterScale(true, keyed, -20.0);
        check(r.problems.join(QStringLiteral("; ")).contains(QLatin1String("scale error")),
              "meter-scale: a fresh mic peak 20 dB off is still a scale error");
    }
    // A refused key measured nothing, whatever the snapshot holds.
    {
        const QJsonObject keyed{
            {QStringLiteral("micPeakDbfs"), -40.0},
            {QStringLiteral("swr"), 255.9921875},
        };
        const auto r = Access::judgeMeterScale(false, keyed, -20.0);
        const QString problems = r.problems.join(QStringLiteral("; "));
        check(problems.contains(QLatin1String("INCONCLUSIVE"))
                  && !problems.contains(QLatin1String("saturated"))
                  && !problems.contains(QLatin1String("scale error")),
              "meter-scale: a refused key is INCONCLUSIVE and judges neither meter");
        check(r.swr.isNull() && r.micPeakDbfs.isNull(),
              "meter-scale: and publishes neither value");
        check(r.swrNote.contains(QLatin1String("not measurable"))
                  && r.swrNote.contains(QLatin1String("refused")),
              "meter-scale: a refused key says the SWR was not measurable, as documented");
    }
}

void testMetersWithoutTransmitPermission()
{
    for (bool backendCanTransmit : {false, true}) {
        RadioModel radio;
        auto backend = std::make_unique<IdleBackend>();
        backend->transmitCapability = backendCanTransmit;
        radio.setBackendForTest(std::move(backend), QStringLiteral("hl2"));
        check(radio.isConnected() && radio.backendCanTransmit() == backendCanTransmit,
              "fixture: connected backend has the intended transmit capability");

        // Defined and never fed, so the inventory has to say why it was not exercised.
        defineMeter(radio.meterModel(), 1, "TX", "MICPEAK", "dBFS");

        constexpr int kPower = 37;
        constexpr int kMicGain = 27;
        radio.transmitModel().setRfPower(kPower);
        AudioEngine audio;
        audio.setPcMicGain(kMicGain);
        bool touchedTxSettings = false;
        QTimer monitor;
        QObject::connect(&monitor, &QTimer::timeout, &radio, [&] {
            touchedTxSettings |= audio.pcMicGain() != kMicGain
                || radio.transmitModel().rfPower() != kPower;
        });
        monitor.start(5);
        // The timer only ticks while the run spins; an RF power write is caught
        // where it happens.
        QObject::connect(&radio.transmitModel(), &TransmitModel::rfPowerCommandIssued, &radio,
                         [&](int) { touchedTxSettings = true; });

        RadioCertification cert(&radio, &audio);
        bool keyedByRun = false;
        cert.setKeyObserver([&](bool on, const auto&, bool) { keyedByRun |= on; });
        RadioCertification::Options options;
        options.phase = RadioCertification::Phase::Meters;
        options.settleMs = 30;
        options.maxRfPowerPercent = 20;
        const QJsonObject report = cert.run(options);
        monitor.stop();

        check(report.value(QStringLiteral("keyRefusals")).toInt(-1) == 0 && !keyedByRun,
              "meters without transmit permission makes no key attempt");
        check(!touchedTxSettings && audio.pcMicGain() == kMicGain
              && radio.transmitModel().rfPower() == kPower,
              "receive-only meters leaves PC mic gain and RF power alone throughout");
        check(stageNamed(cert, QStringLiteral("control-plane")).isEmpty()
                  && stageNamed(cert, QStringLiteral("preconditions")).isEmpty(),
              "receive-only meters skips the transmit dial setup and preconditions");
        const QString expectedReason = backendCanTransmit
            ? QStringLiteral("transmit is not authorized for this run")
            : QStringLiteral("the backend is receive-only");
        const QJsonObject meterScale = stageNamed(cert, QStringLiteral("meter-scale"));
        check(meterScale.value(QStringLiteral("status")).toString() == QStringLiteral("skipped")
                  && meterScale.value(QStringLiteral("observation")).toString() == expectedReason
                  && meterScale.value(QStringLiteral("measured")).toObject().isEmpty(),
              "meter-scale reports skipped with its reason and no measurements");
        const QJsonObject controlEffect = stageNamed(cert, QStringLiteral("control-effect"));
        const QJsonObject effect = controlEffect.value(QStringLiteral("measured")).toObject();
        check(!controlEffect.isEmpty() && !controlEffect.contains(QStringLiteral("status"))
                  && !controlEffect.contains(QStringLiteral("concern"))
                  && effect.value(QStringLiteral("micGainExercised")).toBool(true) == false
                  && effect.value(QStringLiteral("micGainNotExercised")).toString() == expectedReason
                  && !effect.contains(QStringLiteral("micGain100Dbfs")),
              "control-effect skips only its keyed mic-gain half, with the reason");
        check(effect.contains(QStringLiteral("rfGainExercised")),
              "control-effect still runs its receive-only RF gain probe");
        check(!stageNamed(cert, QStringLiteral("control-domain")).isEmpty()
              && !stageNamed(cert, QStringLiteral("front-end-interlock")).isEmpty()
              && !stageNamed(cert, QStringLiteral("squelch-scale")).isEmpty()
              && !stageNamed(cert, QStringLiteral("meter-inventory")).isEmpty(),
              "the non-keying meter stages still report results");
        const QString inventoryConcern = stageNamed(cert, QStringLiteral("meter-inventory"))
                                             .value(QStringLiteral("concern")).toString();
        check(inventoryConcern.contains(QStringLiteral("the keyed meter checks were skipped because ")
                                        + expectedReason)
                  && !inventoryConcern.contains(QStringLiteral("Re-run with drive up")),
              "the inventory names the skip instead of advising more drive");
    }
}

void testMetersWithTransmitPermissionKeepsKeyedStages()
{
    // Authorized: the keyed stages and their setup run. The backend never starts
    // a transport, so every key is refused before anything leaves the process.
    RadioModel radio;
    auto backend = std::make_unique<IdleBackend>();
    backend->transmitCapability = true;
    radio.setBackendForTest(std::move(backend), QStringLiteral("hl2"));
    radio.transmitModel().setRfPower(37);
    AudioEngine audio;
    RadioCertification cert(&radio, &audio, std::make_shared<TxController>(&radio));
    RadioCertification::Options options;
    options.phase = RadioCertification::Phase::Meters;
    options.settleMs = 30;
    options.maxRfPowerPercent = 20;
    const QJsonObject report = cert.run(options);

    check(report.value(QStringLiteral("radio")).toObject()
                  .value(QStringLiteral("rfPowerClampedFromPercent")).toInt(-1) == 37
              && radio.transmitModel().rfPower() == 37,
          "authorized meters clamps RF power for the run and restores it");
    check(!stageNamed(cert, QStringLiteral("control-plane")).isEmpty()
              && !stageNamed(cert, QStringLiteral("preconditions")).isEmpty(),
          "authorized meters establishes the transmit dial");
    for (const QString& id : {QStringLiteral("meter-scale"), QStringLiteral("control-effect")}) {
        const QJsonObject stage = stageNamed(cert, id);
        check(!stage.isEmpty() && !stage.contains(QStringLiteral("status")),
              "authorized meters runs the keyed stage");
    }
    const QJsonObject effect = stageNamed(cert, QStringLiteral("control-effect"))
                                   .value(QStringLiteral("measured")).toObject();
    check(effect.contains(QStringLiteral("micGain100Dbfs"))
              && !effect.contains(QStringLiteral("micGainNotExercised")),
          "authorized meters runs the mic-gain half of control-effect");
}

const QString kTxKeyedStages[] = {
    QStringLiteral("dsp-liveness"), QStringLiteral("rf"), QStringLiteral("carrier-suppression"),
    QStringLiteral("sideband"), QStringLiteral("lifecycle"),
};

void testTxWithoutTransmitCapability()
{
    // Capability, not permission: the run holds a valid controller and still
    // attempts no key, because the backend reports it cannot transmit.
    RadioModel radio;
    auto backend = std::make_unique<IdleBackend>();
    backend->transmitCapability = false;
    radio.setBackendForTest(std::move(backend), QStringLiteral("hl2"));
    constexpr int kPower = 37;
    constexpr int kMicGain = 27;
    radio.transmitModel().setRfPower(kPower);
    AudioEngine audio;
    audio.setPcMicGain(kMicGain);
    bool touchedTxSettings = false;
    QTimer monitor;
    QObject::connect(&monitor, &QTimer::timeout, &radio, [&] {
        touchedTxSettings |= audio.pcMicGain() != kMicGain
            || radio.transmitModel().rfPower() != kPower;
    });
    monitor.start(5);
    QObject::connect(&radio.transmitModel(), &TransmitModel::rfPowerCommandIssued, &radio,
                     [&](int) { touchedTxSettings = true; });

    RadioCertification cert(&radio, &audio, std::make_shared<TxController>(&radio));
    bool keyedByRun = false;
    cert.setKeyObserver([&](bool on, const auto&, bool) { keyedByRun |= on; });
    RadioCertification::Options options;
    options.phase = RadioCertification::Phase::Tx;
    options.settleMs = 30;
    options.maxRfPowerPercent = 20;
    const QJsonObject report = cert.run(options);
    monitor.stop();

    check(report.value(QStringLiteral("keyRefusals")).toInt(-1) == 0 && !keyedByRun,
          "tx on a receive-only backend makes no key attempt");
    check(!touchedTxSettings && audio.pcMicGain() == kMicGain
              && radio.transmitModel().rfPower() == kPower
              && report.value(QStringLiteral("radio")).toObject()
                     .value(QStringLiteral("rfPowerClampedFromPercent")).isNull(),
          "tx on a receive-only backend leaves PC mic gain and RF power alone throughout");
    check(stageNamed(cert, QStringLiteral("control-plane")).isEmpty()
              && stageNamed(cert, QStringLiteral("preconditions")).isEmpty(),
          "tx on a receive-only backend skips the transmit dial setup and preconditions");
    for (const QString& id : kTxKeyedStages) {
        const QJsonObject stage = stageNamed(cert, id);
        check(stage.value(QStringLiteral("status")).toString() == QStringLiteral("skipped")
                  && stage.value(QStringLiteral("observation")).toString()
                         == QStringLiteral("the backend is receive-only")
                  && stage.value(QStringLiteral("measured")).toObject().isEmpty(),
              "tx keyed stage reports skipped with its reason and no measurements");
    }
}

void testAllOnReceiveOnlyBackend()
{
    // all on a receive-only backend: tune files control-plane once, and nothing keys.
    RadioModel radio;
    auto backend = std::make_unique<IdleBackend>();
    backend->transmitCapability = false;
    radio.setBackendForTest(std::move(backend), QStringLiteral("hl2"));
    AudioEngine audio;
    RadioCertification cert(&radio, &audio, std::make_shared<TxController>(&radio));
    bool keyedByRun = false;
    cert.setKeyObserver([&](bool on, const auto&, bool) { keyedByRun |= on; });
    RadioCertification::Options options;
    options.phase = RadioCertification::Phase::All;
    options.settleMs = 30;
    const QJsonObject report = cert.run(options);

    int controlPlanes = 0;
    for (const QJsonValue& v : RadioCertificationTestAccess::stages(cert)) {
        controlPlanes += v.toObject().value(QStringLiteral("id")).toString()
                         == QLatin1String("control-plane");
    }
    check(report.value(QStringLiteral("keyRefusals")).toInt(-1) == 0 && !keyedByRun,
          "all on a receive-only backend makes no key attempt");
    check(controlPlanes == 1, "all on a receive-only backend files control-plane once");
    for (const QString& id : kTxKeyedStages) {
        check(stageNamed(cert, id).value(QStringLiteral("status")).toString()
                  == QStringLiteral("skipped"),
              "all on a receive-only backend skips the keyed tx stage");
    }
    check(stageNamed(cert, QStringLiteral("meter-scale")).value(QStringLiteral("status")).toString()
              == QStringLiteral("skipped"),
          "all on a receive-only backend skips meter-scale");
}

void testTxWithTransmitCapabilityKeepsKeyedStages()
{
    // Transmit-capable and authorized: every stage and its setup run as before.
    // The fixture never starts a transport, so the keys are refused and counted.
    RadioModel radio;
    auto backend = std::make_unique<IdleBackend>();
    backend->transmitCapability = true;
    radio.setBackendForTest(std::move(backend), QStringLiteral("hl2"));
    radio.transmitModel().setRfPower(37);
    AudioEngine audio;
    RadioCertification cert(&radio, &audio, std::make_shared<TxController>(&radio));
    RadioCertification::Options options;
    options.phase = RadioCertification::Phase::Tx;
    options.settleMs = 30;
    options.maxRfPowerPercent = 20;
    const QJsonObject report = cert.run(options);

    check(report.value(QStringLiteral("keyRefusals")).toInt(0) > 0,
          "authorized tx attempts its keys");
    check(report.value(QStringLiteral("radio")).toObject()
                  .value(QStringLiteral("rfPowerClampedFromPercent")).toInt(-1) == 37
              && radio.transmitModel().rfPower() == 37,
          "authorized tx clamps RF power for the run and restores it");
    check(!stageNamed(cert, QStringLiteral("control-plane")).isEmpty()
              && !stageNamed(cert, QStringLiteral("preconditions")).isEmpty(),
          "authorized tx establishes the transmit dial");
    for (const QString& id : kTxKeyedStages) {
        const QJsonObject stage = stageNamed(cert, id);
        check(!stage.isEmpty() && !stage.contains(QStringLiteral("status")),
              "authorized tx runs the keyed stage");
    }
}

void testMeterScaleStage()
{
    // The stage end to end: a 255.99 SWR from an earlier key, aged past the
    // snapshot's freshness window, must not appear in the report.
    RadioModel radio;
    std::unique_ptr<IRadioBackend> owned(static_cast<IRadioBackend*>(new IdleBackend()));
    radio.setBackendForTest(std::move(owned), QStringLiteral("hl2"));
    MeterModel& meters = radio.meterModel();
    defineMeter(meters, 1, "TX", "MICPEAK", "dBFS");
    defineMeter(meters, 2, "TX", "SWR", "SWR");
    meters.updateValueByName(QStringLiteral("TX"), QStringLiteral("SWR"), 255.9921875f);
    meters.setLastSwrUpdateMsForTest(QDateTime::currentMSecsSinceEpoch() - 10000);

    AudioEngine audio;   // constructed, never started: no device, no socket
    RadioCertification cert(&radio, &audio);
    const QJsonObject snap = RadioCertificationTestAccess::meterSnapshot(cert);
    check(snap.value(QStringLiteral("swr")).toDouble() > 255.0
              && snap.value(QStringLiteral("swrStale")).toBool(),
          "fixture: the snapshot carries the leftover 255.99 marked stale");

    RadioCertification::Options o;
    o.settleMs = 0;
    RadioCertificationTestAccess::meterScale(cert, o);
    const QJsonObject stage = stageNamed(cert, QStringLiteral("meter-scale"));
    const QJsonObject m = stage.value(QStringLiteral("measured")).toObject();
    check(!stage.isEmpty(), "meter-scale stage was recorded");
    check(m.value(QStringLiteral("swr")).isNull(),
          "meter-scale stage: the leftover SWR is not in the report");
    check(!stage.value(QStringLiteral("concern")).toString().contains(QLatin1String("saturated")),
          "meter-scale stage: no saturation concern from a leftover");
    check(m.value(QStringLiteral("keyConfirmed")).toBool(true) == false,
          "meter-scale stage: the report says the key was not confirmed");
}

void testDspLivenessRefused()
{
    RadioModel radio;
    AudioEngine audio;
    RadioCertification cert(&radio, &audio);
    RadioCertification::Options options;
    options.settleMs = 0;

    MeterModel& meters = radio.meterModel();
    defineMeter(meters, 1, "TX", "MICPEAK", "dBFS");
    meters.updateValueByName(QStringLiteral("TX"), QStringLiteral("MICPEAK"), -20.0f);
    RadioCertificationTestAccess::dspLiveness(cert, options);
    const QJsonObject stage = stageNamed(cert, QStringLiteral("dsp-liveness"));
    const QJsonObject measured = stage.value(QStringLiteral("measured")).toObject();
    check(measured.value(QStringLiteral("keyConfirmed")).toBool(true) == false,
          "DSP liveness reports a refused key");
    check(measured.value(QStringLiteral("micPeakDbfs")).isNull()
              && stage.value(QStringLiteral("concern")).toString().contains(QStringLiteral("INCONCLUSIVE")),
          "an idle mic peak cannot establish audio reached the transmitter");
}

// Runs the three audio stages and returns them by id. The engine is never
// started, so an armed capture still receives no audio.
struct AudioStages {
    QJsonObject rxSidebands;
    QJsonObject sideband;
    QJsonObject lifecycle;
    int keyRefusals = -1;
};

// `feedAudio`: receive audio flows through the device-free Line Out path, so
// a capture fills; only lifecycle is run.
AudioStages runAudioStages(bool feedAudio = false)
{
    RadioModel radio;
    auto owned = std::make_unique<RfPowerProbeBackend>(true);
    RfPowerProbeBackend* backend = owned.get();
    backend->linked = false;
    radio.setBackendForTest(std::move(owned), QStringLiteral("hl2"));
    const bool fixture = radio.automationApplySliceFixture(0, QStringLiteral("A"));
    backend->linked = true;
    if (!fixture || !radio.slice(0)) {
        std::fprintf(stderr, "FATAL: the slice fixture was not installed\n");
        std::exit(2);
    }
    AudioEngine audio;
    PcmProducer producer;
    QTimer feeder;
    if (feedAudio) {
        audio.setLineOutCaptureEnabled(true);
        producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
        QObject::connect(&feeder, &QTimer::timeout, &audio, [&]() {
            const std::optional<PcmFrame> frame =
                producer.produce(QVector<float>(2 * 480, 0.1f));
            if (frame)
                audio.feedPcmFrame(*frame);
        });
        feeder.start(10);
    }
    RadioCertification cert(&radio, &audio);
    RadioCertification::Options o;
    o.settleMs = 0;
    if (!feedAudio) {
        RadioCertificationTestAccess::rxSidebands(cert, o);
        RadioCertificationTestAccess::sideband(cert, o);
    }
    RadioCertificationTestAccess::lifecycle(cert, o);
    feeder.stop();
    AudioStages out;
    out.rxSidebands = stageNamed(cert, QStringLiteral("rx-sidebands"));
    out.sideband = stageNamed(cert, QStringLiteral("sideband"));
    out.lifecycle = stageNamed(cert, QStringLiteral("lifecycle"));
    out.keyRefusals = RadioCertificationTestAccess::keyRefusals(cert);
    return out;
}

QString concernOf(const QJsonObject& stage)
{
    return stage.value(QStringLiteral("concern")).toString();
}

void testCaptureRefused()
{
    // THE REGRESSION: the bridge running without AETHER_AUTOMATION=1.
    qunsetenv("AETHER_AUTOMATION");
    const AudioStages s = runAudioStages();
    const QString unavailable = QStringLiteral("audio capture unavailable");
    const QString engineReason = QStringLiteral("requires AETHER_AUTOMATION=1");

    check(!s.rxSidebands.isEmpty(), "refused: rx-sidebands was recorded");
    check(concernOf(s.rxSidebands).contains(unavailable)
              && concernOf(s.rxSidebands).contains(engineReason),
          "refused: rx-sidebands says the capture was unavailable, and why");
    check(!concernOf(s.rxSidebands).contains(QLatin1String("real carrier present")),
          "refused: rx-sidebands does not blame the antenna or the signal");
    const QJsonObject usb = s.rxSidebands.value(QStringLiteral("measured")).toObject()
                                .value(QStringLiteral("USB")).toObject();
    check(!usb.contains(QStringLiteral("toneAtOffsetDb")),
          "refused: rx-sidebands publishes no tone figure it never measured");

    check(concernOf(s.sideband).contains(unavailable),
          "refused: sideband says the capture was unavailable");
    check(!concernOf(s.sideband).contains(QLatin1String("TX audio monitor")),
          "refused: sideband does not blame the TX audio monitor");

    check(!s.lifecycle.isEmpty(), "refused: lifecycle was recorded");
    check(concernOf(s.lifecycle).contains(unavailable),
          "refused: lifecycle does not pass on a capture that never ran");

    check(s.keyRefusals == 0,
          "refused: no stage tried to key without a capture to measure it");
}

void testCaptureArmedButSilent()
{
    // The capture arms, the engine is not running, so nothing arrives: a
    // missing audio path, which is not the same report as a quiet band.
    qputenv("AETHER_AUTOMATION", "1");
    const AudioStages s = runAudioStages();
    qunsetenv("AETHER_AUTOMATION");

    const QString rx = concernOf(s.rxSidebands);
    check(rx.contains(QLatin1String("returned no audio"))
              && rx.contains(QLatin1String("USB")) && rx.contains(QLatin1String("DIGL")),
          "silent: rx-sidebands names the modes whose capture returned no audio");
    check(!rx.contains(QLatin1String("real carrier present")),
          "silent: rx-sidebands does not blame the antenna or the signal");
    const QJsonObject usb = s.rxSidebands.value(QStringLiteral("measured")).toObject()
                                .value(QStringLiteral("USB")).toObject();
    check(usb.value(QStringLiteral("frames")).toInt(-1) == 0
              && usb.value(QStringLiteral("toneAtOffsetDb")).isNull()
              && usb.value(QStringLiteral("overallRmsDb")).isNull(),
          "silent: an empty capture has frames 0 and no -240 dB levels");

    const QString pattern = s.rxSidebands.value(QStringLiteral("measured")).toObject()
                                .value(QStringLiteral("summary")).toObject()
                                .value(QStringLiteral("pattern")).toString();
    check(pattern == QLatin1String("no-audio"),
          "silent: rx-sidebands summary.pattern says no-audio, matching its concern");

    // No TxController, so the first leg's key is refused: unkeyed receive
    // audio is no sideband comparison, and the second leg is not keyed.
    const QString sb = concernOf(s.sideband);
    check(sb.contains(QLatin1String("INCONCLUSIVE"))
              && sb.contains(QLatin1String("key was refused")),
          "silent: sideband is INCONCLUSIVE when the key was refused");
    check(!sb.contains(QLatin1String("TX audio monitor"))
              && !sb.contains(QLatin1String("DISAGREE")),
          "silent: sideband blames neither the TX monitor nor the TX chain");
    check(s.sideband.value(QStringLiteral("measured")).toObject()
                  .value(QStringLiteral("keyConfirmed")).toBool(true) == false,
          "silent: sideband reports keyConfirmed false");
    check(s.keyRefusals == 1,
          "silent: sideband stops keying after the first refused key");
    const QJsonObject sbMeasured = s.sideband.value(QStringLiteral("measured")).toObject();
    check(!sbMeasured.contains(QStringLiteral("demodMatched"))
              && !sbMeasured.contains(QStringLiteral("demodOpposite"))
              && !sbMeasured.contains(QStringLiteral("matchedMinusOppositeDb")),
          "silent: a refused key publishes no leg levels, so no -240 dB figures");

    const QString life = concernOf(s.lifecycle);
    check(life.contains(QLatin1String("INCONCLUSIVE"))
              && life.contains(QLatin1String("no audio before")),
          "silent: lifecycle is INCONCLUSIVE when no audio flowed before the key");
}

void testLifecycleKeyRefusedWithAudio()
{
    // Audio flows before the key, so the stage reaches the key; with no
    // TxController it is refused, and no window may be reported as "during TX".
    qputenv("AETHER_AUTOMATION", "1");
    const AudioStages s = runAudioStages(true);
    qunsetenv("AETHER_AUTOMATION");

    const QJsonObject m = s.lifecycle.value(QStringLiteral("measured")).toObject();
    check(m.value(QStringLiteral("rxBytesBeforeKey")).toInt() > 0,
          "fixture: receive audio flowed before the key");
    check(s.keyRefusals == 1, "refused key: lifecycle tried to key once and was refused");
    const QString life = concernOf(s.lifecycle);
    check(life.contains(QLatin1String("INCONCLUSIVE"))
              && life.contains(QLatin1String("no window was taken during transmit")),
          "refused key: lifecycle is INCONCLUSIVE and takes no transmit window");
    check(!m.contains(QStringLiteral("rxBytesDuringTx"))
              && !m.contains(QStringLiteral("rxBytesAfterUnkey")),
          "refused key: lifecycle publishes no unkeyed window as during or after transmit");
    check(m.value(QStringLiteral("keyConfirmed")).toBool(true) == false,
          "refused key: lifecycle reports keyConfirmed false");
}

class SliceOwnershipBackend final : public hl2::Hl2Backend {
public:
    bool linked = true;
    bool isConnected() const override { return linked; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
};

void testRunLeavesOperatorRetuneIntact()
{
    RadioModel radio;
    auto owned = std::make_unique<SliceOwnershipBackend>();
    SliceOwnershipBackend* backend = owned.get();
    radio.setBackendForTest(std::move(owned), QStringLiteral("hl2"));
    SliceDelta initial;
    initial.frequency = 7.05;
    initial.mode = QStringLiteral("LSB");
    emit backend->sliceChanged(0, initial);
    SliceModel* slice = radio.slice(0);
    if (!slice) {
        check(false, "retune fixture created slice 0");
        return;
    }

    bool interrupted = false;
    QObject::connect(slice, &SliceModel::frequencyCommandIssued, &radio, [&] {
        if (interrupted) { return; }
        interrupted = true;
        QTimer::singleShot(0, &radio, [&] {
            SliceDelta operatorTune;
            operatorTune.frequency = 14.31;
            emit backend->sliceChanged(0, operatorTune);
            slice->setMode(QStringLiteral("AM"));
        });
    });
    RadioCertification cert(&radio, nullptr);
    RadioCertification::Options options;
    options.phase = RadioCertification::Phase::Tune;
    cert.run(options);
    check(interrupted && std::abs(slice->frequency() - 14.31) < 1e-6,
          "tune leaves an external radio frequency intact");
    check(slice->mode() == QStringLiteral("AM"), "tune leaves a newer operator mode intact");
    const QJsonObject restored = stageNamed(cert, QStringLiteral("restore"));
    check(restored.value(QStringLiteral("concern")).toString().contains(QStringLiteral("operator")),
          "tune reports why cleanup skipped the operator's frequency and mode");
}

void testRunLeavesReplacementSliceIntact()
{
    for (const int replacementKind : {0, 1, 2}) {
        int newSliceWrites = 0;
        RadioModel radio;
        auto owned = std::make_unique<SliceOwnershipBackend>();
        SliceOwnershipBackend* backend = owned.get();
        radio.setBackendForTest(std::move(owned), QStringLiteral("hl2"));
        SliceDelta initial;
        initial.frequency = 7.05;
        initial.mode = QStringLiteral("LSB");
        emit backend->sliceChanged(0, initial);
        SliceModel* slice = radio.slice(0);
        if (!slice) {
            check(false, "replacement fixture created slice 0");
            return;
        }

        bool replaced = false;
        QObject::connect(slice, &SliceModel::modeChangeRequested, &radio, [&](const QString& mode) {
            if (mode != QStringLiteral("USB") || replaced) { return; }
            replaced = true;
            QTimer::singleShot(0, &radio, [&] {
                if (replacementKind == 2) {
                    backend->linked = false;
                    QObject::connect(slice, &SliceModel::frequencyCommandIssued, &radio,
                                     [&] { ++newSliceWrites; });
                    QObject::connect(slice, &SliceModel::modeChangeRequested, &radio,
                                     [&] { ++newSliceWrites; });
                    return;
                }
                if (replacementKind == 1) {
                    auto replacement = std::make_unique<SliceOwnershipBackend>();
                    backend = replacement.get();
                    radio.setBackendForTest(std::move(replacement), QStringLiteral("hl2"));
                } else {
                    emit backend->sliceRemoved(0);
                }
                SliceDelta other;
                other.frequency = 14.19;
                other.mode = QStringLiteral("DIGL");
                emit backend->sliceChanged(0, other);
                if (const SliceModel* newSlice = radio.slice(0)) {
                    QObject::connect(newSlice, &SliceModel::frequencyCommandIssued, &radio,
                                     [&] { ++newSliceWrites; });
                    QObject::connect(newSlice, &SliceModel::modeChangeRequested, &radio,
                                     [&] { ++newSliceWrites; });
                }
            });
        });

        RadioCertification cert(&radio, nullptr);
        RadioCertification::Options options;
        options.phase = RadioCertification::Phase::Rx;
        cert.run(options);
        if (replacementKind == 2) {
            check(replaced && newSliceWrites == 0 && radio.slice(0) == slice,
                  "disconnect leaves a retained slice untouched");
            continue;
        }
        check(replaced && newSliceWrites == 0 && radio.slice(0)
                  && std::abs(radio.slice(0)->frequency() - 14.19) < 1e-6
                  && radio.slice(0)->mode() == QStringLiteral("DIGL"),
              replacementKind == 1 ? "rx leaves slice 0 in the replacement session intact"
                             : "rx leaves the replacement slice intact");
    }
}

void testRunRestoresItsOwnSliceState()
{
    RadioModel radio;
    auto owned = std::make_unique<SliceOwnershipBackend>();
    SliceOwnershipBackend* backend = owned.get();
    radio.setBackendForTest(std::move(owned), QStringLiteral("hl2"));
    SliceDelta initial;
    initial.frequency = 7.05;
    initial.mode = QStringLiteral("LSB");
    emit backend->sliceChanged(0, initial);
    RadioCertification cert(&radio, nullptr);
    RadioCertification::Options options;
    options.phase = RadioCertification::Phase::Tx;
    cert.run(options);
    check(radio.slice(0) && std::abs(radio.slice(0)->frequency() - 7.05) < 1e-6
              && radio.slice(0)->mode() == QStringLiteral("LSB"),
          "cleanup restores diagnostic-owned frequency and mode");
    const QJsonObject report = stageNamed(cert, QStringLiteral("restore"))
        .value(QStringLiteral("measured")).toObject();
    check(report.value(QStringLiteral("frequency")).toString() == QStringLiteral("restore requested")
              && report.value(QStringLiteral("mode")).toString() == QStringLiteral("restore requested"),
          "the report records both restore requests");
}

class RefusingTuneBackend final : public hl2::Hl2Backend {
public:
    bool isConnected() const override { return true; }
    void setSliceFrequency(int, double hz) override
    {
        if (hz < 100.0e6) {
            QTimer::singleShot(0, this, [this] {
                SliceDelta d;
                d.frequency = acceptedHz / 1.0e6;
                emit sliceChanged(0, d);
            });
            return;
        }
        acceptedHz = hz;
    }
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    double acceptedHz = 145.5e6;
};

void testRefusedTuneIsNotAnOperatorRetune()
{
    RadioModel radio;
    auto owned = std::make_unique<RefusingTuneBackend>();
    RefusingTuneBackend* backend = owned.get();
    radio.setBackendForTest(std::move(owned), QStringLiteral("hl2"));
    SliceDelta initial;
    initial.frequency = 145.5;
    initial.mode = QStringLiteral("FM");
    emit backend->sliceChanged(0, initial);
    SliceModel* slice = radio.slice(0);
    if (!slice) { check(false, "refused-tune fixture created slice 0"); return; }
    RadioCertification cert(&radio, nullptr);
    RadioCertification::Options options;
    options.phase = RadioCertification::Phase::Tune;
    options.frequencyMhz = 145.0;
    cert.run(options);
    check(std::abs(slice->frequency() - 145.5) < 1e-6,
          "a refused tuning probe does not strand the dial on a diagnostic frequency");
    check(stageNamed(cert, QStringLiteral("tuning")).value(QStringLiteral("measured")).toObject()
              .contains(QStringLiteral("step3_3.7000MHz")),
          "a refused tuning probe does not end the tuning stage");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("radiocert-unmeasured-test"));
    QCoreApplication app(argc, argv);
    testRefusedTuneIsNotAnOperatorRetune();
    check(profile.isValid(), "settings are isolated");

    testRunLeavesOperatorRetuneIntact();
    testRunLeavesReplacementSliceIntact();
    testRunRestoresItsOwnSliceState();
    testCaptureRefused();
    testRunRfPowerOwnership();
    testSidebandRfPowerOwnership();
    testCaptureArmedButSilent();
    testLifecycleKeyRefusedWithAudio();
    testMeterScaleJudgement();
    testMeterScaleStage();
    testMetersWithoutTransmitPermission();
    testMetersWithTransmitPermissionKeepsKeyedStages();
    testTxWithoutTransmitCapability();
    testTxWithTransmitCapabilityKeepsKeyedStages();
    testAllOnReceiveOnlyBackend();
    testDspLivenessRefused();

    std::printf("\n%d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
