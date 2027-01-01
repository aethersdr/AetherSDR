// Socket-free tests for automatic networked Icom modulation input routing (#7658, #6474).
// Uses an unstarted IcomSession; outbound frames are read from the backend trace
// and inbound CI-V replies enter onCivFrame directly.

#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include "core/AppSettings.h"
#include "core/NetworkModulationSettings.h"
#include "core/RadioSettingsScope.h"
#include "core/Resampler.h"
#include "core/backends/ConnectionSession.h"
#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/icom/IcomModels.h"
#include "core/backends/icom/IcomProtocol.h"
#include "core/backends/icom/IcomSession.h"
#include "core/backends/icom/IcomStream.h"

#include <QCoreApplication>
#include <QEvent>
#include <QMetaObject>
#include <QPointer>
#include <QSignalSpy>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::icom;

namespace AetherSDR::icom {

struct IcomStreamTestAccess {
    static IcomStream* serial(QObject* parent)
    {
        auto* stream = new IcomStream(parent);
        stream->m_ready = true;
        stream->m_testWriter = [](std::span<const std::uint8_t>) {};
        return stream;
    }

    static bool replayed(IcomStream& stream, quint16 sequence)
    {
        bool delivered = false;
        stream.m_testWriter = [&delivered](std::span<const std::uint8_t> packet) {
            delivered |= !serialPayload(packet).empty();
        };
        stream.handleRetransmitRequest(buildRetransmitRequest(0, 0, sequence));
        stream.m_testWriter = [](std::span<const std::uint8_t>) {};
        return delivered;
    }

    static quint16 lastSequence(const IcomStream& stream)
    {
        return static_cast<quint16>(stream.m_txSeq - 1);
    }
};

struct IcomCivBackendTestAccess {
    static void prepare(IcomCivBackend& b, std::string_view modelName,
                        std::uint8_t address = 0)
    {
        const IcomModel* m = modelName.empty() ? &unknownModel() : modelForName(modelName);
        b.m_model = m ? m : &unknownModel();
        b.m_session = std::make_unique<IcomSession>();
        const std::uint8_t civ = address ? address : b.m_model->civAddress;
        b.m_session->setCivAddress(civ);
        b.m_session->m_connected = true;
        b.m_session->m_linkHealthy = true;
        b.m_session->m_serial = IcomStreamTestAccess::serial(b.m_session.get());
        b.m_connected = true;
        b.m_civReported = civ;
        b.m_civModelId = b.m_model->civAddress;
        b.m_sessionGeneration = 1;
        b.resetModInputSessionState();
        b.m_pcAudioEnabled.reset();
        b.m_civTrace.clear();
        (void)b.m_civScheduler.reset();
        if (b.hasDualReceivers()) {
            b.m_dualInitialized = true;
            b.m_receivers = {};
            b.m_dualSplit.reset();
            b.m_dualTxReceiver = 0;
        }
    }

    static void deliver(IcomCivBackend& b, CivFrame f)
    {
        if (f.from == 0 && b.m_session) {
            f.from = b.m_session->civAddress();
        }
        if (f.to == 0) {
            f.to = kControllerAddress;
        }
        b.onCivFrame(f, b.m_sessionGeneration);
    }

    static IcomStream& serial(IcomCivBackend& b)
    {
        return *b.m_session->m_serial;
    }

    static QPointer<IcomSession> session(const IcomCivBackend& b)
    {
        return b.m_session.get();
    }

    static bool awaitingRead(const IcomCivBackend& b, int item)
    {
        return b.m_civScheduler.awaitingRead(settingKey(b, item));
    }

    static bool awaitingIdle(const IcomCivBackend& b)
    {
        return b.m_civScheduler.awaitingRead("ptt");
    }

    static bool queuedSetter(const IcomCivBackend& b, int item)
    {
        const std::string key = settingKey(b, item);
        return std::ranges::any_of(b.m_civScheduler.m_queue, [&](const auto& entry) {
            return entry.request.isWrite && entry.request.key == key;
        });
    }

    static void expireTransaction(IcomCivBackend& b)
    {
        b.pumpCiv(b.m_civScheduler.stats().lastDispatchMs + b.m_civScheduler.readTimeoutMs() + 1);
    }

    static bool ignoredLateTuning(IcomCivBackend& b)
    {
        CivFrame frequency;
        frequency.from = b.m_session->civAddress();
        frequency.to = kBroadcastAddress;
        frequency.cmd = cmd::kSetFreqTrx;
        frequency.data = encodeFreq(14'200'000, b.m_model->freqBytes);
        b.onCivFrame(frequency, b.m_sessionGeneration);
        const auto followUp = buildFrameSub(frequency.from, 0x25, 0);
        const std::string key = b.semanticKey(followUp);
        b.queueRead(followUp, key, IcomCivScheduler::Priority::Operator);
        return b.m_lastTransceiveAtMs < 0 && !b.m_civScheduler.hasQueuedOrInFlight(key);
    }

    static void deferWithPttIntent(IcomCivBackend& b)
    {
        b.m_pendingPttIntent = true;
        pumpNext(b);
    }

    static void expireIdleReadback(IcomCivBackend& b)
    {
        b.pumpCiv(b.nowMs() + IcomCivBackend::kModIdleFreshMs);
    }

    static bool rejectedAtWorker(IcomCivBackend& b)
    {
        auto& session = *b.m_session;
        const auto before = session.m_serialSendSeq;
        session.sendCiv(cmdWriteSetting(session.civAddress(), 115, 0x05), {}, [] { return false; });
        return before == session.m_serialSendSeq;
    }

    static void deliverOk(IcomCivBackend& b)
    {
        CivFrame ok;
        ok.cmd = kCivOk;
        deliver(b, ok);
        pumpNext(b);
    }

    static void deliverNg(IcomCivBackend& b)
    {
        CivFrame ng;
        ng.cmd = kCivNg;
        deliver(b, ng);
        pumpNext(b);
    }

    static void pumpNext(IcomCivBackend& b)
    {
        const qint64 next = std::max<qint64>(b.nowMs(),
                                             b.m_civScheduler.stats().lastDispatchMs
                                                 + IcomCivScheduler::kSlotMs);
        b.pumpCiv(next);
    }

    static std::string inFlightKey(const IcomCivBackend& b)
    {
        return b.m_civScheduler.stats().inFlightKey;
    }

    static bool schedulerIdle(const IcomCivBackend& b)
    {
        return b.m_civScheduler.idle();
    }

    static std::string settingKey(const IcomCivBackend& b, int item)
    {
        const std::uint8_t addr = b.m_session ? b.m_session->civAddress() : 0xA4;
        return b.semanticKey(cmdReadSetting(addr, item));
    }

