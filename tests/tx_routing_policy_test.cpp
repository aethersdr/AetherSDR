// Inject typed observations and retain ownership completions. No transport is opened.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/TxCoordinator.h"
#include "core/backends/AudioControlRequest.h"
#include "core/backends/ConnectionSession.h"
#include "core/backends/DaxTxStream.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/InterlockStatusDelta.h"
#include "core/backends/RadioControlTypes.h"
#include "core/backends/SliceDelta.h"
#include "core/backends/TransmitDelta.h"
#include "models/DaxIqModel.h"
#include "models/RadioModel.h"
#include "models/TransmitModel.h"

#include <QCoreApplication>
#include <QStringList>

#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace AetherSDR {
class TxTimeoutTestAccess {
public:
    static void interlock(RadioModel& radio, quint32 owner, const QString& state = {})
    {
        InterlockStatusDelta delta;
        delta.txClientHandle = owner;
        if (!state.isEmpty()) { delta.state = state; }
        radio.applyInterlockStatus(delta);
    }
    static IRadioBackend::TxRoutingPolicy policy(const RadioModel& radio)
    {
        return radio.m_backend->txRoutingPolicy();
    }
    static void command(RadioModel& radio, bool on) { radio.publishCommandedBackendTransmitEdge(on); }
    static bool armed(const RadioModel& radio) { return radio.m_txTimeout.armed(); }
    static void clock(RadioModel& radio, qint64& now)
    {
        radio.m_txTimeout.setClock([&now] { return now; });
    }
    static void tick(RadioModel& radio) { radio.onTxTimeoutTick(); }
    static void stream(RadioModel& radio, const DaxTxStreamDelta& delta) { radio.observeDaxTxStream(delta); }
    static void expire(RadioModel& radio)
    {
        if (radio.m_daxTxOwnershipIntent) {
            radio.expireDaxTxOwnership(radio.m_daxTxOwnershipIntent->ticket);
        }
    }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {
using Access = TxTimeoutTestAccess;
using Policy = IRadioBackend::TxRoutingPolicy;
constexpr quint32 kClient = 42;
constexpr quint32 kOther = 43;
int failures = 0;

void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL %s\n", what);
        ++failures;
    }
}

class Backend final : public IRadioBackend {
public:
    Policy policy;
    RadioCapabilities caps;
    quint32 client{kClient};
    bool connected{true};
    int keys{0};
    std::function<void()> onUnkey;
    AudioStreamCompletion created;
    ReceiveDispatch requestAudioStream(const AudioStreamRequest& input,
                                       const AudioStreamCompletion& done) override
    {
        if (input.kind != AudioStreamKind::DaxTransmit || input.action != AudioStreamAction::Create) {
            return ReceiveDispatch::Unsupported;
        }
        created = done;
        return ReceiveDispatch::Dispatched;
    }
    std::vector<DaxTxOwnershipRequest> selections;
    std::vector<DaxTxOwnershipCompletion> replies;

    TxRoutingPolicy txRoutingPolicy() const override { return policy; }
    RadioCapabilities capabilities() const override { return caps; }
    std::optional<ConnectionSession> connectionSession() const override
    {
        ConnectionSession session;
        session.clientHandle = client;
        return session;
    }
    ReceiveDispatch requestDaxTxOwnership(const DaxTxOwnershipRequest& request,
                                          DaxTxOwnershipCompletion done) override
    {
        selections.push_back(request);
        replies.push_back(std::move(done));
        return ReceiveDispatch::Dispatched;
    }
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
        if (on) { ++keys; }
        else if (onUnkey) { std::exchange(onUnkey, {})(); }
    }
    QString sendCwText(const QString&, const TxCoordinator::Operation&,
                       const TxCoordinator::Completion&) override { return {}; }
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

struct Fixture {
    RadioModel radio;
    Backend* backend;
    TxCoordinator::Producer producer;
    TxCoordinator::Request request;

    explicit Fixture(const QString& family = QStringLiteral("sim"))
    {
        auto owned = std::make_unique<Backend>();
        backend = owned.get();
        backend->caps.canTransmit = true;
        radio.setBackendForTest(std::move(owned), family);
        producer = radio.registerTxProducer();
        request = producer.request();
    }

