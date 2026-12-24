// RTTY transmit (#7814): the coordinator's RTTY activity, driven through the
// real RadioModel with an injected backend that records what would be keyed.
// Socket-free: no connection is opened and nothing is transmitted.

#include "core/TxCoordinator.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/RadioCapabilities.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "models/TxController.h"

#include <QCoreApplication>
#include <QEvent>
#include <QStringList>

#include <cstdio>
#include <functional>
#include <memory>
#include <utility>

using namespace AetherSDR;
using Activity = TxCoordinator::Activity;
using Source = TransmitModel::PttSource;

namespace AetherSDR {
class RttyTransmitTestAccess {
public:
    static unsigned activities(const RadioModel& radio) { return radio.activeTxActivities(); }
    static void setClock(RadioModel& radio, qint64* now)
    {
        radio.m_txTimeout.setClock([now] { return *now; });
    }
    static void radioKeyed(RadioModel& radio, bool on) { radio.onTxTimeoutTransmitting(on); }
    static void timeoutTick(RadioModel& radio) { radio.onTxTimeoutTick(); }
    // A remote client's own transmit grant, as TxGrantManager registers one.
    static std::pair<TxCoordinator::Actor, TxCoordinator::Producer> independentClient(RadioModel& radio)
    {
        TxCoordinator::ActorPolicy policy;
        policy.mayTransmit = true;
        policy.maximumOperationMs = 60'000;
        policy.expiresAtMs = TxCoordinator::monotonicMs() + 600'000;
        policy.allowedActivities = unsigned(TxCoordinator::Activity::Mox);
        policy.independent = true;
        const TxCoordinator::Actor actor = radio.m_txCoordinator.registerActor(policy);
        return {actor, radio.m_txCoordinator.registerProducer(actor)};
    }
    static QString keyingSource(const RadioModel& radio) { return radio.txTimeoutKeyingSource(); }
};
} // namespace AetherSDR

namespace {

using Access = RttyTransmitTestAccess;
int g_failed = 0;

void check(const char* name, bool ok, const QString& detail = {})
{
    std::printf("%s %-62s %s\n", ok ? "[ OK ]" : "[FAIL]", name, qPrintable(detail));
    if (!ok) { ++g_failed; }
}

void flush()
{
    for (int i = 0; i < 3; ++i) { QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall); }
}