    static std::vector<CivFrame> issued(const IcomCivBackend& b)
    {
        std::vector<CivFrame> out;
        for (const auto& entry : b.m_civTrace) {
            if (!entry.outbound) {
                continue;
            }
            const QByteArray bytes = QByteArray::fromHex(entry.hex.toLatin1());
            std::vector<std::uint8_t> raw(bytes.begin(), bytes.end());
            if (const auto parsed = parseFrame(raw)) {
                out.push_back(*parsed);
            }
        }
        return out;
    }

    static void forget(IcomCivBackend& b)
    {
        b.m_civTrace.clear();
    }

    static bool hasOwnedRestore(const IcomCivBackend& b)
    {
        return b.hasOwnedModInputsToRestore();
    }

    static void setDataMode(IcomCivBackend& b, bool data)
    {
        b.m_dataMode = data;
        b.checkModInput();
    }

    static void allowStandby(IcomCivBackend& b)
    {
        b.m_session->m_authOk = b.m_session->m_haveRadioId = b.m_session->m_streamGranted = true;
        b.m_session->m_advertisedCivAddress = b.m_civReported;
        b.m_session->m_control = IcomStreamTestAccess::serial(b.m_session.get());
    }

    static void simulateLinkDrop(IcomCivBackend& b)
    {
        b.onSessionDisconnected(QStringLiteral("transport lost"));
    }

    static bool restoring(const IcomCivBackend& b) { return b.m_modRestoring; }

    static bool restoreConfirmed(IcomCivBackend& b)
    {
        return b.restoreModInputsConfirmed();
    }
};

} // namespace AetherSDR::icom

namespace {

using Access = IcomCivBackendTestAccess;

int g_failures = 0;

void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

CivFrame settingReply(int item, std::uint8_t value)
{
    CivFrame f;
    f.cmd = cmd::kSetting;
    f.hasSub = true;
    f.sub = settingSub::kMenu;
    f.data = {encodeBcdByte(item / 100), encodeBcdByte(item % 100), value};
    return f;
}

CivFrame pttReply(bool keyed)
{
    CivFrame f;
    f.cmd = cmd::kControl;
    f.hasSub = true;
    f.sub = control::kPtt;
    f.data = {static_cast<std::uint8_t>(keyed ? 1 : 0)};
    return f;
}

std::vector<int> settingWritesTo(const std::vector<CivFrame>& frames, int item)
{
    std::vector<int> values;
    for (const CivFrame& f : frames) {
        if (f.cmd == cmd::kSetting && f.hasSub && f.sub == settingSub::kMenu
            && f.data.size() == 3
            && decodeBcdByte(f.data[0]) * 100 + decodeBcdByte(f.data[1]) == item) {
            values.push_back(f.data[2]);
        }
    }
    return values;
}

bool hasSettingRead(const std::vector<CivFrame>& frames, int item)
{
    return std::ranges::any_of(frames, [item](const CivFrame& f) {
        return f.cmd == cmd::kSetting && f.hasSub && f.sub == settingSub::kMenu
            && f.data.size() == 2
            && decodeBcdByte(f.data[0]) * 100 + decodeBcdByte(f.data[1]) == item;
    });
}

bool hasKeyOnWrite(const std::vector<CivFrame>& frames)
{
    return std::ranges::any_of(frames, [](const CivFrame& f) {
        return f.cmd == cmd::kControl && f.hasSub && f.sub == control::kPtt
            && f.data == std::vector<std::uint8_t>{0x01};
    });
}

// Drain queued CI-V transactions cleanly, answering unrelated reads (such as
// extended-FM XFC/TX-freq reads or dual-receiver passband reads) with FA/timeout
// and answering each expected 1A 05 write with FB and its readback with value.
void acknowledgeAndConfirmWrites(IcomCivBackend& backend,
                                 const std::vector<std::pair<int, std::uint8_t>>& steps)
{
    for (const auto& [item, readbackValue] : steps) {
        const std::string targetKey = Access::settingKey(backend, item);
        for (int guard = 0; guard < 16 && !Access::schedulerIdle(backend); ++guard) {
            if (Access::inFlightKey(backend) == targetKey) {
                break;
            }
            if (Access::inFlightKey(backend).empty()) {
                Access::pumpNext(backend);
                continue;
            }
            Access::deliverOk(backend);
        }
        if (Access::inFlightKey(backend) == targetKey) {
            Access::deliverOk(backend);
        }
        for (int guard = 0; guard < 16 && !Access::schedulerIdle(backend); ++guard) {
            if (Access::inFlightKey(backend) == targetKey) {
                break;
            }
            if (Access::inFlightKey(backend).empty()) {
                Access::pumpNext(backend);
                continue;
            }
            Access::deliverOk(backend);
        }
        if (Access::inFlightKey(backend) == targetKey) {
            Access::deliver(backend, settingReply(item, readbackValue));
            Access::pumpNext(backend);
        }
    }
}

void answerRestoreInterlock(IcomCivBackend& backend, bool keyed = false)
{
    const auto frames = Access::issued(backend);
    check(std::ranges::any_of(frames, [](const CivFrame& f) {
        return f.cmd == cmd::kCwMessage && f.data == std::vector<std::uint8_t>{0xff};
    }), "disconnect clears queued CW before waiting for PTT");
    check(std::ranges::any_of(frames, [](const CivFrame& f) {
        return f.cmd == cmd::kControl && f.sub == control::kPtt
            && f.data == std::vector<std::uint8_t>{0x00};
    }), "disconnect sends unkey even if the last PTT poll was idle");
    Access::deliverOk(backend);
    check(Access::awaitingIdle(backend), "the restore waits for fresh PTT readback");
    Access::deliver(backend, pttReply(keyed));
    Access::pumpNext(backend);
}

void answerSourceCheck(IcomCivBackend& backend, int item, std::uint8_t source)
{
    check(Access::awaitingRead(backend, item),
          "the radio is asked for the current source before restoration");
    Access::deliver(backend, settingReply(item, source));
    Access::pumpNext(backend);
}

void answerRestorePtt(IcomCivBackend& backend, int item, bool keyed = false)
{
    check(Access::awaitingIdle(backend), "restore polls PTT again after reading the source");
    check(!Access::queuedSetter(backend, item),
          "the previous idle reply cannot authorize this restore");
    Access::deliver(backend, pttReply(keyed));
    Access::pumpNext(backend);
    if (!keyed) {
        check(Access::inFlightKey(backend) == Access::settingKey(backend, item)
                  && !Access::awaitingRead(backend, item),
              "a confirmed idle reply is followed immediately by the expected setter");
    }
}

void restoreInput(IcomCivBackend& backend, int item, std::uint8_t network, std::uint8_t original)
{
    answerSourceCheck(backend, item, network);
    answerRestorePtt(backend, item);
    acknowledgeAndConfirmWrites(backend, {{item, original}});
}

// Respond when the backend actually polls again. The bounded restore loop
// supplies the timeout if the expected poll never arrives.
template<class Callback>
void onIdleRepoll(IcomCivBackend& backend, Callback reply)
{
    auto* poll = new QTimer(&backend);
    QObject::connect(poll, &QTimer::timeout, &backend, [&backend, poll, reply] {
        if (Access::awaitingIdle(backend)) {
            poll->stop();
            Access::deliver(backend, pttReply(false));
            Access::pumpNext(backend);
            reply();
        }
    });
    poll->start(5);
}

void testIdleConnectSwitchesAndRestoresSingleReceiver()
{
    struct ModelCase {
        const char* name;
        int dataOffItem;
        int dataItem;
        std::uint8_t netValue;
        std::uint8_t origOff;
        std::uint8_t origData;
        const char* netLabel;
    };
    const std::vector<ModelCase> cases{
        {"IC-705", 118, 119, 0x03, 0x01, 0x00, "WLAN"},
        {"IC-7300MK2", 84, 85, 0x05, 0x00, 0x02, "LAN"},
        {"IC-9700", 115, 116, 0x05, 0x02, 0x01, "LAN"},
    };

    for (const ModelCase& tc : cases) {
        IcomCivBackend backend;
        Access::prepare(backend, tc.name);
        const RadioCapabilities caps = backend.capabilities();
        check(caps.networkModulationRouting.has_value()
                  && caps.networkModulationRouting->networkSourceLabel
                         == QString::fromLatin1(tc.netLabel),
              "supported single-receiver model declares networkModulationRouting");

        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, settingReply(tc.dataOffItem, tc.origOff));
        Access::deliver(backend, settingReply(tc.dataItem, tc.origData));
        check(settingWritesTo(Access::issued(backend), tc.dataOffItem).empty()
                  && settingWritesTo(Access::issued(backend), tc.dataItem).empty(),
              "no modulation writes before transmitter idle is confirmed");

        Access::deliver(backend, pttReply(true));
        check(settingWritesTo(Access::issued(backend), tc.dataOffItem).empty()
                  && settingWritesTo(Access::issued(backend), tc.dataItem).empty(),
              "no modulation writes while transmitter is keyed");

        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend,
                                    {{tc.dataOffItem, tc.netValue},
                                     {tc.dataItem, tc.netValue}});
        const auto setupFrames = Access::issued(backend);
        check(settingWritesTo(setupFrames, tc.dataOffItem) == std::vector<int>{tc.netValue},
              "idle connect switches DATA OFF MOD to network source");
        check(settingWritesTo(setupFrames, tc.dataItem) == std::vector<int>{tc.netValue},
              "idle connect switches DATA MOD to network source");
        check(hasSettingRead(setupFrames, tc.dataOffItem)
                  && hasSettingRead(setupFrames, tc.dataItem),
              "each modulation write is confirmed by readback");
        check(!hasKeyOnWrite(setupFrames), "setup never keys the radio");
        check(Access::hasOwnedRestore(backend), "confirmed writes are owned for restore");