    void dax(bool active)
    {
        backend->caps.hasDaxStreams = true;
        backend->caps.audioStreamControl.emplace().kinds.insert(AudioStreamKind::DaxTransmit);
        backend->policy.daxSelection = Policy::DaxSelection::ClientStream;
        stream(active);
    }

    void stream(bool active, bool removed = false)
    {
        DaxTxStreamDelta delta;
        delta.streamId = 99;
        delta.clientHandle = kClient;
        delta.tx = active;
        delta.removed = removed;
        Access::stream(radio, delta);
    }

    void reply(bool accepted)
    {
        if (backend->replies.empty()) {
            check(false, "selection has a completion");
            return;
        }
        const DaxTxOwnershipCompletion done = backend->replies.front();
        done(accepted, {});
    }

    bool prepare() { return radio.prepareWsprTransmit(request); }
    bool ready() const { return radio.hasWsprTxStream(); }
    void release() { radio.releaseWsprTransmit(request); }
    bool held() const { return radio.transmitDaxHeldBy(RadioModel::DaxTxFlagHolder::Wspr); }
};

void stateSources()
{
    RadioModel flex;
    const Policy declared = Access::policy(flex);
    check(declared.stateSource == Policy::StateSource::Interlock
              && declared.timeoutScope == Policy::TimeoutScope::LocalClient
              && declared.daxSelection == Policy::DaxSelection::ClientStream, "real Flex declaration");
    Fixture f(QStringLiteral("flex"));
    Access::command(f.radio, true);
    check(f.radio.isRadioTransmitting(), "default command fallback even with a misleading family name");
    Access::command(f.radio, false);
    f.backend->caps.hasRadioPttReadback = true;
    Access::command(f.radio, true);
    check(!f.radio.isRadioTransmitting(), "readback waits for the radio");
    TransmitDelta delta;
    delta.mox = true;
    f.radio.applyBackendTransmitDeltaForTest(delta);
    check(f.radio.isRadioTransmitting(), "backend MOX confirms readback");
    f.backend->caps.hasRadioPttReadback = false;
    f.backend->caps.radioPttObservation.emplace();
    f.radio.applyBackendTransmitDeltaForTest(delta);
    Access::command(f.radio, false);
    check(f.radio.isRadioTransmitting(), "releasing the host leaves observed PTT down");
    delta.mox = false;
    f.radio.applyBackendTransmitDeltaForTest(delta);
    check(!f.radio.isRadioTransmitting(), "hardware release ends the interval");

    Fixture observed;
    observed.backend->policy.stateSource = Policy::StateSource::Interlock;
    int edges = 0;
    QObject::connect(&observed.radio, &RadioModel::radioTransmittingChanged, &observed.radio,
                     [&](bool) { ++edges; });
    Access::command(observed.radio, true);
    delta.mox = true;
    delta.micLevel = 37;
    observed.radio.applyBackendTransmitDeltaForTest(delta);
    check(edges == 0 && observed.radio.transmitModel().micLevel() == 37,
          "interlock ignores command and MOX edges but keeps other fields");
    Access::interlock(observed.radio, kOther, QStringLiteral("TRANSMITTING"));
    delta.mox = false;
    observed.radio.applyBackendTransmitDeltaForTest(delta);
    Access::command(observed.radio, false);
    check(edges == 1 && observed.radio.isRadioTransmitting() && Access::armed(observed.radio),
          "foreign interlock remains visible and all-client timeout is independent");
}

