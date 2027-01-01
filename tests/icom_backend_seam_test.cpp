// Socket-free IcomCivBackend seam policy. An unstarted IcomSession stands in
// for the transport: setters enqueue on the production CI-V scheduler, the
// dispatched frames are captured through the recording serial writer or the
// backend's trace, and radio replies enter onCivFrame directly.
#include "core/backends/RadioDelta.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/icom/IcomSession.h"
#include "core/backends/icom/IcomModels.h"
#include "core/backends/icom/IcomStream.h"
#include "core/backends/icom/IcomProtocol.h"
#include "core/backends/icom/IcomSettings.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "TxTestAuthority.h"
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/Resampler.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QObject>
#include <QEvent>
#include <QHostAddress>
#include <QHostInfo>
#include <QLoggingCategory>
#include <QObject>
#include <QPointer>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::icom;

namespace AetherSDR::icom {

struct IcomStreamTestAccess {
    using Frames = std::vector<std::vector<std::uint8_t>>;

    static IcomStream* ready(QObject* parent, Frames* frames = nullptr)
    {
        auto* stream = new IcomStream(parent);
        stream->m_testWriter = [frames](std::span<const std::uint8_t> packet) {
            const auto payload = serialPayload(packet);
            if (frames && !payload.empty()) {
                frames->emplace_back(payload.begin(), payload.end());
            }
        };
        stream->m_ready = true;
        return stream;
    }

    static void setMetrics(IcomStream& stream, int rttMs, int jitterMs)
    {
        QMutexLocker lock(&stream.m_countersMutex);
        stream.m_counters.rttMs = rttMs;
        stream.m_counters.jitterMs = jitterMs;
    }
};

struct IcomCivBackendTestAccess {
    static void prepare(IcomCivBackend& b, const char* modelName,
                        std::uint64_t generation = 1)
    {
        const IcomModel* model = modelForName(modelName);
        b.m_model = model ? model : modelForId(0xA4);
        b.m_session = std::make_unique<IcomSession>();
        b.m_session->setCivAddress(b.m_model->civAddress);
        b.m_civReported = b.m_model->civAddress;
        b.m_civModelId = b.m_model->civAddress;
        b.m_connected = true;
        b.m_sessionGeneration = generation;
        b.m_mode = CivMode::Usb;
        b.m_frequencyHz = 14'100'000;
    }
    static void ownStream(IcomCivBackend& b, IcomStreamTestAccess::Frames* frames = nullptr)
    {
        IcomSession& session = *b.m_session;
        session.m_control = IcomStreamTestAccess::ready(&session);
        session.m_serial = IcomStreamTestAccess::ready(&session, frames);
        session.m_advertisedCivAddress = b.m_model->civAddress;
        session.m_connected = session.m_authOk = session.m_haveRadioId = session.m_streamGranted = true;
    }
    static void deliver(IcomCivBackend& b, CivFrame frame, std::uint64_t generation = 1,
                        std::uint8_t destination = kControllerAddress)
    {
        frame.to = destination;
        frame.from = b.m_session->civAddress();
        b.onCivFrame(frame, generation);
    }
    static IcomSession* session(const IcomCivBackend& b) { return b.m_session.get(); }
    static void setPeer(IcomCivBackend& b, const QHostAddress& address)
    {
        b.m_session->m_params.host = address;
    }
    struct Resolver {
        QStringList names;
        std::vector<IcomCivBackend::HostReply> replies;
        std::vector<int> canceled;
    };
    static void injectResolver(IcomCivBackend& b, Resolver& resolver)
    {
        b.m_lookupHost = [&resolver](const QString& name, IcomCivBackend::HostReply reply) {
            resolver.names.append(name);
            resolver.replies.push_back(std::move(reply));
            return static_cast<int>(resolver.replies.size());
        };
        b.m_abortHostLookup = [&resolver](int id) { resolver.canceled.push_back(id); };
    }
    static void expectPttConfirmation(IcomCivBackend& b, bool keyed)
    {
        b.m_keyed = !keyed;
        b.m_pendingPttIntent = keyed;
        b.m_pendingPttUntilMs = b.nowMs() + 1000;
    }
    // Every frame the backend dispatched (its trace) or still holds queued.
    static std::vector<CivFrame> issued(const IcomCivBackend& b)
    {
        std::vector<CivFrame> out;
        for (const IcomCivBackend::CivTraceEntry& entry : b.m_civTrace) {
            if (!entry.outbound) {
                continue;
            }
            std::vector<std::uint8_t> bytes;
            for (const QString& octet : entry.hex.split(QLatin1Char(' '))) {
                bytes.push_back(static_cast<std::uint8_t>(octet.toUInt(nullptr, 16)));
            }
            if (auto f = parseFrame(bytes)) {
                out.push_back(*f);
            }
        }
        for (const auto& queued : b.m_civScheduler.m_queue) {
            if (auto f = parseFrame(queued.request.frame)) {
                out.push_back(*f);
            }
        }
        return out;
    }
    static void setRestoring(IcomCivBackend& b, bool restoring)
    {
        b.m_dualRestoring = restoring;
    }
    static void setStandby(IcomCivBackend& b, bool standby)
    {
        b.m_standbyPhase = standby ? IcomCivBackend::StandbyPhase::ReadSetting
                                   : IcomCivBackend::StandbyPhase::Idle;
    }
    static void forget(IcomCivBackend& b)
    {
        b.m_civTrace.clear();
        (void)b.m_civScheduler.reset();
    }
    // Clear only the trace: what is in flight and queued stays so.
    static void forgetSent(IcomCivBackend& b) { b.m_civTrace.clear(); }
    // Drain by letting each in-flight transaction time out on a future clock.
    static void settle(IcomCivBackend& b)
    {
        qint64 t = std::max<qint64>(b.nowMs(), b.m_civScheduler.stats().lastDispatchMs);
        for (int i = 0; i < 128 && !b.m_civScheduler.idle(); ++i) {
            t += IcomCivScheduler::kReadTimeoutMs + 1;
            b.pumpCiv(t);
        }
    }
    // Operator picked SCROLL-F; the startup writes themselves are not under test.
    static void scrollF(IcomCivBackend& b)
    {
        b.m_scopeView = IcomCivBackend::ScopeView::ScrollF;
        b.m_scopeStarted = true;
    }
    // Run the one-turn deferrals, then flush a throttled edge write now
    // rather than after its real 200 ms, so the tests never race the clock.
    static void settleScope(IcomCivBackend& b)
    {
        QCoreApplication::processEvents();
        if (b.m_scopeEdgeWriteTimer && b.m_scopeEdgeWriteTimer->isActive()) {
            b.m_scopeEdgeWriteTimer->stop();
            b.flushScopeEdgeWrite();
        }
    }
    static void armThrottle(IcomCivBackend& b) { b.m_scopeLastEdgeWriteMs = b.nowMs(); }
    // Date the current scope's last sweep in the past, so the other selector
    // reads as a MAIN/SUB switch rather than Dual-scope interleave.
    static void ageScopeSelector(IcomCivBackend& b, qint64 ms)
    {
        if (b.m_scopeSelectorSeenAtMs) {
            *b.m_scopeSelectorSeenAtMs -= ms;
        }
    }
    // Date the newest commanded tune in the past, so a frequency echo that
    // follows it is unambiguously an answer (the clock can read 0 in a test).
    static void ageCommandedTune(IcomCivBackend& b, qint64 ms)
    {
        if (!b.m_scopeRecentTunes.empty()) {
            b.m_scopeRecentTunes.back().atMs -= ms;
        }
    }
    static bool edgeWritePending(const IcomCivBackend& b)
    {
        return b.m_scopeEdgeWriteTimer && b.m_scopeEdgeWriteTimer->isActive();
    }
    static qint64 holdRemainingMs(const IcomCivBackend& b)
    {
        return b.m_scopeEdgeHoldUntilMs - b.nowMs();
    }
    static std::size_t edgesOnWire(const IcomCivBackend& b) { return b.m_scopeEdgesOnWire.size(); }
    static qint64 newestEdgeAnswerAfterDispatchMs(const IcomCivBackend& b)
    {
        return b.m_scopeEdgesOnWire.empty() ? -1
            : b.m_scopeEdgesOnWire.back().answeredByMs - b.m_civScheduler.stats().lastDispatchMs;
    }
    // The radio acknowledges the command in flight; the next one goes out in its slot.
    static void acceptAndDispatchNext(IcomCivBackend& b)
    {
        CivFrame ok;
        ok.cmd = kCivOk;
        deliver(b, ok);
        b.pumpCiv(std::max<qint64>(b.nowMs(), b.m_civScheduler.stats().lastDispatchMs
                                                  + IcomCivScheduler::kSlotMs));
    }
    // The radio has not answered the writes on the wire, however long the test took.
    static void radioStillApplying(IcomCivBackend& b)
    {
        for (auto& sent : b.m_scopeEdgesOnWire) {
            sent.answeredByMs = b.nowMs() + 60'000;
        }
    }
    static void radioAnswerTimePassed(IcomCivBackend& b)
    {
        for (auto& sent : b.m_scopeEdgesOnWire) {
            sent.answeredByMs = b.nowMs();
        }
    }
    static void refuse(IcomCivBackend& b, const char* key) { b.handleScopeRefusal(key); }
    static bool scopeModesOffered(const IcomCivBackend& b) { return b.scopeModesOffered(); }
    static void scopeStartup(IcomCivBackend& b) { b.applyScopeStartup(); }
    // A mode pick's grace window, open whatever the test clock reads.
    static void holdScopeModeGraceOpen(IcomCivBackend& b)
    {
        b.m_scopeModeRequestedAtMs = b.nowMs() + 1;
        b.publishZoomPlacement();
    }
    static void fixedView(IcomCivBackend& b) { b.m_scopeView = IcomCivBackend::ScopeView::Fixed; }
    static bool tuning(const IcomCivBackend& b) { return b.m_tuning; }
    static bool tuneTimerActive(const IcomCivBackend& b)
    {
        return b.m_tuneTimer && b.m_tuneTimer->isActive();
    }
    static int preTunePower(const IcomCivBackend& b) { return b.m_preTuneTxPowerPercent; }
    static const TxCoordinator::Operation& tuneOperation(const IcomCivBackend& b)
    {
        return b.m_tuneOperation;
    }
    static void setMode(IcomCivBackend& b, CivMode mode, bool data = false)
    {
        b.m_mode = mode;
        b.m_dataMode = data;
    }
    static void prepareUnidentified(IcomCivBackend& b, std::uint8_t address)
    {
        prepare(b, "IC-705");
        forgetIdentity(b);
        b.m_model = &unknownModel();
        b.m_session->setCivAddress(address);
    }
    static void publishDefinitions(IcomCivBackend& b) { b.publishMeterDefs(); }
    static void forgetIdentity(IcomCivBackend& b) { b.m_civReported = 0; b.m_civModelId = 0; }
    static void publishControls(IcomCivBackend& b) { b.publishModelControls(); }
    static std::uint64_t frequency(const IcomCivBackend& b) { return b.m_frequencyHz; }
    // No frequency reported yet this session: the next echo is the first report.
    static void awaitFirstReport(IcomCivBackend& b) { b.m_frequencyHz = 0; }
    static int preampStep(const IcomCivBackend& b) { return b.m_preampStep; }
    static void reassertPreamp(IcomCivBackend& b) { b.reassertPanPreampWireStep(b.m_preampStep); }
    static void queuePendingRead(IcomCivBackend& b)
    {
        const std::vector<std::uint8_t> frame = cmdReadFrequency(0xA4);
        b.queueRead(frame, b.semanticKey(frame), IcomCivScheduler::Priority::Maintenance);
    }
    static std::string rfPowerReadKey(IcomCivBackend& b)
    {
        return b.semanticKey(cmdReadLevel(b.m_session->civAddress(), level::kRfPower));
    }
    static void queueMeterRead(IcomCivBackend& b)
    {
        const auto frame = cmdReadMeter(b.m_session->civAddress(), meter::kSMeter);
        b.queueRead(frame, b.semanticKey(frame), IcomCivScheduler::Priority::ActiveMeter);
    }
    static void enqueueWithStalePumpTime(IcomCivBackend& b)
    {
        const qint64 beforeEnqueue = b.nowMs() - 1;
        const auto wire = cmdSetFunction(b.m_session->civAddress(), func::kDialLock, 1);
        b.queueWrite(wire, b.semanticKey(wire), IcomCivScheduler::Priority::Operator);
        b.pumpCiv(beforeEnqueue);
    }
    static void pumpNextSlot(IcomCivBackend& b)
    {
        b.pumpCiv(std::max<qint64>(b.nowMs(), b.m_civScheduler.stats().lastDispatchMs)
                  + IcomCivScheduler::kSlotMs);
    }
    static void pumpConfirmation(IcomCivBackend& b)
    {
        b.pumpCiv(std::max<qint64>(b.nowMs(), b.m_civScheduler.stats().lastDispatchMs) + 100);
    }
    static void expireMainVfoEdit(IcomCivBackend& b)
    {
        if (b.m_pendingMainVfoEdit) { b.m_pendingMainVfoEdit->deadlineMs = b.nowMs(); }
    }
    static std::string inFlightKey(const IcomCivBackend& b)
    {
        return b.m_civScheduler.stats().inFlightKey;
    }
    static void cancelScheduler(IcomCivBackend& b)
    {
        b.terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                             IcomCivBackend::SchedulerWaiterOutcome::Cancelled);
    }
    static void dropLink(IcomCivBackend& b) { b.onSessionDisconnected(QStringLiteral("link lost")); }
    static void sessionConnected(IcomCivBackend& b) { b.onSessionConnected(QStringLiteral("IC-705")); }
    static void audio(IcomCivBackend& b, const std::vector<float>& mono) { b.onAudio(mono); }
    static void sendConnectReadBurst(IcomCivBackend& b) { b.sendConnectReadBurst(); }
    static void seedScrubValue(IcomCivBackend& b, const char* id, int rfGainPercent)
    {
        b.m_rfGainPercent = rfGainPercent;
        b.m_controlsValueKnown.insert(QString::fromLatin1(id));
    }
    static void markControlKnown(IcomCivBackend& b, const char* id)
    {
        b.m_controlsValueKnown.insert(QString::fromLatin1(id));
    }
    static void authenticateLease(IcomCivBackend& b)
    {
        b.m_session->m_authOk = true;
        b.m_session->m_lastRenewalResult = QStringLiteral("accepted");
    }
    static void linkTick(IcomCivBackend& b) { b.onLinkTick(); }
    static void meterTick(IcomCivBackend& b) { b.onMeterTick(); }
    static void setControlMetrics(IcomCivBackend& b, int rttMs, int jitterMs)
    {
        if (!b.m_session->m_control) {
            b.m_session->m_control = new IcomStream(b.m_session.get());
        }
        IcomStreamTestAccess::setMetrics(*b.m_session->m_control, rttMs, jitterMs);
    }
    static int schedulerReadTimeoutMs(const IcomCivBackend& b)
    {
        return b.m_civScheduler.readTimeoutMs();
    }
    static std::size_t inFlightCount(const IcomCivBackend& b)
    {
        return b.m_civScheduler.stats().inFlightCount;
    }
    static std::size_t maxReadInFlight(const IcomCivBackend& b)
    {
        return b.m_civScheduler.maxReadInFlight();
    }
    static void pumpAt(IcomCivBackend& b, qint64 atMs)
    {
        b.pumpCiv(atMs);
    }
    static void setMemoryImportSource(IcomCivBackend& b, const QString& source)
    {
        b.m_memoryImportSource = source;
    }
    static int memorySlotAttempts(const IcomCivBackend& b, const std::string& key)
    {
        const auto it = b.m_memoryPendingSlots.find(key);
        return it == b.m_memoryPendingSlots.end() ? 0 : it->second.attempts;
    }
    static int pttPollInterval(const IcomCivBackend& b, qint64 now)
    {
        return b.pttPollIntervalMs(now);
    }
    static qint64 now(const IcomCivBackend& b) { return b.nowMs(); }
    static void setInteractiveQuiet(IcomCivBackend& b, qint64 durationMs)
    {
        b.m_civScheduler.setInteractiveQuietUntil(b.nowMs(), durationMs);
    }
    static void clearInteractiveQuiet(IcomCivBackend& b)
    {
        b.m_civScheduler.setInteractiveQuietUntil(0, 0);
    }
    static void setControlPollPhase(IcomCivBackend& b, int phase)
    {
        b.m_controlPollPhase = phase;
    }
    static int rxResamplerGroupDelayFrames(const IcomCivBackend& b)
    {
        return b.m_rxResampler ? b.m_rxResampler->groupDelayInputFrames() : -1;
    }
    static int txResamplerGroupDelayFrames(const IcomCivBackend& b)
    {
        return b.m_txResampler ? b.m_txResampler->groupDelayInputFrames() : -1;
    }
    static void queueTxMeterRead(IcomCivBackend& b, std::uint8_t sub)
    {
        const auto frame = cmdReadMeter(b.m_session->civAddress(), sub);
        b.queueRead(frame, b.semanticKey(frame), IcomCivScheduler::Priority::ActiveMeter);
    }
    static void setSessionThreadTest(IcomCivBackend& b, bool keyed)
    {
        b.m_keyed = keyed;
        b.m_civScheduler.setTxActive(keyed);
    }
    static std::vector<IcomCivScheduler::Request> queuedRequests(const IcomCivBackend& b)
    {
        std::vector<IcomCivScheduler::Request> out;
        for (const auto& q : b.m_civScheduler.m_queue) {
            out.push_back(q.request);
        }
        return out;
    }
    static bool meterVisible(const IcomCivBackend& b, MeterId id)
    {
        return b.m_meters.isVisible(id);
    }
    static int meterPollIntervalMs(const IcomCivBackend& b, MeterId id)
    {
        return b.m_meters.pollIntervalMs(id);
    }
    static void flushTxTripletForTest(IcomCivBackend& b)
    {
        b.flushTxTripletBatch();
    }
    static bool txTripletFlushTimerActive(const IcomCivBackend& b)
    {
        return b.m_txTripletFlushTimer && b.m_txTripletFlushTimer->isActive();
    }
    static void publishMeterDefs(IcomCivBackend& b)
    {
        b.publishMeterDefs();
    }
    static int txAudioDrainMs(const IcomCivBackend& b)
    {
        return b.m_session ? b.m_session->txAudioDrainMs() : 0;
    }
    static bool sessionTxLowLatencyMode(const IcomCivBackend& b)
    {
        return b.m_session && b.m_session->txLowLatencyMode();
    }
    static void noteUserMeterGuard(IcomCivBackend& b)
    {
        b.m_meters.noteUserCommand(b.nowMs());
    }
    static void queuePttRead(IcomCivBackend& b)
    {
        const auto frame = buildFrameSub(b.m_session->civAddress(), cmd::kControl, control::kPtt);
        b.queueRead(frame, "ptt", IcomCivScheduler::Priority::Ptt);
        b.pumpCiv(b.nowMs());
    }
    static void traceOutbound(IcomCivBackend& b, std::span<const std::uint8_t> frame)
    {
        b.traceCiv(true, frame, false);
    }
    static bool hasPendingPttIntent(const IcomCivBackend& b)
    {
        return b.m_pendingPttIntent.has_value();
    }
    static bool audioGateOpen(const IcomCivBackend& b)
    {
        return b.txAudioGateOpen();
    }
    static void queueRfPowerRead(IcomCivBackend& b)
    {
        const auto frame = cmdReadLevel(b.m_session->civAddress(), level::kRfPower);
        b.queueRead(frame, b.semanticKey(frame), IcomCivScheduler::Priority::Control);
        b.pumpCiv(b.nowMs());
    }
};

}  // namespace AetherSDR::icom

namespace {

int g_failures = 0;
void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

using Access = IcomCivBackendTestAccess;

CivFrame frame(std::uint8_t command, std::optional<std::uint8_t> sub,
               std::vector<std::uint8_t> data)
{
    CivFrame f;
    f.cmd = command;
    f.hasSub = sub.has_value();
    f.sub = sub.value_or(0);
    f.data = std::move(data);
    return f;
}

bool any(const std::vector<CivFrame>& frames, const std::function<bool(const CivFrame&)>& p)
{
    return std::any_of(frames.begin(), frames.end(), p);
}

std::vector<CivFrame> writes(const std::vector<CivFrame>& frames, std::uint8_t command,
                             std::optional<std::uint8_t> sub)
{
    std::vector<CivFrame> out;
    for (const CivFrame& f : frames) {
        if (f.cmd == command && (!sub || (f.hasSub && f.sub == *sub)) && !f.data.empty()) {
            out.push_back(f);
        }
    }
    return out;
}

bool keysTransmitter(const CivFrame& f)
{
    return f.cmd == cmd::kControl && f.hasSub
        && (f.sub == control::kPtt || f.sub == control::kTuner) && !f.data.empty()
        && f.data.front() != 0x00;
}

std::optional<CivFrame> scopeSweep(std::uint64_t centreHz, std::uint64_t spanHz)
{
    std::vector<std::uint8_t> body{0x00, encodeBcdByte(1), encodeBcdByte(1), 0x00};
    const auto centre = encodeFreq(centreHz);
    const auto span = encodeFreq(spanHz);
    body.insert(body.end(), centre.begin(), centre.end());
    body.insert(body.end(), span.begin(), span.end());
    body.push_back(0x00);
    body.insert(body.end(), static_cast<std::size_t>(kScopePointsIc705), 0x20);
    return parseFrame(buildFrameSub(0xA4, cmd::kScope, scope::kWaveData, body));
}

void testScopeBeforeIdentification()
{
    IcomCivBackend backend;
    const auto sweep = scopeSweep(14'100'000, 100'000);
    check(sweep.has_value(), "scope fixture parses");
    if (!sweep) {
        return;
    }
    CivFrame wide = *sweep;
    wide.data.resize(wide.data.size() - kScopePointsIc705);
    wide.data.insert(wide.data.end(), kScopePointsIc7851, 100);
    wide.data.back() = 200;
    QSignalSpy spectra(&backend, &IRadioBackend::spectrumFrameReady);
    const auto checkWide = [&] {
        spectra.clear();
        Access::deliver(backend, wide);
        const QByteArray bins = spectra.isEmpty() ? QByteArray{} : spectra.front().at(1).toByteArray();
        check(bins.size() == kScopePointsIc7851 * static_cast<int>(sizeof(float)),
              "pre-identity scope accepts a canonical wide sweep");
        if (bins.size() >= static_cast<int>(sizeof(float))) {
            float first = 0.0f;
            float last = 0.0f;
            std::memcpy(&first, bins.constData(), sizeof(first));
            std::memcpy(&last, bins.constData() + bins.size() - sizeof(last), sizeof(last));
            check(std::abs(first + 68.0f) < 0.01f && std::abs(last - 4.0f) < 0.01f,
                  "pre-identity conversion uses the adopted 200-unit, 144 dB geometry");
        }
    };
    Access::prepareUnidentified(backend, 0x8E);
    checkWide();
    backend.disconnectRadio();
    Access::prepareUnidentified(backend, 0xA4);
    Access::deliver(backend, frame(cmd::kReadId, 0, {0xA4}));
    spectra.clear();
    Access::deliver(backend, wide);
    check(spectra.isEmpty(), "an identified IC-705 rejects a 689-bin sweep");
    backend.disconnectRadio();
    Access::prepareUnidentified(backend, 0x8E);
    checkWide();
}

void testNativeRecallAndMeterRanges()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::setMode(backend, CivMode::Fm);
    MemoryRecallDetails details;
    details.sliceId = 0;
    details.filterPreset = 2;
    details.toneMode = QStringLiteral("off");
    details.direction = QStringLiteral("down");
    details.offsetHz = 600'000;
    check(backend.applyMemoryRecallDetails(details), "first memory sets a nonzero duplex shift");
    Access::forget(backend);
    details.offsetHz = 0;
    check(backend.applyMemoryRecallDetails(details)
              && any(Access::issued(backend), [](const CivFrame& f) {
                  return f.cmd == cmd::kSetRepeaterOffset && f.data == std::vector<std::uint8_t>{0, 0, 0};
              }),
          "a zero-offset duplex channel explicitly clears the previous shift");

    for (const char* model : {"IC-7300MK2", "IC-7851"}) {
        IcomCivBackend basic;
        Access::prepare(basic, model);
        Access::setMode(basic, CivMode::Fm);
        basic.setSliceFmToneMode(0, QStringLiteral("ctcss_tx"));
        const auto checkBasic = [&](bool tsql) {
            std::vector<std::pair<int, int>> switches;
            bool extended = false;
            for (const auto& f : Access::issued(basic)) {
                if (f.cmd == 0x29 && f.hasSub && f.sub == 0 && f.data.size() >= 2
                    && f.data[0] == 0x16) {
                    extended |= f.data[1] == 0x5D;
                    if (f.data.size() == 3) { switches.emplace_back(f.data[1], f.data[2]); }
                } else if (f.cmd == 0x16 && f.hasSub) {
                    extended |= f.sub == 0x5D;
                    if (f.data.size() == 1) { switches.emplace_back(f.sub, f.data[0]); }
                }
            }
            const std::vector<std::pair<int, int>> expected{
                {tsql ? 0x42 : 0x43, 0}, {tsql ? 0x43 : 0x42, 1}};
            check(!extended && switches == expected,
                  "Basic switch clears the opposite register first and never sends 16 5D");
        };
        checkBasic(false);
        Access::forget(basic);
        basic.setSliceFmToneMode(0, QStringLiteral("ctcss_txrx"));
        checkBasic(true);
    }

    IcomCivBackend wide;
    Access::prepare(wide, "IC-7851");
    double volts = 0;
    double comp = 0;
    QObject::connect(&wide, &IRadioBackend::meterDefined, [&](const MeterDef& def) {
        if (def.name == QStringLiteral("+13.8A")) {
            volts = def.high;
        } else if (def.name == QStringLiteral("COMPPEAK")) {
            comp = def.high;
        }
    });
    Access::publishDefinitions(wide);
    check(volts == 52.0 && comp == 30.0, "published IC-7851 scales cover both calibrated ranges");
}

void testDisconnectRetiresSession()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    QPointer<IcomSession> retired = Access::session(backend);
    backend.disconnectRadio();
    check(!Access::session(backend), "disconnect releases the backend's session immediately");
    check(!retired.isNull(), "the retiring session lives until Qt unwinds its callbacks");
    Access::prepare(backend, "IC-705", 2);
    QPointer<IcomSession> replacement = Access::session(backend);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(retired.isNull(), "the event loop disposes of the retired session");
    check(replacement && replacement == Access::session(backend),
          "retiring the old session preserves a subsequent connection");
}

// A frame from a previous session generation publishes nothing.
void testStaleGenerationDropped()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705", 2);
    QSignalSpy transmit(&backend, &IRadioBackend::transmitChanged);
    QSignalSpy meter(&backend, &IRadioBackend::meterUpdate);
    QSignalSpy spectrum(&backend, &IRadioBackend::spectrumFrameReady);

    const CivFrame ptt = frame(cmd::kControl, control::kPtt, {0x01});
    const CivFrame sMeter = frame(cmd::kMeter, meter::kSMeter, {0x01, 0x20});
    const std::optional<CivFrame> sweep = scopeSweep(14'100'000, 100'000);
    check(sweep.has_value(), "stale-generation scope fixture parses");

    Access::expectPttConfirmation(backend, true);
    Access::deliver(backend, ptt, 1);
    Access::deliver(backend, sMeter, 1);
    if (sweep) {
        Access::deliver(backend, *sweep, 1);
    }
    check(transmit.isEmpty() && meter.isEmpty() && spectrum.isEmpty(),
          "a previous generation's PTT, meter and scope frames publish nothing");

    Access::deliver(backend, ptt, 2);
    Access::deliver(backend, sMeter, 2);
    if (sweep) {
        Access::deliver(backend, *sweep, 2);
    }
    check(transmit.count() >= 1 && meter.count() == 1 && spectrum.count() == 1,
          "the same frames on the current generation do publish");
}

// Both SWR and ALC hold isolated minima while keyed with active RF power.
// During an SSB pause both can return to rest immediately.
void testSwrMinimumHold()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::expectPttConfirmation(backend, true);
    Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));

    QSignalSpy meterSpy(&backend, &IRadioBackend::meterUpdate);
    Access::deliver(backend, frame(cmd::kMeter, meter::kPower, {0x01, 0x43}));
    CivFrame swr = frame(cmd::kMeter, meter::kSwr, {0x00, 0x80});
    Access::deliver(backend, swr);
    check(meterSpy.count() == 2, "keyed IC-705 Po and SWR readings publish");
    swr.data = {0x00, 0x00};
    Access::deliver(backend, swr);
    check(meterSpy.count() == 2, "an isolated keyed IC-705 SWR minimum is held while Po > 0");
    swr.data = {0x00, 0x82};
    Access::deliver(backend, swr);
    check(meterSpy.count() == 3, "the next real SWR reading publishes");

    // ALC also holds an isolated zero while Po > 0.
    Access::deliver(backend, frame(cmd::kMeter, meter::kAlc, {0x00, 0x60}));
    Access::deliver(backend, frame(cmd::kMeter, meter::kAlc, {0x00, 0x00}));
    check(meterSpy.count() == 4, "an isolated keyed IC-705 ALC minimum is held while Po > 0");

    // On an SSB pause (Po == 0), SWR zero drops immediately in lockstep with Po.
    Access::deliver(backend, frame(cmd::kMeter, meter::kPower, {0x00, 0x00}));
    swr.data = {0x00, 0x00};
    Access::deliver(backend, swr);
    check(meterSpy.count() == 6, "keyed IC-705 SWR zero publishes immediately when Po == 0");
    Access::deliver(backend, frame(cmd::kMeter, meter::kAlc, {0x00, 0x00}));
    check(meterSpy.count() == 7, "keyed IC-705 ALC zero publishes immediately when Po == 0");
}