        Access::forget(backend);
        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        // Simulate radio replying keyed once, then idle, then confirming both restores.
        QTimer::singleShot(0, &backend, [&backend] { answerRestoreInterlock(backend, true); });
        onIdleRepoll(backend, [&backend, tc] {
            restoreInput(backend, tc.dataOffItem, tc.netValue, tc.origOff);
            restoreInput(backend, tc.dataItem, tc.netValue, tc.origData);
        });
        const bool restored = Access::restoreConfirmed(backend);
        const auto restoreFrames = Access::issued(backend);
        check(restored, "orderly disconnect restores owned modulation inputs with readback");
        check(settingWritesTo(restoreFrames, tc.dataOffItem) == std::vector<int>{tc.origOff},
              "disconnect restores original DATA OFF MOD");
        check(settingWritesTo(restoreFrames, tc.dataItem) == std::vector<int>{tc.origData},
              "disconnect restores original DATA MOD");
        check(!hasKeyOnWrite(restoreFrames), "restore never keys the radio");
        check(warnings.isEmpty(), "confirmed restore emits no warning");
        check(!Access::hasOwnedRestore(backend), "ownership clears after restore");
        backend.disconnectRadio();
    }
}

void testAlreadyOnNetworkSourceDoesNothing()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(118, 0x03));
    Access::deliver(backend, settingReply(119, 0x03));
    Access::deliver(backend, pttReply(false));

    const auto frames = Access::issued(backend);
    check(settingWritesTo(frames, 118).empty() && settingWritesTo(frames, 119).empty(),
          "inputs already on WLAN receive no writes");
    check(!Access::hasOwnedRestore(backend),
          "inputs already on WLAN are not owned or restored at disconnect");
    backend.disconnectRadio();
}

void queueIc9700Inputs(IcomCivBackend& backend)
{
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(115, 0x00));
    Access::deliver(backend, settingReply(116, 0x03));
    Access::deliver(backend, pttReply(false));
    Access::pumpNext(backend);
    const auto frames = Access::issued(backend);
    check(settingWritesTo(frames, 115) == std::vector<int>{0x05}
              && settingWritesTo(frames, 116).empty(),
          "voice setup is in flight with DATA setup waiting");
}

void testQueuedSetupAndReplay()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    IcomStream& serial = Access::serial(backend);
    check(Access::rejectedAtWorker(backend), "revoked worker handoff consumes no serial sequence");
    queueIc9700Inputs(backend);
    const quint16 voice = IcomStreamTestAccess::lastSequence(serial);
    check(IcomStreamTestAccess::replayed(serial, voice),
          "the idle in-flight setter permits a transport retry");
    Access::deliver(backend, pttReply(true));
    check(!IcomStreamTestAccess::replayed(serial, voice),
          "a keyed report revokes transport replay of the in-flight setter");
    Access::deliverOk(backend);
    check(settingWritesTo(Access::issued(backend), 116).empty(),
          "DATA setup does not leave the queue while keyed");
    Access::deliver(backend, pttReply(false));
    check(!IcomStreamTestAccess::replayed(serial, voice),
          "a later idle report does not reopen the old replay permit");
    acknowledgeAndConfirmWrites(backend, {{116, 0x05}});
    check(settingWritesTo(Access::issued(backend), 116) == std::vector<int>{0x05},
          "the deferred DATA setup runs once on return to idle");
    check(!hasKeyOnWrite(Access::issued(backend)), "automatic routing never keys the radio");
}