void handoff()
{
    qint64 now = 0;
    Fixture f;
    f.backend->policy.timeoutScope = Policy::TimeoutScope::LocalClient;
    f.backend->policy.stateSource = Policy::StateSource::Interlock;
    Access::clock(f.radio, now);
    int edges = 0;
    QObject::connect(&f.radio, &RadioModel::radioTransmittingChanged, &f.radio, [&](bool) { ++edges; });
    Access::interlock(f.radio, kOther, QStringLiteral("TRANSMITTING"));
    check(!Access::armed(f.radio) && f.radio.isRadioTransmitting(), "foreign owner is visible but untimed");
    now = 200'000;
    Access::interlock(f.radio, kClient);
    check(Access::armed(f.radio) && edges == 1, "owner change starts local timing without a radio edge");
    now += 179'999;
    Access::interlock(f.radio, kClient);
    Access::tick(f.radio);
    check(Access::armed(f.radio), "local interval begins at handoff");
    const quint64 stops = f.radio.transmitStopCount();
    now += 1;
    Access::tick(f.radio);
    check(f.radio.transmitStopCount() == stops + 1 && f.backend->keys == 0,
          "repeat did not renew the deadline or key");
    check(f.radio.txTimeoutLatched(), "interlock still reports TX after the stop request");
    Access::interlock(f.radio, kOther);
    check(f.radio.txTimeoutLatched(), "handoff alone is not release evidence");
    Access::interlock(f.radio, kOther, QStringLiteral("RECEIVE"));
    check(!f.radio.txTimeoutLatched(), "actual idle releases the latch");
}

void handoffDuringStop()
{
    qint64 now = 0;
    Fixture f;
    f.backend->policy.timeoutScope = Policy::TimeoutScope::LocalClient;
    f.backend->policy.stateSource = Policy::StateSource::Interlock;
    Access::clock(f.radio, now);
    Access::interlock(f.radio, kClient, QStringLiteral("TRANSMITTING"));
    int latches = 0;
    int expiries = 0;
    QObject::connect(&f.radio, &RadioModel::txTimeoutLatchChanged, &f.radio, [&](bool on) { latches += on; });
    QObject::connect(&f.radio, &RadioModel::txTimeoutExpired, &f.radio, [&] { ++expiries; });
    f.backend->onUnkey = [&] { Access::interlock(f.radio, kOther); };
    now = 180'000;
    Access::tick(f.radio);
    check(f.radio.txTimeoutLatched() && latches == 1 && expiries == 0,
          "a handoff during the stop still announces the latch");
}

void routes()
{
    Fixture f;
    f.backend->caps.takesTxAudioOverSeam = true;
    f.backend->caps.canTransmit = false;
    check(!f.prepare() && !f.ready(), "receive-only PCM cannot arm");
    f.backend->caps.canTransmit = true;
    check(f.prepare() && f.ready() && !f.held(), "PCM prepares without DAX");
    f.backend->caps.hasDaxStreams = true;
    check(!f.ready() && !f.prepare(), "a contradictory route cannot keep an armed PCM claim");
    f.backend->caps.hasDaxStreams = false;
    f.producer.discardInputs();
    check(!f.ready(), "cancelled PCM is unavailable before release");
    f.release();

    Fixture d;
    d.dax(true);
    check(!d.ready(), "another producer's selected stream is not WSPR readiness");
    const quint64 writes = d.radio.transmitModel().daxWrites();
    d.backend->policy.daxSelection = Policy::DaxSelection::Unsupported;
    check(!d.prepare(), "DAX stream support alone cannot select a client");
    d.backend->policy.daxSelection = Policy::DaxSelection::ClientStream;
    d.backend->caps.audioStreamControl.reset();
    check(!d.prepare(), "selection without DAX TX creation support is refused");
    d.backend->caps.audioStreamControl.emplace().kinds.insert(AudioStreamKind::DaxTransmit);
    d.backend->caps.hostModulates = true;
    check(!d.prepare(), "host modulation alone cannot override the DAX keying gate");
    d.backend->caps.hostModulates = false;
    d.backend->client = 0;
    check(!d.prepare(), "missing client identity cannot borrow DAX");
    d.backend->client = kClient;
    d.backend->connected = false;
    check(!d.prepare(), "DAX requires a live radio");
    d.backend->connected = true;
    check(!d.held() && d.radio.transmitModel().daxWrites() == writes, "no flag changes on refusal");
    check(d.prepare() && d.prepare() && d.ready(), "an already owned stream needs no selection");
    d.release();
    check(!d.ready() && !d.held() && d.radio.daxTxStreamReady() && d.backend->selections.empty(),
          "release preserves the operator's stream");
}

