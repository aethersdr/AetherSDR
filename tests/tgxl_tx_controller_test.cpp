// Socket-free behavioral tests for TgxlTxController: carrier-first tuning on
// direct-only TGXL connections without affecting FlexRadio-relayed stations.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/TgxlConnection.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/SliceDelta.h"
#include "core/backends/TransmitDelta.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TgxlTxController.h"
#include "models/TunerModel.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QSignalSpy>
#include <QStringList>

#include <cstdio>
#include <memory>

namespace AetherSDR {

struct PeripheralConnectionTestAccess {
    static void injectTransport(TgxlConnection& conn, QStringList& sent)
    {
        conn.m_connectTransport = [](const QString&, quint16) {};
        conn.m_commandWriter = [&sent](const QByteArray& bytes) {
            sent.append(QString::fromUtf8(bytes).trimmed());
        };
    }
    static void connectAndGreet(TgxlConnection& conn)
    {
        conn.onConnected();
        conn.processBytes("V1.2.17\n");
    }
    static void receive(TgxlConnection& conn, const QByteArray& bytes)
    {
        conn.processBytes(bytes);
    }
    static void close(TgxlConnection& conn)
    {
        conn.onDisconnected();
    }
};

} // namespace AetherSDR

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool cond, const char* what)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

void settle(int ms)
{
    QDeadlineTimer deadline(ms);
    while (!deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
}

bool spinUntil(const std::function<bool()>& pred, int timeoutMs = 1000)
{
    QDeadlineTimer deadline(timeoutMs);
    while (!pred() && !deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    return pred();
}

class StubRadioBackend final : public IRadioBackend {
public:
    RadioModel* model{nullptr};
    QStringList wire;
    bool m_connected{true};
    bool canTransmit{true};
    bool autoConfirmTx{false};

    RadioCapabilities capabilities() const override
    {
        RadioCapabilities c;
        c.canTransmit = canTransmit;
        c.hasTuner = true;
        c.hasCwTune = false;
        return c;
    }
    bool isConnected() const override { return m_connected; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void setAtu(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void setTune(bool on, int, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override
    {
        wire << (on ? QStringLiteral("tune:on") : QStringLiteral("tune:off"));
        if (autoConfirmTx && model) {
            TransmitDelta td;
            td.tune = on;
            td.mox = on;
            model->transmitModel().applyChanges(td);
        }
    }
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}

    void pushDisconnected()
    {
        m_connected = false;
        if (model) {
            emit model->connectionStateChanged(false);
        }
    }
    void pushConnected()
    {
        m_connected = true;
        if (model) {
            emit model->connectionStateChanged(true);
        }
    }
    void pushSlice(double freqMhz, const QString& mode = QStringLiteral("LSB"))
    {
        if (!model) {
            return;
        }
        SliceDelta s;
        s.txSlice = true;
        s.mode = mode;
        s.panId = QStringLiteral("0x40000000");
        s.frequency = freqMhz;
        if (SliceModel* slice = model->slice(0)) {
            slice->applyChanges(s);
        }
        TransmitDelta td;
        td.transmitFreq = freqMhz;
        td.txSliceMode = mode;
        model->transmitModel().applyChanges(td);
        const bool cwMode = mode.startsWith(QLatin1String("CW"), Qt::CaseInsensitive);
        model->transmitModel().setTuneAvailable(!cwMode);
    }
};

struct Fixture {
    RadioModel radio;
    TgxlConnection tgxl;
    QStringList tgxlWire;
    StubRadioBackend* backend{nullptr};
    std::shared_ptr<TxController> txCtrl;
    std::unique_ptr<TgxlTxController> controller;

    Fixture()
    {
        auto b = std::make_unique<StubRadioBackend>();
        backend = b.get();
        backend->model = &radio;
        backend->m_connected = false;
        radio.setBackendForTest(std::move(b), QStringLiteral("icom"));
        check(radio.automationApplySliceFixture(0, QStringLiteral("A")), "slice fixture ready");
        backend->pushConnected();
        backend->pushSlice(7.1855, QStringLiteral("LSB"));

        PeripheralConnectionTestAccess::injectTransport(tgxl, tgxlWire);
        radio.tunerModel().setDirectConnection(&tgxl);
        tgxl.connectToTgxl(QStringLiteral("192.0.2.94"), 9010);
        PeripheralConnectionTestAccess::connectAndGreet(tgxl);
        // Seed OPERATE idle status (CAT mode on 40m).
        receiveTgxl("S3|status fwd=21.42 peak=21.42 max=0.00 swr=-60.0000 "
                    "pttA=0 bandA=4 modeA=2 flexA= freqA=7185.500 "
                    "bypassA=0 bypassRxA=0 antA=0 "
                    "pttB=0 bandB=0 modeB=0 flexB= freqB=0.000 "
                    "bypassB=0 bypassRxB=0 antB=0 "
                    "state=1 active=1 tuning=0 bypass=0 ag=0 "
                    "relayC1=0 relayL=0 relayC2=0\n");

        txCtrl = radio.localTxController();
        controller = std::make_unique<TgxlTxController>(&radio, &radio.tunerModel());
        controller->setTimingsForTest(/*fwdReadySettleMs=*/20,
                                      /*txConfirmSettleMs=*/40,
                                      /*carrierWaitTimeoutMs=*/200,
                                      /*tunerStartTimeoutMs=*/200,
                                      /*tuneTimeoutMs=*/200);
        tgxlWire.clear();
        backend->wire.clear();
    }

    void receiveTgxl(const QByteArray& bytes)
    {
        PeripheralConnectionTestAccess::receive(tgxl, bytes);
    }

    int autotuneCount() const
    {
        int n = 0;
        for (const QString& line : tgxlWire) {
            if (line.endsWith(QLatin1String("|autotune"))) {
                ++n;
            }
        }
        return n;
    }

    TxController::Input captureTune() const
    {
        return txCtrl->captureProgram(TxController::Activity::Tune);
    }
};

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("tgxl_tx_controller_test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    // 1. Radio-relayed TGXL (Flex handle present) is refused; radio never keys.
    {
        Fixture f;
        f.radio.tunerModel().setHandle(QStringLiteral("0x2000"));
        QSignalSpy notices(f.controller.get(), &TgxlTxController::noticeRaised);
        check(!f.controller->start(f.captureTune()), "refuses when radio relay handle present");
        check(!f.controller->busy(), "not busy after relay refusal");
        check(f.backend->wire.isEmpty(), "radio never keyed on relay refusal");
        check(f.autotuneCount() == 0, "no autotune sent on relay refusal");
        check(notices.count() == 1, "notice raised on relay refusal");
    }

    // 2. STANDBY TGXL is refused; radio never keys.
    {
        Fixture f;
        f.receiveTgxl("S0|state state=0 tuning=0 bypass=0 relayC1=0 relayL=0 relayC2=0\n");
        QSignalSpy notices(f.controller.get(), &TgxlTxController::noticeRaised);
        check(!f.controller->start(f.captureTune()), "refuses when TGXL in STANDBY");
        check(f.backend->wire.isEmpty(), "radio never keyed in STANDBY");
        check(notices.count() == 1, "notice raised in STANDBY");
    }

    // 3. Unavailable tune mode (e.g. CW on IC-7300MK2) is refused; radio never keys.
    {
        Fixture f;
        f.backend->pushSlice(7.025, QStringLiteral("CW"));
        check(!f.radio.transmitModel().tuneAvailable(), "CW mode disables tuneAvailable");
        QSignalSpy notices(f.controller.get(), &TgxlTxController::noticeRaised);
        check(!f.controller->start(f.captureTune()), "refuses when tuneAvailable is false");
        check(f.backend->wire.isEmpty(), "radio never keyed in CW mode");
        check(notices.count() == 1, "notice raised in CW mode");
    }

    // 4. Happy path (carrier-first via fresh TGXL forward power) + stale-meter guard.
    {
        Fixture f;
        // Stale high forward power from a prior transmission must not trigger
        // autotune synchronously at start before fresh RF arrives.
        f.receiveTgxl("S4|status fwd=43.01 peak=43.01 max=43.01 swr=-20.0000 "
                      "pttA=0 bandA=4 modeA=2 flexA= freqA=7185.500 "
                      "state=1 active=1 tuning=0 bypass=0 ag=0 relayC1=0 relayL=0 relayC2=0\n");
        f.tgxlWire.clear();

        check(f.controller->start(f.captureTune()), "starts carrier-first tune");
        check(f.controller->busy(), "controller busy while starting carrier");
        check(f.backend->wire == QStringList{QStringLiteral("tune:on")}, "radio tune:on sent first");
        settle(35);
        check(f.autotuneCount() == 0, "stale fwdPower did not trigger premature autotune");

        // Fresh RF sample (~20 W = 43.01 dBm) arrives from TGXL.
        f.receiveTgxl("S5|status fwd=43.01 peak=43.01 max=43.01 swr=-15.0000 "
                      "pttA=1 bandA=4 modeA=2 flexA= freqA=7185.500 "
                      "state=1 active=1 tuning=0 bypass=0 ag=0 relayC1=0 relayL=0 relayC2=0\n");
        check(spinUntil([&f]() { return f.autotuneCount() == 1; }, 200),
              "autotune sent after fresh fwdPower settle");

        // TGXL enters tuning=1; carrier remains keyed.
        f.receiveTgxl("S0|state state=1 tuning=1 bypass=0 relayC1=4 relayL=2 relayC2=1\n");
        check(f.controller->busy(), "controller stays busy while TGXL tuning=1");
        check(f.backend->wire == QStringList{QStringLiteral("tune:on")}, "carrier still on during tune");

        // TGXL finishes (tuning=0); carrier stops immediately without re-sending autotune.
        f.receiveTgxl("S0|state state=1 tuning=0 bypass=0 relayC1=8 relayL=4 relayC2=2\n");
        check(!f.controller->busy(), "controller idle when TGXL finishes");
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "radio tune:off sent on tune completion");
        check(f.autotuneCount() == 1, "autotune not re-sent after completion");
    }

    // 5. TX-confirm settle fallback + instant M|Tuned completion before tuning=1.
    {
        Fixture f;
        f.backend->autoConfirmTx = true;
        check(f.controller->start(f.captureTune()), "starts via TX confirm path");
        check(spinUntil([&f]() { return f.autotuneCount() == 1; }, 200),
              "autotune sent after TX-confirm settle");
        f.receiveTgxl("M|Tuned SWR: 1.12:1\n");
        check(!f.controller->busy(), "instant M|Tuned completes cycle");
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "carrier stopped on instant M|Tuned");
        check(f.autotuneCount() == 1, "no second autotune sent on instant M|Tuned");
    }

    // 6. LOW RF POWER alert arriving while tuning=1 is still latched stops
    //    carrier immediately and NEVER re-sends a spurious autotune.
    {
        Fixture f;
        f.backend->autoConfirmTx = true;
        check(f.controller->start(f.captureTune()), "starts before LOW RF POWER");
        check(spinUntil([&f]() { return f.autotuneCount() == 1; }, 200), "autotune sent");
        f.receiveTgxl("S0|state state=1 tuning=1 bypass=0 relayC1=0 relayL=0 relayC2=0\n");
        f.receiveTgxl("M|LOW RF POWER\n");
        check(!f.controller->busy(), "LOW RF POWER stops controller");
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "carrier stopped on LOW RF POWER");
        check(f.autotuneCount() == 1, "LOW RF POWER never re-sends autotune even if tuning=1");
    }

    // 7. Operator cancel while tuning=1 sends abortTune ONCE, stops carrier
    //    immediately, enters Cancelling so repeated STOP clicks do not re-send
    //    autotune, and settles cleanly on post-unkey LOW RF POWER / tuning=0.
    {
        Fixture f;
        f.backend->autoConfirmTx = true;
        QSignalSpy canceled(f.controller.get(), &TgxlTxController::cancelStarted);
        check(f.controller->start(f.captureTune()), "starts before cancel mid-tune");
        check(spinUntil([&f]() { return f.autotuneCount() == 1; }, 200), "autotune sent");
        f.receiveTgxl("S0|state state=1 tuning=1 bypass=0 relayC1=2 relayL=2 relayC2=2\n");
        f.controller->cancel();
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "carrier stopped immediately on cancel");
        check(f.autotuneCount() == 2, "abortTune sent once while tuning=1");
        check(f.controller->isCancelling() && f.controller->busy(),
              "enters Cancelling while TGXL is still tuning=1");
        check(canceled.count() == 1, "cancelStarted emitted once");
        // Second STOP click while TGXL is winding down must be a no-op.
        f.controller->cancel();
        check(f.autotuneCount() == 2, "repeated STOP while cancelling does not re-send autotune");
        // Expected post-unkey LOW RF POWER settles Cancelling cleanly to Idle.
        f.receiveTgxl("M|LOW RF POWER\n");
        check(!f.controller->busy() && !f.controller->isCancelling(),
              "post-cancel LOW RF POWER finishes cancel cleanly");
        check(f.autotuneCount() == 2, "settling cancel sends no extra autotune");
    }

    // 8. Operator cancel BEFORE autotune is sent stops carrier and NEVER touches tuner.
    {
        Fixture f;
        check(f.controller->start(f.captureTune()), "starts before early cancel");
        f.controller->cancel();
        check(!f.controller->busy(), "idle after early cancel");
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "carrier stopped on early cancel");
        check(f.autotuneCount() == 0, "early cancel never sends autotune");
    }

    // 9. Frequency change mid-tune stops carrier and aborts tuner.
    {
        Fixture f;
        f.backend->autoConfirmTx = true;
        check(f.controller->start(f.captureTune()), "starts before frequency change");
        check(spinUntil([&f]() { return f.autotuneCount() == 1; }, 200), "autotune sent");
        f.receiveTgxl("S0|state state=1 tuning=1 bypass=0 relayC1=2 relayL=2 relayC2=2\n");
        f.backend->pushSlice(14.300, QStringLiteral("USB"));
        check(!f.controller->busy(), "frequency change cancels tune");
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "carrier stopped on frequency change");
        check(f.autotuneCount() == 2, "abortTune sent on frequency change");
    }

    // 10. TGXL disconnect mid-tune stops carrier cleanly.
    {
        Fixture f;
        f.backend->autoConfirmTx = true;
        check(f.controller->start(f.captureTune()), "starts before TGXL disconnect");
        check(spinUntil([&f]() { return f.autotuneCount() == 1; }, 200), "autotune sent");
        f.receiveTgxl("S0|state state=1 tuning=1 bypass=0 relayC1=2 relayL=2 relayC2=2\n");
        PeripheralConnectionTestAccess::close(f.tgxl);
        check(!f.controller->busy(), "TGXL disconnect cancels tune");
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "carrier stopped on TGXL disconnect");
        check(f.autotuneCount() == 1, "no command sent to closed TGXL socket");
    }

    // 11. Timeout while tuning stops carrier, aborts tuner, and raises notice.
    {
        Fixture f;
        f.backend->autoConfirmTx = true;
        QSignalSpy notices(f.controller.get(), &TgxlTxController::noticeRaised);
        check(f.controller->start(f.captureTune()), "starts before tune timeout");
        check(spinUntil([&f]() { return f.autotuneCount() == 1; }, 200), "autotune sent");
        f.receiveTgxl("S0|state state=1 tuning=1 bypass=0 relayC1=2 relayL=2 relayC2=2\n");
        check(spinUntil([&f]() { return !f.controller->busy(); }, 500), "tune timeout fires");
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "carrier stopped on timeout");
        check(f.autotuneCount() == 2, "abortTune sent on timeout");
        check(notices.count() == 1, "notice raised on timeout");
    }

    // 12. Destructor while busy stops carrier and aborts tuner.
    {
        Fixture f;
        f.backend->autoConfirmTx = true;
        check(f.controller->start(f.captureTune()), "starts before destroy");
        check(spinUntil([&f]() { return f.autotuneCount() == 1; }, 200), "autotune sent");
        f.receiveTgxl("S0|state state=1 tuning=1 bypass=0 relayC1=2 relayL=2 relayC2=2\n");
        f.controller.reset();
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "destructor stops carrier");
        check(f.autotuneCount() == 2, "destructor aborts active TGXL tune");
    }

    // 13. Radio disconnect mid-tune stops carrier and aborts active TGXL tune.
    {
        Fixture f;
        f.backend->autoConfirmTx = true;
        check(f.controller->start(f.captureTune()), "starts before radio disconnect");
        check(spinUntil([&f]() { return f.autotuneCount() == 1; }, 200), "autotune sent");
        f.receiveTgxl("S0|state state=1 tuning=1 bypass=0 relayC1=2 relayL=2 relayC2=2\n");
        f.backend->pushDisconnected();
        check(!f.controller->busy(), "radio disconnect cancels tune");
        check(f.backend->wire == QStringList({QStringLiteral("tune:on"), QStringLiteral("tune:off")}),
              "carrier stopped on radio disconnect");
        check(f.autotuneCount() == 2, "abortTune sent on radio disconnect");
    }

    // 14. Band-specific bypass (bypassA=1, global bypass=0) refuses before keying.
    {
        Fixture f;
        f.receiveTgxl("S10|status fwd=21.42 peak=21.42 max=0.00 swr=-60.0000 "
                      "pttA=0 bandA=4 modeA=2 flexA= freqA=7185.500 "
                      "bypassA=1 bypassRxA=0 antA=0 "
                      "pttB=0 bandB=0 modeB=0 flexB= freqB=0.000 "
                      "bypassB=0 bypassRxB=0 antB=0 "
                      "state=1 active=1 tuning=0 bypass=0 ag=0 "
                      "relayC1=0 relayL=0 relayC2=0\n");
        QSignalSpy notices(f.controller.get(), &TgxlTxController::noticeRaised);
        check(!f.controller->start(f.captureTune()), "refuses when active port has band bypass");
        check(f.backend->wire.isEmpty(), "radio never keyed when active port is bypassed");
        check(notices.count() == 1, "notice raised for band bypass");
    }

    if (g_failures == 0) {
        std::printf("tgxl_tx_controller_test: all checks passed\n");
        return 0;
    }
    std::printf("tgxl_tx_controller_test: %d failure(s)\n", g_failures);
    return 1;
}