void testQueuedSetupOptOutAndOperatorChange()
{
    for (bool optOut : {true, false}) {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-9700");
        queueIc9700Inputs(backend);
        if (optOut) {
            backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.auto_mod_input"), 0, false);
        } else {
            Access::deliver(backend, settingReply(116, 0x01));
        }
        acknowledgeAndConfirmWrites(backend, {{115, 0x05}});
        Access::deliver(backend, pttReply(false));
        Access::pumpNext(backend);
        const auto frames = Access::issued(backend);
        check(settingWritesTo(frames, 116).empty() && !hasSettingRead(frames, 116),
              "an opt-out or changed source cancels the unsent setter and its confirmation");
        check(Access::hasOwnedRestore(backend),
              "already dispatched voice setup retains its restore obligation");
        Access::deliver(backend, settingReply(115, 0x01));
        check(!Access::hasOwnedRestore(backend),
              "no restore obligation remains for a cancelled setter");
    }
}

void testIdleEvidenceAtDispatch()
{
    for (bool pendingIntent : {false, true}) {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-9700");
        queueIc9700Inputs(backend);
        check(Access::queuedSetter(backend, 116), "DATA setter is queued before loss of idle");
        if (pendingIntent) {
            Access::deferWithPttIntent(backend);
        } else {
            Access::expireIdleReadback(backend);
        }
        acknowledgeAndConfirmWrites(backend, {{115, 0x05}});
        check(settingWritesTo(Access::issued(backend), 116).empty(),
              "pending PTT intent or expired idle evidence blocks the DATA setter");
    }
}

void testCwTextRevokesIdle()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    queueIc9700Inputs(backend);
    IcomStream& serial = Access::serial(backend);
    const quint16 voice = IcomStreamTestAccess::lastSequence(serial);
    check(Access::queuedSetter(backend, 116), "DATA setter waits behind the voice setup");
    TxTestAuthority authority;
    check(backend.sendCwText(QStringLiteral("E"), authority.operation).isEmpty(),
          "CW text enters the socket-free scheduler before keyed readback");
    check(!Access::queuedSetter(backend, 116), "CW text cancels the queued automatic DATA setter");
    check(!IcomStreamTestAccess::replayed(serial, voice), "CW text also revokes setup replay");
    Access::deliverOk(backend);
    check(Access::inFlightKey(backend) == "cw.message", "the CW request takes the next slot");
    Access::deliverOk(backend);
    Access::deliver(backend, settingReply(115, 0x05));
    Access::pumpNext(backend);
    check(settingWritesTo(Access::issued(backend), 116).empty(),
          "the old idle report cannot admit setup after CW text");
    Access::deliver(backend, pttReply(false));
    acknowledgeAndConfirmWrites(backend, {{116, 0x05}});
    check(settingWritesTo(Access::issued(backend), 116) == std::vector<int>{0x05},
          "setup waits for a new idle report after CW text");
}

void testTunerStartRevokesIdle()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(118, 0x01));
    Access::deliver(backend, settingReply(119, 0x00));
    Access::deliver(backend, pttReply(false));
    IcomStream& serial = Access::serial(backend);
    const quint16 voice = IcomStreamTestAccess::lastSequence(serial);
    check(Access::queuedSetter(backend, 119), "DATA setter waits behind the voice setup");
    TxTestAuthority authority;
    backend.setAtu(false, authority.operation, {});
    check(Access::queuedSetter(backend, 119), "taking the tuner out of line keeps the queued setup");
    backend.setAtu(true, authority.operation, {});
    check(!Access::queuedSetter(backend, 119), "starting the tuner cancels the queued DATA setter");
    check(!IcomStreamTestAccess::replayed(serial, voice), "starting the tuner revokes setup replay");
    Access::deliver(backend, pttReply(false));
    check(!Access::queuedSetter(backend, 119), "a receive report sent before the start admits no setup");
}

void testLinkLossDuringRestoreDefersReconnect()
{
    for (const bool standby : {false, true}) {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-9700");
        queueIc9700Inputs(backend);
        acknowledgeAndConfirmWrites(backend, {{115, 0x05}, {116, 0x05}});
        QSignalSpy disconnects(&backend, &IRadioBackend::disconnected);
        QSignalSpy errors(&backend, &IRadioBackend::connectionError);
        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        QSignalSpy statuses(&backend, &IRadioBackend::disconnectStatus);
        if (standby) { Access::allowStandby(backend); }
        bool restoringAtDisconnect = true;
        bool reconnectReachedValidation = false;
        bool noErrorFirst = false;
        QObject::connect(&backend, &IRadioBackend::disconnected, &backend, [&] {
            restoringAtDisconnect = Access::restoring(backend);
            // An empty host stops past the restore guard, before any socket.
            const qsizetype before = errors.count();
            backend.connectRadio(RadioConnectRequest{});
            noErrorFirst = before == 0;
            reconnectReachedValidation = errors.count() == before + 1
                && errors.last().first().toString().contains(QStringLiteral("empty Icom host"));
        });
        bool quietInsideLoop = false;
        QTimer::singleShot(0, &backend, [&] {
            check(Access::restoring(backend), "the link drops inside the restore loop");
            Access::simulateLinkDrop(backend);
            quietInsideLoop = disconnects.isEmpty() && Access::restoring(backend);
        });
        RadioDisconnectRequest request;
        request.requestStandby = standby;
        backend.disconnectRadio(request);
        check(quietInsideLoop, "a link loss is not announced while the restore is on the stack");
        check(disconnects.count() == 1 && !restoringAtDisconnect,
              "the disconnect is announced once, after the restore unwinds");
        check(reconnectReachedValidation, "a reconnect from that announcement is accepted");
        check(noErrorFirst && errors.count() == 1,
              "a link lost during a requested disconnect raises no connection error");
        const QString status = statuses.isEmpty() ? QString() : statuses.last().first().toString();
        check(!warnings.isEmpty() && status.contains(QStringLiteral("may remain on")),
              "the last disconnect message names the unrestored inputs");
        check(status.contains(QStringLiteral("standby skipped because the radio link was lost")) == standby,
              "only a standby request reports standby");
        check(!Access::restoring(backend), "no restore state is left behind");
    }
}

void testWorkerDropsSetup()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    IcomStream& serial = Access::serial(backend);
    const quint16 before = IcomStreamTestAccess::lastSequence(serial);
    const QPointer<IcomSession> session = Access::session(backend);
    QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
    // Delay the worker event loop until the keyed report has revoked the handoff.
    QThread worker;
    session->moveToThread(&worker);
    Access::deliver(backend, settingReply(116, 0x03));
    Access::deliver(backend, pttReply(false));
    Access::pumpNext(backend);
    check(Access::inFlightKey(backend) == Access::settingKey(backend, 116),
          "DATA setup left the scheduler before the worker was ready");
    Access::deliver(backend, pttReply(true));
    worker.start();
    QMetaObject::invokeMethod(session, [session, owner = backend.thread()] {
        session->moveToThread(owner);
    }, Qt::BlockingQueuedConnection);
    worker.quit();
    worker.wait();
    check(IcomStreamTestAccess::lastSequence(serial) == before, "the revoked setter never left the worker");
    check(!Access::hasOwnedRestore(backend), "an unsent worker handoff owns no input");
    Access::expireTransaction(backend);
    Access::deliver(backend, pttReply(false));
    Access::pumpNext(backend);
    // A keyed report can also queue a read of the transmit frequency.
    if (Access::inFlightKey(backend) != Access::settingKey(backend, 116)) {
        Access::deliverOk(backend);
    }
    Access::deliver(backend, settingReply(116, 0x03));
    check(warnings.isEmpty(), "the unchanged source after a dropped setter is not a mismatch");
    acknowledgeAndConfirmWrites(backend, {{116, 0x05}});
    check(settingWritesTo(Access::issued(backend), 116) == std::vector<int>({0x05, 0x05})
              && Access::hasOwnedRestore(backend),
          "a cancelled worker handoff can be retried and confirmed on fresh idle");
}

