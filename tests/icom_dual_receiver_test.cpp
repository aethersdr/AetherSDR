// Official IC-7610 A7380-7EX-4 pp.13-15 and IC-7760 A7788-8EX-2 pp.23-26.
// Inject decoded frames into the production backend. No sockets or radio peer.
#include "core/backends/SliceDelta.h"
#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/icom/IcomModels.h"
#include "core/backends/icom/IcomSession.h"
#include "core/backends/icom/IcomStream.h"
#include "core/backends/icom/IcomProtocol.h"
#include "core/Resampler.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/PanadapterModel.h"
#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"
#include <QCoreApplication>
#include <QEvent>
#include <QObject>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <array>
#include <functional>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ranges>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::icom;

namespace AetherSDR::icom {
struct IcomStreamTestAccess {
    static void replay(IcomStream& stream, std::uint16_t sequence)
    {
        stream.handleRetransmitRequest(buildRetransmitRequest(0, 0, sequence));
    }
    static void capture(IcomStream& stream, std::vector<std::vector<std::uint8_t>>& packets)
    {
        stream.m_testWriter = [&packets](std::span<const std::uint8_t> packet) {
            packets.emplace_back(packet.begin(),packet.end());
        };
        stream.m_ready = true;
    }
};
struct IcomCivBackendTestAccess {
    static IcomStream& captureSerial(IcomCivBackend& backend,
                                     std::vector<std::vector<std::uint8_t>>& packets)
    {
        IcomSession& session = *backend.m_session;
        session.m_serial = new IcomStream(&session);
        IcomStreamTestAccess::capture(*session.m_serial, packets);
        return *session.m_serial;
    }
    // No reply ever arrives, then the once-a-second link check runs.
    static void loseEveryReply(IcomCivBackend& backend)
    {
        const qint64 start = backend.nowMs();
        for (int i = 1; i <= 20; ++i) { backend.pumpCiv(start + i * 1000); }
        backend.onLinkTick();
        (void)backend.m_civScheduler.reset();
    }
    static void captureUplink(IcomCivBackend& backend,
                              std::vector<std::vector<std::uint8_t>>& packets)
    {
        backend.m_session->m_audio = new IcomStream(backend.m_session.get());
        IcomStreamTestAccess::capture(*backend.m_session->m_audio, packets);
    }
    static void pumpUplink(IcomCivBackend& backend) { backend.m_session->onTxPump(); }
    static void receiveAudio(IcomSession& session, std::uint16_t sequence, int bytes)
    {
        const auto packet = buildAudio(0,0,sequence,sequence,
            std::vector<std::uint8_t>(static_cast<std::size_t>(bytes),0));
        session.onAudioPayload(QByteArray(reinterpret_cast<const char*>(packet.data()),
            static_cast<qsizetype>(packet.size())));
    }
    static void receiveIdle(IcomSession& session)
    {
        const auto packet = buildIdle(0,0,100);
        session.onAudioPayload(QByteArray(reinterpret_cast<const char*>(packet.data()),
            static_cast<qsizetype>(packet.size())));
    }
    static void requestMedia(IcomSession& session, std::vector<std::vector<std::uint8_t>>& packets,
                              std::uint8_t hint, int channels = 0, std::uint8_t modelHint = 0)
    {
        session.m_control = new IcomStream(&session);
        IcomStreamTestAccess::capture(*session.m_control,packets);
        session.m_serial = new IcomStream(&session);
        session.m_audio = new IcomStream(&session);
        session.m_haveRadioId = true;
        session.m_authOk = true;
        session.m_advertisedCivAddress = hint;
        session.m_params.rxChannels = channels;
        session.m_params.modelHint = modelHint;
        session.requestStreamsIfReady();
    }
    static bool queuedPtt(IcomCivBackend& backend, bool key, const TxCoordinator::Operation& operation)
    {
        (void)backend.m_civScheduler.reset();
        backend.m_civTrace.clear();
        backend.setKeying(key,operation);
        backend.pumpCiv(backend.nowMs() + 30);
        const QString expected = key ? QStringLiteral("fe fe 50 e0 1c 00 01 fd")
                                     : QStringLiteral("fe fe 50 e0 1c 00 00 fd");
        return std::ranges::any_of(backend.m_civTrace,[&](const auto& entry) {
            return entry.outbound && entry.hex == expected;
        });
    }
    static void prepare(IcomCivBackend& backend, std::uint8_t model, bool knownLanOutput = true,
                        bool keepStartup = false)
    {
        backend.m_session = std::make_unique<IcomSession>(); // unstarted, no sockets
        backend.m_session->setCivAddress(0x50); // identity != configured bus address
        backend.m_model = &unknownModel();
        backend.m_deviceName = QStringLiteral("Operator-named RF deck");
        backend.m_connected = true;
        backend.m_sessionGeneration = 7;
        backend.m_civReported = 0;
        emit backend.connected();
        CivFrame identity;
        identity.from = 0x50;
        identity.to = kControllerAddress;
        identity.cmd = cmd::kReadId;
        identity.hasSub = true;
        identity.sub = 0;
        identity.data = {model};
        backend.onCivFrame(identity,7);
        if (keepStartup) { return; }
        (void)backend.m_civScheduler.reset();
        backend.m_connectHydrating = false;
        backend.updateReadPipelineWidth();
        backend.m_civTrace.clear();
        backend.m_lanOutputReadStartedAt.reset();
        backend.m_lanOutputUnknownWarned = false;
        if (knownLanOutput) { backend.m_lanOutput = 0; }
    }
    static void inject(IcomCivBackend& backend, std::vector<std::uint8_t> body,
                       std::uint64_t generation = 7, std::uint8_t source = 0x50,
                       std::uint8_t dest = kControllerAddress)
    {
        std::vector<std::uint8_t> wire{0xfe,0xfe,dest,source};
        wire.insert(wire.end(), body.begin(), body.end());
        wire.push_back(0xfd);
        const auto parsed = parseFrame(wire);
        if (parsed) { backend.onCivFrame(*parsed, generation); }
    }
    static void injectBroadcast(IcomCivBackend& backend, std::vector<std::uint8_t> body,
                                std::uint64_t generation = 7, std::uint8_t source = 0x50)
    {
        inject(backend, std::move(body), generation, source, kBroadcastAddress);
    }
    static void flushTransceiveTrailing(IcomCivBackend& b)
    {
        b.m_dualTransceiveTrailingTimer->stop();
        b.flushDualTransceiveTrailingRead();
    }
    static void nextSlot(IcomCivBackend& b)
    {
        b.pumpCiv(b.m_civScheduler.stats().lastDispatchMs + IcomCivScheduler::kSlotMs);
    }
    static bool trailingTimerActive(const IcomCivBackend& b)
    {
        return b.m_dualTransceiveTrailingTimer && b.m_dualTransceiveTrailingTimer->isActive();
    }
    static std::uint64_t mainFrequency(const IcomCivBackend& b) { return b.m_receivers[0].frequencyHz; }
    static bool interactiveQuiet(const IcomCivBackend& b)
    {
        return b.m_civScheduler.isInteractiveQuiet(b.nowMs());
    }
    static std::optional<IcomCivScheduler::Priority> queuedOrInFlightPriority(
        const IcomCivBackend& b, const std::vector<std::uint8_t>& frame)
    {
        for (const auto& slot : b.m_civScheduler.m_inFlight) {
            if (slot.request.frame == frame) { return slot.request.priority; }
        }
        for (const auto& queued : b.m_civScheduler.m_queue) {
            if (queued.request.frame == frame) { return queued.request.priority; }
        }
        return std::nullopt;
    }
    static void resetPollPhase(IcomCivBackend& b, int phase)
    {
        b.m_dualControlPollPhase = phase;
    }
    static void markTransceiveRecent(IcomCivBackend& b)
    {
        b.m_lastTransceiveAtMs = b.nowMs();
    }
    static void expireTransceiveLock(IcomCivBackend& b)
    {
        b.m_dualTransceiveLastFreqAtMs = b.nowMs() - b.kDualTransceiveLockExpiryMs - 10;
        b.m_lastDualTransceiveFreqPollMs.reset();
        ++b.m_dualTransceiveProbeEpoch;
    }
    static std::optional<int> lockedTransceiveReceiver(const IcomCivBackend& b)
    {
        return b.m_dualTransceiveReceiver;
    }
    static std::vector<std::vector<std::uint8_t>> queuedAndInFlightFrames(const IcomCivBackend& b)
    {
        std::vector<std::vector<std::uint8_t>> out;
        for (const auto& slot : b.m_civScheduler.m_inFlight) {
            out.push_back(slot.request.frame);
        }
        for (const auto& queued : b.m_civScheduler.m_queue) {
            out.push_back(queued.request.frame);
        }
        return out;
    }
    static void events() { for (int i=0; i<4; ++i) { QThread::msleep(10); QCoreApplication::processEvents(); } }
    static bool hydrating(const IcomCivBackend& b) { return b.m_connectHydrating; }
    static void clearCommands(IcomCivBackend& b) { (void)b.m_civScheduler.reset(); b.m_civTrace.clear(); }
    static void pump(IcomCivBackend& b) { b.pumpCiv(b.nowMs() + 30); }
    static bool sent(const IcomCivBackend& b, const std::vector<std::uint8_t>& wire)
    {
        const QString hex = QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(wire.data()), wire.size()).toHex(' '));
        return std::ranges::any_of(b.m_civTrace, [&](const auto& row) { return row.outbound && row.hex == hex; });
    }
    static std::size_t queueDepth(const IcomCivBackend& b) { return b.m_civScheduler.stats().queueDepth; }
    static bool sentOrQueued(const IcomCivBackend& b, const std::vector<std::uint8_t>& wire)
    {
        return sent(b, wire) || std::ranges::any_of(b.m_civScheduler.m_queue,
            [&](const auto& queued) { return queued.request.frame == wire; });
    }
    static bool inFlightAny(const IcomCivBackend& b, const std::vector<std::uint8_t>& frame)
    {
        const std::string key = b.semanticKey(frame);
        return std::ranges::any_of(b.m_civScheduler.m_inFlight,
            [&](const auto& slot) { return slot.request.key == key; });
    }
    static int borrowedSlot(const IcomCivBackend& b, int receiver) { return b.m_receivers[receiver].borrowedSlot; }
    static std::size_t snapshots(const IcomCivBackend& b) { return b.m_dualSavedPresets.size(); }
    static auto snapshot(const IcomCivBackend& b, int slot) { return b.m_dualSavedPresets.at({6, slot}); }
    static void audio(IcomCivBackend& b, const std::vector<float>& pcm) { b.onDualAudio(pcm); }
    static void monoAudio(IcomCivBackend& b, const std::vector<float>& pcm) { b.onAudio(pcm); }
    static void queueOperatorMenuRead(IcomCivBackend& b, int item)
    {
        const auto frame = cmdReadSetting(b.m_session->civAddress(), item);
        b.queueRead(frame, b.semanticKey(frame), IcomCivScheduler::Priority::Operator);
    }
    static bool inFlight(const IcomCivBackend& b, const std::vector<std::uint8_t>& frame)
    {
        return b.m_civScheduler.stats().inFlightKey == b.semanticKey(frame);
    }
    static void pollLan(IcomCivBackend& b) { b.pollDualReceivers(); }
    static void linkTick(IcomCivBackend& b) { b.onLinkTick(); }
    // Makes a running AF/IF grace clock exactly one interval old as of now.
    // With no clock running there is nothing to expire. pump() dispatches at
    // nowMs() + 30, so a stamp can sit in the future; setting it, rather than
    // subtracting, keeps the interval whole. The scheduler sees no time pass,
    // so the caller completes every transaction with an injected reply.
    static void expireLanGrace(IcomCivBackend& b)
    {
        if (b.m_lanOutputReadStartedAt) { b.m_lanOutputReadStartedAt = b.nowMs() - b.kLanOutputReadTimeoutMs; }
    }
    static bool holdRead(IcomCivBackend& b, const std::vector<std::uint8_t>& frame)
    {
        clearCommands(b);
        b.queueRead(frame, b.semanticKey(frame), IcomCivScheduler::Priority::Control);
        b.pumpCiv(b.nowMs());
        return inFlight(b, frame);
    }
    static void clearSplit(IcomCivBackend& b) { b.m_dualSplit.reset(); }
    // Borrow Dualwatch so restoration has a readback to wait for, then lose the
    // transport while the bounded wait is running.
    static bool restoreAcrossSessionLoss(IcomCivBackend& b, bool& abortRequested)
    {
        b.m_session->m_linkHealthy = true; // lose the link during restoration, not before it
        b.m_dualWatchOwned = true;
        b.m_dualWatch = true;
        QTimer::singleShot(40, &b, [&b, &abortRequested] {
            abortRequested = sentOrQueued(b, cmdAbortCwMessage(0x50));
            b.onSessionDisconnected(QStringLiteral("transport lost"));
        });
        return b.restoreDualScopePresetsConfirmed();
    }
    // Answer the Dualwatch restore late, as a slow link with lost replies does.
    static bool restoreWithLateReply(IcomCivBackend& b, int delayMs)
    {
        b.m_session->m_linkHealthy = true;
        b.m_dualWatchOwned = true;
        b.m_dualWatch = true;
        QTimer::singleShot(delayMs, &b, [&b] { inject(b, {0x07, 0xc2, 0}); });
        return b.restoreDualScopePresetsConfirmed();
    }
    struct RestoreStep {
        qint64 delayMs;
        std::vector<std::uint8_t> reply;
    };
    // Drive the backend and its scheduler on the same clock. Host scheduling
    // changes only how long the test runs, never a reply's age on arrival.
    static bool runRestore(IcomCivBackend& b, const std::vector<RestoreStep>& steps,
                           qint64* elapsedMs = nullptr)
    {
        b.m_session->m_linkHealthy = true;
        constexpr qint64 kStartMs = 60'000;
        b.m_nowMsForTest = kStartMs;
        std::size_t next = 0;
        QTimer driver;
        QObject::connect(&driver, &QTimer::timeout, &b, [&] {
            if (next < steps.size()) {
                const RestoreStep& step = steps[next++];
                *b.m_nowMsForTest += step.delayMs;
                if (!step.reply.empty()) { inject(b, step.reply); }
            } else {
                *b.m_nowMsForTest += 50;
            }
            b.pumpCiv(b.nowMs());
            if (b.nowMs() - kStartMs > 15'000) { b.m_session->m_linkHealthy = false; }
        });
        driver.start(20);
        const bool confirmed = b.restoreDualScopePresetsConfirmed();
        if (elapsedMs) { *elapsedMs = b.nowMs() - kStartMs; }
        b.m_nowMsForTest.reset();
        return confirmed;
    }
    static bool restoreRefusedByRadio(IcomCivBackend& b, qint64& elapsedMs)
    {
        b.m_dualSavedPresets[{6, 4}] = ScopeEdgeWindow{14'000'000, 14'350'000};
        b.m_dualWrittenPresets[{6, 4}] = ScopeEdgeWindow{14'050'000, 14'250'000};
        return runRestore(b, {{40, {0xfb}}, {40, {0xfa}}, {40, {0xfa}}, {40, {0xfb}}}, &elapsedMs);
    }
    static std::vector<std::uint8_t> presetReply(int range, int slot, ScopeEdgeWindow edges)
    {
        std::vector<std::uint8_t> preset{0x27, 0x1e, encodeBcdByte(range), encodeBcdByte(slot)};
        for (const auto hz : {edges.lowerHz, edges.upperHz}) {
            const auto encoded = encodeFreq(hz);
            preset.insert(preset.end(), encoded.begin(), encoded.end());
        }
        return preset;
    }
    static bool restorePresetAndSlotLate(IcomCivBackend& b)
    {
        b.m_dualSavedPresets[{6, 4}] = ScopeEdgeWindow{14'000'000, 14'350'000};
        b.m_dualWrittenPresets[{6, 4}] = ScopeEdgeWindow{14'050'000, 14'250'000};
        b.m_receivers[0].originalSlot = 1;
        b.m_receivers[0].borrowedSlot = 4;
        b.m_receivers[0].edgeSlot = 4;
        return runRestore(b, {{40, {0xfb}}, {40, {0xfb}}, {400, {}}, {40, {0xfb}},
                              {400, presetReply(6, 4, b.m_dualSavedPresets.at({6, 4}))},
                              {10, {0x27, 0x16, 0, 1}}})
            && b.m_civScheduler.stats().lateReplies == 2;
    }
    static bool restoreIgnoresUnsolicitedBeforeRead(IcomCivBackend& b)
    {
        b.m_dualSavedPresets[{6, 4}] = ScopeEdgeWindow{14'000'000, 14'350'000};
        b.m_dualWrittenPresets[{6, 4}] = ScopeEdgeWindow{14'050'000, 14'250'000};
        return runRestore(b, {{10, presetReply(6, 4, b.m_dualSavedPresets.at({6, 4}))},
                              {30, {0xfb}}, {40, {0xfa}}, {40, {0xfa}}, {40, {0xfb}}});
    }
    static bool restoreUnanswered(IcomCivBackend& b, qint64& elapsedMs)
    {
        b.m_dualWatchOwned = true;
        b.m_dualWatch = true;
        return runRestore(b, {}, &elapsedMs);
    }
    static bool restoreManyPresets(IcomCivBackend& b, int count, bool answer, qint64& elapsedMs)
    {
        std::vector<RestoreStep> replies{{300, {0xfb}}}; // emergency unkey
        for (const auto& range : b.scopeEdgeRanges()) {
            for (int slot : {3, 4}) {
                if (count == 0) { break; }
                --count;
                const ScopeEdgeWindow saved{range.lowerHz + 10'000, range.lowerHz + 100'000};
                b.m_dualSavedPresets[{range.number, slot}] = saved;
                b.m_dualWrittenPresets[{range.number, slot}] = {saved.lowerHz + 1000, saved.upperHz};
                replies.push_back({300, {0xfb}});
                replies.push_back({300, presetReply(range.number, slot, saved)});
            }
        }
        for (std::uint8_t rx : {0, 1}) {
            auto& state = b.m_receivers[rx];
            state.originalSlot = 1;
            state.edgeSlot = state.borrowedSlot = 3 + rx;
            replies.push_back({300, {0xfb}});
            replies.push_back({300, {0x27, 0x16, rx, 1}});
        }
        b.m_dualWatchOwned = true;
        b.m_dualWatch = true;
        replies.push_back({300, {0xfb}});
        replies.push_back({300, {0x07, 0xc2, 0}});
        if (!answer) { replies.clear(); }
        return runRestore(b, replies, &elapsedMs);
    }
    static bool restoring(const IcomCivBackend& b) { return b.m_dualRestoring; }
    static bool sessionOpen(const IcomCivBackend& b) { return b.m_session != nullptr; }
    static std::string inFlightReadKey(IcomCivBackend& b, const std::vector<std::uint8_t>& frame)
    {
        (void)b.m_civScheduler.reset();
        b.queueRead(frame, b.semanticKey(frame), IcomCivScheduler::Priority::Control);
        b.pumpCiv(b.nowMs() + 30);
        return b.m_civScheduler.stats().inFlightKey;
    }
    static std::string writeKey(const IcomCivBackend& b, const std::vector<std::uint8_t>& frame)
    {
        return b.semanticKey(b.receiverCommand(frame));
    }
    static void receiverKnown(IcomCivBackend& b, bool mode, std::uint64_t frequency)
    {
        b.m_receivers[b.m_dualTxReceiver].modeKnown = mode;
        b.m_receivers[b.m_dualTxReceiver].frequencyHz = frequency;
    }
    static bool tuneRefused(IcomCivBackend& b, const TxTestAuthority& authority)
    {
        clearCommands(b);
        const int previousPower = b.m_preTuneTxPowerPercent;
        b.setTransmitContext(authority.context);
        b.setTune(true, 3, authority.operation);
        pump(b);
        return !b.m_tuning && b.m_preTuneTxPowerPercent == previousPower
            && std::ranges::none_of(b.m_civTrace, [](const auto& row) { return row.outbound; });
    }
    static void expireScopeWarning(IcomCivBackend& b) { b.m_lastScopeRejectionWarningAt.reset(); }
    static bool tuning(const IcomCivBackend& b) { return b.m_tuning; }
    static int data(const IcomCivBackend& b, int receiver) { return b.m_receivers[receiver].data; }
    static auto confirmation(const IcomCivBackend& b, const std::vector<std::uint8_t>& wire)
    { return b.confirmationFor(wire); }
    static auto key(const IcomCivBackend& b, const std::vector<std::uint8_t>& wire)
    { return b.semanticKey(wire); }
    static auto addressed(const IcomCivBackend& b, const std::vector<std::uint8_t>& wire)
    { return b.receiverCommand(wire); }
    static int tx(const IcomCivBackend& b) { return b.m_dualTxReceiver; }
    static auto dualWatch(const IcomCivBackend& b) { return b.m_dualWatch; }
    static bool requestDualWatch(IcomCivBackend& backend)
    {
        (void)backend.m_civScheduler.reset();
        backend.m_civTrace.clear();
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("receiver.dualwatch"),77,QStringLiteral("on"));
        backend.pumpCiv(backend.nowMs()+30);
        return std::ranges::any_of(backend.m_civTrace,[](const auto& entry) {
            return entry.outbound && entry.hex == QStringLiteral("fe fe 50 e0 07 c2 01 fd");
        });
    }
    static int dataItem(const IcomCivBackend& b) { return b.currentModulationProfile()->dataInputItem; }
    static QString warning(const IcomCivBackend& b) { return b.m_lastModInputWarning; }
    static void pcAudio(IcomCivBackend& b) { b.m_pcAudioEnabled = true; }
    static auto txFrequency(const IcomCivBackend& b) { return b.m_dualTxFrequencyHz; }
    static std::uint64_t scopeFrames(const IcomCivBackend& b, int receiver)
    { return b.m_receivers[receiver].scopeFrames; }
    static double reference(const IcomCivBackend& b, int receiver)
    { return b.m_receivers[receiver].calibration.referenceDb; }
    static std::uint64_t audioFrames(const IcomCivBackend& b, int receiver)
    { return b.m_receivers[receiver].audioFrames; }
    static std::size_t edgesOnWire(const IcomCivBackend& b, int receiver)
    { return b.m_receivers[receiver].edgesOnWire.size(); }
    static qint64 newestEdgeAnswerAfterDispatchMs(const IcomCivBackend& b, int receiver)
    {
        const auto& onWire = b.m_receivers[receiver].edgesOnWire;
        return onWire.empty() ? -1 : onWire.back().answeredByMs - b.m_civScheduler.stats().lastDispatchMs;
    }
    // The radio has not answered the writes on the wire, however long the test took.
    static void radioStillApplying(IcomCivBackend& b, int receiver)
    { for (auto& sent : b.m_receivers[receiver].edgesOnWire) { sent.answeredByMs = b.nowMs() + 60'000; } }
    static void radioAnswerTimePassed(IcomCivBackend& b, int receiver)
    { for (auto& sent : b.m_receivers[receiver].edgesOnWire) { sent.answeredByMs = b.nowMs(); } }
    static void armWindowThrottle(IcomCivBackend& b, int receiver)
    { b.m_receivers[receiver].lastWindowWriteMs = b.nowMs(); }
    static void clearWindowThrottle(IcomCivBackend& b, int receiver)
    { b.m_receivers[receiver].lastWindowWriteMs = b.nowMs() - 1000; }
    // A read goes out on a clock far enough ahead that it cannot time out in the test.
    static void holdReadInFlight(IcomCivBackend& b, int item)
    {
        queueOperatorMenuRead(b, item);
        b.pumpCiv(b.nowMs() + 60'000);
    }
    static bool windowFlushPending(const IcomCivBackend& b, int receiver)
    { return b.m_receivers[receiver].windowFlushScheduled; }
    // Flush a throttled window write now rather than after its real 200 ms.
    static void flushWindow(IcomCivBackend& b, int receiver)
    {
        auto& state = b.m_receivers[receiver];
        state.windowFlushScheduled = false;
        ++state.windowEpoch;
        b.flushDualScopeWindow(receiver);
    }
};
}

int failures = 0;
QStringList scopeWarnings;
void captureScopeWarning(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (type == QtWarningMsg && QString::fromLatin1(context.category) == QLatin1String("aether.icom.pan")
        && message.startsWith(QLatin1String("scope sweep rejected:"))) { scopeWarnings.append(message); }
}
void check(bool value, const char* message)
{
    std::printf("%s %s\n", value ? "PASS" : "FAIL", message);
    failures += !value;
}
std::vector<std::uint8_t> makeScope(int receiver, int mode, std::uint64_t a,
                                 std::uint64_t b, bool outOfRange = false)
{
    std::vector<std::uint8_t> body{0x27,0,static_cast<std::uint8_t>(receiver),1,1,
                                 static_cast<std::uint8_t>(mode)};
    const auto first = encodeFreq(a), second = encodeFreq(b);
    body.insert(body.end(), first.begin(), first.end());
    body.insert(body.end(), second.begin(), second.end());
    body.push_back(outOfRange ? 1 : 0);
    if (!outOfRange) {
        body.resize(body.size() + 689, 0);
        body[17 + 344] = 200; // center bin
        body[17 + 600] = 100; // would have been truncated at 475
    }
    return body;
}

// MAIN in Fixed: jump to J, return to R, then jump to J again inside the write
// throttle, with a sweep of J arriving before the throttle sends the second
// write. R is either on the wire, unshown, or still queued behind a read.
bool dualMoveBackAndAgain(IcomCivBackend& backend, std::uint8_t model, std::vector<double>& centers,
                          bool returnOnWire = true)
{
    using Access = IcomCivBackendTestAccess;
    Access::prepare(backend, model);
    const auto injectWire = [&](const std::vector<std::uint8_t>& wire) {
        Access::inject(backend, {wire.begin() + 4, wire.end() - 1});
    };
    injectWire(buildFrameSub(0x50,0x25,0,encodeFreq(14100000)));
    injectWire(buildFrameSub(0x50,0x25,1,encodeFreq(14300000)));
    Access::inject(backend, makeScope(0,1,14000000,14200000));
    Access::inject(backend, {0x27,0x16,0,1});
    Access::inject(backend, {0x27,0x16,1,1});
    QObject::connect(&backend, &IRadioBackend::panCenterBandwidthChanged,
                     [&centers](const QString& id, double center, double) {
                         if (id == QStringLiteral("0")) { centers.push_back(center); }
                     });
    const auto jump = cmdScopeFixedEdge(0x50,6,4,14050000,14250000);
    const auto back = cmdScopeFixedEdge(0x50,6,4,14000000,14200000);

    Access::clearCommands(backend);
    backend.setPanCenter(QStringLiteral("0"),14150000,IRadioBackend::PanCenterIntent::Range);
    Access::inject(backend, makeScope(0,1,14000000,14200000));
    check(centers.empty(), "dual: an old sweep cannot publish geometry during a deferred window move");
    Access::events();
    injectWire(cmdScopeFixedEdge(0x50,6,4,14000000,14500000));
    Access::pump(backend);
    if (!Access::sent(backend,jump)) {
        check(false, "dual: the first window move writes the borrowed preset");
        return false;
    }
    Access::inject(backend, {0x27,0x16,0,4});
    Access::inject(backend, makeScope(0,1,14050000,14250000));

    Access::clearCommands(backend);
    Access::clearWindowThrottle(backend,0);
    if (!returnOnWire) {
        Access::holdReadInFlight(backend, 1);
    }
    backend.setPanCenter(QStringLiteral("0"),14100000,IRadioBackend::PanCenterIntent::Range);
    Access::events();
    if (returnOnWire) {
        Access::pump(backend);
        check(Access::sent(backend,back) && Access::edgesOnWire(backend,0) == 1,
              "dual: the return write goes on the wire");
        Access::radioStillApplying(backend,0);
        Access::clearCommands(backend);
    } else {
        check(Access::sentOrQueued(backend,back) && !Access::sent(backend,back),
              "dual: the return write waits behind the read in flight");
    }

    Access::armWindowThrottle(backend,0);
    backend.setPanCenter(QStringLiteral("0"),14150000,IRadioBackend::PanCenterIntent::Range);
    QCoreApplication::processEvents();
    check(Access::windowFlushPending(backend,0), "dual: the second window move waits for the write throttle");
    Access::inject(backend, makeScope(0,1,14050000,14250000));
    Access::flushWindow(backend,0);
    if (!returnOnWire) {
        const bool replaced = Access::sentOrQueued(backend,jump) && !Access::sentOrQueued(backend,back);
        check(replaced, "dual: the second window write replaces a return write still queued");
        return replaced;
    }
    Access::pump(backend);
    const bool second = Access::sent(backend,jump);
    check(second, "dual: a sweep showing the first move cannot cancel the second window write");
    return second;
}

void testDualSupersededScopeMove(std::uint8_t model)
{
    using Access = IcomCivBackendTestAccess;
    IcomCivBackend backend;
    std::vector<double> centers;
    if (!dualMoveBackAndAgain(backend, model, centers)) { return; }
    centers.clear();
    Access::inject(backend, makeScope(0,1,14050000,14250000));
    Access::inject(backend, makeScope(0,1,14000000,14200000));
    check(centers.empty(), "dual: neither an old sweep of the second window nor the return window "
                           "publishes before the radio shows the return write");
    Access::inject(backend, makeScope(0,1,14050000,14250000));
    check(!centers.empty() && std::abs(centers.back() - 14.15) < 1e-9,
          "dual: the final view is the second move's window");
}

// The second move holds only for the radio's answer time to the earlier write,
// and never across a scope mode change or a disconnect.
void testDualSupersededHoldIsBounded(std::uint8_t model)
{
    using Access = IcomCivBackendTestAccess;
    {
        IcomCivBackend backend;
        std::vector<double> centers;
        if (!dualMoveBackAndAgain(backend, model, centers)) { return; }
        check(Access::edgesOnWire(backend,0) == 2 && Access::newestEdgeAnswerAfterDispatchMs(backend,0) == 300,
              "dual: an edge write on the wire is awaited for 300 ms from its dispatch");
        Access::radioAnswerTimePassed(backend,0);
        centers.clear();
        Access::inject(backend, makeScope(0,1,14050000,14250000));
        check(!centers.empty() && Access::edgesOnWire(backend,0) == 0,
              "dual: after the answer time a sweep of the latest window is believed");
    }
    {
        IcomCivBackend backend;
        std::vector<double> centers;
        if (!dualMoveBackAndAgain(backend, model, centers)) { return; }
        centers.clear();
        Access::inject(backend, makeScope(0,3,14050000,14250000));
        check(!centers.empty() && Access::edgesOnWire(backend,0) == 0,
              "dual: a scope mode change drops the edge writes awaited on the wire");
    }
    {
        IcomCivBackend backend;
        std::vector<double> centers;
        if (!dualMoveBackAndAgain(backend, model, centers)) { return; }
        centers.clear();
        Access::inject(backend, {cmd::kScope, scope::kMode, 0, 3});
        Access::inject(backend, makeScope(0,3,14050000,14250000));
        check(!centers.empty() && Access::edgesOnWire(backend,0) == 0,
              "dual: a scope mode reply drops the edge writes awaited on the wire");
    }
    {
        IcomCivBackend backend;
        std::vector<double> centers;
        if (!dualMoveBackAndAgain(backend, model, centers)) { return; }
        check(Access::edgesOnWire(backend,0) == 2, "dual: both edge writes are awaited before the disconnect");
        backend.disconnectRadio();
        check(Access::edgesOnWire(backend,0) == 0, "dual: a disconnect drops the edge writes awaited on the wire");
    }
}

void testCwTransmitReceiver(std::uint8_t model)
{
    using Access = IcomCivBackendTestAccess;
    TxTestAuthority authority;
    int completions = 0;
    std::vector<std::vector<std::uint8_t>> packets;
    IcomCivBackend backend;
    Access::prepare(backend, model);
    IcomStream& serial = Access::captureSerial(backend, packets);
    const auto text = cmdSendCwMessage(0x50, "CQ");
    const auto send = [&] { return backend.sendCwText(QStringLiteral("CQ"), authority.operation); };
    const auto refused = [&] {
        Access::clearCommands(backend);
        return !send().isEmpty() && !Access::sentOrQueued(backend, text);
    };
    Access::inject(backend, {0x25, 0, 0, 0, 0x07, 0x14, 0});
    Access::inject(backend, {0x26, 0, 0x03, 0, 1});
    check(refused(), "CW text requires confirmed split even with MAIN in CW");
    Access::inject(backend, {0x0f, 1});
    Access::inject(backend, {0x25, 1, 0, 0, 0x07, 0x07, 0});
    check(refused(), "CW text requires the SUB TX mode");
    Access::inject(backend, {0x26, 1, 0x01, 0, 1});
    check(refused(), "CW on MAIN cannot authorize text with SUB in USB");
    Access::inject(backend, {0x26, 1, 0x07, 0, 1});
    Access::receiverKnown(backend, true, 0);
    check(refused(), "CW text requires the SUB TX frequency");
    Access::inject(backend, {0x25, 1, 0, 0, 0x07, 0x07, 0});
    Access::clearCommands(backend);
    check(send().isEmpty() && Access::sentOrQueued(backend, text), "confirmed SUB in CW-R accepts text");
    Access::clearCommands(backend);
    check(backend.requestSliceControl(0, {SliceControlRequest::Field::TxSlice, true})
              == ReceiveDispatch::Dispatched, "request MAIN for CW");
    check(!send().isEmpty() && !Access::sentOrQueued(backend, text), "pending MAIN blocks CW");
    Access::inject(backend, {0xfa});
    Access::inject(backend, {0x0f, 1});
    check(refused(), "rejected MAIN and a contradictory SUB reply still block CW");
    backend.abortCwText(authority.operation);
    check(Access::sent(backend, cmdAbortCwMessage(0x50)), "CW Stop remains available during selection");

    Access::inject(backend, {0x0f, 0});
    check(Access::holdRead(backend, buildFrame(0x50, cmd::kDuplex)), "hold a split read ahead of text");
    check(backend.sendCwText(QStringLiteral("CQ"), authority.operation,
              TxCoordinator::Completion([&completions] { ++completions; })).isEmpty()
              && Access::sentOrQueued(backend, text) && !Access::sent(backend, text),
          "confirmed MAIN queues text behind a read");
    Access::inject(backend, {0x0f, 1});
    Access::pump(backend);
    check(!Access::sentOrQueued(backend, text) && completions == 1,
          "changing TX receiver discards queued text and completes it once");

    Access::clearCommands(backend);
    packets.clear();
    check(send().isEmpty(), "confirmed SUB accepts a fresh operator request");
    Access::pump(backend);
    if (packets.empty() || !std::ranges::equal(serialPayload(packets.back()), text)) {
        check(false, "CW reaches the injected serial writer");
        return;
    }
    const auto original = packets.back();
    const std::uint16_t sequence = parseHeader(original).seq;
    Access::inject(backend, {0x0f, 1});
    Access::inject(backend, {0x26, 1, 0x07, 0, 1});
    Access::inject(backend, {0x25, 0, 0, 0, 0x09, 0x14, 0});
    const auto before = packets.size();
    IcomStreamTestAccess::replay(serial, sequence);
    check(packets.size() == before + 1 && packets.back() == original,
          "duplicate reports and tuning the other receiver preserve a valid retry");
    Access::inject(backend, {0x0f, 0});
    Access::inject(backend, {0x0f, 1});
    IcomStreamTestAccess::replay(serial, sequence);
    check(packets.back().size() == kHeaderSize && parseHeader(packets.back()).seq == sequence,
          "returning to the original TX receiver cannot revive old CW text");

    Access::clearCommands(backend);
    backend.setSliceFrequency(1, 7'080'000);
    check(!send().isEmpty(), "CW waits for a pending TX retune");
    Access::inject(backend, {0x25, 1, 0, 0, 0x08, 0x07, 0});
    Access::clearCommands(backend);
    check(send().isEmpty(), "TX frequency readback allows a new CW message");
    check(Access::holdRead(backend, buildFrame(0x50, cmd::kDuplex)), "hold a read for a TX mode change");
    check(send().isEmpty() && Access::sentOrQueued(backend, text), "CW waits behind the read");
    Access::inject(backend, {0x26, 1, 0x01, 0, 1});
    Access::inject(backend, {0x0f, 1});
    Access::pump(backend);
    check(!Access::sentOrQueued(backend, text), "a mode change discards queued CW before dispatch");
    backend.disconnectRadio();
    check(Access::sent(backend, cmdAbortCwMessage(0x50)), "disconnect sends CW Stop on the active bus");
}

void testAntennas(std::uint8_t model)
{
    using Access = IcomCivBackendTestAccess;
    std::vector<std::vector<std::uint8_t>> packets;
    RadioModel radio;
    if (!radio.rebuildBackendForTest(QStringLiteral("icom"))) {
        check(false, "Icom antenna test backend builds");
        return;
    }
    auto& backend = static_cast<IcomCivBackend&>(*radio.backend());
    Access::prepare(backend, model);
    check(backend.createPanadapter(), "antenna test opens SUB");
    Access::inject(backend, {0x07, 0xc2, 1});
    Access::inject(backend, {0x27, 0x14, 1, 3});
    Access::inject(backend, {0x0f, 0});
    Access::inject(backend, {0x1c, 0, 0});
    const bool twoPorts = model == 0x98;
    const bool rxOnlyAnt4 = model == 0x8e;
    const std::uint8_t upper = twoPorts ? 1 : 3;
    if (twoPorts) {
        Access::inject(backend, {0x1a, 0x05, 0x02, 0x75, 0});
    } else if (rxOnlyAnt4) {
        for (std::uint8_t item : {0x06, 0x07, 0x08}) {
            Access::inject(backend, {0x1a, 0x05, 0x03, item, 1});
        }
    } else {
        for (std::uint8_t item : {0x44, 0x45, 0x46, 0x47}) {
            Access::inject(backend, {0x1a, 0x05, 0x03, item, static_cast<std::uint8_t>(item != 0x47)});
        }
    }
    auto* main = radio.slice(0);
    auto* sub = radio.slice(1);
    if (!main || !sub) { check(false, "both antenna models exist"); return; }

    Access::inject(backend, {0x29, 0, 0x12, 0, 0});
    Access::inject(backend, {0x29, 1, 0x12, upper, 0});
    const QString lastPort = QStringLiteral("ANT%1").arg(upper + 1);
    check(main->rxAntenna() == "ANT1" && sub->rxAntenna() == lastPort,
          "MAIN and SUB adopt independent radio antenna replies");
    check(main->txAntenna() == "ANT1" && main->txAntennaList().size() == upper + 1
          && sub->txAntennaList().isEmpty(), "TX follows the confirmed split receiver");
    check(main->rxAntennaList().size() == upper + (rxOnlyAnt4 ? 1 : 2)
          && main->rxAntennaList().contains(lastPort), "profile publishes its enabled connectors");

    Access::inject(backend, {0x29, 0, 0x12, static_cast<std::uint8_t>(upper + 1), 0});
    Access::inject(backend, {0x29, 0, 0x12, 0, 2});
    Access::inject(backend, {0x29, 0, 0x12, 0});
    Access::inject(backend, {0x29, 0, 0x12, upper, 0}, 6);
    Access::inject(backend, {0x29, 0, 0x12, upper, 0}, 7, 0x51);
    check(main->rxAntenna() == "ANT1", "malformed, foreign and stale-session replies preserve antenna state");

    Access::clearCommands(backend);
    sub->setRxAntenna(QStringLiteral("ANT1"));
    check(sub->rxAntenna() == lastPort, "operator selection waits for radio readback");
    check(Access::sent(backend, cmdSetReceiverAntenna(0x50, 1, {0, false})),
          "SUB picker writes to SUB at the resolved address");
    Access::inject(backend, {0xfa});
    check(sub->rxAntenna() == lastPort, "NG keeps the previous antenna");
    Access::inject(backend, {0x29, 1, 0x12, 0, 0});
    check(sub->rxAntenna() == "ANT1" && main->rxAntenna() == "ANT1",
          "SUB readback changes only SUB");

    const auto write = cmdSetReceiverAntenna(0x50, 1, {upper, false});
    const auto read = cmdReadReceiverAntenna(0x50, 1);
    check(Access::confirmation(backend, write) == read && Access::key(backend, write) == Access::key(backend, read)
          && Access::key(backend, read) != Access::key(backend, cmdReadReceiverAntenna(0x50, 0)),
          "confirmation reads the selected port and has a receiver-specific generation");

    check(Access::holdRead(backend, cmdReadReceiverAntenna(0x50, 0)),
          "antenna read is in flight before the operator request");
    check(backend.requestSliceRxAntenna(1, lastPort) == ReceiveDispatch::Dispatched,
          "valid change queues behind a read");
    Access::inject(backend, {0x1c, 0, 1});
    Access::inject(backend, {0x29, 0, 0x12, 0, 0});
    Access::pump(backend);
    check(!Access::sent(backend, write)
          && backend.requestSliceRxAntenna(1, lastPort) == ReceiveDispatch::Unsupported,
          "PTT readback drops queued changes and refuses new ones");

    Access::inject(backend, {0x1c, 0, 0});
    const auto pttRead = buildFrameSub(0x50, cmd::kControl, control::kPtt);
    check(Access::holdRead(backend, pttRead), "PTT read is in flight");
    check(backend.requestSliceRxAntenna(1, lastPort) == ReceiveDispatch::Dispatched
          && !Access::sent(backend, write),
          "a switch queues behind the in-flight PTT read");
    // Make the next dispatch eligible once the PTT reply retires its read.
    QThread::msleep(IcomCivScheduler::kSlotMs);
    Access::inject(backend, {0x1c, 0, 1});
    check(!Access::inFlight(backend, pttRead) && !Access::sent(backend, write),
          "the matching keyed PTT reply is adopted before the queued switch can dispatch");

    Access::inject(backend, {0x1c, 0, 0});
    const auto splitRead = buildFrame(0x50, cmd::kDuplex);
    const auto mainWrite = cmdSetReceiverAntenna(0x50, 0, {upper, false});
    check(Access::holdRead(backend, splitRead), "split read holds the MAIN TX antenna switch");
    main->setTxAntenna(lastPort);
    Access::inject(backend, {0x0f, 1});
    Access::pump(backend);
    check(!Access::sent(backend, mainWrite) && sub->txAntenna() == "ANT1",
          "split ownership change cancels the queued MAIN TX antenna switch");

    check(Access::holdRead(backend, splitRead), "split read holds the SUB RX antenna switch");
    sub->setRxAntenna(lastPort);
    Access::inject(backend, {0x0f, 0});
    Access::pump(backend);
    check(Access::sent(backend, write), "an RX picker request remains specific to SUB across split changes");

    Access::inject(backend, {0x0f, 1});
    Access::clearCommands(backend);
    IcomStream& serial = Access::captureSerial(backend, packets);
    sub->setTxAntenna(lastPort);
    if (packets.empty() || !std::ranges::equal(serialPayload(packets.back()), write)) {
        check(false, "the initial antenna switch reaches the injected serial writer");
    } else {
        const auto original = packets.back();
        const std::uint16_t sequence = parseHeader(original).seq;
        const auto beforeReplay = packets.size();
        IcomStreamTestAccess::replay(serial, sequence);
        check(packets.size() == beforeReplay + 1 && packets.back() == original,
              "a current unkeyed antenna transaction can recover its lost packet");
        Access::inject(backend, {0x1c, 0, 1});
        const auto count = packets.size();
        IcomStreamTestAccess::replay(serial, sequence);
        check(packets.size() == count + 1 && packets.back().size() == kHeaderSize
              && parseHeader(packets.back()).seq == sequence,
              "a retry after key-up fills the missing sequence without replaying the relay switch");
        Access::inject(backend, {0x1c, 0, 0});
        IcomStreamTestAccess::replay(serial, sequence);
        check(packets.back().size() == kHeaderSize,
              "returning to receive does not revive an invalidated antenna switch");
    }
    check(Access::sent(backend, write) && sub->txAntenna() == "ANT1",
          "TX picker changes the confirmed split receiver through the same readback path");
    Access::inject(backend, {0xfb});
    Access::inject(backend, {0x29, 1, 0x12, upper, 0});
    check(sub->txAntenna() == lastPort && main->txAntennaList().isEmpty(),
          "TX port is projected from the selected receiver's confirmed port");

    Access::clearCommands(backend);
    check(backend.requestSliceControl(0, {SliceControlRequest::Field::TxAntenna, lastPort})
              == ReceiveDispatch::Unsupported
          && !Access::sent(backend, cmdSetReceiverAntenna(0x50, 0, {upper, false})),
          "the TX picker refuses MAIN while SUB is selected for transmit");

    if (rxOnlyAnt4) {
        Access::inject(backend, {0x29, 1, 0x12, 3, 1});
        check(sub->rxAntenna() == "ANT4", "IC-7851 rejects ANT4 with RX-ANT flag");
        Access::inject(backend, {0x1a, 0x05, 0x03, 0x08, 2});
        Access::inject(backend, {0x29, 1, 0x12, 2, 1});
        check(!sub->txAntennaList().contains("ANT4") && sub->rxAntennaList().contains("RX-ANT")
              && sub->rxAntenna() == "RX-ANT" && sub->txAntenna() == "ANT3",
              "IC-7851 RX-only ANT4 preserves the underlying TX connector");
    } else {
        Access::inject(backend, {0x29, 1, 0x12, upper, 1});
        check(sub->rxAntenna() == "RX-ANT" && sub->txAntenna() == lastPort,
              "RX-ANT overlay keeps the underlying port");
        const std::vector<std::uint8_t> connector = twoPorts
            ? std::vector<std::uint8_t>{0x1a, 0x05, 0x02, 0x75, 1}
            : std::vector<std::uint8_t>{0x1a, 0x05, 0x03, 0x47, 1};
        Access::inject(backend, connector);
        check(!sub->rxAntennaList().contains("RX-ANT"), "external-device mode suppresses RX-ANT selection");
    }
    if (!twoPorts) {
        const auto item = static_cast<std::uint8_t>(rxOnlyAnt4 ? 0x06 : 0x44);
        Access::inject(backend, {0x1a, 0x05, 0x03, item, 0});
        check(!sub->txAntennaList().contains("ANT2") && !sub->rxAntennaList().contains("ANT2"),
              "disabled connector is withdrawn from both pickers");
        Access::clearCommands(backend);
        main->setRxAntenna(QStringLiteral("ANT2"));
        Access::inject(backend, {0x29, 0, 0x12, 0, 0});
        check(main->rxAntenna() == "ANT1"
              && !Access::sent(backend, cmdSetReceiverAntenna(0x50, 0, {1, false})),
              "a choice withdrawn while its menu was open preserves confirmed RX readback");
    }
}

struct LanOutputStartup {
    QStringList warnings;
    int audioFrames = 0;
    IcomCivBackend backend;
    const int item;

    explicit LanOutputStartup(std::uint8_t model)
        : item(profileFor(*modelForId(model)).dualReceiver->lanOutputItem)
    {
        IcomCivBackendTestAccess::prepare(backend, model, false);
        QObject::connect(&backend, &IRadioBackend::configurationWarning,
                         [this](const QString& warning) { warnings.append(warning); });
        QObject::connect(&backend, &IRadioBackend::audioFrameReady,
                         [this](const PcmFrame&) { ++audioFrames; });
    }

    void reply(int value)
    {
        const auto frame = parseFrame(cmdWriteSetting(0x50, item, value));
        std::vector<std::uint8_t> body{frame->cmd, frame->sub};
        body.insert(body.end(), frame->data.begin(), frame->data.end());
        IcomCivBackendTestAccess::inject(backend, body);
    }

    void feedAudio()
    {
        IcomCivBackendTestAccess::audio(backend, std::vector<float>(4096, 0.25f));
        IcomCivBackendTestAccess::monoAudio(backend, std::vector<float>(2048, 0.25f));
    }
};

void checkLanOutputStartup()
{
    using Access = IcomCivBackendTestAccess;
    LanOutputStartup delayed(0x8e), unanswered(0x98), rejected(0xb2);
    const auto afIf = cmdReadSetting(0x50, delayed.item);
    // Queue two operator reads ahead of AF/IF so after one timeout wave, AF/IF still waits.
    Access::queueOperatorMenuRead(delayed.backend, 63);
    Access::queueOperatorMenuRead(delayed.backend, 64);
    for (auto* startup : {&delayed, &unanswered, &rejected}) {
        Access::pollLan(startup->backend);
        startup->feedAudio();
        check(startup->warnings.isEmpty() && startup->audioFrames == 0,
              "unknown LAN output withholds mono and stereo audio quietly at startup");
    }
    for (auto* startup : {&unanswered, &rejected}) {
        check(Access::inFlight(startup->backend, cmdReadSetting(0x50, startup->item)),
              "the initial AF/IF read is on the wire before testing a missing or negative reply");
    }
    Access::inject(rejected.backend, {0xfa});

    // One real warning interval elapses on all three backends. No event loop
    // runs: the delayed query stays queued, the unanswered query stays in flight.
    QThread::msleep(5100);
    Access::pollLan(delayed.backend);
    check(!Access::sent(delayed.backend, afIf) && delayed.warnings.isEmpty(),
          "over five seconds in the startup queue does not warn about an unsent AF/IF read");
    Access::inject(delayed.backend, {0x1a, 0x05, 0x00, 0x64, 0x00});
    Access::pump(delayed.backend);
    check(Access::inFlightAny(delayed.backend, afIf), "AF/IF gets the first available startup control slot");
    Access::inject(delayed.backend, {0x1a, 0x05, 0x00, 0x66, 0x00});
    check(Access::inFlightAny(delayed.backend, afIf) && delayed.backend.profileMap().value("lanOutput") == -1,
          "a reply for another menu item leaves AF/IF pending");
    delayed.reply(0);
    delayed.feedAudio();
    check(delayed.audioFrames > 0 && delayed.warnings.isEmpty(),
          "a valid AF reply after a long queue wait enables audio quietly");

    for (auto* startup : {&unanswered, &rejected}) {
        Access::pollLan(startup->backend);
        Access::pollLan(startup->backend);
        check(startup->warnings.size() == 1 && startup->warnings.first().contains("could not be read"),
              "an unanswered or rejected AF/IF query warns once after dispatch");
    }
    for (auto* startup : {&delayed, &unanswered, &rejected}) {
        const auto warnings = startup->warnings.size();
        const int frames = startup->audioFrames;
        startup->reply(1);
        startup->feedAudio();
        check(startup->audioFrames == frames && startup->warnings.size() == warnings + 1
                  && startup->warnings.last().contains("output is IF"),
              "confirmed IF withholds audio and has a distinct warning");
        startup->reply(0);
        startup->feedAudio();
        check(startup->audioFrames > frames && startup->warnings.size() == warnings + 1,
              "a later AF readback resumes audio without another warning");
    }
}

// A reconnect starts a fresh AF/IF grace period. The second session does not
// inherit the first session's AF readback, grace clock or one-warning latch.
void checkLanOutputReconnect()
{
    using Access = IcomCivBackendTestAccess;
    LanOutputStartup startup(0x98);
    const auto afIf = cmdReadSetting(0x50, startup.item);
    Access::pollLan(startup.backend);
    const bool firstSent = Access::inFlight(startup.backend, afIf);
    Access::expireLanGrace(startup.backend);
    Access::pollLan(startup.backend);
    startup.reply(0);
    startup.feedAudio();
    check(firstSent && startup.warnings.size() == 1 && startup.warnings.first().contains("could not be read")
              && startup.audioFrames > 0,
          "first session: an unanswered AF/IF read warns once, then AF enables audio");

    startup.backend.disconnectRadio();
    startup.warnings.clear();  // the first session's warning
    Access::prepare(startup.backend, 0x98, false);
    // Identification on the unstarted test session warns about mono LAN audio.
    // Any other warning raised by the new session's identification stays.
    startup.warnings.removeIf([](const QString& warning) { return warning.contains("mono LAN audio"); });
    const int frames = startup.audioFrames;
    startup.feedAudio();
    check(startup.audioFrames == frames, "after a reconnect, audio waits for this session's AF readback");

    Access::queueOperatorMenuRead(startup.backend, 92);  // IC-7610 DATA1 input
    Access::pollLan(startup.backend);
    Access::expireLanGrace(startup.backend);
    Access::pollLan(startup.backend);
    check(!Access::inFlightAny(startup.backend, afIf) && startup.warnings.isEmpty(),
          "after a reconnect, the previous session's grace clock does not warn about an unsent read");
    Access::inject(startup.backend, {0xfa});
    Access::pump(startup.backend);
    Access::pollLan(startup.backend);
    check(Access::inFlightAny(startup.backend, afIf) && startup.warnings.isEmpty(),
          "after a reconnect, the grace period starts when this session sends AF/IF");
    Access::expireLanGrace(startup.backend);
    Access::pollLan(startup.backend);
    check(startup.warnings.size() == 1 && startup.warnings.first().contains("could not be read"),
          "after a reconnect, an unanswered AF/IF read warns once again");
    startup.reply(0);
    startup.feedAudio();
    check(startup.audioFrames > frames && startup.warnings.size() == 1,
          "after a reconnect, an AF readback resumes audio");
}

void testMainScopeAndOffsets(std::uint8_t model)
{
    using Access = IcomCivBackendTestAccess;
    const auto scroll = cmdScopeMode(0x50, 3, 0);
    for (std::uint8_t mode : {0, 1, 2, 3}) {
        IcomCivBackend b;
        Access::prepare(b, model, true, true);
        check(Access::hydrating(b) && Access::sentOrQueued(b, cmdReadScopeMode(0x50, 0))
                  && !Access::sentOrQueued(b, scroll),
              "MAIN waits for a reported mode during connect hydration");
        // Keep the startup work queued so an empty pipeline cannot end
        // hydration before the first MAIN readback.
        Access::inject(b, {0x27, 0x14, 1, 0});
        check(!Access::sentOrQueued(b, scroll) && !Access::sentOrQueued(b, cmdScopeMode(0x50, 3, 1)),
              "SUB Center does not initialise either receiver");
        Access::inject(b, {0x27, 0x14, 0, mode});
        Access::pump(b);
        check(Access::sentOrQueued(b, scroll) == (mode == 0) && Access::hydrating(b),
              "only MAIN Center starts Scroll-F and hydration continues");
        if (mode == 0) {
            check(Access::sentOrQueued(b, cmdReadScopeMode(0x50, 0)),
                  "the MAIN startup write is followed by a mode read");
        }
        Access::clearCommands(b);
        Access::inject(b, {0x27, 0x14, 0, 0});
        check(!Access::sentOrQueued(b, scroll), "a subsequent front-panel Center choice is retained");
    }
    IcomCivBackend b;
    Access::prepare(b, model);
    Access::inject(b, makeScope(0, 0, 14'100'000, 50'000));
    Access::pump(b);
    check(Access::sent(b, scroll) && Access::sentOrQueued(b, cmdReadScopeMode(0x50, 0)),
          "a first MAIN Center sweep dispatches Scroll-F and a confirmation read");
    Access::clearCommands(b);
    Access::inject(b, {0x27, 0x14, 0, 0});
    check(!Access::sentOrQueued(b, scroll), "a late mode read cannot duplicate the startup write");
    b.disconnectRadio();
    Access::prepare(b, model);
    b.setPanScopeMode(QStringLiteral("0"), 2);
    Access::clearCommands(b);
    Access::inject(b, {0x27, 0x14, 0, 0});
    check(!Access::sentOrQueued(b, scroll), "an explicit scope choice beats a late startup reply");

    using Field = SliceControlRequest::Field;
    for (auto field : {Field::Rit, Field::Xit}) {
        Access::clearCommands(b);
        const SliceControlRequest request{field, IncrementalTuning{true, 120}};
        check(b.requestSliceControl(1, request) == ReceiveDispatch::Unsupported,
              "SUB cannot control a shared incremental tuning register");
        b.setSliceRitEnabled(1, true);
        b.setSliceXitEnabled(1, true);
        b.setSliceRitOffset(1, 120);
        check(!Access::sentOrQueued(b, cmdRitEnable(0x50, true))
                  && !Access::sentOrQueued(b, cmdXitEnable(0x50, true))
                  && !Access::sentOrQueued(b, cmdTuneOffsetHz(0x50, 120)),
              "direct SUB writes cannot reach CI-V 21 either");
        const auto enable = field == Field::Rit ? cmdRitEnable(0x50, true) : cmdXitEnable(0x50, true);
        check(b.requestSliceControl(0, request) == ReceiveDispatch::Dispatched
                  && Access::sentOrQueued(b, enable) && Access::sentOrQueued(b, cmdTuneOffsetHz(0x50, 120)),
              "MAIN can enable the selected function and write the shared offset");
    }
}

void testMoxReleaseAfterAtu(std::uint8_t model, bool keyBeforeTunerStatus)
{
    using Access = IcomCivBackendTestAccess;
    RadioModel radio;
    if (!radio.rebuildBackendForTest(QStringLiteral("icom"))) {
        check(false, "Icom ATU test backend builds");
        return;
    }
    auto& backend = static_cast<IcomCivBackend&>(*radio.backend());
    Access::prepare(backend, model);
    Access::inject(backend, {0x25, 0, 0, 0, 0x10, 0x14, 0});
    Access::inject(backend, {0x26, 0, 0x01, 0, 1});
    Access::inject(backend, {0x0f, 0});
    Access::inject(backend, {0x1c, 0, 0});
    Access::clearCommands(backend);

    const auto tunerRead = cmdReadTuner(0x50);
    const auto pollTuner = [&](std::uint8_t status) {
        Access::clearCommands(backend);
        Access::linkTick(backend);
        const bool asked = Access::sentOrQueued(backend, tunerRead);
        if (asked) { Access::inject(backend, {0x1c, 1, status}); }
        return asked;
    };
    const auto ptt = [&](bool key) {
        Access::pump(backend);
        const bool issued = Access::sentOrQueued(backend, cmdSetPtt(0x50, key));
        if (issued) { Access::inject(backend, {0x1c, 0, static_cast<std::uint8_t>(key)}); }
        return issued;
    };

    const TxCoordinator::Producer panel = radio.registerTxProducer();
    check(radio.requestProducerAtu(panel.request(), true)
              && Access::sentOrQueued(backend, cmdSetTuner(0x50, 0x02)),
          "ATU start reaches the radio");
    Access::inject(backend, {0x1c, 1, 2});
    check(pollTuner(2) && radio.transmitModel().atuStatus() == ATUStatus::InProgress,
          "a running ATU cycle is read back on every link tick");

    if (!keyBeforeTunerStatus) {
        check(pollTuner(1) && radio.transmitModel().atuStatus() == ATUStatus::Successful,
              "the link tick observes ATU completion");
    }
    Access::clearCommands(backend);
    const TxCoordinator::Request press = panel.request();
    check(radio.requestProducerPttOn(press, TransmitModel::PttSource::Mox) && ptt(true),
          "MOX keys the radio after the ATU cycle");
    if (keyBeforeTunerStatus) {
        check(pollTuner(1) && radio.transmitModel().atuStatus() == ATUStatus::Successful,
              "ATU completion is still observed while MOX is keyed");
    }
    Access::clearCommands(backend);
    radio.requestProducerPttOff(press, TransmitModel::PttSource::Mox);
    check(ptt(false) && !radio.transmitModel().isTransmitting(),
          "MOX off after an ATU cycle unkeys the radio");
}

void testMoxReleaseWhileAtuPending(std::uint8_t model, bool startRefused)
{
    using Access = IcomCivBackendTestAccess;
    RadioModel radio;
    if (!radio.rebuildBackendForTest(QStringLiteral("icom"))) {
        check(false, "Icom pending ATU test backend builds");
        return;
    }
    auto& backend = static_cast<IcomCivBackend&>(*radio.backend());
    Access::prepare(backend, model);
    Access::inject(backend, {0x25, 0, 0, 0, 0x10, 0x14, 0});
    Access::inject(backend, {0x26, 0, 0x01, 0, 1});
    Access::inject(backend, {0x0f, 0});
    Access::inject(backend, {0x1c, 0, 0});
    Access::clearCommands(backend);

    const auto tunerStart = cmdSetTuner(0x50, 0x02);
    const auto tunerRead = cmdReadTuner(0x50);
    const TxCoordinator::Producer panel = radio.registerTxProducer();
    check(radio.requestProducerAtu(panel.request(), true), "pending ATU start is accepted");
    Access::pump(backend);
    check(Access::inFlight(backend, tunerStart) && Access::sent(backend, tunerStart),
          "pending ATU start is on the wire");
    if (startRefused) {
        Access::inject(backend, {0xfa});
        check(radio.transmitModel().atuStatus() == ATUStatus::Fail,
              "a refused ATU start reports failure");
        Access::clearCommands(backend);
        Access::linkTick(backend);
        Access::pump(backend);
        check(Access::inFlightAny(backend, tunerRead),
              "a refused ATU start still asks for the tuner state");
        Access::inject(backend, {0xfa});
        Access::clearCommands(backend);
        Access::linkTick(backend);
        check(!Access::sentOrQueued(backend, tunerRead),
              "a refused tuner read after a refused start ends the every-tick read");
    } else {
        Access::inject(backend, {0x1c, 1, 2});
        check(radio.transmitModel().atuStatus() == ATUStatus::InProgress,
              "the ATU cycle is in progress");
    }

    Access::clearCommands(backend);
    const TxCoordinator::Request press = panel.request();
    check(radio.requestProducerPttOn(press, TransmitModel::PttSource::Mox), "MOX is accepted");
    Access::pump(backend);
    check(Access::sentOrQueued(backend, cmdSetPtt(0x50, true)), "MOX keys the radio");
    Access::inject(backend, {0x1c, 0, 1});
    Access::clearCommands(backend);
    radio.requestProducerPttOff(press, TransmitModel::PttSource::Mox);
    Access::pump(backend);
    check(Access::sentOrQueued(backend, cmdSetPtt(0x50, false)),
          startRefused ? "MOX off after a refused ATU start unkeys the radio"
                       : "MOX off during a pending ATU cycle unkeys the radio");
    Access::inject(backend, {0x1c, 0, 0});
    check(!radio.transmitModel().isTransmitting(), "the model leaves transmit on MOX off");
}

void testRefusedAtuStartIsNotAMatch(std::uint8_t model)
{
    using Access = IcomCivBackendTestAccess;
    RadioModel radio;
    if (!radio.rebuildBackendForTest(QStringLiteral("icom"))) {
        check(false, "Icom refused ATU test backend builds");
        return;
    }
    auto& backend = static_cast<IcomCivBackend&>(*radio.backend());
    Access::prepare(backend, model);
    Access::inject(backend, {0x1c, 0, 0});
    const TransmitModel& tx = radio.transmitModel();
    int failures = 0;
    QObject::connect(&tx, &TransmitModel::atuTuneFailed, [&failures] { ++failures; });
    int stateChanges = 0;
    QObject::connect(&tx, &TransmitModel::atuStateChanged, [&stateChanges] { ++stateChanges; });

    Access::inject(backend, {0x1c, 1, 1});
    check(tx.atuStatus() == ATUStatus::Successful, "an earlier ATU match is reported");

    const TxCoordinator::Producer panel = radio.registerTxProducer();
    for (int attempt = 1; attempt <= 2; ++attempt) {
        Access::clearCommands(backend);
        check(radio.requestProducerAtu(panel.request(), true), "an ATU start is accepted for dispatch");
        Access::pump(backend);
        check(Access::inFlight(backend, cmdSetTuner(0x50, 0x02)), "the ATU start is on the wire");
        stateChanges = 0;
        Access::inject(backend, {0xfa});
        check(tx.atuStatus() == ATUStatus::Fail, "a refused ATU start is a failed tune");
        check(stateChanges == 1, "each refused ATU start updates ATU listeners once");
        check(failures == attempt, "each refused ATU start is announced once");
        Access::pump(backend);
        check(Access::inFlightAny(backend, cmdReadTuner(0x50)), "the refused start's confirmation read goes out");
        Access::inject(backend, {0x1c, 1, 1});
        check(tx.atuStatus() == ATUStatus::Fail && tx.atuEnabled(),
              "a tuner that is only switched in is not reported as a match");
        Access::inject(backend, {0x1c, 1, 1});
        check(tx.atuStatus() == ATUStatus::Fail, "a later tuner poll does not turn the refusal into a match");
    }

    Access::inject(backend, {0x1c, 1, 2});
    check(tx.atuStatus() == ATUStatus::InProgress, "a cycle started on the radio replaces the refusal");
    Access::inject(backend, {0x1c, 1, 1});
    check(tx.atuStatus() == ATUStatus::Successful, "that cycle's completion is a match");
    check(failures == 2, "a completed cycle is not announced as a failure");

    const auto start = [&](const TxCoordinator::Request& request, std::uint8_t reply) {
        Access::clearCommands(backend);
        check(radio.requestProducerAtu(request, true), "a further ATU start is accepted for dispatch");
        Access::pump(backend);
        Access::inject(backend, {reply});
        Access::pump(backend);
    };
    start(panel.request(), 0xfa);
    check(tx.atuStatus() == ATUStatus::Fail && failures == 3, "a refusal after a match is a failed tune");
    Access::inject(backend, {0x1c, 1, 0});
    check(tx.atuStatus() == ATUStatus::Bypass && !tx.atuEnabled(),
          "a tuner switched off after a refusal is shown as bypassed");
    start(panel.request(), 0xfa);
    check(tx.atuStatus() == ATUStatus::Fail && failures == 4, "a refusal after bypass is a failed tune");
    start(panel.request(), 0xfb);
    Access::inject(backend, {0x1c, 1, 1});
    check(tx.atuStatus() == ATUStatus::Successful, "an accepted retry whose first status is 01 is a match");

    const TxCoordinator::Request running = panel.request();
    start(running, 0xfb);
    Access::inject(backend, {0x1c, 1, 2});
    check(tx.atuStatus() == ATUStatus::InProgress, "the next cycle is in progress");
    start(running, 0xfa);
    check(failures == 5, "a start refused during a running cycle is announced once");
    check(tx.atuStatus() == ATUStatus::InProgress, "refusing a repeated start leaves the running cycle in progress");
    const TxCoordinator::Producer other = radio.registerTxProducer();
    check(!radio.requestProducerPttOn(other.request(), TransmitModel::PttSource::Mox),
          "the running cycle still keeps another producer from keying");
    Access::inject(backend, {0x1c, 1, 1});
    check(tx.atuStatus() == ATUStatus::Successful, "the running cycle still completes");
    check(radio.requestProducerPttOn(other.request(), TransmitModel::PttSource::Mox),
          "another producer can key once the cycle has ended");
}

void testModeFilterReports(std::uint8_t model)
{
    using Access = IcomCivBackendTestAccess;
    using Report = SliceDelta::ModeFilterReport;
    IcomCivBackend backend;
    Access::prepare(backend, model);
    const IcomModelProfile& profile = profileFor(backend.model());
    const bool dual = profile.dualReceiver.has_value();
    std::vector<SliceDelta> reports;
    SliceModel slice(0);
    QObject::connect(&backend, &IRadioBackend::sliceChanged, &slice,
        [&](int id, const SliceDelta& delta) {
            if (id == 0 && (delta.mode || delta.filterLow || delta.filterHigh)) {
                reports.push_back(delta);
                slice.applyChanges(delta);
            }
        });
    const auto expect = [&](Report kind, quint64 modes, quint64 widths, const char* message) {
        const auto counts = slice.receiveReportCounts();
        check(reports.size() == 1 && reports.front().modeFilterReport == kind
                  && (!dual || reports.front().mode.has_value())
                  && reports.front().filterLow && reports.front().filterHigh
                  && counts.mode == modes && counts.filterLow == widths && counts.filterHigh == widths,
              message);
        reports.clear();
    };

    Access::inject(backend, {0x26, 0, 1, 0, 1});
    expect(Report::ModeOnly, 1, 0, "26 reports USB, but its preset edges are not an IF width reply");
    if (!dual) {
        for (const std::uint8_t data : {0x02, 0x03}) {
            Access::inject(backend, {0x26, 0, 1, data, 1});
            check(reports.empty() && slice.hardwareDataMode() == 0 && slice.receiveReportCounts().mode == 1,
                  "a binary DATA profile rejects D2 and D3 without confirming a mode");
        }
        backend.requestSliceFilter(0, {600, 2400, SliceFilterRequest::Origin::Operator});
        expect(Report::Snapshot, 1, 0, "a local filter preview or refusal cannot confirm a width");
        backend.setSliceMode(0, QStringLiteral("UNSUPPORTED"));
        QCoreApplication::sendPostedEvents(&backend, QEvent::MetaCall);
        expect(Report::Snapshot, 1, 0, "a rejected mode restores the display without confirming a mode");
        if (profile.selectedBandDualwatch) { return; }
        Access::clearCommands(backend);
    }

    // A dual receiver accepts these registers only in response to an addressed read.
    const auto reply = [&](std::vector<std::uint8_t> body) {
        if (dual) {
            const auto read = buildFrameSub(0x50, 0x29, 0, std::array<std::uint8_t, 2>{body[0], body[1]});
            Access::inFlightReadKey(backend, read);
            body.insert(body.begin(), {0x29, 0});
        }
        Access::inject(backend, body);
    };
    reply({0x1a, 0x03, 0x22});
    expect(Report::WidthOnly, 1, 1, "the 1800 Hz IF reply confirms both edges without confirming the mode");
    reply({0x1a, 0x03, 0x22});
    expect(Report::WidthOnly, 1, 2, "an unchanged IF width is still a fresh width report");
    reply({0x14, 0x07, 0x01, 0x30});
    expect(Report::Snapshot, 1, 2, "a PBT change republishes edges without a new mode or IF width");
    Access::inject(backend, {0x26, 0, 1, 0, 1});
    expect(Report::ModeOnly, 2, 2, "an unchanged mode reply does not refresh its cached width");
    if (dual) {
        Access::inject(backend, {0x25, 0, 0x00, 0x00, 0x10, 0x14, 0x00});
        expect(Report::Snapshot, 2, 2, "a frequency reply carries cached mode and edges only");
    }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    TestSettingsProfile settings(QStringLiteral("icom-dual-receiver"));
    if (!settings.isValid()) { return 1; }
    for (std::uint8_t model : {0xa4, 0xba, 0x98, 0xb2, 0x8e}) {
        testModeFilterReports(model);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    for (std::uint8_t model : {0x98, 0xb2, 0x8e}) {
        testMainScopeAndOffsets(model);
        testAntennas(model);
        testCwTransmitReceiver(model);
        testMoxReleaseAfterAtu(model, false);
        testMoxReleaseAfterAtu(model, true);
        testMoxReleaseWhileAtuPending(model, false);
        testMoxReleaseWhileAtuPending(model, true);
    }
    for (std::uint8_t model : {0xa4, 0x98, 0xb2, 0x8e}) {
        testRefusedAtuStartIsNotAMatch(model);
    }
    checkLanOutputStartup();
    checkLanOutputReconnect();
    for (std::uint8_t model : {0x98, 0xb2, 0x8e}) {
        testDualSupersededScopeMove(model);
        testDualSupersededHoldIsBounded(model);
        IcomCivBackend backend;
        std::vector<double> centers;
        dualMoveBackAndAgain(backend, model, centers, false);
    }
    for (std::uint8_t model : {0x98, 0xb2, 0x8e}) {
        using Access = IcomCivBackendTestAccess;
        IcomCivBackend backend;
        Access::prepare(backend, model);
        for (std::uint8_t rx : {0, 1}) {
            const std::uint8_t slot = rx + 1;
            Access::inject(backend, {0x26, rx, 1, 0, slot});
            const auto read = buildFrameSub(0x50, 0x29, rx, std::array<std::uint8_t, 2>{0x1a, 3});
            Access::inFlightReadKey(backend, read);
            Access::inject(backend, {0x29, rx, 0x1a, 3, static_cast<std::uint8_t>(0x20 + rx)});
            const RxFilterControl control = backend.capabilities().filterControlForSlice(rx);
            check(control.selectedPresetId == slot && control.presets.at(rx).widthHz == 1600 + 100 * rx,
                  "receiver's confirmed mode and slot own the addressed BCD width");
        }
        Access::clearCommands(backend);
        backend.requestSliceFilter(1, {150, 2750, SliceFilterRequest::Origin::ModeNormalization});
        check(Access::queueDepth(backend) == 0 && !Access::sent(backend, buildFrameSub(
                  0x50, 0x29, 1, std::array<std::uint8_t,3>{0x1a, 3, 0x30})),
              "desktop mode normalization preserves the radio's saved filter width");
        const auto beforeAdaptive = backend.capabilities();
        for (int rx : {0, 1}) {
            for (int high : {1800, 2200, 2600}) {
                backend.requestSliceFilter(rx, {300, high, SliceFilterRequest::Origin::Adaptive});
            }
        }
        const auto afterAdaptive = backend.capabilities();
        check(Access::queueDepth(backend) == 0
                  && afterAdaptive.filterControlForSlice(0) == beforeAdaptive.filterControlForSlice(0)
                  && afterAdaptive.filterControlForSlice(1) == beforeAdaptive.filterControlForSlice(1),
              "adaptive requests neither queue writes nor alter either receiver's saved FIL width");
        Access::clearCommands(backend);
        backend.setSliceFilterPreset(1, 3);
        Access::pump(backend);
        check(Access::sent(backend, buildFrameSub(0x50, 0x26, 1, std::array<std::uint8_t,3>{1, 0, 3})),
              "FIL3 recall on SUB preserves mode/DATA and selects only the slot");
        check(Access::queueDepth(backend) == 1, "only the slot readback follows the slot write");
        const auto subRead = buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,2>{0x1a, 3});
        Access::inFlightReadKey(backend, subRead);
        Access::inject(backend, {0x26, 1, 1, 0, 3});
        Access::inject(backend, {0x29, 1, 0x1a, 3, 0x11});
        const auto caps = backend.capabilities();
        check(caps.filterControlForSlice(0).presets[0].widthHz == 1600
              && caps.filterControlForSlice(1).presets[1].widthHz == 1700
              && caps.filterControlForSlice(1).selectedPresetId == 3
              && caps.filterControlForSlice(1).presets[2].widthHz == 1800,
              "switching SUB slots preserves known widths for both receivers");

        // A centred 1800 Hz USB passband uses width code 22 and PBT 0128.
        Access::clearCommands(backend);
        const int centre = passbandCentreHz("USB", 1800);
        backend.requestSliceFilter(1, {centre - 900, centre + 900});
        const std::array<std::vector<std::uint8_t>, 3> registers{{
            {0x1a, 0x03, 0x22}, {0x14, 0x07, 0x01, 0x28}, {0x14, 0x08, 0x01, 0x28}
        }};
        for (const auto& reg : registers) {
            check(Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, reg)),
                  "a SUB edit writes IF width and Twin PBT through 29 01");
            check(!Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 0, reg))
                  && !Access::sentOrQueued(backend, buildFrame(0x50, reg.front(),
                         std::span<const std::uint8_t>(reg).subspan(1))),
                  "a SUB edit leaves MAIN and unaddressed passband registers alone");
        }

        Access::clearCommands(backend);
        Access::inject(backend, {0x26, 1, 1, 0, 2});
        check(Access::sentOrQueued(backend, subRead) && !Access::sentOrQueued(backend,
                  buildFrameSub(0x50, 0x29, 0, std::array<std::uint8_t, 2>{0x1a, 3})),
              "a SUB slot change reads SUB's width through 29 01");
        backend.setSliceFilterPreset(1, 1);
        const auto beforeConfirm = backend.capabilities().filterControlForSlice(1);
        Access::inFlightReadKey(backend, subRead);
        Access::inject(backend, {0x29, 1, 0x1a, 3, 0x05});
        check(backend.capabilities().filterControlForSlice(1) == beforeConfirm,
              "a width reply before the slot write is confirmed is ignored");

        // FM has no width readback to trigger a later FIL highlight update.
        int publishedSlot = 0;
        const auto connection = QObject::connect(&backend, &IRadioBackend::capabilitiesChanged, [&] {
            publishedSlot = backend.capabilities().filterControlForSlice(0).selectedPresetId;
        });
        Access::inject(backend, {0x26, 0, 5, 0, 2});
        check(publishedSlot == 2, "a radio-reported FIL change publishes the selected FM preset");
        QObject::disconnect(connection);
    }
    // Stock IC-7110 in Auto, then two explicit model choices at a different
    // radio's factory address. A stale channel override cannot grant stereo.
    struct MediaFixture {
        std::uint8_t address, model;
        int channels;
        bool tx;
    };
    for (const MediaFixture row : {MediaFixture{0xBA, 0, 0, false},
                                   MediaFixture{0x8E, 0xBA, 2, false},
                                   MediaFixture{0xBA, 0xA2, 0, true}}) {
        std::vector<std::vector<std::uint8_t>> packets;
        IcomSession session;
        IcomCivBackendTestAccess::requestMedia(session, packets, row.address, row.channels, row.model);
        check(packets.size() == 1 && packets.front().size() > 0x73
                  && packets.front()[0x71] == (row.tx ? 1 : 0)
                  && packets.front()[0x72] == 4 && packets.front()[0x73] == (row.tx ? 4 : 0),
              "the RS-BA1 request negotiates mono and sets TX permission from the chosen model");
    }
    for (const auto [hint,overrideChannels,expected] :
         {std::array<int,3>{0x98,0,16}, {0xb2,0,16}, {0x8e,0,16}, {0xa4,0,4}, {0x50,2,16}, {0x98,1,4}}) {
        std::vector<std::vector<std::uint8_t>> packets;
        IcomSession session;
        IcomCivBackendTestAccess::requestMedia(session,packets,static_cast<std::uint8_t>(hint),overrideChannels);
        check(!packets.empty() && packets.back().size() > 0x73
              && packets.back()[0x72] == expected && packets.back()[0x73] == 4,
              "production stream request negotiates RX shape independently of mono TX");
        if (expected == 16) {
            for (int i = 0; i < 6; ++i) {
                IcomCivBackendTestAccess::receiveAudio(session,
                    static_cast<std::uint16_t>(65530 + i), i % 3 == 2 ? 1112 : 1364);
            }
            IcomCivBackendTestAccess::receiveIdle(session);
            IcomCivBackendTestAccess::receiveAudio(session,1,1364); // one missing long fragment across wrap
            const QVariantMap media = session.transportDiagnostics().value(QStringLiteral("media")).toMap();
            check(media.value(QStringLiteral("receivedPackets")).toULongLong() == 7
                  && media.value(QStringLiteral("receivedFrames")).toULongLong() == 2261
                  && media.value(QStringLiteral("concealedFrames")).toULongLong() == 341
                  && media.value(QStringLiteral("concealmentBlocks")).toULongLong() == 1,
                  "session diagnostics separate received stereo frames, exact concealment and outer idles");
        }
    }
    for (std::uint8_t model : {0x98, 0xb2, 0x8e}) {
        std::vector<std::vector<std::uint8_t>> uplink;
        RadioModel radio;
        if (!radio.rebuildBackendForTest(QStringLiteral("icom"))) { return 1; }
        auto& backend = static_cast<IcomCivBackend&>(*radio.backend());
        std::array<QVector<float>,2> renderSpectrum, renderWaterfall;
        std::array<double,2> waterfallLow{}, waterfallHigh{};
        QObject::connect(&radio, &RadioModel::panFeedSpectrumReady,
            [&](quint32 streamId, const QVector<float>& bins, qint64, const SpectrumDecodeScale&) {
                const int receiver = streamId & 0xff;
                if (receiver < 2) { renderSpectrum[receiver] = bins; }
            });
        QObject::connect(&radio, &RadioModel::panFeedWaterfallRowReady,
            [&](quint32 streamId, const QVector<float>& bins, double low, double high, quint32, qint64, bool) {
                const int receiver = streamId & 0xff;
                if (receiver < 2) { renderWaterfall[receiver] = bins; waterfallLow[receiver] = low; waterfallHigh[receiver] = high; }
            });
        std::array<QByteArray,2> spectra;
        std::array<double,2> centers{}, widths{}, frequencies{};
        std::array<int,2> slices{}, sliceAudio{};
        int speakerFrames = 0;
        float speakerLeft = 0, speakerSample = 0;
        std::array<float,2> receiverSample{};
        QObject::connect(&backend, &IRadioBackend::panCenterBandwidthChanged,
            [&](const QString& id, double center, double width) { centers[id.toInt()] = center; widths[id.toInt()] = width; });
        QObject::connect(&backend, &IRadioBackend::sliceChanged,
            [&](int id, const SliceDelta& delta) { ++slices[id]; if (delta.frequency) { frequencies[id] = *delta.frequency; } });
        QObject::connect(&backend, &IRadioBackend::spectrumFrameReady,
            [&](int id, const QByteArray& bins, const SpectrumCoverage&) { spectra[id] = bins; });
        QObject::connect(&backend, &IRadioBackend::sliceAudioFrameReady,
            [&](int id, const PcmFrame& pcm) { ++sliceAudio[id]; receiverSample[id] = pcm.samples().last(); });
        QObject::connect(&backend, &IRadioBackend::audioFrameReady,
            [&](const PcmFrame& pcm) { ++speakerFrames; speakerLeft = pcm.samples().first(); speakerSample = pcm.samples().last(); });
        int identityUpdates = 0;
        QObject::connect(&radio,&RadioModel::infoChanged,[&] { ++identityUpdates; });
        IcomCivBackendTestAccess::prepare(backend, model);
        check(radio.panadapters().size() == 1 && radio.slices().size() == 1,
              "connection presents MAIN only while retaining stereo transport");
        check(backend.createPanadapter(), "opening SUB uses the native pan lifecycle");
        IcomCivBackendTestAccess::inject(backend, {0x07,0xc2,1});
        check(radio.model() == (model == 0x98 ? QStringLiteral("IC-7610")
                               : model == 0xb2 ? QStringLiteral("IC-7760") : QStringLiteral("IC-7851"))
              && radio.nickname() == QStringLiteral("Operator-named RF deck") && identityUpdates > 0,
              "CI-V 19 00 publishes the canonical status-bar model independently of address and nickname");
        check(slices[0] && !slices[1] && backend.capabilities().maxPanadapters == 2,
              "MAIN is visible and SUB capacity remains available after identity");
        IcomCivBackendTestAccess::inject(backend, makeScope(0,0,14'100'000,100'000));
        IcomCivBackendTestAccess::inject(backend, makeScope(1,3,7'000'000,7'200'000));
        const auto* mainPan = radio.panadapter(radio.slice(0)->panId());
        const auto* subPan = radio.panadapter(radio.slice(1)->panId());
        check(mainPan && subPan && mainPan->zoomPlacement() == PanZoomPlacement::FitAroundCenter
              && subPan->zoomPlacement() == PanZoomPlacement::CenterAllocation,
              "MAIN/SUB publish independent zoom placement for current upstream band/segment controls");
        check(mainPan && subPan && !mainPan->viewHolds() && subPan->viewHolds(),
              "MAIN in Center does not hold its view while SUB in SCROLL-F does: Lock view is per pan");
        check(spectra[0].size() == 689 * sizeof(float) && spectra[1].size() == 689 * sizeof(float),
              "both scopes preserve all 689 native bins");
        float centerBin = 0, farBin = 0;
        if (spectra[0].size() == 689 * sizeof(float)) {
            std::memcpy(&centerBin, spectra[0].constData() + 344 * sizeof(float), sizeof(float));
            std::memcpy(&farBin, spectra[0].constData() + 600 * sizeof(float), sizeof(float));
        }
        const double spanDb = profileFor(*modelForId(model)).dualReceiver->scopeSpanDb;
        check(std::abs(centerBin - (-140.0 + spanDb)) < 0.001
              && std::abs(farBin - (-140.0 + spanDb / 2)) < 0.001,
              "native bin positions and profile-relative 0..200 amplitude scale survive");
        check(centers[0] == 14.1 && widths[0] == 0.2 && centers[1] == 7.1 && widths[1] == 0.2,
              "Center half-span and Scroll-F edges remain receiver-specific");
        check(radio.slices().size() == 2 && radio.panadapters().size() == 2
              && radio.slice(0)->panId() != radio.slice(1)->panId(),
              "production RadioModel attaches both slices to distinct pans");
        check(renderSpectrum[0].size() == 689 && renderSpectrum[1].size() == 689
              && renderSpectrum == renderWaterfall
              && std::abs(waterfallLow[0] - 14.0) < 1e-9 && std::abs(waterfallHigh[0] - 14.2) < 1e-9
              && std::abs(waterfallLow[1] - 7.0) < 1e-9 && std::abs(waterfallHigh[1] - 7.2) < 1e-9,
              "production spectrum and waterfall share bins, orientation and frequency edges");
        const auto mainTrace = spectra[0];
        for (int i = 0; i < 4; ++i) {
            IcomCivBackendTestAccess::inject(backend, makeScope(1,1,7'050'000,7'250'000));
        }
        check(spectra[0] == mainTrace && centers[0] == 14.1 && centers[1] == 7.15
              && IcomCivBackendTestAccess::scopeFrames(backend,0) == 1
              && IcomCivBackendTestAccess::scopeFrames(backend,1) == 5,
              "SUB sweeps cannot replace MAIN's trace, axis, waterfall or freshness counter");
        IcomCivBackendTestAccess::inject(backend, {0x27,0x19,1,0x20,0,0});
        check(IcomCivBackendTestAccess::reference(backend,1) == (model == 0x8e ? 20.0 : 0.0),
              "receiver REF readback follows profile limits without changing other models");
        const QByteArray before = spectra[1];
        IcomCivBackendTestAccess::inject(backend, makeScope(0,1,14'000'000,14'200'000,true));
        check(spectra[1] == before, "out-of-range MAIN does not clear SUB");
        const QByteArray beforeMain = spectra[0];
        IcomCivBackendTestAccess::inject(backend, makeScope(0,0,18'100'000,100'000),6);
        IcomCivBackendTestAccess::inject(backend, makeScope(0,0,18'100'000,100'000),7,0x51);
        check(spectra[0] == beforeMain, "obsolete session and foreign bus device cannot publish spectrum");
        auto shortScope = makeScope(0,0,14'100'000,100'000); shortScope.pop_back();
        scopeWarnings.clear();
        const auto previousHandler = qInstallMessageHandler(captureScopeWarning);
        IcomCivBackendTestAccess::inject(backend, shortScope);
        IcomCivBackendTestAccess::inject(backend, shortScope);
        check(scopeWarnings.size() == 1 && scopeWarnings.first().contains(QStringLiteral("689"))
                  && scopeWarnings.first().contains(QStringLiteral("688")),
              "production scope rejection logs byte counts and rate-limits repeated failures");
        IcomCivBackendTestAccess::expireScopeWarning(backend);
        IcomCivBackendTestAccess::inject(backend, makeScope(0,4,14'100'000,100'000));
        check(scopeWarnings.size() == 2 && scopeWarnings.last().contains(QStringLiteral("mode 4")),
              "production scope rejection logs unsupported modes");
        qInstallMessageHandler(previousHandler);
        check(spectra[0] == beforeMain, "truncated waveform cannot become a padded plausible trace");
        for (int receiver : {1,0}) {
            auto freq = encodeFreq(receiver ? 7'150'000 : 14'200'000);
            std::vector<std::uint8_t> body{0x25,static_cast<std::uint8_t>(receiver)};
            body.insert(body.end(), freq.begin(), freq.end());
            IcomCivBackendTestAccess::inject(backend, body);
            IcomCivBackendTestAccess::inject(backend, {0x26,static_cast<std::uint8_t>(receiver),1,
                static_cast<std::uint8_t>(receiver ? 3 : 2),2});
        }
        check(frequencies[0] == 14.2 && frequencies[1] == 7.15,
              "reordered addressed frequency replies preserve MAIN/SUB identity");
        check(IcomCivBackendTestAccess::data(backend,0) == 2 && IcomCivBackendTestAccess::data(backend,1) == 3,
              "D2/D3 are retained as enums");
        // Official model tables: DATA OFF/D1/D2/D3 are distinct global menus.
        // D1=USB and D2=LAN is the operator's IC-7851 configuration.
        const int offItem = model == 0x98 ? 91 : model == 0xb2 ? 129 : 63;
        const std::uint8_t lan = model == 0x98 ? 0x05 : 0x09;
        const std::uint8_t usb = model == 0x98 ? 0x03 : model == 0xb2 ? 0x01 : 0x08;
        IcomCivBackendTestAccess::pcAudio(backend);
        for (int variant = 0; variant < 4; ++variant) {
            const int item = offItem + variant;
            IcomCivBackendTestAccess::inject(backend, {0x1a,0x05,encodeBcdByte(item / 100),
                encodeBcdByte(item % 100), variant == 0 ? std::uint8_t{0} : variant == 1 ? usb : lan});
        }
        check(IcomCivBackendTestAccess::warning(backend).isEmpty(),
              "active D2 LAN does not warn about inactive DATA OFF MIC or D1 USB");
        IcomCivBackendTestAccess::inject(backend, {0x26,0,1,1,2});
        check(IcomCivBackendTestAccess::warning(backend).contains(QStringLiteral("DATA1 MOD is USB"))
              && !IcomCivBackendTestAccess::warning(backend).contains(QStringLiteral("PC Audio is on but")),
              "D1 USB warning names the actual variant and excludes unused DATA OFF");
        IcomCivBackendTestAccess::inject(backend, {0x26,0,1,2,2});
        check(IcomCivBackendTestAccess::warning(backend).isEmpty(),
              "switching to confirmed D2 reuses its own LAN source instead of stale D1");
        IcomCivBackendTestAccess::inject(backend,{0x07,0xc2,0});
        check(IcomCivBackendTestAccess::dualWatch(backend) == false
              && IcomCivBackendTestAccess::requestDualWatch(backend)
              && IcomCivBackendTestAccess::dualWatch(backend) == false,
              "Dualwatch uses explicit C2 intent and retains reported OFF until readback");
        IcomCivBackendTestAccess::inject(backend,{0x07,0xc2,1});
        IcomCivBackendTestAccess::inject(backend,{0x07,0xc2,2});
        check(IcomCivBackendTestAccess::dualWatch(backend) == true
              && frequencies[0] == 14.2 && frequencies[1] == 7.15,
              "valid Dualwatch readback enables SUB without equalizing or moving either receiver");
        check(IcomCivBackendTestAccess::confirmation(backend,
                  buildFrameSub(0x50,0x07,0xc2,std::array<std::uint8_t,1>{1}))
                  == buildFrameSub(0x50,0x07,0xc2),
              "Dualwatch confirmation reads C2 instead of changing selected-band focus");
        IcomCivBackendTestAccess::inject(backend, {0x0f,0});
        backend.setActiveSlice(1);
        check(IcomCivBackendTestAccess::tx(backend) == 0, "SUB editing focus cannot move TX");
        IcomCivBackendTestAccess::clearCommands(backend);
        check(backend.requestSliceControl(1, {SliceControlRequest::Field::TxSlice, true}) == ReceiveDispatch::Dispatched
              && IcomCivBackendTestAccess::tx(backend) == 0,
              "SUB TX selection dispatches split but retains confirmed MAIN until readback");
        IcomCivBackendTestAccess::pump(backend);
        check(IcomCivBackendTestAccess::sent(backend, buildFrame(0x50, 0x0f, std::array<std::uint8_t,1>{1})),
              "SUB TX card selects split ON without changing focus or keying PTT");
        IcomCivBackendTestAccess::clearCommands(backend);
        IcomCivBackendTestAccess::inject(backend, {0x0f,1});
        check(IcomCivBackendTestAccess::tx(backend) == 1
              && IcomCivBackendTestAccess::dataItem(backend) == (model == 0x98 ? 94 : model == 0xb2 ? 132 : 66),
              "split selects SUB's exact DATA3 modulation register");
        auto txFrequency = encodeFreq(7'150'000);
        std::vector<std::uint8_t> txReadback{0x1c,0x03};
        txReadback.insert(txReadback.end(), txFrequency.begin(), txFrequency.end());
        IcomCivBackendTestAccess::inject(backend, txReadback);
        check(IcomCivBackendTestAccess::txFrequency(backend) == 7'150'000,
              "actual TX-frequency reply is retained alongside the transmit model delta");
        check(backend.requestSliceControl(0, {SliceControlRequest::Field::TxSlice, true}) == ReceiveDispatch::Dispatched
              && IcomCivBackendTestAccess::tx(backend) == 1,
              "MAIN TX selection waits for split OFF readback");
        IcomCivBackendTestAccess::clearCommands(backend);
        IcomCivBackendTestAccess::inject(backend, {0x0f,0});
        IcomCivBackendTestAccess::inject(backend, {0x0f,1});
        TxTestAuthority authority;
        check(backend.requestSliceControl(0, {SliceControlRequest::Field::TxSlice, true}) == ReceiveDispatch::Dispatched,
              "MAIN TX selection is pending");
        check(!IcomCivBackendTestAccess::queuedPtt(backend, true, authority.operation),
              "PTT is refused while TX receiver selection is unconfirmed");
        check(IcomCivBackendTestAccess::tuneRefused(backend, authority),
              "TUNE refuses pending TX selection before borrowing power or starting audio");
        check(IcomCivBackendTestAccess::queuedPtt(backend, false, authority.operation),
              "unkey remains available while TX selection is pending");
        IcomCivBackendTestAccess::inject(backend, {0x0f,1});
        check(!IcomCivBackendTestAccess::queuedPtt(backend, true, authority.operation),
              "contradicting split readback cannot authorize the pending receiver");
        IcomCivBackendTestAccess::inject(backend, {0x0f,0});
        check(IcomCivBackendTestAccess::queuedPtt(backend, true, authority.operation)
              && IcomCivBackendTestAccess::queuedPtt(backend, false, authority.operation),
              "PTT works after the requested receiver is confirmed");
        IcomCivBackendTestAccess::clearSplit(backend);
        check(!IcomCivBackendTestAccess::queuedPtt(backend, true, authority.operation)
              && IcomCivBackendTestAccess::tuneRefused(backend, authority),
              "PTT and TUNE refuse unknown split");
        IcomCivBackendTestAccess::inject(backend, {0x0f,1});
        for (bool knownMode : {false, true}) {
            IcomCivBackendTestAccess::receiverKnown(backend, knownMode, knownMode ? 0 : 7'150'000);
            check(!IcomCivBackendTestAccess::queuedPtt(backend, true, authority.operation)
                  && IcomCivBackendTestAccess::tuneRefused(backend, authority),
                  "PTT and TUNE independently refuse missing TX mode or frequency");
        }
        IcomCivBackendTestAccess::receiverKnown(backend, true, 7'150'000);
        backend.setTune(true, 3, authority.operation);
        check(IcomCivBackendTestAccess::tuning(backend), "confirmed TX receiver permits authorized TUNE");
        backend.setTune(false, 3, authority.operation);
        check(!IcomCivBackendTestAccess::tuning(backend), "TUNE stop releases its audio producer");
        IcomCivBackendTestAccess::captureUplink(backend, uplink);
        const auto stereoPcm = [](int frames) {
            std::vector<qint16> samples(static_cast<std::size_t>(frames) * 2);
            for (int i = 0; i < frames; ++i) {
                samples[i * 2] = 16384;
                samples[i * 2 + 1] = 8192;
            }
            return QByteArray(reinterpret_cast<const char*>(samples.data()),
                              static_cast<qsizetype>(samples.size() * sizeof(qint16)));
        };
        const auto submit = [&](int rate, const TxCoordinator::Context& context) {
            backend.submitTxAudio(stereoPcm(4096), rate, TxAudioSource::ClientLeveled, context);
            IcomCivBackendTestAccess::pumpUplink(backend);
        };
        const auto decodedUplink = [&] {
            std::vector<std::uint8_t> payload;
            for (const auto& packet : uplink) {
                const auto chunk = audioPayload(packet);
                payload.insert(payload.end(), chunk.begin(), chunk.end());
            }
            return decodeAudio(AudioCodec::Lpcm1ch16, payload);
        };
        submit(48000, authority.context);
        check(uplink.empty(), "unkeyed dual receiver refuses outgoing audio packets");
        check(IcomCivBackendTestAccess::queuedPtt(backend,true,authority.operation),
              "authorized PTT uses one global 1C 00 at the customized address");
        submit(48000, {});
        check(uplink.empty(), "keyed dual receiver still requires an authorized audio context");
        submit(48000, authority.context);
        const auto direct = decodedUplink();
        check(direct.size() == 960 && std::ranges::all_of(direct, [](float sample) {
                  return std::abs(sample - 0.375f) < 0.0001f;
              }), "production uplink packetizes one 20 ms mono frame from stereo input");
        uplink.clear();
        // Start a fresh transmission so the first frame here must come from
        // the 24 -> 48 kHz path, rather than the preceding queue's tail.
        check(IcomCivBackendTestAccess::queuedPtt(backend,false,authority.operation)
              && IcomCivBackendTestAccess::queuedPtt(backend,true,authority.operation),
              "new transmission clears the previous audio queue");
        submit(24000, authority.context);
        // The resampler retains acoustic filter delay. Drain the available
        // complete packets before checking the settled signal at their tail.
        for (int tick = 0; tick < 8; ++tick) { IcomCivBackendTestAccess::pumpUplink(backend); }
        const auto resampled = decodedUplink();
        check(resampled.size() >= 7680 && resampled.size() % 960 == 0
              && std::ranges::all_of(resampled | std::views::drop(resampled.size() - 200), [](float sample) {
                  return std::abs(sample - 0.375f) < 0.002f;
              }), "24 kHz seam audio reaches the 48 kHz mono uplink with expected level");
        // Leave another producer block queued to exercise unkey cancellation.
        backend.submitTxAudio(stereoPcm(4096), 24000, TxAudioSource::ClientLeveled, authority.context);
        check(IcomCivBackendTestAccess::queuedPtt(backend,false,authority.operation),
              "unkey remains global and reaches the emergency dispatch path");
        uplink.clear();
        IcomCivBackendTestAccess::pumpUplink(backend);
        submit(24000, authority.context);
        check(uplink.empty(), "unkey flushes queued uplink audio and refuses new microphone frames");
        const auto modeWrite = buildFrameSub(0x50,0x26,1,std::array<std::uint8_t,3>{1,3,2});
        check(IcomCivBackendTestAccess::confirmation(backend, modeWrite) == buildFrameSub(0x50,0x26,1),
              "SUB mode write confirmation stays SUB");
        const auto mainRead = buildFrameSub(0x50,0x26,0);
        check(IcomCivBackendTestAccess::key(backend,modeWrite) != IcomCivBackendTestAccess::key(backend,mainRead),
              "MAIN/SUB writes do not supersede each other's scheduler generations");
        check(IcomCivBackendTestAccess::addressed(backend,cmdSetLevel(0x50,level::kRf,100))
                  == buildFrameSub(0x50,0x29,0,std::array<std::uint8_t,4>{0x14,0x02,0x01,0x00}),
              "generic MAIN control remains addressed while SUB is focused");
        for (const auto& global : {cmdSetLevel(0x50,level::kRfPower,100),
                                  cmdSetLevel(0x50,level::kMicGain,100),
                                  cmdSetFunction(0x50,func::kVox,0), cmdSetPtt(0x50,false)}) {
            check(IcomCivBackendTestAccess::addressed(backend,global) == global,
                  "global TX controls never acquire a command-29 receiver wrapper");
        }
        std::vector<float> pcm(1920,0);
        for (std::size_t i=0;i<960;++i) { pcm[i*2]=0.25f; pcm[i*2+1]=-0.125f; }
        // Native codec-10 cycle: 1364/1364/1112 PCM bytes = 341/341/278
        // stereo sample frames. Both resamplers must consume every fragment,
        // including fragments for which their filter emits no output yet.
        std::uint64_t inputFrames = 0;
        for (int i = 0; i < 8; ++i) {
            IcomCivBackendTestAccess::audio(backend, {0.25f,-0.125f});
            ++inputFrames;
        }
        for (int cycle = 0; cycle < 16; ++cycle) {
            for (int frames : {341,341,278}) {
                std::vector<float> fragment(frames * 2);
                for (int i = 0; i < frames; ++i) {
                    fragment[i * 2] = 0.25f;
                    fragment[i * 2 + 1] = -0.125f;
                }
                IcomCivBackendTestAccess::audio(backend,fragment);
                inputFrames += frames;
            }
        }
        check(IcomCivBackendTestAccess::audioFrames(backend,0) == inputFrames
              && IcomCivBackendTestAccess::audioFrames(backend,1) == inputFrames,
              "native stereo fragments advance MAIN/SUB on the same sample timeline");
        IcomCivBackendTestAccess::audio(backend,pcm);
        check(sliceAudio[0] && sliceAudio[1] && speakerFrames == 0,
              "TX-to-RX MONI tail mutes speaker mix while preserving per-slice decoder audio");
        // Confirming MONI OFF (16 45 00) immediately clears the TX-to-RX tail.
        IcomCivBackendTestAccess::inject(backend, {0x16, 0x45, 0x00});
        IcomCivBackendTestAccess::audio(backend,pcm);
        check(sliceAudio[0] && sliceAudio[1] && speakerFrames, "stereo RX produces separate decoder feeds and one speaker mix");
        for (int block = 0; block < 3; ++block) { IcomCivBackendTestAccess::audio(backend,pcm); }
        check(std::abs(receiverSample[0] - 0.25f) < 0.001f
              && std::abs(receiverSample[1] + 0.125f) < 0.001f
              && std::abs(speakerLeft - 0.25f) < 0.001f
              && std::abs(speakerSample + 0.125f) < 0.001f,
              "shared default monitor routes MAIN left and SUB right without crossfeed");
        SliceAudioRequest mute;
        mute.field = SliceAudioRequest::Field::Mute;
        mute.value = 1;
        backend.requestSliceAudio(1,mute);
        IcomCivBackendTestAccess::audio(backend,pcm);
        check(std::abs(speakerLeft - 0.25f) < 0.001f
              && std::abs(speakerSample) < 0.001f
              && std::abs(receiverSample[1] + 0.125f) < 0.001f,
              "muting SUB removes only its monitor contribution, preserving decoder audio");
        mute.value = 0;
        backend.requestSliceAudio(1,mute);
        SliceAudioRequest pan;
        pan.field = SliceAudioRequest::Field::Pan;
        pan.value = 50;
        backend.requestSliceAudio(0,pan);
        backend.requestSliceAudio(1,pan);
        IcomCivBackendTestAccess::audio(backend,pcm);
        check(std::abs(speakerLeft - 0.0625f) < 0.001f
              && std::abs(speakerSample - 0.0625f) < 0.001f,
              "centering both receivers produces a bounded equal mix on both speakers");
        const int previousSpeakerFrames = speakerFrames;
        IcomCivBackendTestAccess::inject(backend, model == 0x98
            ? std::vector<std::uint8_t>{0x1a,5,0,0x86,1}
            : model == 0xb2 ? std::vector<std::uint8_t>{0x1a,5,1,0x23,1}
                           : std::vector<std::uint8_t>{0x1a,5,0,0x56,1});
        IcomCivBackendTestAccess::audio(backend,pcm);
        check(speakerFrames == previousSpeakerFrames, "LAN IF is not played as demodulated AF");
    }
    for (std::uint8_t model : {0x98, 0xb2, 0x8e}) {
        RadioModel radio;
        if (!radio.rebuildBackendForTest(QStringLiteral("icom"))) { return 1; }
        auto& backend = static_cast<IcomCivBackend&>(*radio.backend());
        IcomCivBackendTestAccess::prepare(backend, model);
        const auto injectWire = [&](const std::vector<std::uint8_t>& wire, std::uint64_t generation = 7) {
            IcomCivBackendTestAccess::inject(backend, {wire.begin() + 4, wire.end() - 1}, generation);
        };
        injectWire(buildFrameSub(0x50,0x25,0,encodeFreq(14100000)));
        injectWire(buildFrameSub(0x50,0x25,1,encodeFreq(14300000)));
        IcomCivBackendTestAccess::inject(backend, makeScope(0,3,14000000,14200000));
        IcomCivBackendTestAccess::inject(backend, makeScope(1,3,14200000,14400000));
        IcomCivBackendTestAccess::inject(backend, {0x27,0x16,0,1});
        IcomCivBackendTestAccess::inject(backend, {0x27,0x16,1,1});
        IcomCivBackendTestAccess::inject(backend, {0x07,0xc2,0});
        check(backend.createPanadapter() && radio.panadapters().size() == 1,
              "SUB creation waits for Dualwatch readback rather than inventing enable state");
        IcomCivBackendTestAccess::inject(backend, {0x07,0xc2,1});
        check(radio.panadapters().size() == 2, "confirmed Dualwatch opens the existing SUB receiver");
        IcomCivBackendTestAccess::clearCommands(backend);
        backend.setPanCenter(QStringLiteral("0"),14120000,IRadioBackend::PanCenterIntent::Drag);
        IcomCivBackendTestAccess::events();
        const auto mainRead = buildFrameSub(0x50,0x27,0x1e,std::array<std::uint8_t,2>{6,4});
        check(IcomCivBackendTestAccess::sent(backend,mainRead) && IcomCivBackendTestAccess::snapshots(backend)==0,
              "Scroll-F gesture reads a spare preset before any persistent write");
        const auto mainOriginal = cmdScopeFixedEdge(0x50,6,4,14000000,14500000);
        injectWire(mainOriginal,6);
        check(IcomCivBackendTestAccess::snapshots(backend)==0, "stale-session preset cannot authorize a window write");
        injectWire(cmdScopeFixedEdge(0x50,7,4,15000000,15500000));
        check(IcomCivBackendTestAccess::snapshots(backend)==0,
              "a different preset reply cannot authorize or retire the requested backup");
        injectWire(mainOriginal);
        IcomCivBackendTestAccess::pump(backend);
        check(IcomCivBackendTestAccess::snapshots(backend)==1
              && IcomCivBackendTestAccess::sent(backend,cmdScopeFixedEdge(0x50,6,4,14020000,14220000)),
              "MAIN Scroll-F writes the clamped kHz window after saving readback");
        IcomCivBackendTestAccess::clearCommands(backend);
        backend.setPanCenter(QStringLiteral("1"),14320000,IRadioBackend::PanCenterIntent::Drag);
        IcomCivBackendTestAccess::events();
        const auto subOriginal = cmdScopeFixedEdge(0x50,6,3,14200000,14400000);
        injectWire(subOriginal);
        IcomCivBackendTestAccess::pump(backend);
        check(IcomCivBackendTestAccess::borrowedSlot(backend,0)==4
              && IcomCivBackendTestAccess::borrowedSlot(backend,1)==3
              && IcomCivBackendTestAccess::snapshots(backend)==2,
              "same-band MAIN/SUB borrow different global slots with independent snapshots");
        check(IcomCivBackendTestAccess::confirmation(backend,subOriginal)
              == buildFrameSub(0x50,0x27,0x1e,std::array<std::uint8_t,2>{6,3})
              && IcomCivBackendTestAccess::key(backend,mainOriginal)!=IcomCivBackendTestAccess::key(backend,subOriginal),
              "preset confirmation and coalescing retain both range and slot");
        IcomCivBackendTestAccess::clearCommands(backend);
        backend.setPanCenter(QStringLiteral("1"),14340000,IRadioBackend::PanCenterIntent::Drag);
        check(backend.removePanadapter(QStringLiteral("1")) && radio.panadapters().size()==2,
              "owned Dualwatch close waits for the radio to confirm off");
        IcomCivBackendTestAccess::events();
        check(!IcomCivBackendTestAccess::sent(backend,cmdScopeFixedEdge(0x50,6,3,14240000,14440000)),
              "closing SUB cancels a queued scope gesture before it can alter a preset");
        IcomCivBackendTestAccess::inject(backend,{0x07,0xc2,0});
        check(radio.panadapters().size()==1 && radio.slices().size()==1,
              "confirmed close retires SUB without recreating it from ongoing scope frames");
        IcomCivBackendTestAccess::inject(backend,makeScope(1,3,14200000,14400000));
        check(radio.panadapters().size()==1, "hidden SUB scope does not resurrect a closed pane");
        check(!backend.removePanadapter(QStringLiteral("0")), "MAIN receive path cannot be retired");
        backend.createPanadapter();
        IcomCivBackendTestAccess::inject(backend,{0x07,0xc2,1});
        backend.invokeExtension(QStringLiteral("icom"),QStringLiteral("receiver.dualwatch"),88,QStringLiteral("on"));
        check(backend.removePanadapter(QStringLiteral("1")) && radio.panadapters().size()==1
              && IcomCivBackendTestAccess::dualWatch(backend)==true,
              "explicit Dualwatch ownership survives closing SUB");
        IcomCivBackendTestAccess::clearCommands(backend);
        IcomCivBackendTestAccess::inject(backend,{0x07,0xc2,0});
        backend.createPanadapter();
        backend.invokeExtension(QStringLiteral("icom"),QStringLiteral("receiver.dualwatch"),89,QStringLiteral("off"));
        IcomCivBackendTestAccess::clearCommands(backend);
        IcomCivBackendTestAccess::inject(backend,{0x07,0xc2,0});
        IcomCivBackendTestAccess::inject(backend,makeScope(1,3,14200000,14400000));
        check(radio.panadapters().size()==1 && IcomCivBackendTestAccess::dualWatch(backend)==false,
              "explicit Dualwatch off cancels a pending pane open instead of fighting the operator");

    }
    for (std::uint8_t model : {0x98, 0xb2, 0x8e}) {
        IcomCivBackend backend;
        IcomCivBackendTestAccess::prepare(backend, model);
        bool abortRequested = false;
        const bool confirmed = IcomCivBackendTestAccess::restoreAcrossSessionLoss(backend, abortRequested);
        check(abortRequested, "dual-receiver scope restoration requests CW Stop before teardown");
        check(!confirmed && !IcomCivBackendTestAccess::restoring(backend),
              "a transport loss during scope restoration ends the restoration");
        backend.disconnectRadio();
        check(!IcomCivBackendTestAccess::sessionOpen(backend),
              "disconnect after a lost restoration still tears the session down");

        IcomCivBackend levels;
        IcomCivBackendTestAccess::prepare(levels, model);
        const auto read = buildFrameSub(0x50, 0x14, 0x02);
        const auto write = buildFrameSub(0x50, 0x14, 0x02, std::array<std::uint8_t,2>{0x01, 0x28});
        check(IcomCivBackendTestAccess::inFlightReadKey(levels, read)
                  == IcomCivBackendTestAccess::writeKey(levels, write),
              "a receiver-addressed MAIN read shares its write's generation key");
    }

    // ---- Stage 2B IC-7851 & Dual-Receiver Full Completion -----------------
    {
        using Access = IcomCivBackendTestAccess;
        RadioModel radio;
        if (!radio.rebuildBackendForTest(QStringLiteral("icom"))) { return 1; }
        auto& backend = static_cast<IcomCivBackend&>(*radio.backend());
        backend.disconnectRadio();
        // Prepare and inspect the connect hydration burst before clearing.
        IcomCivBackend hydrate;
        bool connectEmittedUnconfirmedGain = false;
        QObject::connect(&hydrate, &IRadioBackend::sliceChanged,
            [&](int id, const SliceDelta& d) {
                if (id == 0 && d.audioGain) { connectEmittedUnconfirmedGain = true; }
            });
        Access::prepare(hydrate, 0x8e);
        check(!connectEmittedUnconfirmedGain,
              "IC-7851 publishDualPan(0) does not emit unconfirmed audioGain before 29 00 14 01");
        check(hydrate.capabilities().canRefreshMemories,
              "IC-7851 exposes native memory refresh capability");
        check(hydrate.capabilities().fmToneModes.contains(QStringLiteral("ctcss_txrx")),
              "IC-7851 exposes Basic FM TSQL tone modes");
        check(hydrate.capabilities().hasSupplyVoltageTelemetry
                  && hydrate.capabilities().hasPaCurrentTelemetry,
              "IC-7851 exposes Vd and Id meter telemetry");

        // Verify opening SUB pan preserves an earlier 29 01 14 01 readback (never clobbers with 100)
        // and does not emit 100 when SUB AF gain is unconfirmed.
        {
            IcomCivBackend unconfirmedSub;
            Access::prepare(unconfirmedSub, 0x8e);
            bool sawUnconfirmedSubGain = false;
            QObject::connect(&unconfirmedSub, &IRadioBackend::sliceChanged,
                [&](int id, const SliceDelta& d) {
                    if (id == 1 && d.audioGain) { sawUnconfirmedSubGain = true; }
                });
            check(unconfirmedSub.createPanadapter(), "unconfirmed SUB pan opens");
            Access::inject(unconfirmedSub, {0x07, 0xc2, 1});
            Access::inject(unconfirmedSub, {0x27, 0x14, 1, 3});
            check(!sawUnconfirmedSubGain,
                  "opening SUB pan does not emit unconfirmed audioGain = 100");
        }

        // Verify SUB receiver 29 01 controls and readbacks (G1-5).
        Access::prepare(backend, 0x8e);
        // Hydrate SUB AF gain (raw 77 -> 30%) before opening SUB pan.
        Access::inject(backend, {0x29, 0x01, 0x14, 0x01, 0x00, 0x77});
        int openSubGain = -1;
        QObject::connect(&backend, &IRadioBackend::sliceChanged,
            [&](int id, const SliceDelta& d) {
                if (id == 1 && d.audioGain) { openSubGain = *d.audioGain; }
            });
        check(backend.createPanadapter(), "IC-7851 opens SUB for 29 01 control verification");
        Access::inject(backend, {0x07, 0xc2, 1});
        Access::inject(backend, {0x27, 0x14, 1, 3});
        check(openSubGain == 30,
              "opening SUB pan preserves earlier confirmed 29 01 14 01 AF gain");
        Access::clearCommands(backend);

        int subAfGain = -1;
        int subSquelch = -1;
        QString subAgc;
        int subNrLevel = -1;
        bool subNr = false;
        bool subNb = false;
        bool subAnf = false;
        bool subMn = false;
        QString subToneMode;
        int subPreamp = -1;
        int subAtten = -1;
        QObject::connect(&backend, &IRadioBackend::sliceChanged,
            [&](int id, const SliceDelta& d) {
                if (id != 1) { return; }
                if (d.audioGain) { subAfGain = *d.audioGain; }
                if (d.squelchLevel) { subSquelch = *d.squelchLevel; }
                if (d.agcMode) { subAgc = *d.agcMode; }
                if (d.nr) { subNr = *d.nr; }
                if (d.nrLevel) { subNrLevel = *d.nrLevel; }
                if (d.nb) { subNb = *d.nb; }
                if (d.anf) { subAnf = *d.anf; }
                if (d.mn) { subMn = *d.mn; }
                if (d.fmToneMode) { subToneMode = *d.fmToneMode; }
            });
        QObject::connect(&backend, &IRadioBackend::panPreampChanged,
            [&](const QString& pan, int step) { if (pan == QLatin1String("1")) { subPreamp = step; } });
        QObject::connect(&backend, &IRadioBackend::panAttenuatorChanged,
            [&](const QString& pan, int step) { if (pan == QLatin1String("1")) { subAtten = step; } });

        // AF gain writes 29 01 14 01 (and does NOT emit optimistically).
        backend.setSliceAudioGain(1, 50);
        check(subAfGain == -1
                  && Access::sentOrQueued(backend,
                      buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,4>{0x14, 0x01, 0x01, 0x28})),
              "SUB AF gain writes 29 01 14 01 without optimistic emission");
        Access::inject(backend, {0x29, 0x01, 0x14, 0x01, 0x01, 0x28});
        check(subAfGain == 50, "SUB AF gain 29 01 14 01 readback publishes sliceChanged(1)");

        // Squelch, AGC, Preamp, ATT, NR, NB, ANF, MN, TSQL all route through 29 01.
        Access::clearCommands(backend);
        backend.setSliceSquelch(1, true, 40);
        backend.setSliceAgc(1, QStringLiteral("fast"), 0);
        backend.setPanPreamp(QStringLiteral("1"), 2);
        backend.setPanAttenuator(QStringLiteral("1"), 2); // 6 dB on IC-7851 8-step ladder
        backend.setSliceNoiseReduction(1, true, 50);
        backend.setSliceNoiseBlanker(1, NoiseBlankerKind::Impulse, 30, kDefaultNoiseBlankerFill);
        backend.setSliceAutoNotch(1, true);
        backend.setSliceManualNotch(1, true, 60);
        backend.setSliceFmToneMode(1, QStringLiteral("ctcss_txrx"));
        check(Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,3>{0x16, 0x12, 0x01}))
                  && Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,3>{0x16, 0x02, 0x02}))
                  && Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,2>{0x11, 0x06}))
                  && Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,3>{0x16, 0x40, 0x01}))
                  && Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,3>{0x16, 0x22, 0x01}))
                  && Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,3>{0x16, 0x41, 0x01}))
                  && Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,3>{0x16, 0x48, 0x01}))
                  && Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,3>{0x16, 0x42, 0x00}))
                  && Access::sentOrQueued(backend, buildFrameSub(0x50, 0x29, 1, std::array<std::uint8_t,3>{0x16, 0x43, 0x01})),
              "all SUB controls route cleanly through 29 01 with Basic TSQL mutual exclusion");

        // Verify 29 01 readbacks update SUB slice and pan state.
        Access::inject(backend, {0x29, 0x01, 0x14, 0x03, 0x01, 0x02});
        Access::inject(backend, {0x29, 0x01, 0x16, 0x12, 0x01});
        Access::inject(backend, {0x29, 0x01, 0x16, 0x02, 0x02});
        Access::inject(backend, {0x29, 0x01, 0x11, 0x06});
        Access::inject(backend, {0x29, 0x01, 0x16, 0x40, 0x01});
        Access::inject(backend, {0x29, 0x01, 0x14, 0x06, 0x01, 0x36}); // step 8 -> 53%
        Access::inject(backend, {0x29, 0x01, 0x16, 0x22, 0x01});
        Access::inject(backend, {0x29, 0x01, 0x16, 0x41, 0x01});
        Access::inject(backend, {0x29, 0x01, 0x16, 0x48, 0x01});
        Access::inject(backend, {0x29, 0x01, 0x16, 0x43, 0x01});
        check(subSquelch == 40 && subAgc == QLatin1String("fast") && subPreamp == 2
                  && subAtten == 2 && subNr && subNrLevel == nrRawToPercent(136)
                  && subNb && subAnf && subMn && subToneMode == QLatin1String("ctcss_txrx"),
              "SUB 29 01 readbacks decode into sliceChanged(1) and panChanged(1)");

        // Verify post-27 1E blank all-zero sweep suppression on dual-RX (G7-4).
        Access::clearCommands(backend);
        const std::uint64_t framesBefore = Access::scopeFrames(backend, 0);
        // Dispatch a 27 1E write to arm blankSweepUntilMs.
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("scope.preset"),
                                99, QStringLiteral("6 4 14000000 14200000"));
        std::vector<std::uint8_t> blankSweep{0x27, 0, 0, 1, 1, 3};
        const auto lowEdge = encodeFreq(14'000'000);
        const auto highEdge = encodeFreq(14'200'000);
        blankSweep.insert(blankSweep.end(), lowEdge.begin(), lowEdge.end());
        blankSweep.insert(blankSweep.end(), highEdge.begin(), highEdge.end());
        blankSweep.push_back(0);
        blankSweep.resize(blankSweep.size() + 689, 0); // all-zero sweep
        Access::inject(backend, blankSweep);
        check(Access::scopeFrames(backend, 0) == framesBefore,
              "dual-RX suppresses post-27 1E all-zero blank sweep");
        Access::inject(backend, makeScope(0, 3, 14'000'000, 14'200'000));
        check(Access::scopeFrames(backend, 0) == framesBefore + 1,
              "subsequent non-zero sweep publishes normally after blank sweep drop");
    }

    // An operator can reverse a switch inside one round trip. With no reply in
    // between, the second request still has to reach the radio.
    {
        using Access = IcomCivBackendTestAccess;
        struct Switch {
            const char* name;
            std::uint8_t function;
            bool perReceiver;
            std::function<void(IcomCivBackend&, int, bool)> set;
        };
        const std::vector<Switch> switches{
            {"VOX", func::kVox, false, [](IcomCivBackend& b, int, bool on) { b.setVox(on, 50, 20); }},
            {"MONI", func::kMonitorFn, false, [](IcomCivBackend& b, int, bool on) { b.setTxMonitor(on, 50); }},
            {"NR", func::kNoiseReduce, true,
             [](IcomCivBackend& b, int rx, bool on) { b.setSliceNoiseReduction(rx, on, 50); }},
            {"NB", func::kNoiseBlanker, true,
             [](IcomCivBackend& b, int rx, bool on) {
                 b.setSliceNoiseBlanker(rx, on ? NoiseBlankerKind::Impulse : NoiseBlankerKind::Off, 50,
                                        kDefaultNoiseBlankerFill);
             }},
            {"manual notch", func::kManualNotch, true,
             [](IcomCivBackend& b, int rx, bool on) { b.setSliceManualNotch(rx, on, 50); }},
        };
        for (const Switch& item : switches) {
            for (int receiver = 0; receiver < (item.perReceiver ? 2 : 1); ++receiver) {
                for (const bool first : {true, false}) {
                    IcomCivBackend backend;
                    Access::prepare(backend, 0x8e);
                    const auto rx = static_cast<std::uint8_t>(receiver);
                    const auto wire = [&](bool on) {
                        const std::uint8_t value = on ? 1 : 0;
                        return item.perReceiver
                            ? buildFrameSub(0x50, 0x29, rx,
                                  std::array<std::uint8_t, 3>{0x16, item.function, value})
                            : buildFrameSub(0x50, 0x16, item.function,
                                  std::array<std::uint8_t, 1>{value});
                    };
                    const std::uint8_t confirmed = first ? 0 : 1;
                    Access::inject(backend, item.perReceiver
                        ? std::vector<std::uint8_t>{0x29, rx, 0x16, item.function, confirmed}
                        : std::vector<std::uint8_t>{0x16, item.function, confirmed});
                    Access::clearCommands(backend);
                    item.set(backend, receiver, first);
                    Access::pump(backend);
                    const bool firstIssued = Access::sentOrQueued(backend, wire(first));
                    item.set(backend, receiver, !first);
                    const std::string label = std::string(item.name) + (receiver ? " SUB" : "")
                        + (first ? " on then off" : " off then on") + " sends both requests";
                    check(firstIssued && Access::sentOrQueued(backend, wire(!first)), label.c_str());
                }
                // Switch on, lose the whole exchange, and ask again.
                IcomCivBackend backend;
                Access::prepare(backend, 0x8e);
                const auto rx = static_cast<std::uint8_t>(receiver);
                const auto on = item.perReceiver
                    ? buildFrameSub(0x50, 0x29, rx, std::array<std::uint8_t, 3>{0x16, item.function, 1})
                    : buildFrameSub(0x50, 0x16, item.function, std::array<std::uint8_t, 1>{1});
                item.set(backend, receiver, true);
                Access::loseEveryReply(backend);
                Access::clearCommands(backend);
                item.set(backend, receiver, true);
                const std::string label = std::string(item.name) + (receiver ? " SUB" : "")
                    + " is sent again after its replies were lost";
                check(Access::sentOrQueued(backend, on), label.c_str());
            }
        }
    }
    {
        using Access = IcomCivBackendTestAccess;
        IcomCivBackend backend;
        Access::prepare(backend, 0x8e);
        check(Access::restoreWithLateReply(backend, 2300),
              "scope restoration still accepts a reply that arrives after two seconds");

        IcomCivBackend refused;
        Access::prepare(refused, 0x8e);
        qint64 refusedMs = 0;
        check(!Access::restoreRefusedByRadio(refused, refusedMs)
                  && !Access::restoring(refused) && refusedMs < 1000,
              "NAK on scope restoration exits promptly instead of waiting for the deadline");

        IcomCivBackend latePreset;
        Access::prepare(latePreset, 0x8e);
        check(Access::restorePresetAndSlotLate(latePreset) && !Access::restoring(latePreset),
              "late 27 1E and 27 16 replies past kReadTimeoutMs still confirm restoration");

        IcomCivBackend unsolicited;
        Access::prepare(unsolicited, 0x8e);
        check(!Access::restoreIgnoresUnsolicitedBeforeRead(unsolicited)
                  && !Access::restoring(unsolicited),
              "an unsolicited 27 1E frame before the confirmation read does not confirm restoration");

        IcomCivBackend silent;
        Access::prepare(silent, 0x8e);
        qint64 silentMs = 0;
        check(!Access::restoreUnanswered(silent, silentMs)
                  && !Access::restoring(silent) && silentMs >= 3050 && silentMs < 4000,
              "unanswered restoration stops once late-reply grace elapses");

        IcomCivBackend slow;
        Access::prepare(slow, 0x8e);
        qint64 slowMs = 0;
        check(Access::restoreManyPresets(slow, 10, true, slowMs) && slowMs >= 8100
                  && !Access::restoring(slow),
              "300 ms replies restore ten presets, both edge slots and Dualwatch past five seconds");

        IcomCivBackend noProgress;
        Access::prepare(noProgress, 0x8e);
        qint64 stalledMs = 0;
        check(!Access::restoreManyPresets(noProgress, 10, false, stalledMs)
                  && stalledMs >= 5000 && stalledMs < 5500 && !Access::restoring(noProgress),
              "a long restore queue stops after five seconds without a matched reply");

        IcomCivBackend tooMany;
        Access::prepare(tooMany, 0x8e);
        qint64 cappedMs = 0;
        check(!Access::restoreManyPresets(tooMany, 20, true, cappedMs)
                  && cappedMs >= 12'000 && cappedMs < 12'600 && !Access::restoring(tooMany),
              "continuing replies cannot extend restoration past its twelve-second ceiling");
    }

    // ---- Dual-receiver CI-V Transceive smoothness & steady-state poll budget (#8183) ----
    for (std::uint8_t model : {0x98, 0xb2, 0x8e}) {
        using Access = IcomCivBackendTestAccess;
        IcomCivBackend backend;
        Access::prepare(backend, model);
        // Open SUB so both slices publish deltas.
        check(backend.createPanadapter(), "dual transceive test opens SUB pane");
        Access::inject(backend, {0x07, 0xc2, 1});
        Access::inject(backend, {0x27, 0x14, 1, 3});

        const auto freq25 = [](std::uint8_t rx, std::uint64_t hz) {
            std::vector<std::uint8_t> body{0x25, rx};
            const auto enc = encodeFreq(hz);
            body.insert(body.end(), enc.begin(), enc.end());
            return body;
        };
        const auto trx00 = [](std::uint64_t hz) {
            std::vector<std::uint8_t> body{0x00};
            const auto enc = encodeFreq(hz);
            body.insert(body.end(), enc.begin(), enc.end());
            return body;
        };
        const auto read25 = [](std::uint8_t rx) { return buildFrameSub(0x50, 0x25, rx); };
        const auto read26 = [](std::uint8_t rx) { return buildFrameSub(0x50, 0x26, rx); };

        // Seed MAIN = 3.573 MHz, SUB = 14.074 MHz and both modes known.
        Access::inject(backend, freq25(0, 3'573'000));
        Access::inject(backend, freq25(1, 14'074'000));
        Access::inject(backend, {0x26, 0, 0x00, 0x00, 0x01});
        Access::inject(backend, {0x26, 1, 0x01, 0x00, 0x01});
        Access::clearCommands(backend);

        std::array<std::vector<std::uint64_t>, 2> seenFreqHz{};
        QObject::connect(&backend, &IRadioBackend::sliceChanged,
            [&](int id, const SliceDelta& d) {
                if ((id == 0 || id == 1) && d.frequency) {
                    seenFreqHz[id].push_back(static_cast<std::uint64_t>(std::llround(*d.frequency * 1e6)));
                }
            });

        // 1. Unknown receiver never moves either slice optimistically; queues 25-only at Operator.
        Access::injectBroadcast(backend, trx00(3'573'100));
        check(seenFreqHz[0].empty() && seenFreqHz[1].empty(),
              "00 transceive with unknown receiver does not move either slice before 25 confirms");
        check(Access::queuedOrInFlightPriority(backend, read25(0)) == IcomCivScheduler::Priority::Operator
                  && Access::queuedOrInFlightPriority(backend, read25(1)) == IcomCivScheduler::Priority::Operator,
              "00 transceive queues 25 reads at Operator priority ahead of routine Control polls");
        check(!Access::sentOrQueued(backend, read26(0)) && !Access::sentOrQueued(backend, read26(1)),
              "00 frequency transceive does not waste slots queueing 26 mode reads");
        check(Access::interactiveQuiet(backend) && Access::trailingTimerActive(backend),
              "00 transceive pauses background Control polls and arms trailing confirmation");

        // Only a broadcast newer than the identifying read can catch MAIN up.
        {
            IcomCivBackend probe;
            Access::prepare(probe, model);
            Access::inject(probe, freq25(0, 3'573'000));
            Access::clearCommands(probe);
            Access::injectBroadcast(probe, trx00(3'573'100));
            Access::injectBroadcast(probe, trx00(3'573'200));
            Access::inject(probe, freq25(0, 3'573'100));
            check(Access::mainFrequency(probe) == 3'573'200,
                  "MAIN catches up to a broadcast received during the identifying probe");
            Access::clearCommands(probe);
            probe.setSliceFrequency(0, 3'573'100);
            Access::inject(probe, {0xfb});
            Access::nextSlot(probe);
            check(Access::inFlight(probe, read25(0)), "an app tune dispatches its confirmation read");
            Access::inject(probe, freq25(0, 3'573'100));
            check(Access::mainFrequency(probe) == 3'573'100,
                  "an app tune confirmed after the burst wins over the cached final broadcast");
        }

        // 2. Confirmed 25 locks MAIN, and subsequent 00 burst publishes each step immediately.
        Access::inject(backend, freq25(0, 3'573'100));
        Access::pump(backend);
        Access::inject(backend, freq25(1, 14'074'000));
        check(Access::lockedTransceiveReceiver(backend) == std::optional<int>{0}
                  && seenFreqHz[0].size() == 1 && seenFreqHz[0].back() == 3'573'100
                  && seenFreqHz[1].size() == 1 && seenFreqHz[1].back() == 14'074'000,
              "25 readback matching 00 locks MAIN as the active knob receiver");

        seenFreqHz[0].clear();
        seenFreqHz[1].clear();
        Access::clearCommands(backend);
        auto shortFrame = trx00(3'573'200);
        shortFrame.pop_back();
        auto longFrame = trx00(3'573'300);
        longFrame.push_back(0);
        Access::injectBroadcast(backend, shortFrame);
        Access::injectBroadcast(backend, longFrame);
        check(seenFreqHz[0].empty() && seenFreqHz[1].empty() && !Access::interactiveQuiet(backend),
              "wrong-width 00 payloads cannot move a locked receiver or suppress polling");

        for (std::uint64_t hz : {3'573'200ULL, 3'573'300ULL, 3'573'400ULL, 3'573'500ULL, 3'573'600ULL}) {
            Access::injectBroadcast(backend, trx00(hz));
        }
        check(seenFreqHz[0] == std::vector<std::uint64_t>{
                  3'573'200ULL, 3'573'300ULL, 3'573'400ULL, 3'573'500ULL, 3'573'600ULL}
                  && seenFreqHz[1].empty(),
              "burst of 00 frames publishes every step immediately to locked MAIN without moving SUB");

        // If the final reverse step was lost, the addressed read can match an older broadcast.
        Access::flushTransceiveTrailing(backend);
        check(Access::inFlight(backend, read25(0)), "post-burst MAIN read is on the wire");
        seenFreqHz[0].clear();
        Access::inject(backend, freq25(0, 3'573'500));
        check(seenFreqHz[0] == std::vector<std::uint64_t>{3'573'500},
              "a post-burst read matching an earlier 00 stays authoritative");
        Access::injectBroadcast(backend, trx00(3'573'600));

        // 3. A stale in-flight 25 reply does not snap the indicator backward during a burst.
        Access::clearCommands(backend);
        Access::flushTransceiveTrailing(backend); // dispatches 25 00 at gen=3.573600
        Access::injectBroadcast(backend, trx00(3'573'700)); // newer 00 moves MAIN ahead
        seenFreqHz[0].clear();
        Access::inject(backend, freq25(0, 3'573'600)); // older 25 00 arrives late
        check(seenFreqHz[0].empty(),
              "stale in-flight 25 reply matching an earlier 00 step does not pull MAIN backward");
        // Trailing confirmation dispatched after 3.573700 reconciles radio truth unconditionally.
        Access::clearCommands(backend);
        Access::flushTransceiveTrailing(backend);
        Access::inject(backend, freq25(0, 3'573'750));
        check(seenFreqHz[0].size() == 1 && seenFreqHz[0].back() == 3'573'750,
              "trailing 25 confirmation after the burst ends applies final radio-authoritative frequency");

        // 4. Same-band split safety: MAIN=14.025, SUB=14.028. Switching knob to SUB never corrupts MAIN.
        Access::clearCommands(backend);
        Access::expireTransceiveLock(backend);
        Access::inject(backend, freq25(0, 14'025'000));
        Access::inject(backend, freq25(1, 14'028'000));
        Access::injectBroadcast(backend, trx00(14'025'100));
        Access::inject(backend, freq25(0, 14'025'100));
        Access::pump(backend);
        Access::inject(backend, freq25(1, 14'028'000));
        check(Access::lockedTransceiveReceiver(backend) == std::optional<int>{0},
              "MAIN locks cleanly in same-band split");

        seenFreqHz[0].clear();
        seenFreqHz[1].clear();
        Access::clearCommands(backend);
        Access::injectBroadcast(backend, trx00(14'028'100)); // closer to SUB than MAIN
        check(seenFreqHz[0].empty() && seenFreqHz[1].empty()
                  && !Access::lockedTransceiveReceiver(backend).has_value(),
              "same-band SUB transceive closer to SUB unlocks instead of corrupting MAIN");
        Access::inject(backend, freq25(0, 14'025'100));
        Access::pump(backend);
        Access::inject(backend, freq25(1, 14'028'100));
        check(Access::lockedTransceiveReceiver(backend) == std::optional<int>{1},
              "25 01 readback locks SUB after switch");
        seenFreqHz[0].clear();
        seenFreqHz[1].clear();
        Access::injectBroadcast(backend, trx00(14'028'200));
        Access::injectBroadcast(backend, trx00(14'028'300));
        check(seenFreqHz[0].empty()
                  && seenFreqHz[1] == std::vector<std::uint64_t>{14'028'200ULL, 14'028'300ULL},
              "locked SUB publishes 00 burst directly to SUB without touching MAIN");

        // 5. Large frequency jump (>200 kHz) unlocks, and trailing read never drops final position.
        seenFreqHz[0].clear();
        seenFreqHz[1].clear();
        Access::clearCommands(backend);
        Access::injectBroadcast(backend, trx00(7'074'000));
        check(seenFreqHz[0].empty() && seenFreqHz[1].empty()
                  && !Access::lockedTransceiveReceiver(backend).has_value(),
              "large frequency jump (>200 kHz) unlocks instead of blindly moving locked slice");
        // The first probe is already on the wire when the last jump arrives.
        check(Access::inFlight(backend, read25(0)), "first MAIN frequency probe is in flight");
        Access::injectBroadcast(backend, trx00(7'374'000));
        check(Access::trailingTimerActive(backend),
              "throttled 00 inside the window keeps trailing confirmation armed");
        Access::flushTransceiveTrailing(backend);
        check(Access::trailingTimerActive(backend)
                  && std::ranges::count(Access::queuedAndInFlightFrames(backend), read25(0)) == 1,
              "a busy frequency probe re-arms one trailing timer without overlapping reads");
        Access::inject(backend, freq25(0, 7'074'000));
        Access::nextSlot(backend);
        Access::inject(backend, freq25(1, 14'028'300));
        Access::flushTransceiveTrailing(backend);
        Access::nextSlot(backend);
        check(Access::inFlight(backend, read25(0)) && Access::queuedOrInFlightPriority(backend, read25(1)),
              "the delayed 25 probe cannot consume MAIN or SUB trailing confirmation");
        Access::inject(backend, freq25(0, 7'374'000));
        check(!seenFreqHz[0].empty() && seenFreqHz[0].back() == 7'374'000,
              "a large jump during the first probe reconciles on the trailing read");

        // 6. Mode transceive (01) reads only 26 at Operator (never 25).
        Access::clearCommands(backend);
        Access::injectBroadcast(backend, {0x01, 0x00, 0x01});
        check(Access::queuedOrInFlightPriority(backend, read26(0)) == IcomCivScheduler::Priority::Operator
                  && Access::queuedOrInFlightPriority(backend, read26(1)) == IcomCivScheduler::Priority::Operator
                  && !Access::sentOrQueued(backend, read25(0))
                  && !Access::sentOrQueued(backend, read25(1)),
              "01 mode transceive queues only 26 mode reads at Operator priority");
        check(Access::inFlight(backend, read26(0)), "first MAIN mode probe is in flight");
        Access::injectBroadcast(backend, {0x01, 0x01, 0x01});
        Access::flushTransceiveTrailing(backend);
        check(Access::trailingTimerActive(backend)
                  && std::ranges::count(Access::queuedAndInFlightFrames(backend), read26(0)) == 1,
              "a busy mode probe re-arms one trailing timer without overlapping reads");
        Access::inject(backend, {0x26, 0, 0x00, 0x00, 0x01});
        Access::nextSlot(backend);
        Access::inject(backend, {0x26, 1, 0x01, 0x00, 0x01});
        Access::flushTransceiveTrailing(backend);
        Access::nextSlot(backend);
        check(Access::inFlight(backend, read26(0)) && Access::queuedOrInFlightPriority(backend, read26(1)),
              "the delayed 26 probe cannot consume MAIN or SUB trailing confirmation");

        // 7. 07 D2 selected band prioritizes SUB first on the next unconfirmed 00.
        Access::clearCommands(backend);
        Access::expireTransceiveLock(backend);
        Access::inject(backend, {0x07, 0xd2, 1});
        Access::injectBroadcast(backend, trx00(14'074'500));
        check(Access::inFlight(backend, read25(1)),
              "07 D2 = SUB dispatches 25 01 ahead of 25 00 on an unconfirmed 00");

        // 8. MAIN/SUB Tracking (both receivers move in the same probe epoch) unlocks direct 00.
        Access::clearCommands(backend);
        Access::expireTransceiveLock(backend);
        Access::inject(backend, {0x07, 0xd2, 0});
        Access::inject(backend, freq25(0, 7'074'000));
        Access::inject(backend, freq25(1, 14'074'000));
        Access::clearCommands(backend);
        Access::injectBroadcast(backend, trx00(7'074'100));
        Access::inject(backend, freq25(0, 7'074'100));
        Access::pump(backend);
        Access::inject(backend, freq25(1, 14'074'100));
        check(!Access::lockedTransceiveReceiver(backend).has_value(),
              "when both MAIN and SUB move on the same 00 probe (Tracking), direct-00 lock clears");

        // 9. Steady-state pollDualReceivers() retries unconfirmed mod inputs, then backs off.
        IcomCivBackend steady;
        Access::prepare(steady, model);
        Access::inject(steady, freq25(0, 3'573'000));
        Access::inject(steady, freq25(1, 14'074'000));
        Access::inject(steady, {0x26, 0, 0x00, 0x00, 0x01});
        Access::inject(steady, {0x26, 1, 0x01, 0x00, 0x01});
        Access::resetPollPhase(steady, 1); // past initial startup phase
        Access::markTransceiveRecent(steady);
        const auto& dualProf = *profileFor(*modelForId(model)).dualReceiver;
        const auto modProf = *modulationProfileFor(*modelForId(model));
        const auto readSetting = [](int item) { return cmdReadSetting(0x50, item); };
        const auto injectSetting = [&](int item, std::uint8_t value) {
            Access::inject(steady, {0x1a, 0x05, encodeBcdByte(item / 100),
                                    encodeBcdByte(item % 100), value});
        };
        // Leave DATA2 unconfirmed while confirming DATA OFF, DATA1, DATA3.
        injectSetting(modProf.dataOffInputItem, 0x00);
        injectSetting(dualProf.dataInputItems[0], 0x00);
        injectSetting(dualProf.dataInputItems[2], 0x00);
        Access::clearCommands(steady);
        Access::pollLan(steady); // phase 2 (not a 12 s boundary)
        const auto retryFrames = Access::queuedAndInFlightFrames(steady);
        check(std::ranges::find(retryFrames, readSetting(dualProf.dataInputItems[1])) != retryFrames.end()
                  && std::ranges::find(retryFrames, readSetting(modProf.dataOffInputItem)) == retryFrames.end()
                  && std::ranges::find(retryFrames, readSetting(dualProf.dataInputItems[0])) == retryFrames.end(),
              "steady-state pollDualReceivers retries unconfirmed DATA1-3 MOD inputs without waiting 12 s");

        // Confirm DATA2 too; now all four mod inputs drop to the 12 s cadence.
        injectSetting(dualProf.dataInputItems[1], 0x00);
        Access::resetPollPhase(steady, 1);
        const auto pttRead = buildFrameSub(0x50, cmd::kControl, control::kPtt);
        const auto lanRead = readSetting(dualProf.lanOutputItem);
        const auto dataOffRead = readSetting(modProf.dataOffInputItem);
        const auto data2Read = readSetting(dualProf.dataInputItems[1]);
        std::size_t totalSteadyReads = 0;
        int freqPollTicks = 0;
        int pttPollTicks = 0;
        int lanPollTicks = 0;
        int modPollTicks = 0;
        for (int tick = 0; tick < 12; ++tick) {
            Access::clearCommands(steady);
            Access::pollLan(steady);
            const auto frames = Access::queuedAndInFlightFrames(steady);
            totalSteadyReads += frames.size();
            if (std::ranges::find(frames, read25(0)) != frames.end()) { ++freqPollTicks; }
            if (std::ranges::find(frames, pttRead) != frames.end()) { ++pttPollTicks; }
            if (std::ranges::find(frames, lanRead) != frames.end()) { ++lanPollTicks; }
            if (std::ranges::find(frames, dataOffRead) != frames.end()
                || std::ranges::find(frames, data2Read) != frames.end()) { ++modPollTicks; }
        }
        check(pttPollTicks == 0,
              "steady-state pollDualReceivers does not duplicate onMeterTick's 1C 00 PTT poll");
        check(freqPollTicks == 1,
              "steady-state pollDualReceivers backs off 25 frequency polls to 12 s while transceive is active");
        check(lanPollTicks == 1 && modPollTicks == 1,
              "steady-state pollDualReceivers polls confirmed LAN AF/IF and MOD inputs once per 12 s");
        check(totalSteadyReads <= 12 * 10,
              "steady-state pollDualReceivers averages <= 10 reads/sec, leaving ample headroom under 40 cmd/s");
    }
    return failures ? 1 : 0;
}
