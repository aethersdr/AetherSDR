// Socket-free coverage for the Icom PTT seam contract (#5311):
//
//   * setKeying() is COMMAND INTENT. It never publishes transmitChanged on its
//     own; only a decoded CI-V `1C 00` readback moves the published state.
//   * A readback that contradicts a pending UNKEY request is republished even
//     though the backend's own keyed flag did not change — the operator must
//     see a transmitter the radio says is still on the air (Constitution VI).
//   * A readback that contradicts a pending KEY-ON request inside its bounded
//     window is suppressed (RFC #4983's captured FT8 teardown).
//   * The transmit-audio gate follows commanded intent inside that window and
//     radio truth outside it, so voice/DAX/TUNE audio is not head-clipped
//     while the radio completes its PTT transition.
//   * A client unkey clears the derived IC-9700 forward power immediately —
//     zeroing a derived wattage is not an on-air claim.
//
// Frames are injected through the same test seam icom_power_derivation_test
// uses. The worker test opens three in-memory streams with no UDP peer.
#include "core/backends/icom/IcomCivBackend.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>
#include <QPointer>
#include <QThread>

#include <algorithm>

#include <cstdint>
#include <iostream>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::icom;

namespace AetherSDR::icom {

struct WorkerCapture {
    std::vector<IcomStream::Role> roles;
    std::vector<std::vector<std::uint8_t>> serial;
    bool onWorker = true;
};

struct IcomStreamTestAccess {
    static void open(IcomStream& stream, IcomStream::Role role,
                     const std::shared_ptr<WorkerCapture>& capture)
    {
        capture->roles.push_back(role);
        capture->onWorker &= QThread::currentThread() == stream.thread()
            && stream.thread() != QCoreApplication::instance()->thread();
        stream.m_config.role = role;
        stream.m_testWriter = [role, capture](std::span<const std::uint8_t> packet) {
            if (role == IcomStream::Role::Serial) {
                capture->onWorker &= QThread::currentThread() != QCoreApplication::instance()->thread();
                capture->serial.emplace_back(packet.begin(), packet.end());
            }
        };
        stream.m_localSid = 0x11112222;
        stream.m_remoteSid = 0x33334444;
        stream.m_gotRemoteSid = true;
        stream.m_ready = true;
        stream.m_linkHealthy = true;
        stream.m_activityClock.start();
        stream.m_lastAcceptedRxAtMs = 0;
    }
};

struct IcomCivBackendTestAccess {
    static IcomSession* startWorker(IcomCivBackend& backend,
                                    const std::shared_ptr<WorkerCapture>& capture,
                                    bool invalidTiming = false)
    {
        auto session = std::make_unique<IcomSession>();
        session->m_openStream = [capture](IcomStream& stream, const IcomStream::Config& cfg) {
            IcomStreamTestAccess::open(stream, cfg.role, capture);
            return true;
        };
        IcomSession::Params params;
        params.enableTx = false;
        if (invalidTiming) { params.tokenRenewalMs = 0; }
        backend.m_civReported = backend.m_civModelId = params.civAddress;
        backend.startSession(params, backend.m_sessionGeneration, std::move(session));
        return backend.m_session.get();
    }

    static void prepareGeneration(IcomCivBackend& backend, std::uint64_t generation)
    {
        backend.m_connected = true;
        backend.m_sessionGeneration = generation;
    }

    static void selectModel(IcomCivBackend& backend, const IcomModel& model)
    {
        backend.m_model = &model;
        backend.m_frequencyHz = 144'000'000ULL;
    }

    static void deliver(IcomCivBackend& backend, const CivFrame& frame,
                        std::uint64_t generation)
    {
        backend.onCivFrame(frame, generation);
    }

    static bool keyed(const IcomCivBackend& backend) { return backend.m_keyed; }

    static bool pendingIntent(const IcomCivBackend& backend)
    {
        return backend.m_pendingPttIntent.has_value();
    }

    static void expirePendingIntentWindow(IcomCivBackend& backend)
    {
        backend.m_pendingPttUntilMs = 0;
    }

    static bool audioGateOpen(const IcomCivBackend& backend)
    {
        return backend.txAudioGateOpen();
    }

