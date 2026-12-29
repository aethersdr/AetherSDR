// The HL2 holds every drive it writes under IRadioBackend::setTransmitDriveCeiling:
// RF power, the band memory it restores, TUNE (at key-down and live), the end
// of the transmit tail, the RF1 output and the connect-time push. A default-
// constructed backend: no connectRadio(), no socket, nothing keyed on air. The
// drive is read from the EP2 packets MetisClient would send next.

#include "core/AppSettings.h"
#include "core/backends/TransmitDelta.h"
#include "core/backends/TransmitDriveCeiling.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/MetisProtocol.h"

#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>
#include <QSignalSpy>

#include <cmath>
#include <cstddef>
#include <cstdio>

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
    // The last drive level carried by the next EP2 packets; -1 when none.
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
    static int reg(const Hl2Backend& b) { return b.m_txDriveRegister; }
    // A QSY as the slice paths do it: TX frequency first, then band memory.
    static void qsy(Hl2Backend& b, double hz)
    {
        b.setTxFrequency(hz);
        b.applyPerBandStateFor(hz, "test");
    }
    static void route(Hl2Backend& b, TxRoute r) { b.applyTxRoute(r); }
    static void parkTxTail(Hl2Backend& b) { b.m_txTailHoldMs = 60 * 60 * 1000; }
    static void expireTxTail(Hl2Backend& b)
    {
        b.m_txTailTimer->stop();
        b.finishTxTail();
    }
    static int rfPowerPercent(const Hl2Backend& b) { return b.m_rfPowerPercent; }
    static void radioPtt(Hl2Backend& b, bool keyed) { b.onRadioPttChanged(keyed, false); }
    // Emit a MetisClient link edge on its own thread, then deliver the
    // backend's queued handler, as a datagram-driven edge would arrive.
    static void metisEdge(Hl2Backend& b, const char* signal)
    {
        QMetaObject::invokeMethod(b.m_metis, signal, Qt::BlockingQueuedConnection);
        QCoreApplication::sendPostedEvents(&b, QEvent::MetaCall);
    }
    static void seedConnectDrive(Hl2Backend& b, int percent)
    {
        b.m_haveRestoredState = true;
        b.m_driveByBand.insert(b.m_currentBandKey, percent);
        b.seedConnectDrive();
    }
};
}  // namespace AetherSDR::hl2

using namespace AetherSDR;
using AetherSDR::hl2::Hl2Backend;
using Access = AetherSDR::hl2::Hl2DriveCeilingTestAccess;