// Both polled and unsolicited frequency replies drive the effective ladder.
void testIc705PreampFrequencyRanges()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    QSignalSpy info(&backend, &IRadioBackend::panPreampInfoChanged);
    QSignalSpy value(&backend, &IRadioBackend::panPreampChanged);
    Access::publishControls(backend);
    check(info.size() == 1 && info.last().at(1).toStringList().size() == 3,
          "initial IC-705 controls use the authoritative HF frequency");
    backend.setSliceFrequency(0, 144'300'000);
    check(info.size() == 1 && Access::frequency(backend) == 14'100'000,
          "tune intent alone cannot change the radio-authoritative ladder");
    Access::deliver(backend, frame(cmd::kReadFreq, {}, encodeFreq(74'799'999)));
    check(info.size() == 1, "same-ladder frequency read does not republish controls");
    Access::forget(backend);
    Access::deliver(backend, frame(cmd::kSetFreqTrx, {}, encodeFreq(74'800'000)));
    check(info.size() == 2 && info.last().at(1).toStringList() == QStringList({"OFF", "P.AMP1"}),
          "transceive frequency at the boundary publishes two preamp positions");
    const auto crossed = Access::issued(backend);
    check(any(crossed, [](const CivFrame& f) {
        return f.cmd == cmd::kFunction && f.hasSub && f.sub == func::kPreamp && f.data.empty();
    }), "ladder transition requests authoritative preamp readback");
    check(writes(crossed, cmd::kFunction, func::kPreamp).empty() && value.isEmpty(),
          "frequency crossing never writes or invents a preamp setting");
    Access::deliver(backend, frame(cmd::kFunction, func::kPreamp, {1}));
    check(value.size() == 1 && value.last().at(1).toInt() == 1,
          "preamp confirmation adopts the radio's stage");
    Access::forget(backend);
    backend.setPanPreamp(QStringLiteral("0"), 2);
    const auto bounded = writes(Access::issued(backend), cmd::kFunction, func::kPreamp);
    check(bounded.size() == 1 && bounded.front().data == std::vector<std::uint8_t>{1},
          "stale out-of-range intent cannot send P.AMP2 at the boundary");
    Access::forget(backend);
    backend.setPanPreamp(QStringLiteral("0"), 0);
    const auto off = writes(Access::issued(backend), cmd::kFunction, func::kPreamp);
    check(off.size() == 1 && off.front().data == std::vector<std::uint8_t>{0},
          "OFF remains writable from P.AMP1 on the restricted ladder");
    Access::deliver(backend, frame(cmd::kReadFreq, {}, encodeFreq(442'000'000)));
    check(info.size() == 2, "VHF to UHF preserves the same two-position ladder");
    Access::forget(backend);
    Access::deliver(backend, frame(cmd::kReadFreq, {}, encodeFreq(50'000'000)));
    check(info.size() == 3 && info.last().at(1).toStringList().size() == 3,
          "polled frequency returning to 6 m restores P.AMP2");
    check(writes(Access::issued(backend), cmd::kFunction, func::kPreamp).empty(),
          "return to HF also leaves the setting to the radio");
    Access::forget(backend);
    backend.setPanPreamp(QStringLiteral("0"), 2);
    const auto full = writes(Access::issued(backend), cmd::kFunction, func::kPreamp);
    check(full.size() == 1 && full.front().data == std::vector<std::uint8_t>{2},
          "P.AMP2 remains writable in the lower receive range");
    Access::forgetIdentity(backend);
    Access::sessionConnected(backend);
    check(Access::frequency(backend) == 0, "new session discards the previous receive frequency");
    Access::deliver(backend, frame(cmd::kReadId, 0, {0xA4}));
    check(info.last().at(1).toStringList() == QStringList({"OFF", "P.AMP1"}),
          "identified IC-705 with unknown frequency publishes only shared stages");
    Access::forget(backend);
    backend.setPanPreamp(QStringLiteral("0"), 2);
    const auto unknown = writes(Access::issued(backend), cmd::kFunction, func::kPreamp);
    check(unknown.size() == 1 && unknown.front().data == std::vector<std::uint8_t>{1},
          "unknown frequency cannot authorize P.AMP2 at the backend entry");
}

void testRangePreampReadPrecedesQueuedMeters()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::queuePendingRead(backend);
    Access::pumpNextSlot(backend);
    Access::queueMeterRead(backend);
    // The unsolicited band change arrives while a frequency poll is in flight.
    Access::deliver(backend, frame(cmd::kSetFreqTrx, {}, encodeFreq(144'300'000)));
    Access::deliver(backend, frame(cmd::kReadFreq, {}, encodeFreq(144'300'000)));
    Access::pumpNextSlot(backend);
    check(Access::inFlightKey(backend) == "civ.22.2",
          "range-change preamp confirmation precedes a queued active meter read");
    Access::deliver(backend, frame(cmd::kFunction, func::kPreamp, {1}));
    Access::pumpNextSlot(backend);
    check(Access::inFlightKey(backend) == "civ.21.2",
          "active meter polling resumes after the range-change confirmation");
    Access::deliver(backend, frame(cmd::kMeter, meter::kSMeter, {0x01, 0x20}));
    Access::pumpNextSlot(backend);
    check(Access::inFlightKey(backend) == "civ.17",
          "ATT still reconciles on VHF after the visible meter");
}

void testReconnectSMeterWaitsForFrequency()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::sessionConnected(backend);
    QSignalSpy meterSpy(&backend, &IRadioBackend::meterUpdate);
    const CivFrame s9 = frame(cmd::kMeter, meter::kSMeter, {0x01, 0x20});
    Access::deliver(backend, s9);
    check(meterSpy.isEmpty(), "unknown receive frequency cannot publish an assumed HF S-meter value");
    meterSpy.clear();
    Access::deliver(backend, frame(cmd::kMeter, meter::kVd, {0x01, 0x20}));
    check(meterSpy.size() == 1 && meterSpy.last().at(0).toString() == "RAD:+13.8A",
          "frequency-independent meter telemetry remains available during reconnect");
    meterSpy.clear();
    Access::deliver(backend, frame(cmd::kReadFreq, {}, encodeFreq(144'300'000)));
    Access::deliver(backend, s9);
    check(meterSpy.size() == 1 && std::abs(meterSpy.last().at(1).toDouble() + 93.0) < 0.01,
          "the first S9 sample after VHF frequency readback uses -93 dBm");
    Access::deliver(backend, frame(cmd::kSetFreqTrx, {}, encodeFreq(14'100'000)));
    Access::deliver(backend, s9);
    check(meterSpy.size() == 2 && std::abs(meterSpy.last().at(1).toDouble() + 73.0) < 0.01,
          "confirmed HF frequency restores the -73 dBm S9 reference");
}

// IC-9700 preamp wire state 02 is mirrored; operator intent stays bounded.
void testIc9700PreampWireState()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    Access::deliver(backend, frame(cmd::kFunction, func::kPreamp, {0x02}));
    check(Access::preampStep(backend) == 2, "IC-9700 preamp wire state 02 is mirrored");
    Access::forget(backend);
    Access::reassertPreamp(backend);
    const auto reasserted = writes(Access::issued(backend), cmd::kFunction, func::kPreamp);
    check(reasserted.size() == 1 && reasserted.front().data.front() == 0x02,
          "the diagnostic reassert writes the radio-adopted 02 unchanged");
    Access::forget(backend);
    backend.setPanPreamp(QStringLiteral("0"), 2);
    const auto bounded = writes(Access::issued(backend), cmd::kFunction, func::kPreamp);
    check(bounded.size() == 1 && bounded.front().data.front() == 0x01
              && Access::preampStep(backend) == 2,
          "operator intent is bounded to the IC-9700's OFF/P.AMP ladder without optimistic mutation");
}

// Scheduler waiters are cancelled with their owner and survive re-entry.
void testWaiterLifetime(QCoreApplication& app)
{
    {
        auto backend = std::make_unique<IcomCivBackend>();
        Access::prepare(*backend, "IC-705");
        Access::queuePendingRead(*backend);
        QVariantMap terminal;
        QObject::connect(backend.get(), &IRadioBackend::extensionResult, &app,
                         [&](quint64 id, const QVariant& result) {
                             if (id == 0xD357) {
                                 terminal = result.toMap();
                             }
                         });
        backend->invokeExtension(QStringLiteral("icom"), QStringLiteral("civ.scheduler.wait-idle"),
                                 0xD357, QVariantMap{{QStringLiteral("timeoutMs"), 10000}});
        check(terminal.isEmpty(), "a waiter on a busy scheduler stays pending");
        backend.reset();
        check(terminal.value(QStringLiteral("outcome")).toString() == QLatin1String("cancelled")
                  && terminal.value(QStringLiteral("cancelled")).toBool(),
              "backend destruction cancels a pending scheduler waiter");
    }
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::queuePendingRead(backend);
        QVariantMap first;
        QVariantMap reentrant;
        QObject::connect(&backend, &IRadioBackend::extensionResult, &app,
                         [&](quint64 id, const QVariant& result) {
                             if (id == 0x5119) {
                                 first = result.toMap();
                                 backend.invokeExtension(
                                     QStringLiteral("icom"),
                                     QStringLiteral("civ.scheduler.wait-idle"), 0x5120,
                                     QVariantMap{{QStringLiteral("timeoutMs"), 10000}});
                             } else if (id == 0x5120) {
                                 reentrant = result.toMap();
                             }
                         });
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("civ.scheduler.wait-idle"),
                                0x5119, QVariantMap{{QStringLiteral("timeoutMs"), 10000}});
        Access::cancelScheduler(backend);
        check(first.value(QStringLiteral("outcome")).toString() == QLatin1String("cancelled"),
              "scheduler termination reports the original waiter as cancelled");
        check(reentrant.value(QStringLiteral("outcome")).toString() == QLatin1String("completed"),
              "a waiter registered re-entrantly after the reset is not erased");
    }
}

// Capability flags and the profile.show GPS keys follow the model.
void testCapabilityFlags()
{
    IcomCivBackend ic705;
    Access::prepare(ic705, "IC-705");
    const RadioCapabilities caps = ic705.capabilities();
    check(caps.hasGpsLocation && caps.hasGpsTimeConfiguration,
          "IC-705 advertises GPS position and clock configuration");
    check(!caps.hasGpsSatelliteTelemetry && !caps.hasGpsFrequencyReference,
          "IC-705 does not claim satellite telemetry or a GPS frequency reference");
    check(caps.hasRadioPttReadback,
          "Icom declares hasRadioPttReadback: setKeying() is intent, 1C 00 is state");

    QSignalSpy result(&ic705, &IRadioBackend::extensionResult);
    ic705.invokeExtension(QStringLiteral("icom"), QStringLiteral("profile.show"), 9001, {});
    check(result.count() == 1, "profile.show answers synchronously");
    if (result.count() == 1) {
        const QVariantMap profile = result.first().at(1).toMap();
        const QVariantMap gps = profile.value(QStringLiteral("gps")).toMap();
        check(profile.value(QStringLiteral("model")).toString() == QLatin1String("IC-705"),
              "profile.show names the active model");
        check(gps.value(QStringLiteral("ntpEnabledSetItem")).toInt() == 167
                  && gps.value(QStringLiteral("ntpServerSetItem")).toInt() == 168
                  && gps.value(QStringLiteral("timeCorrectSetItem")).toInt() == 169
                  && gps.value(QStringLiteral("ntpAccess")).toBool(),
              "profile.show carries the IC-705 GPS/NTP SET items and NTP access");
    }

    IcomCivBackend mk2;
    Access::prepare(mk2, "IC-7300MK2");
    const RadioCapabilities mk2Caps = mk2.capabilities();
    check(!mk2Caps.hasGpsLocation && !mk2Caps.hasGpsTimeConfiguration,
          "a model without GPS advertises neither GPS capability");
    check(mk2Caps.hasRadioPttReadback, "PTT readback is family-wide, not IC-705 only");
    QSignalSpy mk2Result(&mk2, &IRadioBackend::extensionResult);
    mk2.invokeExtension(QStringLiteral("icom"), QStringLiteral("profile.show"), 9002, {});
    check(mk2Result.count() == 1
              && !mk2Result.first().at(1).toMap().contains(QStringLiteral("gps")),
          "profile.show has no GPS block for a model without GPS");
}

void testDialLockWireAndReadback()
{
    {
        IcomStreamTestAccess::Frames sent;
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::ownStream(backend, &sent);
        Access::enqueueWithStalePumpTime(backend);
        check(sent.size() == 1, "a pre-enqueue pump timestamp cannot defer an eligible write");
    }
    constexpr struct {
        const char* name;
        std::uint8_t address;
    } models[] = {{"IC-705", 0xA4}, {"IC-7300MK2", 0xB6}, {"IC-9700", 0xA2}};
    for (const auto& model : models) {
        for (const bool locked : {true, false}) {
            IcomStreamTestAccess::Frames sent;
            IcomCivBackend backend;
            Access::prepare(backend, model.name);
            Access::ownStream(backend, &sent);
            QSignalSpy changes(&backend, &IRadioBackend::radioDialLockChanged);
            check(backend.requestSliceLock(0, locked) == ReceiveDispatch::Dispatched,
                  "profiled Icom accepts the primary slice's dial-lock intent");
            const std::vector<std::uint8_t> expected{
                0xFE, 0xFE, model.address, 0xE0, 0x16, 0x50,
                static_cast<std::uint8_t>(locked), 0xFD};
            check(sent.size() == 1 && sent.front() == expected,
                  (QByteArray(model.name) + (locked ? " sends 16 50 01 to its CI-V address"
                                                   : " sends 16 50 00 to its CI-V address")).constData());
            Access::settle(backend);
            const std::vector<std::uint8_t> confirmation{0xFE, 0xFE, model.address, 0xE0, 0x16, 0x50, 0xFD};
            check(sent.size() == 2 && sent.back() == confirmation,
                  "one dial-lock write is followed by one confirmation read");
            check(changes.isEmpty(), "a dial-lock request does not publish radio state");

            CivFrame reply;
            reply.cmd = 0x16;
            reply.hasSub = true;
            reply.sub = 0x50;
            reply.data = {static_cast<std::uint8_t>(locked)};
            Access::deliver(backend, reply);
            check(changes.count() == 1 && changes.first().at(0).toBool() == locked,
                  "radio dial-lock readback publishes the reported state");
            Access::deliver(backend, reply);
            check(changes.count() == 1, "repeated dial-lock readback leaves state alone");
            reply.data = {static_cast<std::uint8_t>(!locked)};
            Access::deliver(backend, reply);
            check(changes.count() == 2 && changes.last().at(0).toBool() == !locked,
                  "an independent front-panel change updates the reported lock");
            reply.data = {2};
            Access::deliver(backend, reply);
            check(changes.count() == 2, "invalid lock readback is ignored");
        }
    }

    IcomStreamTestAccess::Frames sent;
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7610");
    Access::ownStream(backend, &sent);
    check(backend.requestSliceLock(0, true) == ReceiveDispatch::LocalOnly,
          "an unprofiled Icom keeps its slice lock local");
    backend.setRadioDialLock(true);
    Access::settle(backend);
    check(sent.empty() && Access::issued(backend).empty(),
          "an unprofiled Icom emits no radio dial-lock write");
    QSignalSpy changes(&backend, &IRadioBackend::radioDialLockChanged);
    Access::deliver(backend, frame(cmd::kFunction, func::kDialLock, {1}));
    check(changes.isEmpty(), "an unprofiled Icom ignores dial-lock reports");
}

void testDialLockReachesEverySlice()
{
    RadioModel radio;
    const bool ready = radio.rebuildBackendForTest(QStringLiteral("icom"))
        && radio.automationApplySliceFixture(0, QString())
        && radio.automationApplySliceFixture(1, QString());
    check(ready && radio.slice(0) && radio.slice(1), "two slices on an Icom backend");
    if (!ready || !radio.slice(0) || !radio.slice(1)) {
        return;
    }
    auto* backend = static_cast<IcomCivBackend*>(radio.backend());
    Access::prepare(*backend, "IC-705");
    Access::deliver(*backend, frame(cmd::kFunction, func::kDialLock, {1}));
    check(radio.slice(0)->isLocked() && radio.slice(1)->isLocked(), "radio lock reaches both slices");
    Access::deliver(*backend, frame(cmd::kFunction, func::kDialLock, {0}));
    check(!radio.slice(0)->isLocked() && !radio.slice(1)->isLocked(), "front-panel unlock clears both slices");
}

// Client transverters are declared only for a model that shows one receiver
// (#6472, #7660): the IC-9700 has two receivers without a dual-receiver profile.
void testClientTransverterQualification()
{
    for (const char* model : {"IC-705", "IC-7300", "IC-7300MK2", "IC-905", "IC-7110"}) {
        IcomCivBackend backend;
        Access::prepare(backend, model);
        check(backend.capabilities().clientTransverters.has_value(),
              (QByteArray(model) + " declares client transverters").constData());
    }
    for (const char* model : {"IC-9700", "IC-7610", "IC-7760", "IC-7851"}) {
        IcomCivBackend backend;
        Access::prepare(backend, model);
        check(!backend.capabilities().clientTransverters.has_value(),
              (QByteArray(model) + " does not declare client transverters").constData());
    }
}

// TUNE borrows the drive register and every unkey path puts it back.
void testTuneDriveRestore()
{
    const int tuneRaw = percentToLevelRaw(10);
    const auto powerWrites = [](const std::vector<CivFrame>& frames) {
        std::vector<int> out;
        for (const CivFrame& f : writes(frames, cmd::kLevel, level::kRfPower)) {
            if (const auto raw = decodeLevel(f.data)) {
                out.push_back(*raw);
            }
        }
        return out;
    };
    for (const int path : {0, 1, 2}) {
        TxTestAuthority authority;
        IcomCivBackend backend;
        backend.setTransmitContext(authority.context);
        Access::prepare(backend, "IC-705");
        backend.setTxPower(37);
        Access::settle(backend);
        Access::forget(backend);

        backend.setTune(true, 10, authority.operation);
        const auto keyed = Access::issued(backend);
        check(powerWrites(keyed) == std::vector<int>{tuneRaw},
              "TUNE applies exactly the requested 10% drive");
        check(any(keyed, keysTransmitter), "TUNE keys the transmitter");
        check(Access::tuning(backend) && Access::tuneTimerActive(backend),
              "TUNE owns its tone producer while keyed");
        Access::settle(backend);
        Access::forget(backend);

        if (path == 0) {
            backend.setTune(false, 10, authority.operation);
        } else if (path == 1) {
            backend.setKeying(false, authority.operation);
        } else {
            Access::expectPttConfirmation(backend, true);
            Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
            Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x00}));
        }
        const auto released = Access::issued(backend);
        check(powerWrites(released) == std::vector<int>{percentToLevelRaw(37)},
              path == 0 ? "TUNE release restores the operator's 37% drive"
              : path == 1 ? "a direct unkey during TUNE restores the 37% drive"
                          : "a radio-reported unkey during TUNE restores the 37% drive");
        check(!Access::tuning(backend) && !Access::tuneTimerActive(backend)
                  && Access::preTunePower(backend) == -1,
              "every unkey path ends TUNE ownership and clears the borrowed drive");
    }
}

QStringList g_txWarnings;
QtMessageHandler g_txPrevious = nullptr;
void captureTxWarning(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    if (type == QtWarningMsg && ctx.category && std::strcmp(ctx.category, "aether.icom.tx") == 0) {
        g_txWarnings << msg;
        return;
    }
    if (g_txPrevious) {
        g_txPrevious(type, ctx, msg);
    }
}

// Review of #7872 (29-12): an RF power read sent during TUNE whose reply
// arrives after TUNE has ended carries the carrier's level. It must not be
// published as the RF power setting, or a client transverter's restore value
// is dropped as if the operator had changed the power at the radio. Every end
// of TUNE writes the pre-tune power back, and that write supersedes the read,
// so its reply is suppressed as stale; this pins that.
void testLateTuneRfPowerReplyIsNotTheSetting()
{
    TxTestAuthority authority;
    IcomCivBackend backend;
    backend.setTransmitContext(authority.context);
    Access::prepare(backend, "IC-705");
    backend.setTxPower(37);
    Access::settle(backend);
    Access::forget(backend);
    backend.setTune(true, 10, authority.operation);
    Access::settle(backend);
    Access::forget(backend);

    Access::queueRfPowerRead(backend);
    check(Access::inFlightKey(backend) == Access::rfPowerReadKey(backend),
          "premise: an RF power read is in flight during TUNE");
    backend.setTune(false, 10, authority.operation);
    check(!Access::tuning(backend), "premise: TUNE has ended");

    const auto publishedRfPower = [&backend](int percent) {
        QSignalSpy transmit(&backend, &IRadioBackend::transmitChanged);
        const auto raw = encodeLevel(percentToLevelRaw(percent));
        Access::deliver(backend, frame(cmd::kLevel, level::kRfPower, {raw[0], raw[1]}));
        std::optional<int> rf;
        for (const QList<QVariant>& args : transmit) {
            const TransmitDelta d = args.at(0).value<TransmitDelta>();
            if (d.rfPower) {
                rf = d.rfPower;
            }
        }
        return rf;
    };
    check(!publishedRfPower(10).has_value(),
          "the late reply to a read sent during TUNE is not published as the RF power");
    Access::settle(backend);
    Access::forget(backend);

    Access::queueRfPowerRead(backend);
    const auto fresh = publishedRfPower(37);
    check(fresh && *fresh == 37, "a read sent after TUNE is published as the RF power");
}

// TUNE power applies live to the carrier, and RF power set during TUNE is what
// the unkey restores, not a write over the tune drive.
void testTunePowerAppliesLive()
{
    const auto powerWrites = [](const std::vector<CivFrame>& frames) {
        std::vector<int> out;
        for (const CivFrame& f : writes(frames, cmd::kLevel, level::kRfPower)) {
            if (const auto raw = decodeLevel(f.data)) {
                out.push_back(*raw);
            }
        }
        return out;
    };
    TxTestAuthority authority;
    IcomCivBackend backend;
    backend.setTransmitContext(authority.context);
    Access::prepare(backend, "IC-705");
    const RadioCapabilities caps = backend.capabilities();
    check(caps.transmitDriveControl && caps.transmitDriveControl->tunePowerAppliesLive,
          "Icom declares tune power live");
    backend.setTxPower(37);
    Access::settle(backend);
    Access::forget(backend);
    {
        QSignalSpy transmit(&backend, &IRadioBackend::transmitChanged);
        const auto raw = encodeLevel(percentToLevelRaw(37));
        Access::deliver(backend, frame(cmd::kLevel, level::kRfPower, {raw[0], raw[1]}));
        check(transmit.count() == 1 && transmit.first().at(0).value<TransmitDelta>().rfPower,
              "premise: an RF power readback outside TUNE is published");
    }

    backend.setTunePower(20);
    check(powerWrites(Access::issued(backend)).empty(),
          "tune power while not tuning writes nothing");

    backend.setTune(true, 10, authority.operation);
    Access::settle(backend);
    Access::forget(backend);
    // The radio reads the tune drive back as RF power while TUNE is up.
    const auto publishesRfPower = [&backend](int percent) {
        QSignalSpy transmit(&backend, &IRadioBackend::transmitChanged);
        const auto raw = encodeLevel(percentToLevelRaw(percent));
        Access::deliver(backend, frame(cmd::kLevel, level::kRfPower, {raw[0], raw[1]}));
        bool published = false;
        for (const QList<QVariant>& args : transmit) {
            published |= args.at(0).value<TransmitDelta>().rfPower.has_value();
        }
        return published;
    };
    check(!publishesRfPower(10),
          "the tune drive read back during TUNE is not published as the RF power");
    {
        // A raise at the radio during TUNE is still seen, as the carrier's
        // level, so a client transverter Max Power can end the TUNE (#6472).
        QSignalSpy transmit(&backend, &IRadioBackend::transmitChanged);
        const auto raw = encodeLevel(percentToLevelRaw(60));
        Access::deliver(backend, frame(cmd::kLevel, level::kRfPower, {raw[0], raw[1]}));
        std::optional<int> carrier;
        for (const QList<QVariant>& args : transmit) {
            const TransmitDelta d = args.at(0).value<TransmitDelta>();
            if (d.tuneCarrierPower) {
                carrier = d.tuneCarrierPower;
            }
        }
        check(carrier && *carrier == 60,
              "a 60% level read during TUNE is published as the TUNE carrier's power");
        check(Access::preTunePower(backend) == 37,
              "and the RF power the unkey restores is not touched by it");
    }
    backend.setTunePower(25);
    const auto live = Access::issued(backend);
    check(powerWrites(live) == std::vector<int>{percentToLevelRaw(25)},
          "tune power while tuning writes the 25% tune drive");
    check(!any(live, keysTransmitter) && Access::tuning(backend),
          "a live tune power change neither re-keys nor ends TUNE");
    Access::settle(backend);
    Access::forget(backend);

    backend.setTxPower(50);
    check(powerWrites(Access::issued(backend)).empty() && Access::preTunePower(backend) == 50,
          "RF power during TUNE is held for the unkey, not written over the tune drive");
    backend.setTune(true, 15, authority.operation);
    check(powerWrites(Access::issued(backend)) == std::vector<int>{percentToLevelRaw(15)}
              && Access::preTunePower(backend) == 50,
          "TUNE re-requested while tuning moves the tune drive, not the RF power held");
    Access::settle(backend);
    Access::forget(backend);

    const ControlSpec* txPower = nullptr;
    for (const ControlSpec& spec : controlSpecs()) {
        if (spec.id == "tx.power") {
            txPower = &spec;
        }
    }
    check(txPower != nullptr, "the registry has a tx.power row");
    if (txPower) {
        Access::markControlKnown(backend, "tx.power");
        check(backend.scrubDrive(*txPower)
                  && powerWrites(Access::issued(backend)) == std::vector<int>{percentToLevelRaw(15)}
                  && Access::preTunePower(backend) == 50,
              "a tx.power scrub during TUNE re-asserts the live drive and keeps the RF power held");
        Access::settle(backend);
        Access::forget(backend);
    }

    check(Access::tuneOperation(backend).permitsCleanup(),
          "premise: the TUNE operation is held while tuning");
    backend.setTune(false, 15, authority.operation);
    check(powerWrites(Access::issued(backend)) == std::vector<int>{percentToLevelRaw(50)},
          "TUNE release restores the RF power set during TUNE (50%)");
    check(!Access::tuneOperation(backend).permitsCleanup(),
          "TUNE release drops the TUNE operation");
    Access::settle(backend);
    Access::forget(backend);
    backend.setTunePower(30);
    check(powerWrites(Access::issued(backend)).empty(),
          "tune power after TUNE is released writes nothing");

    {
        // A TUNE whose admission was revoked takes no drive change.
        TxTestAuthority revoked;
        IcomCivBackend stopped;
        stopped.setTransmitContext(revoked.context);
        Access::prepare(stopped, "IC-705");
        stopped.setTune(true, 10, revoked.operation);
        Access::settle(stopped);
        Access::forget(stopped);
        check(Access::tuning(stopped), "premise: TUNE keyed under the revocable operation");
        revoked.coordinator.emergencyStop();
        stopped.setTunePower(60);
        check(powerWrites(Access::issued(stopped)).empty(),
              "tune power after the TUNE operation was stopped writes nothing");
    }
    {
        // The carrier's operation still stands but this backend's transmit
        // context has lapsed: refused like setTune(true), and logged.
        TxTestAuthority keyedBy;
        TxTestAuthority lapsed;
        IcomCivBackend contextGone;
        contextGone.setTransmitContext(keyedBy.context);
        Access::prepare(contextGone, "IC-705");
        contextGone.setTune(true, 10, keyedBy.operation);
        Access::settle(contextGone);
        Access::forget(contextGone);
        check(Access::tuning(contextGone), "premise: TUNE keyed");
        lapsed.coordinator.emergencyStop();
        contextGone.setTransmitContext(lapsed.context);
        g_txWarnings.clear();
        g_txPrevious = qInstallMessageHandler(captureTxWarning);
        contextGone.setTunePower(60);
        qInstallMessageHandler(g_txPrevious);
        check(powerWrites(Access::issued(contextGone)).empty(),
              "tune power with the transmit context lapsed writes nothing");
        check(g_txWarnings.size() == 1 && g_txWarnings.first().contains(QLatin1String("not applied")),
              "a refused tune power is logged");
    }
}

