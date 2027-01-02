// Client transverters on the Hermes-Lite 2 (#6472). RadioModel drives a real,
// socket-free Hl2Backend through a forwarding backend; the drive is read from
// the EP2 packets MetisClient would send next. Nothing is keyed on air.
//
// The HL2 has several receivers, so a transverter activates only with one
// slice open and no second slice opens while one is active. Its Max Power is
// held in the backend on every drive path, band memory and the radio's own PTT
// included, and the backend reports the drive it writes as the RF power.

#include "core/AppSettings.h"
#include "core/backends/TransmitDelta.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/MetisProtocol.h"
#include "models/ClientTransverter.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>
#include <QEvent>
#include <QJsonObject>
#include <QSignalSpy>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <memory>

namespace AetherSDR {
struct RadioModelWakeTestAccess {
    static void identity(RadioModel& radio, const QString& serial) { radio.m_lastInfo.serial = serial; }
};
}  // namespace AetherSDR

namespace AetherSDR::hl2 {
struct MetisClientTestAccess {
    static void setStreaming(MetisClient& c) { c.m_running = true; }
};
struct Hl2DriveCeilingTestAccess {
    static void startSession(Hl2Backend& b)
    {
        QMetaObject::invokeMethod(b.m_metis, [metis = b.m_metis] {
            MetisClientTestAccess::setStreaming(*metis);
        }, Qt::BlockingQueuedConnection);
        QMetaObject::invokeMethod(b.m_metis, "linkUp", Qt::BlockingQueuedConnection);
        QCoreApplication::sendPostedEvents(&b, QEvent::MetaCall);
    }
    static int wireDrive(Hl2Backend& b)
    {
        int drive = -1;
        QMetaObject::invokeMethod(b.m_metis, [&drive, metis = b.m_metis] {
            for (int i = 0; i < 64; ++i) {
                const auto pkt = metis->buildNextControlPacket();
                for (const std::size_t fs : {std::size_t{8}, std::size_t{8 + kFrameSize}}) {
                    if ((pkt[fs + 3] & ~kC0MoxBit) == kC0TxDrive)
                        drive = pkt[fs + 4];
                }
            }
        }, Qt::BlockingQueuedConnection);
        return drive;
    }
    // A QSY as the slice paths do it: TX frequency first, then band memory.
    static void qsy(Hl2Backend& b, double hz)
    {
        b.setTxFrequency(hz);
        b.applyPerBandStateFor(hz, "test");
    }
    static int bandDrive(const Hl2Backend& b, const QString& band) { return b.m_driveByBand.value(band, -1); }
    static QString band(const Hl2Backend& b) { return b.m_currentBandKey; }
    static void radioPtt(Hl2Backend& b, bool keyed) { b.onRadioPttChanged(keyed, false); }
    // The drive register, as hl2_drive_ceiling_test reads it while the radio's PTT is down.
    static int reg(const Hl2Backend& b) { return b.m_txDriveRegister; }
    static int rfPowerPercent(const Hl2Backend& b) { return b.m_rfPowerPercent; }
    // A remembered session with one receiver more than is open, replayed.
    static std::size_t replayOneExtra(Hl2Backend& b)
    {
        b.m_restoredReceivers.assign(b.m_rx.size() + 1, b.m_rx.empty() ? Hl2Backend::Receiver{} : b.m_rx.front());
        b.m_sessionReplayPending = true;
        b.replayRestoredSession();
        return b.m_replayUnreopened.size();
    }
    static std::size_t receivers(const Hl2Backend& b) { return b.m_rx.size(); }
    static QJsonObject txSetpoints(const Hl2Backend& b)
    {
        return b.currentOperatingState().extension.value(QStringLiteral("txSetpoints")).toObject();
    }
    static void expireTxTail(Hl2Backend& b)
    {
        b.m_txTailTimer->stop();
        b.finishTxTail();
    }
};
}  // namespace AetherSDR::hl2

using namespace AetherSDR;
using Access = AetherSDR::hl2::Hl2DriveCeilingTestAccess;

