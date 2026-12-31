// Client transverters at the RadioModel seam (#6472).
//
// Socket-free: an injected backend records every intent the model dispatches,
// and radio reports are fed back on the backend's own signals. The backend only
// ever sees the IF; the slice, the pan and the TX-side readers see RF. A client
// transverter is receive-only, so MOX, TUNE and an ATU start are refused with a
// named interlock and nothing reaches the backend's keying verbs.

#include "TestSettingsProfile.h"
#include "core/backends/PanDisplayRequest.h"
#include "models/ClientTransverter.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "core/AppSettings.h"
#include "core/TciProtocol.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QStringList>
#include <QThread>

#include <cmath>
#include <cstdio>
#include <memory>

namespace AetherSDR {
// Reuses an existing friend rather than adding a production test hook.
struct RadioModelWakeTestAccess {
    static void identity(RadioModel& radio, const QString& serial) { radio.m_lastInfo.serial = serial; }
    static void reload(RadioModel& radio) { radio.loadClientTransverters(); }
    static PanadapterModel* pan(RadioModel& radio, const QString& modelPanId)
    {
        return radio.ensureOwnedPanadapter(modelPanId, nullptr);
    }
    static unsigned txActivities(const RadioModel& radio) { return radio.activeTxActivities(); }
    static bool cwxMayStillBePlaying(const RadioModel& radio) { return radio.cwxMayStillBePlaying(); }
    // Stands in for the clock reaching the end of the CWX play bound.
    static void expireCwxPlayWindow(RadioModel& radio) { radio.m_cwxMayPlayUntilMs = 1; }
    static qint64 cwxPlayWindowMs(const RadioModel& radio)
    {
        return radio.m_cwxMayPlayUntilMs - RadioModel::txMonotonicMs();
    }
    // An inconsistent state no production path reaches (teardown and the
    // qualification refresh both clear the list): pins the pan-centre guard.
    static void dropQualificationOnly(RadioModel& radio) { radio.m_clientXvtrsAvailable = false; }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool ok, const char* message)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", message);
    failures += !ok;
}

bool near(double a, double b) { return std::fabs(a - b) < 1.0e-6; }

class RecordingBackend final : public IRadioBackend {
public:
    RadioCapabilities caps;
    bool connected{false};
    int tunes{0};
    double lastTuneHz{0.0};
    int panCenters{0};
    double lastPanCenterHz{0.0};
    int keys{0};
    int unkeys{0};
    int tuneOns{0};
    int tuneOffs{0};
    int atuStarts{0};
    int cwTexts{0};
    int cwAborts{0};
    QString lastCwText;
    RadioCapabilities capabilities() const override { return caps; }
    // A CI-V text keyer: the message is handed over and the write completes at
    // once, so the model's Cwx activity ends while the radio would still play.
    QString sendCwText(const QString& text, const AetherSDR::TxCoordinator::Operation&,
                       const AetherSDR::TxCoordinator::Completion& completion) override
    {
        ++cwTexts;
        lastCwText = text;
        completion.finish();
        return {};
    }
    void abortCwText(const AetherSDR::TxCoordinator::Operation&,
                     const AetherSDR::TxCoordinator::Completion& completion) override
    {
        ++cwAborts;
        completion.finish();
    }
    QVector<int> rfPowers;
    QVector<int> tunePowers;
    QVector<bool> voxRequests;
    int tuneStarts{0};
    int lastTunePower{-1};
    ReceiveDispatch requestTransmitControl(const TransmitControlRequest& request,
                                           TunePowerContext) override
    {
        if (request.field == TransmitControlRequest::Field::VoxEnabled) {
            voxRequests << std::get<VoxSetting>(request.value).enabled;
        } else if (request.field == TransmitControlRequest::Field::RfPower) {
            rfPowers << std::get<int>(request.value);
        } else if (request.field == TransmitControlRequest::Field::TunePower) {
            tunePowers << std::get<int>(request.value);
        }
        return ReceiveDispatch::Dispatched;
    }
    bool isConnected() const override { return connected; }
    void connectRadio(const RadioConnectRequest&) override { connected = true; }
    void disconnectRadio() override { connected = false; }
    void setSliceFrequency(int, double hz) override { ++tunes; lastTuneHz = hz; }
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double hz, PanCenterIntent) override
    {
        ++panCenters;
        lastPanCenterHz = hz;
    }
    void setKeying(bool key, const AetherSDR::TxCoordinator::Operation&,
                   const AetherSDR::TxCoordinator::Completion&) override
    {
        ++keys;
        unkeys += !key;
    }
    void setTune(bool on, int tunePowerPercent, const AetherSDR::TxCoordinator::Operation&,
                 const AetherSDR::TxCoordinator::Completion&) override
    {
        tuneOns += on;
        tuneOffs += !on;
        if (on) {
            ++tuneStarts;
            lastTunePower = tunePowerPercent;
        }
    }
    void setAtu(bool start, const AetherSDR::TxCoordinator::Operation&,
                const AetherSDR::TxCoordinator::Completion&) override { atuStarts += start; }
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
    // The confirmed (wheel-step) tune path, off unless a case turns it on.
    ReceiveControlPolicy policy{ReceiveControlPolicy::Optimistic};
    bool admitReceiveTune{true};
    int receiveTunes{0};
    double lastReceiveTuneHz{0.0};
    ReceiveControlPolicy receiveControlPolicy() const override { return policy; }
    bool requestReceiveTune(int, double hz, ReceiveTuneView) override
    {
        ++receiveTunes;
        lastReceiveTuneHz = hz;
        return admitReceiveTune;
    }

    void reportFrequency(double mhz)
    {
        SliceDelta delta;
        delta.frequency = mhz;
        emit sliceChanged(0, delta);
    }
};

// A QO-100 station: one 28.5-29.0 MHz IF, 10461 MHz down and 2371.5 MHz up.
ClientTransverter qo100()
{
    ClientTransverter t;
    t.name = QStringLiteral("QO-100");
    t.ifLowMhz = 28.5;
    t.ifHighMhz = 29.0;
    t.rxLoMhz = 10461.0;
    t.txLoMhz = 2371.5;
    return t;
}

// A single-LO 2 m transverter on the same 28 MHz IF.
ClientTransverter twoMetres()
{
    ClientTransverter t;
    t.name = QStringLiteral("2m");
    t.ifLowMhz = 28.0;
    t.ifHighMhz = 30.0;
    t.rxLoMhz = 116.0;
    return t;
}

struct Fixture {
    RadioModel radio;
    RecordingBackend* backend{nullptr};
    SliceModel* slice{nullptr};
    QStringList interlocks;
    QStringList interlockTexts;

    explicit Fixture(bool qualified = true, const QString& serial = QStringLiteral("xvtr-a"),
                     int receivers = 1)
    {
        auto owned = std::make_unique<RecordingBackend>();
        backend = owned.get();
        backend->caps.family = QStringLiteral("icom");
        backend->caps.canTransmit = true;
        backend->caps.hasTuner = true;
        backend->caps.hasRadioSideCwKeyer = true;
        if (qualified) {
            backend->caps.clientTransverters = ClientTransverterSupport{};
        } else {
            backend->caps.clientTransverters.reset();
        }
        backend->caps.maxSlices = receivers;
        backend->caps.tuningMinHz = 30.0e3;
        backend->caps.tuningMaxHz = 470.0e6;
        backend->caps.sliceFrequencyControl = {SliceFrequencyControl::Authority::Radio,
                                               30'000, 470'000'000};
        radio.setBackendForTest(std::move(owned), QStringLiteral("icom"));
        RadioModelWakeTestAccess::identity(radio, serial);
        check(radio.automationApplySliceFixture(0, QStringLiteral("A")),
              "socket-free slice fixture installed");
        slice = radio.slice(0);
        // The slice fixture installs only on a disconnected model.
        backend->connected = true;
        SliceDelta delta;
        delta.txSlice = true;
        delta.panId = QStringLiteral("0x40000000");
        delta.mode = QStringLiteral("USB");
        delta.frequency = 14.200;
        slice->applyChanges(delta);
        check(radio.txSlice() == slice, "fixture slice is the TX slice");
        QObject::connect(&radio, &RadioModel::interlockNotificationRequested, &radio,
                         [this](const QString& text, const QString& key, const QString&) {
            interlocks << key;
            interlockTexts << text;
        });
        radio.setClientTransverters({qo100(), twoMetres()});
    }

    // A pan for backend pan "0", with the slice on it: the confirmed tune
    // path and the inbound pan geometry both resolve a PanadapterModel.
    PanadapterModel* addPan()
    {
        const int index = radio.panIndexForBackendIdForTest(QStringLiteral("0"));
        const QString panId = RadioModel::neutralPanIdStringForTest(index);
        PanadapterModel* pan = RadioModelWakeTestAccess::pan(radio, panId);
        SliceDelta delta;
        delta.panId = panId;
        slice->applyChanges(delta);
        return pan;
    }

    // The radio's own RF power report, through the model's transmit touchpoint.
    void reportRfPower(int percent)
    {
        TransmitDelta delta;
        delta.rfPower = percent;
        radio.applyBackendTransmitDeltaForTest(delta);
    }

    // The level an Icom reports while this client's TUNE carrier runs.
    void reportTuneCarrier(int percent)
    {
        TransmitDelta delta;
        delta.tuneCarrierPower = percent;
        radio.applyBackendTransmitDeltaForTest(delta);
    }

    // The radio keyed or unkeyed by itself (its own PTT), as the poll sees it.
    void reportRadioMox(bool on)
    {
        TransmitDelta delta;
        delta.mox = on;
        radio.applyBackendTransmitDeltaForTest(delta);
    }

    // Lets the hold's unkey timer run.
    void settle()
    {
        for (int i = 0; i < 8; ++i) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            QThread::msleep(50);
        }
    }