void testOnlyIdentifiedRadioSuppliesEvidence()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    CivFrame foreignSource = settingReply(115, 0x00);
    foreignSource.from = 0xa4;
    Access::deliver(backend, foreignSource);
    Access::deliver(backend, settingReply(116, 0x03));
    CivFrame foreignPtt = pttReply(false);
    foreignPtt.from = 0xa4;
    Access::deliver(backend, foreignPtt);
    check(Access::issued(backend).empty(), "a different device cannot authorize setup");
    Access::deliver(backend, pttReply(false));
    acknowledgeAndConfirmWrites(backend, {{116, 0x05}});
    const auto frames = Access::issued(backend);
    check(settingWritesTo(frames, 115).empty()
              && settingWritesTo(frames, 116) == std::vector<int>{0x05},
          "a different device cannot establish the current voice input");
}

void testPcAudioRelatchesOperatorChoice()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(118, 0x01));
    Access::deliver(backend, pttReply(false));
    acknowledgeAndConfirmWrites(backend, {{118, 0x03}});
    Access::deliver(backend, settingReply(118, 0x00));
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, true);
    acknowledgeAndConfirmWrites(backend, {{118, 0x03}});
    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, false);
    acknowledgeAndConfirmWrites(backend, {{118, 0x00}});
    check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x00},
          "after a front-panel change a new PC Audio click latches MIC instead of stale USB");
}

void testEarlyDisconnectOnlyRestoresDispatchedSetup()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    queueIc9700Inputs(backend);
    Access::forget(backend);
    QTimer::singleShot(0, &backend, [&backend] {
        answerRestoreInterlock(backend);
        restoreInput(backend, 115, 0x05, 0x00);
    });
    check(Access::restoreConfirmed(backend), "early disconnect confirms the actual voice change");
    const auto frames = Access::issued(backend);
    check(settingWritesTo(frames, 115) == std::vector<int>{0x00}
              && settingWritesTo(frames, 116).empty() && !hasSettingRead(frames, 116),
          "the unsent DATA change is never a restore target");
}

void testOperatorChangeDuringRestore()
{
    enum class Change { WaitingForIdle, OnSourceRead, BeforeSetter };
    for (Change phase : {Change::WaitingForIdle, Change::OnSourceRead, Change::BeforeSetter}) {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-9700");
        queueIc9700Inputs(backend);
        acknowledgeAndConfirmWrites(backend, {{115, 0x05}, {116, 0x05}});
        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        QSignalSpy status(&backend, &IRadioBackend::disconnectStatus);
        Access::forget(backend);
        QTimer::singleShot(0, &backend, [&backend, phase] {
            RadioDisconnectRequest request;
            request.requestStandby = true;
            backend.disconnectRadio(request);
            TxTestAuthority authority;
            check(!backend.sendCwText(QStringLiteral("E"), authority.operation).isEmpty(),
                  "the nested restore loop does not admit new CW text after the abort");
            if (phase == Change::WaitingForIdle) {
                Access::deliver(backend, settingReply(116, 0x01));
            }
            answerRestoreInterlock(backend);
            if (phase == Change::BeforeSetter) {
                Access::deliver(backend, settingReply(116, 0x05));
                check(Access::awaitingRead(backend, 115), "a DATA reply cannot complete a voice read");
            }
            restoreInput(backend, 115, 0x05, 0x00);
            if (phase == Change::OnSourceRead) {
                answerSourceCheck(backend, 116, 0x01);
            } else if (phase == Change::BeforeSetter) {
                answerSourceCheck(backend, 116, 0x05);
                Access::deliver(backend, settingReply(116, 0x01));
                Access::deliver(backend, pttReply(false));
                Access::pumpNext(backend);
            }
        });
        check(Access::restoreConfirmed(backend), "restore releases externally changed sources");
        const auto frames = Access::issued(backend);
        check(settingWritesTo(frames, 115) == std::vector<int>{0x00}
                  && settingWritesTo(frames, 116).empty(),
              "an ACC change before or after the fresh source read survives disconnect");
        check(warnings.isEmpty() && status.isEmpty(),
              "a nested standby cannot disturb restoration, and relinquishing is silent");
    }
}

void testRestoreLosesIdle()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    IcomStream& serial = Access::serial(backend);
    queueIc9700Inputs(backend);
    acknowledgeAndConfirmWrites(backend, {{115, 0x05}, {116, 0x05}});
    Access::forget(backend);
    QTimer::singleShot(0, &backend, [&backend, &serial] {
        answerRestoreInterlock(backend);
        answerSourceCheck(backend, 115, 0x05);
        answerRestorePtt(backend, 115);
        const quint16 voice = IcomStreamTestAccess::lastSequence(serial);
        check(IcomStreamTestAccess::replayed(serial, voice), "an idle in-flight restore can replay");
        Access::deliver(backend, pttReply(true));
        check(!IcomStreamTestAccess::replayed(serial, voice), "a keyed report revokes restore replay");
        acknowledgeAndConfirmWrites(backend, {{115, 0x00}});
        check(settingWritesTo(Access::issued(backend), 116).empty(),
              "a keyed report prevents dispatch of the second restore setter");
        Access::deliver(backend, pttReply(false));
        Access::pumpNext(backend);
        check(Access::schedulerIdle(backend), "an unsolicited idle frame cannot authorize restore");
    });
    onIdleRepoll(backend, [&backend] {
        restoreInput(backend, 116, 0x05, 0x03);
    });
    check(Access::restoreConfirmed(backend), "an idle poll and source recheck permit a deferred restore");
    const auto frames = Access::issued(backend);
    check(settingWritesTo(frames, 115) == std::vector<int>{0x00}
              && settingWritesTo(frames, 116) == std::vector<int>{0x03}
              && !hasKeyOnWrite(frames), "each owned input is restored once without keying");
}