    static void attachSession(IcomCivBackend& backend, std::uint8_t address)
    {
        backend.m_session = std::make_unique<IcomSession>();
        backend.m_session->setCivAddress(address);
        backend.m_civReported = address;
        backend.m_civModelId = address;
    }

    static void queueTxMeterRead(IcomCivBackend& backend, std::uint8_t sub)
    {
        const auto frame = cmdReadMeter(backend.m_session->civAddress(), sub);
        backend.queueRead(frame, backend.semanticKey(frame),
                          IcomCivScheduler::Priority::ActiveMeter);
    }

    static void pumpAt(IcomCivBackend& backend, qint64 atMs)
    {
        backend.pumpCiv(atMs);
    }

    static std::size_t inFlightCount(const IcomCivBackend& backend)
    {
        return backend.m_civScheduler.stats().inFlightCount;
    }

    static std::string inFlightKey(const IcomCivBackend& backend)
    {
        return backend.m_civScheduler.stats().inFlightKey;
    }

    static qint64 now(const IcomCivBackend& backend) { return backend.nowMs(); }

    static void clearSchedulerForTxPipeline(IcomCivBackend& backend)
    {
        (void)backend.m_civScheduler.reset();
        backend.m_civScheduler.setTxActive(true);
        backend.updateReadPipelineWidth();
    }
};

} // namespace AetherSDR::icom