    bool active(const char* name) const
    {
        const ClientTransverter* t = radio.clientTransverters().active();
        return name ? (t && t->name == QLatin1String(name)) : t == nullptr;
    }
};
} // namespace

static void tuneTranslatesBothWays()
{
    Fixture f;
    check(f.radio.usesClientTransverters(), "a qualified backend uses client transverters");
    f.slice->setFrequency(10489.540);
    check(f.backend->tunes == 1 && near(f.backend->lastTuneHz, 28.540e6),
          "RF 10489.540 reaches the backend as IF 28.540");
    check(f.active("QO-100"), "tuning into the RF window activates the transverter");
    f.backend->reportFrequency(28.600);
    check(near(f.slice->frequency(), 10489.600), "an IF report of 28.600 shows RF 10489.600");

    f.slice->setFrequency(144.300);
    check(near(f.backend->lastTuneHz, 28.300e6) && f.active("2m"),
          "a second window selects its own transverter and LO");
}

static void leavingTheWindowDeactivates()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    f.backend->reportFrequency(28.540);
    f.slice->setFrequency(14.074);
    check(near(f.backend->lastTuneHz, 14.074e6) && f.active("QO-100"),
          "a native tune is sent raw while the radio is still on the IF");
    check(near(f.radio.transmitFrequencyMhz(f.slice), 2400.040),
          "an optimistic native tune does not change the reported transmit RF");
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 0 && !TciProtocol::transmitPermitted(&f.radio, f.slice),
          "MOX and TCI remain inhibited with no exit readback");
    f.backend->reportFrequency(0.0);
    f.backend->reportFrequency(28.540);
    check(f.active("QO-100") && near(f.slice->frequency(), 10489.540)
              && !TciProtocol::transmitPermitted(&f.radio, f.slice),
          "an unknown frequency or a repeat of the old IF cannot confirm exit");

    f.backend->reportFrequency(14.074);
    check(f.active(nullptr) && near(f.slice->frequency(), 14.074)
              && TciProtocol::transmitPermitted(&f.radio, f.slice) && f.backend->keys == 0,
          "confirmed exit restores normal TX permission without replaying blocked MOX");
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1, "a fresh MOX request can key on the confirmed native band");
    f.radio.transmitModel().setMox(false);

    f.slice->setFrequency(10489.540);
    f.backend->reportFrequency(28.540);
    f.backend->reportFrequency(7.100);
    check(f.active(nullptr) && near(f.slice->frequency(), 7.100),
          "the radio's dial leaving the IF window shows the native frequency");
}

static void tunePastTheEdgeIsHeld()
{
    Fixture f;
    f.slice->setFrequency(10489.700);
    f.slice->setFrequency(10489.200);
    check(near(f.backend->lastTuneHz, 28.500e6) && f.active("QO-100"),
          "a tune below the RF window holds the radio at the bottom IF edge");
    f.slice->setFrequency(10490.600);
    check(near(f.backend->lastTuneHz, 29.000e6) && f.active("QO-100"),
          "a tune above the RF window holds the radio at the top IF edge");
    const int tunes = f.backend->tunes;
    f.slice->setFrequency(10495.000);
    check(f.backend->tunes == tunes && f.active("QO-100"),
          "a tune further than the hold reach past the edge is refused, not held");
}

static void transmitFrequencyUsesTheTxLo()
{
    Fixture f;
    check(near(f.radio.transmitFrequencyMhz(f.slice), 14.200),
          "with no transverter the transmit frequency is the slice frequency");
    f.slice->setFrequency(10489.540);
    check(near(f.radio.transmitFrequencyMhz(f.slice), 2400.040),
          "split LO: slice 10489.540 transmits on 2400.040");
    f.slice->setFrequency(144.300);
    check(near(f.radio.transmitFrequencyMhz(f.slice), 144.300),
          "single LO: the transmit frequency equals the slice frequency");
    check(near(f.radio.transmitFrequencyMhz(nullptr), 0.0), "no slice has no transmit frequency");
}

static void capabilitiesAdmitTheRfWindowAndLeaveTheBackendNative()
{
    Fixture f;
    const RadioCapabilities caps = f.radio.backendCapabilities();
    bool declared = false;
    for (const DeclaredBandRange& band : caps.declaredBandRanges) {
        declared = declared || (band.name == QStringLiteral("QO-100")
            && near(band.lowHz / 1.0e6, 10489.5) && near(band.highHz / 1.0e6, 10490.0));
    }
    check(declared, "the RF window is declared as a band above the seam");
    check(caps.tuningMaxHz >= 10490.0e6 && caps.sliceFrequencyControl.maximumHz >= 10'490'000'000LL,
          "the tuning range above the seam reaches the RF window");
    check(near(caps.txPowerMaxWattsAt(2400.040e6), caps.txPowerMaxWattsAt(28.540e6)),
          "the uplink window carries the IF band's own power rating");
    check(near(f.backend->caps.tuningMaxHz, 470.0e6) && f.backend->caps.declaredBandRanges.isEmpty(),
          "the backend's own capabilities stay native");
}

static void moxIsRefusedOnATransverter()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 0, "MOX on a transverter reaches no keying verb");
    check(f.interlocks.contains(QStringLiteral("xvtr-rx-only:QO-100")),
          "the MOX refusal names the transverter");
}

static void tuneIsRefusedOnATransverter()
{
    Fixture f;
    f.slice->setFrequency(144.300);
    f.radio.transmitModel().startTune();
    check(!f.radio.transmitModel().isTuning() && f.backend->keys == 0,
          "TUNE on a transverter does not latch or key");
    check(f.interlocks.contains(QStringLiteral("xvtr-rx-only:2m")),
          "the TUNE refusal names the transverter");
}

// QO-100 with a 5% Max Power, alone in the list.
static QVector<ClientTransverter> cappedList(int percent = 5)
{
    ClientTransverter t = qo100();
    t.maxPowerPercent = percent;
    return {t};
}

static void enteringACappedTransverterLowersTheRadioAndLeavingRestores()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    check(f.backend->rfPowers.isEmpty(), "no power is written off the transverter");
    f.slice->setFrequency(10489.540);
    check(f.backend->rfPowers == QVector<int>{5}, "entering writes the Max Power to the radio");
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 0 && f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")),
          "MOX is refused until the radio confirms the lowered power");
    f.reportRfPower(5);
    f.interlocks.clear();
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1 && f.interlocks.isEmpty(),
          "MOX keys once the radio reports power at the cap");
    f.radio.transmitModel().setMox(false);
    f.slice->setFrequency(14.074);
    // Since #7373 the transverter is left when the radio reports the new dial.
    f.backend->reportFrequency(14.074);
    check(f.backend->rfPowers == (QVector<int>{5, 50}),
          "leaving the transverter writes the earlier power back");
}

static void powerRequestsAreHeldToTheCap()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    check(f.backend->rfPowers.isEmpty(), "a radio already under the cap is not written");
    f.radio.transmitModel().setRfPower(80);
    check(f.backend->rfPowers == QVector<int>{5}, "a request above the cap reaches the radio as the cap");
    f.reportRfPower(5);
    f.radio.transmitModel().setRfPower(3);
    check(f.backend->rfPowers == (QVector<int>{5, 3}), "a request under the cap passes unchanged");
    f.reportRfPower(3);
    f.slice->setFrequency(14.074);
    f.backend->reportFrequency(14.074);
    check(f.active(nullptr), "fixture: the radio's dial report leaves the transverter");
    check(f.backend->rfPowers == (QVector<int>{5, 3}),
          "the operator's own power on the transverter is kept on leaving");
}

static void operatorPowerAfterTheCapWriteCancelsTheRestore()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.reportRfPower(5);
    f.radio.transmitModel().setRfPower(4);
    f.reportRfPower(4);
    f.slice->setFrequency(14.074);
    f.backend->reportFrequency(14.074);
    check(f.active(nullptr), "fixture: the radio's dial report leaves the transverter");
    check(f.backend->rfPowers == (QVector<int>{5, 4}),
          "no earlier power is written back over the operator's choice");
}

static void powerRaisedAtTheRadioRefusesTheKey()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.reportRfPower(40);
    check(f.backend->rfPowers.isEmpty(), "the radio's own power change is not fought");
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 0 && f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")),
          "MOX is refused while the radio reports power above the cap");
}

static void theCapWaitsForTheFirstPowerReport()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.slice->setFrequency(10489.540);
    check(f.backend->rfPowers.isEmpty(), "an unreported power is not compared or written");
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 0 && f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")),
          "MOX is refused before the radio has reported its power");
    f.reportRfPower(60);
    check(f.backend->rfPowers == QVector<int>{5}, "the first report above the cap is lowered");
}

static void tunePowerIsHeldToTheCap()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().setTunePower(30);
    f.radio.transmitModel().startTune();
    check(f.backend->tuneStarts == 1 && f.backend->lastTunePower == 5,
          "TUNE starts at the cap, not at the tune power setting");
    f.radio.transmitModel().stopTune();
}

static void editingTheCapAppliesToTheActiveTransverter()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.setClientTransverters(cappedList(2));
    check(f.backend->rfPowers == QVector<int>{2}, "a lowered Max Power is written at once");
    f.reportRfPower(2);
    f.radio.setClientTransverters({qo100()});
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 0 && f.interlocks.contains(QStringLiteral("xvtr-rx-only:QO-100")),
          "removing the Max Power makes the transverter receive-only again");
}