// WFM receives only: no key and no TUNE, but an unkey still goes out.
void testWfmRefusesTransmit()
{
    TxTestAuthority authority;
    IcomCivBackend backend;
    backend.setTransmitContext(authority.context);
    Access::prepare(backend, "IC-705");
    check(backend.capabilities().receiveOnlyModes == QStringList{QStringLiteral("WFM")},
          "IC-705 declares WFM as its receive-only mode");
    Access::setMode(backend, CivMode::Wfm);
    Access::forget(backend);
    backend.setKeying(true, authority.operation);
    backend.setTune(true, 10, authority.operation);
    const auto refused = Access::issued(backend);
    check(!any(refused, keysTransmitter), "no PTT frame is sent in WFM");
    check(writes(refused, cmd::kLevel, level::kRfPower).empty() && !Access::tuning(backend),
          "TUNE in WFM borrows no drive and starts no tone");
    backend.setKeying(false, authority.operation);
    check(any(Access::issued(backend), [](const CivFrame& f) {
              return f.cmd == cmd::kControl && f.hasSub && f.sub == control::kPtt
                  && f.data == std::vector<std::uint8_t>{0x00};
          }),
          "the receive-only gate never swallows an unkey");
}

// Before transmitter idle is confirmed, audio.pc.state writes nothing; an
// operator PC Audio click selects WLAN and OFF restores USB.
void testPcAudioRestoresUsb()
{
    const auto writesTo = [](const std::vector<CivFrame>& frames, int item) {
        std::vector<int> values;
        for (const CivFrame& f : frames) {
            if (f.cmd == cmd::kSetting && f.hasSub && f.sub == settingSub::kMenu
                && f.data.size() == 3
                && decodeBcdByte(f.data[0]) * 100 + decodeBcdByte(f.data[1]) == item) {
                values.push_back(f.data[2]);
            }
        }
        return values;
    };
    const auto dataOffReadback = [](std::uint8_t value) {
        return frame(cmd::kSetting, settingSub::kMenu,
                     {encodeBcdByte(1), encodeBcdByte(18), value});
    };
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::deliver(backend, dataOffReadback(0x01));  // the operator's USB
    Access::sendConnectReadBurst(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    check(writesTo(Access::issued(backend), 118).empty(),
          "without idle-TX confirmation, connect and PC Audio state publication write nothing");

    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, true);
    check(writesTo(Access::issued(backend), 118) == std::vector<int>{0x03},
          "a PC Audio click selects WLAN (03)");
    Access::deliver(backend, dataOffReadback(0x03));

    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, false);
    const auto off = Access::issued(backend);
    check(writesTo(off, 118) == std::vector<int>{0x01},
          "PC Audio OFF restores the operator's USB (01), not a hardcoded MIC");
    check(writesTo(off, 119).empty(), "PC Audio never writes DATA MOD");
}

// Mode, DATA and slot travel together in one 26 00 write.
void testCompoundModeWrite()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.setSliceMode(0, QStringLiteral("DIGU"));
    const auto digu = Access::issued(backend);
    const auto vfo = writes(digu, cmd::kVfoMode, vfoMode::kSelected);
    check(vfo.size() == 1 && vfo.front().data.size() == 3
              && vfo.front().data[0] == static_cast<std::uint8_t>(CivMode::Usb)
              && vfo.front().data[1] == 0x01 && vfo.front().data[2] >= 1
              && vfo.front().data[2] <= 3,
          "DIGU is one 26 00 write carrying USB, DATA ON and the slot");
    check(writes(digu, cmd::kSetMode, std::nullopt).empty(),
          "no bare 06 goes out beside it, which would clear DATA");
    check(any(digu, [](const CivFrame& f) {
              return f.cmd == cmd::kVfoMode && f.hasSub && f.sub == vfoMode::kSelected
                  && f.data.empty();
          }),
          "the compound write is confirmed by a 26 00 read");

    Access::forget(backend);
    backend.setSliceMode(0, QStringLiteral("USB"));
    const auto usb = writes(Access::issued(backend), cmd::kVfoMode, vfoMode::kSelected);
    check(usb.size() == 1 && usb.front().data.size() == 3 && usb.front().data[1] == 0x00,
          "plain USB clears DATA in the same compound write");
}

// A drag is one IF width plus a matched PBT pair, never a slot change.
void testPassbandDecomposition()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    QSignalSpy slice(&backend, &IRadioBackend::sliceChanged);
    Access::forget(backend);
    for (const int high : {1700, 1900, 2100}) {
        backend.requestSliceFilter(0, {400, high, SliceFilterRequest::Origin::Adaptive});
    }
    check(Access::issued(backend).empty() && slice.isEmpty(),
          "adaptive filter requests leave the single receiver's saved width and published passband alone");
    Access::forget(backend);
    slice.clear();
    backend.requestSliceFilter(0, {600, 2600, SliceFilterRequest::Origin::Operator});
    const auto sent = Access::issued(backend);
    const auto width = writes(sent, cmd::kSetting, settingSub::kFilterWidth);
    const auto inner = writes(sent, cmd::kLevel, level::kPbtInner);
    const auto outer = writes(sent, cmd::kLevel, level::kPbtOuter);
    check(width.size() == 1, "a drawn passband writes the IF width (1A 03) once");
    check(inner.size() == 1 && outer.size() == 1 && inner.front().data == outer.front().data,
          "and moves BOTH Twin PBTs to the same code, which slides without narrowing");
    const int expected = pbtCodeForShiftHz(1600 - passbandCentreHz("USB", 2000), 2000);
    check(!inner.empty() && decodeLevel(inner.front().data).value_or(-1) == expected
              && expected != kPbtCentreCode,
          "the PBT code is the shift from the mode's own filter centre");
    check(writes(sent, cmd::kVfoMode, std::nullopt).empty()
              && writes(sent, cmd::kSetMode, std::nullopt).empty(),
          "a drag never changes the filter slot or the mode");
    bool published = false;
    for (const QList<QVariant>& args : slice) {
        const SliceDelta d = qvariant_cast<SliceDelta>(args.at(1));
        if (d.filterLow && d.filterHigh) {
            // PBT steps quantise the shift; the width is exact.
            published = *d.filterHigh - *d.filterLow == 2000
                && std::abs(*d.filterLow - 600) < 50;
        }
    }
    check(published, "the published passband is the drawn 2.0 kHz, within one PBT step of 600..2600");

    for (const CivMode native : {CivMode::Rtty, CivMode::RttyR}) {
        Access::setMode(backend, native);
        check(backend.capabilities().filterControlForSlice(0).rttyCarrierLowCutHz == 150,
              "Icom declares the carrier-relative FSK low cut");
        const bool lower = native == CivMode::Rtty;
        for (const int requested : {500, 3000}) {
            Access::forget(backend);
            slice.clear();
            const int lo = lower ? -150 - requested : 150;
            const int hi = lo + requested;
            backend.requestSliceFilter(0, {lo, hi, SliceFilterRequest::Origin::Operator});
            const auto frames = Access::issued(backend);
            const auto widths = writes(frames, cmd::kSetting, settingSub::kFilterWidth);
            const auto innerPbt = writes(frames, cmd::kLevel, level::kPbtInner);
            const auto outerPbt = writes(frames, cmd::kLevel, level::kPbtOuter);
            check(widths.size() == 1 && (requested != 500 || widths.front().data == std::vector<std::uint8_t>{0x09}),
                  "native RTTY writes one IF width, with code 09 for 500 Hz");
            check(innerPbt.size() == 1 && outerPbt.size() == 1
                      && innerPbt.front().data == outerPbt.front().data
                      && decodeLevel(innerPbt.front().data) == kPbtCentreCode,
                  "both Twin PBTs stay centred when a native RTTY width is limited to the ladder");
            const int applied = std::min(requested, 2700);
            const auto d = slice.isEmpty() ? SliceDelta{} : qvariant_cast<SliceDelta>(slice.last().at(1));
            check(d.filterLow == (lower ? -150 - applied : 150) && d.filterHigh == (lower ? -150 : 150 + applied),
                  "native RTTY and RTTY-R preserve opposite carrier-relative edges");
        }
        Access::forget(backend);
        backend.requestSliceFilter(0, {lower ? -700 : 200, lower ? -200 : 700,
                                       SliceFilterRequest::Origin::Operator});
        const auto moved = writes(Access::issued(backend), cmd::kLevel, level::kPbtInner);
        check(moved.size() == 1 && decodeLevel(moved.front().data) == pbtCodeForShiftHz(lower ? -50 : 50, 500),
              "an explicit off-centre RTTY drag still shifts the PBT");
    }

    // rigctld `M RTTY 500` sends the width before the radio confirms the mode.
    Access::setMode(backend, CivMode::Usb);
    Access::forget(backend);
    backend.setSliceMode(0, QStringLiteral("RTTY"));
    backend.requestSliceFilter(0, {-650, -150, SliceFilterRequest::Origin::Operator});
    const auto early = writes(Access::issued(backend), cmd::kLevel, level::kPbtInner);
    check(early.size() == 1 && decodeLevel(early.front().data) == kPbtCentreCode,
          "a width sent with a mode is placed for the new mode");
}

// A USB/LSB switch mirrors the desktop passband and sends it as
// Origin::ModeNormalization. The radio keeps its own FIL width and Twin PBT
// for each mode, so that repair must never reach it as an operator edit (#8383).
void testModeNormalizationLeavesRadioFilterMemory()
{
    const auto touchesFilterMemory = [](const std::vector<CivFrame>& sent) {
        return !writes(sent, cmd::kSetting, settingSub::kFilterWidth).empty()
            || !writes(sent, cmd::kLevel, level::kPbtInner).empty()
            || !writes(sent, cmd::kLevel, level::kPbtOuter).empty()
            || !writes(sent, cmd::kVfoMode, std::nullopt).empty()
            || !writes(sent, cmd::kSetMode, std::nullopt).empty();
    };

    struct Switch {
        CivMode from;
        int lowHz;
        int highHz;
        const char* what;
    };
    // Centred and offset passbands, both directions.
    const Switch switches[] = {
        {CivMode::Usb, -2700, -300, "USB to LSB with a centred passband"},
        {CivMode::Usb, -2400, -400, "USB to LSB with an offset passband"},
        {CivMode::Lsb, 300, 2700, "LSB to USB with a centred passband"},
        {CivMode::Lsb, 400, 2400, "LSB to USB with an offset passband"},
    };
    for (const Switch& s : switches) {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::setMode(backend, s.from);
        QSignalSpy slice(&backend, &IRadioBackend::sliceChanged);
        Access::forget(backend);
        backend.requestSliceFilter(0, {s.lowHz, s.highHz,
                                       SliceFilterRequest::Origin::ModeNormalization});
        check(!touchesFilterMemory(Access::issued(backend)),
              (std::string("mode normalization sends no width, PBT or slot write: ") + s.what).c_str());
        check(slice.isEmpty(),
              (std::string("mode normalization publishes no passband of its own: ") + s.what).c_str());
    }

    // The display still follows the radio: a confirmed mode change reads the
    // width and both PBTs back and publishes the new mode's edges. The IC-905
    // confirms through 04, the IC-705 through 26.
    for (const char* model : {"IC-705", "IC-905"}) {
        IcomCivBackend backend;
        Access::prepare(backend, model);
        Access::setMode(backend, CivMode::Usb);
        Access::forget(backend);
        QSignalSpy slice(&backend, &IRadioBackend::sliceChanged);
        const auto lsb = static_cast<std::uint8_t>(CivMode::Lsb);
        Access::deliver(backend, profileFor(*modelForName(model)).supports(IcomFeature::VfoMode)
            ? frame(cmd::kVfoMode, vfoMode::kSelected, {lsb, 0x00, 0x01})
            : frame(cmd::kReadMode, std::nullopt, {lsb, 0x01}));
        const auto sent = Access::issued(backend);
        const auto reads = [&](std::uint8_t command, std::uint8_t sub) {
            return any(sent, [&](const CivFrame& f) {
                return f.cmd == command && f.hasSub && f.sub == sub && f.data.empty();
            });
        };
        check(reads(cmd::kSetting, settingSub::kFilterWidth),
              "a confirmed mode change reads the IF width back");
        check(reads(cmd::kLevel, level::kPbtInner) && reads(cmd::kLevel, level::kPbtOuter),
              "a confirmed mode change reads both Twin PBTs back");
        check(!touchesFilterMemory(sent),
              "a confirmed mode change writes nothing to the radio's filter memory");
        bool lowerSideband = false;
        for (const QList<QVariant>& args : slice) {
            const SliceDelta d = qvariant_cast<SliceDelta>(args.at(1));
            if (d.filterLow && d.filterHigh) {
                lowerSideband = *d.filterLow < 0 && *d.filterHigh <= 0;
            }
        }
        check(lowerSideband, "the published passband follows the confirmed sideband");
    }

    // An operator edit sent right after a mode change is still written.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::setMode(backend, CivMode::Usb);
        Access::forget(backend);
        backend.setSliceMode(0, QStringLiteral("LSB"));
        Access::forgetSent(backend);
        backend.requestSliceFilter(0, {-2600, -600, SliceFilterRequest::Origin::Operator});
        const auto sent = Access::issued(backend);
        const auto inner = writes(sent, cmd::kLevel, level::kPbtInner);
        const auto outer = writes(sent, cmd::kLevel, level::kPbtOuter);
        check(writes(sent, cmd::kSetting, settingSub::kFilterWidth).size() == 1
                  && inner.size() == 1 && outer.size() == 1
                  && inner.front().data == outer.front().data,
              "an operator edit right after a mode change still writes the width and both PBTs");
    }
}

// Pan intents: zoom never retunes, a drag does, the dead zone does not,
// and zoom-out steps to the next span.
void testPanIntents()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    const auto sweep = scopeSweep(14'100'000, 100'000);
    check(sweep.has_value(), "pan fixture sweep parses");
    if (!sweep) {
        return;
    }
    Access::deliver(backend, *sweep);
    const auto retunes = [](const std::vector<CivFrame>& frames) {
        return any(frames, [](const CivFrame& f) {
            return (f.cmd == cmd::kSetFreq || f.cmd == cmd::kSetFreqTrx) && !f.data.empty();
        });
    };

    Access::forget(backend);
    QSignalSpy pan(&backend, &IRadioBackend::panCenterBandwidthChanged);
    backend.setPanCenter(QStringLiteral("0"), 14'050'000.0, IRadioBackend::PanCenterIntent::Range);
    QCoreApplication::processEvents();
    check(!retunes(Access::issued(backend)), "a zoom's pan-centre sends no frequency command");
    check(pan.count() == 1 && std::fabs(pan.first().at(1).toDouble() - 14.1) < 1e-9,
          "and the radio's real centre is re-asserted");

    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 14'100'200.0, IRadioBackend::PanCenterIntent::Drag);
    check(!retunes(Access::issued(backend)), "a drag inside the dead zone does not retune");

    Access::forget(backend);
    pan.clear();
    backend.setPanCenter(QStringLiteral("0"), 14'050'000.0, IRadioBackend::PanCenterIntent::Drag);
    QCoreApplication::processEvents();
    const auto dragged = writes(Access::issued(backend), cmd::kSetFreq, std::nullopt);
    check(dragged.size() == 1 && decodeFreq(dragged.front().data).value_or(0) == 14'050'000,
          "a drag outside the dead zone retunes to the dragged centre");
    check(pan.isEmpty(), "and does not snap the view back");

    Access::forget(backend);
    backend.setPanBandwidth(QStringLiteral("0"), 300'000.0);
    const auto span = writes(Access::issued(backend), cmd::kScope, scope::kSpan);
    check(span.size() == 1 && span.front().data.front() == 0x00
              && decodeFreq(std::span<const std::uint8_t>(span.front().data).subspan(1))
                     .value_or(0) == 250'000,
          "zoom-out from 100 kHz steps to the next span (250 kHz), not back");
}

std::optional<CivFrame> scopeEdgeSweep(std::uint64_t lowerHz, std::uint64_t upperHz,
                                       std::uint8_t civAddress = 0xB6, std::uint8_t mode = 0x03,
                                       std::uint8_t selector = 0x00)
{
    std::vector<std::uint8_t> body{selector, encodeBcdByte(1), encodeBcdByte(1), mode};
    const auto lower = encodeFreq(lowerHz);
    const auto upper = encodeFreq(upperHz);
    body.insert(body.end(), lower.begin(), lower.end());
    body.insert(body.end(), upper.begin(), upper.end());
    body.push_back(0x00);
    body.insert(body.end(), static_cast<std::size_t>(kScopePointsIc705), 0x20);
    return parseFrame(buildFrameSub(civAddress, cmd::kScope, scope::kWaveData, body));
}

CivFrame frequencyEcho(std::uint64_t hz)
{
    const auto bytes = encodeFreq(hz);
    return frame(cmd::kReadFreq, std::nullopt, std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
}

struct EdgeWrite {
    int range = 0;
    int slot = 0;
    std::uint64_t lowerHz = 0;
    std::uint64_t upperHz = 0;
};

// 27 16 selects (two bytes: selector + slot); the one-byte selector read is not one.
std::vector<CivFrame> slotSelects(const std::vector<CivFrame>& frames)
{
    std::vector<CivFrame> out;
    for (const CivFrame& f : writes(frames, cmd::kScope, scope::kEdgeNumber)) {
        if (f.data.size() == 2) {
            out.push_back(f);
        }
    }
    return out;
}

std::vector<EdgeWrite> edgeWrites(const std::vector<CivFrame>& frames)
{
    std::vector<EdgeWrite> out;
    for (const CivFrame& f : writes(frames, cmd::kScope, scope::kFixedEdge)) {
        if (f.data.size() < 2 + 2 * kFreqBytes) {
            continue;
        }
        const std::span<const std::uint8_t> d(f.data);
        out.push_back({decodeBcdByte(d[0]), decodeBcdByte(d[1]),
                       decodeFreq(d.subspan(2, kFreqBytes)).value_or(0),
                       decodeFreq(d.subspan(2 + kFreqBytes, kFreqBytes)).value_or(0)});
    }
    return out;
}

// SCROLL-F (#6168): the window is free. A drag scrolls without retuning and
// stops short of losing the VFO; a reveal lands in the range of the tune it
// reveals, even when it arrives first; a zoom is one write.
void testScrollFPanIntents()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    const auto sweep = scopeEdgeSweep(14'000'000, 14'100'000);
    check(sweep.has_value(), "SCROLL-F fixture sweep parses");
    if (!sweep) {
        return;
    }
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *sweep);
    const auto retunes = [](const std::vector<CivFrame>& frames) {
        return any(frames, [](const CivFrame& f) {
            return (f.cmd == cmd::kSetFreq || f.cmd == cmd::kSetFreqTrx) && !f.data.empty();
        });
    };

    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 14'030'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    auto edges = edgeWrites(Access::issued(backend));
    check(Access::holdRemainingMs(backend) <= 1000,
          "the hold runs one second from the write reaching the wire, not the queued bound");
    check(!retunes(Access::issued(backend)), "a SCROLL-F drag does not retune");
    check(edges.size() == 1 && edges.front().range == 6 && edges.front().slot == 4
              && edges.front().lowerHz == 13'980'000 && edges.front().upperHz == 14'080'000,
          "it writes the dragged window to slot 4 of range 06");

    Access::forget(backend);
    QSignalSpy pan(&backend, &IRadioBackend::panCenterBandwidthChanged);
    backend.setPanCenter(QStringLiteral("0"), 13'900'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().upperHz == 14'052'000,
          "a drag that would lose the VFO stops with it 2 kHz inside the edge");
    check(!pan.isEmpty(), "and the view is told where it stopped");

    // Memory recall order: the reveal arrives before the tune it reveals.
    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 400'900.0, IRadioBackend::PanCenterIntent::Range);
    backend.setSliceFrequency(0, 400'900.0);
    Access::settleScope(backend);
    edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().range == 1
              && edges.front().lowerHz == 351'000 && edges.front().upperHz == 451'000,
          "a reveal before its tune is centred in the tune's range, not the old band's");

    // A zoom's centre and width travel as one write.
    Access::deliver(backend, frequencyEcho(400'900));
    Access::deliver(backend, *scopeEdgeSweep(351'000, 451'000));
    Access::forget(backend);
    pan.clear();
    backend.setPanCenter(QStringLiteral("0"), 400'000.0, IRadioBackend::PanCenterIntent::Range);
    backend.setPanBandwidth(QStringLiteral("0"), 50'000.0);
    check(!pan.isEmpty() && std::fabs(pan.first().at(2).toDouble() - 0.05) < 1e-9,
          "a zoom announces its new width at once");
    Access::settleScope(backend);
    edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().upperHz - edges.front().lowerHz == 50'000,
          "a zoom costs one edge write, at the new width");
}

// Gestures inside the 200 ms throttle coalesce into one write of the latest window.
void testScrollFEdgeWriteThrottle()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));

    Access::forget(backend);
    Access::armThrottle(backend);
    backend.setPanCenter(QStringLiteral("0"), 14'040'000.0, IRadioBackend::PanCenterIntent::Drag);
    backend.setPanCenter(QStringLiteral("0"), 14'035'000.0, IRadioBackend::PanCenterIntent::Drag);
    QCoreApplication::processEvents();
    check(Access::edgeWritePending(backend) && edgeWrites(Access::issued(backend)).empty(),
          "drags inside the throttle wait for it");
    Access::settleScope(backend);
    const auto edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().lowerHz == 13'985'000,
          "and then cost one write, of the latest window");
}

// Entering a new edge range re-selects slot 4: the radio remembers a slot per band.
void testScrollFReselectsSlotOnRangeChange()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));
    Access::forget(backend);
    Access::deliver(backend, frequencyEcho(7'074'000));
    const auto slotWrites = writes(Access::issued(backend), cmd::kScope, scope::kEdgeNumber);
    check(any(slotWrites, [](const CivFrame& f) {
              return f.data.size() == 2 && f.data[0] == 0x00 && f.data[1] == 0x04;
          }),
          "a move from range 06 to range 04 re-selects slot 4 (27 16 00 04)");
}

// FA to SCROLL-F or slot 4 (old firmware) falls back to Center and says so;
// FA to a slot READ is not proof of old firmware.
void testScrollFRefusalFallsBackToCenter()
{
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::scrollF(backend);
        Access::refuse(backend, "scope.edge.read");
        check(Access::scopeModesOffered(backend), "an FA to a slot read keeps SCROLL-F");
    }
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::scrollF(backend);
    QSignalSpy modes(&backend, &IRadioBackend::panScopeModesChanged);
    QSignalSpy warning(&backend, &IRadioBackend::configurationWarning);
    Access::forget(backend);
    Access::refuse(backend, "scope.mode");
    check(!Access::scopeModesOffered(backend), "an FA to 27 14 00 03 withdraws SCROLL-F");
    check(!modes.isEmpty()
              && modes.last().at(1).toStringList() == QStringList{QStringLiteral("Center")},
          "the unsupported scope choices are withdrawn, leaving Center (the row stays, dimmed)");
    check(warning.count() == 1, "the operator is told why");
    const auto mode = writes(Access::issued(backend), cmd::kScope, scope::kMode);
    check(mode.size() == 1 && mode.front().data.size() == 2 && mode.front().data[1] == 0x00,
          "and the radio is put back in Center");
}

// Startup initialises the panadapter from the radio's own mode: it reads
// 27 14 first, writes SCROLL-F only when the radio is in Center, and keeps a
// SCROLL-F or Fixed the operator left there. No client-side copy exists.
void testScopeStartupInitialisesFromRadio()
{
    const auto modeWrites = [](const std::vector<CivFrame>& frames) {
        std::vector<CivFrame> out;
        for (const CivFrame& f : writes(frames, cmd::kScope, scope::kMode)) {
            if (f.data.size() == 2) {
                out.push_back(f);
            }
        }
        return out;
    };
    const auto modeReads = [](const std::vector<CivFrame>& frames) {
        return any(frames, [](const CivFrame& f) {
            return f.cmd == cmd::kScope && f.hasSub && f.sub == scope::kMode && f.data.size() == 1;
        });
    };
    const auto slotReads = [](const std::vector<CivFrame>& frames) {
        return any(frames, [](const CivFrame& f) {
            return f.cmd == cmd::kScope && f.hasSub && f.sub == scope::kEdgeNumber
                && f.data.size() == 1;
        });
    };
    for (const char* model : {"IC-7300MK2", "IC-705", "IC-9700"}) {
        IcomCivBackend backend;
        Access::prepare(backend, model);
        Access::scopeStartup(backend);
        check(modeReads(Access::issued(backend)) && slotReads(Access::issued(backend))
                  && modeWrites(Access::issued(backend)).empty()
                  && slotSelects(Access::issued(backend)).empty(),
              "startup reads the radio's scope mode and edge slot before writing anything");
        // The radio answers: Center.
        Access::forget(backend);
        Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, 0x00}));
        auto mode = modeWrites(Access::issued(backend));
        auto slot = slotSelects(Access::issued(backend));
        check(mode.size() == 1 && mode.front().data == std::vector<std::uint8_t>({0x00, 0x03}),
              "a radio found in Center is initialised to SCROLL-F");
        check(slot.size() == 1 && slot.front().data == std::vector<std::uint8_t>({0x00, 0x04}),
              "and slot 4 is selected");
        Access::forget(backend);
        Access::scopeStartup(backend);
        Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, 0x00}));
        check(Access::issued(backend).empty(), "initialisation happens once per session");
    }
    for (const std::uint8_t kept : {std::uint8_t{0x03}, std::uint8_t{0x01}}) {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::scopeStartup(backend);
        Access::forget(backend);
        Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, kept}));
        Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, kept));
        check(modeWrites(Access::issued(backend)).empty(),
              "a radio found in SCROLL-F or Fixed keeps the operator's mode: no 27 14 write");
        check(slotSelects(Access::issued(backend)).empty()
                  && edgeWrites(Access::issued(backend)).empty(),
              "and its edge slot: no 27 16 or 27 1E write until the operator does something");
    }
    IcomCivBackend unsupported;
    Access::prepare(unsupported, "IC-7300");
    QSignalSpy modes(&unsupported, &IRadioBackend::panScopeModesChanged);
    Access::scopeStartup(unsupported);
    check(!modeReads(Access::issued(unsupported)) && modeWrites(Access::issued(unsupported)).empty()
              && writes(Access::issued(unsupported), cmd::kScope, scope::kEdgeNumber).empty(),
          "the original IC-7300's scope mode is neither read nor written");
    check(!modes.isEmpty() && modes.last().at(1).toStringList() == QStringList{QStringLiteral("Center")},
          "and its Scope row is published as Center-only (dimmed), not hidden");
}

// The slot the radio is found on at connect decides whose window it is. Fixed
// on an operator slot (1-3): theirs, gestures refused, nothing written. Fixed
// on slot 4: ours, a drag writes it. SCROLL-F on an operator slot: the first
// gesture moves the radio to slot 4 and writes there; their preset is untouched.
void testScopeStartupKeepsTheOperatorsSlot()
{
    const auto retunes = [](const std::vector<CivFrame>& frames) {
        return any(frames, [](const CivFrame& f) {
            return (f.cmd == cmd::kSetFreq || f.cmd == cmd::kSetFreqTrx) && !f.data.empty();
        });
    };
    const auto startOn = [](IcomCivBackend& backend, std::uint8_t slot, std::uint8_t mode) {
        Access::prepare(backend, "IC-7300MK2");
        Access::scopeStartup(backend);
        Access::deliver(backend, frequencyEcho(14'050'000));
        Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, slot}));
        Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, mode}));
        Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, mode));
        Access::forget(backend);
    };
    {
        IcomCivBackend backend;
        startOn(backend, 0x01, 0x01);
        QSignalSpy pan(&backend, &IRadioBackend::panCenterBandwidthChanged);
        backend.setPanCenter(QStringLiteral("0"), 14'030'000.0,
                             IRadioBackend::PanCenterIntent::Drag);
        Access::settleScope(backend);
        check(!retunes(Access::issued(backend)) && edgeWrites(Access::issued(backend)).empty()
                  && slotSelects(Access::issued(backend)).empty(),
              "found in Fixed on slot 1: a drag neither retunes nor writes the operator's preset");
        check(!pan.isEmpty(), "and the view is put back");
    }
    {
        IcomCivBackend backend;
        startOn(backend, 0x04, 0x01);
        backend.setPanCenter(QStringLiteral("0"), 14'030'000.0,
                             IRadioBackend::PanCenterIntent::Drag);
        Access::settleScope(backend);
        const auto edges = edgeWrites(Access::issued(backend));
        check(!retunes(Access::issued(backend)) && edges.size() == 1 && edges.front().slot == 4
                  && slotSelects(Access::issued(backend)).empty(),
              "found in Fixed on slot 4: the window is ours, a drag writes it (no re-select)");
    }
    {
        // Slot-4 reply first, then the session's first frequency report: ours
        // already, so there is nothing to re-select and no edge state to reset.
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::scopeStartup(backend);
        Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
        Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, 0x01}));
        Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x01));
        Access::awaitFirstReport(backend);
        Access::forget(backend);
        Access::deliver(backend, frequencyEcho(14'296'800));
        Access::settleScope(backend);
        check(slotSelects(Access::issued(backend)).empty()
                  && edgeWrites(Access::issued(backend)).empty(),
              "found on slot 4, the first frequency report writes no redundant 27 16 and no 27 1E");
    }
    {
        // The session's first frequency report lands in some range; it is not a
        // range entry, so nothing is re-selected even once the slot is known.
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::scopeStartup(backend);
        Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x01));
        Access::awaitFirstReport(backend);
        Access::forget(backend);
        Access::deliver(backend, frequencyEcho(14'296'800));
        check(slotSelects(Access::issued(backend)).empty(),
              "the first frequency report of a session re-selects nothing");
        Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x01}));
        Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, 0x01}));
        Access::deliver(backend, frequencyEcho(7'100'000));
        check(slotSelects(Access::issued(backend)).empty(),
              "and a band change on the operator's Fixed slot leaves their slot alone");
    }
    {
        // On the wire the first mode report is a sweep's mode byte, which can
        // land before the 27 16 reply: the slot still decides once it arrives.
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::scopeStartup(backend);
        Access::deliver(backend, frequencyEcho(14'050'000));
        Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x01));
        Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x01}));
        Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, 0x01}));
        Access::forget(backend);
        backend.setPanCenter(QStringLiteral("0"), 14'030'000.0,
                             IRadioBackend::PanCenterIntent::Drag);
        Access::settleScope(backend);
        check(!retunes(Access::issued(backend)) && edgeWrites(Access::issued(backend)).empty()
                  && slotSelects(Access::issued(backend)).empty(),
              "a Fixed sweep that lands before the slot reply still ends on the operator's slot");
    }
    {
        IcomCivBackend backend;
        startOn(backend, 0x02, 0x03);
        backend.setPanCenter(QStringLiteral("0"), 14'030'000.0,
                             IRadioBackend::PanCenterIntent::Drag);
        Access::settleScope(backend);
        const auto selects = slotSelects(Access::issued(backend));
        const auto edges = edgeWrites(Access::issued(backend));
        check(selects.size() == 1 && selects.front().data == std::vector<std::uint8_t>({0x00, 0x04})
                  && edges.size() == 1 && edges.front().slot == 4,
              "found in SCROLL-F on slot 2: the first drag selects slot 4 and writes there");
    }
}

