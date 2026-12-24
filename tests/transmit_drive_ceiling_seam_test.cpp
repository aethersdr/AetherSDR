// Every way the desktop sets drive reaches the one backend verb that the HL2
// holds under the drive ceiling, and RadioModel hands the ceiling to a backend
// from construction. The backend under RadioModel forwards to a real, socket-
// free Hl2Backend, so each producer is checked on the drive the wire carries.
// A backend that declares no watts-to-drive mapping holds nothing.

#include "core/AppSettings.h"
#include "core/RigctlProtocol.h"
#include "core/SmartCatProtocol.h"
#include "core/TciProtocol.h"
#include "core/backends/TransmitDelta.h"
#include "core/backends/anan/AnanBackend.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/MetisProtocol.h"
#include "core/backends/icom/IcomCivBackend.h"
#ifdef AETHER_BACKEND_RTL
#include "core/backends/rtl/RtlSdrBackend.h"
#endif
#include "core/backends/sim/SimBackend.h"
#include "models/RadioModel.h"
#include "models/TransmitModel.h"

#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>
#include <QEvent>
#include <QVariant>

#include <cstddef>
#include <cstdio>
#include <memory>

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
    static int tunePercent(const Hl2Backend& b) { return b.m_tunePowerPercent; }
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

void drain()
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::processEvents();
}

// Connected, as far as RadioModel goes; drive goes to the real HL2 inside.
class ForwardingBackend : public IRadioBackend {
public:
    hl2::Hl2Backend inner;
    bool declareCeiling{true};
    int ceilingCalls{0};
    TransmitDriveCeiling lastCeiling;
    QList<TransmitControlRequest> requests;