// #6472 ruling 4: nothing raises power into a keyed radio. The cap stopping
// during an over (a Radio Setup edit) holds the restore until unkey.
static void editingTheCapAwayDuringAnOverWaitsForUnkey()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.reportRfPower(5);
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1, "fixture: MOX keys at the cap");
    f.radio.setClientTransverters({qo100()});
    check(f.backend->rfPowers == QVector<int>{5},
          "clearing Max Power during an over writes no earlier power");
    f.radio.transmitModel().setRfPower(80);
    check(f.backend->rfPowers == (QVector<int>{5, 5}),
          "a request during the over stays held to the old Max Power");
    f.radio.transmitModel().setMox(false);
    QCoreApplication::processEvents();
    check(f.backend->rfPowers == (QVector<int>{5, 5}),
          "the operator's request during the over cancels the restore");
}

static void leavingByTheDialDuringAnOverRestoresOnUnkey()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.reportRfPower(5);
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1, "fixture: MOX keys at the cap");
    f.backend->reportFrequency(14.074);
    check(f.active(nullptr), "fixture: the radio's dial report leaves the transverter");
    check(f.backend->rfPowers == QVector<int>{5},
          "leaving by the dial during an over writes no earlier power");
    f.radio.transmitModel().setMox(false);
    for (int i = 0; i < 20 && f.backend->rfPowers.size() < 2; ++i) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(50);
    }
    check(f.backend->rfPowers == (QVector<int>{5, 50}),
          "the earlier power is written back once the radio unkeys");
}

static void aPowerRaiseDuringAnOverUnkeys()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1 && f.backend->unkeys == 0, "fixture: MOX keys at the cap");
    f.reportRfPower(4);
    check(f.backend->unkeys == 0, "a report at or below the cap leaves the over alone");
    f.reportRfPower(40);
    check(f.backend->unkeys == 1 && f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")),
          "a report above the cap during this client's over unkeys it");
    check(f.backend->rfPowers.isEmpty(), "and the radio's own power is still not rewritten");
}

// Review of #7872, blocker 1: after Max Power is cleared during an over,
// every request stays held to the old Max Power until unkey, not just the
// first, and with no restore value as well.
static void clearingMaxPowerDuringAnOverHoldsEveryRequest()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.reportRfPower(5);
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1, "fixture: MOX keys at the cap");
    f.radio.setClientTransverters({qo100()});
    f.radio.transmitModel().setRfPower(79);
    f.radio.transmitModel().setRfPower(80);
    check(f.backend->rfPowers == (QVector<int>{5, 5, 5}),
          "a second request after the restore is cancelled is still held to 5");
}

static void clearingMaxPowerEnteredAtTheCapHoldsTheRequest()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1, "fixture: MOX keys at the cap");
    f.radio.setClientTransverters({qo100()});
    f.radio.transmitModel().setRfPower(80);
    check(f.backend->rfPowers == QVector<int>{5},
          "with no restore value a request during the over is still held to 5");
    f.reportRfPower(80);
    check(f.backend->unkeys == 1 && f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")),
          "the radio then reporting 80% during the over unkeys it");
}

static void clearingMaxPowerDuringTuneHoldsTheTunePower()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().startTune();
    check(f.backend->tuneStarts == 1, "fixture: TUNE starts at the cap");
    f.radio.setClientTransverters({qo100()});
    f.radio.transmitModel().setTunePower(90);
    check(!f.backend->tunePowers.contains(90) && !f.backend->rfPowers.contains(90),
          "a tune power request of 90 during TUNE does not reach the radio");
    check(f.backend->tunePowers.isEmpty() || f.backend->tunePowers.last() <= 5,
          "any tune power sent is held to 5");
    f.radio.transmitModel().stopTune();
}

// Review of #7872, blocker 2 and the maintainer's restore ruling: a Radio
// Setup edit leaves the radio on the IF, so the earlier power is written back
// only once the radio reports a frequency off it.
static void editingTheActiveRowRestoresOnlyOffTheIf(int edit)
{
    static const char* names[] = {"renaming", "disabling", "removing", "clearing Max Power of"};
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.backend->reportFrequency(28.540);
    f.reportRfPower(5);
    check(f.backend->rfPowers == QVector<int>{5}, "fixture: entry lowers 50 to 5");
    QVector<ClientTransverter> list = cappedList();
    if (edit == 0) {
        list[0].name = QStringLiteral("QO-100 NB");
    } else if (edit == 1) {
        list[0].enabled = false;
    } else if (edit == 2) {
        list.clear();
    } else {
        list[0].maxPowerPercent = 0;
    }
    f.radio.setClientTransverters(list);
    const QString what = QString::fromLatin1(names[edit]);
    check(f.backend->rfPowers == QVector<int>{5},
          qPrintable(what + QStringLiteral(" the row on the IF writes no earlier power")));
    f.radio.transmitModel().setRfPower(50);
    check(!f.backend->rfPowers.contains(50),
          qPrintable(what + QStringLiteral(" the row: a request on the IF is still held to 5")));
    f.radio.transmitModel().setMox(true);
    check(!f.backend->rfPowers.contains(50),
          qPrintable(what + QStringLiteral(" the row: MOX on the IF raises nothing")));
    f.radio.transmitModel().setMox(false);
    f.settle();
    f.backend->reportFrequency(14.074);
    check(!f.backend->rfPowers.contains(50),
          qPrintable(what + QStringLiteral(" the row: the operator's request on the IF "
                                           "cancelled the restore")));
}

// Review of #7872 (29-12), blocker 3: after a Radio Setup edit leaves no
// active transverter, the radio is still on the IF and the key-on gate must
// apply the held Max Power. A raise at the front panel (40% here) would
// otherwise go out into a transverter input set for 5%.
static void anEditOnTheIfStillGatesKeyOnAtTheHeldCap(int edit)
{
    static const char* names[] = {"renaming", "disabling", "removing"};
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.backend->reportFrequency(28.540);
    f.reportRfPower(5);
    f.reportRfPower(40);   // raised at the front panel, still on the IF
    QVector<ClientTransverter> list = cappedList();
    if (edit == 0) {
        list[0].name = QStringLiteral("QO-100 NB");
    } else if (edit == 1) {
        list[0].enabled = false;
    } else {
        list.clear();
    }
    f.radio.setClientTransverters(list);
    f.settle();
    f.interlocks.clear();
    const QString what = QString::fromLatin1(names[edit]);
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 0 && f.interlocks.contains(QStringLiteral("xvtr-power:held")),
          qPrintable(what + QStringLiteral(" the row on the IF: MOX above the held cap is "
                                           "refused with xvtr-power:held")));
    check(!f.radio.transmitModel().isTransmitting(),
          qPrintable(what + QStringLiteral(" the row on the IF: the refused MOX leaves "
                                           "nothing latched")));

    // IC-705 bench test 5 (31-12): VOX is held to the same cap. Before, it
    // was admitted above it and only turned off on the next power report.
    f.interlocks.clear();
    f.radio.transmitModel().setVoxEnable(true);
    bool voxTold = false;
    for (const QString& key : std::as_const(f.interlocks)) {
        voxTold = voxTold || key.endsWith(QStringLiteral("vox-enable"));
    }
    check(!f.radio.transmitModel().voxEnable() && f.backend->voxRequests.isEmpty() && voxTold,
          qPrintable(what + QStringLiteral(" the row on the IF: VOX above the held cap is "
                                           "refused and the operator is told")));

    // Lowered at the radio to the held cap: the key goes out.
    f.reportRfPower(5);
    f.interlocks.clear();
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1 && f.interlocks.isEmpty(),
          qPrintable(what + QStringLiteral(" the row on the IF: MOX at the held cap keys")));
    f.radio.transmitModel().setMox(false);
    f.settle();
    f.radio.transmitModel().setVoxEnable(true);
    check(f.radio.transmitModel().voxEnable() && f.backend->voxRequests == QVector<bool>{true},
          qPrintable(what + QStringLiteral(" the row on the IF: VOX at the held cap turns on")));
    f.radio.transmitModel().setVoxEnable(false);
    f.settle();

    // Off the IF the hold ends, and so does the gate.
    f.backend->reportFrequency(14.074);
    f.reportRfPower(40);
    f.interlocks.clear();
    const int keysBefore = f.backend->keys;
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys > keysBefore && f.interlocks.isEmpty(),
          qPrintable(what + QStringLiteral(" the row, then off the IF: MOX keys at any power")));
}

// Review of #7872 (29-12), nit: a removed receiver's IF report kept the power
// held. With slice 0's on-IF report gone, another receiver off the IF ends the
// hold and the earlier power is written back.
static void aRemovedSliceNoLongerHoldsThePower()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.backend->reportFrequency(28.540);
    f.reportRfPower(5);
    f.radio.setClientTransverters({});
    f.settle();
    SliceDelta offIf;
    offIf.frequency = 14.074;
    emit f.backend->sliceChanged(1, offIf);
    check(f.backend->rfPowers == QVector<int>{5},
          "premise: slice 0's report on the IF keeps the power held");
    emit f.backend->sliceRemoved(0);
    check(f.backend->rfPowers == (QVector<int>{5, 50}),
          "removing slice 0 drops its IF report, and the earlier power is written back");
}

static void editingTheActiveRowThenLeavingTheIfRestores()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.backend->reportFrequency(28.540);
    f.reportRfPower(5);
    f.radio.setClientTransverters({});
    f.settle();
    check(f.backend->rfPowers == QVector<int>{5}, "removing the row while on the IF restores nothing");
    f.backend->reportFrequency(28.600);
    check(f.backend->rfPowers == QVector<int>{5}, "a report still on the IF restores nothing");
    f.backend->reportFrequency(14.074);
    check(f.backend->rfPowers == (QVector<int>{5, 50}),
          "the radio reporting a frequency off the IF writes the earlier power back");
}