void creation()
{
    for (bool statusFirst : {false, true}) {
        Fixture f;
        f.dax(false);
        f.stream(false, true);
        f.radio.noteDaxTxInput(f.request);
        check(f.prepare() && !f.ready() && f.backend->created, "creation starts without a stream");
        const AudioStreamCompletion done = f.backend->created;
        if (!done) { continue; }
        if (statusFirst) { f.stream(true); }
        check(!f.ready(), "early status waits for creation to complete");
        done({{RadioControlReply::Kind::Accepted, 0, {}}, 99});
        if (!statusFirst) {
            check(!f.ready(), "a stream ID alone is not a live stream");
            f.stream(true);
        }
        check(f.ready() && f.backend->selections.empty(), "an active new stream needs no extra take");
        f.release();
    }
}

void selection()
{
    for (bool statusFirst : {true, false}) {
        Fixture f;
        f.dax(false);
        f.radio.noteDaxTxInput(f.request);
        check(f.prepare() && !f.ready() && f.held(), "preparation can wait for a selection");
        check(f.prepare() && f.backend->selections.size() == 1, "repeat does not duplicate selection");
        if (statusFirst) {
            f.stream(true);
            check(f.radio.daxTxStreamReady() && !f.ready(), "WSPR waits for the command response");
            f.reply(true);
        } else {
            f.reply(true);
            check(!f.ready(), "an accepted command still needs newer radio status");
            f.stream(true);
        }
        check(f.ready() && f.backend->keys == 0, "both confirmations complete without keying");
        f.release();
        check(!f.ready() && !f.held() && f.backend->selections.size() == 2
                  && !f.backend->selections.back().take, "only the borrowed selection is returned");
    }

    Fixture manual;
    manual.dax(false);
    SliceDelta slice;
    slice.frequency = 14.0956;
    slice.mode = QStringLiteral("DIGU");
    slice.txSlice = true;
    slice.panId = QStringLiteral("0x40000000");
    manual.radio.emitBackendSliceChangedForTest(0, slice);
    check(manual.radio.requestDaxTxOwnership(true), "operator starts a selection");
    const quint64 writes = manual.radio.transmitModel().daxWrites();
    check(!manual.prepare() && !manual.held() && manual.radio.transmitModel().daxWrites() == writes,
          "a beacon cannot join an operator's selection");
    manual.release();
    manual.reply(true);
    manual.stream(true);
    check(manual.radio.daxTxStreamReady() && manual.backend->selections.size() == 1,
          "the operator keeps the stream");

    Fixture cancelled;
    cancelled.dax(false);
    check(cancelled.prepare(), "selection before cancellation");
    cancelled.producer.discardInputs();
    cancelled.release();
    cancelled.reply(true);
    check(!cancelled.held() && !cancelled.ready() && !cancelled.backend->selections.empty()
              && !cancelled.backend->selections.front().guard.permits(), "cancellation revokes the queued take");

    for (bool expire : {false, true}) {
        Fixture f;
        f.dax(false);
        check(f.prepare(), "selection before refusal or timeout");
        if (expire) {
            Access::expire(f.radio);
            f.reply(true);
        } else {
            f.reply(false);
        }
        check(!f.request.valid() && !f.ready() && f.backend->selections.size() == 1,
              "an ended request is not retried");
        f.release();
        f.stream(true);
        check(!f.held() && !f.ready(), "late success never revives an ended request");
        check(f.backend->selections.size() == (expire ? 2u : 1u)
                  && f.backend->selections.back().take != expire,
              "a take applied after the time-out is handed back, a refused one is not");
    }

    // The radio answers the expired take with tx=0. The next selection is the operator's.
    Fixture settled;
    settled.dax(false);
    check(settled.prepare(), "selection before an unanswered take");
    Access::expire(settled.radio);
    settled.release();
    settled.stream(false);
    settled.stream(true);
    check(settled.backend->selections.size() == 1 && settled.radio.daxTxStreamReady(),
          "a fresh deselected report ends the beacon's claim");

    Fixture reused;
    reused.dax(false);
    check(reused.prepare(), "selection before the stream is replaced");
    Access::expire(reused.radio);
    reused.release();
    reused.stream(false, true);
    reused.stream(true);
    check(reused.backend->selections.size() == 1, "a reused stream ID is never handed back");

    for (bool confirmed : {true, false}) {
        Fixture f;
        f.dax(false);
        check(f.prepare(), "selection before a malformed report");
        if (confirmed) {
            f.reply(true);
            f.stream(true);
            check(f.ready(), "take confirmed before the malformed report");
        }
        DaxTxStreamDelta malformed;
        malformed.streamId = 99;
        malformed.clientHandle = kClient;
        malformed.invalidTx = true;
        Access::stream(f.radio, malformed);
        check(!f.ready() && !f.request.valid(), "a malformed report ends the beacon");
        f.release();
        check(f.backend->selections.size() == 1, "nothing is sent until the radio reports again");
        f.stream(true);
        check(f.backend->selections.size() == 2 && !f.backend->selections.back().take,
              "the beacon hands back its selection after a malformed report");
    }
}