void testFrontPanelKeysBeforeSecondRestore()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-9700");
    queueIc9700Inputs(backend);
    acknowledgeAndConfirmWrites(backend, {{115, 0x05}, {116, 0x05}});
    Access::forget(backend);
    QTimer::singleShot(0, &backend, [&backend] {
        answerRestoreInterlock(backend);
        restoreInput(backend, 115, 0x05, 0x00);
        answerSourceCheck(backend, 116, 0x05);
        answerRestorePtt(backend, 116, true);
        check(settingWritesTo(Access::issued(backend), 116).empty(),
              "the second input is not restored under front-panel PTT");
    });
    onIdleRepoll(backend, [&backend] {
        restoreInput(backend, 116, 0x05, 0x03);
    });
    check(Access::restoreConfirmed(backend), "after PTT drops the backend rechecks the source and idle");
    check(settingWritesTo(Access::issued(backend), 116) == std::vector<int>{0x03},
          "DATA is restored once after the fresh check");
}

void testUnconfirmedSourceSkipsOnlyThatRestore()
{
    for (bool timeout : {false, true}) {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-9700");
        queueIc9700Inputs(backend);
        acknowledgeAndConfirmWrites(backend, {{115, 0x05}, {116, 0x05}});
        Access::forget(backend);
        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        QTimer::singleShot(0, &backend, [&backend, timeout] {
            answerRestoreInterlock(backend);
            check(Access::awaitingRead(backend, 115), "the first restore is checking the voice input");
            if (timeout) {
                Access::expireTransaction(backend);
                Access::pumpNext(backend);
            } else {
                Access::deliverNg(backend);
            }
            restoreInput(backend, 116, 0x05, 0x03);
        });
        check(!Access::restoreConfirmed(backend) && !warnings.isEmpty(),
              "a refused or unanswered source check warns of incomplete restoration");
        const auto frames = Access::issued(backend);
        check(settingWritesTo(frames, 115).empty() && settingWritesTo(frames, 116) == std::vector<int>{0x03},
              "an unverified voice source stays untouched while DATA is restored");
    }
}

void testPerRadioOptOutAndManualPcAudioClick()
{
    const RadioSettingsScope scopeA(QStringLiteral("icom"), QStringLiteral("icom:192.0.2.10"));
    const RadioSettingsScope scopeB(QStringLiteral("icom"), QStringLiteral("icom:192.0.2.20"));
    check(NetworkModulationSettings::autoSelectEnabled(scopeA),
          "per-radio network modulation routing defaults on");
    check(NetworkModulationSettings::setAutoSelectEnabled(scopeA, false),
          "per-radio opt-out persists");
    check(!NetworkModulationSettings::autoSelectEnabled(scopeA)
              && NetworkModulationSettings::autoSelectEnabled(scopeB),
          "opt-out is isolated per radio scope");

    IcomCivBackend backend;
    backend.configureSettingsScope(scopeA, {});
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(118, 0x01)); // USB
    Access::deliver(backend, settingReply(119, 0x00)); // MIC
    Access::deliver(backend, pttReply(false));

    check(settingWritesTo(Access::issued(backend), 118).empty()
              && settingWritesTo(Access::issued(backend), 119).empty(),
          "opted-out radio receives no automatic modulation writes");

    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, true);
    acknowledgeAndConfirmWrites(backend, {{118, 0x03}});
    check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x03},
          "manual PC Audio click still writes DATA OFF MOD on opted-out radio");
    check(settingWritesTo(Access::issued(backend), 119).empty(),
          "manual PC Audio click never writes DATA MOD");

    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, false);
    acknowledgeAndConfirmWrites(backend, {{118, 0x01}});
    check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x01},
          "manual PC Audio off restores latched USB input");
    check(!Access::hasOwnedRestore(backend),
          "PC Audio off clears ownership so disconnect does not write again");
    backend.disconnectRadio();

    check(NetworkModulationSettings::setAutoSelectEnabled(scopeA, true),
          "opt-out can be re-enabled");
}

void testOperatorExternalChangeRelinquishesOwnership()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(118, 0x01));
    Access::deliver(backend, settingReply(119, 0x00));
    Access::deliver(backend, pttReply(false));
    acknowledgeAndConfirmWrites(backend, {{118, 0x03}, {119, 0x03}});

    Access::forget(backend);
    // Operator changes DATA OFF MOD on the front panel to MIC (0x00).
    Access::deliver(backend, settingReply(118, 0x00));
    Access::deliver(backend, pttReply(false));
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    check(settingWritesTo(Access::issued(backend), 118).empty(),
          "external front-panel change is never automatically overwritten");

    Access::forget(backend);
    QTimer::singleShot(0, &backend, [&backend] {
        answerRestoreInterlock(backend);
        restoreInput(backend, 119, 0x03, 0x00);
    });
    check(Access::restoreConfirmed(backend),
          "disconnect restores remaining owned DATA MOD input");
    const auto restored = Access::issued(backend);
    check(settingWritesTo(restored, 118).empty(),
          "disconnect does not restore over an operator front-panel change");
    check(settingWritesTo(restored, 119) == std::vector<int>{0x00},
          "disconnect still restores DATA MOD that remained owned");
    backend.disconnectRadio();
}

void testRefusedWriteWarnsAndClearsOwnership()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(84, 0x00));
    Access::deliver(backend, settingReply(85, 0x05)); // DATA MOD already LAN
    Access::deliver(backend, pttReply(false));

    // Radio refuses the DATA OFF MOD write with FA (NG).
    Access::deliverNg(backend);
    check(!warnings.isEmpty(), "refused automatic write emits a warning");
    const QString msg = warnings.first().first().toString();
    check(msg.contains(QStringLiteral("DATA OFF MOD"))
              && msg.contains(QStringLiteral("LAN"))
              && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input"))
              && msg.contains(QStringLiteral("DATA MOD")),
          "refused write warning names affected input, source, and recovery menu for both inputs");
    check(!Access::hasOwnedRestore(backend),
          "refused write clears ownership so disconnect does not restore");
    backend.disconnectRadio();
}

void testReadbackMismatchWarnsAndClearsOwnership()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, false);
    Access::deliver(backend, settingReply(118, 0x00));
    Access::deliver(backend, settingReply(119, 0x00));
    Access::deliver(backend, pttReply(false));

    // Radio ACKs DATA MOD write but reads back MIC (0x00) instead of WLAN (0x03).
    acknowledgeAndConfirmWrites(backend, {{119, 0x00}});
    check(!warnings.isEmpty(), "readback mismatch emits a warning");
    const QString msg = warnings.first().first().toString();
    check(msg.contains(QStringLiteral("DATA MOD"))
              && msg.contains(QStringLiteral("MIC"))
              && msg.contains(QStringLiteral("WLAN"))
              && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input"))
              && msg.contains(QStringLiteral("DATA OFF MOD")),
          "readback mismatch warning names affected input, mismatch, and recovery menu");
    check(!Access::hasOwnedRestore(backend),
          "readback mismatch clears ownership so disconnect does not restore");
    backend.disconnectRadio();
}