// The maintainer's restore ruling: a power change made at the radio while on
// the transverter is the operator's, and the earlier power is not restored.
static void aChangeAtTheRadioCancelsTheRestore()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.reportRfPower(5);
    f.reportRfPower(3);
    f.slice->setFrequency(14.074);
    f.backend->reportFrequency(14.074);
    check(f.active(nullptr), "fixture: the radio's dial report leaves the transverter");
    check(f.backend->rfPowers == QVector<int>{5},
          "a power set at the radio on the transverter is kept on leaving");
}

static void aStaleReportBeforeTheCapIsConfirmedKeepsTheRestore()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    f.reportRfPower(50);   // a poll answered before the cap write
    f.reportRfPower(5);
    f.slice->setFrequency(14.074);
    f.backend->reportFrequency(14.074);
    check(f.backend->rfPowers.contains(50),
          "a stale report before the radio confirms the cap is not taken as the operator's");
}

// Review of #7872, blocker 3: the TUNE carrier.
static void aTuneCarrierAboveTheCapEndsTheTune()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().startTune();
    check(f.backend->tuneStarts == 1, "fixture: TUNE starts at the cap");
    f.reportTuneCarrier(5);
    check(f.backend->tuneOffs == 0, "a carrier at the cap is left alone");
    f.reportTuneCarrier(60);
    check(f.backend->tuneOffs + f.backend->unkeys >= 1
              && f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")),
          "a 60% carrier reported during TUNE ends the TUNE");
}

static void loweringMaxPowerDuringTuneEndsTheTune()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().startTune();
    check(f.backend->tuneStarts == 1, "fixture: TUNE starts at the cap");
    f.radio.setClientTransverters(cappedList(2));
    check(f.backend->tuneOffs + f.backend->unkeys >= 1
              && f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")),
          "lowering Max Power from 5 to 2 during TUNE ends the TUNE");
}

static void aTuneCarrierReportOffATransverterIsIgnored()
{
    Fixture f;
    f.reportRfPower(50);
    f.radio.transmitModel().startTune();
    f.reportTuneCarrier(90);
    check(f.backend->tuneOffs == 0 && f.interlocks.isEmpty(),
          "with no Max Power a TUNE carrier level ends nothing");
    f.radio.transmitModel().stopTune();
}

// Review of #7872, item 7: after this client's over has ended, a key made with
// the radio's own PTT is left alone even when the power rises.
static void aRaiseDuringTheRadiosOwnKeyIsLeftAlone()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().setMox(true);
    f.radio.transmitModel().setMox(false);
    f.settle();
    const int unkeys = f.backend->unkeys;
    f.reportRadioMox(true);
    f.reportRfPower(40);
    check(f.backend->unkeys == unkeys,
          "a raise while the radio keys itself after this client's over sends no unkey");
    f.reportRadioMox(false);
}

static void aRestoreIsNotCarriedToTheNextRadio()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(50);
    f.slice->setFrequency(10489.540);
    // Edited before the radio echoes the cap write: the cap waits for a report.
    f.radio.setClientTransverters(cappedList());
    auto owned = std::make_unique<RecordingBackend>();
    RecordingBackend* flex = owned.get();
    flex->caps.family = QStringLiteral("flex");
    flex->caps.canTransmit = true;
    flex->caps.maxSlices = 8;
    flex->caps.tuningMinHz = 30.0e3;
    flex->caps.tuningMaxHz = 54.0e6;
    f.radio.setBackendForTest(std::move(owned), QStringLiteral("flex"));
    flex->connected = true;
    f.reportRfPower(60);
    check(flex->rfPowers.isEmpty(), "the Icom's earlier power is never written to the next radio");
}

static void nativeBandStillKeys()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    f.slice->setFrequency(14.074);
    f.backend->reportFrequency(14.074);
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1 && f.interlocks.isEmpty(),
          "off the transverter band MOX keys once with no interlock");
    f.radio.transmitModel().setMox(false);
}

// Blocker from the #7373 review: the key-on refusal cannot see a tune made
// after key-on, so the tune itself is refused while the transmitter is up.
static void tuningOntoATransverterWhileKeyedIsRefused()
{
    Fixture f;
    f.backend->reportFrequency(14.200);
    f.radio.transmitModel().setMox(true);
    check(f.radio.transmitModel().isTransmitting() && f.backend->keys == 1,
          "MOX on a native band keys");
    const int tunes = f.backend->tunes;
    f.slice->setFrequency(10489.540);
    check(f.backend->tunes == tunes && f.active(nullptr),
          "a tune onto a transverter band while keyed reaches no backend tune");
    check(f.interlocks.contains(QStringLiteral("xvtr-rx-only:QO-100")),
          "the refusal names the transverter");
    check(near(f.slice->frequency(), 14.200), "the slice goes back to what the radio reported");
    f.radio.requestBackendSliceTune(0, {144.300e6, SliceTuneRequest::PanIntent::PreservePan});
    check(f.backend->tunes == tunes && f.active(nullptr),
          "a headless tune onto a transverter band while keyed is refused too");
    f.slice->setFrequency(14.074);
    check(f.backend->tunes == tunes + 1 && near(f.backend->lastTuneHz, 14.074e6),
          "a native tune while keyed is still sent");
    f.radio.transmitModel().setMox(false);
    check(f.backend->unkeys == 1, "the unkey reaches the backend");
    f.slice->setFrequency(10489.540);
    check(near(f.backend->lastTuneHz, 28.540e6) && f.active("QO-100"),
          "once unkeyed the same tune is translated and activates the transverter");
}

// 11-29 review blocker 1(a): a key the radio reports (its own PTT, footswitch
// or front-panel key) is not this client's MOX, but the radio is keyed.
static void tuningOntoATransverterWhileTheRadioReportsKeyedIsRefused()
{
    Fixture f;
    f.backend->reportFrequency(14.200);
    TransmitDelta keyed;
    keyed.mox = true;
    f.radio.applyBackendTransmitDeltaForTest(keyed);
    check(f.radio.transmitModel().isMox() && !f.radio.transmitModel().isTransmitting()
              && f.backend->keys == 0,
          "the radio's own key is observed, and this client keyed nothing");
    const int tunes = f.backend->tunes;
    f.slice->setFrequency(10489.540);
    check(f.backend->tunes == tunes && f.active(nullptr),
          "a tune onto a transverter band while the radio reports keyed reaches no backend tune");
    check(f.interlocks.contains(QStringLiteral("xvtr-rx-only:QO-100")),
          "the refusal names the transverter");
    check(near(f.slice->frequency(), 14.200), "the slice goes back to what the radio reported");
    f.slice->setFrequency(14.074);
    check(f.backend->tunes == tunes + 1 && near(f.backend->lastTuneHz, 14.074e6),
          "a native tune while the radio is keyed is still sent");
    TransmitDelta released;
    released.mox = false;
    f.radio.applyBackendTransmitDeltaForTest(released);
    f.slice->setFrequency(10489.540);
    check(near(f.backend->lastTuneHz, 28.540e6) && f.active("QO-100"),
          "once the radio reports unkeyed the same tune activates the transverter");
    check(f.backend->keys == 0, "nothing was keyed by the model");
}

// 11-29 review blocker 1(b): a CI-V text keyer message is handed over whole,
// and the model's Cwx activity ends at hand-off while the radio still plays.
static void tuningOntoATransverterWhileACwxMessageMayPlayIsRefused()
{
    Fixture f;
    f.backend->reportFrequency(14.030);
    f.radio.cwxModel().send(QStringLiteral("CQ CQ DE VU2CPL"));
    QCoreApplication::processEvents();
    check(f.backend->cwTexts == 1, "the CWX message reaches the radio's text keyer");
    check(RadioModelWakeTestAccess::txActivities(f.radio) == 0
              && !f.radio.transmitModel().isMox(),
          "after hand-off the model shows no TX activity and no key");
    check(RadioModelWakeTestAccess::cwxMayStillBePlaying(f.radio),
          "but the message may still be playing");
    const int tunes = f.backend->tunes;
    f.slice->setFrequency(10489.540);
    check(f.backend->tunes == tunes && f.active(nullptr),
          "a tune onto a transverter band while the message may play reaches no backend tune");
    check(f.interlocks.contains(QStringLiteral("xvtr-rx-only:QO-100")),
          "the refusal names the transverter");
    RadioModelWakeTestAccess::expireCwxPlayWindow(f.radio);
    check(!RadioModelWakeTestAccess::cwxMayStillBePlaying(f.radio),
          "past the play bound the message is over");
    f.slice->setFrequency(10489.540);
    check(near(f.backend->lastTuneHz, 28.540e6) && f.active("QO-100"),
          "then the same tune activates the transverter");
}

// on8st review of 933b9f230: the radio keys a CI-V message at its own KEY
// SPEED, so a CWX speed above it must not shorten the play bound.
static void theCwxPlayBoundUsesTheSlowerOfCwxAndRadioSpeed()
{
    Fixture f;
    f.backend->reportFrequency(14.030);
    f.radio.transmitModel().setCwSpeed(12);
    f.radio.cwxModel().adoptSpeed(30);
    QCoreApplication::processEvents();
    const QString text = QStringLiteral("CQ CQ DE VU2CPL");
    f.radio.cwxModel().send(text);
    QCoreApplication::processEvents();
    check(f.backend->cwTexts == 1, "the CWX message reaches the radio's text keyer");
    // At 12 WPM: 15 characters x 22 dots x 100 ms + 1 s = 34 s.
    const qint64 atRadioSpeed = qint64(text.size()) * 22 * 1200 / 12 + 1000;
    const qint64 window = RadioModelWakeTestAccess::cwxPlayWindowMs(f.radio);
    std::printf("  play window %lld ms, bound at radio speed %lld ms\n",
                static_cast<long long>(window), static_cast<long long>(atRadioSpeed));
    check(window >= atRadioSpeed - 50,
          "the play bound covers the message at the radio's slower KEY SPEED");
}