namespace {

int g_failures = 0;
void check(bool ok, const char* what)
{
    std::fprintf(stderr, "[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok)
        ++g_failures;
}

int driveFor(int percent) { return percent * hl2::kTxDriveMax / 100; }

// RadioModel's backend; drive, the power cap and the TX-slice QSY go to the
// real HL2 inside, whose reports come back on this backend's signals.
class ForwardingBackend : public IRadioBackend {
public:
    hl2::Hl2Backend inner;
    bool connected{false};
    bool optIn{true};
    int tunes{0};

    RadioCapabilities capabilities() const override
    {
        RadioCapabilities c = static_cast<const IRadioBackend&>(inner).capabilities();
        if (!optIn && c.clientTransverters) {
            c.clientTransverters = ClientTransverterSupport{};
        }
        return c;
    }
    bool isConnected() const override { return connected; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int sliceId, double hz) override
    {
        ++tunes;
        Access::qsy(inner, hz);
        SliceDelta d;
        d.frequency = hz / 1.0e6;
        emit sliceChanged(sliceId, d);
    }
    void report(double mhz)
    {
        SliceDelta d;
        d.frequency = mhz;
        emit sliceChanged(0, d);
    }
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
    ReceiveDispatch requestTransmitControl(const TransmitControlRequest& request,
                                           TunePowerContext context) override
    {
        return static_cast<IRadioBackend&>(inner).requestTransmitControl(request, context);
    }
    void setTxPower(int percent) override { static_cast<IRadioBackend&>(inner).setTxPower(percent); }
    void setTransmitPowerCap(int percent) override
    {
        static_cast<IRadioBackend&>(inner).setTransmitPowerCap(percent);
    }
};

// A 2 m transverter on a 28 MHz IF, 5 % Max Power.
ClientTransverter twoMetres()
{
    ClientTransverter t;
    t.name = QStringLiteral("2m");
    t.ifLowMhz = 28.0;
    t.ifHighMhz = 30.0;
    t.rxLoMhz = 116.0;
    t.maxPowerPercent = 5;
    return t;
}

// A 3 cm transverter on a 2 m IF, which the HL2 cannot tune.
ClientTransverter threeCm()
{
    ClientTransverter t;
    t.name = QStringLiteral("3cm");
    t.ifLowMhz = 144.0;
    t.ifHighMhz = 146.0;
    t.rxLoMhz = 10224.0;
    t.maxPowerPercent = 5;
    return t;
}

// The 2 m transverter with no Max Power: receive-only.
ClientTransverter twoMetresReceiveOnly()
{
    ClientTransverter t = twoMetres();
    t.maxPowerPercent = 0;
    return t;
}

// A 2 m transverter on part of 10 m only (IF 28.5-29.0), 5 % Max Power.
ClientTransverter narrowIf()
{
    ClientTransverter t;
    t.name = QStringLiteral("2m-narrow");
    t.ifLowMhz = 28.5;
    t.ifHighMhz = 29.0;
    t.rxLoMhz = 115.5;
    t.maxPowerPercent = 5;
    return t;
}

struct Fixture {
    RadioModel radio;
    ForwardingBackend* backend{nullptr};
    SliceModel* slice{nullptr};
    QStringList interlocks;

    explicit Fixture(int slices = 1, bool optIn = true)
    {
        auto owned = std::make_unique<ForwardingBackend>();
        backend = owned.get();
        backend->optIn = optIn;
        Access::startSession(backend->inner);
        // Band memory: 10 m at 80 %, 20 m at 100 %.
        Access::qsy(backend->inner, 28.5e6);
        backend->inner.setTxPower(80);
        Access::qsy(backend->inner, 14.2e6);
        backend->inner.setTxPower(100);
        radio.setBackendForTest(std::move(owned), QStringLiteral("hl2-xvtr-test"));
        // setBackendForTest() does not wire the transmit reports; the HL2's go
        // to the model's transmit touchpoint as production delivers them.
        QObject::connect(&backend->inner, &IRadioBackend::transmitChanged, &radio,
                         [this](const TransmitDelta& d) { radio.applyBackendTransmitDeltaForTest(d); });
        RadioModelWakeTestAccess::identity(radio, QStringLiteral("hl2-xvtr"));
        for (int i = 0; i < slices; ++i) {
            check(radio.automationApplySliceFixture(i, QString(QChar('A' + i))),
                  "socket-free slice fixture installed");
        }
        slice = radio.slice(0);
        backend->connected = true;
        SliceDelta delta;
        delta.txSlice = true;
        delta.panId = QStringLiteral("0x40000000");
        delta.mode = QStringLiteral("USB");
        delta.frequency = 14.200;
        slice->applyChanges(delta);
        QObject::connect(&radio, &RadioModel::interlockNotificationRequested, &radio,
                         [this](const QString&, const QString& key, const QString&) { interlocks << key; });
        // The operator's power, confirmed by the HL2's report of it.
        radio.transmitModel().setRfPower(100);
        radio.setClientTransverters({twoMetres(), threeCm()});
    }
    int wire() { return Access::wireDrive(backend->inner); }
    const ClientTransverter* active() const { return radio.clientTransverters().active(); }
};

void hl2DeclaresTheRecord()
{
    hl2::Hl2Backend b;
    const RadioCapabilities caps = b.capabilities();
    check(caps.clientTransverters && caps.clientTransverters->singleOpenSliceSuffices
              && caps.clientTransverters->ifWithinTuningRange,
          "the HL2 declares client transverters, one open slice, IF inside its tuning range");
    Fixture f;
    check(f.backend->capabilities().maxSlices > 1, "with more than one receiver");
    check(f.radio.usesClientTransverters(), "and RadioModel uses client transverters on it");
    Fixture without(1, false);
    check(!without.radio.usesClientTransverters(),
          "without the opt-in a backend with several receivers still does not qualify");
}

void writtenDriveIsReported()
{
    hl2::Hl2Backend b;
    Access::startSession(b);
    Access::qsy(b, 7.1e6);
    QSignalSpy deltas(&b, &IRadioBackend::transmitChanged);
    b.setTxPower(40);
    bool echoed = false;
    for (const QList<QVariant>& args : deltas) {
        echoed = echoed || args.at(0).value<TransmitDelta>().rfPower == 40;
    }
    check(echoed, "an RF power setting is reported back as the drive written");
    deltas.clear();
    b.setTransmitPowerCap(10);
    check(Access::wireDrive(b) == driveFor(10), "a power cap lowers the wire at once");
    check(!deltas.isEmpty() && deltas.last().at(0).value<TransmitDelta>().rfPower == 10,
          "and the capped drive is what is reported");
    b.setTxPower(60);
    check(Access::wireDrive(b) == driveFor(10) && Access::bandDrive(b, Access::band(b)) == 40,
          "a setting under a cap is held at it and does not become the band's memory");
    b.setTransmitPowerCap(-1);
    check(Access::wireDrive(b) == driveFor(40) && Access::rfPowerPercent(b) == 40,
          "lifting the cap with no band change recalls the band's own 40 %");
    b.setTransmitPowerCap(0);
    check(Access::wireDrive(b) == 0, "a cap of 0 is no drive, not no cap");
}

void tuneTranslatesOnTheHl2()
{
    Fixture f;
    f.slice->setFrequency(144.300);
    check(f.active() && f.active()->name == QLatin1String("2m"), "RF 144.300 activates the 2 m transverter");
    check(std::fabs(f.slice->frequency() - 144.300) < 1e-6 && Access::band(f.backend->inner) == QLatin1String("10m"),
          "the HL2 is tuned to the 28.300 IF and the slice shows the RF");
}

// The cap is written when the transverter activates, before the HL2 reaches the
// IF band and recalls that band's 80 %: the wire must still never exceed it.
void capHoldsAgainstBandMemory()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();
    check(f.wire() == driveFor(100) && tx.rfPowerIsFromRadio(), "20 m at 100 %, reported by the HL2");
    f.slice->setFrequency(144.300);
    check(f.wire() == driveFor(5), "on the IF band the wire holds the 5 % Max Power, not 10 m's 80 %");
    check(tx.rfPowerIsFromRadio() && tx.rfPower() <= 5,
          "the HL2 reports a power at or below the cap, so a key-on can be admitted");
    check(Access::bandDrive(f.backend->inner, QStringLiteral("20m")) == 100
              && Access::bandDrive(f.backend->inner, QStringLiteral("10m")) == 80,
          "the cap write overwrites neither 20 m's nor 10 m's stored drive");

    tx.setRfPower(60);
    check(f.wire() == driveFor(5) && tx.rfPower() <= 5, "an RF power raise on the transverter is held");

    TxTestAuthority authority;
    static_cast<IRadioBackend&>(f.backend->inner).setTune(true, 100, authority.operation);
    check(f.wire() == driveFor(5), "a TUNE carrier asked for at 100 % is held at the cap");
    static_cast<IRadioBackend&>(f.backend->inner).setTune(false, 100, authority.operation);
    Access::expireTxTail(f.backend->inner);
    check(f.wire() == driveFor(5), "and the end of the TUNE tail writes the capped drive");

    Access::radioPtt(f.backend->inner, true);
    check(Access::reg(f.backend->inner) == driveFor(5), "the HL2's own PTT keys at the cap");
    f.backend->inner.setTransmitPowerCap(-1);
    check(Access::reg(f.backend->inner) == driveFor(5), "a lift asked for while the radio's PTT is down waits");
    f.backend->inner.setTransmitPowerCap(5);
    Access::radioPtt(f.backend->inner, false);
    check(Access::reg(f.backend->inner) == driveFor(5), "a lower cap asked for during the over cancels the owed lift");

    f.slice->setFrequency(14.200);
    f.backend->report(14.200);
    check(!f.active(), "a native tune off the IF leaves the transverter");
    check(f.wire() == driveFor(100) && Access::bandDrive(f.backend->inner, QStringLiteral("20m")) == 100,
          "back on 20 m, unkeyed and off the IF, 20 m's own 100 % applies again");
}

// A receive-only transverter holds the drive at 0 on every path, the HL2's own
// PTT included, and after its row is disabled on the IF until the radio leaves it.
void receiveOnlyHoldsZeroDrive()
{
    Fixture f;
    f.radio.setClientTransverters({twoMetresReceiveOnly()});
    f.slice->setFrequency(144.300);
    check(f.active() && !f.active()->canTransmit(), "the receive-only 2 m transverter is active");
    check(f.wire() == 0 && Access::reg(f.backend->inner) == 0,
          "on the IF band the drive is 0, not 10 m's stored 80 %");
    Access::radioPtt(f.backend->inner, true);
    check(Access::reg(f.backend->inner) == 0, "the HL2's own PTT (or its CW key) keys at drive 0");
    Access::radioPtt(f.backend->inner, false);

    ClientTransverter disabled = twoMetresReceiveOnly();
    disabled.enabled = false;
    f.radio.setClientTransverters({disabled});
    check(!f.active() && Access::reg(f.backend->inner) == 0,
          "disabling the row while the radio is on the IF keeps drive at 0");
    f.radio.transmitModel().setRfPower(90);
    check(Access::reg(f.backend->inner) == 0, "and an RF power request does not lift it");

    f.slice->setFrequency(14.200);
    f.backend->report(14.200);
    check(f.wire() == driveFor(100),
          "unkeyed and off the IF, 20 m's own 100 % applies again (the existing restore rule)");
}

// Power and TUNE set on the transverter never reach the saved band memory, and
// leaving it inside the same band recalls that band's own drive.
void transverterSettingsStayOutOfBandMemory()
{
    Fixture f;
    f.radio.setClientTransverters({narrowIf()});
    f.slice->setFrequency(144.300);
    check(f.active() && Access::band(f.backend->inner) == QLatin1String("10m"),
          "the narrow-IF transverter is active on 10 m");
    TransmitModel& tx = f.radio.transmitModel();
    tx.setRfPower(3);
    tx.setTunePower(4);
    TxTestAuthority authority;
    static_cast<IRadioBackend&>(f.backend->inner).setTune(true, 4, authority.operation);
    static_cast<IRadioBackend&>(f.backend->inner).setTune(false, 4, authority.operation);
    Access::expireTxTail(f.backend->inner);
    const QJsonObject set = Access::txSetpoints(f.backend->inner);
    const QJsonObject drive = set.value(QStringLiteral("driveByBand")).toObject();
    const QJsonObject tune = set.value(QStringLiteral("tuneByBand")).toObject();
    check(drive.value(QStringLiteral("10m")).toInt() == 80 && drive.value(QStringLiteral("20m")).toInt() == 100,
          "the saved drive keeps 10 m at 80 % and 20 m at 100 %");
    check(!tune.contains(QStringLiteral("10m")) && !set.contains(QStringLiteral("tuneDefaultPercent")),
          "the saved TUNE power has no 10 m entry and no default seeded from the transverter");

    f.slice->setFrequency(28.074);
    f.backend->report(28.074);
    check(!f.active() && Access::band(f.backend->inner) == QLatin1String("10m"),
          "tuning to 28.074 leaves the transverter without a band change");
    check(Access::rfPowerPercent(f.backend->inner) == 80 && f.wire() == driveFor(80),
          "and 10 m's own 80 % applies again (the existing restore rule)");
}

void noReplayedReceiverUnderACap()
{
    hl2::Hl2Backend b;
    Access::startSession(b);
    b.setTransmitPowerCap(5);
    const std::size_t open = Access::receivers(b);
    check(Access::replayOneExtra(b) == 1 && Access::receivers(b) == open,
          "under a cap a remembered extra receiver is kept for later, not reopened");
}

void oneOpenSliceOnly()
{
    Fixture two(2);
    check(two.radio.slices().size() == 2, "two slices open");
    const int tunes = two.backend->tunes;
    two.slice->setFrequency(144.300);
    check(!two.active() && two.backend->tunes == tunes
              && two.interlocks.contains(QStringLiteral("xvtr-activation:2m")),
          "with two slices open a transverter does not activate and nothing is tuned");
    check(two.wire() == driveFor(100), "and the drive is unchanged");

    Fixture one;
    check(one.radio.clientTransverterSecondSliceRefusal().isEmpty(),
          "no transverter active: a second slice is not refused for it");
    one.slice->setFrequency(144.300);
    check(one.active() != nullptr, "one slice open: the transverter activates");
    check(!one.radio.clientTransverterSecondSliceRefusal().isEmpty(),
          "while it is active a second slice is refused");
    one.radio.createPanadapter();
    check(one.interlocks.contains(QStringLiteral("xvtr-slices")),
          "and a new panadapter (the HL2's second receiver) is refused with a notice");
}

void ifOutsideTheTuningRange()
{
    Fixture f;
    const int tunes = f.backend->tunes;
    f.slice->setFrequency(10368.200);
    check(!f.active() && f.backend->tunes == tunes
              && f.interlocks.contains(QStringLiteral("xvtr-activation:3cm")),
          "a transverter whose 144 MHz IF the HL2 cannot tune never activates; nothing is tuned");
    check(f.wire() == driveFor(100), "and the drive is unchanged");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-client-transverter-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "FAIL: could not create an isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    qRegisterMetaType<TransmitDelta>();

    hl2DeclaresTheRecord();
    writtenDriveIsReported();
    tuneTranslatesOnTheHl2();
    capHoldsAgainstBandMemory();
    receiveOnlyHoldsZeroDrive();
    transverterSettingsStayOutOfBandMemory();
    noReplayedReceiverUnderACap();
    oneOpenSliceOnly();
    ifOutsideTheTuningRange();

    std::fprintf(stderr, "%s (%d failed)\n", g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