// A tune outside the span queues its window write behind the 05 (a CAT/TCI
// AllowRecenter tune, or the GUI's Range reveal). If the radio refuses the 05,
// that write is dropped before the next pump, or the refused destination's
// window would land on the radio while the VFO stays where it was.
void testRefusedTuneDropsItsQueuedWindow()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));
    Access::forget(backend);
    backend.setSliceFrequency(0, 14'200'000.0);
    backend.setPanCenter(QStringLiteral("0"), 14'200'000.0,
                         IRadioBackend::PanCenterIntent::Range);
    Access::settleScope(backend);
    // issued() lists what went out AND what is still queued behind the 05.
    const auto tuneOut = any(Access::issued(backend), [](const CivFrame& f) {
        return f.cmd == cmd::kSetFreq && !f.data.empty();
    });
    const auto queued = edgeWrites(Access::issued(backend));
    check(tuneOut && queued.size() == 1 && queued.front().lowerHz <= 14'200'000
              && queued.front().upperHz >= 14'200'000,
          "the 05 is in flight and the window write for 14.200 is queued behind it");
    // The radio refuses the tune (FA). Only the trace is cleared: the queue
    // and the in-flight 05 are exactly what the refusal must act on.
    Access::forgetSent(backend);
    Access::deliver(backend, frame(kCivNg, std::nullopt, {}));
    Access::settleScope(backend);
    check(edgeWrites(Access::issued(backend)).empty(),
          "a refused tune's queued window write is dropped: neither sent nor still queued");
    check(Access::frequency(backend) == 14'050'000, "and the VFO is still where the radio says");
}

// The slot select that rides with a refused tune's window (radio on an
// operator slot) is dropped with it, and the slot re-read from the radio.
void testRefusedTuneDropsItsSlotSelect()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x02}));
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));
    Access::forget(backend);
    backend.setSliceFrequency(0, 14'200'000.0);
    backend.setPanCenter(QStringLiteral("0"), 14'200'000.0,
                         IRadioBackend::PanCenterIntent::Range);
    Access::settleScope(backend);
    check(slotSelects(Access::issued(backend)).size() == 1,
          "on operator slot 2, the tune's window write queues a select of slot 4");
    Access::forgetSent(backend);
    Access::deliver(backend, frame(kCivNg, std::nullopt, {}));
    Access::settleScope(backend);
    const auto slotReads = writes(Access::issued(backend), cmd::kScope, scope::kEdgeNumber);
    check(slotSelects(Access::issued(backend)).empty() && edgeWrites(Access::issued(backend)).empty(),
          "a refused tune sends neither its window nor its slot select");
    check(any(slotReads, [](const CivFrame& f) { return f.data.size() == 1; }),
          "and the slot is re-read from the radio");
}

// SCROLL-C follows the VFO like Center and uses no edge slot: a band change
// there re-selects nothing.
void testScrollCUsesNoEdgeSlot()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));
    // The front panel switches to SCROLL-C.
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x02));
    Access::forget(backend);
    Access::deliver(backend, frequencyEcho(7'074'000));
    check(slotSelects(Access::issued(backend)).empty(),
          "in SCROLL-C a band change leaves the radio's per-band slot alone");
}

// An FA to the slot select (old firmware) must not let the SCROLL-F write
// queued behind it reach the radio after the fallback's Center.
void testScopeFallbackCancelsQueuedScrollF()
{
    const auto scrollFWrites = [](const std::vector<CivFrame>& frames) {
        std::size_t n = 0;
        for (const CivFrame& f : writes(frames, cmd::kScope, scope::kMode)) {
            n += f.data == std::vector<std::uint8_t>({0x00, 0x03}) ? 1 : 0;
        }
        return n;
    };
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::scopeStartup(backend);
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x01}));
    Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, 0x00}));
    Access::forgetSent(backend);
    check(scrollFWrites(Access::issued(backend)) == 1,
          "a radio found in Center has SCROLL-F queued behind the slot select");
    Access::refuse(backend, "scope.edge");
    check(scrollFWrites(Access::issued(backend)) == 0,
          "the fallback to Center drops the queued SCROLL-F write");
}

struct SupersededScopeCase {
    const char* model;
    std::uint8_t address;
    std::uint64_t startHz;
    std::uint64_t targetHz;
    std::uint64_t widthHz;
    ScopeMode mode = ScopeMode::Fixed;
};

struct SupersededScopeMoves {
    EdgeWrite first;
    EdgeWrite returned;
    EdgeWrite second;
};

void supersededSweep(IcomCivBackend& backend, const SupersededScopeCase& spec,
                     std::uint64_t lowerHz, std::uint64_t upperHz)
{
    Access::deliver(backend, *scopeEdgeSweep(lowerHz, upperHz, spec.address,
                                             static_cast<std::uint8_t>(spec.mode)));
}

void supersededSweep(IcomCivBackend& backend, const SupersededScopeCase& spec, const EdgeWrite& w)
{
    supersededSweep(backend, spec, w.lowerHz, w.upperHz);
}

void tuneAndCenter(IcomCivBackend& backend, std::uint64_t hz)
{
    backend.setSliceFrequency(0, static_cast<double>(hz));
    backend.setPanCenter(QStringLiteral("0"), static_cast<double>(hz),
                         IRadioBackend::PanCenterIntent::Range);
}

// Jump, return, then jump again inside the write throttle, with a sweep of the
// first window arriving before the throttle sends the second write. The return
// write is either on the wire or still queued behind its tune.
std::optional<SupersededScopeMoves> moveBackAndAgain(IcomCivBackend& backend,
                                                     const SupersededScopeCase& spec,
                                                     QSignalSpy& view, bool returnOnWire = true)
{
    Access::prepare(backend, spec.model);
    Access::scopeStartup(backend);
    Access::deliver(backend, frequencyEcho(spec.startHz));
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, frame(cmd::kScope, scope::kMode,
                                   {0x00, static_cast<std::uint8_t>(spec.mode)}));
    const std::uint64_t halfWidth = spec.widthHz / 2;
    supersededSweep(backend, spec, spec.startHz - halfWidth, spec.startHz + halfWidth);
    Access::forget(backend);
    view.clear();

    tuneAndCenter(backend, spec.targetHz);
    supersededSweep(backend, spec, spec.startHz - halfWidth, spec.startHz + halfWidth);
    check(view.isEmpty(), "an old sweep cannot publish geometry during a deferred window move");
    Access::settleScope(backend);
    auto edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1, "the first window move writes its window");
    if (edges.size() != 1) {
        return std::nullopt;
    }
    const EdgeWrite first = edges.front();
    Access::ageCommandedTune(backend, 3000);
    Access::deliver(backend, frequencyEcho(spec.targetHz));
    supersededSweep(backend, spec, first);
    Access::forget(backend);

    tuneAndCenter(backend, spec.startHz);
    Access::settleScope(backend);
    edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1, "the return move writes its window");
    if (edges.size() != 1) {
        return std::nullopt;
    }
    const EdgeWrite returned = edges.front();
    if (returnOnWire) {
        Access::acceptAndDispatchNext(backend);
        // This branch immediately confirms the tune with 03 before the
        // queued window write. Drive that transaction to completion too.
        Access::deliver(backend, frequencyEcho(spec.startHz));
        Access::pumpAt(backend, Access::now(backend) + 2 * IcomCivScheduler::kSlotMs);
        check(Access::edgesOnWire(backend) == 1, "the return write goes on the wire after the tune");
        Access::radioStillApplying(backend);
        Access::forget(backend);
    }

    Access::armThrottle(backend);
    tuneAndCenter(backend, spec.targetHz);
    QCoreApplication::processEvents();
    check(Access::edgeWritePending(backend), "the second window move waits for the write throttle");
    supersededSweep(backend, spec, first);
    Access::settleScope(backend);
    edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().lowerHz == first.lowerHz
              && edges.front().upperHz == first.upperHz,
          "a sweep showing the first move cannot cancel the second window write");
    if (edges.size() != 1) {
        return std::nullopt;
    }
    if (returnOnWire) {
        Access::acceptAndDispatchNext(backend);
        Access::deliver(backend, frequencyEcho(spec.targetHz));
        Access::pumpAt(backend, Access::now(backend) + 2 * IcomCivScheduler::kSlotMs);
    }
    return SupersededScopeMoves{first, returned, edges.front()};
}

// The return write never left the queue, so the second write replaces it.
void testSupersededQueuedReturn(const SupersededScopeCase& spec)
{
    IcomCivBackend backend;
    QSignalSpy view(&backend, &IRadioBackend::panCenterBandwidthChanged);
    if (!moveBackAndAgain(backend, spec, view, false)) {
        return;
    }
    check(Access::edgesOnWire(backend) == 0, "a return write still queued is not on the wire");
}

void testSupersededScopeSweep(const SupersededScopeCase& spec)
{
    IcomCivBackend backend;
    QSignalSpy view(&backend, &IRadioBackend::panCenterBandwidthChanged);
    const auto moves = moveBackAndAgain(backend, spec, view);
    if (!moves) {
        return;
    }
    view.clear();
    supersededSweep(backend, spec, moves->first);
    supersededSweep(backend, spec, moves->returned);
    check(view.isEmpty(),
          "neither an old sweep of the second window nor the return window publishes "
          "before the radio shows the return write");
    supersededSweep(backend, spec, moves->second);
    check(!view.isEmpty(), "the window geometry is published once its sweep arrives");
    if (!view.isEmpty()) {
        const double center = view.last().at(1).toDouble() * 1e6;
        const double span = view.last().at(2).toDouble() * 1e6;
        check(std::abs(center - static_cast<double>(spec.targetHz)) <= span / 2.0,
              "the final view contains the VFO");
    }
}

// The second move holds only for the radio's answer time to the earlier write,
// and never across a scope mode change or a disconnect.
void testSupersededScopeHoldIsBounded()
{
    const SupersededScopeCase spec{"IC-9700", 0xA2, 147'505'000, 147'905'000, 200'000};
    {
        IcomCivBackend backend;
        QSignalSpy view(&backend, &IRadioBackend::panCenterBandwidthChanged);
        const auto moves = moveBackAndAgain(backend, spec, view);
        if (!moves) {
            return;
        }
        check(Access::edgesOnWire(backend) == 2
                  && Access::newestEdgeAnswerAfterDispatchMs(backend) == 300,
              "an edge write on the wire is awaited for 300 ms from its dispatch");
        Access::radioAnswerTimePassed(backend);
        view.clear();
        supersededSweep(backend, spec, moves->first);
        check(!view.isEmpty() && Access::edgesOnWire(backend) == 0,
              "after the answer time a sweep of the latest window is believed");
    }
    {
        IcomCivBackend backend;
        QSignalSpy view(&backend, &IRadioBackend::panCenterBandwidthChanged);
        const auto moves = moveBackAndAgain(backend, spec, view);
        if (!moves) {
            return;
        }
        view.clear();
        SupersededScopeCase scrollF = spec;
        scrollF.mode = ScopeMode::ScrollF;
        supersededSweep(backend, scrollF, moves->first);
        check(!view.isEmpty() && Access::edgesOnWire(backend) == 0,
              "a scope mode change drops the edge writes awaited on the wire");
    }
    {
        IcomCivBackend backend;
        QSignalSpy view(&backend, &IRadioBackend::panCenterBandwidthChanged);
        const auto moves = moveBackAndAgain(backend, spec, view);
        if (!moves) {
            return;
        }
        check(Access::edgesOnWire(backend) == 2, "both edge writes are awaited before the disconnect");
        backend.disconnectRadio();
        check(Access::edgesOnWire(backend) == 0,
              "a disconnect drops the edge writes awaited on the wire");
    }
}

// Fixed with the VFO dragged off screen, then Scroll-F: the seeded window must
// hold the VFO, or the radio pages the moment SCROLL-F lands.
void testScrollFSeedHoldsTheVfo()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::fixedView(backend);
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'250'000, 14'350'000, 0xB6, 0x01));
    Access::forget(backend);
    backend.setPanScopeMode(QStringLiteral("0"), 1);
    Access::settleScope(backend);
    const auto edges = edgeWrites(Access::issued(backend));
    check(!edges.empty() && edges.front().lowerHz <= 14'048'000
              && edges.front().upperHz >= 14'052'000
              && edges.front().upperHz - edges.front().lowerHz == 100'000,
          "Fixed to Scroll-F seeds the on-screen width moved to hold the VFO >= 2 kHz inside");
}

// An operator pick before the startup mode report lands is the mode now: the
// late Center report does not initialize SCROLL-F over it.
void testOperatorPickEndsStartupInit()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scopeStartup(backend);
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    QSignalSpy lit(&backend, &IRadioBackend::panScopeModeChanged);
    backend.setPanScopeMode(QStringLiteral("0"), 2);
    Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, 0x00}));
    Access::settleScope(backend);
    check(!any(writes(Access::issued(backend), cmd::kScope, scope::kMode), [](const CivFrame& f) {
              return f.data == std::vector<std::uint8_t>({0x00, 0x03});
          }),
          "a Center report after the operator picked Fixed writes no SCROLL-F");
    check(!lit.isEmpty() && lit.first().at(1).toInt() == 2
              && std::ranges::none_of(lit, [](const QList<QVariant>& args) {
                     return args.at(1).toInt() == 1;
                 }),
          "and Scroll-F is never lit over the operator's pick");
}

// Lock view: the record says a scope with SCROLL-F and Fixed can hold its
// window, and panViewHoldChanged says whether each pan holds right now.
void testViewHoldFollowsScopeMode()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    QSignalSpy holds(&backend, &IRadioBackend::panViewHoldChanged);
    const auto last = [&holds] { return holds.isEmpty() ? QVariant() : holds.last().at(1); };
    Access::scopeStartup(backend);
    check(backend.capabilities().panViewHold
              && backend.capabilities().panViewHold->holdableSpanFraction == 1.0,
          "a scope offering SCROLL-F and Fixed declares it can hold the whole window");
    check(last() == QVariant(false), "nothing holds before the radio reports a scope mode");
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x03));
    check(last() == QVariant(true), "SCROLL-F holds");
    const qsizetype announced = holds.count();
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x03));
    check(holds.count() == announced, "an unchanged mode announces nothing");
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x02));
    check(last() == QVariant(false), "SCROLL-C follows the tuned frequency: no hold");
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x01));
    check(last() == QVariant(true), "Fixed never pages, so it holds");
    QSignalSpy placements(&backend, &IRadioBackend::panZoomPlacementChanged);
    backend.setPanScopeMode(QStringLiteral("0"), 0);
    Access::holdScopeModeGraceOpen(backend);
    check(!placements.isEmpty() && last() == QVariant(true),
          "a pick still in flight moves the placement but keeps the reported mode's hold");
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x00));
    check(last() == QVariant(false), "Center follows every tune: no hold");
    Access::settleScope(backend);

    IcomCivBackend centerOnly;
    Access::prepare(centerOnly, "IC-7300");
    Access::scopeStartup(centerOnly);
    check(!centerOnly.capabilities().panViewHold, "a Center-only radio declares no hold");
}

// A sweep with no window during the hold neither confirms nor refutes the
// edge write: the target stays and nothing is re-read.
void testZeroWidthSweepKeepsTheHold()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));
    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 14'030'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    check(edgeWrites(Access::issued(backend)).size() == 1, "the drag writes its window");
    Access::forgetSent(backend);
    Access::deliver(backend, *scopeEdgeSweep(14'050'000, 14'050'000));
    check(!any(writes(Access::issued(backend), cmd::kScope, scope::kEdgeNumber),
               [](const CivFrame& f) { return f.data.size() == 1; })
              && Access::holdRemainingMs(backend) > 0,
          "a zero-width sweep during the hold re-reads nothing and keeps the hold");
}

// A slot read answered before our own select went out describes the slot that
// select replaces: the backend keeps slot 4 and re-selects it on a band change.
void testStaleSlotReadDoesNotOverrideOurSelect()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scopeStartup(backend);
    Access::deliver(backend, frequencyEcho(14'050'000));
    // A Center sweep lands before the 27 16 read is answered: initialized.
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x00));
    check(slotSelects(Access::issued(backend)).size() == 1, "Center at startup selects slot 4");
    // The read, sent before that select, answers with the operator's slot 2.
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x02}));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x03));
    Access::forget(backend);
    Access::deliver(backend, frequencyEcho(7'074'000));
    check(!slotSelects(Access::issued(backend)).empty(),
          "the stale slot-2 reply did not displace slot 4: a band change re-selects it");
}

// A corrective drag back to the window still on screen must go out while an
// earlier write is unconfirmed, or the scope settles on the earlier gesture
// once that write's sweep lands. Once confirmed, a repeat is deduplicated.
void testCorrectiveDragSurvivesAnUnconfirmedWrite()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));
    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 14'030'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    auto edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().lowerHz == 13'980'000, "the first drag writes 13.980-14.080");
    // Back to 14.050 before that write's sweep has arrived.
    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 14'050'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().lowerHz == 14'000'000 && edges.front().upperHz == 14'100'000,
          "the drag back to the window still on screen is written while the first is unconfirmed");
    // The radio confirms the correction: a repeat of it is now a no-op.
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));
    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 14'050'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    check(edgeWrites(Access::issued(backend)).empty(), "a confirmed window is not rewritten");
}

// A Fixed on one of the operator's presets lights no Scope button, so a click
// on Fixed is a request (not "already selected") and reclaims slot 4 with the
// window on screen; the operator's presets are never written.
void testFixedClickReclaimsSlotFour()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    QSignalSpy lit(&backend, &IRadioBackend::panScopeModeChanged);
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x01}));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x01));
    check(!lit.isEmpty() && lit.last().at(1).toInt() == -1,
          "a Fixed on the operator's slot 1 lights no Scope button");
    Access::forget(backend);
    backend.setPanScopeMode(QStringLiteral("0"), 2);
    Access::settleScope(backend);
    const auto selects = slotSelects(Access::issued(backend));
    const auto modes = writes(Access::issued(backend), cmd::kScope, scope::kMode);
    const auto edges = edgeWrites(Access::issued(backend));
    check(selects.size() == 1 && selects.front().data == std::vector<std::uint8_t>({0x00, 0x04})
              && modes.size() == 1 && modes.front().data == std::vector<std::uint8_t>({0x00, 0x01})
              && !edges.empty()
              && std::ranges::all_of(edges, [](const EdgeWrite& e) { return e.slot == 4; }),
          "clicking Fixed selects slot 4, keeps Fixed, and writes only our slot");
    check(lit.last().at(1).toInt() == 2, "and Fixed lights");
    // The radio confirms: Fixed on slot 4 is ours.
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x01));
    check(lit.last().at(1).toInt() == 2, "and stays lit once the radio confirms slot 4");
}

// Fixed chosen here, but the radio shows one of the operator's slots (picked on
// its front panel): the window is theirs, a retune would not move it, so a
// drag or a zoom is refused rather than falling through to Center's retune.
void testFixedOnOperatorSlotRefusesGestures()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::fixedView(backend);
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x01));
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x01}));
    const auto retunes = [](const std::vector<CivFrame>& frames) {
        return any(frames, [](const CivFrame& f) {
            return (f.cmd == cmd::kSetFreq || f.cmd == cmd::kSetFreqTrx) && !f.data.empty();
        });
    };
    Access::forget(backend);
    QSignalSpy pan(&backend, &IRadioBackend::panCenterBandwidthChanged);
    backend.setPanCenter(QStringLiteral("0"), 14'030'000.0, IRadioBackend::PanCenterIntent::Drag);
    backend.setPanBandwidth(QStringLiteral("0"), 50'000.0);
    Access::settleScope(backend);
    check(!retunes(Access::issued(backend)), "a drag on the operator's Fixed slot does not retune");
    check(edgeWrites(Access::issued(backend)).empty()
              && writes(Access::issued(backend), cmd::kScope, scope::kSpan).empty(),
          "nor writes their preset or a dead span");
    check(!pan.isEmpty(), "and the view is put back");
}

// B/S placement mirrors what setPanCenter()/setPanBandwidth() honor in each
// scope mode, and a centred zoom lands the allocation on screen even when our
// Fixed window is far from the VFO.
void testZoomPlacementFollowsScopeMode()
{
    const auto last = [](const QSignalSpy& spy) {
        return spy.isEmpty() ? PanZoomPlacement::Unknown
                             : spy.last().at(1).value<PanZoomPlacement>();
    };
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::scrollF(backend);   // scope started; the Center sweep below sets the mode
        QSignalSpy placement(&backend, &IRadioBackend::panZoomPlacementChanged);
        Access::deliver(backend, *scopeSweep(14'050'000, 25'000));
        check(last(placement) == PanZoomPlacement::FitAroundCenter,
              "Center mode zooms by span around the radio's centre");
    }
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::scrollF(backend);
        QSignalSpy placement(&backend, &IRadioBackend::panZoomPlacementChanged);
        Access::deliver(backend, frequencyEcho(14'050'000));
        Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));
        check(last(placement) == PanZoomPlacement::CenterAllocation,
              "SCROLL-F centres the allocation");
    }
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::scrollF(backend);
        Access::fixedView(backend);
        QSignalSpy placement(&backend, &IRadioBackend::panZoomPlacementChanged);
        Access::deliver(backend, frequencyEcho(14'050'000));
        Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000, 0xB6, 0x01));
        Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x01}));
        check(last(placement) == PanZoomPlacement::Unavailable,
              "a Fixed on the operator's slot 1 makes band/segment zoom unavailable");
    }
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::scrollF(backend);
        Access::fixedView(backend);
        QSignalSpy placement(&backend, &IRadioBackend::panZoomPlacementChanged);
        Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
        Access::deliver(backend, frequencyEcho(14'050'000));
        Access::deliver(backend, *scopeEdgeSweep(12'000'000, 13'000'000, 0xB6, 0x01));
        check(last(placement) == PanZoomPlacement::CenterAllocation,
              "our Fixed on slot 4 centres the allocation");
        Access::forget(backend);
        backend.setPanCenter(QStringLiteral("0"), 14'047'500.0, IRadioBackend::PanCenterIntent::Range);
        backend.setPanBandwidth(QStringLiteral("0"), 45'000.0);
        Access::settleScope(backend);
        const auto edges = edgeWrites(Access::issued(backend));
        check(edges.size() == 1 && edges.front().slot == 4
                  && edges.front().lowerHz <= 14'025'000 && edges.front().upperHz >= 14'070'000
                  && edges.front().upperHz - edges.front().lowerHz == 45'000,
              "a centred zoom from a window at 12-13 MHz shows 14.025-14.070 MHz");
    }
}

// An edge-pan that carries the VFO across an edge-range boundary takes the
// window with it: the Drag centre is placed in the VFO's range, not the one on
// screen. A pan drag (no VFO motion) still stops at the boundary.
void testScrollFEdgePanCrossesRangeBoundary()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::deliver(backend, frequencyEcho(7'990'000));
    Access::deliver(backend, *scopeEdgeSweep(7'961'000, 8'000'000));

    // Edge-pan tick: the GUI tunes to 8.005 (range 05), then asks for a centre
    // just past the window, exactly as MainWindow's edgePanTuneRequested does.
    Access::forget(backend);
    backend.setSliceFrequency(0, 8'005'000.0);
    backend.setPanCenter(QStringLiteral("0"), 7'990'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    auto edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().range == 5 && edges.front().lowerHz == 8'000'000,
          "an edge-pan tracking a VFO that crossed 8.000 MHz writes the range-05 window");
    check(edges.size() == 1 && edges.front().lowerHz <= 8'005'000 - 2'000
              && edges.front().upperHz >= 8'005'000 + 2'000,
          "and that window holds the VFO");

    // A pan drag with no VFO motion stays in the shown range and stops at 8.000.
    // The radio reports the VFO back at 7.990 after our last tune (8.005), so
    // that tune is no longer the VFO and this Drag tracks nothing.
    // The radio showed the range-05 window the edge-pan wrote, then the VFO
    // came back to 7.990 and the radio paged to a range-04 window.
    Access::deliver(backend, *scopeEdgeSweep(8'000'000, 8'039'000));
    Access::ageCommandedTune(backend, 1);
    Access::deliver(backend, frequencyEcho(7'990'000));
    Access::deliver(backend, *scopeEdgeSweep(7'961'000, 8'000'000));
    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 8'050'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    edges = edgeWrites(Access::issued(backend));
    // The request clamps into the shown range, to 7.961-8.000: the window
    // already on screen, so the flush deduplicates it and nothing is sent.
    // That is the stop at the boundary, asserted as the no-write it is.
    check(edges.empty(), "a pan drag with the VFO at 7.990 cannot take the window past 8.000: "
                         "the clamped window is the one on screen, so nothing is written");
    check(!any(Access::issued(backend), [](const CivFrame& f) {
              return f.cmd == cmd::kSetFreq || f.cmd == cmd::kSetFreqTrx;
          }),
          "and the pan drag did not retune");
}

// Synthetic IC-7110 fixtures from A7894-4J. Assert what actually entered the
// scheduler, including its selector byte; generic FB carries no such identity.
bool containsRegister(const std::vector<CivFrame>& frames, std::uint8_t command,
                      std::uint8_t selector, const std::vector<std::uint8_t>& payload = {})
{
    return any(frames, [&](const CivFrame& f) {
        return f.cmd == command && f.hasSub && f.sub == selector && f.data == payload;
    });
}

void testIc7110MainVfoAndSelectedBand()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7110");
    Access::sendConnectReadBurst(backend);
    const auto startup = Access::issued(backend);
    check(containsRegister(startup, 0x25, 0) && containsRegister(startup, 0x26, 0)
              && containsRegister(startup, 0x07, 0xD2) && containsRegister(startup, 0x16, 0x59)
              && containsRegister(startup, 0x1A, 0x05, {0x01, 0x22}),
          "IC-7110 startup reads the selected MAIN VFO, hardware focus, dualwatch and Wi-Fi output");
    check(!any(startup, [](const CivFrame& f) {
              return f.cmd == 0x29 || (f.cmd == 0x07 && (f.sub == 0xC2 || f.sub == 0xD0
                  || f.sub == 0xD1 || f.sub == 0xB0 || !f.data.empty()))
                  || ((f.cmd == 0x25 || f.cmd == 0x26) && f.sub == 1);
          }), "IC-7110 startup leaves hardware focus, MAIN/SUB exchange and other VFO alone");
    Access::scopeStartup(backend);
    Access::forget(backend);
    backend.setSliceMode(0, QStringLiteral("LSB"));
    check(writes(Access::issued(backend), 0x26, {}).empty(),
          "IC-7110 waits for the active VFO filter before writing a mode");
    Access::deliver(backend, frame(0x07, 0xD2, {1})); // front-panel focus on SUB
    Access::deliver(backend, frame(0x27, 0x12, {0})); // the only displayed pan is MAIN
    Access::deliver(backend, frame(0x25, 0, encodeFreq(14'200'000)));
    Access::deliver(backend, frame(0x26, 0, {0x01, 0, 3}));
    check(Access::frequency(backend) == 14'200'000
              && backend.profileMap().value("selectedBand").toInt() == 1,
          "the selected MAIN VFO is readable while the front panel controls SUB");

    QSignalSpy slice(&backend, &IRadioBackend::sliceChanged);
    Access::deliver(backend, frame(0x25, 1, encodeFreq(14'300'000)));
    Access::deliver(backend, frame(0x26, 1, {0x02, 0, 1}));
    Access::deliver(backend, frame(0x25, 0, encodeFreq(7'200'000)), 1, 0xE1);
    Access::deliver(backend, frequencyEcho(145'100'000));
    Access::deliver(backend, frame(0x01, {}, {0x05, 1}));
    check(Access::frequency(backend) == 14'200'000 && slice.isEmpty(),
          "other MAIN VFO, foreign-controller and untagged reports cannot relabel a slice");

    Access::forget(backend);
    backend.setSliceFrequency(1, 145'200'000);
    backend.setSliceMode(1, QStringLiteral("FM"));
    check(Access::issued(backend).empty(), "a direct SUB edit cannot write to MAIN");
    backend.setSliceFrequency(0, 14'250'000);
    backend.setSliceMode(0, QStringLiteral("LSB"));
    const auto changes = Access::issued(backend);
    check(containsRegister(changes, 0x25, 0, encodeFreq(14'250'000))
              && containsRegister(changes, 0x26, 0, {0x00, 0, 3}),
          "MAIN tuning and mode use selector 00 and preserve the radio-confirmed filter");

    TxTestAuthority authority;
    backend.setTransmitContext(authority.context);
    Access::forget(backend);
    backend.setKeying(true, authority.operation);
    backend.setTune(true, 10, authority.operation);
    QSignalSpy errors(&backend, &IRadioBackend::extensionError);
    backend.invokeExtension("icom", "civ.send", 5, "1c 00 01");
    check(!any(Access::issued(backend), keysTransmitter) && !Access::tuning(backend)
              && errors.size() == 1 && errors.first().at(0).toULongLong() == 5,
          "IC-7110 RX bring-up refuses PTT, TUNE and raw keying even with a current TX grant");
}