static int g_failures = 0;
static void check(bool ok, const char* what)
{
    std::fprintf(stderr, "[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok)
        ++g_failures;
}

static int driveFor(int percent) { return percent * hl2::kTxDriveMax / 100; }

static TransmitDriveCeiling flat(double watts)
{
    TransmitDriveCeiling c;
    c.otherwiseWatts = watts;
    return c;
}

// 40 m 1 W, 20 m 2.5 W, 15 m not covered, elsewhere 0.5 W.
static TransmitDriveCeiling banded()
{
    TransmitDriveCeiling c;
    c.ranges = {{6.5e6, 7.5e6, 1.0}, {13.5e6, 14.8e6, 2.5}, {20.5e6, 21.8e6, std::nullopt}};
    c.otherwiseWatts = 0.5;
    return c;
}

static void conversionAgainstTheTable()
{
    Hl2Backend b;
    Access::startSession(b);
    b.setTxFrequency(7.1e6);
    const RadioCapabilities caps = b.capabilities();
    check(caps.transmitDriveCeiling.has_value(), "the HL2 declares the drive ceiling");
    const double rated = caps.txPowerMaxWattsAt(7.1e6);
    check(caps.txPowerBands.size() == 1 && rated == 5.0,
          "the table the conversion reads is the declared one: 5 W across the range");
    bool all = true;
    for (const double w : {0.0, 0.04, 0.25, 0.5, 1.0, 2.5, 3.98, 4.99, 5.0, 7.0}) {
        b.setTransmitDriveCeiling(flat(w));
        b.setTxPower(100);
        const int percent = std::min(100, static_cast<int>(std::floor(100.0 * w / rated + 1e-9)));
        all = all && Access::wireDrive(b) == driveFor(percent) && Access::reg(b) == driveFor(percent);
    }
    check(all, "watts to drive: percent = floor(100 x W / 5 W), byte = percent x 255 / 100");
    b.setTransmitDriveCeiling(flat(std::nan("")));
    b.setTxPower(100);
    check(Access::wireDrive(b) == 0, "a ceiling that cannot be converted holds drive at 0");
}

static void onlyLowersAndRestores()
{
    Hl2Backend b;
    Access::startSession(b);
    Access::metisEdge(b, "linkUp");
    b.setTxFrequency(7.1e6);
    QSignalSpy deltas(&b, &IRadioBackend::transmitChanged);
    b.setTransmitDriveCeiling(flat(2.5));  // 50 %
    b.setTxPower(30);
    check(Access::wireDrive(b) == driveFor(30), "a setting under the ceiling is written as set");
    b.setTxPower(80);
    check(Access::wireDrive(b) == driveFor(50) && Access::rfPowerPercent(b) == 80,
          "a setting over the ceiling is held at it; the setting stays 80");
    bool reported = false;
    for (const QList<QVariant>& args : deltas) {
        const TransmitDelta d = args.at(0).value<TransmitDelta>();
        if (d.driveCeilingPercent == 50 && d.driveCeilingWatts == 2.5)
            reported = true;
    }
    check(reported, "the held percent and watts are reported to the model");
    deltas.clear();
    b.setTransmitDriveCeiling({});
    check(Access::wireDrive(b) == driveFor(80),
          "lifting the ceiling writes the operator's 80 again with no new request");
    check(!deltas.isEmpty()
              && deltas.last().at(0).value<TransmitDelta>().driveCeilingPercent == -1,
          "the lift is reported as no ceiling");
    b.setTransmitDriveCeiling(flat(10.0));
    check(Access::wireDrive(b) == driveFor(80), "a ceiling above full drive never raises drive");
}

static void bandChangeAndBandMemory()
{
    Hl2Backend b;
    Access::startSession(b);
    b.setTransmitDriveCeiling(banded());
    Access::qsy(b, 7.1e6);
    b.setTxPower(100);
    check(Access::wireDrive(b) == driveFor(20), "40 m: 1 W is 20 %");
    Access::qsy(b, 14.2e6);
    b.setTxPower(30);
    check(Access::wireDrive(b) == driveFor(30), "20 m: 30 % is under 2.5 W and written as set");
    b.setTxPower(90);
    check(Access::wireDrive(b) == driveFor(50), "20 m: 90 % is held at 50 %");
    Access::qsy(b, 7.1e6);
    check(Access::rfPowerPercent(b) == 100 && Access::wireDrive(b) == driveFor(20),
          "back on 40 m the band memory restores 100 % and the wire holds 20 %");
    Access::qsy(b, 21.2e6);
    check(Access::wireDrive(b) == driveFor(Access::rfPowerPercent(b)),
          "an uncovered band holds nothing: the band's own drive is written");
    Access::qsy(b, 10.1e6);
    check(Access::wireDrive(b) == driveFor(std::min(10, Access::rfPowerPercent(b))),
          "outside every listed range the fallback 0.5 W (10 %) holds");
    b.setTxFrequency(14.25e6);
    check(Access::wireDrive(b) == driveFor(std::min(50, Access::rfPowerPercent(b))),
          "a TX frequency change alone moves the ceiling before the next key-down");
}

static void beforeTheFirstFrequency()
{
    Hl2Backend b;
    Access::startSession(b);
    b.setTransmitDriveCeiling(banded());
    b.setTxPower(100);
    check(Access::wireDrive(b) == driveFor(10),
          "before any TX frequency the fallback (lowest) ceiling holds");
}

static void tuneAndTail()
{
    TxTestAuthority authority;
    Hl2Backend b;
    Access::startSession(b);
    Access::parkTxTail(b);
    b.setTxFrequency(7.1e6);
    b.setTransmitDriveCeiling(flat(1.0));  // 20 %
    b.setTxPower(70);
    b.setTune(true, 90, authority.operation);
    check(Access::wireDrive(b) == driveFor(20), "TUNE at 90 % keys at the 20 % ceiling");
    b.setTunePower(60);
    check(Access::reg(b) == driveFor(20), "a live tune-power change stays under the ceiling");
    b.setTunePower(10);
    check(Access::reg(b) == driveFor(10), "a live tune power under the ceiling is written as set");
    b.setTransmitDriveCeiling(flat(0.25));  // 5 %
    check(Access::wireDrive(b) == driveFor(5), "a lower ceiling during TUNE lowers the carrier at once");
    b.setTune(false, 10, authority.operation);
    Access::expireTxTail(b);
    check(Access::wireDrive(b) == driveFor(5), "the end of the tail restores RF power under the ceiling");
    b.setTransmitDriveCeiling({});
    check(Access::wireDrive(b) == driveFor(70), "and the operator's 70 % once it lifts");
}

// A lowering applies at once; a raise or a lift waits for the end of the over.
static void raiseWaitsForTheEndOfTheOver()
{
    TxTestAuthority authority;
    Hl2Backend b;
    Access::startSession(b);
    Access::parkTxTail(b);
    b.setTxFrequency(7.1e6);
    b.setTransmitDriveCeiling(flat(1.0));  // 20 %
    b.setTxPower(70);
    b.setTune(true, 90, authority.operation);
    check(Access::wireDrive(b) == driveFor(20), "keyed: TUNE at 90 % under a 20 % ceiling");
    // wireDrive() is -1 when no drive write is queued: nothing new went out.
    const auto unmoved = [&b](int percent) {
        const int wire = Access::wireDrive(b);
        return (wire == -1 || wire == driveFor(percent)) && Access::reg(b) == driveFor(percent);
    };
    b.setTransmitDriveCeiling({});
    check(unmoved(20), "keyed: lifting the ceiling does not move the wire drive mid-carrier");
    b.setTransmitDriveCeiling(flat(4.0));  // 80 %
    check(unmoved(20), "keyed: raising it to 80 % does not either");
    b.setTransmitDriveCeiling(flat(0.5));  // 10 %
    check(Access::wireDrive(b) == driveFor(10), "keyed: a lower ceiling still applies at once");
    b.setTransmitDriveCeiling(flat(4.0));
    b.setTune(false, 90, authority.operation);
    check(unmoved(10), "unkeyed, tail still running: the raise still waits");
    Access::expireTxTail(b);
    check(Access::wireDrive(b) == driveFor(70),
          "end of the tail: the raised ceiling (80 %) applies and RF power's 70 % is written");
    b.setTransmitDriveCeiling(flat(1.0));
    b.setTransmitDriveCeiling({});
    check(Access::wireDrive(b) == driveFor(70), "unkeyed: a lift applies at once");
}

// MOX and the radio's own PTT defer a raise the same way TUNE does.
static void raiseWaitsUnderMoxAndRadioPtt()
{
    TxTestAuthority authority;
    {
        Hl2Backend b;
        Access::startSession(b);
        Access::parkTxTail(b);
        b.setTxFrequency(7.1e6);
        b.setTransmitDriveCeiling(flat(1.0));  // 20 %
        b.setTxPower(70);
        b.setKeying(true, authority.operation, {});
        b.setTransmitDriveCeiling({});
        check(Access::reg(b) == driveFor(20), "MOX: lifting the ceiling does not raise drive mid-over");
        b.setKeying(false, authority.operation, {});
        Access::expireTxTail(b);
        check(Access::reg(b) == driveFor(70), "MOX: the lift applies at the end of the tail");
    }
    {
        Hl2Backend b;
        Access::startSession(b);
        b.setTxFrequency(7.1e6);
        b.setTransmitDriveCeiling(flat(1.0));
        b.setTxPower(70);
        Access::radioPtt(b, true);
        b.setTransmitDriveCeiling({});
        check(Access::reg(b) == driveFor(20), "radio PTT: lifting the ceiling does not raise drive mid-over");
        Access::radioPtt(b, false);
        check(Access::reg(b) == driveFor(70), "radio PTT: the lift applies on release");
    }
}

static void fullDriveCeiling()
{
    // Xiegu XPA125B figures: 5 W maximum input, 13 dB, 100 W: 5.00 W, the
    // HL2's whole 5 W rating, so nothing is held.
    Hl2Backend b;
    Access::startSession(b);
    Access::metisEdge(b, "linkUp");
    b.setTxFrequency(7.1e6);
    QSignalSpy deltas(&b, &IRadioBackend::transmitChanged);
    b.setTransmitDriveCeiling(flat(5.0));
    b.setTxPower(100);
    bool reported = false;
    for (const QList<QVariant>& args : deltas) {
        if (args.at(0).value<TransmitDelta>().driveCeilingPercent == 100)
            reported = true;
    }
    check(Access::wireDrive(b) == hl2::kTxDriveMax && reported,
          "a 5.00 W ceiling is 100 %: full drive, reported as 100 % for the UI to say so");
}

static void rf1Output()
{
    Hl2Backend b;
    Access::startSession(b);
    b.setTxFrequency(7.1e6);
    b.setTransmitDriveCeiling(flat(1.0));
    Access::route(b, hl2::TxRoute::Rf1);
    b.setTxPower(90);
    check(Access::wireDrive(b) == driveFor(20), "RF1: its own drive is held under the ceiling too");
    Access::route(b, hl2::TxRoute::Ant);
    check(Access::reg(b) == driveFor(std::min(20, Access::rfPowerPercent(b))),
          "switching back to ANT writes the band drive under the ceiling");
}

static void connectSeed()
{
    Hl2Backend b;
    Access::startSession(b);
    b.setTransmitDriveCeiling(flat(1.0));
    Access::qsy(b, 7.1e6);
    b.setTxPower(100);
    Access::seedConnectDrive(b, 100);
    b.setTxPower(Access::rfPowerPercent(b));  // RadioModel's connect-time push
    check(Access::wireDrive(b) == driveFor(20), "the connect-time drive push is held");
}

static void reportedAtLinkUp()
{
    Hl2Backend b;
    b.setTransmitDriveCeiling(flat(1.0));  // held before anyone listens
    QSignalSpy deltas(&b, &IRadioBackend::transmitChanged);
    Access::metisEdge(b, "linkUp");
    bool reported = false;
    for (const QList<QVariant>& args : deltas) {
        const TransmitDelta d = args.at(0).value<TransmitDelta>();
        if (d.driveCeilingPercent == 20 && d.driveCeilingWatts == 1.0)
            reported = true;
    }
    check(reported, "a ceiling held since construction is reported when the link comes up");
}

static void nothingAfterDisconnected()
{
    Hl2Backend b;
    Access::metisEdge(b, "linkUp");
    Access::metisEdge(b, "linkDown");
    QSignalSpy deltas(&b, &IRadioBackend::transmitChanged);
    b.setTransmitDriveCeiling(flat(1.0));
    b.setTxFrequency(14.1e6);
    check(deltas.isEmpty(), "nothing is emitted after disconnected() (IRadioBackend.h rule 6)");
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-drive-ceiling-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "FAIL: could not create an isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    qRegisterMetaType<TransmitDelta>();

    conversionAgainstTheTable();
    onlyLowersAndRestores();
    bandChangeAndBandMemory();
    beforeTheFirstFrequency();
    tuneAndTail();
    raiseWaitsForTheEndOfTheOver();
    raiseWaitsUnderMoxAndRadioPtt();
    fullDriveCeiling();
    rf1Output();
    connectSeed();
    reportedAtLinkUp();
    nothingAfterDisconnected();

    std::fprintf(stderr, "%s (%d failed)\n", g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