// The production seam with no socket behind it.
class RecordingBackend final : public IRadioBackend {
public:
    QStringList keyed;
    QStringList* mirror{nullptr};   // outlives the radio
    RadioCapabilities caps;
    RadioCapabilities capabilities() const override { return caps; }
    bool connected{false};
    bool isConnected() const override { return connected; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool on, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override
    {
        keyed << (on ? "on" : "off");
        if (mirror) { *mirror << keyed.last(); }
    }
    void setAtu(bool on, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override
    {
        keyed << (on ? "atu:on" : "atu:off");
    }
    void setTune(bool on, int, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override
    {
        keyed << (on ? "tune:on" : "tune:off");
    }
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

struct Fixture {
    RadioModel radio;
    RecordingBackend* backend{nullptr};
    QStringList notices;

    Fixture()
    {
        auto owned = std::make_unique<RecordingBackend>();
        backend = owned.get();
        backend->caps.canTransmit = true;
        backend->caps.hasTuner = true;
        backend->caps.hostModulates = true;
        radio.setBackendForTest(std::move(owned), QStringLiteral("test"));
        if (!radio.automationApplySliceFixture(0, QStringLiteral("A")) || !radio.slice(0)) {
            qFatal("Could not install the disconnected slice fixture");
        }
        SliceDelta slice;
        slice.txSlice = true;
        slice.mode = QStringLiteral("RTTY");
        slice.frequency = 7.085;
        slice.panId = QStringLiteral("0x40000000");
        radio.slice(0)->applyChanges(slice);
        backend->connected = true;
        QObject::connect(&radio, &RadioModel::interlockNotificationRequested, &radio,
                         [this](const QString& message) { notices << message; });
        flush();
        backend->keyed.clear();
    }
    bool keyRtty(const TxCoordinator::Request& request)
    {
        return radio.requestProducerPttOn(request, Source::Dax, Activity::Rtty);
    }
    bool rttyActive() const { return Access::activities(radio) & unsigned(Activity::Rtty); }
};

void activityBasics()
{
    check("the activity has its own bit", unsigned(Activity::Rtty) == 256
          && TxCoordinator::kAllActivities == 511);

    Fixture f;
    const auto producer = f.radio.registerTxProducer();
    const auto over = producer.request();
    const bool keyed = f.keyRtty(over);
    check("an RTTY request keys the radio under Rtty alone",
          keyed && f.backend->keyed == QStringList{"on"}
              && Access::activities(f.radio) == unsigned(Activity::Rtty), f.backend->keyed.join(','));
    check("the time-out names RTTY as the keying source",
          Access::keyingSource(f.radio) == QLatin1String("RTTY"), Access::keyingSource(f.radio));
    f.radio.requestProducerPttOff(over, Source::Dax);
    flush();
    check("its release unkeys and leaves nothing active",
          f.backend->keyed == QStringList({"on", "off"}) && Access::activities(f.radio) == 0,
          f.backend->keyed.join(','));

    const auto next = producer.request();
    check("only a PTT activity can be asked for here",
          !f.radio.requestProducerPttOn(next, Source::Dax, Activity::Cwx)
              && Access::activities(f.radio) == 0);
}

// Every other control: the over ends, the radio unkeys, the control does not
// transmit on that press, and does on the next one.
void anotherSourceEndsTheOver()
{
    struct Row {
        const char* name;
        std::function<void(RadioModel&, const TxCoordinator::Request&)> press;
        const char* keyedNext;
    };
    const Row rows[] = {
        {"footswitch or MOX", [](RadioModel& r, const auto& q) { (void)r.requestProducerPttOn(q, Source::Mox); }, "on"},
        {"TCI", [](RadioModel& r, const auto& q) { (void)r.requestProducerPttOn(q, Source::TciHardware); }, "on"},
        {"TCI, direct key", [](RadioModel& r, const auto& q) { (void)r.setProducerTransmit(q, true, Source::TciHardware); }, "on"},
        {"WSPR", [](RadioModel& r, const auto& q) { (void)r.requestProducerPttOn(q, Source::Wspr); }, "on"},
        {"the voice keyer's DAX key", [](RadioModel& r, const auto& q) { (void)r.requestProducerPttOn(q, Source::Dax); }, "on"},
        {"TUNE", [](RadioModel& r, const auto& q) { (void)r.requestProducerTune(q, true); }, "tune:on"},
        {"ATU", [](RadioModel& r, const auto& q) { (void)r.requestProducerAtu(q, true); }, "atu:on"},
        {"CAT", [](RadioModel& r, const auto&) { r.setTransmit(true, Source::Cat); }, "on"},
    };
    for (const Row& row : rows) {
        Fixture f;
        const auto rtty = f.radio.registerTxProducer();
        const auto over = rtty.request();
        const bool keyed = f.keyRtty(over);
        const auto other = f.radio.registerTxProducer();
        f.backend->keyed.clear();
        row.press(f.radio, other.request());
        flush();
        const bool ended = keyed && !f.rttyActive() && f.backend->keyed.contains("off")
            && !f.backend->keyed.contains(row.keyedNext) && Access::activities(f.radio) == 0
            && !f.radio.transmitModel().isTransmitting();
        check(qPrintable(QStringLiteral("%1 ends the over and is not keyed by that press").arg(row.name)),
              ended, f.backend->keyed.join(','));
        check(qPrintable(QStringLiteral("%1: the operator is told to key again").arg(row.name)),
              !f.notices.isEmpty() && f.notices.last().contains(QLatin1String("Key again")),
              f.notices.join('|'));
        f.radio.requestProducerPttOff(over, Source::Dax);   // the over's own cleanup arrives late
        flush();
        f.backend->keyed.clear();
        row.press(f.radio, other.request());
        check(qPrintable(QStringLiteral("%1 transmits on the next press").arg(row.name)),
              f.backend->keyed.contains(row.keyedNext), f.backend->keyed.join(','));
    }
}

// A control the radio's own rules refuse still ends the over: here MOX, whose
// transmit filter would reach past the band edge.
void aRefusedControlEndsItToo()
{
    Fixture f;
    SliceDelta slice;
    slice.frequency = 7.2999;
    slice.mode = QStringLiteral("USB");
    f.radio.slice(0)->applyChanges(slice);
    TransmitDelta filter;
    filter.txFilterLow = 100;
    filter.txFilterHigh = 2900;
    f.radio.transmitModel().applyChanges(filter);
    const auto probe = f.radio.registerTxProducer();
    const bool refused = !f.radio.requestProducerPttOn(probe.request(), Source::Mox) && !f.notices.isEmpty()
        && !f.notices.last().contains(QLatin1String("RTTY"));
    const auto rtty = f.radio.registerTxProducer();
    const bool keyed = f.keyRtty(rtty.request());
    f.backend->keyed.clear();
    (void)f.radio.requestProducerPttOn(probe.request(), Source::Mox);
    flush();
    check("a MOX refused at the band edge still ends the over",
          refused && keyed && !f.rttyActive() && f.backend->keyed == QStringList{"off"},
          f.notices.join('|') + f.backend->keyed.join(','));
}

// A lit MOX button is pressed to switch transmit off. It holds no key of its own.
void moxOffEndsTheOver()
{
    Fixture f;
    const auto rtty = f.radio.registerTxProducer();
    const auto controller = f.radio.localTxController();
    (void)f.keyRtty(rtty.request());
    f.backend->keyed.clear();
    controller->capture(Activity::Mox).stop();
    flush();
    check("the off half of a MOX toggle ends the over",
          !f.rttyActive() && f.backend->keyed.contains("off"), f.backend->keyed.join(','));

    // A momentary PTT ends the over on its press. Its release belongs to that
    // refused press and must not end an over started since.
    Fixture g;
    const auto producer = g.radio.registerTxProducer();
    const auto held = g.radio.localTxController();
    (void)g.keyRtty(producer.request());
    (void)held->capture(Activity::Mox).start();
    flush();
    const bool ended = !g.rttyActive();
    const bool again = g.keyRtty(producer.request());
    held->current(Activity::Mox).stop();
    flush();
    check("a momentary PTT's late release leaves a new over alone",
          ended && again && g.rttyActive());
}

void rttyWaitsItsTurn()
{
    Fixture f;
    const auto mox = f.radio.registerTxProducer();
    const auto press = mox.request();
    (void)f.radio.requestProducerPttOn(press, Source::Mox);
    f.backend->keyed.clear();
    const auto rtty = f.radio.registerTxProducer();
    const bool keyed = f.keyRtty(rtty.request());
    check("RTTY does not join a transmission already on",
          !keyed && Access::activities(f.radio) == unsigned(Activity::Mox)
              && !f.backend->keyed.contains("off"), f.backend->keyed.join(','));
}

// Another station's grant may not cut the desktop's over short.
void remoteClientCannotInterrupt()
{
    Fixture f;
    const auto rtty = f.radio.registerTxProducer();
    (void)f.keyRtty(rtty.request());
    f.backend->keyed.clear();
    const auto [actor, client] = Access::independentClient(f.radio);
    const auto request = client.request();
    const bool live = request.valid();
    const bool keyed = f.radio.requestProducerPttOn(request, Source::Mox);
    flush();
    check("an independent client is refused and the over goes on",
          live && !keyed && f.rttyActive() && !f.backend->keyed.contains("off"),
          QStringLiteral("valid %1 keyed %2 rtty %3 backend %4").arg(live).arg(keyed)
              .arg(f.rttyActive()).arg(f.backend->keyed.join(',')));
}

void stopsAndTimeout()
{
    {
        Fixture f;
        const auto producer = f.radio.registerTxProducer();
        (void)f.keyRtty(producer.request());
        f.backend->keyed.clear();
        f.radio.cancelLocalTransmit();
        flush();
        check("the operator's Stop ends the over", !f.rttyActive() && f.backend->keyed.contains("off"));
    }
    {
        Fixture f;
        QObject device;
        const auto controller = TxController::forNativeDevice(&f.radio, &device);
        const auto scope = TxController::captureInputScope(controller, controller->captureRawInput());
        const TxController::Input press = scope->capture(Activity::Rtty);
        const bool keyed = f.keyRtty(press.request());
        f.backend->keyed.clear();
        controller->discardDeviceInputs();
        controller->cleanupDeviceInputs();
        flush();
        check("closing the device that started the over ends it",
              keyed && !f.rttyActive() && f.backend->keyed.contains("off"), f.backend->keyed.join(','));
    }
    {
        Fixture f;
        const auto controller = f.radio.localTxController();
        const TxController::Input input = controller->capture(Activity::Rtty);
        check("a control has an RTTY input that keys nothing by itself",
              input.valid() && !input.start() && Access::activities(f.radio) == 0);
        (void)f.keyRtty(input.request());
        input.stop();
        flush();
        check("that input's stop unkeys the over it started", !f.rttyActive());
        const TxController::Input second = controller->capture(Activity::Rtty);
        (void)f.keyRtty(second.request());
        second.abort();
        flush();
        check("and so does its abort", !f.rttyActive() && f.backend->keyed.count("off") >= 2);
    }
    {
        Fixture f;
        qint64 now = 1'000'000;
        Access::setClock(f.radio, &now);
        QString source;
        QObject::connect(&f.radio, &RadioModel::txTimeoutExpired, &f.radio,
                         [&source](int, const QString& s) { source = s; });
        const auto producer = f.radio.registerTxProducer();
        (void)f.keyRtty(producer.request());
        Access::radioKeyed(f.radio, true);
        f.backend->keyed.clear();
        now += 3'600'000;
        Access::timeoutTick(f.radio);
        flush();
        check("the host time-out ends the over and names it",
              !f.rttyActive() && f.backend->keyed.contains("off") && source == QLatin1String("RTTY"), source);
    }
}

// Closing the app mid-over unkeys from the model's own teardown.
void teardownUnkeys()
{
    QStringList seen;
    {
        Fixture f;
        const auto producer = f.radio.registerTxProducer();
        (void)f.keyRtty(producer.request());
        f.backend->mirror = &seen;
    }
    check("destroying the radio model unkeys an RTTY over", seen.contains("off"), seen.join(','));
}

} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QCoreApplication app(argc, argv);
    activityBasics();
    anotherSourceEndsTheOver();
    aRefusedControlEndsItToo();
    moxOffEndsTheOver();
    rttyWaitsItsTurn();
    remoteClientCannotInterrupt();
    stopsAndTimeout();
    teardownUnkeys();
    std::printf("\n%s (%d failed)\n", g_failed ? "FAILED" : "PASSED", g_failed);
    return g_failed ? 1 : 0;
}