void testIc7110RegionalReadbackAndTune()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7110");
    Access::deliver(backend, frame(0x27, 0x12, {0}));
    Access::deliver(backend, frame(0x25, 0, encodeFreq(145'990'000)));
    QSignalSpy slices(&backend, &IRadioBackend::sliceChanged);
    QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
    Access::deliver(backend, frame(0x25, 0, encodeFreq(147'000'000)));
    check(Access::frequency(backend) == 147'000'000 && slices.size() == 1
              && qvariant_cast<SliceDelta>(slices.first().at(1)).frequency == 147.0
              && warnings.size() == 1 && warnings.first().at(0).toString().contains("IC-7110 region"),
          "an out-of-region MAIN readback updates the slice and points to the region setting");
    Access::deliver(backend, frame(0x25, 0, encodeFreq(445'000'000)));
    auto malformed = encodeFreq(147'000'000);
    malformed[0] = 0xFA;
    Access::deliver(backend, frame(0x25, 0, malformed));
    Access::deliver(backend, frame(0x25, 0, encodeFreq(450'000'001)));
    check(Access::frequency(backend) == 445'000'000 && slices.size() == 2 && warnings.size() == 1,
          "another plausible readback publishes without repeating the warning; malformed or implausible replies do not");

    Access::forget(backend);
    backend.setSliceFrequency(0, 147'000'000);
    check(!containsRegister(Access::issued(backend), 0x25, 0, encodeFreq(147'000'000)),
          "the same out-of-region frequency remains unavailable for app tuning");
}

void testIc7110RapidMainVfoEdits()
{
    for (const bool expire : {false, true}) {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7110");
        Access::scopeStartup(backend);
        Access::deliver(backend, frame(0x27, 0x12, {0}));
        Access::deliver(backend, frame(0x26, 0, {0x01, 0, 3})); // USB/FIL3
        Access::forget(backend);
        backend.setSliceMode(0, QStringLiteral("LSB"));
        Access::pumpNextSlot(backend);
        backend.setSliceMode(0, QStringLiteral("FM"));
        backend.setSliceMode(0, QStringLiteral("USB"));
        backend.setSliceFilterPreset(0, 2);
        backend.setSliceFilterPreset(0, 1);
        const auto first = writes(Access::issued(backend), 0x26, 0);
        check(first.size() == 1 && first.front().data == std::vector<std::uint8_t>{0x00, 0, 3},
              "rapid mode/filter edits wait for the first compound write to read back");
        Access::forgetSent(backend);
        Access::deliver(backend, frame(kCivOk, {}, {}));
        Access::pumpConfirmation(backend);
        check(writes(Access::issued(backend), 0x26, 0).empty(),
              "a generic ACK never releases a compound edit");
        if (expire) { Access::expireMainVfoEdit(backend); }
        Access::deliver(backend, frame(0x26, 0, {0x00, 0, 3})); // LSB/FIL3
        const auto next = writes(Access::issued(backend), 0x26, 0);
        if (expire) {
            check(next.empty(), "a late readback discards expired follow-up edits");
        } else {
            check(next.size() == 1 && next.front().data == std::vector<std::uint8_t>{0x01, 0, 1},
                  "confirmed LSB issues exactly one follow-up for the final USB and FIL1 edits");
            Access::pumpNextSlot(backend);
            Access::forgetSent(backend);
            Access::deliver(backend, frame(kCivNg, {}, {}));
            Access::pumpConfirmation(backend);
            Access::deliver(backend, frame(0x26, 0, {0x00, 0, 3}));
            check(writes(Access::issued(backend), 0x26, 0).empty(),
                  "a refused final edit does not replay on the next radio readback");
        }
    }
}

void testIc7110DualwatchAndScopeSource()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7110");
    Access::scopeStartup(backend);
    Access::forget(backend);
    const auto initial = backend.profileMap();
    check(initial.contains("dualWatch") && initial.value("dualWatch").isNull()
              && initial.contains("scopeSource") && initial.value("scopeSource").isNull(),
          "IC-7110 dualwatch and scope source start unknown");
    QSignalSpy errors(&backend, &IRadioBackend::extensionError);
    backend.invokeExtension("icom", "scope.reference", 4, 4.5);
    check(errors.size() == 1 && Access::issued(backend).empty(),
          "a scope write requires an observed source");
    Access::deliver(backend, frame(0x16, 0x59, {0}));
    backend.invokeExtension("icom", "receiver.dualwatch", 2, "on");
    Access::pumpNextSlot(backend);
    Access::deliver(backend, frame(kCivOk, {}, {}));
    Access::pumpNextSlot(backend);
    const auto watch = Access::issued(backend);
    check(containsRegister(watch, 0x16, 0x59, {1}) && containsRegister(watch, 0x16, 0x59)
              && !backend.profileMap().value("dualWatch").toBool(),
          "dualwatch writes 16 59 01 and reads it back; FB alone cannot turn it on");
    Access::deliver(backend, frame(0x16, 0x59, {1}));
    Access::deliver(backend, frame(0x16, 0x59, {2}));
    check(backend.profileMap().value("dualWatch").toBool(),
          "a valid radio confirmation enables dualwatch; an invalid one leaves it intact");

    QSignalSpy spectrum(&backend, &IRadioBackend::spectrumFrameReady);
    const auto main = *scopeEdgeSweep(14'100'000, 14'200'000, 0xBA, 0x01, 0);
    const auto sub = *scopeEdgeSweep(145'100'000, 145'200'000, 0xBA, 0x01, 1);
    Access::deliver(backend, frame(0x27, 0x12, {0}));
    Access::deliver(backend, main);
    check(spectrum.size() == 1 && backend.profileMap().value("scopeFrameSource") == 0,
          "a MAIN-tagged sweep publishes on the confirmed MAIN scope");
    Access::forget(backend);
    QSignalSpy refusal(&backend, &IRadioBackend::configurationWarning);
    backend.invokeExtension("icom", "scope.source", 3, "sub");
    Access::pumpNextSlot(backend);
    Access::deliver(backend, frame(kCivNg, {}, {}));
    check(refusal.size() == 1 && refusal.first().at(0).toString().contains("scope-source request")
              && backend.profileMap().value("scopeSource") == 0,
          "a scope-source refusal is reported and preserves the radio-confirmed source");
    Access::forget(backend);
    backend.invokeExtension("icom", "scope.source", 3, "sub");
    Access::pumpNextSlot(backend);
    Access::deliver(backend, frame(kCivOk, {}, {}));
    Access::pumpNextSlot(backend);
    const auto change = Access::issued(backend);
    check(containsRegister(change, 0x27, 0x12, {1}) && containsRegister(change, 0x27, 0x12)
              && backend.profileMap().value("scopeSource") == 0,
          "scope source writes 27 12 01 and awaits a data-bearing source readback");
    QSignalSpy sliceContext(&backend, &IRadioBackend::sliceChanged);
    QSignalSpy sourceMessages(&backend, &IRadioBackend::configurationWarning);
    Access::deliver(backend, frame(0x27, 0x12, {1}));
    check(sliceContext.size() == 1 && qvariant_cast<SliceDelta>(sliceContext.last().at(1)).inCapture == false
              && qvariant_cast<SliceDelta>(sliceContext.last().at(1)).txSlice == false
              && sourceMessages.size() == 1 && sourceMessages.last().at(0).toString().contains("SUB scope preview"),
          "SUB preview identifies its source and marks the MAIN slice out of capture and RX-only");
    Access::deliver(backend, frame(0x27, 0x12, {2}));
    Access::ageScopeSelector(backend, 2000);
    Access::deliver(backend, main); // late old-source packet after hardware confirmation
    const auto waiting = backend.profileMap();
    check(waiting.value("scopeSource") == 1 && waiting.value("scopeFrameSource").isNull()
              && spectrum.size() == 1,
          "a late MAIN sweep cannot fill the newly selected SUB scope");
    auto malformed = sub;
    malformed.data.back() = 161;
    Access::deliver(backend, malformed);
    auto outOfRange = sub;
    outOfRange.data.resize(15);
    outOfRange.data[14] = 1;
    malformed = outOfRange;
    malformed.data[2] = 0x11;
    Access::deliver(backend, malformed);
    malformed = outOfRange;
    malformed.data.push_back(0);
    Access::deliver(backend, malformed);
    check(spectrum.size() == 1 && backend.profileMap().value("scopeFrameSource").isNull(),
          "out-of-range amplitudes, USB divisions and surplus OOR bytes cannot confirm a Wi-Fi scope");
    Access::deliver(backend, sub);
    check(spectrum.size() == 2 && spectrum.last().at(0).toInt() == 0
              && spectrum.last().at(1).toByteArray().size() == 475 * sizeof(float)
              && backend.profileMap().value("scopeFrameSource") == 1,
          "SUB sends 475 native bins to the same pan after its first matching sweep");
    Access::deliver(backend, outOfRange);
    check(spectrum.size() == 3 && backend.profileMap().value("scopeFrameSource") == 1,
          "a header-only out-of-range Wi-Fi sweep still identifies the selected scope");
    Access::forget(backend);
    backend.setSliceFrequency(0, 145'180'000);
    backend.setPanCenter(QStringLiteral("0"), 145'180'000, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    check(writes(Access::issued(backend), 0x25, {}).empty()
              && writes(Access::issued(backend), cmd::kSetFreq, {}).empty(),
          "a SUB display gesture cannot tune MAIN");
    Access::deliver(backend, frame(0x27, 0x12, {0}));
    check(!sliceContext.isEmpty() && qvariant_cast<SliceDelta>(sliceContext.last().at(1)).inCapture == true
              && qvariant_cast<SliceDelta>(sliceContext.last().at(1)).txSlice == false
              && sourceMessages.last().at(0).toString().contains("MAIN scope selected"),
          "returning to MAIN restores the slice and replaces the preview notice");
}

void testIc7110SourceChangeRetiresGestures()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7110");
    Access::scopeStartup(backend);
    Access::deliver(backend, frame(0x27, 0x12, {0}));
    Access::deliver(backend, frame(0x26, 0, {0x01, 0, 1}));
    Access::deliver(backend, *scopeSweep(14'100'000, 50'000));
    Access::forget(backend);

    // A reported scope change can arrive from the front panel while an
    // operator gesture awaits FB/FA. Other gestures queue behind it.
    backend.setPanScopeMode(QStringLiteral("0"), 0);
    Access::pumpNextSlot(backend);
    check(Access::inFlightKey(backend) == "scope.mode", "MAIN scope-mode write is in flight");
    backend.setPanBandwidth(QStringLiteral("0"), 200'000.0);
    backend.setSliceFrequency(0, 14'225'000);
    backend.setSliceMode(0, QStringLiteral("LSB"));
    backend.invokeExtension("icom", "scope.reference", 5, -4.5);
    const auto pending = Access::issued(backend);
    check(!writes(pending, 0x25, 0).empty() && !writes(pending, 0x26, 0).empty()
              && !writes(pending, 0x27, 0x15).empty() && !writes(pending, 0x27, 0x19).empty(),
          "MAIN tune, mode, zoom and REF wait behind the first write");

    Access::forgetSent(backend);
    Access::deliver(backend, frame(0x27, 0x12, {1}));
    Access::deliver(backend, frame(kCivNg, {}, {}));
    Access::settle(backend);
    const auto remaining = Access::issued(backend);
    check(Access::scopeModesOffered(backend)
              && writes(remaining, 0x25, 0).empty() && writes(remaining, 0x26, 0).empty()
              && !any(remaining, [](const CivFrame& f) {
                  return f.cmd == 0x27 && f.sub >= 0x14 && f.data.size() > 1;
              }),
          "a source change retires queued MAIN writes and an old NG cannot reconfigure SUB");

    QSignalSpy modes(&backend, &IRadioBackend::panScopeModeChanged);
    Access::deliver(backend, frame(0x27, 0x14, {1, 3}));
    Access::deliver(backend, *scopeEdgeSweep(145'000'000, 145'100'000, 0xBA, 3, 1));
    Access::deliver(backend, frame(0x27, 0x12, {1}));
    check(modes.size() == 1, "a repeated scope-source report and matching sweep publish Scroll-F once");
}

void testIc705IdentityGatesAudioAndTxSlice()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::forgetIdentity(backend);
    QSignalSpy changed(&backend, &IRadioBackend::sliceChanged);
    QSignalSpy monitor(&backend, &IRadioBackend::audioFrameReady);
    const std::vector<float> mono(4096, 0.25f);

    Access::sessionConnected(backend);
    Access::audio(backend, mono);
    check(std::ranges::any_of(changed, [](const auto& signal) {
              return qvariant_cast<SliceDelta>(signal.at(1)).txSlice == false;
          }) && std::ranges::none_of(changed, [](const auto& signal) {
              return qvariant_cast<SliceDelta>(signal.at(1)).txSlice == true;
          }) && monitor.isEmpty(),
          "an unidentified IC-705 has neither receive audio nor an assigned TX slice");
    Access::deliver(backend, frame(0x19, 0, {0xA4}));
    Access::audio(backend, mono);
    check(std::ranges::any_of(changed, [](const auto& signal) {
              return qvariant_cast<SliceDelta>(signal.at(1)).txSlice == true;
          }) && !monitor.isEmpty(),
          "IC-705 identification restores receive audio and assigns its TX slice");
}

void testIc7110MonitorAudio()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7110");
    Access::forgetIdentity(backend);
    Access::sessionConnected(backend);
    QSignalSpy monitor(&backend, &IRadioBackend::audioFrameReady);
    QSignalSpy slices(&backend, &IRadioBackend::sliceAudioFrameReady);
    const std::vector<float> mono(4096, 0.25f);
    Access::audio(backend, mono);
    check(monitor.isEmpty() && slices.isEmpty(), "unidentified Wi-Fi audio waits for CI-V identity");
    Access::deliver(backend, frame(0x19, 0, {0xBA}));
    Access::deliver(backend, frame(0x1A, 0x05, {0x01, 0x14, 0})); // IC-705 output item
    Access::audio(backend, mono);
    check(monitor.isEmpty() && slices.isEmpty() && backend.profileMap().value("lanOutput") == -1,
          "an unrelated model's AF setting cannot qualify IC-7110 Wi-Fi audio");
    Access::deliver(backend, frame(0x1A, 0x05, {0x01, 0x22, 0}));
    Access::audio(backend, mono);
    check(!monitor.isEmpty() && slices.isEmpty() && backend.profileMap().value("lanOutput") == 0,
          "confirmed AF reaches the monitor while receiver attribution remains unknown");
    const auto previous = monitor.size();
    Access::deliver(backend, frame(0x1A, 0x05, {0x01, 0x22, 1}));
    Access::audio(backend, mono);
    check(monitor.size() == previous && slices.isEmpty() && backend.profileMap().value("lanOutput") == 1,
          "a front-panel switch to Wi-Fi IF stops monitor audio");

    const auto rows = backend.controlMap();
    const auto row = std::ranges::find_if(rows, [](const QVariant& v) {
        return v.toMap().value("id") == QStringLiteral("audio.output");
    });
    check(row != rows.end() && row->toMap().value("wiring") == QStringLiteral("decode-only")
              && row->toMap().value("civ") == QStringLiteral("1a 05"),
          "the IC-7110 registry exposes Wi-Fi output as a read-only SET item");
}

// IC-9700 Dual scope interleaves MAIN and SUB sweeps: the pan follows the scope
// it is on and drops the other's, so its edge state is not reset every sweep.
void testDualScopeFollowsOneScope()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    Access::scrollF(backend);
    Access::deliver(backend, frequencyEcho(145'500'000));
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, *scopeEdgeSweep(145'400'000, 145'600'000, 0xA2));
    Access::forget(backend);
    QSignalSpy frames(&backend, &IRadioBackend::spectrumFrameReady);
    for (int i = 0; i < 10; ++i) {
        Access::deliver(backend, *scopeEdgeSweep(430'000'000, 430'200'000, 0xA2, 0x03, 0x01));
        Access::deliver(backend, *scopeEdgeSweep(145'400'000, 145'600'000, 0xA2, 0x03, 0x00));
    }
    check(!any(Access::issued(backend), [](const CivFrame& f) {
              return f.cmd == cmd::kScope && f.hasSub && !f.data.empty() && f.data[0] == 0x01;
          }),
          "Dual scope: SUB's interleaved sweeps trigger no SUB reads or writes");
    check(frames.size() == 10, "and only MAIN's ten sweeps reach the panadapter");
    backend.setPanCenter(QStringLiteral("0"), 145'480'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    check(edgeWrites(Access::issued(backend)).size() == 1,
          "and a drag on MAIN still writes its window (slot 4 was not forgotten)");
}

// IC-9700: when the radio starts streaming the other scope, its mode is read
// and kept or initialised exactly as at startup, never overwritten with ours.
void testScopeSelectorChangeReadsTheOtherScope()
{
    const auto modeWritesTo = [](const std::vector<CivFrame>& frames, std::uint8_t selector) {
        std::vector<CivFrame> out;
        for (const CivFrame& f : writes(frames, cmd::kScope, scope::kMode)) {
            if (f.data.size() == 2 && f.data[0] == selector) {
                out.push_back(f);
            }
        }
        return out;
    };
    const auto modeReadOf = [](const std::vector<CivFrame>& frames, std::uint8_t selector) {
        return any(frames, [&](const CivFrame& f) {
            return f.cmd == cmd::kScope && f.hasSub && f.sub == scope::kMode
                && f.data.size() == 1 && f.data[0] == selector;
        });
    };
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    Access::scrollF(backend);
    Access::deliver(backend, frequencyEcho(145'500'000));
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x00, 0x04}));
    Access::deliver(backend, *scopeEdgeSweep(145'400'000, 145'600'000, 0xA2));

    // The front panel switches to SUB: MAIN falls silent, then selector 01 arrives.
    Access::forget(backend);
    Access::ageScopeSelector(backend, 2000);
    Access::deliver(backend, *scopeEdgeSweep(430'000'000, 430'200'000, 0xA2, 0x01, 0x01));
    check(modeReadOf(Access::issued(backend), 0x01) && modeWritesTo(Access::issued(backend), 0x01).empty(),
          "a MAIN->SUB switch reads SUB's mode before writing anything");
    // SUB answers Fixed: kept.
    Access::forget(backend);
    Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x01, 0x01}));
    check(modeWritesTo(Access::issued(backend), 0x01).empty(),
          "a SUB scope the operator left in Fixed is kept, not forced to SCROLL-F");
    // SUB's slot is unread for one round trip: MAIN's slot 4 must not carry
    // over, or a SUB Fixed on an operator slot would be ours for that moment.
    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 430'050'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    check(edgeWrites(Access::issued(backend)).empty() && slotSelects(Access::issued(backend)).empty(),
          "before SUB's slot reply its Fixed window is not ours: a drag writes nothing");
    // Back to MAIN, which answers the mode read with Center before any of its
    // sweeps arrive (the read is queued on the switch): initialised, on MAIN only.
    // The sweep's own mode byte (Center) is a mode report, so the init
    // write may ride on it or on the 27 14 reply; count both together.
    Access::forget(backend);
    Access::ageScopeSelector(backend, 2000);
    Access::deliver(backend, *scopeEdgeSweep(145'400'000, 145'600'000, 0xA2, 0x00, 0x00));
    check(modeReadOf(Access::issued(backend), 0x00), "a SUB->MAIN switch reads MAIN's mode");
    Access::deliver(backend, frame(cmd::kScope, scope::kMode, {0x00, 0x00}));
    const auto toMain = modeWritesTo(Access::issued(backend), 0x00);
    check(toMain.size() == 1 && toMain.front().data[1] == 0x03
              && modeWritesTo(Access::issued(backend), 0x01).empty(),
          "a scope found in Center is initialised to SCROLL-F on that scope alone");
}

void testSubScopeKeepsItsWindowOnMainReveal()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    Access::scrollF(backend);
    Access::deliver(backend, frequencyEcho(145'008'457));
    QSignalSpy notices(&backend, &IRadioBackend::configurationWarning);
    const CivFrame center = *scopeEdgeSweep(445'500'000, 500'000, 0xA2, 0x00, 0x01);
    Access::deliver(backend, center);
    const auto modes = writes(Access::issued(backend), cmd::kScope, scope::kMode);
    check(modes.size() == 1 && modes.front().data.size() == 1 && modes.front().data[0] == 0x01
              && slotSelects(Access::issued(backend)).empty(),
          "an initial SUB sweep in Center reads its mode and keeps its preset");
    check(notices.size() == 1 && notices.first().at(0).toString().contains(QStringLiteral("SUB scope")),
          "connecting on SUB identifies the displayed scope");
    const CivFrame sub = *scopeEdgeSweep(445'000'000, 446'000'000, 0xA2, 0x03, 0x01);
    Access::deliver(backend, sub);
    Access::deliver(backend, frame(cmd::kScope, scope::kEdgeNumber, {0x01, 0x04}));
    QSignalSpy frames(&backend, &IRadioBackend::spectrumFrameReady);
    QSignalSpy pan(&backend, &IRadioBackend::panCenterBandwidthChanged);
    Access::deliver(backend, sub);
    const QByteArray original = frames.isEmpty() ? QByteArray{} : frames.last().at(1).toByteArray();
    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 145'058'000.0, IRadioBackend::PanCenterIntent::Range);
    backend.setPanBandwidth(QStringLiteral("0"), 200'000.0);
    Access::settleScope(backend);
    frames.clear();
    pan.clear();
    Access::deliver(backend, sub);
    check(edgeWrites(Access::issued(backend)).empty() && slotSelects(Access::issued(backend)).empty(),
          "a 2 m reveal cannot write a 2 m edge window onto the 70 cm SUB scope");
    check(frames.size() == 1 && !original.isEmpty() && frames.last().at(1).toByteArray() == original,
          "the SUB sweep keeps its measured bins after a cross-band reveal");
    check(!pan.isEmpty() && pan.last().at(1).toDouble() == 445.5
              && pan.last().at(2).toDouble() == 1.0,
          "the pan keeps the SUB sweep's frequency axis");

    Access::forget(backend);
    backend.setPanCenter(QStringLiteral("0"), 445'480'000.0, IRadioBackend::PanCenterIntent::Drag);
    Access::settleScope(backend);
    const auto edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().range == 2,
          "a pan drag within the displayed SUB band still writes its own range");
}

// A VFO move AetherSDR did not command (the dial) is followed; our own is not.
void testScrollFFollowsTheDial()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    Access::scrollF(backend);
    Access::deliver(backend, frequencyEcho(14'050'000));
    Access::deliver(backend, *scopeEdgeSweep(14'000'000, 14'100'000));

    Access::forget(backend);
    backend.setSliceFrequency(0, 14'095'000.0);
    Access::deliver(backend, frequencyEcho(14'095'000));
    Access::settleScope(backend);
    check(edgeWrites(Access::issued(backend)).empty(),
          "the echo of our own tune does not move the window (the GUI places it)");

    Access::forget(backend);
    Access::deliver(backend, frequencyEcho(14'097'000));
    Access::settleScope(backend);
    const auto edges = edgeWrites(Access::issued(backend));
    check(edges.size() == 1 && edges.front().upperHz == 14'122'000,
          "a dial move into the edge zone pans so the VFO sits 25 % inside");
}

void testCwProfileQualification()
{
    using Field = TransmitControlRequest::Field;
    for (const IcomModel& model : knownModels()) {
        IcomCivBackend backend;
        const std::string name(model.name);
        Access::prepare(backend, name.c_str());
        const RadioCapabilities caps = backend.capabilities();
        const bool enabled = model.civAddress != 0xBA;
        check(caps.hasRadioSideCwKeyer == enabled && caps.cwTextMaxMessageChars == 30
                  && caps.cwTextMinWpm == 6 && caps.cwTextMaxWpm == 48
                  && caps.cwTextHasStoredMacros == enabled
                  && caps.cwStoredMacrosControl.has_value() == enabled
                  && (!enabled || (caps.cwStoredMacrosControl->slotCount == 8
                                   && caps.cwStoredMacrosControl->maxMacroChars == 30
                                   && caps.cwStoredMacrosControl->memoryPrefix == QStringLiteral("M")
                                   && caps.cwStoredMacrosControl->allowedCharacters.contains(QLatin1Char('*'))
                                   && !caps.cwStoredMacrosControl->allowedCharacters.contains(QLatin1Char('+'))
                                   && caps.cwStoredMacrosControl->lazyLoad
                                   && !caps.cwStoredMacrosControl->supportsDelay
                                   && !caps.cwStoredMacrosControl->supportsQsk
                                   && !caps.cwStoredMacrosControl->supportsSpeedStep)),
              (name + " CWK availability, stored-macro shape, and limits").c_str());
        const auto expected = enabled ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
        check(backend.requestTransmitControl({Field::CwSpeed, 28}) == expected
                  && backend.requestTransmitControl({Field::CwBreakIn, true}) == expected,
              (name + " CW speed and break-in follow the TX-qualified profile").c_str());
        check(backend.requestTransmitControl({Field::CwPitch, 600}) == ReceiveDispatch::Dispatched,
              (name + " accepts the documented CW pitch control").c_str());
        if (!enabled) {
            const auto issued = Access::issued(backend);
            check(issued.size() == 2 && writes(issued, cmd::kLevel, level::kCwPitch).size() == 1
                      && std::ranges::all_of(issued, [](const CivFrame& frame) {
                          return frame.cmd == cmd::kLevel && frame.hasSub && frame.sub == level::kCwPitch;
                      }),
                  "the receive-only IC-7110 emits only the pitch write and readback");
            Access::forget(backend);
            TxTestAuthority authority;
            check(!backend.sendCwText(QStringLiteral("CQ"), authority.operation).isEmpty()
                      && Access::issued(backend).empty(),
                  "the receive-only IC-7110 refuses CW text and emits no text command");
        }
        Access::forget(backend);
        Access::deliver(backend, frame(cmd::kReadId, 0, {0x01}));
        const auto stops = writes(Access::issued(backend), cmd::kCwMessage, std::nullopt);
        check(!backend.capabilities().hasRadioSideCwKeyer && stops.size() == (enabled ? 1u : 0u)
                  && (stops.empty() || (stops.front().to == model.civAddress
                      && stops.front().data == std::vector<std::uint8_t>{0xff})),
              (name + " identity withdrawal stops only an enabled keyer").c_str());
    }
}

// CW text keyer limits: rejected text emits nothing; 30 characters fit.
void testCwTextLimits()
{
    TxTestAuthority authority;
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    const RadioCapabilities caps = backend.capabilities();
    check(caps.cwTextMaxMessageChars == 30 && caps.cwTextMinWpm == 6 && caps.cwTextMaxWpm == 48,
          "CWK publishes its 30-character, 6..48 WPM limits");
    check(!backend.sendCwText(QStringLiteral("CQ ♥ TEST"), authority.operation).isEmpty(),
          "non-Latin-1 CW text is rejected, not rewritten");
    check(!backend.sendCwText(QStringLiteral("CQ*TEST"), authority.operation).isEmpty(),
          "a Latin-1 character outside the CWK set is rejected");
    check(!backend.sendCwText(QString(31, QLatin1Char('A')), authority.operation).isEmpty(),
          "a 31-character message is rejected");
    check(writes(Access::issued(backend), cmd::kCwMessage, std::nullopt).empty(),
          "a rejected message emits no CI-V frame");
    check(backend.sendCwText(QString(30, QLatin1Char('A')), authority.operation).isEmpty(),
          "a 30-character message is accepted");
    const auto sent = writes(Access::issued(backend), cmd::kCwMessage, std::nullopt);
    check(sent.size() == 1 && sent.front().data.size() == 30,
          "as exactly one bounded command 17 frame");
}