static void clearingACwxMessageEndsItsPlayWindow()
{
    Fixture f;
    f.backend->reportFrequency(14.030);
    f.radio.cwxModel().send(QStringLiteral("TEST"));
    QCoreApplication::processEvents();
    check(RadioModelWakeTestAccess::cwxMayStillBePlaying(f.radio), "the message may be playing");
    f.radio.cwxModel().clearBuffer();
    QCoreApplication::processEvents();
    check(f.backend->cwAborts >= 1, "clearing aborts the radio's message");
    check(!RadioModelWakeTestAccess::cwxMayStillBePlaying(f.radio),
          "and ends its play window at once");
    f.slice->setFrequency(10489.540);
    check(near(f.backend->lastTuneHz, 28.540e6) && f.active("QO-100"),
          "so a tune onto the transverter band is admitted");
}

// 11-29 review finding 5: VOX that is already on must not ride into a
// receive-only band, where it would key the radio on audio.
static void tuningOntoATransverterWithVoxOnIsRefused()
{
    Fixture f;
    f.backend->reportFrequency(14.200);
    f.radio.transmitModel().setVoxEnable(true);
    check(f.radio.transmitModel().voxEnable(), "VOX turns on on a native band");
    const int tunes = f.backend->tunes;
    f.slice->setFrequency(10489.540);
    check(f.backend->tunes == tunes && f.active(nullptr),
          "a tune onto a transverter band with VOX on reaches no backend tune");
    check(f.interlocks.contains(QStringLiteral("xvtr-rx-only:QO-100")),
          "the refusal names the transverter");
    check(f.radio.transmitModel().voxEnable(), "VOX is left as the operator set it");
    f.radio.transmitModel().setVoxEnable(false);
    f.slice->setFrequency(10489.540);
    check(near(f.backend->lastTuneHz, 28.540e6) && f.active("QO-100"),
          "with VOX off the same tune activates the transverter");
}

// A capped transverter can transmit, so its keyed-tune and VOX-on refusals
// name the Max Power and VOX, not "receive-only".
static void aCappedTransverterIsNotCalledReceiveOnly()
{
    {
        Fixture f;
        f.radio.setClientTransverters(cappedList());
        f.backend->reportFrequency(14.200);
        f.radio.transmitModel().setMox(true);
        f.slice->setFrequency(10489.540);
        check(f.active(nullptr) && f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")),
              "keyed, a tune onto a capped transverter is refused under xvtr-power");
        check(!f.interlockTexts.isEmpty() && f.interlockTexts.last().contains(QStringLiteral("Max Power"))
                  && !f.interlockTexts.last().contains(QStringLiteral("receive-only")),
              "the keyed-tune refusal names the Max Power, not receive-only");
        f.radio.transmitModel().setMox(false);
    }
    {
        Fixture f;
        f.radio.setClientTransverters(cappedList());
        f.backend->reportFrequency(14.200);
        f.reportRfPower(50);
        f.radio.transmitModel().setVoxEnable(true);
        f.slice->setFrequency(10489.540);
        check(f.active(nullptr) && f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")),
              "with VOX on above the cap, a tune onto a capped transverter is refused under xvtr-power");
        check(!f.interlockTexts.isEmpty() && f.interlockTexts.last().contains(QStringLiteral("Max Power"))
                  && !f.interlockTexts.last().contains(QStringLiteral("receive-only")),
              "the VOX refusal names the Max Power, not receive-only");
    }
}

// 11-29 review blocker 3: the radio reports its transmit frequency on the IF,
// and the TX-side readers must see it through the TX LO.
static void aReportedTransmitFrequencyIsTranslatedThroughTheTxLo()
{
    Fixture f;
    TransmitDelta native;
    native.transmitFreq = 14.200;
    f.radio.applyBackendTransmitDeltaForTest(native);
    check(near(f.radio.transmitModel().transmitFreq(), 14.200),
          "on a native band the reported transmit frequency is kept");
    f.slice->setFrequency(10489.540);
    check(f.active("QO-100"), "QO-100 is active");
    TransmitDelta onIf;
    onIf.transmitFreq = 28.540;
    f.radio.applyBackendTransmitDeltaForTest(onIf);
    check(near(f.radio.transmitModel().transmitFreq(), 2400.040),
          "on the transverter the IF transmit frequency is shown through the TX LO");
}

// 11-29 review finding 4: the pan-centre shift follows qualification, not
// only the list.
static void thePanCentreShiftFollowsQualification()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    f.radio.requestBackendPanCenter(QStringLiteral("0"), 10489.750e6,
                                    IRadioBackend::PanCenterIntent::Range);
    check(near(f.backend->lastPanCenterHz, 28.750e6), "a qualified pan centre goes to the IF");
    RadioModelWakeTestAccess::dropQualificationOnly(f.radio);
    f.radio.requestBackendPanCenter(QStringLiteral("0"), 14.100e6,
                                    IRadioBackend::PanCenterIntent::Range);
    check(near(f.backend->lastPanCenterHz, 14.100e6),
          "without qualification the centre is sent raw, even with a list left over");
}

static void tuningOntoATransverterDuringTuneIsRefused()
{
    Fixture f;
    f.backend->reportFrequency(14.200);
    f.radio.transmitModel().startTune();
    check(f.radio.transmitModel().isTuning() && f.backend->tuneOns == 1,
          "TUNE on a native band starts the carrier");
    const int tunes = f.backend->tunes;
    f.slice->setFrequency(10489.540);
    check(f.backend->tunes == tunes && f.active(nullptr),
          "a tune onto a transverter band during TUNE reaches no backend tune");
    check(f.interlocks.contains(QStringLiteral("xvtr-rx-only:QO-100")),
          "the refusal names the transverter");
    f.radio.transmitModel().stopTune();
    check(!f.radio.transmitModel().isTuning() && f.backend->tuneOffs == 1,
          "the tune stop reaches the backend");
    f.slice->setFrequency(10489.540);
    check(near(f.backend->lastTuneHz, 28.540e6) && f.active("QO-100"),
          "once the carrier is off the same tune activates the transverter");
}

// Blocker from the #7373 review: qualification belongs to the backend. The
// next backend in the same process must inherit none of it.
static void theNextBackendInheritsNothing()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    check(f.radio.usesClientTransverters() && f.active("QO-100"), "the Icom session is on QO-100");

    auto owned = std::make_unique<RecordingBackend>();
    RecordingBackend* flex = owned.get();
    flex->caps.family = QStringLiteral("flex");
    flex->caps.canTransmit = true;
    flex->caps.maxSlices = 8;
    flex->caps.tuningMinHz = 30.0e3;
    flex->caps.tuningMaxHz = 54.0e6;
    f.radio.setBackendForTest(std::move(owned), QStringLiteral("flex"));
    flex->connected = true;
    check(!f.radio.usesClientTransverters() && f.active(nullptr)
              && f.radio.clientTransverters().transverters().isEmpty(),
          "a backend that replaces it holds no client transverters");
    const RadioCapabilities caps = f.radio.backendCapabilities();
    check(near(caps.tuningMaxHz, 54.0e6) && caps.declaredBandRanges.isEmpty(),
          "its capabilities carry none of the Icom's bands or tuning range");
    f.radio.requestBackendSliceTune(0, {28.700e6, SliceTuneRequest::PanIntent::PreservePan});
    check(flex->tunes == 1 && near(flex->lastTuneHz, 28.700e6), "its tunes are sent raw");
    f.radio.requestBackendPanCenter(QStringLiteral("0"), 28.750e6,
                                    IRadioBackend::PanCenterIntent::Range);
    check(near(flex->lastPanCenterHz, 28.750e6), "its pan centres are sent raw");
    check(!f.radio.setClientTransverters({qo100()})
              && f.radio.clientTransverters().transverters().isEmpty(),
          "and it accepts no list");
}

// An Icom reports one receiver until it has identified itself, so the list is
// loaded for a model that turns out to have two.
static void qualificationFollowsTheIdentifiedModel()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    f.backend->reportFrequency(28.540);
    check(near(f.slice->frequency(), 10489.540), "before identification the slice shows RF");
    f.backend->caps.maxSlices = 2;
    emit f.backend->capabilitiesChanged();
    check(!f.radio.usesClientTransverters() && f.active(nullptr)
              && f.radio.clientTransverters().transverters().isEmpty(),
          "identifying as a two-receiver model withdraws client transverters");
    check(near(f.slice->frequency(), 28.540), "the slice shows the IF the radio is on");
    check(near(f.radio.backendCapabilities().tuningMaxHz, 470.0e6),
          "the capabilities above the seam are native again");
    f.slice->setFrequency(28.600);
    check(near(f.backend->lastTuneHz, 28.600e6), "tunes are sent raw");
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1, "and nothing refuses MOX in a transverter's name");
    f.radio.transmitModel().setMox(false);
    check(!f.radio.setClientTransverters({qo100()}),
          "Apply reports that the list was not stored");

    f.backend->caps.maxSlices = 1;
    emit f.backend->capabilitiesChanged();
    check(f.radio.usesClientTransverters()
              && f.radio.clientTransverters().transverters().size() == 2,
          "a backend that qualifies again gets this radio's stored list back");
}