namespace {

int failures = 0;

void check(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

CivFrame pttReadback(std::uint8_t from, bool keyed)
{
    CivFrame frame;
    frame.to = kControllerAddress;
    frame.from = from;
    frame.cmd = cmd::kControl;
    frame.hasSub = true;
    frame.sub = control::kPtt;
    frame.data = {static_cast<std::uint8_t>(keyed ? 0x01 : 0x00)};
    return frame;
}

void testStartedWorkerUnkeysBeforeClose()
{
    using Access = IcomCivBackendTestAccess;
    const auto* model = modelForId(0xA4);
    if (!model) { check(false, "worker fixture resolves IC-705"); return; }
    auto capture = std::make_shared<WorkerCapture>();
    int errors = 0, disconnected = 0;
    bool ownerThread = false;
    IcomCivBackend backend;
    Access::prepareGeneration(backend, 1);
    Access::selectModel(backend, *model);
    QObject::connect(&backend, &IRadioBackend::connectionError, &backend,
                     [&](const QString&) { ++errors; });
    QObject::connect(&backend, &IRadioBackend::disconnected, &backend, [&] { ++disconnected; });
    QObject::connect(&backend, &IRadioBackend::transmitChanged, &backend,
                     [&](const TransmitDelta& delta) {
        if (delta.mox.value_or(false)) { ownerThread = QThread::currentThread() == backend.thread(); }
    }, Qt::DirectConnection);
    QPointer<IcomSession> session = Access::startWorker(backend, capture);
    // A worker barrier means the queued start() has completed. Inject a
    // front-panel PTT report, never a key-on command.
    QMetaObject::invokeMethod(session, [raw = session.data()] {
        emit raw->civFrameReady(pttReadback(0xA4, true));
    }, Qt::BlockingQueuedConnection);
    QCoreApplication::processEvents();
    check(ownerThread && Access::keyed(backend), "worker PTT reaches the backend on its owner thread");
    QMetaObject::invokeMethod(session, [raw = session.data()] {
        emit raw->disconnected(QStringLiteral("retired worker"));
    }, Qt::BlockingQueuedConnection);
    backend.disconnectRadio();
    QCoreApplication::processEvents();
    check(disconnected == 1 && errors == 0, "retired worker cannot signal a second disconnect or error");
    check(session.isNull(), "disconnect drains and destroys the started worker session");
    if (session) { return; }
    using Role = IcomStream::Role;
    check(capture->onWorker && capture->roles == std::vector<Role>{Role::Serial, Role::Audio, Role::Control},
          "all three streams start on the worker and serial writes stay there");
    const auto& packets = capture->serial;
    const auto unkey = cmdSetPtt(0xA4, false);
    auto off = std::find_if(packets.begin(), packets.end(), [&](const auto& packet) {
        return packet.size() == kSerialPayloadOffset + unkey.size()
            && std::equal(unkey.begin(), unkey.end(), packet.begin() + kSerialPayloadOffset);
    });
    auto close = std::find_if(packets.begin(), packets.end(), [](const auto& packet) {
        return packet.size() == kLenOpenClose && packet[0x10] == 0xC0 && packet[0x15] == 0;
    });
    check(off < close && close != packets.end(), "emergency unkey reaches the writer before CI-V close");

    // Early validation failure must report its reason exactly once.
    session = Access::startWorker(backend, capture, true);
    QMetaObject::invokeMethod(session, [] {}, Qt::BlockingQueuedConnection);
    QCoreApplication::processEvents();
    check(errors == 1, "failed worker startup publishes one connection error");
    backend.disconnectRadio();
}

void testCommandIsIntentAndReadbackIsState()
{
    const IcomModel* ic705 = modelForId(0xA4);
    check(ic705 != nullptr, "PTT authority fixture resolves the IC-705");
    if (!ic705) {
        return;
    }

    TxTestAuthority authority;
    IcomCivBackend backend;
    IcomCivBackendTestAccess::prepareGeneration(backend, 1);
    IcomCivBackendTestAccess::selectModel(backend, *ic705);

    std::vector<bool> moxPublications;
    QObject::connect(&backend, &IRadioBackend::transmitChanged, &backend,
                     [&](const TransmitDelta& delta) {
        if (delta.mox) {
            moxPublications.push_back(*delta.mox);
        }
    });

    // ---- key-on: intent only -------------------------------------------
    backend.setKeying(true, authority.operation);
    check(moxPublications.empty(),
          "setKeying(true) publishes no transmit edge on its own");
    check(!IcomCivBackendTestAccess::keyed(backend),
          "setKeying(true) does not move the backend's keyed state");
    check(IcomCivBackendTestAccess::pendingIntent(backend),
          "setKeying(true) records a pending PTT intent");
    check(IcomCivBackendTestAccess::audioGateOpen(backend),
          "TX audio is admitted while a key-on intent is pending (no head-clip)");

    // A stale RX answer inside the window must not tear the transmission down.
    IcomCivBackendTestAccess::deliver(backend, pttReadback(0xA4, false), 1);
    check(moxPublications.empty(),
          "a contradictory PTT OFF inside the key-on window is suppressed");
    check(IcomCivBackendTestAccess::pendingIntent(backend),
          "the suppressed answer leaves the key-on intent pending");

    // The radio confirms. THIS is the edge AetherModem waits for.
    IcomCivBackendTestAccess::deliver(backend, pttReadback(0xA4, true), 1);
    check(moxPublications.size() == 1 && moxPublications.back(),
          "the decoded 1C 00 01 readback publishes the keyed edge");
    check(IcomCivBackendTestAccess::keyed(backend),
          "the readback moves the backend's keyed state");
    check(!IcomCivBackendTestAccess::pendingIntent(backend),
          "a confirming readback retires the pending intent");
    check(IcomCivBackendTestAccess::audioGateOpen(backend),
          "TX audio stays admitted once the radio reports keyed");

    // An unchanged keyed answer from the 250 ms poll is confirmation, not a
    // new edge — consumers must not see a 4 Hz stream of "now transmitting".
    // (keyingStateConfirmed itself is scheduler-correlated — it fires only for
    // a readback matched to a read the scheduler issued — so an injected frame
    // cannot observe it here; icom_civ_scheduler_test owns that correlation.)
    IcomCivBackendTestAccess::deliver(backend, pttReadback(0xA4, true), 1);
    check(moxPublications.size() == 1,
          "an unchanged keyed poll answer republishes nothing");

    // ---- unkey: intent only, but the contradiction is never swallowed ----
    backend.setKeying(false, authority.operation);
    check(moxPublications.size() == 1,
          "setKeying(false) publishes no transmit edge on its own");
    check(IcomCivBackendTestAccess::keyed(backend),
          "setKeying(false) leaves the published state keyed until the radio answers");
    check(!IcomCivBackendTestAccess::audioGateOpen(backend),
          "TX audio is gated off as soon as an unkey is commanded");

    IcomCivBackendTestAccess::expirePendingIntentWindow(backend);
    check(IcomCivBackendTestAccess::pendingIntent(backend)
              && !IcomCivBackendTestAccess::audioGateOpen(backend),
          "an unanswered unkey keeps TX audio gated after its fast-poll window");

    // The radio insists it is still transmitting — a lost, refused, or
    // front-panel-overridden unkey. The backend's own flag did not change, so
    // the change-gated path would have gone silent; the contradiction must be
    // republished so RadioModel's optimistic RX presentation is corrected.
    IcomCivBackendTestAccess::deliver(backend, pttReadback(0xA4, true), 1);
    check(moxPublications.size() == 2 && moxPublications.back(),
          "a radio reporting KEYED after an unkey request is republished, "
          "not suppressed by the change gate");
    check(!IcomCivBackendTestAccess::pendingIntent(backend),
          "the contradicting readback retires the unkey intent");
    check(IcomCivBackendTestAccess::audioGateOpen(backend),
          "with no intent pending the audio gate follows radio truth (still keyed)");

    // An obedient radio then unkeys normally.
    IcomCivBackendTestAccess::deliver(backend, pttReadback(0xA4, false), 1);
    check(moxPublications.size() == 3 && !moxPublications.back(),
          "the decoded 1C 00 00 readback publishes the unkeyed edge");
    check(!IcomCivBackendTestAccess::keyed(backend),
          "the readback clears the backend's keyed state");
    check(!IcomCivBackendTestAccess::audioGateOpen(backend),
          "TX audio is gated off once the radio reports RX");

    // ---- the key-on window is BOUNDED -----------------------------------
    backend.setKeying(true, authority.operation);
    check(IcomCivBackendTestAccess::audioGateOpen(backend),
          "a fresh key-on intent admits TX audio again");
    IcomCivBackendTestAccess::expirePendingIntentWindow(backend);
    check(!IcomCivBackendTestAccess::audioGateOpen(backend),
          "an expired key-on window stops admitting audio to an unkeyed radio");
    IcomCivBackendTestAccess::deliver(backend, pttReadback(0xA4, false), 1);
    check(moxPublications.size() == 3,
          "an unconfirmed key-on publishes nothing when the radio still says RX");
    check(!IcomCivBackendTestAccess::pendingIntent(backend),
          "the expired window lets radio truth retire the intent");
}

void testClientUnkeyClearsDerivedForwardPower()
{
    const IcomModel* ic9700 = modelForId(0xA2);
    check(ic9700 != nullptr, "derived-power fixture resolves the IC-9700");
    if (!ic9700) {
        return;
    }

    TxTestAuthority authority;
    IcomCivBackend backend;
    IcomCivBackendTestAccess::prepareGeneration(backend, 1);
    IcomCivBackendTestAccess::selectModel(backend, *ic9700);

    std::vector<bool> moxPublications;
    QObject::connect(&backend, &IRadioBackend::transmitChanged, &backend,
                     [&](const TransmitDelta& delta) {
        if (delta.mox) {
            moxPublications.push_back(*delta.mox);
        }
    });
    bool forwardPowerCleared = false;
    QObject::connect(&backend, &IRadioBackend::meterUpdate, &backend,
                     [&](const QString& name, double value) {
        if (name == QStringLiteral("TX:FWDPWR") && value == 0.0) {
            forwardPowerCleared = true;
        }
    });

    IcomCivBackendTestAccess::deliver(backend, pttReadback(0xA2, true), 1);
    check(moxPublications.size() == 1 && moxPublications.back(),
          "IC-9700 keyed readback publishes the keyed edge");

    forwardPowerCleared = false;
    backend.setKeying(false, authority.operation);
    check(forwardPowerCleared,
          "client-requested Icom unkey immediately clears derived forward power");
    check(moxPublications.size() == 1,
          "clearing the derived wattage does not publish an optimistic RX edge");
}

void testEmergencyUnkeyPreemptsThreeInFlightTxMeters()
{
    const IcomModel* ic705 = modelForId(0xA4);
    check(ic705 != nullptr, "unkey preemption fixture resolves IC-705");
    if (!ic705) {
        return;
    }

    TxTestAuthority authority;
    IcomCivBackend backend;
    backend.setTransmitContext(authority.context);
    IcomCivBackendTestAccess::prepareGeneration(backend, 1);
    IcomCivBackendTestAccess::selectModel(backend, *ic705);
    IcomCivBackendTestAccess::attachSession(backend, 0xA4);
    backend.setMeterVisible(MeterId::Power, true);
    backend.setMeterVisible(MeterId::Swr, true);
    backend.setMeterVisible(MeterId::Alc, true);

    IcomCivBackendTestAccess::deliver(backend, pttReadback(0xA4, true), 1);
    IcomCivBackendTestAccess::clearSchedulerForTxPipeline(backend);

    // Put all 3 TX triplet meter reads in flight at +0, +12, +24 ms.
    const qint64 t0 = std::max<qint64>(1000, IcomCivBackendTestAccess::now(backend) + 100);
    IcomCivBackendTestAccess::queueTxMeterRead(backend, meter::kPower);
    IcomCivBackendTestAccess::queueTxMeterRead(backend, meter::kSwr);
    IcomCivBackendTestAccess::queueTxMeterRead(backend, meter::kAlc);
    IcomCivBackendTestAccess::pumpAt(backend, t0);
    IcomCivBackendTestAccess::pumpAt(backend, t0 + 12);
    IcomCivBackendTestAccess::pumpAt(backend, t0 + 24);
    check(IcomCivBackendTestAccess::inFlightCount(backend) == 3,
          "all 3 TX meter reads are concurrently in flight before unkey");

    // Stage one Po reading into the pending triplet, then unkey immediately.
    CivFrame po;
    po.to = kControllerAddress;
    po.from = 0xA4;
    po.cmd = cmd::kMeter;
    po.hasSub = true;
    po.sub = meter::kPower;
    po.data = {0x01, 0x43};
    IcomCivBackendTestAccess::deliver(backend, po, 1);

    bool zeroed = false;
    bool leakedNonZeroTxPower = false;
    int batchCount = 0;
    QObject::connect(&backend, &IRadioBackend::meterUpdate, &backend,
                     [&](const QString& name, double value) {
        if (name == QStringLiteral("TX:FWDPWR") && value == 0.0) {
            zeroed = true;
        } else if (name == QStringLiteral("TX:FWDPWR") && value > 0.0) {
            leakedNonZeroTxPower = true;
        }
    });
    QObject::connect(&backend, &IRadioBackend::receiveMetersReady, &backend,
                     [&](const ReceiveMeterBatch&) { ++batchCount; });

    backend.setKeying(false, authority.operation);
    check(IcomCivBackendTestAccess::inFlightCount(backend) == 1
              && IcomCivBackendTestAccess::inFlightKey(backend) == "ptt",
          "Emergency 1C 00 00 unkey immediately preempts in-flight TX meter pipeline");
    check(zeroed && batchCount == 0,
          "Emergency unkey discards staged TX triplet and zeros TX:FWDPWR");

    // Late in-flight Po/SWR/ALC replies arriving both before AND after 1C 00 00
    // confirmation must not leak non-zero TX:FWDPWR or receiveMetersReady batches.
    CivFrame swr = po;
    swr.sub = meter::kSwr;
    swr.data = {0x00, 0x48};
    CivFrame alc = po;
    alc.sub = meter::kAlc;
    alc.data = {0x00, 0x60};
    IcomCivBackendTestAccess::deliver(backend, po, 1);
    IcomCivBackendTestAccess::deliver(backend, pttReadback(0xA4, false), 1);
    IcomCivBackendTestAccess::deliver(backend, po, 1);
    IcomCivBackendTestAccess::deliver(backend, swr, 1);
    IcomCivBackendTestAccess::deliver(backend, alc, 1);
    check(!leakedNonZeroTxPower && batchCount == 0,
          "late displaced TX triplet replies after 1C 00 00 emit neither TX:FWDPWR nor batch");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testStartedWorkerUnkeysBeforeClose();
    testCommandIsIntentAndReadbackIsState();
    testClientUnkeyClearsDerivedForwardPower();
    testEmergencyUnkeyPreemptsThreeInFlightTxMeters();
    if (failures == 0) {
        std::cout << "icom_ptt_authority_test: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