void replacement()
{
    Fixture f;
    f.dax(false);
    f.radio.noteDaxTxInput(f.request);
    check(f.prepare(), "prepare before stream removal");
    f.stream(false, true);
    f.stream(true);
    f.reply(true);
    f.release();
    check(!f.ready() && f.radio.daxTxStreamReady() && f.backend->selections.size() == 1,
          "stale release cannot deselect a reused stream ID");

    Fixture g;
    g.dax(true);
    g.radio.noteDaxTxInput(g.request);
    check(g.prepare() && g.ready(), "ready before last channel check");
    g.stream(false);
    check(!g.ready() && !g.radio.requestProducerPttOn(g.request, TransmitModel::PttSource::Wspr)
              && g.backend->keys == 0, "stream loss at the last check blocks keying");
    g.release();

    for (const bool delayed : {false, true}) {
        Fixture renewed;
        renewed.dax(false);
        renewed.radio.noteDaxTxInput(renewed.request);
        check(renewed.prepare(), "prepare a borrowed stream before a new operator choice");
        renewed.reply(true);
        renewed.stream(true);
        check(renewed.ready(), "take is confirmed before ownership changes");
        if (delayed) {
            Access::interlock(renewed.radio, kClient, QStringLiteral("TRANSMITTING"));
            renewed.release();
        }
        renewed.stream(false);
        renewed.stream(true);
        if (delayed) {
            Access::interlock(renewed.radio, kClient, QStringLiteral("RECEIVE"));
        } else {
            renewed.release();
        }
        check(renewed.backend->selections.size() == 1 && renewed.radio.daxTxStreamReady(),
              "a later selection of the same stream supersedes WSPR cleanup");
    }

    Fixture operatorEdit;
    operatorEdit.dax(true);
    QObject::connect(&operatorEdit.radio.transmitModel(), &TransmitModel::micStateChanged, &operatorEdit.radio,
                     [&] {
        if (operatorEdit.radio.transmitModel().daxOn()) {
            operatorEdit.radio.transmitModel().setDax(true);
        }
    });
    check(operatorEdit.prepare(), "operator can reassert DAX while the beacon borrows it");
    const quint64 writes = operatorEdit.radio.transmitModel().daxWrites();
    operatorEdit.release();
    check(writes == 2 && operatorEdit.radio.transmitModel().daxWrites() == writes,
          "a nested operator edit supersedes the beacon's flag restore");

    Fixture h;
    h.dax(false);
    QObject::connect(&h.radio.transmitModel(), &TransmitModel::micStateChanged, &h.radio, [&] {
        h.producer.discardInputs();
    });
    check(!h.prepare() && !h.held() && !h.ready() && h.backend->selections.empty(),
          "synchronous cancellation during flag acquisition borrows no selection");
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("tx-routing-policy"));
    if (!profile.isValid()) { return 1; }
    DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    stateSources();
    handoff();
    handoffDuringStop();
    routes();
    creation();
    selection();
    replacement();
    return failures ? 1 : 0;
}