// Review finding 4: Add, Remove, Add in the dialog used to produce two rows
// with one name, and the first namesake took the active transverter's place.
static void aNamesakeDoesNotTakeOverTheActiveTransverter()
{
    Fixture f;
    ClientTransverter namesake = twoMetres();
    namesake.name = QStringLiteral("QO-100");
    f.radio.setClientTransverters({qo100(), namesake});
    f.slice->setFrequency(144.300);
    f.backend->reportFrequency(28.300);
    check(f.radio.clientTransverters().activeIndex() == 1, "the second namesake is active");
    f.radio.setClientTransverters({qo100(), namesake});
    check(f.radio.clientTransverters().activeIndex() == 1 && near(f.slice->frequency(), 144.300),
          "re-applying the same list keeps the same row active and the slice on RF");
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 0, "and the receive-only refusal still holds");
}

// Review finding 5: a wheel step the backend refuses must not leave a
// transverter active that the radio never reached.
static void aRefusedConfirmedTuneActivatesNothing()
{
    Fixture f;
    check(f.addPan() != nullptr, "the fixture has a pan");
    f.backend->policy = ReceiveControlPolicy::Confirmed;
    f.backend->admitReceiveTune = false;
    const bool sent = f.radio.requestConfirmedReceiveTune(
        0, 10489.540, IRadioBackend::ReceiveTuneView::Preserve);
    check(f.backend->receiveTunes == 1 && near(f.backend->lastReceiveTuneHz, 28.540e6),
          "the confirmed tune reaches the backend as the IF");
    check(!sent && f.active(nullptr), "a tune the backend refuses leaves no transverter active");
    check(f.radio.settingsScope().feature(QStringLiteral("ClientTransverters"))
              .value(QStringLiteral("active")).toInt(-1) == -1,
          "and none is stored as active");

    f.backend->admitReceiveTune = true;
    check(f.radio.requestConfirmedReceiveTune(0, 10489.540,
                                              IRadioBackend::ReceiveTuneView::Preserve)
              && f.active("QO-100"),
          "an admitted one activates it");
    const int before = f.backend->receiveTunes;
    check(!f.radio.requestConfirmedReceiveTune(0, 1296.200,
                                               IRadioBackend::ReceiveTuneView::Preserve)
              && f.backend->receiveTunes == before && f.active("QO-100"),
          "a request nothing reaches is refused before the backend and changes nothing");
    const auto preserve = IRadioBackend::ReceiveTuneView::Preserve;
    f.backend->reportFrequency(28.540);
    f.backend->admitReceiveTune = false;
    check(!f.radio.requestConfirmedReceiveTune(0, 14.074, preserve) && f.active("QO-100"),
          "a rejected confirmed exit keeps the transverter active");
    f.backend->admitReceiveTune = true;
    check(f.radio.requestConfirmedReceiveTune(0, 14.074, preserve) && f.active("QO-100"),
          "admitting a confirmed exit still waits for the radio");
    f.backend->reportFrequency(14.074);
    check(f.active(nullptr), "an out-of-window report confirms the exit");
}

// Review finding 6: turning VOX on is a client command.
static void voxCannotBeTurnedOnOnATransverter()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().setVoxEnable(true);
    check(!f.radio.transmitModel().voxEnable(), "VOX is not turned on on a transverter band");
    bool told = false;
    for (const QString& key : std::as_const(f.interlocks)) {
        told = told || key.endsWith(QStringLiteral("vox-enable"));
    }
    check(told, "the operator is told why");
    f.slice->setFrequency(14.074);
    f.backend->reportFrequency(14.074);
    f.radio.transmitModel().setVoxEnable(true);
    check(f.radio.transmitModel().voxEnable(), "off the transverter band VOX turns on");
}

// #7872 maintainer ruling 3: VOX is allowed on a capped transverter, admitted
// as MOX is (power reported at or below the Max Power) and held to the cap
// during the over.
static void voxIsAdmittedUnderTheCapAndKeys()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    check(f.active("QO-100"), "fixture: on the capped transverter");
    f.interlocks.clear();
    f.radio.transmitModel().setVoxEnable(true);
    check(f.radio.transmitModel().voxEnable() && f.backend->voxRequests == QVector<bool>{true},
          "VOX turns on with the radio's power at the Max Power");
    f.reportRadioMox(true);
    f.reportRfPower(4);
    check(f.radio.transmitModel().voxEnable() && f.backend->unkeys == 0 && f.interlocks.isEmpty(),
          "a VOX over at or under the cap is left alone");
    f.reportRadioMox(false);
}

static void voxIsRefusedAboveTheCapOrBeforeAReport()
{
    {
        Fixture f;
        f.radio.setClientTransverters(cappedList());
        f.slice->setFrequency(10489.540);
        f.radio.transmitModel().setVoxEnable(true);
        check(!f.radio.transmitModel().voxEnable() && f.backend->voxRequests.isEmpty(),
              "VOX is refused before the radio reports its RF power");
    }
    {
        Fixture f;
        f.radio.setClientTransverters(cappedList());
        f.reportRfPower(50);
        f.slice->setFrequency(10489.540);
        f.radio.transmitModel().setVoxEnable(true);
        check(!f.radio.transmitModel().voxEnable() && f.backend->voxRequests.isEmpty(),
              "VOX is refused while the reported power is above the Max Power");
        bool told = false;
        for (const QString& key : std::as_const(f.interlocks)) {
            told = told || key.endsWith(QStringLiteral("vox-enable"));
        }
        check(told && f.interlockTexts.last().contains(QStringLiteral("Max Power")),
              "the refusal names the Max Power");
        f.reportRfPower(5);
        f.radio.transmitModel().setVoxEnable(true);
        check(f.radio.transmitModel().voxEnable(), "VOX turns on once the radio reports 5%");
    }
}

static void tuningOntoACappedTransverterWithVoxOnUnderTheCapIsAdmitted()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.backend->reportFrequency(14.200);
    f.reportRfPower(5);
    f.radio.transmitModel().setVoxEnable(true);
    f.slice->setFrequency(10489.540);
    check(f.active("QO-100") && f.radio.transmitModel().voxEnable(),
          "with VOX on and power already at the cap, the tune onto the transverter is admitted");
}

static void aVoxOverEndsWhenPowerRisesAboveTheCap()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().setVoxEnable(true);
    f.reportRadioMox(true);
    const int unkeys = f.backend->unkeys;
    f.reportRfPower(40);
    check(!f.radio.transmitModel().voxEnable()
              && f.backend->voxRequests == (QVector<bool>{true, false}),
          "a report above the cap during a VOX over turns VOX off");
    check(f.backend->unkeys == unkeys + 1, "and unkeys the radio");
    check(f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")), "and says why");
    check(f.backend->rfPowers.isEmpty(), "the radio's own power is not rewritten");
    f.reportRadioMox(false);
}

static void aRaiseWithVoxOnButUnkeyedTurnsVoxOff()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().setVoxEnable(true);
    const int keys = f.backend->keys;
    f.reportRfPower(40);
    check(!f.radio.transmitModel().voxEnable() && f.backend->keys == keys,
          "a raise at the radio with VOX on turns VOX off before it can key, and sends no key");
    check(f.interlocks.contains(QStringLiteral("xvtr-power:QO-100")), "the operator is told");
}

static void aStaleReportAfterLoweringMaxPowerLeavesVoxOn()
{
    Fixture f;
    f.radio.setClientTransverters(cappedList());
    f.reportRfPower(5);
    f.slice->setFrequency(10489.540);
    f.radio.transmitModel().setVoxEnable(true);
    f.radio.setClientTransverters(cappedList(3));
    check(f.backend->rfPowers == QVector<int>{3}, "fixture: a lower Max Power is written");
    f.reportRfPower(5);
    check(f.radio.transmitModel().voxEnable(),
          "unkeyed, a report before the radio confirms the lower write leaves VOX on");
    f.reportRfPower(3);
    f.reportRfPower(40);
    check(!f.radio.transmitModel().voxEnable(), "after the confirmation a raise turns VOX off");
}

// The bench log: while a Max Power is in force, the radio's keying and power
// reports are logged once per change, and a VOX refusal is logged.
static QStringList g_capLog;
static QtMessageHandler g_previousHandler = nullptr;
static void captureCapLog(QtMsgType type, const QMessageLogContext& context, const QString& msg)
{
    if (msg.contains(QStringLiteral("transverter Max Power"))) {
        g_capLog << msg;
    }
    if (g_previousHandler) {
        g_previousHandler(type, context, msg);
    }
}

static int capLogCount(const QString& text)
{
    int n = 0;
    for (const QString& line : std::as_const(g_capLog)) {
        n += line.contains(text) ? 1 : 0;
    }
    return n;
}