void testReconnectStartsFreshSession()
{
    IcomCivBackend backend;
    for (int session = 0; session < 2; ++session) {
        Access::prepare(backend, "IC-705");
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, settingReply(118, 0x01));
        Access::deliver(backend, settingReply(119, 0x00));
        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend, {{118, 0x03}, {119, 0x03}});
        check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x03}
                  && settingWritesTo(Access::issued(backend), 119) == std::vector<int>{0x03},
              "each reconnect runs automatic setup fresh");

        Access::forget(backend);
        QTimer::singleShot(0, &backend, [&backend] {
            answerRestoreInterlock(backend);
            restoreInput(backend, 118, 0x03, 0x01);
            restoreInput(backend, 119, 0x03, 0x00);
        });
        check(Access::restoreConfirmed(backend), "each session restores on disconnect");
        backend.disconnectRadio();
    }
}

void testModelWithoutProfileRefused()
{
    for (const char* model : {"IC-7110", "IC-7300", "IC-905", ""}) {
        IcomCivBackend backend;
        Access::prepare(backend, model, 0x94);
        check(!backend.capabilities().networkModulationRouting.has_value(),
              "model without modulation profile does not declare networkModulationRouting");
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, pttReply(false));
        check(Access::issued(backend).empty(),
              "model without modulation profile writes nothing automatically");

        QSignalSpy errors(&backend, &IRadioBackend::extensionError);
        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 7, true);
        check(errors.count() == 1 && warnings.count() == 1,
              "model without modulation profile refuses PC Audio click");
        backend.disconnectRadio();
    }
}

void testPcAudioOffAtConnectAndSharedLatch()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, false);
    Access::deliver(backend, settingReply(118, 0x01)); // USB
    Access::deliver(backend, settingReply(119, 0x00)); // MIC
    Access::deliver(backend, pttReply(false));
    acknowledgeAndConfirmWrites(backend, {{119, 0x03}});

    const auto atConnect = Access::issued(backend);
    check(settingWritesTo(atConnect, 118).empty(),
          "PC Audio off at connect leaves DATA OFF MOD untouched");
    check(settingWritesTo(atConnect, 119) == std::vector<int>{0x03},
          "PC Audio off at connect still moves DATA MOD to WLAN");

    // Operator clicks PC Audio ON -> captures USB in the shared latch.
    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, true);
    acknowledgeAndConfirmWrites(backend, {{118, 0x03}});
    check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x03},
          "later PC Audio ON switches DATA OFF MOD to WLAN");

    // Operator clicks PC Audio OFF -> restores USB from the shared latch.
    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, false);
    acknowledgeAndConfirmWrites(backend, {{118, 0x01}});
    check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x01},
          "PC Audio OFF restores latched USB");

    // Orderly disconnect restores only DATA MOD (DATA OFF MOD was already restored).
    Access::forget(backend);
    QTimer::singleShot(0, &backend, [&backend] {
        answerRestoreInterlock(backend);
        restoreInput(backend, 119, 0x03, 0x00);
    });
    check(Access::restoreConfirmed(backend), "disconnect restores DATA MOD only");
    const auto atDisconnect = Access::issued(backend);
    check(settingWritesTo(atDisconnect, 118).empty(),
          "disconnect does not rewrite DATA OFF MOD already restored by PC Audio OFF");
    check(settingWritesTo(atDisconnect, 119) == std::vector<int>{0x00},
          "disconnect restores DATA MOD to MIC");
    backend.disconnectRadio();

    // Reverse: auto-setup latches USB -> PC Audio OFF restores USB from the SAME latch.
    IcomCivBackend shared;
    Access::prepare(shared, "IC-705");
    shared.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(shared, settingReply(118, 0x01));
    Access::deliver(shared, settingReply(119, 0x03));
    Access::deliver(shared, pttReply(false));
    acknowledgeAndConfirmWrites(shared, {{118, 0x03}});
    Access::forget(shared);
    shared.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, false);
    acknowledgeAndConfirmWrites(shared, {{118, 0x01}});
    check(settingWritesTo(Access::issued(shared), 118) == std::vector<int>{0x01},
          "PC Audio OFF shares the latch captured by automatic connect setup");
    check(!Access::hasOwnedRestore(shared),
          "after PC Audio OFF restores shared latch, disconnect has nothing left to restore");
    shared.disconnectRadio();
}