void testCwMemoryKeyerLazyPollingAndWrites()
{
    using Field = CwTextRequest::Field;
    for (const IcomModel& model : knownModels()) {
        IcomCivBackend backend;
        const std::string name(model.name);
        Access::prepare(backend, name.c_str());
        const bool enabled = model.civAddress != 0xBA;

        // Lazy polling: connecting never emits 1A 02 frames on its own.
        check(writes(Access::issued(backend), cmd::kSetting, settingSub::kKeyerMemory).empty(),
              (name + " emits no 1A 02 frames before lazy refresh").c_str());

        const ReceiveDispatch refresh = backend.requestCwTextControl(
            {Field::RefreshMacros}, {{}, false}, [] { return true; });
        check(refresh == (enabled ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported),
              (name + " RefreshMacros follows CWK availability").c_str());
        if (!enabled) {
            check(Access::issued(backend).empty(),
                  "receive-only IC-7110 emits no 1A 02 frames on RefreshMacros");
            continue;
        }
        const auto issued = Access::issued(backend);
        const auto memReads = writes(issued, cmd::kSetting, settingSub::kKeyerMemory);
        check(memReads.size() == 8, (name + " RefreshMacros queues 8 1A 02 reads").c_str());
        bool slotsMatch = memReads.size() == 8;
        for (std::size_t i = 0; i < memReads.size(); ++i) {
            slotsMatch = slotsMatch && memReads[i].to == model.civAddress
                && memReads[i].data == std::vector<std::uint8_t>{static_cast<std::uint8_t>(i + 1)};
        }
        check(slotsMatch, (name + " 1A 02 reads address M1..M8 in order").c_str());
    }

    // The storage format is wider than a single outbound CW message.
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7610");
    QVector<CwxStatusDelta> observed;
    QObject::connect(&backend, &IRadioBackend::cwxStatusObserved,
                     [&observed](const CwxStatusDelta& delta) { observed.push_back(delta); });

    std::vector<std::uint8_t> longPayload{0x01};
    const std::string longMsg = "CQ CQ CQ DE K3SF K3SF K3SF PSE K EXTRA TEXT";
    longPayload.insert(longPayload.end(), longMsg.begin(), longMsg.end());
    Access::deliver(backend, frame(cmd::kSetting, settingSub::kKeyerMemory, longPayload));
    check(observed.size() == 1
              && observed.back().macros.value(QStringLiteral("macro1"))
                     == std::pair<int, QString>{0, QString::fromStdString(longMsg)},
          "1A 02 readback preserves the entire memory beyond the 30-character send limit");

    Access::deliver(backend, frame(cmd::kSetting, settingSub::kKeyerMemory, {0x08, ' '}));
    check(observed.size() == 2
              && observed.back().macros.value(QStringLiteral("macro8"))
                     == std::pair<int, QString>{7, QString()},
          "1A 02 space-only readback clears slot M8");

    Access::forget(backend);
    const QString oversized = QStringLiteral("cq de k3sf k3sf k3sf pse k 1234567890");
    check(backend.requestCwTextControl({Field::SaveMacro, 0, oversized}, {{}, false},
                                       [] { return true; }) == ReceiveDispatch::Unsupported
              && Access::issued(backend).empty(),
          "a long save is refused without emitting a shortened write");
    const ReceiveDispatch saveOk = backend.requestCwTextControl(
        {Field::SaveMacro, 0, oversized.left(30)}, {{}, false}, [] { return true; });
    check(saveOk == ReceiveDispatch::Dispatched,
          "SaveMacro on M1 dispatches via 1A 02");
    const auto saveFrames = writes(Access::issued(backend), cmd::kSetting, settingSub::kKeyerMemory);
    std::vector<std::uint8_t> expectedWrite{0x01};
    const std::string expectedText = "CQ DE K3SF K3SF K3SF PSE K 123";
    expectedWrite.insert(expectedWrite.end(), expectedText.begin(), expectedText.end());
    check(saveFrames.size() == 2 && saveFrames[0].data == expectedWrite
              && saveFrames[1].data == std::vector<std::uint8_t>{0x01},
          "a 30-character SaveMacro uppercases and schedules 1A 02 readback");

    Access::forget(backend);
    check(backend.requestCwTextControl({Field::SaveMacro, 8, QStringLiteral("CQ")}, {{}, false},
                                       [] { return true; }) == ReceiveDispatch::Unsupported
              && backend.requestCwTextControl({Field::SaveMacro, 0, QStringLiteral("CQ!")}, {{}, false},
                                              [] { return true; }) == ReceiveDispatch::Unsupported
              && backend.requestCwTextControl({Field::SaveMacro, 0, QStringLiteral("CQ")}, {{}, true},
                                              [] { return true; }) == ReceiveDispatch::Unsupported
              && Access::issued(backend).empty(),
          "SaveMacro rejects slot >= 8, unsupported characters, and keying commands");

    const auto cannotSave = [&backend] {
        return backend.requestCwTextControl({Field::SaveMacro, 0, QStringLiteral("CQ")}, {{}, false},
                                            [] { return true; }) == ReceiveDispatch::Unsupported
            && Access::issued(backend).empty();
    };
    Access::setRestoring(backend, true);
    check(cannotSave(), "a restore cannot report a dropped memory write as dispatched");
    Access::setRestoring(backend, false);
    Access::setStandby(backend, true);
    check(cannotSave(), "standby cannot report a dropped memory write as dispatched");
    Access::setStandby(backend, false);

    // End-to-end lazy reads and refusals through the real model and CI-V scheduler.
    RadioModel radio;
    auto owned = std::make_unique<IcomCivBackend>();
    IcomCivBackend* raw = owned.get();
    Access::prepare(*raw, "IC-7610");
    radio.setBackendForTest(std::move(owned), QStringLiteral("icom"));
    SliceDelta cwSlice;
    cwSlice.frequency = 7.020;
    cwSlice.mode = QStringLiteral("CW");
    cwSlice.panId = QStringLiteral("0");
    cwSlice.txSlice = true;
    radio.emitBackendSliceChangedForTest(0, cwSlice);
    emit raw->capabilitiesChanged();
    Access::forget(*raw);

    // Pressing F1 before lazy load triggers RefreshMacros and emits rejection without keying.
    QString rejected;
    QObject::connect(&radio.cwxModel(), &CwxModel::requestRejected,
                     [&rejected](const QString& reason) { rejected = reason; });
    radio.cwxModel().sendMacro(1);
    check(!rejected.isEmpty()
              && writes(Access::issued(*raw), cmd::kSetting, settingSub::kKeyerMemory).size() == 8
              && writes(Access::issued(*raw), cmd::kCwMessage, std::nullopt).empty(),
          "F1 before lazy load triggers 1A 02 refresh without keying TX");

    Access::forget(*raw);
    const std::vector<std::uint8_t> m1Reply{0x01, 'C', 'Q', ' ', 'D', 'E', ' ', 'K', '3', 'S', 'F'};
    Access::deliver(*raw, frame(cmd::kSetting, settingSub::kKeyerMemory, m1Reply));
    CwxModel& keyer = radio.cwxModel();
    check(keyer.macro(0) == QLatin1String("CQ DE K3SF") && keyer.macroLoaded(0)
              && !keyer.macroLoaded(7) && !keyer.macrosLoaded(),
          "M1 reaches the model without declaring missing slots loaded");
    rejected.clear();
    keyer.saveMacro(7, QStringLiteral("E"));
    check(!rejected.isEmpty() && Access::issued(*raw).empty(),
          "an unread slot cannot be overwritten");
    rejected.clear();
    keyer.sendMacro(8);
    check(!rejected.isEmpty()
              && writes(Access::issued(*raw), cmd::kSetting, settingSub::kKeyerMemory).size() == 8
              && writes(Access::issued(*raw), cmd::kCwMessage, std::nullopt).empty(),
          "F8 retries an unread memory without transmitting after M1 arrived");
    Access::forget(*raw);
    radio.requestCwStoredMacros();
    check(writes(Access::issued(*raw), cmd::kSetting, settingSub::kKeyerMemory).size() == 8,
          "reopening the panel retries an incomplete read");
    for (std::uint8_t slot = 2; slot <= 8; ++slot) {
        Access::deliver(*raw, frame(cmd::kSetting, settingSub::kKeyerMemory, {slot, ' '}));
    }
    Access::forget(*raw);
    radio.requestCwStoredMacros();
    check(keyer.macrosLoaded() && Access::issued(*raw).empty(),
          "an explicitly empty reply counts as loaded and a complete set is reused");
    radio.requestCwStoredMacros(true);
    check(writes(Access::issued(*raw), cmd::kSetting, settingSub::kKeyerMemory).size() == 8,
          "Setup can still force a refresh of all memories");
    Access::forget(*raw);
    rejected.clear();
    keyer.saveMacro(0, QStringLiteral("CQ = K"));
    check(!rejected.isEmpty() && keyer.macro(0) == QLatin1String("CQ DE K3SF")
              && Access::issued(*raw).empty(),
          "a rejected save reports failure and leaves the prior memory intact");

    rejected.clear();
    Access::deliver(*raw, frame(cmd::kSetting, settingSub::kKeyerMemory, longPayload));
    keyer.sendMacro(1);
    check(!rejected.isEmpty() && keyer.macro(0) == QString::fromStdString(longMsg)
              && Access::issued(*raw).empty(),
          "a long memory is retained but cannot be keyed in part");
    rejected.clear();
    keyer.saveMacro(0, QStringLiteral("E"));
    check(!rejected.isEmpty() && Access::issued(*raw).empty(),
          "a long memory cannot be overwritten by an edit");
    rejected.clear();
    Access::deliver(*raw, frame(cmd::kSetting, settingSub::kKeyerMemory, {0x02, 'C', 'Q', '*'}));
    keyer.sendMacro(2);
    check(rejected.contains(QStringLiteral("unsupported character")) && Access::issued(*raw).empty(),
          "a stored contest marker gives a playback error before TX admission");
}

// 48 kHz mono in becomes ~24 kHz interleaved stereo out, on both feeds.
void testReceiveAudioRatio()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::sessionConnected(backend);
    qint64 sliceBytes = 0;
    int sliceBuffers = 0;
    int speakerBuffers = 0;
    QObject::connect(&backend, &IRadioBackend::sliceAudioFrameReady,
                     [&](int, const PcmFrame& pcm) {
                         ++sliceBuffers;
                         sliceBytes += pcm.legacyStereo24().size();
                     });
    QObject::connect(&backend, &IRadioBackend::audioFrameReady,
                     [&](const PcmFrame&) { ++speakerBuffers; });
    constexpr int kIn = 4800;
    for (int block = 0; block < 4; ++block) {
        std::vector<float> mono(kIn);
        for (int i = 0; i < kIn; ++i) {
            mono[static_cast<std::size_t>(i)] =
                0.25f * static_cast<float>(std::sin(2.0 * M_PI * 1000.0 * (block * kIn + i) / 48000.0));
        }
        Access::audio(backend, mono);
    }
    const qint64 frames = sliceBytes / static_cast<qint64>(2 * sizeof(float));
    check(sliceBytes % static_cast<qint64>(2 * sizeof(float)) == 0,
          "the per-slice feed is whole interleaved stereo frames");
    check(frames > 4 * 2400 - 600 && frames <= 4 * 2400,
          "4 x 4800 mono samples at 48 kHz become ~4 x 2400 stereo frames at 24 kHz");
    check(sliceBuffers > 0 && sliceBuffers == speakerBuffers,
          "every speaker buffer has its per-slice twin");
}

// The CI-V debug trace tags commands at the right index in each direction.
QStringList g_civLines;
QtMessageHandler g_previous = nullptr;
void captureCiv(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    if (ctx.category && std::strcmp(ctx.category, "aether.icom.civ") == 0) {
        g_civLines << msg;
        return;
    }
    if (g_previous) {
        g_previous(type, ctx, msg);
    }
}

QString lastLine(const QString& prefix)
{
    for (auto it = g_civLines.crbegin(); it != g_civLines.crend(); ++it) {
        if (it->startsWith(prefix)) {
            return *it;
        }
    }
    return {};
}

void testTraceTags()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    QLoggingCategory::setFilterRules(QStringLiteral("aether.icom.civ.debug=true"));
    g_previous = qInstallMessageHandler(captureCiv);

    Access::deliver(backend, frame(cmd::kSetting, 0x06, {0x01, 0x01}));
    const QString data = lastLine(QStringLiteral("RX <- 1a 06"));
    check(data.contains(QLatin1String("cmd=1a")) && data.contains(QLatin1String("sub=06")),
          "a four-byte RX reply is tagged with its command and subcommand");

    Access::deliver(backend, frame(cmd::kReadFreq, std::nullopt, {0x00, 0x40, 0x07, 0x14, 0x00}));
    const QString freq = lastLine(QStringLiteral("RX <- 03"));
    check(freq.contains(QLatin1String("cmd=03")) && !freq.contains(QLatin1String("sub=")),
          "a frequency reply is tagged 03 with no invented subcommand");

    backend.setSliceAudioGain(0, 42);
    const QString tx = lastLine(QStringLiteral("TX -> fe fe a4 e0 14 01"));
    check(tx.contains(QLatin1String("cmd=14")) && tx.contains(QLatin1String("sub=01")),
          "a TX frame decodes its tag past the envelope");

    const auto bareAntennaRead = cmdReadRxAntenna(0xB6);
    Access::traceOutbound(backend, bareAntennaRead);
    const QString bareAnt = lastLine(QStringLiteral("TX -> fe fe b6 e0 12 fd"));
    check(bareAnt.contains(QLatin1String("cmd=12")) && !bareAnt.contains(QLatin1String("sub=")),
          "a 1-byte TX command does not log the 0xFD terminator as sub=fd");

    qInstallMessageHandler(g_previous);
    QLoggingCategory::setFilterRules(QString());
}

// Health and civ.session separate the RS-BA1 lease from link liveness.
void testLeaseKeys()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    Access::authenticateLease(backend);
    const auto health = backend.healthSnapshot();
    check(health.values.value(QStringLiteral("lease")).toString().startsWith(
              QLatin1String("authenticated")),
          "health reports the authenticated RS-BA1 lease");
    check(health.values.contains(QStringLiteral("leaseage"))
              && health.values.contains(QStringLiteral("leaseseq"))
              && health.values.contains(QStringLiteral("leasecounts")),
          "health exposes token age, sequence and reply counters");

    QSignalSpy result(&backend, &IRadioBackend::extensionResult);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("civ.session"), 7300, {});
    check(result.count() == 1, "civ.session answers synchronously");
    if (result.count() == 1) {
        const QVariantMap lease = result.first().at(1).toMap();
        check(lease.value(QStringLiteral("authenticated")).toBool()
                  && lease.value(QStringLiteral("tokenRequestId")).toString().startsWith(
                      QLatin1String("0x"))
                  && lease.contains(QStringLiteral("reissuedTokens"))
                  && lease.value(QStringLiteral("initialMaintenanceMs")).toInt() == 30000
                  && lease.contains(QStringLiteral("transport")),
              "civ.session returns the live lease and transport diagnostics");
    }
}

void testFrequencyScrub()
{
    const auto prepare = [](IcomCivBackend& b, const char* model, std::uint64_t hz) {
        Access::prepare(b, model);
        Access::deliver(b, frame(cmd::kReadFreq, {}, encodeFreq(hz)));
    };
    const auto mode = [](IcomCivBackend& b, CivMode value) {
        Access::deliver(b, frame(cmd::kVfoMode, vfoMode::kSelected,
                                 {static_cast<std::uint8_t>(value), 0, 1}));
    };
    const auto access = [](IcomCivBackend& b, std::uint8_t value) {
        Access::deliver(b, frame(cmd::kFunction, repeaterAccess::kFunction, {value}));
    };
    const auto scrub = [](IcomCivBackend& b, std::uint64_t expectedHz, const char* message,
                          bool full = false) {
        const QVariantMap result = b.controlScrub(full ? QString() : QStringLiteral("freq"));
        QString status;
        for (const QVariant& row : result.value(QStringLiteral("rows")).toList()) {
            const QVariantMap fields = row.toMap();
            if (fields.value(QStringLiteral("id")) == QStringLiteral("freq")) {
                status = fields.value(QStringLiteral("status")).toString();
            }
        }
        const auto sent = writes(Access::issued(b), cmd::kSetFreq, {});
        if (expectedHz == 0) {
            check(status == QStringLiteral("NOT-TESTED") && sent.empty(), message);
        } else {
            check(status == QStringLiteral("LINKED") && sent.size() == 1
                      && decodeFreq(sent.front().data) == expectedHz, message);
        }
    };

    constexpr std::uint64_t kVhf = 147'090'000;
    constexpr std::uint64_t kHf = 29'620'000;
    for (const char* model : {"IC-705", "IC-9700"}) {
        IcomCivBackend b;
        prepare(b, model, kVhf);
        access(b, 1);
        scrub(b, 0, "an unread mode cannot authorize a frequency scrub");
        Access::forget(b);
        mode(b, CivMode::Fm);
        for (std::uint8_t value : {1, 2, 3, 6, 7, 8, 9}) {
            access(b, value);
            scrub(b, 0, "active CTCSS, DTCS and mixed modes suppress the frequency write");
        }
        scrub(b, 0, "a full scrub also preserves tone access", true);

        IcomCivBackend startup;
        prepare(startup, model, kVhf);
        mode(startup, CivMode::Fm);
        scrub(startup, 0, "an unanswered access read is not evidence of tone off");
        Access::forget(startup);
        access(startup, 0);
        access(startup, 0xff);
        scrub(startup, 0, "malformed access cannot leave an old off reply usable");
        Access::forget(startup);
        access(startup, 0);
        scrub(startup, kVhf, "confirmed tone off allows the exact current frequency");

        IcomCivBackend pending;
        prepare(pending, model, kVhf);
        mode(pending, CivMode::Fm);
        access(pending, 0);
        Access::forget(pending);
        pending.setSliceFmToneMode(0, QStringLiteral("ctcss_tx"));
        check(writes(Access::issued(pending), cmd::kFunction, repeaterAccess::kFunction).size() == 1,
              "the tone enable reached the scheduler");
        scrub(pending, 0, "an outstanding tone enable invalidates the previous off reply");
        access(pending, 0);
        Access::deliver(pending, frame(kCivOk, {}, {}));
        scrub(pending, 0, "an ACK cannot confirm tone off");
        Access::settle(pending);
        scrub(pending, 0, "a lost confirmation cannot restore the old off reply");
        Access::forget(pending);
        access(pending, 0);
        scrub(pending, kVhf, "a new off reply restores frequency scrubbing");

        IcomCivBackend changed;
        prepare(changed, model, kVhf);
        mode(changed, CivMode::Fm);
        access(changed, 0);
        Access::deliver(changed, frame(cmd::kReadFreq, {}, encodeFreq(kVhf + 10'000)));
        mode(changed, CivMode::Fm);
        scrub(changed, 0, "a different frequency needs its own tone confirmation");
        access(changed, 1);
        Access::deliver(changed, frame(cmd::kSetModeTrx, {}, {1, 1}));
        scrub(changed, 0, "a partial mode update cannot bypass the confirmed FM mode");

        IcomCivBackend usb;
        prepare(usb, model, kVhf);
        mode(usb, CivMode::Usb);
        access(usb, 1);
        scrub(usb, kVhf, "confirmed USB keeps the frequency check");
    }

    IcomCivBackend basic;
    prepare(basic, "IC-7300MK2", kHf);
    mode(basic, CivMode::Fm);
    scrub(basic, 0, "an unread basic tone switch prevents a frequency write");
    Access::forget(basic);
    Access::deliver(basic, frame(cmd::kFunction, func::kRepeaterTone, {1}));
    scrub(basic, 0, "the basic tone switch protects CTCSS");
    Access::deliver(basic, frame(cmd::kFunction, func::kRepeaterTone, {0}));
    Access::deliver(basic, frame(cmd::kFunction, func::kRepeaterTone, {0, 1}));
    scrub(basic, 0, "an oversized tone reply cannot confirm the basic switch is off");
    Access::deliver(basic, frame(cmd::kFunction, func::kRepeaterTone, {0}));
    scrub(basic, kHf, "the basic profile needs only its own tone-off reply");

    IcomCivBackend plain;
    prepare(plain, "IC-7300", kHf);
    mode(plain, CivMode::Fm);
    scrub(plain, kHf, "a profile without tone readback keeps the frequency check");
}

// controls.scrub re-asserts the last known value, never a default, and
// never drives PTT, the tuner or power.
void testScrubReasserts()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    const ControlSpec* rfGain = nullptr;
    for (const ControlSpec& spec : controlSpecs()) {
        if (spec.id == "rf.gain") {
            rfGain = &spec;
        }
    }
    check(rfGain != nullptr, "the registry has an rf.gain row");
    if (!rfGain) {
        return;
    }
    Access::forget(backend);
    check(!backend.scrubDrive(*rfGain) && Access::issued(backend).empty(),
          "an unknown RF gain is not scrubbed with the construction default");
    Access::seedScrubValue(backend, "rf.gain", 37);
    check(backend.scrubDrive(*rfGain), "a known RF gain is re-asserted");
    const auto rf = writes(Access::issued(backend), cmd::kLevel, level::kRf);
    check(rf.size() == 1 && decodeLevel(rf.front().data).value_or(-1) == percentToLevelRaw(37),
          "at the last known 37%, not a default");

    Access::forget(backend);
    const QVariantMap scrub = backend.controlScrub(QString());
    bool sawExcluded = false;
    for (const QVariant& row : scrub.value(QStringLiteral("rows")).toList()) {
        const QString id = row.toMap().value(QStringLiteral("id")).toString();
        sawExcluded |= id == QLatin1String("ptt") || id == QLatin1String("tuner")
            || id == QLatin1String("power");
    }
    check(scrub.value(QStringLiteral("checked")).toInt() > 0 && !sawExcluded,
          "a full scrub has no PTT, tuner or power row");
    check(!any(Access::issued(backend), keysTransmitter)
              && writes(Access::issued(backend), cmd::kPower, std::nullopt).empty(),
          "and emits no keying, tuner or power-off frame");
}

}  // namespace

void testStandbyDisconnectGuards()
{
    using Access = IcomCivBackendTestAccess;
    for (const auto& [model, item] : {std::pair{"IC-705", 73}, std::pair{"IC-7300MK2", 109},
                                     std::pair{"IC-9700", 146}}) {
        IcomCivBackend b;
        Access::prepare(b, model);
        check(profileFor(b.model()).remoteStandbyItem == item, "standby uses the model's own SET item");
        QSignalSpy status(&b, &IRadioBackend::disconnectStatus);
        QSignalSpy disconnected(&b, &IRadioBackend::disconnected);
        b.disconnectRadio({.requestStandby = true});
        check(status.count() == 1 && disconnected.count() == 1,
              "standby without an authenticated native session reports a skip and disconnects");
        const auto issued = Access::issued(b);
        check(std::none_of(issued.begin(), issued.end(), [](const CivFrame& frame) {
            return frame.cmd == cmd::kPower;
        }), "standby without ownership does not send power-off");
    }

    IcomStreamTestAccess::Frames unsupportedFrames;
    IcomCivBackend unsupported;
    Access::prepare(unsupported, "IC-7610");
    Access::ownStream(unsupported, &unsupportedFrames);
    QSignalSpy status(&unsupported, &IRadioBackend::disconnectStatus);
    QSignalSpy disconnected(&unsupported, &IRadioBackend::disconnected);
    unsupported.disconnectRadio({.requestStandby = true});
    check(status.count() == 1 && status.first().first().toString().contains(QStringLiteral("not supported"))
              && disconnected.count() == 1 && std::ranges::count(unsupportedFrames, cmdPowerOff(0x98)) == 0,
          "an unsupported Icom reports why standby was skipped and disconnects without power-off");

    const auto runPreflight = [](bool standbyAllowed, bool radioTransmits) {
        IcomStreamTestAccess::Frames sent;
        IcomCivBackend b;
        Access::prepare(b, "IC-7300MK2");
        QSignalSpy disconnected(&b, &IRadioBackend::disconnected);
        Access::ownStream(b, &sent);
        b.disconnectRadio({.requestStandby = true});
        const auto initialWrites = sent;
        Access::deliver(b, {.cmd = kCivOk});
        check(sent == initialWrites, "an unrelated ACK cannot advance the standby preflight");
        Access::deliver(b, {.cmd = cmd::kSetting, .hasSub = true, .sub = settingSub::kMenu,
                            .data = {0x00, 0x73, 0x01}});
        check(sent == initialWrites, "the IC-705 SET reply cannot advance the MK2 preflight");
        Access::deliver(b, {.cmd = cmd::kSetting, .hasSub = true, .sub = settingSub::kMenu,
                            .data = {0x01, 0x09, static_cast<std::uint8_t>(standbyAllowed)}});
        if (standbyAllowed) {
            check(sent == initialWrites, "the SET reply alone cannot authorize a safety or power write");
            Access::deliver(b, {.cmd = cmd::kControl, .hasSub = true, .sub = control::kPtt,
                                .data = {0x00}}, 1, kBroadcastAddress);
            check(sent == initialWrites, "an unsolicited RX report cannot authorize standby");
            if (radioTransmits) {
                Access::deliver(b, {.cmd = cmd::kControl, .hasSub = true, .sub = control::kPtt,
                                    .data = {0x01}}, 1, kBroadcastAddress);
            } else {
                // The preflight is still waiting for the directed PTT reply.
                b.disconnectRadio();
            }
        }
        QCoreApplication::processEvents();
        check(disconnected.count() == 1, "a skipped standby completes ordinary disconnect exactly once");
        const auto issued = Access::issued(b);
        check(std::none_of(issued.begin(), issued.end(), [](const CivFrame& frame) {
            return frame.cmd == cmd::kPower;
        }), "shutdown-only, TX and unconfirmed receive state do not send power-off");
    };
    runPreflight(false, false);
    runPreflight(true, true);
    runPreflight(true, false);
}

void testOwnedStandbyDisconnect()
{
    using Access = IcomCivBackendTestAccess;
    const auto sentCount = [](const IcomCivBackend& backend, std::uint8_t command,
                              std::uint8_t sub, const std::vector<std::uint8_t>& data) {
        const auto issued = Access::issued(backend);
        return std::count_if(issued.begin(), issued.end(), [&](const CivFrame& frame) {
            return frame.cmd == command && frame.hasSub && frame.sub == sub && frame.data == data;
        });
    };
    IcomStreamTestAccess::Frames sent;
    IcomCivBackend b;
    Access::prepare(b, "IC-7300MK2");
    Access::forgetIdentity(b);
    Access::sessionConnected(b);
    Access::deliver(b, frame(cmd::kReadId, 0, {0xB6}));
    Access::forget(b);
    Access::ownStream(b, &sent);

    QSignalSpy status(&b, &IRadioBackend::disconnectStatus);
    QSignalSpy disconnected(&b, &IRadioBackend::disconnected);
    QSignalSpy monitor(&b, &IRadioBackend::audioFrameReady);
    QSignalSpy slices(&b, &IRadioBackend::sliceAudioFrameReady);
    const std::vector<float> mono(4096, 0.25f);
    Access::audio(b, mono);
    const PcmFrame queued = monitor.isEmpty() ? PcmFrame{} : qvariant_cast<PcmFrame>(monitor.last().first());
    check(queued.current() && !slices.isEmpty(), "speaker and slice audio are live before standby");
    monitor.clear();
    slices.clear();

    b.disconnectRadio({.requestStandby = true});
    const IcomStreamTestAccess::Frames entryWrites{
        cmdReadSetting(0xB6, 109), buildFrameSub(0xB6, cmd::kControl, control::kPtt), cmdAbortCwMessage(0xB6)};
    check(sent == entryWrites,
          "Disconnect clears radio-buffered CW before waiting for any reply, without unkeying or powering off");
    Access::deliver(b, frame(kCivOk, std::nullopt, {}));
    check(sent == entryWrites, "the CW abort ACK cannot authorize standby");
    Access::audio(b, mono);
    check(!queued.current() && monitor.isEmpty() && slices.isEmpty(),
          "standby entry retires queued RX audio and stops publishing new frames");
    check(sentCount(b, cmd::kSetting, settingSub::kMenu, {0x01, 0x09}) == 1
              && sentCount(b, cmd::kPower, 0, {}) == 0,
          "owned standby requires a read of the MK2 power-off setting");
    Access::deliver(b, frame(cmd::kSetting, settingSub::kMenu, {0x01, 0x09, 0x01}));
    Access::deliver(b, frame(cmd::kControl, control::kPtt, {0x00}));
    Access::deliver(b, frame(kCivOk, std::nullopt, {})); // ACK from a safety write
    check(sentCount(b, cmd::kControl, control::kPtt, {0x00}) == 1
              && sentCount(b, cmd::kControl, control::kPtt, {}) == 2
              && sentCount(b, cmd::kPower, 0, {}) == 0,
          "the first RX reply sends safety writes, then only the second RX reply can authorize power-off");
    if (b.isConnected()) {
        Access::deliver(b, frame(cmd::kControl, control::kPtt, {0x00}));
    }
    check(sentCount(b, cmd::kPower, 0, {}) == 1 && disconnected.isEmpty(),
          "the second directed RX reply sends power-off once and waits for the ACK");
    TxTestAuthority authority;
    b.setKeying(true, authority.operation);
    if (b.isConnected()) {
        Access::deliver(b, frame(cmd::kControl, control::kPtt, {0x00}));
        QCoreApplication::processEvents();
    }
    check(sentCount(b, cmd::kControl, control::kPtt, {0x01}) == 0 && disconnected.isEmpty(),
          "standby pending refuses keying and a typed reply cannot complete power-off");
    if (b.isConnected()) {
        Access::deliver(b, frame(kCivOk, std::nullopt, {}));
        QCoreApplication::processEvents();
    }
    check(disconnected.count() == 1 && !status.isEmpty()
              && status.last().first().toString().contains(QStringLiteral("accepted"))
              && sentCount(b, cmd::kControl, control::kPtt, {0x00}) == 1,
          "a power ACK reports acceptance and disconnects once without repeating the safety writes");

    IcomCivBackend keyed;
    Access::prepare(keyed, "IC-7300MK2");
    Access::ownStream(keyed);
    Access::expectPttConfirmation(keyed, false);
    QSignalSpy keyedDisconnected(&keyed, &IRadioBackend::disconnected);
    keyed.disconnectRadio({.requestStandby = true});
    check(sentCount(keyed, cmd::kSetting, settingSub::kMenu, {0x01, 0x09}) == 0
              && keyedDisconnected.count() == 1,
          "a keyed radio skips the standby preflight and disconnects normally");

    IcomCivBackend ic705;
    Access::prepare(ic705, "IC-705");
    Access::ownStream(ic705);
    QSignalSpy ic705Disconnected(&ic705, &IRadioBackend::disconnected);
    ic705.disconnectRadio({.requestStandby = true});
    check(sentCount(ic705, cmd::kSetting, settingSub::kMenu, {0x00, 0x73}) == 1,
          "IC-705 standby reads SET 0073");
    Access::deliver(ic705, frame(cmd::kSetting, settingSub::kMenu, {0x00, 0x73, 0x00}));
    QCoreApplication::processEvents();
    check(sentCount(ic705, cmd::kPower, 0, {}) == 0 && ic705Disconnected.count() == 1,
          "IC-705 Shutdown only skips power-off and disconnects once");
}

void testIc9700StandbyDisconnect()
{
    // IC-9700 CI-V Reference Guide, p. 9: SET 0146, 00 Shutdown only, 01 Standby/Shutdown.
    for (const bool standbyAllowed : {false, true}) {
        IcomStreamTestAccess::Frames sent;
        IcomCivBackend radio;
        Access::prepare(radio, "IC-9700");
        Access::ownStream(radio, &sent);
        QSignalSpy disconnected(&radio, &IRadioBackend::disconnected);
        radio.disconnectRadio({.requestStandby = true});
        check(radio.isConnected() && std::ranges::count(sent, cmdReadSetting(0xA2, 146)) == 1,
              "IC-9700 reads its remote power setting on Disconnect");
        if (!radio.isConnected()) {
            continue;
        }
        Access::deliver(radio, frame(cmd::kSetting, settingSub::kMenu,
                                     {0x01, 0x46, static_cast<std::uint8_t>(standbyAllowed)}));
        if (standbyAllowed) {
            Access::deliver(radio, frame(cmd::kControl, control::kPtt, {0x00}));
            check(std::ranges::count(sent, cmdPowerOff(0xA2)) == 0,
                  "IC-9700 waits for the second directed RX reply");
            Access::deliver(radio, frame(cmd::kControl, control::kPtt, {0x00}));
            Access::deliver(radio, frame(kCivOk, std::nullopt, {}));
        }
        QCoreApplication::processEvents();
        check(disconnected.count() == 1 && std::ranges::count(sent, cmdPowerOff(0xA2)) == (standbyAllowed ? 1 : 0),
              "IC-9700 disconnects once and sends power-off only for Standby/Shutdown");
    }
}

void testInterruptedStandbyOutcome()
{
    using Access = IcomCivBackendTestAccess;
    for (const bool acknowledged : {false, true}) {
        QStringList events;
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::ownStream(backend);
        QObject::connect(&backend, &IRadioBackend::disconnectStatus, &backend,
                         [&](const QString& message) { events.append(message); });
        QObject::connect(&backend, &IRadioBackend::disconnected, &backend,
                         [&] { events.append(QStringLiteral("disconnected")); });
        backend.disconnectRadio({.requestStandby = true});
        Access::deliver(backend, frame(cmd::kSetting, settingSub::kMenu, {0x01, 0x09, 0x01}));
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0}));
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0}));
        if (acknowledged) {
            Access::deliver(backend, frame(kCivOk, std::nullopt, {}));
        }
        backend.disconnectRadio();
        QCoreApplication::processEvents();
        const QString outcome = acknowledged ? QStringLiteral("accepted") : QStringLiteral("unconfirmed");
        check(events.size() == 3 && events.at(1).contains(outcome)
                  && events.last() == QStringLiteral("disconnected"),
              "a plain disconnect reports the known or unconfirmed power outcome once before teardown");
    }
}

