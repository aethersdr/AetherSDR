// RTTY transmit (#7814): the coordinator's RTTY activity, the route's refusals
// and every reason to unkey, driven through the real RadioModel with an
// injected backend that records what would be keyed.
// Socket-free: no connection is opened and nothing is transmitted.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/backends/flex/FlexTxAudio.h"
#include "core/BandStackSettings.h"
#include "core/RttyTxRoute.h"
#include "core/TxCoordinator.h"
#include "core/backends/DaxTxStream.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/InterlockStatusDelta.h"
#include "core/backends/RadioCapabilities.h"
#include "models/RadioModel.h"
#include "models/RttyTxModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "models/TxController.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QStringList>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <functional>
#include <memory>
#include <numbers>
#include <optional>
#include <utility>
#include <vector>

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
    static void daxStream(RadioModel& radio, quint32 owner, bool selected)
    {
        DaxTxStreamDelta delta;
        delta.streamId = 0x4a000001;
        delta.clientHandle = owner;
        delta.tx = selected;
        AudioStreamDelta audio;
        audio.streamId = delta.streamId;
        audio.kind = AudioStreamKind::DaxTransmit;
        audio.clientHandle = delta.clientHandle;
        radio.applyAudioStreamDelta(audio);
        radio.observeDaxTxStream(delta);
    }
    static void connectionLost(RadioModel& radio) { emit radio.connectionStateChanged(false); }
    static void identify(RadioModel& radio, const QString& serial) { radio.m_lastInfo.serial = serial; }
    // What the radio reports of its transmitter: its state and what holds it.
    static void interlock(RadioModel& radio, const char* state, const char* source, quint32 owner)
    {
        InterlockStatusDelta delta;
        delta.txClientHandle = owner;
        delta.state = QLatin1String(state);
        delta.source = QLatin1String(source);
        delta.txAllowed = QStringLiteral("1");
        radio.applyInterlockStatus(delta);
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
    std::optional<ConnectionSession> connectionSession() const override
    {
        ConnectionSession session;
        session.epoch = 1;
        session.clientHandle = kClient;
        return session;
    }
    static constexpr quint32 kClient = 0x12345678;
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double hz) override { keyed << QStringLiteral("tune:%1").arg(qint64(hz)); }
    void setSliceMode(int, const QString& mode) override { keyed << "mode:" + mode; }
    ReceiveDispatch requestTxSlice(int id, bool on, const RadioControlCompletion& = {},
                                   const RadioControlFence& current = {}) override
    {
        if (current && !current()) { return ReceiveDispatch::Unsupported; }
        keyed << QStringLiteral("tx:%1:%2").arg(id).arg(int(on));
        return ReceiveDispatch::Dispatched;
    }
    ReceiveDispatch requestSliceRemove(int id, const RadioControlCompletion& = {},
                                       const RadioControlFence& = {}) override
    {
        keyed << QStringLiteral("remove:%1").arg(id);
        return ReceiveDispatch::Dispatched;
    }
    void setSliceFilter(int, int low, int high) override
    {
        keyed << QStringLiteral("filter:%1:%2").arg(low).arg(high);
    }
    void setSliceAgc(int, const QString& mode, int threshold) override
    {
        keyed << QStringLiteral("agc:%1:%2").arg(mode).arg(threshold);
    }
    ReceiveDispatch requestSliceInventoryRefresh(const RadioControlCompletion& = {},
                                                 const RadioControlFence& = {}) override
    {
        keyed << "refresh";
        return ReceiveDispatch::Dispatched;
    }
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
    ReceiveDispatch requestCwControl(const CwControlRequest& edge, const TxCoordinator::Command&) override
    {
        keyed << (edge.down ? "cw:on" : "cw:off");
        return ReceiveDispatch::Dispatched;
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
        {"MOX or a footswitch on the computer", [](RadioModel& r, const auto& q) { (void)r.requestProducerPttOn(q, Source::Mox); }, "on"},
        // These four ask first and are refused during RTTY; here the rule behind their gates.
        {"TCI past its gate", [](RadioModel& r, const auto& q) { (void)r.requestProducerPttOn(q, Source::TciHardware); }, "on"},
        {"TCI's direct key past its gate", [](RadioModel& r, const auto& q) { (void)r.setProducerTransmit(q, true, Source::TciHardware); }, "on"},
        {"WSPR past its gate", [](RadioModel& r, const auto& q) { (void)r.requestProducerPttOn(q, Source::Wspr); }, "on"},
        {"the PC voice keyer past its gate", [](RadioModel& r, const auto& q) { (void)r.requestProducerPttOn(q, Source::Dax); }, "on"},
        {"a CW key", [](RadioModel& r, const auto& q) { (void)r.requestProducerCw(q, true); }, "cw:on"},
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

// ── The route and the model, on a radio shaped like a Flex ──────────────────

void wait(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

bool waitFor(const std::function<bool()>& condition, int limitMs = 3000)
{
    QElapsedTimer clock;
    clock.start();
    while (!condition() && clock.elapsed() < limitMs) { wait(5); }
    return condition();
}

struct FlexFixture : Fixture {
    AudioEngine audio;
    explicit FlexFixture(bool streamSelected = true)
    {
        backend->caps.hostModulates = false;
        backend->caps.hasDaxStreams = true;
        // Slice B, in RTTY and not the transmit slice; the fixture call needs the radio away.
        backend->connected = false;
        (void)radio.automationApplySliceFixture(1, QStringLiteral("B"));
        backend->connected = true;
        apply(1, [](SliceDelta& d) { d.mode = QStringLiteral("RTTY"); d.txSlice = false; });
        QObject::connect(&radio, &RadioModel::daxTxAudioRouteChanged,
                         &audio, &AudioEngine::setDaxTxAudioRoute);
        Access::daxStream(radio, RecordingBackend::kClient, streamSelected);
        flush();
        backend->keyed.clear();
        notices.clear();
    }
    SliceModel* pane() { return radio.slice(0); }
    void apply(int id, const std::function<void(SliceDelta&)>& edit)
    {
        SliceDelta delta;
        edit(delta);
        radio.slice(id)->applyChanges(delta);
    }
};

void routeRefusals()
{
    FlexFixture f;
    RttyTxRoute route(f.radio, &f.audio);
    check("refused while the pane is closed", route.startRefusal().contains(QLatin1String("Open the RTTY pane")),
          route.startRefusal());
    route.setPaneSlice(f.pane());
    check("a Flex with the pane on its RTTY transmit slice may transmit", route.startRefusal().isEmpty(),
          route.startRefusal());

    f.apply(0, [](SliceDelta& d) { d.mode = QStringLiteral("USB"); });
    check("refused outside RTTY mode, naming the mode", route.startRefusal().contains(QLatin1String("is in USB")),
          route.startRefusal());
    f.apply(0, [](SliceDelta& d) { d.mode = QStringLiteral("RTTY"); });

    route.setPaneSlice(f.radio.slice(1));
    check("refused when another slice transmits, naming it",
          route.startRefusal() == QLatin1String("Slice A is the transmit slice."), route.startRefusal());
    route.setPaneSlice(f.pane());

    const auto mox = f.radio.registerTxProducer();
    const auto press = mox.request();
    (void)f.radio.requestProducerPttOn(press, Source::Mox);
    check("refused while the radio is transmitting",
          route.startRefusal() == QLatin1String("The radio is already transmitting."), route.startRefusal());
    f.radio.requestProducerPttOff(press, Source::Mox);
    flush();

    struct Family { const char* name; bool transmit, dax, host, seam; const char* says; };
    const Family families[] = {
        {"a radio that modulates here (HL2)", true, false, true, false, "FlexRadio only"},
        {"a radio taking audio over the seam (Icom)", true, false, false, true, "FlexRadio only"},
        {"a receive-only radio, the Demo", false, false, false, false, "cannot transmit"},
    };
    for (const Family& family : families) {
        f.backend->caps.canTransmit = family.transmit;
        f.backend->caps.hasDaxStreams = family.dax;
        f.backend->caps.hostModulates = family.host;
        f.backend->caps.takesTxAudioOverSeam = family.seam;
        check(qPrintable(QStringLiteral("refused on %1, and says why").arg(family.name)),
              route.startRefusal().contains(QLatin1String(family.says)), route.startRefusal());
        check(qPrintable(QStringLiteral("%1 does not transmit RTTY at all").arg(family.name)),
              route.familyRefusal().contains(QLatin1String(family.says)), route.familyRefusal());
    }
    f.backend->connected = false;
    check("refused with no radio", route.startRefusal() == QLatin1String("Connect to a radio to transmit."));
}

// Between the operator's press and the key lie the settle time and, on a Flex
// without a stream yet, seconds of waiting.
void slicesAreCheckedAgainAtTheKey()
{
    const std::pair<const char*, std::function<void(FlexFixture&)>> changes[] = {
        {"the slice left RTTY mode", [](FlexFixture& f) {
             f.apply(0, [](SliceDelta& d) { d.mode = QStringLiteral("USB"); }); }},
        {"another slice became the transmit slice", [](FlexFixture& f) {
             f.apply(0, [](SliceDelta& d) { d.txSlice = false; });
             f.apply(1, [](SliceDelta& d) { d.txSlice = true; }); }},
    };
    for (const auto& [name, change] : changes) {
        FlexFixture f;
        RttyTxRoute route(f.radio, &f.audio);
        route.setPaneSlice(f.pane());
        const bool admitted = route.startRefusal().isEmpty() && route.admitOperation();
        change(f);
        f.backend->keyed.clear();
        const bool keyed = route.keyOn();
        route.keyOff();
        flush();
        check(qPrintable(QStringLiteral("not keyed when %1 before the key").arg(name)),
              admitted && !keyed && !f.backend->keyed.contains("on") && !route.keyRefusal().isEmpty(),
              route.keyRefusal());
    }
    FlexFixture f;
    RttyTxRoute route(f.radio, &f.audio);
    route.setPaneSlice(f.pane());
    const bool keyed = route.admitOperation() && route.keyOn();
    check("keyed when nothing changed", keyed && f.backend->keyed == QStringList{"on"} && f.rttyActive());
    route.keyOff();
    flush();
    check("and unkeyed by the same route", !f.rttyActive() && f.backend->keyed.last() == QLatin1String("off"));
}

struct Over : FlexFixture {
    RttyTxModel model{radio, &audio};
    QString error, sent, ended;
    int ends{0};
    explicit Over(bool streamSelected = true) : FlexFixture(streamSelected)
    {
        model.setPaneSlice(pane());
        QObject::connect(&model, &RttyTxModel::textSent, &model, [this](const QString& t) { sent += t; });
        QObject::connect(&model, &RttyTxModel::overEnded, &model, [this](const QString& why) {
            ended = why;
            ++ends;
        });
    }
    bool keyed() const { return rttyActive(); }
    // TX with `text` waiting, until the radio is keyed and audio is going out.
    bool start(const QString& text = QStringLiteral("RYRYRYRYRYRYRYRYRYRYRYRYRYRYRY"))
    {
        model.append(text);
        return model.transmit(45.45, false, error)
            && waitFor([this] { return keyed() && !sent.isEmpty(); });
    }
};

// Condition 3 of the ruling, one row each: unkeyed at once, the unsent text kept.
void everythingThatUnkeys()
{
    struct Row {
        const char* name;
        std::function<void(Over&)> act;
        const char* says;   // null: the operator's own doing, no reason shown
    };
    const Row rows[] = {
        {"Abort", [](Over& o) { o.model.abort(); }, nullptr},
        {"Abort while Stop is draining the text", [](Over& o) {
             o.model.stopAfterQueue();
             wait(60);
             o.model.abort(); }, nullptr},
        {"the operator's transmit Stop", [](Over& o) { o.radio.cancelLocalTransmit(); }, "released"},
        {"a disconnect", [](Over& o) { Access::connectionLost(o.radio); }, "disconnected"},
        {"the slice leaving RTTY mode", [](Over& o) {
             o.apply(0, [](SliceDelta& d) { d.mode = QStringLiteral("LSB"); }); }, "is in LSB"},
        {"the transmit slice changing", [](Over& o) {
             o.apply(0, [](SliceDelta& d) { d.txSlice = false; });
             o.apply(1, [](SliceDelta& d) { d.txSlice = true; }); }, "transmit slice"},
        {"the pane being closed", [](Over& o) { o.model.setPaneSlice(nullptr); }, "Open the RTTY pane"},
        {"the pane moving to another slice", [](Over& o) {
             o.model.setPaneSlice(o.radio.slice(1)); }, "Slice A is the transmit slice"},
        {"another transmit source", [](Over& o) {
             const auto other = o.radio.registerTxProducer();
             (void)o.radio.requestProducerPttOn(other.request(), Source::Mox); }, "released"},
        {"a PTT wired to the radio", [](Over& o) {
             Access::interlock(o.radio, "TRANSMITTING", "RCA,SW", RecordingBackend::kClient); }, "released"},
        {"the DAX TX stream being taken away", [](Over& o) {
             Access::daxStream(o.radio, RecordingBackend::kClient, false); }, "released"},
    };
    for (const Row& row : rows) {
        Over o;
        const bool started = o.start();
        o.backend->keyed.clear();
        QElapsedTimer clock;
        clock.start();
        row.act(o);
        const bool unkeyed = !o.model.isTransmitting() && o.backend->keyed.contains("off");
        flush();
        check(qPrintable(QStringLiteral("%1 unkeys at once").arg(row.name)),
              started && unkeyed && !o.keyed() && !o.backend->keyed.contains("on") && o.ends == 1,
              o.error + o.backend->keyed.join(','));
        const int total = int(o.sent.size() + o.model.pending().size());
        check(qPrintable(QStringLiteral("%1 keeps the text not yet sent, once").arg(row.name)),
              !o.model.pending().isEmpty() && total == 30,
              QStringLiteral("%1 sent, %2 kept").arg(o.sent.size()).arg(o.model.pending().size()));
        check(qPrintable(QStringLiteral("%1: the pane says why").arg(row.name)),
              row.says ? o.ended.contains(QLatin1String(row.says)) : o.ended.isEmpty(), o.ended);
    }
}

void idleLimitUnkeys()
{
    Over o;
    Access::identify(o.radio, QStringLiteral("idle-limit-test"));
    RttyTxConfig config;
    config.idleLimitS = 0;   // "never" is not a value: the shortest limit applies
    const bool stored = o.model.setConfig(config);
    check("the idle limit cannot be set to never",
          stored && o.model.config().idleLimitS == RttyTxConfig::kMinimumIdleLimitS);
    const bool keyed = o.model.transmit(45.45, false, o.error) && waitFor([&o] { return o.keyed(); });
    wait(4000);
    const bool heldOn = o.keyed();
    const bool ended = waitFor([&o] { return !o.model.isTransmitting(); }, 2500);
    check("TX with nothing typed idles, then unkeys at the limit",
          keyed && heldOn && ended && !o.keyed() && o.backend->keyed.last() == QLatin1String("off"), o.error);
    check("at once: no CR LF is sent first, and the pane says why",
          o.sent.isEmpty() && o.ended == QLatin1String("Nothing was typed for 5 s."), o.sent + o.ended);
}

void hostTimeoutReleases()
{
    Over o;
    qint64 now = 1'000'000;
    Access::setClock(o.radio, &now);
    const bool started = o.start();
    Access::radioKeyed(o.radio, true);
    now += 3'600'000;
    o.backend->keyed.clear();
    Access::timeoutTick(o.radio);
    const bool unkeyed = !o.model.isTransmitting() && o.backend->keyed.contains("off");
    check("the host time-out unkeys at once", started && unkeyed && o.radio.txTimeoutLatched());
    flush();
    Access::radioKeyed(o.radio, false);
    check("and RTTY holds no key that would keep transmit locked", !o.radio.txTimeoutLatched());
    o.sent.clear();
    check("so TX works again", o.start(QStringLiteral("RYRY")), o.error);
    o.model.abort();
}

void stopSendAndTxAgain()
{
    {
        Over o;
        const bool started = o.start(QStringLiteral("RY"));
        (void)o.model.transmit(45.45, false, o.error);
        check("TX pressed again is Stop: the over drains instead of ending",
              started && o.model.isTransmitting() && o.model.stopRequested() && o.keyed());
        check("then unkeys by itself, with all of the text and CR LF sent",
              waitFor([&o] { return !o.model.isTransmitting(); }, 6000) && !o.keyed()
                  && o.sent == QLatin1String("RY\r\n") && o.model.pending().isEmpty(), o.sent);
    }
    {
        Over o;
        check("Send refuses an empty box", !o.model.send(45.45, false, o.error)
              && !o.model.isTransmitting() && o.error.contains(QLatin1String("no text")), o.error);
        o.model.append(QStringLiteral("R"));
        check("Send keys, and ends after the text", o.model.send(45.45, false, o.error)
              && waitFor([&o] { return o.keyed(); }) && o.model.stopRequested());
        o.model.abort();
    }
    {
        Over o;
        (void)o.model.transmit(45.45, false, o.error);   // an empty box
        o.model.stopAfterQueue();                         // before the radio is keyed
        check("Stop before the key, with nothing typed, never keys",
              waitFor([&o] { return !o.model.isTransmitting(); }) && !o.backend->keyed.contains("on"),
              o.backend->keyed.join(','));
    }
}

void tonesFollowTheReceiver()
{
    FlexFixture f;
    f.apply(0, [](SliceDelta& d) { d.rttyMark = 2125; d.rttyShift = 170; });
    const auto normal = RttyTxModel::tonesFor(*f.pane(), false);
    const auto reversed = RttyTxModel::tonesFor(*f.pane(), true);
    // Lower sideband: the lower audio tone is the higher RF tone.
    check("REV off sends mark on the higher RF tone", normal.markHz == 2125 && normal.spaceHz == 2295);
    check("REV on swaps the two", reversed.markHz == 2295 && reversed.spaceHz == 2125);
}

// The switch latches in the radio, which reports it beside our own key.
void radioPttInput()
{
    {
        Over o;
        const bool started = o.start();
        o.backend->keyed.clear();
        Access::interlock(o.radio, "TRANSMITTING", "SW", RecordingBackend::kClient);
        check("our own key in the radio's report leaves the over on",
              started && o.keyed() && o.backend->keyed.isEmpty(), o.backend->keyed.join(','));
    }
    {
        Over o;
        const bool started = o.start();
        o.notices.clear();
        Access::interlock(o.radio, "TRANSMITTING", "MIC,SW", RecordingBackend::kClient);
        flush();
        check("the operator is told it was the radio's PTT input",
              started && !o.keyed() && !o.notices.isEmpty()
                  && o.notices.last().contains(QLatin1String("PTT input")), o.notices.join('|'));
    }
    {
        FlexFixture f;
        RttyTxRoute route(f.radio, &f.audio);
        route.setPaneSlice(f.pane());
        const bool admitted = route.startRefusal().isEmpty() && route.admitOperation();
        Access::interlock(f.radio, "TRANSMITTING", "ACC", RecordingBackend::kClient);
        f.backend->keyed.clear();
        const bool keyed = route.keyOn();
        route.keyOff();
        flush();
        check("not keyed when the switch was pressed before the key",
              admitted && !keyed && !f.backend->keyed.contains("on")
                  && route.keyRefusal().contains(QLatin1String("already transmitting")), route.keyRefusal());
    }
}

// A new transmit slice or mode sent while the radio is still keyed takes the end
// of the transmission with it. The change waits until the radio is in receive.
void theTransmitSliceChangesOnlyInReceive()
{
    struct Row { const char* name; std::function<void(Over&)> act; const char* command; const char* says; };
    const Row rows[] = {
        {"transmit moved to another slice", [](Over& o) { o.radio.slice(1)->setTxSlice(true); }, "tx:1:1",
         "The transmit slice changed."},
        {"another mode", [](Over& o) { o.pane()->setMode(QStringLiteral("USB")); }, "mode:USB",
         "The transmit slice changed to USB."},
        {"the transmit slice closed", [](Over& o) { (void)o.radio.removeSlice(0); }, "remove:0",
         "The transmit slice was closed."},
    };
    const auto report = [](Over& o, const char* state) {
        Access::interlock(o.radio, state, "SW", RecordingBackend::kClient);
    };
    for (const Row& row : rows) {
        Over o;
        const bool started = o.start();
        report(o, "TRANSMITTING");
        o.backend->keyed.clear();
        row.act(o);
        check(qPrintable(QStringLiteral("%1: RTTY ends first, at once").arg(row.name)),
              started && !o.keyed() && !o.model.isTransmitting() && o.backend->keyed == QStringList{"off"},
              o.backend->keyed.join(','));
        check(qPrintable(QStringLiteral("%1: the pane says why").arg(row.name)),
              o.ended == QLatin1String(row.says), o.ended);
        report(o, "UNKEY_REQUESTED");
        const bool waited = !o.backend->keyed.contains(row.command) && !o.model.startRefusal().isEmpty();
        report(o, "READY");
        check(qPrintable(QStringLiteral("%1: sent once the radio is in receive").arg(row.name)),
              waited && o.backend->keyed == QStringList({"off", row.command}), o.backend->keyed.join(','));
    }
    {
        Over o;
        const bool started = o.start();
        report(o, "TRANSMITTING");
        o.backend->keyed.clear();
        o.pane()->setMode(QStringLiteral("USB"));
        o.pane()->setMode(QStringLiteral("RTTY"));
        report(o, "READY");
        check("changes made while waiting keep their order",
              started && o.backend->keyed == QStringList({"off", "mode:USB", "mode:RTTY"}),
              o.backend->keyed.join(','));
        const bool early = o.model.transmit(45.45, false, o.error);
        o.model.abort();
        check("the next transmission does not repeat the reason, even ended before its key",
              early && o.ends == 2 && o.ended.isEmpty(), o.ended);
        const bool again = o.start();
        o.model.abort();
        check("nor once it was keyed", again && o.ended.isEmpty(), o.ended);
    }
    {
        // As CAT sets them: the radio applies its own filter with the mode, so the one asked for goes last.
        Over o;
        const bool started = o.start();
        report(o, "TRANSMITTING");
        o.backend->keyed.clear();
        o.pane()->setMode(QStringLiteral("USB"));
        o.pane()->tuneAndRecenter(7.2);
        o.pane()->setFilterWidth(100, 2800);
        const bool held = o.backend->keyed == QStringList{"off"};
        report(o, "READY");
        // The refresh: a status sent before the tune has put the old frequency on the slice.
        check("mode, frequency and filter wait together, in order, and the slice is read back once",
              started && held && o.backend->keyed
                  == QStringList({"off", "mode:USB", "tune:7200000", "filter:100:2800", "refresh"}),
              o.backend->keyed.join(','));
        o.pane()->tuneAndRecenter(7.21);
        check("and nothing waits afterwards", o.backend->keyed.last() == QLatin1String("tune:7210000"),
              o.backend->keyed.join(','));
    }
    {
        // A bookmark recall also sets AGC, after the mode's own, and ends by asking for the slice's state.
        Over o;
        const bool started = o.start();
        report(o, "TRANSMITTING");
        o.backend->keyed.clear();
        BandStackEntry entry;
        entry.frequencyMhz = 7.2;
        entry.mode = QStringLiteral("USB");
        entry.filterLow = 200;
        entry.filterHigh = 2600;
        entry.agcMode = QStringLiteral("slow");
        entry.agcThreshold = o.pane()->agcThreshold();
        o.radio.recallBandStack(o.pane(), entry, [](SliceModel* s, double mhz) { s->tuneAndRecenter(mhz); });
        const bool held = o.backend->keyed == QStringList{"off"};
        report(o, "READY");
        const QStringList sent = o.backend->keyed;
        check("a bookmark recall waits as a whole, then goes out as without RTTY",
              started && held && sent.mid(0, 4) == QStringList({"off", "mode:USB", "tune:7200000", "filter:200:2600"})
                  && sent.indexOf(QStringLiteral("agc:slow:%1").arg(entry.agcThreshold)) > 3
                  && sent.last() == QLatin1String("refresh"),
              sent.join(','));
        check("and says why RTTY ended", o.ended == QLatin1String("The transmit slice changed to USB."), o.ended);
    }
    {
        Over o;
        const bool started = o.start();
        report(o, "TRANSMITTING");
        o.backend->keyed.clear();
        o.radio.slice(1)->setTxSlice(true);
        const bool held = !o.backend->keyed.contains("tx:1:1");
        check("a radio that never reports receive gets the change all the same",
              started && held && waitFor([&o] { return o.backend->keyed.contains("tx:1:1"); }, 2500),
              o.backend->keyed.join(','));
    }
    {
        Over o;
        const bool started = o.start();
        report(o, "TRANSMITTING");
        o.pane()->setMode(QStringLiteral("LSB"));
        o.backend->keyed.clear();
        o.radio.disconnectFromRadio();
        wait(1700);
        check("a change still waiting when the session ends is dropped",
              started && !o.backend->keyed.contains("mode:LSB"), o.backend->keyed.join(','));
    }
    {
        FlexFixture f;
        const auto mox = f.radio.registerTxProducer();
        (void)f.radio.requestProducerPttOn(mox.request(), Source::Mox);
        Access::interlock(f.radio, "TRANSMITTING", "SW", RecordingBackend::kClient);
        f.backend->keyed.clear();
        f.radio.slice(1)->setTxSlice(true);
        f.pane()->setMode(QStringLiteral("USB"));
        check("without RTTY nothing waits and nothing is stopped",
              f.backend->keyed == QStringList({"tx:1:1", "mode:USB"})
                  && f.radio.transmitModel().isTransmitting(), f.backend->keyed.join(','));
    }
}

// What reaches the radio: its level is the drive, and the tone it rests on is mark.
void theSignalFollowsTheSettings()
{
    struct Row { const char* name; bool reverse; int driveDbFs; double markHz, spaceHz; };
    const Row rows[] = {
        {"REV off at the default drive", false, RttyTxConfig::kDefaultDriveDbFs, 2125, 2295},
        {"REV on at -20 dBFS", true, -20, 2295, 2125},
    };
    for (const Row& row : rows) {
        Over o;
        Access::identify(o.radio, QStringLiteral("signal-test"));
        std::vector<float> left;
        const auto output = std::make_shared<AetherSDR::FlexTxAudio>(std::make_shared<AetherSDR::ReceiveDataEpoch>(), nullptr);
        o.audio.setTxAudioSession({output, {}});
        QObject::connect(output.get(), &FlexTxAudio::packetReady, &o.model, [&left](const QByteArray& packet) {
            const QByteArray pcm = packet.right(128 * 2 * int(sizeof(float)));
            for (int i = 0; i + 8 <= pcm.size(); i += 8) { left.push_back(qFromBigEndian<float>(pcm.constData() + i)); }
        });
        o.audio.setTransmitting(true);
        RttyTxConfig config;
        config.driveDbFs = row.driveDbFs;
        const bool started = o.model.setConfig(config) && o.model.transmit(45.45, row.reverse, o.error)
            && waitFor([&left] { return left.size() >= RttyTxStream::kSampleRate; });
        o.model.abort();
        flush();
        double peak = 0;
        const auto power = [&left](double hz) {
            std::complex<double> sum;
            for (size_t n = 0; n < left.size(); ++n) {
                sum += double(left[n]) * std::polar(1.0, -2 * std::numbers::pi * hz * double(n) / RttyTxStream::kSampleRate);
            }
            return std::norm(sum);
        };
        for (float v : left) { peak = std::max(peak, std::abs(double(v))); }
        const double peakDb = 20 * std::log10(std::max(peak, 1e-9));
        check(qPrintable(QStringLiteral("%1: the level").arg(row.name)),
              started && std::abs(peakDb - row.driveDbFs) < 0.5, QStringLiteral("%1 dBFS").arg(peakDb));
        check(qPrintable(QStringLiteral("%1: idles on mark").arg(row.name)),
              started && power(row.markHz) > 4 * power(row.spaceHz), o.error);
    }
}

// The first transmission may have to ask the radio for the DAX TX stream.
void waitsForTheStream()
{
    Over o(false);
    const bool micBefore = !o.audio.isDaxTxMode();
    o.model.append(QStringLiteral("RYRYRYRYRYRYRYRYRYRY"));
    const bool asked = o.model.transmit(45.45, false, o.error);
    wait(400);
    check("without a stream TX waits, not keyed", asked && o.model.isTransmitting() && o.model.isStarting()
          && !o.keyed() && !o.backend->keyed.contains("on"), o.error);
    Access::daxStream(o.radio, RecordingBackend::kClient, true);
    check("and keys once the radio has made it",
          waitFor([&o] { return o.keyed() && !o.model.isStarting(); }) && o.audio.isDaxTxMode(), o.error);
    o.model.abort();
    flush();
    check("the microphone is off the air for as long as RTTY is on it", micBefore && !o.audio.isDaxTxMode());
}

// A mapped key or MIDI control starts the over on its own request.
void theOverBelongsToItsControl()
{
    Over o;
    QObject device;
    const auto controller = TxController::forNativeDevice(&o.radio, &device);
    const auto scope = TxController::captureInputScope(controller, controller->captureRawInput());
    const TxController::Input press = scope->capture(Activity::Rtty);
    const TxCoordinator::Request request = press.request();
    o.model.append(QStringLiteral("RYRYRYRYRYRYRYRYRYRY"));
    const bool keyed = o.model.transmit(45.45, false, o.error, &request) && waitFor([&o] { return o.keyed(); });
    controller->discardDeviceInputs();
    controller->cleanupDeviceInputs();
    flush();
    check("closing the device whose control started the over ends it",
          keyed && !o.keyed() && !o.model.isTransmitting() && !o.model.pending().isEmpty(), o.error);

    // Aborted before the key: the control keeps no request that would hold the DAX TX stream selection.
    Over early;
    const auto pad = std::make_shared<TxController>(&early.radio, Source::Mox);
    const TxCoordinator::Request tap = pad->capture(Activity::Rtty).request();
    early.model.append(QStringLiteral("RY"));
    const QString before = early.radio.daxTxOwnershipUnavailableReason(false);
    const bool asked = early.model.transmit(45.45, false, early.error, &tap);
    const QString during = early.radio.daxTxOwnershipUnavailableReason(false);
    early.model.abort();
    flush();
    const QString after = early.radio.daxTxOwnershipUnavailableReason(false);
    check("a start from a control, aborted before the key, hands its request back",
          asked && !early.backend->keyed.contains("on") && during != before && after == before && !tap.valid(), after);
}

} // namespace

// The pane shows its transmit line only where the radio can transmit RTTY, and
// follows a swap between a Flex and another family.
void theLineFollowsTheRadio()
{
    FlexFixture f;
    RttyTxModel model{f.radio, &f.audio};
    int changes = 0;
    QObject::connect(&model, &RttyTxModel::availabilityChanged, &model, [&changes] { ++changes; });
    check("a Flex transmits RTTY, with the pane closed too", model.transmitSupported());

    struct Family { const char* name; bool transmit, dax, host, seam; };
    const Family families[] = {
        {"an HL2", true, false, true, false},
        {"an Icom", true, false, false, true},
        {"a receive-only radio", false, false, false, false},
    };
    for (const Family& family : families) {
        f.backend->caps.canTransmit = family.transmit;
        f.backend->caps.hasDaxStreams = family.dax;
        f.backend->caps.hostModulates = family.host;
        f.backend->caps.takesTxAudioOverSeam = family.seam;
        changes = 0;
        emit f.radio.capabilitiesChanged(true, f.backend->caps);
        check(qPrintable(QStringLiteral("swapped to %1: told, and no RTTY transmit").arg(family.name)),
              changes > 0 && !model.transmitSupported());
    }
    f.backend->caps.canTransmit = true;
    f.backend->caps.hasDaxStreams = true;
    f.backend->caps.hostModulates = false;
    f.backend->caps.takesTxAudioOverSeam = false;
    changes = 0;
    emit f.radio.capabilitiesChanged(true, f.backend->caps);
    check("swapped back to a Flex: told, and RTTY transmit again", changes > 0 && model.transmitSupported());
    f.backend->connected = false;
    check("no RTTY transmit with no radio", !model.transmitSupported());
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestSettingsProfile profile(QStringLiteral("rtty_transmit_test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    activityBasics();
    anotherSourceEndsTheOver();
    aRefusedControlEndsItToo();
    moxOffEndsTheOver();
    rttyWaitsItsTurn();
    remoteClientCannotInterrupt();
    stopsAndTimeout();
    teardownUnkeys();
    routeRefusals();
    theLineFollowsTheRadio();
    slicesAreCheckedAgainAtTheKey();
    everythingThatUnkeys();
    idleLimitUnkeys();
    hostTimeoutReleases();
    stopSendAndTxAgain();
    tonesFollowTheReceiver();
    radioPttInput();
    theTransmitSliceChangesOnlyInReceive();
    theSignalFollowsTheSettings();
    waitsForTheStream();
    theOverBelongsToItsControl();
    std::printf("\n%s (%d failed)\n", g_failed ? "FAILED" : "PASSED", g_failed);
    return g_failed ? 1 : 0;
}