static void theRadiosReportsAreLoggedOnChangeUnderACap()
{
    g_capLog.clear();
    g_previousHandler = qInstallMessageHandler(captureCapLog);
    {
        Fixture f;
        f.radio.setClientTransverters(cappedList());
        f.reportRfPower(30);
        check(capLogCount(QStringLiteral("radio reports")) == 0,
              "off the transverter no report is logged");
        f.reportRfPower(5);
        f.slice->setFrequency(10489.540);
        f.reportRfPower(5);
        f.reportRfPower(5);
        check(capLogCount(QStringLiteral("radio reports RF power 5, unkeyed (cap 5, VOX off)")) == 1,
              "on the transverter an RF power report is logged once, not on every poll");
        f.reportRadioMox(true);
        f.reportRadioMox(true);
        check(capLogCount(QStringLiteral("radio reports keyed (cap 5")) == 1,
              "a key edge is logged once");
        f.reportRfPower(4);
        check(capLogCount(QStringLiteral("radio reports RF power 4, keyed")) == 1,
              "a power change while keyed is logged as keyed");
        f.reportRadioMox(false);
        check(capLogCount(QStringLiteral("radio reports unkeyed (cap 5")) == 1,
              "the unkey edge is logged");
        f.reportTuneCarrier(6);
        check(capLogCount(QStringLiteral("radio reports TUNE carrier 6")) == 1,
              "a TUNE carrier report is logged");
    }
    {
        Fixture f;
        f.radio.setClientTransverters(cappedList());
        f.reportRfPower(50);
        f.slice->setFrequency(10489.540);
        f.radio.transmitModel().setVoxEnable(true);
        check(capLogCount(QStringLiteral("VOX refused on QO-100 - VOX not turned on")) == 1,
              "a VOX refusal on the transverter is logged with its reason");
    }
    qInstallMessageHandler(g_previousHandler);
    g_previousHandler = nullptr;
}

// Review finding 8: 0/0 is "not known yet", not a centre to shift.
static void anUnknownPanCentreIsNotShifted()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    PanadapterModel* pan = f.addPan();
    check(pan != nullptr, "the fixture has a pan");
    if (!pan) {
        return;
    }
    emit f.backend->panCenterBandwidthChanged(QStringLiteral("0"), 28.750, 0.2);
    check(near(pan->centerMhz(), 10489.750), "a known centre is shifted to RF");
    emit f.backend->panCenterBandwidthChanged(QStringLiteral("0"), 0.0, 0.0);
    check(!near(pan->centerMhz(), 10461.0),
          "an unknown centre is not turned into the LO frequency");
}

// Review finding 9: the radio's own range is cached, and follows the backend.
static void theNativeRangeFollowsTheBackend()
{
    Fixture f;
    f.backend->reportFrequency(14.200);
    const int tunes = f.backend->tunes;
    f.slice->setFrequency(1296.200);
    check(f.backend->tunes == tunes, "1296.200 is outside a 470 MHz radio and is not sent");
    f.backend->caps.tuningMaxHz = 1300.0e6;
    emit f.backend->capabilitiesChanged();
    f.slice->setFrequency(1296.200);
    check(f.backend->tunes == tunes + 1 && near(f.backend->lastTuneHz, 1296.200e6),
          "once the backend reports a wider range the same tune is sent raw");
}

// Maintainer ruling on #7373: TCI tx_enable is false while a transverter is
// active. TciServer re-broadcasts tx_enable on capabilitiesChanged, which
// every activation and deactivation publishes.
static void tciTxEnableFollowsTheActiveTransverter()
{
    Fixture f;
    int published = 0;
    QObject::connect(&f.radio, &RadioModel::capabilitiesChanged, &f.radio,
                     [&published](bool, const RadioCapabilities&) { ++published; });
    f.backend->reportFrequency(14.074);
    check(f.radio.isConnected() && TciProtocol::transmitPermitted(&f.radio, f.slice),
          "on a native band TCI tx_enable is true");
    f.slice->setFrequency(10489.540);
    check(!TciProtocol::transmitPermitted(&f.radio, f.slice),
          "on a transverter band TCI tx_enable is false");
    check(published >= 1, "activation republishes capabilities, so tx_enable is re-broadcast");
    const int before = published;
    f.backend->reportFrequency(7.100);
    check(TciProtocol::transmitPermitted(&f.radio, f.slice) && published > before,
          "the radio's dial leaving the IF makes it true again and re-broadcasts it");
    // Local Max Power cap: a transverter with a Max Power may transmit, so
    // tx_enable stays true on it; the power check is made at key time.
    f.radio.setClientTransverters(cappedList());
    f.slice->setFrequency(10489.540);
    check(f.active("QO-100") && TciProtocol::transmitPermitted(&f.radio, f.slice),
          "on a transverter with a Max Power TCI tx_enable is true");
}

// jensenpat's review of #7373, item 2: a client that honours vfo_limits must
// be able to reach a configured RF window; every other setup keeps the fixed
// values it has always been sent.
static void tciVfoLimitsReachTheRfWindowOnlyWithClientTransverters()
{
    const QString initDefault = QStringLiteral("vfo_limits:1000,75000000;");
    const QString queryDefault = QStringLiteral("vfo_limits:30000,54000000;");
    check(TciProtocol::vfoLimits(nullptr, TciProtocol::kInitVfoMinHz, TciProtocol::kInitVfoMaxHz)
              == initDefault,
          "with no model the init burst limits are the fixed default");
    {
        Fixture f(/*qualified=*/false);
        check(TciProtocol::vfoLimits(&f.radio, TciProtocol::kInitVfoMinHz,
                                     TciProtocol::kInitVfoMaxHz) == initDefault
                  && TciProtocol::vfoLimits(&f.radio, 30'000, 54'000'000) == queryDefault,
              "a backend without client transverters keeps both fixed strings");
    }
    Fixture f;
    // QO-100's window tops out at 10461 + 29.0 = 10490 MHz; 2m's at 146 MHz.
    check(TciProtocol::vfoLimits(&f.radio, TciProtocol::kInitVfoMinHz, TciProtocol::kInitVfoMaxHz)
              == QStringLiteral("vfo_limits:1000,10490000000;"),
          "configured transverters raise the init upper limit to the top RF window");
    check(TciProtocol::vfoLimits(&f.radio, 30'000, 54'000'000)
              == QStringLiteral("vfo_limits:30000,10490000000;"),
          "and the query answer the same way, keeping its own lower limit");
    check(TciProtocol::vfoLimits(&f.radio, TciProtocol::kInitVfoMinHz, TciProtocol::kInitVfoMaxHz)
              == TciProtocol::vfoLimits(&f.radio, TciProtocol::kInitVfoMinHz,
                                        TciProtocol::kInitVfoMaxHz),
          "the limits do not depend on which transverter is active");
    ClientTransverter incomplete = qo100();
    incomplete.rxLoMhz = 0.0;
    f.radio.setClientTransverters({twoMetres(), incomplete});
    check(TciProtocol::vfoLimits(&f.radio, TciProtocol::kInitVfoMinHz, TciProtocol::kInitVfoMaxHz)
              == QStringLiteral("vfo_limits:1000,146000000;"),
          "an unusable row is ignored; the 2m window still raises the limit to 146 MHz");
    ClientTransverter lowIf = twoMetres();
    lowIf.name = QStringLiteral("6m");
    lowIf.rxLoMhz = 22.0;   // RF 50-52 MHz, inside the default range
    f.radio.setClientTransverters({lowIf});
    check(TciProtocol::vfoLimits(&f.radio, TciProtocol::kInitVfoMinHz, TciProtocol::kInitVfoMaxHz)
              == initDefault,
          "a window below the default upper limit leaves the default");
    f.radio.setClientTransverters({});
    check(TciProtocol::vfoLimits(&f.radio, TciProtocol::kInitVfoMinHz, TciProtocol::kInitVfoMaxHz)
              == initDefault,
          "an empty list gives the default back");
}

static void internalTunerIsLockedOut()
{
    Fixture f;
    check(f.radio.transmitModel().atuAvailable(), "the internal ATU is available natively");
    f.slice->setFrequency(10489.540);
    check(!f.radio.transmitModel().atuAvailable(), "an active transverter withdraws the internal ATU");
    f.radio.transmitModel().atuStart();
    check(f.backend->atuStarts == 0, "no ATU start reaches the backend on a transverter");
    f.slice->setFrequency(14.074);
    check(!f.radio.transmitModel().atuAvailable(), "ATU stays unavailable without a native readback");
    f.backend->reportFrequency(14.074);
    check(f.radio.transmitModel().atuAvailable(), "leaving the transverter restores the internal ATU");
}

static void headlessTargetsUseTheSameSeam()
{
    Fixture f;
    f.radio.requestBackendSliceTune(0, {10489.540e6, SliceTuneRequest::PanIntent::PreservePan});
    check(near(f.backend->lastTuneHz, 28.540e6) && f.active("QO-100"),
          "a headless slice tune is translated and activates the transverter");
    f.radio.requestBackendPanCenter(QStringLiteral("0"), 10489.750e6,
                                    IRadioBackend::PanCenterIntent::Range);
    check(f.backend->panCenters == 1 && near(f.backend->lastPanCenterHz, 28.750e6),
          "a headless pan centre is shifted to the IF");
    f.radio.requestBackendSliceTune(0, {7.100e6, SliceTuneRequest::PanIntent::PreservePan});
    check(f.active("QO-100") && near(f.backend->lastTuneHz, 7.100e6),
          "a headless exit sends the native tune and waits for a radio report");
    f.backend->reportFrequency(7.100);
    f.radio.requestBackendPanCenter(QStringLiteral("0"), 7.150e6,
                                    IRadioBackend::PanCenterIntent::Range);
    check(near(f.backend->lastPanCenterHz, 7.150e6), "a native pan centre is sent raw");
}

static void editingTheListKeepsTheRadioOnItsIf()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    const int tunes = f.backend->tunes;
    f.radio.setClientTransverters({twoMetres()});
    check(f.backend->tunes == tunes, "removing the active transverter does not retune the radio");
    check(near(f.slice->frequency(), 28.540) && f.active(nullptr),
          "the slice shows the IF the radio is still on, under no transverter");
    check(!near(f.slice->frequency(), 10489.540),
          "the removed transverter's RF frequency is no longer shown");
}

// A third transverter whose IF window does not overlap the other two.
static ClientTransverter sixMetreIf()
{
    ClientTransverter t;
    t.name = QStringLiteral("23cm");
    t.ifLowMhz = 50.0;
    t.ifHighMhz = 52.0;
    t.rxLoMhz = 1246.0;
    return t;
}

static void removingAnotherRowKeepsTheActiveTransverter()
{
    Fixture f;
    // [23cm, QO-100, 2m]: removing the first row moves QO-100 to the index
    // 2m then holds, and 2m's IF window also contains 28.540.
    f.radio.setClientTransverters({sixMetreIf(), qo100(), twoMetres()});
    f.slice->setFrequency(10489.540);
    const int tunes = f.backend->tunes;
    f.radio.setClientTransverters({qo100(), twoMetres()});
    check(f.active("QO-100") && near(f.slice->frequency(), 10489.540),
          "removing a row above the active transverter keeps it active by name");
    f.radio.setClientTransverters({twoMetres(), qo100()});
    check(f.active("QO-100") && near(f.slice->frequency(), 10489.540),
          "reordering the rows keeps it active by name");
    f.radio.setClientTransverters({qo100()});
    check(f.active("QO-100") && near(f.slice->frequency(), 10489.540),
          "removing an unrelated row below it keeps it active");
    check(f.backend->tunes == tunes, "none of those edits retunes the radio");
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 0 && f.interlocks.contains(QStringLiteral("xvtr-rx-only:QO-100")),
          "and the receive-only refusal still names it");
}