    RadioCapabilities capabilities() const override
    {
        RadioCapabilities c = static_cast<const IRadioBackend&>(inner).capabilities();
        if (!declareCeiling) {
            c.transmitDriveCeiling.reset();
        }
        return c;
    }
    bool isConnected() const override { return true; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
    ReceiveDispatch requestTransmitControl(const TransmitControlRequest& request,
                                           TunePowerContext context) override
    {
        requests.append(request);
        return static_cast<IRadioBackend&>(inner).requestTransmitControl(request, context);
    }
    void setTxPower(int percent) override { static_cast<IRadioBackend&>(inner).setTxPower(percent); }
    void setTransmitDriveCeiling(const TransmitDriveCeiling& ceiling) override
    {
        ++ceilingCalls;
        lastCeiling = ceiling;
        if (declareCeiling) {
            static_cast<IRadioBackend&>(inner).setTransmitDriveCeiling(ceiling);
        }
    }
};

TransmitDriveCeiling flat(double watts)
{
    TransmitDriveCeiling c;
    c.otherwiseWatts = watts;
    return c;
}

struct Fixture {
    RadioModel radio;
    ForwardingBackend* backend{nullptr};
    explicit Fixture(bool declare = true)
    {
        radio.setTransmitDriveCeiling(flat(1.0));  // 20 % of the HL2's 5 W
        auto owned = std::make_unique<ForwardingBackend>();
        backend = owned.get();
        backend->declareCeiling = declare;
        Access::startSession(backend->inner);
        backend->inner.setTxFrequency(7.1e6);
        radio.setBackendForTest(std::move(owned), QStringLiteral("drive-ceiling-test"));
    }
    int wire() { return Access::wireDrive(backend->inner); }
};

void ceilingReachesTheBackend()
{
    Fixture f;
    check(f.backend->ceilingCalls >= 1 && f.backend->lastCeiling == flat(1.0),
          "a backend gets the ceiling held before it was constructed");
    f.radio.setTransmitDriveCeiling(flat(2.5));
    check(f.backend->lastCeiling == flat(2.5), "and every change to it");
    const int calls = f.backend->ceilingCalls;
    f.radio.setTransmitDriveCeiling(flat(2.5));
    check(f.backend->ceilingCalls == calls, "an unchanged ceiling is not handed again");
}

// setupBackend() hands the ceiling to the backend a real connection builds.
void productionHandoff()
{
    RadioModel radio;
    radio.setTransmitDriveCeiling(flat(1.0));  // 20 % of the HL2's 5 W
    check(radio.rebuildBackendForTest(QStringLiteral("hl2")), "hl2 backend built through setupBackend()");
    const QVariant held = radio.backendHealthSnapshot().values.value(QStringLiteral("driveCeilingPercent"));
    check(held.isValid() && held.toInt() == 20,
          "a backend built by setupBackend() holds the ceiling set before it existed");
}

void everyProducer()
{
    Fixture f;
    TransmitModel& tx = f.radio.transmitModel();

    // TxApplet.cpp:405, MainWindow_ControlActions.cpp:258 (MIDI/controllers),
    // MainWindow_Controllers.cpp:1718 (wheel step), AutomationServer.cpp:9802 and
    // RadioCertification.cpp:3332 all call TransmitModel::setRfPower().
    tx.setRfPower(90);
    check(f.wire() == driveFor(20), "TransmitModel::setRfPower (applet, MIDI, automation): held");

    tx.setRfPower(10);
    check(f.wire() == driveFor(10), "under the ceiling the setting is written as set");

    SmartCatProtocol cat(&f.radio);
    cat.processCommand(QStringLiteral("ZZPC090"));
    check(f.wire() == driveFor(20) && tx.rfPower() == 90, "SmartCAT ZZPC: held, setting kept");
    tx.setRfPower(10);
    f.wire();
    cat.processCommand(QStringLiteral("PC080"));
    check(f.wire() == driveFor(20) && tx.rfPower() == 80, "Kenwood CAT PC: held");

    RigctlProtocol rigctl(&f.radio);
    tx.setRfPower(10);
    f.wire();
    rigctl.handleLine(QStringLiteral("L RFPOWER 0.95"));
    drain();
    check(f.wire() == driveFor(20) && tx.rfPower() == 95, "rigctl L RFPOWER: held");

    TciProtocol tci(&f.radio);
    tx.setRfPower(10);
    f.wire();
    tci.handleCommand(QStringLiteral("drive:0,85"));
    drain();
    check(f.wire() == driveFor(20) && tx.rfPower() == 85, "TCI drive: held");

    tci.handleCommand(QStringLiteral("tune_drive:0,75"));
    drain();
    check(tx.tunePower() == 75 && Access::tunePercent(f.backend->inner) == 75,
          "TCI tune_drive reaches the backend's tune power");
    TxTestAuthority authority;
    static_cast<IRadioBackend&>(f.backend->inner).setTune(true, tx.tunePower(), authority.operation);
    check(f.wire() == driveFor(20), "and the TUNE carrier it keys is held");
    static_cast<IRadioBackend&>(f.backend->inner).setTune(false, tx.tunePower(), authority.operation);

    bool allRfPower = !f.backend->requests.isEmpty();
    for (const TransmitControlRequest& r : f.backend->requests) {
        allRfPower = allRfPower && (r.field == TransmitControlRequest::Field::RfPower
                                    || r.field == TransmitControlRequest::Field::TunePower);
    }
    check(allRfPower, "every producer arrived as an RF or tune power request at the one verb");
}

void heldCeilingReachesTheModel()
{
    TransmitModel tx;
    TransmitDelta d;
    d.driveCeilingPercent = 20;
    d.driveCeilingWatts = 1.0;
    tx.applyChanges(d);
    check(tx.driveCeilingPercent() == 20 && tx.driveCeilingWatts() == 1.0,
          "the model shows the percent and watts the radio holds");
    check(tx.rfPower() == 100, "and keeps the operator's setting apart");
    TransmitDelta lift;
    lift.driveCeilingPercent = -1;
    lift.driveCeilingWatts = 0.0;
    tx.applyChanges(lift);
    check(!tx.driveCeilingPercent(), "-1 is no ceiling");
    tx.applyChanges(d);
    tx.resetState();
    check(!tx.driveCeilingPercent(), "a session reset clears it");
}

void backendWithoutMapping()
{
    Fixture f(false);
    f.radio.transmitModel().setRfPower(90);
    check(f.wire() == driveFor(90), "a backend that declares no mapping is not held");
    check(f.backend->ceilingCalls >= 1, "it was still offered the ceiling (and ignored it)");
    check(!f.radio.backendCapabilities().transmitDriveCeiling,
          "and RadioModel reports no drive ceiling for it");

    FlexBackend flex;
    icom::IcomCivBackend icom;
    anan::AnanBackend anan;
    SimBackend sim;
    check(!flex.capabilities().transmitDriveCeiling && !icom.capabilities().transmitDriveCeiling
              && !anan.capabilities().transmitDriveCeiling && !sim.capabilities().transmitDriveCeiling,
          "Flex, Icom, ANAN and simulator declare no watts-to-drive mapping");
#ifdef AETHER_BACKEND_RTL
    // Optional backend: built only where librtlsdr is found.
    rtl::RtlSdrBackend rtl;
    check(!rtl.capabilities().transmitDriveCeiling, "nor does RTL");
#endif
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("transmit-drive-ceiling-seam-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "FAIL: could not create an isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    qRegisterMetaType<TransmitDelta>();

    ceilingReachesTheBackend();
    productionHandoff();
    everyProducer();
    heldCeilingReachesTheModel();
    backendWithoutMapping();

    std::fprintf(stderr, "%s (%d failed)\n", g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