void testRadioModelStandbyConsent()
{
    // Observe the real backend's SET query at the injected serial writer.
    const auto requestsStandby = [](bool wake, bool standby, bool explicitDisconnect) {
        IcomSettings::setWakeOnConnect(wake);
        IcomSettings::setStandbyOnDisconnect(standby);
        IcomStreamTestAccess::Frames sent;
        RadioModel radio;
        auto owned = std::make_unique<IcomCivBackend>();
        IcomCivBackend* backend = owned.get();
        radio.setBackendForTest(std::move(owned), QStringLiteral("icom"));
        IcomCivBackendTestAccess::prepare(*backend, "IC-705");
        IcomCivBackendTestAccess::ownStream(*backend, &sent);
        if (explicitDisconnect) {
            radio.disconnectFromRadio(true);
        } else {
            radio.disconnectFromRadio();
        }
        return std::ranges::count(sent, cmdReadSetting(0xA4, 73)) == 1;
    };
    check(!requestsStandby(true, false, true), "wake alone does not authorize standby on explicit Disconnect");
    check(requestsStandby(false, true, true), "standby alone authorizes the explicit Disconnect preflight");
    check(!requestsStandby(false, true, false), "an ordinary teardown never requests standby");
    IcomSettings::reset();
}

void testConnectedPeerAddress()
{
    using Access = IcomCivBackendTestAccess;
    QString published;
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    const QHostAddress address(QStringLiteral("192.0.2.99"));
    Access::setPeer(backend, address);
    QObject::connect(&backend, &IRadioBackend::radioChanged, &backend, [&](const RadioDelta& delta) {
        if (delta.peerAddress) { published = *delta.peerAddress; }
    });
    Access::sessionConnected(backend);
    check(published == address.toString(), "connected identity reports the peer selected for this session");
}

void testHostnameValidationAndLookupCancel()
{
    using Access = IcomCivBackendTestAccess;
    Access::Resolver resolver;
    IcomCivBackend backend;
    Access::injectResolver(backend, resolver);
    QSignalSpy errors(&backend, &IRadioBackend::connectionError);

    RadioConnectRequest req;
    req.host = QStringLiteral("   ");
    backend.connectRadio(req);
    check(errors.size() == 1 && !Access::session(backend),
          "empty Icom host emits connectionError without creating a session");

    errors.clear();
    req.host = QStringLiteral("bad\nhost");
    backend.connectRadio(req);
    check(errors.size() == 1 && !Access::session(backend),
          "invalid control-character Icom host emits connectionError");

    errors.clear();
    req.host = QStringLiteral("::1");
    backend.connectRadio(req);
    check(errors.size() == 1 && errors.last().at(0).toString().contains(QStringLiteral("IPv4"))
              && !Access::session(backend),
          "IPv6 literal emits clear RS-BA1 IPv4-only connectionError");

    errors.clear();
    check(resolver.names.isEmpty(), "invalid and literal targets bypass the resolver");
    req.host = QStringLiteral("Radio.Example.");
    backend.connectRadio(req);
    backend.connectRadio(req);
    check(resolver.names == QStringList{QStringLiteral("radio.example"), QStringLiteral("radio.example")}
              && resolver.canceled == std::vector<int>{1},
          "a replacement attempt cancels the previous normalized lookup");
    if (resolver.replies.size() != 2) { return; }
    QHostInfo failure;
    failure.setError(QHostInfo::HostNotFound);
    resolver.replies[0](failure);
    check(errors.isEmpty(), "late failure cannot retire the replacement lookup");
    backend.disconnectRadio();
    resolver.replies[1](failure);
    check(resolver.canceled == std::vector<int>({1, 2}) && !Access::session(backend) && errors.isEmpty(),
          "disconnect aborts the active lookup and rejects a late reply");

    backend.connectRadio(req);
    if (resolver.replies.size() != 3) { check(false, "lookup after disconnect"); return; }
    QHostInfo ipv6;
    ipv6.setAddresses({QHostAddress(QStringLiteral("2001:db8::1"))});
    resolver.replies.back()(ipv6);
    check(errors.size() == 1 && errors.first().first().toString().contains(QStringLiteral("IPv6"))
              && !Access::session(backend), "IPv6-only resolution is refused before session startup");
    errors.clear();
    backend.connectRadio(req);
    if (resolver.replies.size() != 4) { check(false, "lookup after IPv6 refusal"); return; }
    resolver.replies.back()(QHostInfo{});
    check(errors.size() == 1 && errors.first().first().toString().contains(QStringLiteral("No addresses"))
              && !Access::session(backend), "empty resolution is distinguished from IPv6-only");
    errors.clear();
    backend.connectRadio(req);
    if (resolver.replies.size() != 5) { check(false, "lookup after empty result"); return; }
    resolver.replies.back()(failure);
    check(errors.size() == 1 && !Access::session(backend), "current resolver errors are reported");
}

void testStage2bTransportAndHostname()
{
    // G3-1: empty host and IPv6 literal are rejected cleanly with connectionError.
    {
        IcomCivBackend backend;
        QSignalSpy errors(&backend, &IRadioBackend::connectionError);
        RadioConnectRequest req;
        req.host = QStringLiteral("   ");
        backend.connectRadio(req);
        check(errors.size() == 1, "empty Icom host emits connectionError");

        errors.clear();
        req.host = QStringLiteral("::1");
        backend.connectRadio(req);
        check(errors.size() == 1 && errors.last().at(0).toString().contains(QStringLiteral("IPv4")),
              "IPv6 literal emits clear RS-BA1 IPv4-only connectionError");
    }

    // G5-1 & G3-4: worker QThread starts, runs IcomSession off main thread, and
    // stops cleanly on disconnectRadio() (including explicit-bind validation).
    {
        IcomCivBackend backend;
        QSignalSpy errors(&backend, &IRadioBackend::connectionError);
        RadioConnectRequest req;
        req.host = QStringLiteral("127.0.0.1");
        req.requireExplicitLocalBind = true;
        req.explicitLocalBindAddress = QHostAddress(); // invalid null bind
        backend.connectRadio(req);
        for (int i = 0; i < 40 && errors.isEmpty(); ++i) {
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }
        check(!errors.isEmpty(), "requireExplicitLocalBind with null address fails cleanly from worker thread");
        backend.disconnectRadio();
        check(!Access::session(backend), "worker-thread session tears down cleanly");
    }

    // G5-3: RTT and jitter flow from IcomSession stats into LinkStats and scheduler timeout.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::setControlMetrics(backend, 120, 25);
        QSignalSpy statsSpy(&backend, &IRadioBackend::linkStatsUpdated);
        Access::linkTick(backend);
        check(statsSpy.size() == 1 && backend.linkStats().rttMs == 120
                  && backend.linkStats().jitterMs == 25,
              "onLinkTick publishes RTT and RFC 3550 jitterMs in LinkStats");
        // 3*120 + 4*25 + 250 = 710 ms
        check(Access::schedulerReadTimeoutMs(backend) == 710,
              "onLinkTick feeds RTT and jitter into adaptive CI-V scheduler timeout");
    }

    // G5-6: confirmCivReady() ignores scope sweeps and confirms on real non-scope replies.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        check(!Access::session(backend)->isCivConfirmed(), "CI-V starts unconfirmed");
        if (const auto sweep = scopeSweep(14'100'000, 100'000)) {
            Access::deliver(backend, *sweep);
        }
        check(!Access::session(backend)->isCivConfirmed(),
              "unsolicited 27 00 scope sweeps never confirm CI-V readiness");
        Access::deliver(backend, frame(cmd::kReadFreq, {}, encodeFreq(14'100'000)));
        QCoreApplication::processEvents();
        check(Access::session(backend)->isCivConfirmed(),
              "valid 03 frequency reply confirms CI-V readiness");
    }

    // G5-7: TX MONI echo mute suppresses speaker playback during TX + 400 ms tail,
    // keeps slice audio alive, and clears tail immediately on 16 45 00.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::sessionConnected(backend);
        Access::deliver(backend, frame(cmd::kReadId, 0, {0xA4}));
        QSignalSpy speaker(&backend, &IRadioBackend::audioFrameReady);
        QSignalSpy sliceAudio(&backend, &IRadioBackend::sliceAudioFrameReady);
        const std::vector<float> mono(2048, 0.25f);

        Access::audio(backend, mono);
        check(speaker.size() >= 1 && sliceAudio.size() >= 1,
              "normal RX publishes both speaker and slice audio");

        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        speaker.clear();
        sliceAudio.clear();
        Access::audio(backend, mono);
        check(speaker.isEmpty() && !sliceAudio.isEmpty(),
              "while keyed, local speaker playback is muted while slice audio stays live");

        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x00}));
        speaker.clear();
        sliceAudio.clear();
        Access::audio(backend, mono);
        check(speaker.isEmpty() && !sliceAudio.isEmpty(),
              "immediately after unkey, 400 ms MONI tail keeps speaker muted while slice audio stays live");

        Access::deliver(backend, frame(cmd::kFunction, func::kMonitorFn, {0x00}));
        speaker.clear();
        Access::audio(backend, mono);
        check(!speaker.isEmpty(),
              "16 45 00 (MONI OFF) clears the TX-to-RX speaker mute tail immediately");
    }
}

void testStage2bSchedulerPttAndTransceive()
{
    // G2-1 & G7-6 (Bug A fix): steady-state uses maxReadInFlight=1; connect hydration
    // raises to 3 on LAN (paced at 15 ms, never 0 ms burst) or 2 on WAN (>60 ms RTT),
    // and first operator command returns immediately to 1.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        check(Access::maxReadInFlight(backend) == 1,
              "steady-state operation keeps maxReadInFlight at 1");
        Access::sendConnectReadBurst(backend);
        check(Access::maxReadInFlight(backend) == IcomCivScheduler::kMaxReadInFlightLimit,
              "LAN connect hydration widens read pipeline to 3");
        const qint64 t0 = Access::now(backend) + 100;
        Access::pumpAt(backend, t0);
        check(Access::inFlightCount(backend) == 1,
              "paced pipeline dispatches only 1 read at t0 (no 0 ms back-to-back burst)");
        Access::pumpAt(backend, t0 + 15);
        check(Access::inFlightCount(backend) == 2,
              "second pipelined read dispatches after 15 ms LAN spacing");
        Access::pumpAt(backend, t0 + 30);
        check(Access::inFlightCount(backend) == 3,
              "third pipelined read dispatches after another 15 ms LAN spacing");

        // WAN metrics (>60 ms RTT) cap bulk pipeline to 2.
        Access::setControlMetrics(backend, 100, 5);
        Access::linkTick(backend);
        check(Access::maxReadInFlight(backend) == 2,
              "WAN link (>60 ms RTT) caps bulk read pipeline at 2");

        // First operator command immediately ends hydration burst and drops pipeline to 1.
        backend.setSliceAudioGain(0, 50);
        check(Access::maxReadInFlight(backend) == 1,
              "operator command exits connect hydration and returns maxReadInFlight to 1");
    }

    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::setMemoryImportSource(backend, QStringLiteral("icom:mk2-drop-test"));
        QSignalSpy finished(&backend, &IRadioBackend::memoryRefreshFinished);
        backend.refreshMemories({});
        Access::deliver(backend, frame(cmd::kSetting, 0x00, {0x00, 0x01, 0xFF}));
        Access::dropLink(backend);
        check(finished.size() == 1 && !finished.first()[0].toBool()
                  && finished.first()[1].toInt() == 1 && finished.first()[2].toInt() == 99,
              "a link drop releases memory sync with the partial result");
        backend.disconnectRadio();
        check(finished.size() == 1, "teardown cannot finish a dropped sync twice");
    }

    // Bug A fix: refreshMemories() retries timed-out 1A 00 slots up to 3 attempts
    // and finishes cleanly without stalling 30 s.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::setMemoryImportSource(backend, QStringLiteral("icom:mk2-retry-test"));
        QSignalSpy finishedSpy(&backend, &IRadioBackend::memoryRefreshFinished);
        backend.refreshMemories({});
        check(Access::maxReadInFlight(backend) == 3,
              "LAN memory refresh activates 3-slot paced read pipeline");

        // Reply blank to channels 2..99, leaving channel 1 unanswered so it times out.
        for (int ch = 2; ch <= 99; ++ch) {
            const std::uint8_t hi = encodeBcdByte(ch / 100);
            const std::uint8_t lo = encodeBcdByte(ch % 100);
            Access::deliver(backend, frame(cmd::kSetting, 0x00, {hi, lo, 0xFF}));
        }
        check(finishedSpy.isEmpty(), "refresh waits while channel 1 is still pending");
        // Advance past kReadTimeoutMs (350 ms) to trigger channel 1 timeout + retry attempt 2.
        const qint64 tTimeout = Access::now(backend) + IcomCivScheduler::kReadTimeoutMs + 50;
        Access::pumpAt(backend, tTimeout);
        check(Access::memorySlotAttempts(backend, "memory.-1.1") == 2,
              "timed-out memory slot automatically re-queues for attempt 2");
        check(finishedSpy.isEmpty(), "refresh stays active during attempt 2");
        // Reply blank to channel 1 on attempt 2 -> 99/99 succeeds immediately!
        Access::deliver(backend, frame(cmd::kSetting, 0x00, {0x00, 0x01, 0xFF}));
        check(finishedSpy.size() == 1 && finishedSpy.last().at(0).toBool()
                  && finishedSpy.last().at(1).toInt() == 99
                  && finishedSpy.last().at(2).toInt() == 99,
              "memory slot retry recovers 99/99 with success=true");
        check(Access::maxReadInFlight(backend) == 1,
              "finishing memory refresh restores steady-state maxReadInFlight=1");

        // Now verify exhaustion on a fresh backend: if channel 1 times out all
        // 3 attempts, refresh finishes immediately with success=false (98/99)
        // instead of stalling 30 s.
        IcomCivBackend exhaustBackend;
        Access::prepare(exhaustBackend, "IC-7300MK2");
        Access::setMemoryImportSource(exhaustBackend, QStringLiteral("icom:mk2-exhaust-test"));
        QSignalSpy exhaustSpy(&exhaustBackend, &IRadioBackend::memoryRefreshFinished);
        exhaustBackend.refreshMemories({});
        for (int ch = 2; ch <= 99; ++ch) {
            const std::uint8_t hi = encodeBcdByte(ch / 100);
            const std::uint8_t lo = encodeBcdByte(ch % 100);
            Access::deliver(exhaustBackend, frame(cmd::kSetting, 0x00, {hi, lo, 0xFF}));
        }
        qint64 t = Access::now(exhaustBackend) + IcomCivScheduler::kReadTimeoutMs + 50;
        Access::pumpAt(exhaustBackend, t); // attempt 1 -> 2
        t += IcomCivScheduler::kReadTimeoutMs + 50;
        Access::pumpAt(exhaustBackend, t); // attempt 2 -> 3
        check(Access::memorySlotAttempts(exhaustBackend, "memory.-1.1") == 3
                  && exhaustSpy.isEmpty(),
              "memory slot advances to attempt 3 before exhausting");
        t += IcomCivScheduler::kReadTimeoutMs + 50;
        Access::pumpAt(exhaustBackend, t); // attempt 3 times out -> exhausted & finished!
        check(exhaustSpy.size() == 1 && !exhaustSpy.last().at(0).toBool()
                  && exhaustSpy.last().at(1).toInt() == 98
                  && exhaustSpy.last().at(2).toInt() == 99,
              "exhausting 3 attempts finishes refresh cleanly (98/99) without 30 s stall");
    }

    // G2-7: identity probe 19 00 is queued at Operator priority.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::forgetIdentity(backend);
        Access::sessionConnected(backend);
        // Identity probe dispatches immediately (or is in-flight at Operator).
        const auto issued = Access::issued(backend);
        check(any(issued, [](const CivFrame& f) {
                  return f.cmd == cmd::kReadId && f.hasSub && f.sub == 0;
              }),
              "identity probe 19 00 is immediately queued/dispatched on connect");
    }

    // G1-9 & G4-4: normal confirmation reads have 0 ms delay; IC-705 0D/1B 00/1B 01
    // schedule BOTH immediate read AND a 250 ms delayed read-only follow-up.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::forget(backend);
        backend.setSliceFmToneValue(0, 141.3);
        const auto queued = Access::queuedRequests(backend);
        int readCount = 0;
        bool hasImmediate = false;
        bool hasDelayed = false;
        const qint64 now = Access::now(backend);
        for (const auto& req : queued) {
            if (!req.isWrite && req.replyCmd == cmd::kTone && req.replySub == repeaterTone::kTxCtcss) {
                ++readCount;
                if (req.notBeforeMs <= now + 5) {
                    hasImmediate = true;
                }
                if (req.notBeforeMs >= now + 200) {
                    hasDelayed = true;
                }
            }
        }
        check(readCount == 2 && hasImmediate && hasDelayed,
              "IC-705 1B 00 write queues immediate (0 ms) AND 250 ms read-only follow-up");
    }

    // G2-2: Symmetric fast-poll PTT cadences (100 ms key-on anchored on first send,
    // 60 ms key-off for 300 ms, 250 ms steady RX and TX).
    {
        TxTestAuthority authority;
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        const qint64 t0 = Access::now(backend);
        check(Access::pttPollInterval(backend, t0) == 250,
              "steady idle RX PTT poll cadence is 250 ms");
        backend.setKeying(true, authority.operation);
        check(Access::pttPollInterval(backend, Access::now(backend)) == 100,
              "pending key-on fast-polls PTT every 100 ms");
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        check(Access::pttPollInterval(backend, Access::now(backend)) == 250,
              "steady TX PTT poll cadence is 250 ms");
        backend.setKeying(false, authority.operation);
        check(Access::pttPollInterval(backend, Access::now(backend)) == 60,
              "pending key-off fast-polls PTT every 60 ms");
        check(Access::pttPollInterval(backend, Access::now(backend) + 301) == 250,
              "an unconfirmed unkey returns to the steady PTT cadence");
    }

    // G2-4: CI-V Transceive 00/01 backs off steady 03/26 00 polling from 2s to 12s.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::forget(backend);
        Access::clearInteractiveQuiet(backend);
        Access::deliver(backend, frame(cmd::kSetFreqTrx, {}, encodeFreq(14'200'000)), 1, kBroadcastAddress);
        Access::forget(backend);
        Access::clearInteractiveQuiet(backend);
        Access::setControlPollPhase(backend, 1); // next tick -> phase 2 (would normally poll 03/26 00)
        Access::linkTick(backend);
        const auto phase2 = Access::issued(backend);
        check(!any(phase2, [](const CivFrame& f) { return f.cmd == cmd::kReadFreq; }),
              "active CI-V transceive backs off 03 frequency polling at phase 2 (2s)");
        Access::forget(backend);
        Access::clearInteractiveQuiet(backend);
        Access::setControlPollPhase(backend, 11); // next tick -> phase 12 (12s backoff)
        Access::linkTick(backend);
        const auto phase12 = Access::issued(backend);
        check(any(phase12, [](const CivFrame& f) { return f.cmd == cmd::kReadFreq; }),
              "CI-V transceive still reconciles 03 frequency at phase 12 (12s)");
    }

    // G2-3: TX active & interactive quiet window suppress onLinkTick RX control polls.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::forget(backend);
        Access::setInteractiveQuiet(backend, 500);
        Access::linkTick(backend);
        check(Access::issued(backend).empty(),
              "interactive quiet window suppresses background onLinkTick RX control polls");
        Access::clearInteractiveQuiet(backend);
        Access::setSessionThreadTest(backend, true);
        Access::linkTick(backend);
        check(Access::issued(backend).empty(),
              "active TX suppresses background onLinkTick RX control polls");
        Access::setSessionThreadTest(backend, false);
    }
}

void testStage2bControlsRepeatersAndMeters()
{
    // G1-6, G1-7, G1-8, G4-3 on IC-7300MK2.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        const RadioCapabilities caps = backend.capabilities();
        check(caps.voxControl && caps.voxControl->hasDelay,
              "IC-7300MK2 exposes VOX delay capability");
        check(caps.fmToneModes.contains(QStringLiteral("ctcss_txrx"))
                  && caps.fmToneModes.contains(QStringLiteral("ctcss_rx")),
              "IC-7300MK2 exposes Basic FM TSQL tone modes");
        check(!caps.hasPaTemperatureTelemetry,
              "IC-7300MK2 does not expose PA temperature telemetry");

        // G4-3: Basic FM TSQL mutual exclusion (16 42 vs 16 43) and 1B 01 RX tone.
        Access::forget(backend);
        backend.setSliceFmToneMode(0, QStringLiteral("ctcss_txrx"));
        const auto tsqlFrames = Access::issued(backend);
        const auto toneOff = writes(tsqlFrames, cmd::kFunction, func::kRepeaterTone);
        const auto tsqlOn = writes(tsqlFrames, cmd::kFunction, func::kToneSquelch);
        check(toneOff.size() == 1 && toneOff.front().data == std::vector<std::uint8_t>{0x00}
                  && tsqlOn.size() == 1 && tsqlOn.front().data == std::vector<std::uint8_t>{0x01},
              "IC-7300MK2 TSQL clears 16 42 first before enabling 16 43");

        QSignalSpy sliceSpy(&backend, &IRadioBackend::sliceChanged);
        Access::deliver(backend, frame(cmd::kVfoMode, vfoMode::kSelected, {0x05, 0x00, 0x01})); // FM
        Access::deliver(backend, frame(cmd::kFunction, func::kToneSquelch, {0x01}));
        Access::deliver(backend, frame(cmd::kTone, repeaterTone::kRxCtcss, {0x00, 0x10, 0x00}));
        bool sawTsql = false;
        bool sawRxTone = false;
        for (const auto& call : sliceSpy) {
            const SliceDelta d = qvariant_cast<SliceDelta>(call.at(1));
            if (d.fmToneMode && *d.fmToneMode == QLatin1String("ctcss_txrx")) { sawTsql = true; }
            if (d.fmToneRxValue && std::abs(*d.fmToneRxValue - 100.0) < 0.05) { sawRxTone = true; }
        }
        check(sawTsql && sawRxTone,
              "IC-7300MK2 decodes 16 43 TSQL and 1B 01 RX CTCSS tone readbacks");

        // Nothing uses the squelch status, so it must not take CI-V time.
        Access::forget(backend);
        Access::meterTick(backend);
        check(!any(Access::issued(backend), [](const CivFrame& f) {
                  return f.cmd == cmd::kMeter && (f.sub == meter::kSquelchStatus
                                                  || f.sub == meter::kCompositeSquelch);
              }),
              "IC-7300MK2 does not poll squelch status, even with FM TSQL active");

        // G1-6: MK2 CW speed table (27 WPM -> raw 128).
        Access::forget(backend);
        backend.setCwSpeed(27);
        const auto cwWrites = writes(Access::issued(backend), cmd::kLevel, level::kKeySpeed);
        check(cwWrites.size() == 1 && decodeLevel(cwWrites.front().data) == 128,
              "IC-7300MK2 uses 43-entry MK2 CW speed table (27 WPM -> raw 128)");

        // G1-7: Stepped NR (14 06) uses 16-step midpoint encoding/decoding.
        Access::forget(backend);
        backend.setSliceNoiseReduction(0, true, 50);
        const auto nrWrites = writes(Access::issued(backend), cmd::kLevel, level::kNrLevel);
        check(nrWrites.size() == 1 && decodeLevel(nrWrites.front().data) == nrPercentToRaw(50),
              "NR level writes stepped 0..15 midpoint raw code");

        // G1-8: VOX delay reads/writes 1A 05 <267> (0..20 BCD).
        Access::forget(backend);
        backend.setVox(true, 50, 50); // 50% -> step 10 (1.0s, BCD 0x10)
        const auto voxWrites = writes(Access::issued(backend), cmd::kSetting, settingSub::kMenu);
        check(any(voxWrites, [](const CivFrame& f) {
                  return f.data.size() == 3 && f.data[0] == 0x02 && f.data[1] == 0x67 && f.data[2] == 0x10;
              }),
              "VOX delay writes 1A 05 02 67 with BCD step 10 for 50%");
        QSignalSpy txSpy(&backend, &IRadioBackend::transmitChanged);
        Access::deliver(backend, frame(cmd::kSetting, settingSub::kMenu, {0x02, 0x67, 0x14})); // step 14 -> 70
        check(!txSpy.isEmpty() && qvariant_cast<TransmitDelta>(txSpy.last().at(0)).voxDelay == 70,
              "VOX delay readback 1A 05 02 67 publishes TransmitDelta::voxDelay");

        // G1-10 & Bug D: Principle II — mode, filter preset, preamp, ATT, and AF gain
        // do NOT emit optimistically; ANF clicks are never silently swallowed.
        Access::forget(backend);
        sliceSpy.clear();
        QSignalSpy preampSpy(&backend, &IRadioBackend::panPreampChanged);
        QSignalSpy attSpy(&backend, &IRadioBackend::panAttenuatorChanged);
        backend.setSliceMode(0, QStringLiteral("LSB"));
        backend.setSliceFilterPreset(0, 2);
        backend.setPanPreamp(QStringLiteral("0"), 1);
        backend.setPanAttenuator(QStringLiteral("0"), 1);
        backend.setSliceAudioGain(0, 60);
        check(sliceSpy.isEmpty() && preampSpy.isEmpty() && attSpy.isEmpty(),
              "Principle II: mode, filter preset, preamp, ATT, and AF gain emit zero optimistic deltas");

        Access::forget(backend);
        backend.setSliceAutoNotch(0, true);
        Access::deliver(backend, frame(kCivNg, {}, {})); // radio rejects first ANF click
        Access::forget(backend);
        backend.setSliceAutoNotch(0, true); // second click must NOT be swallowed
        check(!writes(Access::issued(backend), cmd::kFunction, func::kAutoNotch).empty(),
              "Principle II: ANF click after FA is never silently swallowed");
    }

    // G4-2 & G4-5: Extended memory recall skips duplicate 26 00 and publishes DTCS polarity.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        Access::deliver(backend, frame(cmd::kVfoMode, vfoMode::kSelected, {0x05, 0x00, 0x01})); // FM, data=0, FIL1
        Access::forget(backend);
        MemoryRecallDetails details;
        details.sliceId = 0;
        details.filterPreset = 1;
        details.dataMode = false;
        details.direction = QStringLiteral("simplex");
        details.offsetHz = 0.0;
        details.toneMode = QStringLiteral("off");
        check(backend.applyMemoryRecallDetails(details),
              "IC-705 extended memory recall succeeds when mode/data/filter already match");
        check(writes(Access::issued(backend), cmd::kVfoMode, vfoMode::kSelected).empty(),
              "extended memory recall skips duplicate 26 00 write when mode/data/filter already match");

        // G4-5: DTCS polarity published on 16 5D transitions when 1B 02 was already cached.
        Access::deliver(backend, frame(cmd::kTone, repeaterTone::kDtcs, {0x11, 0x00, 0x23}));
        QSignalSpy sliceSpy(&backend, &IRadioBackend::sliceChanged);
        Access::deliver(backend, frame(cmd::kFunction, repeaterAccess::kFunction, {0x03})); // dtcs_txrx
        bool sawPolarity = false;
        for (const auto& call : sliceSpy) {
            const SliceDelta d = qvariant_cast<SliceDelta>(call.at(1));
            if (d.fmDtcsCode == 23 && d.fmDtcsTxReverse == true && d.fmDtcsRxReverse == true) {
                sawPolarity = true;
            }
        }
        check(sawPolarity, "publishExtendedRepeaterState publishes fmDtcsTxReverse/fmDtcsRxReverse");
    }
}