static void aSecondReceiverIsNotServed()
{
    Fixture f(true, QStringLiteral("xvtr-dual"), 2);
    check(!f.radio.usesClientTransverters() && f.radio.clientTransverters().transverters().isEmpty(),
          "a two-receiver backend does not engage client transverters, whatever it declares");
    f.slice->setFrequency(28.540);
    check(near(f.backend->lastTuneHz, 28.540e6), "its tunes are sent raw");
}

static void aFrequencyNothingReachesIsRefused()
{
    Fixture f;
    f.backend->reportFrequency(14.200);
    const int tunes = f.backend->tunes;
    f.slice->setFrequency(1296.200);
    check(f.backend->tunes == tunes, "a frequency outside the radio and every window is not sent");
    check(f.interlocks.contains(QStringLiteral("xvtr-tune-range")), "the operator is told why");
    check(near(f.slice->frequency(), 14.200), "the slice goes back to what the radio reported");

    f.slice->setFrequency(10489.540);
    f.backend->reportFrequency(28.540);
    const int onBand = f.backend->tunes;
    f.interlocks.clear();
    f.slice->setFrequency(1296.200);
    check(f.backend->tunes == onBand && f.active("QO-100"),
          "on a transverter, an unrelated band is refused, not held at the band edge");
    check(near(f.slice->frequency(), 10489.540),
          "and the slice still shows the transverter frequency");
}

static void listIsStoredPerRadio()
{
    Fixture f;
    f.slice->setFrequency(10489.540);
    const QJsonObject doc = f.radio.settingsScope().feature(QStringLiteral("ClientTransverters"));
    const QJsonArray saved = doc.value(QStringLiteral("transverters")).toArray();
    check(saved.size() == 2 && saved.first().toObject().value(QStringLiteral("name")).toString()
              == QStringLiteral("QO-100"),
          "the list is a feature document in the radio's settings scope");
    check(doc.value(QStringLiteral("active")).toInt(-1) == 0, "the active transverter is stored with it");
    check(!saved.isEmpty() && !saved.first().toObject().contains(QStringLiteral("rxOnly")),
          "no per-transverter transmit switch is stored");

    RadioModelWakeTestAccess::identity(f.radio, QStringLiteral("xvtr-b"));
    RadioModelWakeTestAccess::reload(f.radio);
    check(f.radio.clientTransverters().transverters().isEmpty(),
          "another radio of the same family sees none of it");
    RadioModelWakeTestAccess::identity(f.radio, QStringLiteral("xvtr-a"));
    RadioModelWakeTestAccess::reload(f.radio);
    check(f.radio.clientTransverters().transverters().size() == 2 && f.active("QO-100"),
          "the first radio gets its list and active transverter back");
}

static void unidentifiedRadioStoresNothing()
{
    Fixture f(/*qualified=*/true, QString());
    f.slice->setFrequency(10489.540);
    check(near(f.backend->lastTuneHz, 28.540e6), "an unidentified radio still translates this session");
    check(RadioSettingsScope(QStringLiteral("icom"), {})
              .featureExact(QStringLiteral("ClientTransverters")).isEmpty(),
          "but writes no family-wide list");
}

static void unqualifiedBackendIsUntouched()
{
    Fixture f(/*qualified=*/false);
    check(!f.radio.usesClientTransverters() && f.radio.clientTransverters().transverters().isEmpty(),
          "a backend that does not declare the capability keeps no client transverters");
    const RadioCapabilities caps = f.radio.backendCapabilities();
    check(near(caps.tuningMaxHz, 470.0e6) && caps.declaredBandRanges.isEmpty(),
          "its capabilities are passed through unchanged");
    f.backend->reportFrequency(28.540);
    check(near(f.slice->frequency(), 28.540), "its frequency reports are shown as reported");
    f.radio.transmitModel().setMox(true);
    check(f.backend->keys == 1 && f.interlocks.isEmpty(), "and it keys as before");
    f.radio.transmitModel().setMox(false);
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("client_transverter_seam_test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    tuneTranslatesBothWays();
    leavingTheWindowDeactivates();
    tunePastTheEdgeIsHeld();
    transmitFrequencyUsesTheTxLo();
    capabilitiesAdmitTheRfWindowAndLeaveTheBackendNative();
    moxIsRefusedOnATransverter();
    tuneIsRefusedOnATransverter();
    nativeBandStillKeys();
    tuningOntoATransverterWhileKeyedIsRefused();
    tuningOntoATransverterDuringTuneIsRefused();
    tuningOntoATransverterWhileTheRadioReportsKeyedIsRefused();
    tuningOntoATransverterWhileACwxMessageMayPlayIsRefused();
    theCwxPlayBoundUsesTheSlowerOfCwxAndRadioSpeed();
    clearingACwxMessageEndsItsPlayWindow();
    tuningOntoATransverterWithVoxOnIsRefused();
    aCappedTransverterIsNotCalledReceiveOnly();
    aReportedTransmitFrequencyIsTranslatedThroughTheTxLo();
    thePanCentreShiftFollowsQualification();
    theNextBackendInheritsNothing();
    qualificationFollowsTheIdentifiedModel();
    aNamesakeDoesNotTakeOverTheActiveTransverter();
    aRefusedConfirmedTuneActivatesNothing();
    voxCannotBeTurnedOnOnATransverter();
    anUnknownPanCentreIsNotShifted();
    theNativeRangeFollowsTheBackend();
    tciTxEnableFollowsTheActiveTransverter();
    tciVfoLimitsReachTheRfWindowOnlyWithClientTransverters();
    enteringACappedTransverterLowersTheRadioAndLeavingRestores();
    powerRequestsAreHeldToTheCap();
    operatorPowerAfterTheCapWriteCancelsTheRestore();
    powerRaisedAtTheRadioRefusesTheKey();
    theCapWaitsForTheFirstPowerReport();
    tunePowerIsHeldToTheCap();
    editingTheCapAppliesToTheActiveTransverter();
    editingTheCapAwayDuringAnOverWaitsForUnkey();
    leavingByTheDialDuringAnOverRestoresOnUnkey();
    aPowerRaiseDuringAnOverUnkeys();
    clearingMaxPowerDuringAnOverHoldsEveryRequest();
    clearingMaxPowerEnteredAtTheCapHoldsTheRequest();
    clearingMaxPowerDuringTuneHoldsTheTunePower();
    for (int edit = 0; edit < 4; ++edit) {
        editingTheActiveRowRestoresOnlyOffTheIf(edit);
    }
    for (int edit = 0; edit < 3; ++edit) {
        anEditOnTheIfStillGatesKeyOnAtTheHeldCap(edit);
    }
    editingTheActiveRowThenLeavingTheIfRestores();
    aRemovedSliceNoLongerHoldsThePower();
    aChangeAtTheRadioCancelsTheRestore();
    aStaleReportBeforeTheCapIsConfirmedKeepsTheRestore();
    aTuneCarrierAboveTheCapEndsTheTune();
    loweringMaxPowerDuringTuneEndsTheTune();
    aTuneCarrierReportOffATransverterIsIgnored();
    aRaiseDuringTheRadiosOwnKeyIsLeftAlone();
    voxIsAdmittedUnderTheCapAndKeys();
    voxIsRefusedAboveTheCapOrBeforeAReport();
    tuningOntoACappedTransverterWithVoxOnUnderTheCapIsAdmitted();
    aVoxOverEndsWhenPowerRisesAboveTheCap();
    aRaiseWithVoxOnButUnkeyedTurnsVoxOff();
    aStaleReportAfterLoweringMaxPowerLeavesVoxOn();
    theRadiosReportsAreLoggedOnChangeUnderACap();
    aRestoreIsNotCarriedToTheNextRadio();
    internalTunerIsLockedOut();
    headlessTargetsUseTheSameSeam();
    editingTheListKeepsTheRadioOnItsIf();
    removingAnotherRowKeepsTheActiveTransverter();
    aSecondReceiverIsNotServed();
    aFrequencyNothingReachesIsRefused();
    listIsStoredPerRadio();
    unidentifiedRadioStoresNothing();
    unqualifiedBackendIsUntouched();

    std::printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures,
                failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