void testDualReceiverActiveDataVariantOnly()
{
    struct DualCase {
        const char* name;
        int dataOffItem;
        std::array<int, 3> dataItems;
        std::uint8_t lanValue;
    };
    const std::vector<DualCase> cases{
        {"IC-7610", 91, {92, 93, 94}, 0x05},
        {"IC-7760", 129, {130, 131, 132}, 0x09},
        {"IC-7851", 63, {64, 65, 66}, 0x09},
    };

    for (const DualCase& tc : cases) {
        IcomCivBackend backend;
        Access::prepare(backend, tc.name);
        const RadioCapabilities caps = backend.capabilities();
        check(caps.networkModulationRouting.has_value()
                  && caps.networkModulationRouting->networkSourceLabel == QStringLiteral("LAN"),
              "dual-receiver model declares LAN networkModulationRouting");

        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        // Split off -> MAIN is TX; MAIN in plain USB (data = 0).
        CivFrame splitOff;
        splitOff.cmd = cmd::kDuplex;
        splitOff.data = {0x00};
        Access::deliver(backend, splitOff);
        CivFrame mainUsb;
        mainUsb.cmd = 0x26;
        mainUsb.hasSub = true;
        mainUsb.sub = 0;
        mainUsb.data = {static_cast<std::uint8_t>(CivMode::Usb), 0x00, 0x01};
        Access::deliver(backend, mainUsb);

        Access::deliver(backend, settingReply(tc.dataOffItem, 0x00));
        Access::deliver(backend, settingReply(tc.dataItems[0], 0x01));
        Access::deliver(backend, settingReply(tc.dataItems[1], 0x03));
        Access::deliver(backend, settingReply(tc.dataItems[2], 0x00));
        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend, {{tc.dataOffItem, tc.lanValue}});

        const auto initial = Access::issued(backend);
        check(settingWritesTo(initial, tc.dataOffItem) == std::vector<int>{tc.lanValue},
              "dual-receiver connect switches DATA OFF MOD to LAN when PC Audio is on");
        check(settingWritesTo(initial, tc.dataItems[0]).empty()
                  && settingWritesTo(initial, tc.dataItems[1]).empty()
                  && settingWritesTo(initial, tc.dataItems[2]).empty(),
              "dual-receiver not in DATA mode writes no DATA1-3 inputs at connect");

        // Enter DATA2 on MAIN -> only DATA2 MOD is switched to LAN.
        Access::forget(backend);
        CivFrame mainData2 = mainUsb;
        mainData2.data = {static_cast<std::uint8_t>(CivMode::Usb), 0x02, 0x01};
        Access::deliver(backend, mainData2);
        acknowledgeAndConfirmWrites(backend, {{tc.dataItems[1], tc.lanValue}});

        const auto data2Frames = Access::issued(backend);
        check(settingWritesTo(data2Frames, tc.dataItems[0]).empty(),
              "DATA1 MOD remains untouched when DATA2 is active");
        check(settingWritesTo(data2Frames, tc.dataItems[1]) == std::vector<int>{tc.lanValue},
              "active DATA2 MOD is switched to LAN on first use");
        check(settingWritesTo(data2Frames, tc.dataItems[2]).empty(),
              "DATA3 MOD remains untouched when DATA2 is active");

        // Orderly disconnect restores only DATA OFF MOD and DATA2 MOD.
        Access::forget(backend);
        QTimer::singleShot(0, &backend, [&backend, tc] {
            check(Access::ignoredLateTuning(backend),
                  "a frequency broadcast and trailing read leave restoration undisturbed");
            answerRestoreInterlock(backend);
            restoreInput(backend, tc.dataOffItem, tc.lanValue, 0x00);
            restoreInput(backend, tc.dataItems[1], tc.lanValue, 0x03);
        });
        check(Access::restoreConfirmed(backend),
              "dual-receiver disconnect restores owned DATA OFF MOD and DATA2 MOD");
        const auto restored = Access::issued(backend);
        check(std::ranges::none_of(restored, [](const CivFrame& frame) {
            return frame.cmd == 0x25 || frame.cmd == 0x26;
        }), "late dual-receiver traffic cannot restart polling during restore");
        check(settingWritesTo(restored, tc.dataOffItem) == std::vector<int>{0x00}
                  && settingWritesTo(restored, tc.dataItems[1]) == std::vector<int>{0x03}
                  && settingWritesTo(restored, tc.dataItems[0]).empty()
                  && settingWritesTo(restored, tc.dataItems[2]).empty(),
              "dual-receiver restore touches only DATA OFF MOD and active DATA2 MOD");
        backend.disconnectRadio();
    }
}

void testDataModWarningPointsToFrontPanelNotPcAudio()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.auto_mod_input"), 0, false);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
    Access::deliver(backend, settingReply(118, 0x03)); // DATA OFF MOD = WLAN
    Access::deliver(backend, settingReply(119, 0x00)); // DATA MOD = MIC
    Access::setDataMode(backend, true);

    check(!warnings.isEmpty(), "wrong DATA MOD on opted-out IC-705 emits a warning");
    const QString msg = warnings.last().first().toString();
    check(msg.contains(QStringLiteral("DATA MOD is MIC"))
              && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input"))
              && msg.contains(QStringLiteral("PC Audio selects DATA OFF MOD only"))
              && !msg.contains(QStringLiteral("Toggle PC Audio")),
          "DATA MOD warning points to front-panel menu and never advises toggling PC Audio (#6474)");
    backend.disconnectRadio();
}

QPointer<IcomSession> testLinkDropAndUnconfirmedRestoreWarn()
{
    // Link drop while owning both inputs.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, settingReply(118, 0x01));
        Access::deliver(backend, settingReply(119, 0x00));
        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend, {{118, 0x03}, {119, 0x03}});

        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        Access::simulateLinkDrop(backend);
        check(!warnings.isEmpty(), "link drop while owning inputs emits recovery warning");
        const QString msg = warnings.first().first().toString();
        check(msg.contains(QStringLiteral("DATA OFF MOD"))
                  && msg.contains(QStringLiteral("DATA MOD"))
                  && msg.contains(QStringLiteral("WLAN"))
                  && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input")),
              "link-drop warning names both inputs, WLAN, and front-panel recovery path");
    }

    // Restore write refused (FA NG) on DATA OFF MOD while DATA MOD succeeds.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, settingReply(84, 0x00));
        Access::deliver(backend, settingReply(85, 0x02));
        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend, {{84, 0x05}, {85, 0x05}});

        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        QTimer::singleShot(0, &backend, [&backend] {
            answerRestoreInterlock(backend);
            answerSourceCheck(backend, 84, 0x05);
            answerRestorePtt(backend, 84);
            Access::deliverNg(backend); // refuse DATA OFF MOD restore
            restoreInput(backend, 85, 0x05, 0x02);
        });
        check(!Access::restoreConfirmed(backend),
              "partial restore refusal reports unconfirmed");
        check(!warnings.isEmpty(), "unconfirmed restore emits warning");
        const QString msg = warnings.first().first().toString();
        check(msg.contains(QStringLiteral("DATA OFF MOD"))
                  && msg.contains(QStringLiteral("LAN"))
                  && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input"))
                  && msg.contains(QStringLiteral("DATA MOD")),
              "unconfirmed restore warning names affected input and recovery menu");
        const QPointer<IcomSession> session = Access::session(backend);
        backend.disconnectRadio();
        return session;
    }
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("icom-modulation-routing-test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    testIdleConnectSwitchesAndRestoresSingleReceiver();
    testAlreadyOnNetworkSourceDoesNothing();
    testQueuedSetupAndReplay();
    testQueuedSetupOptOutAndOperatorChange();
    testIdleEvidenceAtDispatch();
    testCwTextRevokesIdle();
    testTunerStartRevokesIdle();
    testLinkLossDuringRestoreDefersReconnect();
    testWorkerDropsSetup();
    testOnlyIdentifiedRadioSuppliesEvidence();
    testPcAudioRelatchesOperatorChoice();
    testEarlyDisconnectOnlyRestoresDispatchedSetup();
    testOperatorChangeDuringRestore();
    testRestoreLosesIdle();
    testFrontPanelKeysBeforeSecondRestore();
    testUnconfirmedSourceSkipsOnlyThatRestore();
    testPerRadioOptOutAndManualPcAudioClick();
    testOperatorExternalChangeRelinquishesOwnership();
    testRefusedWriteWarnsAndClearsOwnership();
    testReadbackMismatchWarnsAndClearsOwnership();
    testReconnectStartsFreshSession();
    testModelWithoutProfileRefused();
    testPcAudioOffAtConnectAndSharedLatch();
    testDualReceiverActiveDataVariantOnly();
    testDataModWarningPointsToFrontPanelNotPcAudio();
    const auto lastSession = testLinkDropAndUnconfirmedRestoreWarn();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(lastSession.isNull(), "the unstarted test session is destroyed before program exit");

    if (g_failures == 0) {
        std::printf("icom_modulation_routing_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