static QStringList g_schedulerWarnings;
static QtMessageHandler g_schedulerPrevious = nullptr;
static void captureSchedulerWarnings(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    if (type == QtWarningMsg && ctx.category
        && std::strcmp(ctx.category, "aether.icom.scheduler") == 0) {
        g_schedulerWarnings << msg;
        return;
    }
    if (g_schedulerPrevious) {
        g_schedulerPrevious(type, ctx, msg);
    }
}

void testTxMeterImmediateDispatchCompGateUnkeyZeroAndStalePtt()
{
    // 1. Immediate TX meter dispatch on 1C 00 01 confirmation with 0 ms user-guard delay,
    //    and Comp (15 14) visibility dynamically gated on m_compEnable.
    {
        TxTestAuthority authority;
        IcomCivBackend backend;
        backend.setTransmitContext(authority.context);
        Access::prepare(backend, "IC-7300MK2");
        Access::sessionConnected(backend);
        Access::deliver(backend, frame(cmd::kReadId, 0, {0xB6}));
        check(!Access::meterVisible(backend, MeterId::Comp),
              "Comp meter starts hidden on connect while speech processor is off");

        Access::forget(backend);
        Access::noteUserMeterGuard(backend);
        backend.setKeying(true, authority.operation);
        Access::deliver(backend, frame(kCivOk, {}, {}));
        Access::forgetSent(backend);

        // Deliver 1C 00 01 confirmation while user guard would still be active.
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        const auto txFrames = Access::issued(backend);
        check(any(txFrames, [](const CivFrame& f) {
                  return f.cmd == cmd::kMeter && f.hasSub && f.sub == meter::kPower;
              }),
              "1C 00 01 confirmation immediately dispatches 15 11 Po poll with 0 ms guard delay");
        check(!any(txFrames, [](const CivFrame& f) {
                  return f.cmd == cmd::kMeter && f.hasSub && f.sub == meter::kComp;
              }),
              "15 14 Comp poll is skipped when speech processor is off");

        // Enabling speech processor via 16 44 01 enables Comp polling; 16 44 00 disables it again.
        Access::deliver(backend, frame(cmd::kFunction, func::kCompressor, {0x01}));
        check(Access::meterVisible(backend, MeterId::Comp),
              "16 44 01 readback makes Comp meter visible");
        Access::forget(backend);
        Access::meterTick(backend);
        check(any(Access::issued(backend), [](const CivFrame& f) {
                  return f.cmd == cmd::kMeter && f.hasSub && f.sub == meter::kComp;
              }),
              "15 14 Comp poll resumes when speech processor is enabled");

        Access::deliver(backend, frame(cmd::kFunction, func::kCompressor, {0x00}));
        check(!Access::meterVisible(backend, MeterId::Comp),
              "16 44 00 readback hides Comp meter again");
    }

    // 2. Link RTT propagates from onLinkTick() to MeterPoller adaptive TX cadence.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        Access::setControlMetrics(backend, 10, 1);
        Access::linkTick(backend);
        check(Access::meterPollIntervalMs(backend, MeterId::Power) == 80
                  && Access::meterPollIntervalMs(backend, MeterId::Id) == 250,
              "onLinkTick propagates 10 ms LAN RTT to 80 ms Po cadence and 250 ms Id");
        Access::setControlMetrics(backend, 95, 5);
        Access::linkTick(backend);
        check(Access::meterPollIntervalMs(backend, MeterId::Power) == 200
                  && Access::meterPollIntervalMs(backend, MeterId::Swr) == 200
                  && Access::meterPollIntervalMs(backend, MeterId::Alc) == 200,
              "onLinkTick propagates 95 ms WAN RTT to 200 ms Po/SWR/ALC cadence");
    }

    // 3. Universal unkey TX:FWDPWR zeroing across native-watt Icom models (not only IC-9700).
    for (const char* modelName : {"IC-7300MK2", "IC-705"}) {
        TxTestAuthority authority;
        IcomCivBackend backend;
        backend.setTransmitContext(authority.context);
        Access::prepare(backend, modelName);
        QSignalSpy meterSpy(&backend, &IRadioBackend::meterUpdate);

        // Client-requested unkey clears TX:FWDPWR immediately.
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        Access::deliver(backend, frame(cmd::kMeter, meter::kPower, {0x01, 0x43}));
        meterSpy.clear();
        backend.setKeying(false, authority.operation);
        bool clearedOnClientUnkey = false;
        for (const auto& call : meterSpy) {
            if (call.at(0).toString() == QLatin1String("TX:FWDPWR")
                && call.at(1).toDouble() == 0.0) {
                clearedOnClientUnkey = true;
            }
        }
        check(clearedOnClientUnkey,
              "client unkey zeros TX:FWDPWR on native-watt Icom models");

        // Radio-reported unkey also clears TX:FWDPWR.
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        Access::deliver(backend, frame(cmd::kMeter, meter::kPower, {0x01, 0x43}));
        meterSpy.clear();
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x00}));
        bool clearedOnRadioUnkey = false;
        for (const auto& call : meterSpy) {
            if (call.at(0).toString() == QLatin1String("TX:FWDPWR")
                && call.at(1).toDouble() == 0.0) {
                clearedOnRadioUnkey = true;
            }
        }
        check(clearedOnRadioUnkey,
              "radio-reported unkey zeros TX:FWDPWR on native-watt Icom models");
    }

    // 4. Both late and current KEYED contradictions must reach the operator,
    //    and downgraded stale CI-V completion log level.
    {
        TxTestAuthority authority;
        IcomCivBackend backend;
        backend.setTransmitContext(authority.context);
        Access::prepare(backend, "IC-7300MK2");
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        Access::forget(backend);

        QSignalSpy transmitSpy(&backend, &IRadioBackend::transmitChanged);
        g_schedulerWarnings.clear();
        g_schedulerPrevious = qInstallMessageHandler(captureSchedulerWarnings);

        // Periodic 1C 00 poll is in flight when Emergency 1C 00 00 unkey displaces it.
        Access::queuePttRead(backend);
        backend.setKeying(false, authority.operation);

        // Pre-unkey reply 1C 00 01 arrives BEFORE 1C 00 00's FB ack (Observation::Stale).
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        check(std::ranges::any_of(g_schedulerWarnings, [](const QString& warning) {
                  return warning.contains(QLatin1String("radio reports KEYED after an unkey request"));
              }), "a displaced poll reporting KEYED after unkey still warns");
        check(Access::hasPendingPttIntent(backend) && !Access::audioGateOpen(backend),
              "the stale reply leaves unkey pending and TX audio gated");
        check(transmitSpy.size() == 1 && transmitSpy.first()[0].value<TransmitDelta>().mox == true,
              "a displaced poll reporting KEYED is republished immediately");
        g_schedulerWarnings.clear();
        transmitSpy.clear();

        // Now 1C 00 00 gets FB ack and the post-unkey confirmation read 1C 00 dispatches.
        // If the radio STILL answers 1C 00 01 (Observation::Accepted), the real safety warning fires.
        Access::deliver(backend, frame(kCivOk, {}, {}));
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        const bool realWarningFired = std::any_of(
            g_schedulerWarnings.cbegin(), g_schedulerWarnings.cend(), [](const QString& w) {
                return w.contains(QLatin1String("radio reports KEYED after an unkey request"));
            });
        check(realWarningFired && !Access::hasPendingPttIntent(backend)
                  && transmitSpy.count() == 1
                  && transmitSpy.last().at(0).value<TransmitDelta>().mox == true,
              "real post-unkey 1C 00 01 still emits safety warning and republishes radio truth");

        // Superseded non-PTT CI-V completion (normal slider drag) is downgraded below QtWarningMsg.
        g_schedulerWarnings.clear();
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x00}));
        Access::forget(backend);
        Access::queueRfPowerRead(backend);
        backend.setTxPower(50);
        const auto raw = encodeLevel(percentToLevelRaw(25));
        Access::deliver(backend, frame(cmd::kLevel, level::kRfPower, {raw[0], raw[1]}));
        const bool staleWarned = std::any_of(
            g_schedulerWarnings.cbegin(), g_schedulerWarnings.cend(), [](const QString& w) {
                return w.contains(QLatin1String("suppressed stale CI-V completion"));
            });
        check(!staleWarned,
              "suppressed stale CI-V completion is logged at debug, not warning");

        qInstallMessageHandler(g_schedulerPrevious);
        g_schedulerPrevious = nullptr;
    }

    // 5. Tier A2: Queued TX-only meter polls (15 11/12/13/14/16) are cancelled
    //    on BOTH client unkey (applyKeying(false)) and radio-reported 1C 00 00,
    //    and onMeterTick() does not re-queue TX meters while unkey is pending.
    {
        TxTestAuthority authority;
        IcomCivBackend backend;
        backend.setTransmitContext(authority.context);
        Access::prepare(backend, "IC-705");
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        Access::forget(backend);

        // Hold one non-meter read in flight so queued TX meters sit in m_queue.
        Access::queuePttRead(backend);
        for (const std::uint8_t sub : {meter::kPower, meter::kSwr, meter::kAlc,
                                       meter::kComp, meter::kId}) {
            Access::queueTxMeterRead(backend, sub);
        }
        const auto hasQueuedTxMeter = [](const IcomCivBackend& b) {
            const auto queued = Access::queuedRequests(b);
            return std::any_of(queued.begin(), queued.end(), [](const IcomCivScheduler::Request& r) {
                return r.replyCmd == cmd::kMeter && r.replyHasSub
                    && (r.replySub == meter::kPower || r.replySub == meter::kSwr
                        || r.replySub == meter::kAlc || r.replySub == meter::kComp
                        || r.replySub == meter::kId);
            });
        };
        check(hasQueuedTxMeter(backend), "queued TX meter reads exist before client unkey");

        backend.setKeying(false, authority.operation);
        check(!hasQueuedTxMeter(backend),
              "client unkey cancels all queued TX-only meter reads (15 11/12/13/14/16)");

        // Meter tick while unkey confirmation is still pending must not re-queue TX meters.
        Access::meterTick(backend);
        check(!hasQueuedTxMeter(backend),
              "onMeterTick does not re-queue TX-only meter reads while unkey is pending");

        // Confirm unkey and verify zero TX meter polls leak out on wire.
        Access::forgetSent(backend);
        Access::deliver(backend, frame(kCivOk, {}, {}));
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x00}));
        Access::pumpConfirmation(backend);
        const bool leakedTxMeter = any(Access::issued(backend), [](const CivFrame& f) {
            return f.cmd == cmd::kMeter && f.hasSub
                && (f.sub == meter::kPower || f.sub == meter::kSwr || f.sub == meter::kAlc
                    || f.sub == meter::kComp || f.sub == meter::kId);
        });
        check(!leakedTxMeter, "zero TX-only meter polls leak out after client unkey");

        // Radio-reported 1C 00 00 unkey also cancels queued TX-only meter reads.
        {
            IcomCivBackend radioUnkeyBackend;
            Access::prepare(radioUnkeyBackend, "IC-705");
            Access::deliver(radioUnkeyBackend, frame(cmd::kControl, control::kPtt, {0x01}));
            Access::forget(radioUnkeyBackend);
            Access::queuePttRead(radioUnkeyBackend);
            for (const std::uint8_t sub : {meter::kPower, meter::kSwr, meter::kAlc,
                                           meter::kComp, meter::kId}) {
                Access::queueTxMeterRead(radioUnkeyBackend, sub);
            }
            check(hasQueuedTxMeter(radioUnkeyBackend),
                  "queued TX meter reads exist before radio unkey");
            Access::forgetSent(radioUnkeyBackend);
            Access::deliver(radioUnkeyBackend, frame(cmd::kControl, control::kPtt, {0x00}));
            const bool leakedOnRadioUnkey = any(Access::issued(radioUnkeyBackend), [](const CivFrame& f) {
                return f.cmd == cmd::kMeter && f.hasSub
                    && (f.sub == meter::kPower || f.sub == meter::kSwr || f.sub == meter::kAlc
                        || f.sub == meter::kComp || f.sub == meter::kId);
            });
            check(!hasQueuedTxMeter(radioUnkeyBackend) && !leakedOnRadioUnkey,
                  "radio-reported 1C 00 00 unkey cancels all queued TX-only meter reads with zero leaks");
        }
    }

    // 6. Tier A1: Both RX (48->24 kHz) and TX (24->48 kHz) voice resamplers use
    //    the 12% voice transition band (~8.21 ms group delay, not 70.58 ms).
    {
        TxTestAuthority authority;
        IcomCivBackend backend;
        backend.setTransmitContext(authority.context);
        Access::prepare(backend, "IC-705");
        Access::sessionConnected(backend);
        Access::forgetIdentity(backend);
        Access::deliver(backend, frame(cmd::kReadId, 0, {0xA4}));
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));

        const int rxDelayFrames = Access::rxResamplerGroupDelayFrames(backend);
        check(rxDelayFrames > 0 && rxDelayFrames <= 420,
              "RX 48->24 kHz resampler uses 12% voice transition band (~394 frames / 8.21 ms)");

        const QByteArray pcm24k(480 * 2 * static_cast<int>(sizeof(qint16)), '\0');
        backend.submitTxAudio(pcm24k, 24000, TxAudioSource::Microphone, authority.context);
        const int txDelayFrames = Access::txResamplerGroupDelayFrames(backend);
        check(txDelayFrames > 0 && txDelayFrames <= 220,
              "TX 24->48 kHz resampler uses 12% voice transition band (~197 frames / 8.21 ms)");
    }
}

void testTierCTxPipeliningAtomicTripletAndLowLatencyMode()
{
    // 1. Paced TX read pipelining width: RX steady=1, TX LAN/Wi-Fi (<=50 ms)=3,
    //    TX WAN (>50 ms)=2, and immediate drop to 1 when unkey is pending.
    {
        TxTestAuthority authority;
        IcomCivBackend backend;
        backend.setTransmitContext(authority.context);
        Access::prepare(backend, "IC-705");
        check(Access::maxReadInFlight(backend) == 1,
              "steady RX keeps maxReadInFlight == 1");

        Access::setControlMetrics(backend, 25, 4);
        Access::linkTick(backend);
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        check(Access::maxReadInFlight(backend) == 3,
              "active TX with RTT <= 50 ms enables maxReadInFlight == 3");

        Access::setControlMetrics(backend, 80, 10);
        Access::linkTick(backend);
        check(Access::maxReadInFlight(backend) == 2,
              "active TX with RTT > 50 ms caps maxReadInFlight == 2");

        backend.setKeying(false, authority.operation);
        check(Access::maxReadInFlight(backend) == 1,
              "client unkey drops maxReadInFlight back to 1 while unkey is pending");
    }

    // 2. Atomic {Po, SWR, ALC} triplet batch emission via receiveMetersReady,
    //    55 ms fallback flush, duplicate-cycle flush, immediate non-triplet emission,
    //    and unkey discard + TX:FWDPWR zeroing.
    {
        TxTestAuthority authority;
        IcomCivBackend backend;
        backend.setTransmitContext(authority.context);
        Access::prepare(backend, "IC-705");
        Access::publishMeterDefs(backend);
        backend.setMeterVisible(MeterId::Power, true);
        backend.setMeterVisible(MeterId::Swr, true);
        backend.setMeterVisible(MeterId::Alc, true);
        backend.setMeterVisible(MeterId::Id, true);

        MeterModel model;
        QObject::connect(&backend, &IRadioBackend::meterDefined, &model,
                         &MeterModel::defineMeter);
        QObject::connect(&backend, &IRadioBackend::receiveMetersReady, &model,
                         &MeterModel::updateReceivedValues);
        Access::publishMeterDefs(backend);

        QSignalSpy batchSpy(&backend, &IRadioBackend::receiveMetersReady);
        QSignalSpy meterSpy(&backend, &IRadioBackend::meterUpdate);
        QSignalSpy txMetersSpy(&model, &MeterModel::txMetersChanged);
        QSignalSpy alcSpy(&model, &MeterModel::swAlcChanged);

        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));

        // Po arrives -> staged, timer armed, not emitted yet.
        Access::deliver(backend, frame(cmd::kMeter, meter::kPower, {0x01, 0x43}));  // 5 W
        check(batchSpy.isEmpty() && Access::txTripletFlushTimerActive(backend),
              "first TX triplet sample stages and arms 55 ms fallback timer");

        // Non-triplet Id arrives mid-triplet -> emits immediately on meterUpdate.
        Access::deliver(backend, frame(cmd::kMeter, meter::kId, {0x01, 0x21}));  // 2 A
        check(meterSpy.count() == 1
                  && meterSpy.last().at(0).toString() == QLatin1String("RAD:PACURRENT"),
              "Id emits immediately without waiting for TX triplet");

        // SWR arrives -> still staged waiting for ALC.
        Access::deliver(backend, frame(cmd::kMeter, meter::kSwr, {0x00, 0x48}));  // 1.5:1
        check(batchSpy.isEmpty(), "second TX triplet sample waits for ALC");

        // ALC arrives -> emits ONE atomic ReceiveMeterBatch with Power, Swr, Alc.
        Access::deliver(backend, frame(cmd::kMeter, meter::kAlc, {0x00, 0x60}));  // 50%
        check(batchSpy.count() == 1 && !Access::txTripletFlushTimerActive(backend),
              "completing {Po, SWR, ALC} emits one atomic batch and stops fallback timer");
        if (batchSpy.count() == 1) {
            const auto batch = qvariant_cast<ReceiveMeterBatch>(batchSpy.at(0).at(0));
            check(batch.current() && batch.samples.size() == 3
                      && batch.samples[0].id == static_cast<quint16>(MeterId::Power)
                      && batch.samples[1].id == static_cast<quint16>(MeterId::Swr)
                      && batch.samples[2].id == static_cast<quint16>(MeterId::Alc)
                      && std::fabs(batch.samples[0].value - 5.0f) < 0.05f
                      && std::fabs(batch.samples[1].value - 1.5f) < 0.05f
                      && std::fabs(batch.samples[2].value - 50.0f) < 0.5f,
                  "atomic batch carries Power, Swr, Alc in order with converted values");
        }
        check(txMetersSpy.count() == 1 && alcSpy.count() == 1
                  && txMetersSpy.last().at(2).toBool(),
              "MeterModel applies atomic TX triplet in one pass with valid SWR gating");

        // 55 ms fallback timeout flushes partial {Po, SWR} when ALC drops.
        batchSpy.clear();
        Access::deliver(backend, frame(cmd::kMeter, meter::kPower, {0x01, 0x43}));
        Access::deliver(backend, frame(cmd::kMeter, meter::kSwr, {0x00, 0x48}));
        check(batchSpy.isEmpty() && Access::txTripletFlushTimerActive(backend),
              "partial triplet stays staged until fallback timer fires");
        Access::flushTxTripletForTest(backend);
        check(batchSpy.count() == 1 && !Access::txTripletFlushTimerActive(backend),
              "55 ms fallback flush emits partial triplet");
        if (batchSpy.count() == 1) {
            const auto batch = qvariant_cast<ReceiveMeterBatch>(batchSpy.at(0).at(0));
            check(batch.samples.size() == 2
                      && batch.samples[0].id == static_cast<quint16>(MeterId::Power)
                      && batch.samples[1].id == static_cast<quint16>(MeterId::Swr),
                  "partial fallback batch contains arrived Po and SWR");
        }

        // Duplicate cycle arrival (Po arrives again before ALC) flushes previous batch first.
        batchSpy.clear();
        Access::deliver(backend, frame(cmd::kMeter, meter::kPower, {0x01, 0x43}));
        Access::deliver(backend, frame(cmd::kMeter, meter::kPower, {0x00, 0x83}));
        check(batchSpy.count() == 1 && Access::txTripletFlushTimerActive(backend),
              "second Po flushes incomplete prior triplet and stages fresh Po");

        // Client unkey discards staged non-zero TX triplet and emits TX:FWDPWR = 0.0.
        batchSpy.clear();
        meterSpy.clear();
        backend.setKeying(false, authority.operation);
        check(!Access::txTripletFlushTimerActive(backend) && batchSpy.isEmpty(),
              "unkey cancels fallback timer and discards staged non-zero triplet");
        bool zeroed = false;
        for (const auto& call : meterSpy) {
            if (call.at(0).toString() == QLatin1String("TX:FWDPWR")
                && call.at(1).toDouble() == 0.0) {
                zeroed = true;
            }
        }
        check(zeroed, "unkey emits TX:FWDPWR = 0.0 after discarding staged triplet");
        Access::flushTxTripletForTest(backend);
        check(batchSpy.isEmpty(), "flushing after unkey emits no stale triplet");
    }

    // 3. B2 low-latency TX queue mode wiring (live voice vs DATA/TCI) + key-on flush.
    {
        TxTestAuthority authority;
        IcomCivBackend backend;
        backend.setTransmitContext(authority.context);
        Access::prepare(backend, "IC-705");

        // Seed stale audio while keyed, then unkey & verify fresh key-on flushes.
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x01}));
        const QByteArray block(480 * 2 * static_cast<int>(sizeof(qint16)), '\0');
        backend.submitTxAudio(block, 24000, TxAudioSource::Microphone, authority.context);
        check(Access::sessionTxLowLatencyMode(backend),
              "live voice (Microphone + non-DATA) enables low-latency TX queue cap");

        backend.submitTxAudio(block, 24000, TxAudioSource::ClientLeveled, authority.context);
        check(!Access::sessionTxLowLatencyMode(backend),
              "TCI/DAX ClientLeveled audio disables low-latency cap (keeps 250 ms buffer)");

        backend.submitTxAudio(block, 24000, TxAudioSource::Microphone, authority.context);
        check(Access::sessionTxLowLatencyMode(backend),
              "returning to live Microphone re-enables low-latency TX queue cap");

        // DATA mode disables low-latency mode even for Microphone source.
        Access::deliver(backend, frame(cmd::kVfoMode, 0x00, {0x01, 0x01, 0x01}));
        check(!Access::sessionTxLowLatencyMode(backend),
              "DATA mode disables low-latency TX queue cap");

        // Return to voice mode, unkey, inject pre-key audio directly into session,
        // and verify fresh key-on flushes stale audio before live voice begins.
        Access::deliver(backend, frame(cmd::kVfoMode, 0x00, {0x01, 0x00, 0x01}));
        Access::deliver(backend, frame(cmd::kControl, control::kPtt, {0x00}));
        const int emptyDrainMs = Access::txAudioDrainMs(backend);
        std::vector<float> stale(1920, 0.25f);
        Access::session(backend)->sendAudio(stale, authority.context);
        check(Access::txAudioDrainMs(backend) > emptyDrainMs,
              "stale pre-key audio increases queued TX drain above empty baseline");
        backend.setKeying(true, authority.operation);
        check(Access::txAudioDrainMs(backend) == emptyDrainMs,
              "fresh key-on flushes stale pre-key TX audio back to empty baseline");
        check(Access::sessionTxLowLatencyMode(backend),
              "fresh voice key-on enables low-latency TX queue mode");
    }
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("icom-backend-seam-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    qRegisterMetaType<SliceDelta>("SliceDelta");
    qRegisterMetaType<MeterDef>("MeterDef");
    qRegisterMetaType<ReceiveMeterBatch>("ReceiveMeterBatch");

    testScopeBeforeIdentification();
    testNativeRecallAndMeterRanges();
    testDisconnectRetiresSession();
    testStaleGenerationDropped();
    testStandbyDisconnectGuards();
    testOwnedStandbyDisconnect();
    testIc9700StandbyDisconnect();
    testInterruptedStandbyOutcome();
    testRadioModelStandbyConsent();
    testSwrMinimumHold();
    testIc705PreampFrequencyRanges();
    testRangePreampReadPrecedesQueuedMeters();
    testReconnectSMeterWaitsForFrequency();
    testIc9700PreampWireState();
    testWaiterLifetime(app);
    testCapabilityFlags();
    testDialLockWireAndReadback();
    testDialLockReachesEverySlice();
    testClientTransverterQualification();
    testTuneDriveRestore();
    testTunePowerAppliesLive();
    testLateTuneRfPowerReplyIsNotTheSetting();
    testWfmRefusesTransmit();
    testPcAudioRestoresUsb();
    testCompoundModeWrite();
    testPassbandDecomposition();
    testModeNormalizationLeavesRadioFilterMemory();
    testPanIntents();
    testScrollFPanIntents();
    testScrollFFollowsTheDial();
    testScopeSelectorChangeReadsTheOtherScope();
    testSubScopeKeepsItsWindowOnMainReveal();
    testDualScopeFollowsOneScope();
    testIc7110MainVfoAndSelectedBand();
    testIc7110RegionalReadbackAndTune();
    testIc7110RapidMainVfoEdits();
    testIc7110DualwatchAndScopeSource();
    testIc7110SourceChangeRetiresGestures();
    testIc705IdentityGatesAudioAndTxSlice();
    testIc7110MonitorAudio();
    testScrollFEdgePanCrossesRangeBoundary();
    testScrollFEdgeWriteThrottle();
    testScrollFReselectsSlotOnRangeChange();
    testScrollFRefusalFallsBackToCenter();
    testFixedOnOperatorSlotRefusesGestures();
    testZoomPlacementFollowsScopeMode();
    testScopeStartupInitialisesFromRadio();
    testScopeStartupKeepsTheOperatorsSlot();
    testRefusedTuneDropsItsQueuedWindow();
    testCorrectiveDragSurvivesAnUnconfirmedWrite();
    testFixedClickReclaimsSlotFour();
    testRefusedTuneDropsItsSlotSelect();
    testScrollCUsesNoEdgeSlot();
    testScopeFallbackCancelsQueuedScrollF();
    testScrollFSeedHoldsTheVfo();
    testSupersededScopeSweep({"IC-7300MK2", 0xB6, 14'050'000, 14'250'000, 100'000});
    testSupersededScopeSweep({"IC-9700", 0xA2, 147'505'000, 147'905'000, 192'000});
    testSupersededScopeSweep({"IC-9700", 0xA2, 147'505'000, 147'905'000, 200'000});
    testSupersededScopeSweep(
        {"IC-7300MK2", 0xB6, 14'050'000, 14'250'000, 100'000, ScopeMode::ScrollF});
    testSupersededScopeSweep(
        {"IC-9700", 0xA2, 147'505'000, 147'905'000, 200'000, ScopeMode::ScrollF});
    testSupersededScopeHoldIsBounded();
    testSupersededQueuedReturn({"IC-7300MK2", 0xB6, 14'050'000, 14'250'000, 100'000});
    testSupersededQueuedReturn(
        {"IC-9700", 0xA2, 147'505'000, 147'905'000, 200'000, ScopeMode::ScrollF});
    testOperatorPickEndsStartupInit();
    testViewHoldFollowsScopeMode();
    testZeroWidthSweepKeepsTheHold();
    testStaleSlotReadDoesNotOverrideOurSelect();
    testCwProfileQualification();
    testCwTextLimits();
    testCwMemoryKeyerLazyPollingAndWrites();
    testReceiveAudioRatio();
    testTraceTags();
    testLeaseKeys();
    testFrequencyScrub();
    testScrubReasserts();
    testConnectedPeerAddress();
    testHostnameValidationAndLookupCancel();
    testStage2bTransportAndHostname();
    testStage2bSchedulerPttAndTransceive();
    testStage2bControlsRepeatersAndMeters();
    testTxMeterImmediateDispatchCompGateUnkeyZeroAndStalePtt();
    testTierCTxPipeliningAtomicTripletAndLowLatencyMode();

    if (g_failures == 0) {
        std::printf("icom_backend_seam_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
