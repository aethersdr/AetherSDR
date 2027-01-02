#include "FlexStatusTestSupport.h"
#include "FlexCommandTestSupport.h"
// Socket-free production bridge/model/backend/audio paths. Inject decoded
// statuses and command replies; no firmware peer, device, listener or RF.
#include "FlexSliceStatusTestSupport.h"
#include "TestSettingsProfile.h"
#include "core/AutomationServer.h"
#include "core/RigctlProtocol.h"
#include "core/SmartCatProtocol.h"
#include "core/AudioEngine.h"
#include "core/backends/flex/FlexTxAudio.h"
#include "core/DaxTxChain.h"
#include "core/DaxTxFeedCounters.h"
#include "core/DeviceDiagnostics.h"
#include "core/WsprBeacon.h"
#include "core/backends/ModelControlRequest.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/RadioConnection.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "models/TxController.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QTextStream>
#include <QStringList>
#include <QFile>
#include <QDateTime>
#include <QEvent>
#include <QEventLoop>
#include <QTimer>
#include <cstdio>
#include <vector>
#include <limits>
#include <functional>
#include <memory>
#include <thread>

namespace AetherSDR {
class AutomationServerTestAccess {
public:
    static QJsonObject call(AutomationServer& bridge, const QJsonObject& request)
    { return bridge.handleLine(QJsonDocument(request).toJson(QJsonDocument::Compact), nullptr); }
};
class TxOperationIntegrationTestAccess {
public:
    static void identity(RadioConnection& connection, bool connected)
    {
        connection.m_handle.store(0x12345678);
        connection.m_commandSinkForTest = [](quint32, const QString&) {};
        connection.m_state.store(connected ? ConnectionState::Connected : ConnectionState::Disconnected);
    }
};
class DaxTxOwnershipTestAccess {
public:
    static TxCoordinator& coordinator(RadioModel& model) { return model.m_txCoordinator; }
    static void timeout(RadioModel& model)
    { if (model.m_daxTxOwnershipIntent) { model.expireDaxTxOwnership(model.m_daxTxOwnershipIntent->ticket); } }
    static void disconnect(RadioModel& model)
    { model.m_intentionalDisconnect = true; model.onDisconnected(); }
    static FlexCommandTestAccess::Reply takeCreateReply(RadioModel& model)
    {
        return FlexCommandTestAccess::takeFirstReply(model);
    }
    static void holdProfile(RadioModel& model, int milliseconds = 1000)
    {
        model.m_profileLoadRadioStateWriteHoldUntilMs = QDateTime::currentMSecsSinceEpoch() + milliseconds;
        model.refreshDaxTxOwnershipGuards();
    }
    static void reopenTransmit(RadioModel& model) { model.m_txSessionClosing = false; }
    static void interrupt(RadioModel& model)
    { model.interruptDaxTxOwnership(QStringLiteral("test interrupt")); }
};
class AudioEngineRatesTestAccess {
public:
    static void remote(AudioEngine& audio, const TxCoordinator::Context& context)
    {
        audio.deliverMicrophoneAudio(QByteArray(240 * 2 * sizeof(qint16), '\0'), context);
    }
    static void packet(AudioEngine& audio, const TxCoordinator::Context& context)
    {
        audio.deliverDaxAudio(QByteArray(128 * 2 * sizeof(float), '\0'), TxAudioOutput::Format::FloatStereo,
                              TxAudioSource::Microphone, context);
    }
};
}

using namespace AetherSDR;
namespace {
constexpr quint32 kStream = 0x4a000001;
int failures = 0;
thread_local int oversizedWarnings = 0;
thread_local int bridgeGateInfos = 0;
thread_local int bridgeGateWarnings = 0;
void check(bool passed, const char* claim)
{
    std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", claim);
    failures += !passed;
}
struct Write {
    QString command;
    FlexBackend::CommandReply reply;
    DaxTxRequestGuard guard;
};
struct Fixture {
    RadioModel model;
    AudioEngine audio;
    AutomationServer bridge;
    FlexBackend* backend{nullptr};
    std::vector<Write> writes;
    std::vector<DaxTxAudioPermit> packets;
    std::shared_ptr<FlexTxAudio> output{std::make_shared<FlexTxAudio>(std::make_shared<ReceiveDataEpoch>(), nullptr)};

    Fixture()
    {
        model.rebuildBackendForTest(QStringLiteral("flex"));
        backend = static_cast<FlexBackend*>(model.backend());
        RadioConnection* connection = backend->connection();
        QMetaObject::invokeMethod(connection, [connection] {
            TxOperationIntegrationTestAccess::identity(*connection, true);
        }, Qt::BlockingQueuedConnection);
        FlexCommandTestAccess::establish(model);
        FlexCommandTestAccess::bind(model, *backend);
        backend->setDaxTxCommandSinkForTest([this](const QString& command, FlexBackend::CommandReply reply,
                                           const DaxTxRequestGuard& guard) {
            writes.push_back({command, std::move(reply), guard});
            return true;
        });
        audio.setTxAudioSession({output, {0x4b000001, std::make_shared<std::atomic_bool>(true)}});
        QObject::connect(&model, &RadioModel::daxTxAudioRouteChanged,
                         &audio, &AudioEngine::setDaxTxAudioRoute);
        QObject::connect(output.get(), &AetherSDR::FlexTxAudio::packetReady, &audio,
            [this](const QByteArray&, const TxCoordinator::Context&, const DaxTxAudioPermit& permit) {
                packets.push_back(permit);
            });
        applyFlexSliceStatus(model, 0, {{QStringLiteral("in_use"), QStringLiteral("1")},
            {QStringLiteral("client_handle"), QStringLiteral("0x12345678")},
            {QStringLiteral("tx"), QStringLiteral("1")}, {QStringLiteral("mode"), QStringLiteral("USB")},
            {QStringLiteral("RF_frequency"), QStringLiteral("14.200000")}});
        bridge.setRadioModel(&model);
        bridge.setAudioEngine(&audio);
    }
    ~Fixture()
    {
        // Queued setters and destructor callbacks must not reference test vectors
        // after those vectors have been destroyed.
        QObject::disconnect(&model, nullptr, &audio, nullptr);
        QObject::disconnect(&audio, nullptr, &audio, nullptr);
    }
    QJsonObject snapshot() { return model.daxTxOwnershipSnapshot(); }
    QJsonObject action(const QString& action)
    { return AutomationServerTestAccess::call(bridge, {{"cmd", "daxTx"}, {"action", action}}); }
    void stream(bool tx, const QString& owner = QStringLiteral("0x12345678"),
                quint32 id = kStream, bool legacy = false)
    {
        QMap<QString, QString> fields{{QStringLiteral("client_handle"), owner},
                                    {QStringLiteral("tx"), tx ? QStringLiteral("1") : QStringLiteral("0")}};
        if (!legacy) { fields.insert(QStringLiteral("type"), QStringLiteral("dax_tx")); }
        FlexStatusTestPeer::status(model, QStringLiteral("%1 0x%2")
            .arg(legacy ? QStringLiteral("tx_audio_stream") : QStringLiteral("stream"))
            .arg(id, 0, 16), fields);
    }
    void partial(const QMap<QString, QString>& fields)
    { FlexStatusTestPeer::status(model, QStringLiteral("stream 0x4a000001"), fields); }
    void removed()
    { FlexStatusTestPeer::status(model, QStringLiteral("stream 0x4a000001 removed"), {}); }
    void reply(size_t index, int code = 0)
    {
        const FlexBackend::CommandReply callback = writes.at(index).reply;
        callback(code, code ? QStringLiteral("refused") : QString());
    }
};

void hardwarePttBridge()
{
    Fixture f;
    QObject endpoint;
    TxCoordinator::Context media;
    int grants = 0;
    int localKeys = 0;
    int keyCommands = 0;
    f.backend->setTxCommandSinkForTest([&](const QString&, const TxCoordinator::Command& command) {
        if (command.keying) { ++keyCommands; }
        command.completion.finish();
        return true;
    });
    const auto receive = [&](const TxCoordinator::Context& context) {
        media = context;
        ++grants;
    };
    f.model.bindDaxTxBridge(&endpoint, receive);
    QObject::connect(&f.model, &RadioModel::localTransmitEngaged, &endpoint, [&] { ++localKeys; });
    QObject::connect(&f.model, &RadioModel::radioTransmittingChanged, &endpoint,
                     [&](bool tx) { f.audio.setRadioTransmitting(tx, true); });
    f.audio.setDaxTxMode(true);
    f.audio.setDaxTxUseRadioRoute(true);
    f.stream(true);
    using Fields = QMap<QString, QString>;
    const auto interlock = [&](const Fields& fields) { FlexStatusTestPeer::status(f.model, "interlock", fields); };
    const auto transmit = [&](const Fields& fields) { FlexStatusTestPeer::status(f.model, "transmit", fields); };
    const auto rx = [&] { interlock({{"state", "READY"}}); };
    const auto permitted = [&] { return media.permitsDispatch(TxCoordinator::monotonicMs()); };
    const Fields mic{{"state", "TRANSMITTING"}, {"source", "MIC"},
                     {"tx_client_handle", "0x12345678"}, {"tx_allowed", "1"}};
    const auto key = [&](const QString& source = QStringLiteral("MIC")) {
        rx();
        Fields fields = mic;
        fields["source"] = source;
        interlock(fields);
    };

    transmit({{"dax", "1"}});
    applyFlexSliceStatus(f.model, 0, {{"mode", "DIGL"}});
    key();
    transmit({{"ptt_mic_override", "0"}});
    interlock(mic);
    check(grants == 0, "absent or late PTT override report cannot authorize the current over");
    transmit({{"ptt_mic_override", "1"}});
    key();
    transmit({{"ptt_mic_override", "0"}, {"dax", "0"}});
    key();
    transmit({{"dax", "1"}});
    applyFlexSliceStatus(f.model, 0, {{"mode", "USB"}});
    key();
    applyFlexSliceStatus(f.model, 0, {{"mode", "DIGL"}});
    for (const char* source : {"SW", "VOX", "MIC,SW", "MIC,VOX", ""}) {
        key(source);
    }
    for (const QString& owner : QStringList{"0", "0xabcdef12", ""}) {
        rx();
        Fields fields = mic;
        if (owner.isEmpty()) { fields.remove("tx_client_handle"); }
        else { fields["tx_client_handle"] = owner; }
        interlock(fields);
    }
    rx();
    interlock({{"state", "PTT_REQUESTED"}, {"source", "MIC"}, {"tx_client_handle", "0x12345678"}});
    interlock({{"state", "TRANSMITTING"}, {"tx_allowed", "1"}});
    interlock(mic);
    check(grants == 0, "override, mic route, voice mode and ambiguous or foreign TX all stay blocked");

    rx();
    Fields blocked = mic;
    blocked["tx_allowed"] = "0";
    interlock(blocked);
    f.stream(false);
    key();
    f.stream(true);
    interlock(mic);
    check(grants == 0, "denied TX and stream selection after key-down cannot grant audio");

    key();
    interlock(mic);
    interlock({{"tx_allowed", "1"}});
    check(grants == 1 && permitted() && localKeys == 0 && f.writes.empty()
          && !f.model.transmitOwnershipPending()
          && !f.model.captureDaxTxMedia(f.model.registerTxProducer(&endpoint)).permitsDispatch(TxCoordinator::monotonicMs()),
          "a local hardware edge grants only the bound bridge once, without claiming TX or selecting a stream");
    const TxCoordinator::Context first = media;
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    const auto sent = [&] { return f.audio.daxTxFeedDiagnostics().value("packets_sent").toInt(); };
    f.audio.feedDaxBridgeTxAudio(pcm, first);
    check(sent() == 1, "physical mic PTT passes a bridge block through the radio DAX packetizer");
    std::thread sender([&] { f.audio.feedDaxBridgeTxAudio(pcm, first); });
    sender.join();
    interlock({{"state", "UNKEY_REQUESTED"}});
    check(!permitted(), "hardware DAX stops at unkey before the radio returns to READY");
    key("ACC");
    QCoreApplication::sendPostedEvents(&f.audio, QEvent::MetaCall);
    check(sent() == 1 && permitted() && !first.sameContext(media)
          && !first.permitsDispatch(TxCoordinator::monotonicMs()),
          "queued media cannot cross into a new hardware over with the same stream ID");
    f.audio.feedDaxBridgeTxAudio(pcm, media);
    check(sent() == 2, "fresh ACC audio passes after rekey");
    int ownPtt = 0;
    const auto hardware = QObject::connect(&f.model, &RadioModel::ownedHardwarePttReported, [&] { ++ownPtt; });
    interlock({{"source", "ACC,SW"}});
    check(!permitted(), "another latched PTT source retires the grant");
    check(ownPtt == 1 && f.model.pttHeldBesides({}), "PTT at the radio over our own key is reported as held");
    interlock({{"source", "SW"}});
    interlock({{"source", "ACC"}, {"tx_client_handle", "0xabcdef12"}});
    check(ownPtt == 1 && !f.model.pttHeldBesides({}), "our own key alone is not, nor another station's");
    QObject::disconnect(hardware);
    key("RCA");
    check(permitted(), "RCA footswitch can start a fresh over");
    interlock({{"tx_client_handle", "0"}});
    check(!permitted(), "losing positive attribution stops media even without a state delta");
    key();
    transmit({{"ptt_mic_override", "1"}});
    transmit({{"ptt_mic_override", "0"}});
    check(!permitted(), "analog override retires the entire over");
    key();
    f.stream(false);
    f.stream(true);
    interlock(mic);
    check(!permitted(), "stream reselection cannot revive hardware-keyed audio");
    key();
    applyFlexSliceStatus(f.model, 0, {{"mode", "DIGU"}});
    check(!permitted(), "changing the TX target stops audio");
    key();
    check(permitted(), "new physical over permits the new digital target");
    for (const Fields& delta : {Fields{{"tx_allowed", "0"}}, Fields{{"reason", "TX_INHIBIT"}},
                                Fields{{"tx_client_handle", "0xabcdef12"}}}) {
        interlock(delta);
        check(!permitted(), "denial or foreign attribution stops hardware DAX immediately");
        key();
        check(permitted(), "a fresh local edge restores audio");
    }
    transmit({{"dax", "0"}});
    check(!permitted(), "turning DAX off ends hardware audio");
    transmit({{"dax", "1"}});
    key();
    check(permitted(), "hardware audio active before slice publication");
    applyFlexSliceStatus(f.model, 1, {{"in_use", "1"}, {"client_handle", "0x12345678"},
                                      {"tx", "1"}, {"mode", "DIGU"}, {"RF_frequency", "14.220000"}});
    check(!permitted(), "a slice published with TX already set ends hardware audio");
    applyFlexSliceStatus(f.model, 1, {{"tx", "0"}});
    f.model.setPanTransmitInhibited("0x40000001", true, "RX only");
    key();
    check(permitted(), "inhibit on another pan allows hardware audio");
    applyFlexSliceStatus(f.model, 0, {{"pan", "0x40000001"}});
    check(!permitted(), "moving the TX slice onto an inhibited pan stops hardware audio");
    f.model.setPanTransmitInhibited("0x40000001", false, {});
    applyFlexSliceStatus(f.model, 0, {{"tx", "1"}});
    key();
    check(permitted(), "hardware audio active before rebinding");
    QObject replacement;
    f.model.bindDaxTxBridge(&replacement, receive);
    interlock(mic);
    check(!permitted(), "rebinding the virtual device does not inherit an over");
    key();
    check(permitted(), "replacement endpoint receives the next fresh grant");
    f.model.cancelLocalTransmit();
    interlock(mic);
    check(!permitted(), "operator Stop fences audio even if physical PTT remains held");
    key();
    check(permitted(), "fresh physical PTT after release may supply audio again");
    DaxTxOwnershipTestAccess::disconnect(f.model);
    check(!permitted(), "teardown invalidates outstanding hardware audio");
    f.backend->setTxCommandSinkForTest({});
    check(keyCommands == 0, "hardware reports never send a key-down command");
}

void softwarePttBridge()
{
    Fixture f;
    f.stream(true);
    applyFlexSliceStatus(f.model, 0, {{"mode", "DIGU"}});
    FlexStatusTestPeer::status(f.model, "transmit", {{"dax", "1"}, {"ptt_mic_override", "1"}});
    QObject endpoint;
    TxCoordinator::Context media;
    f.model.bindDaxTxBridge(&endpoint, [&](const TxCoordinator::Context& context) { media = context; });
    std::vector<TxCoordinator::Command> commands;
    f.backend->setTxCommandSinkForTest([&](const QString&, const TxCoordinator::Command& command) {
        commands.push_back(command);
        return true;
    });
    f.model.setTransmit(true);
    check(media.permitsDispatch(TxCoordinator::monotonicMs()),
          "app MOX still supplies operation-bound bridge audio with analog PTT override enabled");
    f.model.setTransmit(false);
    f.backend->setTxCommandSinkForTest({});
    check(commands.size() == 2 && commands.front().keying && !commands.back().keying,
          "operator MOX publishes a balanced key and release");
    for (const auto& command : commands) {
        command.completion.finish();
    }
    check(!media.permitsDispatch(TxCoordinator::monotonicMs()),
          "MOX release ends operation-bound bridge audio after command delivery");
}

void hardwarePttHandoff()
{
    Fixture f;
    f.stream(true);
    applyFlexSliceStatus(f.model, 0, {{"mode", "DIGU"}});
    FlexStatusTestPeer::status(f.model, "transmit", {{"dax", "1"}, {"ptt_mic_override", "0"}});
    QObject endpoint;
    TxCoordinator::Context media;
    f.model.bindDaxTxBridge(&endpoint, [&](const TxCoordinator::Context& context) { media = context; });
    const auto key = [&] {
        FlexStatusTestPeer::status(f.model, "interlock", {{"state", "READY"}});
        FlexStatusTestPeer::status(f.model, "interlock", {{"state", "TRANSMITTING"}, {"source", "MIC"},
            {"tx_allowed", "1"}, {"tx_client_handle", "0x12345678"}});
    };
    key();
    TxCoordinator& coordinator = DaxTxOwnershipTestAccess::coordinator(f.model);
    const TxCoordinator::Actor other = coordinator.registerActor({true, 0});
    const qint64 now = TxCoordinator::monotonicMs();
    {
        const TxCoordinator::Dispatch sending = media.beginDispatch(now);
        check(sending && coordinator.acquire(other, now).refusal == TxCoordinator::Refusal::Recovering,
              "a hardware audio write fences acquisition until dispatch returns");
    }
    const TxCoordinator::Admission next = coordinator.acquire(other, now);
    check(next.accepted() && !media.beginDispatch(now), "new acquisition invalidates old hardware media");
    key();
    check(!media.permitsDispatch(now), "no hardware grant during another actor's operation");
    coordinator.finishLocalIntents(next.operation);
    check(!media.permitsDispatch(now), "operation completion cannot reopen the interrupted over");
}

void ordering(bool statusFirst)
{
    Fixture f;
    f.stream(false);
    const QJsonObject admitted = f.action(QStringLiteral("take"));
    std::printf("[BRIDGE synthetic take] %s\n", QJsonDocument(admitted).toJson(QJsonDocument::Compact).constData());
    check(admitted.value("ok").toBool() && f.writes.size() == 1
          && f.writes[0].command == QLatin1String("stream set 0x4a000001 tx=1"),
          "bridge take dispatches only the exact client stream-selection command");
    check(!f.snapshot().value("owned").toBool(), "dispatch is not observed ownership");
    check(f.action(QStringLiteral("take")).value("ok").toBool() && f.writes.size() == 1,
          "repeated pending take is idempotent");
    check(!f.action(QStringLiteral("release")).value("ok").toBool() && f.writes.size() == 1,
          "an opposite pending operation is refused instead of racing");
    if (statusFirst) { f.stream(true); } else { f.reply(0); }
    check(f.snapshot().value("pending").toBool(), "one half of the ACK/status pair cannot finish the request");
    if (statusFirst) { f.reply(0); } else { f.stream(true); }
    std::printf("[BRIDGE synthetic confirmation] %s\n", QJsonDocument(f.action(QStringLiteral("status"))).toJson(QJsonDocument::Compact).constData());
    check(f.model.daxTxStreamReady() && !f.snapshot().value("pending").toBool(),
          "both ACK/status orderings converge to radio-confirmed ownership");
    check(f.action(QStringLiteral("take")).value("ok").toBool() && f.writes.size() == 1,
          "take on confirmed ownership writes nothing");
    check(f.action(QStringLiteral("release")).value("ok").toBool()
          && f.writes.back().command == QLatin1String("stream set 0x4a000001 tx=0")
          && !f.model.daxTxStreamReady(), "release immediately closes DAX media admission");
    f.stream(false, QStringLiteral("0x12345678"), kStream, true);
    f.reply(1);
    check(!f.snapshot().value("owned").toBool() && !f.snapshot().value("pending").toBool(),
          "legacy status and ACK confirm release without changing global DAX or TX");
    check(!f.model.isRadioTransmitting() && f.model.txClientHandle() == 0,
          "ownership actions do not key or grant transmitter-client ownership");
}

void failuresAndClients()
{
    Fixture f;
    f.stream(false);
    f.stream(true, QStringLiteral("0x87654321"), 0x4a000002);
    check(f.snapshot().value("streamId").toString() == QLatin1String("0x4a000001")
          && !f.snapshot().value("owned").toBool(), "a second client's stream cannot replace the local stream");
    f.action(QStringLiteral("take"));
    f.reply(0, 0x50000001);
    check(!f.snapshot().value("pending").toBool() && !f.model.daxTxStreamReady()
          && !f.snapshot().value("error").toString().isEmpty(), "radio refusal is visible and does not fabricate ownership");
    f.action(QStringLiteral("take"));
    const DaxTxRequestGuard expired = f.writes.back().guard;
    DaxTxOwnershipTestAccess::timeout(f.model);
    check(!expired.permits() && f.snapshot().value("uncertain").toBool()
          && f.snapshot().value("state").toString() == QLatin1String("timed-out"),
          "timeout revokes the exact queued command rather than replaying it");
    const size_t before = f.writes.size();
    check(!f.action(QStringLiteral("take")).value("ok").toBool() && f.writes.size() == before,
          "an ambiguous timeout cannot be retried without fresh status");
    f.reply(1);
    check(!f.model.daxTxStreamReady(), "a late success ACK cannot turn timeout into ownership");
    f.stream(false);
    check(!f.snapshot().value("uncertain").toBool()
          && f.action(QStringLiteral("take")).value("ok").toBool() && f.writes.size() == before + 1,
          "fresh radio state permits a new explicit request");
    const DaxTxRequestGuard retired = f.writes.back().guard;
    f.stream(true, QStringLiteral("0x87654321"));
    check(!retired.permits() && !f.model.daxTxStreamReady(), "same-ID foreign ownership revokes both command and media");
    f.reply(2);
    check(!f.snapshot().value("owned").toBool(), "a stale ACK cannot reclaim a foreign reused ID");
    f.partial({{QStringLiteral("tx"), QStringLiteral("1")}});
    check(!f.model.daxTxStreamReady(), "ownerless old status cannot resurrect a retired stream");
    f.stream(false);
    f.action(QStringLiteral("take"));
    f.stream(true);
    f.stream(false);
    f.reply(3);
    check(!f.model.daxTxStreamReady() && f.snapshot().value("pending").toBool(),
          "a newer contrary status defeats an older matching echo even with a late ACK");
    DaxTxOwnershipTestAccess::timeout(f.model);
}

void mediaAndSourceFlags()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context context = coordinator.mediaContext(producer, operation);
    f.audio.setTransmitting(true);  // packetizer state only; no model key request
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    f.stream(false);
    f.audio.sendModemTxAudio(pcm, context);
    check(f.packets.empty(), "modem producers cannot send on a released stream");
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.sendModemTxAudio(pcm, context);
    check(f.packets.size() == 1 && f.packets.front().permits(), "confirmed DAX ownership admits original producer media");
    const DaxTxAudioPermit queued = f.packets.front();
    f.action(QStringLiteral("release"));
    check(!queued.permits(), "release revokes an already queued packet at the final-writer permit");
    f.reply(1); f.stream(false);
    f.action(QStringLiteral("take")); f.reply(2); f.stream(true);
    check(!queued.permits(), "a new take never renews an old packet's incarnation");
    f.removed();
    f.audio.sendModemTxAudio(pcm, context);
    check(f.packets.size() == 1, "stream removal closes the production modem packetizer");
    AudioEngineRatesTestAccess::remote(f.audio, context);
    f.output->tick(0);
    if (OpusCodec{}.isValid()) {
        check(f.packets.size() == 2 && f.packets.back().permits(), "remote PC-microphone packets retain their independent route");
    } else {
        check(f.packets.size() == 1, "missing Opus never redirects microphone audio to DAX");
    }
    f.audio.setHostModulation(true);
    int seamFrames = 0;
    QObject::connect(&f.audio, &AudioEngine::txTransportPcmReady, &f.audio,
        [&](const QByteArray&, TxAudioSource, const TxCoordinator::Context&) { ++seamFrames; });
    f.audio.sendModemTxAudio(pcm, context);
    check(seamFrames == 1, "seam-audio backends do not acquire a Flex DAX dependency");
    for (const bool sourceOn : {false, true}) {
        TransmitDelta delta; delta.dax = sourceOn;
        f.model.transmitModel().applyChanges(delta);
        f.stream(false);
        const size_t index = f.writes.size();
        f.action(QStringLiteral("take")); f.reply(index); f.stream(true);
        f.action(QStringLiteral("release")); f.reply(index + 1); f.stream(false);
        check(f.model.transmitModel().daxOn() == sourceOn,
              "stream handoff preserves either radio-global DAX source value");
    }
    for (const Write& write : f.writes) {
        check(write.command.startsWith(QLatin1String("stream set ")),
              "ownership transport contains no source-flag, TX-slice or keying writes");
    }
    check(!f.model.isRadioTransmitting(), "synthetic bridge ownership proof initiates no model transmission");
}

void lifecycle()
{
    Fixture f;
    f.stream(false);
    f.action(QStringLiteral("take"));
    const DaxTxRequestGuard old = f.writes[0].guard;
    f.removed();
    f.stream(true);
    f.reply(0);
    check(!old.permits() && !f.snapshot().value("pending").toBool(),
          "removal retires command identity even when the numeric ID is reused");
    f.stream(false);
    f.action(QStringLiteral("take"));
    RadioConnection* connection = f.backend->connection();
    QMetaObject::invokeMethod(connection, [connection] {
        TxOperationIntegrationTestAccess::identity(*connection, false);
    }, Qt::BlockingQueuedConnection);
    DaxTxOwnershipTestAccess::disconnect(f.model);
    f.reply(1);
    check(!f.model.daxTxStreamReady() && f.snapshot().value("streamId").toString() == QLatin1String("0x00000000"),
          "disconnect retires ownership before pending replies are drained");
    QMetaObject::invokeMethod(connection, [connection] {
        TxOperationIntegrationTestAccess::identity(*connection, true);
    }, Qt::BlockingQueuedConnection);
    check(!f.model.daxTxStreamReady() && f.writes.size() == 2,
          "reconnect does not replay remembered take intent");
    f.stream(false);
    f.action(QStringLiteral("take"));
    const FlexBackend::CommandReply replaced = f.writes.back().reply;
    f.model.rebuildBackendForTest(QStringLiteral("sim"));
    replaced(0, {});
    check(!f.model.daxTxStreamReady() && f.snapshot().value("streamId").toString() == QLatin1String("0x00000000"),
          "production backend replacement retires ownership independently of disconnect");
}

void exactInputAndKeyFences()
{
    Fixture f;
    f.stream(true);
    const std::shared_ptr<TxController> controller = f.model.localTxController();
    check(controller && controller->valid() && f.snapshot().value("canRelease").toBool(),
          "an idle local controller lifetime sentinel does not block handoff");
    const TxCoordinator::Producer producer = f.model.registerTxProducer(&f.audio);
    {
        const TxCoordinator::Request abandoned = producer.request();
        f.model.noteDaxTxInput(abandoned);
        check(!f.snapshot().value("canRelease").toBool(), "an explicit original DAX preparation blocks disruptive handoff");
    }
    check(f.snapshot().value("canRelease").toBool(), "abandoned original inputs are weak and cannot strand busy state");
    const TxCoordinator::Request root = producer.request();
    const TxCoordinator::Request child = root.derive();
    f.model.noteDaxTxInput(root);
    std::vector<TxCoordinator::Command> keys;
    f.backend->setTxCommandSinkForTest([&](const QString&, const TxCoordinator::Command& command) {
        keys.push_back(command);
        return true;
    });
    const bool keyed = f.model.setProducerTransmit(child, true, TransmitModel::PttSource::Dax);
    check(keyed && !keys.empty() && keys.front().permitsDispatch(TxCoordinator::monotonicMs()),
          "injected DAX key command retains existing TX admission before ownership loss");
    if (!keys.empty()) {
        const TxCoordinator::Command queuedKey = keys.front();
        f.removed();
        check(!root.valid() && !child.valid() && !queuedKey.permitsDispatch(TxCoordinator::monotonicMs()),
              "removal fences original, derived preparation and already queued DAX key command");
        f.stream(true);
        check(!queuedKey.permitsDispatch(TxCoordinator::monotonicMs()) && !root.valid(),
              "same-ID ownership reacquisition never renews a queued key or original program");
        check(!f.model.isRadioTransmitting(), "exact DAX cleanup ends its local optimistic transmission");
    }
    f.backend->setTxCommandSinkForTest({});
    keys.clear();

    Fixture direct;
    direct.stream(true);
    const TxCoordinator::Producer directProducer = direct.model.registerTxProducer(&direct.audio);
    const TxCoordinator::Request directInput = directProducer.request();
    direct.model.noteDaxTxInput(directInput);
    std::vector<TxCoordinator::Command> directKeys;
    direct.backend->setTxCommandSinkForTest([&](const QString&, const TxCoordinator::Command& command) {
        directKeys.push_back(command);
        return true;
    });
    check(direct.model.setProducerTransmit(directInput, true, TransmitModel::PttSource::Dax),
          "a directly admitted original DAX request uses the production keying path");
    direct.stream(false);
    check(!directInput.valid() && !directKeys.empty()
          && !directKeys.front().permitsDispatch(TxCoordinator::monotonicMs()),
          "ownership loss denies a directly admitted queued key without changing generic close semantics");
    direct.backend->setTxCommandSinkForTest({});
    directKeys.clear();
}

void cancellationAndMalformedStatus()
{
    Fixture wspr;
    wspr.stream(false);
    const TxCoordinator::Producer producer = wspr.model.registerTxProducer(&wspr.audio);
    const TxCoordinator::Request original = producer.request();
    wspr.model.noteDaxTxInput(original);
    check(wspr.model.prepareWsprTransmit(original) && wspr.writes.size() == 1,
          "WSPR prepares its original input through the same typed ownership path");
    if (!wspr.writes.empty()) {
        const DaxTxRequestGuard queued = wspr.writes.front().guard;
        wspr.model.releaseWsprTransmit(original);
        check(!queued.permits() && !wspr.model.daxTxStreamReady(),
              "WSPR cancellation revokes a take already accepted into the command queue");
        wspr.reply(0);
        wspr.stream(false);
        check(wspr.writes.size() == 1, "a canceled queued take is never blindly replayed or rolled back");
    }
    Fixture timed;
    timed.stream(false);
    const TxCoordinator::Producer timedProducer = timed.model.registerTxProducer(&timed.audio);
    const TxCoordinator::Request timedInput = timedProducer.request();
    timed.model.noteDaxTxInput(timedInput);
    check(timed.model.prepareWsprTransmit(timedInput), "WSPR ownership can wait for status without keying");
    DaxTxOwnershipTestAccess::timeout(timed.model);
    timed.stream(true);
    check(!timedInput.valid() && !timed.model.hasWsprTxStream(),
          "late ownership after timeout cannot arm the old beacon input");
    timed.model.releaseWsprTransmit(timedInput);

    Fixture malformed;
    malformed.stream(false);
    malformed.action(QStringLiteral("take"));
    const DaxTxRequestGuard queued = malformed.writes.front().guard;
    malformed.partial({{QStringLiteral("tx"), QStringLiteral("2")}});
    check(!queued.permits() && !malformed.snapshot().value("txKnown").toBool()
          && !malformed.snapshot().value("pending").toBool(),
          "malformed TX status retires both observation and pending mutation");
    malformed.reply(0);
    check(!malformed.model.daxTxStreamReady(), "late ACK cannot restore malformed ownership");
}

void createOrderingAndGuardRefresh()
{
    Fixture f;
    check(f.action(QStringLiteral("take")).value("ok").toBool(), "explicit take admits local allocation");
    const auto reply = DaxTxOwnershipTestAccess::takeCreateReply(f.model);
    if (reply) { reply(0, QStringLiteral("0x4a000001")); }
    check(reply && !f.model.daxTxStreamReady() && f.writes.empty(),
          "create ACK alone allocates no send permission or selection");
    check(f.model.ensureDaxTxStream(DaxTxRequestReason::ExplicitOwnership)
          && !DaxTxOwnershipTestAccess::takeCreateReply(f.model),
          "allocated ID awaiting owner status cannot trigger duplicate stream creation");
    f.stream(false);
    check(f.writes.size() == 1, "confirmed local create identity resumes only the current explicit take");
    if (!f.writes.empty()) { f.reply(0); f.stream(true); }

    Fixture profile;
    profile.stream(false);
    profile.action(QStringLiteral("take"));
    const DaxTxRequestGuard guard = profile.writes.front().guard;
    int refreshes = 0;
    QObject::connect(&profile.model, &RadioModel::daxTxOwnershipChanged,
                     &profile.audio, [&] { ++refreshes; });
    DaxTxOwnershipTestAccess::holdProfile(profile.model, 10);
    check(!guard.permits() && !profile.snapshot().value("canTake").toBool() && refreshes > 0,
          "profile hold interrupts queued ownership and refreshes availability immediately");
    const int before = refreshes;
    QEventLoop loop;
    QTimer::singleShot(30, &loop, &QEventLoop::quit);
    loop.exec();
    check(refreshes > before, "profile hold expiry refreshes availability without unrelated model traffic");
    QObject::disconnect(&profile.model, nullptr, &profile.audio, nullptr);

    Fixture active;
    active.stream(false);
    active.action(QStringLiteral("take"));
    const DaxTxRequestGuard activeGuard = active.writes.front().guard;
    FlexStatusTestPeer::status(active.model, QStringLiteral("interlock"),
        {{QStringLiteral("state"), QStringLiteral("TRANSMITTING")},
         {QStringLiteral("tx_client_handle"), QStringLiteral("0x87654321")}});
    check(!activeGuard.permits() && !active.snapshot().value("pending").toBool(),
          "a later active transmission revokes the pending stream handoff");

    Fixture reentrant;
    reentrant.stream(false);
    bool replaced = false;
    QObject::connect(&reentrant.model, &RadioModel::daxTxOwnershipChanged, &reentrant.audio, [&] {
        if (!replaced && reentrant.snapshot().value("pending").toBool()) {
            replaced = true;
            reentrant.model.rebuildBackendForTest(QStringLiteral("sim"));
        }
    });
    check(!reentrant.action(QStringLiteral("take")).value("ok").toBool()
          && replaced && reentrant.writes.empty() && !reentrant.model.daxTxStreamReady(),
          "reentrant backend replacement during intent publication cannot dispatch the old request");
}

// #8069: creating the missing stream must not retire the transmits waiting for it, the
// one that asked or another; losing the stream still does.
void creationKeepsTheNotedRequests()
{
    for (const bool wspr : {false, true}) {
        for (const bool statusFirst : {false, true}) {
            Fixture f;
            f.stream(false);
            f.removed();
            check(f.model.daxTxAudioPermit().allowsStreamCreation(), "there is no stream, and one may be created");
            const TxCoordinator::Producer producer = f.model.registerTxProducer(&f.audio);
            const TxCoordinator::Producer other = f.model.registerTxProducer(&f.bridge);
            const TxCoordinator::Request input = producer.request();
            const TxCoordinator::Request waiting = other.request();
            f.model.noteDaxTxInput(input);
            f.model.noteDaxTxInput(waiting);
            check(wspr ? f.model.prepareWsprTransmit(input)
                       : f.model.ensureDaxTxStream(DaxTxRequestReason::AetherModemAx25Tx),
                  wspr ? "the beacon asks for a stream" : "a producer asks for a stream");
            const auto create = DaxTxOwnershipTestAccess::takeCreateReply(f.model);
            check(bool(create), "one stream is created");
            if (statusFirst) { f.stream(true, QStringLiteral("0x12345678"), kStream + 1); }
            if (create) { create(0, QStringLiteral("0x4a000002")); }
            check(input.valid() && waiting.valid(),
                  statusFirst ? "status first: both requests outlive the creation"
                              : "create reply first: both requests outlive the creation");
            if (!statusFirst) { f.stream(true, QStringLiteral("0x12345678"), kStream + 1); }
            check(input.valid() && waiting.valid() && f.model.daxTxStreamReady()
                  && f.model.daxTxStreamId() == kStream + 1, "the stream is confirmed for the original requests");
            FlexStatusTestPeer::status(f.model, QStringLiteral("stream 0x4a000002 removed"), {});
            check(!input.valid() && !waiting.valid(), "losing the stream still ends both");
            f.model.releaseWsprTransmit(input);
        }
    }
}

void creationAndBusy()
{
    Fixture f;
    f.action(QStringLiteral("take"));
    const auto create = DaxTxOwnershipTestAccess::takeCreateReply(f.model);
    check(bool(create), "explicit take can request local stream creation without selecting a foreign stream");
    FlexStatusTestPeer::status(f.model, QStringLiteral("stream 0x4a000001 removed"), {});
    if (create) { create(0, QStringLiteral("0x4a000001")); }
    check(f.writes.empty() && !f.model.daxTxStreamReady(), "a create ACK after removal cannot republish or take the retired ID");
    Fixture busy;
    busy.stream(true);
    FlexStatusTestPeer::status(busy.model, QStringLiteral("interlock"),
        {{QStringLiteral("state"), QStringLiteral("TRANSMITTING")},
         {QStringLiteral("tx_client_handle"), QStringLiteral("0x87654321")}});
    check(!busy.action(QStringLiteral("release")).value("ok").toBool() && busy.writes.empty(),
          "an active foreign transmission prevents disruptive handoff");
    Fixture profile;
    profile.stream(false);
    DaxTxOwnershipTestAccess::holdProfile(profile.model);
    check(!profile.action(QStringLiteral("take")).value("ok").toBool() && profile.writes.empty(),
          "profile load hold cannot trigger or admit ownership mutation");
}
}

// An interrupt that lands while the take is still being published, before
// anything is written, leaves nothing for the radio to report on.
void interruptBeforeDispatch()
{
    Fixture f;
    f.stream(false);
    bool armed = true;
    QObject::connect(&f.model, &RadioModel::daxTxOwnershipChanged, &f.model, [&] {
        if (armed && f.snapshot().value("pending").toBool() && f.writes.empty()) {
            armed = false;
            DaxTxOwnershipTestAccess::interrupt(f.model);
        }
    });
    f.action(QStringLiteral("take"));
    check(!armed && f.writes.empty() && !f.snapshot().value("pending").toBool(),
          "an interrupt during publication stops the take before any write");
    check(!f.snapshot().value("uncertain").toBool(),
          "an interrupt with nothing written does not wait for radio status");
    check(f.action(QStringLiteral("take")).value("ok").toBool() && f.writes.size() == 1
          && f.writes[0].command == QLatin1String("stream set 0x4a000001 tx=1"),
          "a new take after an unwritten interrupt dispatches without fresh status");
    DaxTxOwnershipTestAccess::timeout(f.model);
}

// #7407: SmartSDR DAX owns the radio's selected dax_tx stream and this client
// has none. CAT PTT carries no audio, so it keys; a DAX-audio producer, which
// would feed this client's absent stream, is still refused.
void catKeysWithForeignDaxStream()
{
    const auto run = [](const char* dialect, const std::function<void(RadioModel&)>& keyUp,
                        const std::function<void()>& keyDown,
                        const std::function<void()>& cleanup) {
        Fixture f;
        f.stream(true, QStringLiteral("0x0badcafe"), 0x4a000002);
        std::vector<QString> keys;
        f.backend->setTxCommandSinkForTest([&](const QString& command, const TxCoordinator::Command&) {
            keys.push_back(command);
            return true;
        });
        check(!f.model.daxTxStreamReady(), "a foreign client's selected dax_tx stream is not ours");
        keyUp(f.model);
        QCoreApplication::processEvents();
        const bool keyed = !keys.empty() && keys.front().startsWith(QLatin1String("xmit 1"));
        std::printf("    %s key commands: %zu%s%s\n", dialect, keys.size(),
                    keys.empty() ? "" : " first=", keys.empty() ? "" : qPrintable(keys.front()));
        check(keyed, dialect);
        const auto keyCount = keys.size();
        keyDown();
        QCoreApplication::processEvents();
        check(keyed && keys.size() > keyCount && keys.back().startsWith(QLatin1String("xmit 0")),
              "the CAT unkey reaches the backend as xmit 0");
        cleanup();
        f.backend->setTxCommandSinkForTest({});
    };
    std::unique_ptr<RigctlProtocol> rigctl;
    run("rigctld T 1 keys while SmartSDR DAX owns the TX stream",
        [&](RadioModel& m) { rigctl = std::make_unique<RigctlProtocol>(&m);
                             check(rigctl->handleLine(QStringLiteral("T 1")).trimmed() == QLatin1String("RPRT 0"),
                                   "rigctld acknowledges T 1"); },
        [&] { (void)rigctl->handleLine(QStringLiteral("T 0")); },
        [&] { rigctl.reset(); });
    std::unique_ptr<SmartCatProtocol> cat;
    run("SmartSDR-CAT ZZTX1 keys while SmartSDR DAX owns the TX stream",
        [&](RadioModel& m) { cat = std::make_unique<SmartCatProtocol>(&m);
                             (void)cat->processCommand(QStringLiteral("ZZTX1")); },
        [&] { (void)cat->processCommand(QStringLiteral("ZZRX")); },
        [&] { cat.reset(); });
    run("rigctld client drop while keyed unkeys",
        [&](RadioModel& m) { rigctl = std::make_unique<RigctlProtocol>(&m);
                             (void)rigctl->handleLine(QStringLiteral("T 1")); },
        [&] { rigctl.reset(); }, [] {});
    run("SmartSDR-CAT client drop while keyed unkeys",
        [&](RadioModel& m) { cat = std::make_unique<SmartCatProtocol>(&m);
                             (void)cat->processCommand(QStringLiteral("ZZTX1")); },
        [&] { cat.reset(); }, [] {});

    Fixture dax;
    dax.stream(true, QStringLiteral("0x0badcafe"), 0x4a000002);
    std::vector<QString> keys;
    dax.backend->setTxCommandSinkForTest([&](const QString& command, const TxCoordinator::Command&) {
        keys.push_back(command);
        return true;
    });
    const TxCoordinator::Producer producer = dax.model.registerTxProducer(&dax.audio);
    const TxCoordinator::Request input = producer.request();
    check(!dax.model.setProducerTransmit(input, true, TransmitModel::PttSource::Dax) && keys.empty(),
          "a DAX-audio producer is still refused without this client's own stream");
    dax.backend->setTxCommandSinkForTest({});
}

// Flex MOX in DIGU/DIGL keys regardless of the radio's DAX audio route (#7407).
void moxKeysFlexDigitalMode()
{
    for (const char* mode : {"DIGU", "DIGL"}) {
        Fixture f;
        f.stream(true, QStringLiteral("0x0badcafe"), 0x4a000002);
        applyFlexSliceStatus(f.model, 0, {{QStringLiteral("mode"), QString::fromLatin1(mode)}});
        std::vector<QString> keys;
        f.backend->setTxCommandSinkForTest([&](const QString& command, const TxCoordinator::Command&) {
            keys.push_back(command);
            return true;
        });
        QString notice;
        QObject::connect(&f.model, &RadioModel::interlockNotificationRequested, &f.model,
                         [&](const QString& message, const QString&, const QString&) { notice = message; });
        f.model.transmitModel().requestPttOn(TransmitModel::PttSource::Mox);
        QCoreApplication::processEvents();
        std::printf("    MOX in %s: %zu key commands%s%s; notice \"%s\"\n", mode, keys.size(),
                    keys.empty() ? "" : " first=", keys.empty() ? "" : qPrintable(keys.front()),
                    qPrintable(notice));
        const bool keyed = !keys.empty() && keys.front().startsWith(QLatin1String("xmit 1"));
        const auto keyCount = keys.size();
        check(keyed, "MOX keys a Flex DIGU/DIGL slice");
        check(!notice.contains(QLatin1String("voice")), "MOX in DIGU/DIGL raises no voice refusal");
        f.model.transmitModel().requestPttOff(TransmitModel::PttSource::Mox);
        QCoreApplication::processEvents();
        check(keyed && keys.size() > keyCount && keys.back().startsWith(QLatin1String("xmit 0")),
              "MOX release unkeys");
        f.backend->setTxCommandSinkForTest({});
    }
}

// A TCI client's over owns the DAX TX stream: DAX bridge audio that arrives
// meanwhile is dropped as tci_active, not packetized between the TCI frames,
// and the bridge gets the stream back once TCI audio stops (#7827).
void tciAudioOwnsTheStream()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer tci = coordinator.registerProducer();
    const TxCoordinator::Producer bridge = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context tciContext = coordinator.mediaContext(tci, operation);
    const TxCoordinator::Context bridgeContext = coordinator.mediaContext(bridge, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');  // one low-latency packet
    const auto feed = [&] { return f.audio.daxTxFeedDiagnostics(); };
    const auto dropped = [&](const char* reason) {
        return feed().value("dropped").toObject().value(QLatin1String(reason)).toInt();
    };
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setRadioTransmitting(true, false);

    // The bridge alone, before any TCI audio, reaches the radio.
    f.audio.feedDaxTxAudio(pcm, bridgeContext);
    check(f.packets.size() == 1 && dropped("tci_active") == 0,
          "DAX bridge audio with no TCI over reaches the radio");

    // TCI and the bridge alternating, as during the over in #7827.
    for (int i = 0; i < 4; ++i) {
        f.audio.feedTciTxAudio(pcm, tciContext);
        f.audio.feedDaxTxAudio(pcm, bridgeContext);
        f.audio.feedDaxTxAudio(pcm, bridgeContext);
    }
    std::printf("    TCI over with the bridge feeding: %s\n",
                QJsonDocument(feed()).toJson(QJsonDocument::Compact).constData());
    check(f.packets.size() == 5, "every TCI block during the over becomes a packet, and no bridge block does");
    check(dropped("tci_active") == 8
          && feed().value("last_outcome").toString() == QLatin1String("sent"),
          "bridge audio during a TCI over is counted as tci_active, and the over still reads as sent");

    // TCI audio stopped: after the window the bridge has the stream again.
    QEventLoop loop;
    QTimer::singleShot(260, &loop, &QEventLoop::quit);
    loop.exec();
    f.audio.feedDaxTxAudio(pcm, bridgeContext);
    check(f.packets.size() == 6 && dropped("tci_active") == 8,
          "the bridge reaches the radio again once TCI audio has stopped");
}

// DAX/TCI transmit audio that stops inside AudioEngine is counted by the gate
// that stopped it (#4640).
void feedDropsAreCountedByReason()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context context = coordinator.mediaContext(producer, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');  // one low-latency packet
    const auto feed = [&] { return f.audio.daxTxFeedDiagnostics(); };
    const auto dropped = [&](const char* reason) {
        return feed().value("dropped").toObject().value(QLatin1String(reason)).toInt();
    };
    const auto show = [&](const char* when) {
        std::printf("    %s: %s\n", when, QJsonDocument(feed()).toJson(QJsonDocument::Compact).constData());
    };

    f.stream(false);
    f.audio.feedDaxTxAudio(pcm, context);
    show("stream deselected");
    check(feed().value("blocks_in").toInt() == 1 && dropped("stream_not_selected") == 1
          && feed().value("last_drop").toString() == QLatin1String("stream_not_selected")
          && f.packets.empty(),
          "audio fed to a deselected stream is counted as stream_not_selected");

    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.feedDaxTxAudio(pcm, context);
    show("selected, radio in receive");
    check(dropped("radio_not_transmitting") == 1 && dropped("stream_not_selected") == 1
          && feed().value("last_drop").toString() == QLatin1String("radio_not_transmitting")
          && f.packets.empty(),
          "audio fed while the radio is in receive is counted as radio_not_transmitting");

    f.audio.setRadioTransmitting(true, false);
    f.audio.feedDaxTxAudio(pcm, context);
    show("selected, radio transmitting");
    check(f.packets.size() == 1 && feed().value("packets_sent").toInt() == 1
          && feed().value("blocks_in").toInt() == 3
          && dropped("radio_not_transmitting") == 1 && dropped("stream_not_selected") == 1,
          "audio that reaches the radio counts a sent packet and no further drop");

    f.audio.feedDaxTxAudio(pcm, TxCoordinator::Context{});
    show("no transmit context");
    check(dropped("no_tx_context") == 1 && feed().value("packets_sent").toInt() == 1
          && feed().value("last_drop").toString() == QLatin1String("no_tx_context"),
          "audio the transmit coordinator did not admit is counted as no_tx_context");

    // A host-modulating radio has no packet plane. Its hand-off and its
    // refusal are counted too, so the block never reads "in, and then nothing".
    f.audio.setHostModulation(true);
    f.audio.feedDaxTxAudio(pcm, context);
    f.audio.feedDaxTxAudio(pcm, TxCoordinator::Context{});
    show("host modulation");
    check(feed().value("blocks_to_host_modulator").toInt() == 1 && dropped("no_tx_context") == 2
          && feed().value("packets_sent").toInt() == 1 && feed().value("blocks_in").toInt() == 6,
          "a host-modulated block counts its hand-off, and its refusal as no_tx_context");
    f.audio.setHostModulation(false);

    // Radio DAX route (transmit dax=1): a microphone over owns transmit.
    f.audio.setDaxTxUseRadioRoute(true);
    f.audio.setDaxTxMode(false);
    f.audio.setTransmitting(true);
    f.audio.feedDaxTxAudio(pcm, context);
    show("microphone over active");
    check(dropped("mic_voice_active") == 1
          && feed().value("last_drop").toString() == QLatin1String("mic_voice_active"),
          "audio fed during a microphone over is counted as mic_voice_active");
    f.audio.setTransmitting(false);

    // An oversized block is refused whole.
    f.audio.feedDaxTxAudio(QByteArray(2 * 1024 * 1024, '\0'), context);
    show("oversized block");
    check(dropped("input_rejected") == 1
          && feed().value("last_drop").toString() == QLatin1String("input_rejected"),
          "an oversized block is counted as input_rejected");
    f.audio.setDaxTxUseRadioRoute(false);

    // The built-in WSPR beacon owns the stream for its frame.
    f.audio.wsprBeacon()->start(WsprBeacon::Symbols{}, 1500.0, -20.0f);
    f.audio.feedDaxTxAudio(pcm, context);
    f.audio.wsprBeacon()->stop();
    show("WSPR beacon active");
    check(dropped("wspr_active") == 1
          && feed().value("last_drop").toString() == QLatin1String("wspr_active"),
          "audio fed while the WSPR beacon is sending is counted as wspr_active");

    // DAX bridge audio (Linux and macOS) is refused before feedDaxTxAudio()
    // while RADE owns transmit audio or the engine's DAX TX mode is off, and
    // each refusal is counted by reason.
    f.audio.setDaxTxMode(true);
    f.audio.setRadioTransmitting(true, false);
    const int bridgeSentBefore = feed().value("packets_sent").toInt();
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    check(feed().value("packets_sent").toInt() == bridgeSentBefore + 1
          && feed().value("last_outcome").toString() == QLatin1String("sent"),
          "DAX bridge audio with DAX TX mode on goes out as before");
    const int bridgeBlocksBefore = feed().value("blocks_in").toInt();
    f.audio.setDaxTxMode(false);
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    show("bridge audio, DAX TX mode off");
    check(dropped("dax_tx_mode_off") == 1 && feed().value("blocks_in").toInt() == bridgeBlocksBefore + 1
          && feed().value("packets_sent").toInt() == bridgeSentBefore + 1
          && feed().value("last_drop").toString() == QLatin1String("dax_tx_mode_off"),
          "DAX bridge audio while DAX TX mode is off is counted as dax_tx_mode_off");
    f.audio.setDaxTxMode(true);
    f.audio.setRadeMode(true);
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    f.audio.setRadeMode(false);
    show("bridge audio, RADE active");
    check(dropped("rade_active") == 1 && dropped("dax_tx_mode_off") == 1
          && feed().value("packets_sent").toInt() == bridgeSentBefore + 1,
          "DAX bridge audio while RADE owns transmit audio is counted as rade_active");
    f.audio.setDaxTxMode(false);
    f.audio.feedDaxBridgeTxAudio(QByteArray(), context);
    f.audio.setDaxTxMode(true);
    check(feed().value("blocks_in").toInt() == bridgeBlocksBefore + 2 && dropped("dax_tx_mode_off") == 1,
          "an empty bridge block is not counted");

    // A TCI client feeding the over owns the stream; other DAX audio yields.
    f.audio.feedTciTxAudio(pcm, context);
    const QJsonValue outcomeBeforeBridge = feed().value("last_outcome_seq");
    f.audio.feedDaxTxAudio(pcm, context);
    show("TCI audio active");
    check(dropped("tci_active") == 1 && feed().value("last_outcome_seq") == outcomeBeforeBridge,
          "DAX audio fed while a TCI client is feeding the over is counted as tci_active, not as its outcome");

    // Deselected again: the modem producers' own gate, and the final permit.
    f.action(QStringLiteral("release")); f.reply(f.writes.size() - 1); f.stream(false);
    const int notSelectedBefore = dropped("stream_not_selected");
    f.audio.sendModemTxAudio(pcm, context);
    check(dropped("stream_not_selected") == notSelectedBefore + 1,
          "a modem producer on a deselected stream is counted as stream_not_selected");
    AudioEngineRatesTestAccess::packet(f.audio, context);
    show("deselected again");
    check(dropped("packet_not_permitted") == 1
          && feed().value("last_drop").toString() == QLatin1String("packet_not_permitted"),
          "a built packet refused at the final stream permit is counted as packet_not_permitted");
    for (const QString& reason : feed().value("dropped").toObject().keys()) {
        check(dropped(qPrintable(reason)) >= 1, "every engine drop reason was exercised");
    }
    f.audio.setRadioTransmitting(false, false);
}

void packetRefusalsAndOversizedWarnings()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const auto operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const auto context = coordinator.mediaContext(producer, operation);
    f.stream(true);
    f.audio.setRadioTransmitting(true, true);
    f.audio.setDaxTxUseRadioRoute(true);

    const QByteArray oversized(2 * 1024 * 1024, '\0');
    oversizedWarnings = 0;
    const QtMessageHandler previous = qInstallMessageHandler(
        [](QtMsgType type, const QMessageLogContext&, const QString& message) {
            if (type == QtWarningMsg && (message.contains(QLatin1String("reason=input_rejected"))
                                         || message.contains(QLatin1String("rejected oversized DAX TX block")))) {
                ++oversizedWarnings;
            }
        });
    f.audio.feedDaxTxAudio(oversized, context);
    f.audio.feedDaxTxAudio(oversized, context);
    qInstallMessageHandler(previous);
    check(oversizedWarnings == 1, "two oversized blocks produce one warning per episode");

    QObject::connect(f.output.get(), &AetherSDR::FlexTxAudio::packetReady, &f.audio,
        [](const QByteArray&, const TxCoordinator::Context&, const DaxTxAudioPermit& permit) {
            permit.revoke();
        }, Qt::DirectConnection);
    f.audio.feedDaxTxAudio(QByteArray(512 * 2 * sizeof(float), '\0'), context);
    const QJsonObject feed = f.audio.daxTxFeedDiagnostics();
    check(feed.value("blocks_in").toInt() == 3 && feed.value("blocks_dropped").toInt() == 2
          && feed.value("packets_sent").toInt() == 1 && feed.value("packets_dropped").toInt() == 3
          && feed.value("dropped").toObject().value("packet_not_permitted").toInt() == 3,
          "revocation after the first of four packets counts three packets and no extra dropped input block");
    const QJsonObject chain = DaxTxChain::build(f.model.daxTxChainState(), feed);
    const QJsonObject audioStage = chain.value("stages").toArray().last().toObject();
    check(audioStage.value("detail").toString().contains(QLatin1String("3 packets dropped")),
          "the diagnostic describes a final permit refusal in packet units");
}

// A steady stream of identical drops logs once; a new reason, or audio getting
// through, starts a new episode.
void dropLogIsOncePerEpisode()
{
    DaxTxFeedCounters c;
    const auto gate = DaxTxFeedDrop::StreamNotSelected;
    const auto keyed = DaxTxFeedDrop::RadioNotTransmitting;
    check(c.noteDrop(gate, 0), "the first drop is logged");
    check(!c.noteDrop(keyed, 1000) && c.noteDrop(keyed, 6000),
          "a different reason is logged, but not inside the interval");
    bool repeats = false;
    for (qint64 ms = 10000; ms < 610000; ms += 10000) { repeats = c.noteDrop(keyed, ms) || repeats; }
    check(!repeats, "ten minutes of the same drop log nothing more");
    c.notePacketSent();
    check(c.noteDrop(keyed, 700000), "the same reason after audio got through is a new episode");
    check(c.drops(gate) == 1 && c.drops(keyed) == 63, "every drop is counted whether or not it is logged");
}

QJsonObject chainState(std::initializer_list<QPair<QString, QJsonValue>> overrides = {})
{
    QJsonObject state{
        {"connected", true}, {"applicable", true}, {"stream_id", "0x4a000001"},
        {"stream_created", true}, {"create_pending", false}, {"selection_known", true},
        {"selection_pending", false}, {"uncertain", false}, {"stream_selected", true},
        {"foreign_owner", ""}, {"dax_on", true}, {"radio_transmitting", true},
        {"radio_dax_route", true}};
    for (const auto& o : overrides) { state[o.first] = o.second; }
    return state;
}

// One verdict per first-missing stage, from state alone (#4640).
void chainNamesFirstMissingStage()
{
    const QJsonObject flowing{{"blocks_in", 40}, {"packets_sent", 160}, {"last_drop", ""},
                              {"last_outcome", "sent"}, {"last_outcome_seq", 2}, {"keyed_seq", 1}};
    const auto expect = [](const QJsonObject& chain, const char* stage, const char* inVerdict, const char* claim) {
        std::printf("    %s\n", qPrintable(chain.value("verdict").toString()));
        check(chain.value("first_missing").toString() == QLatin1String(stage)
              && chain.value("verdict").toString().contains(QLatin1String(inVerdict)), claim);
    };
    expect(DaxTxChain::build(chainState(), flowing), "", "all stages present",
           "a keyed, selected stream with packets sent has nothing missing");
    expect(DaxTxChain::build(chainState({{"stream_created", false}, {"stream_selected", false}}), flowing),
           "stream_created", "no DAX TX stream yet", "an absent stream is the first missing stage");
    expect(DaxTxChain::build(chainState({{"stream_created", false}, {"create_pending", true}}), flowing),
           "stream_created", "being created", "a stream in creation reads as pending, not as a fault");
    expect(DaxTxChain::build(chainState({{"stream_selected", false}}), flowing),
           "stream_selected", "not selected", "a deselected stream is the first missing stage");
    const QJsonObject foreign = DaxTxChain::build(
        chainState({{"stream_selected", false}, {"foreign_owner", "0x0badcafe"}}), flowing);
    expect(foreign, "stream_selected", "client 0x0badcafe holds", "a foreign owner is named in the verdict");
    expect(DaxTxChain::build(chainState({{"stream_created", false}, {"stream_selected", false},
                                         {"foreign_owner", "0x0badcafe"}}), flowing),
           "stream_created", "client 0x0badcafe holds the selected one",
           "with no stream of its own, the verdict names the client that holds the selected one");
    check(foreign.value("foreign_owner").toString() == QLatin1String("0x0badcafe"),
          "and reported as foreign_owner");
    expect(DaxTxChain::build(chainState({{"stream_selected", false}, {"uncertain", true}}), flowing),
           "stream_selected", "not confirmed", "an unconfirmed selection says so");
    expect(DaxTxChain::build(chainState({{"dax_on", false}}), flowing),
           "dax_source_on", "transmit dax=0", "the radio on its microphone is the first missing stage");
    expect(DaxTxChain::build(chainState({{"dax_on", false}, {"radio_dax_route", false}}), flowing),
           "", "all stages present", "transmit dax=0 is not a fault on the low-latency route");
    expect(DaxTxChain::build(chainState({{"radio_transmitting", false}}), flowing),
           "radio_transmitting", "in receive", "a radio in receive is the first missing stage");
    expect(DaxTxChain::build(chainState(), QJsonObject{{"blocks_in", 12}, {"packets_sent", 0},
                                                       {"blocks_dropped", 12}, {"last_drop", "mic_voice_active"},
                                                       {"last_outcome", "dropped"}, {"last_outcome_seq", 2},
                                                       {"keyed_seq", 1}}),
           "audio_reaching_radio", "dropped as mic_voice_active",
           "audio that arrived and was not sent names its last drop");
    // At rest after a TCI over: the engine is left on the radio DAX route and
    // the key-up has handed `transmit dax` back to 0. The next key-up sets the
    // flag itself, so it is not the fault and is not judged in receive.
    const QJsonObject atRest = DaxTxChain::build(
        chainState({{"dax_on", false}, {"radio_dax_route", true}, {"radio_transmitting", false}}), flowing);
    expect(atRest, "radio_transmitting", "in receive",
           "at rest with transmit dax=0 the verdict is the radio in receive, not the DAX flag");
    const QJsonObject restSource = atRest.value("stages").toArray().at(2).toObject();
    check(restSource.value("stage").toString() == QLatin1String("dax_source_on")
          && !restSource.value("judged").toBool() && restSource.value("ok").toBool()
          && restSource.value("detail").toString().contains(QLatin1String("not judged in receive"))
          && restSource.value("detail").toString().contains(QLatin1String("CAT, footswitch or MOX")),
          "and the DAX flag stage says it was not judged");
    const QJsonObject tciOnly{{"blocks_in", 0}, {"packets_sent", 0}, {"last_drop", ""},
        {"tci", QJsonObject{{"frames_in", 86}, {"frames_forwarded", 0}, {"last_drop", "not_tx_client"},
                            {"last_outcome", "dropped"}, {"last_outcome_seq", 1}}}};
    expect(DaxTxChain::build(chainState(), tciOnly), "audio_reaching_radio",
           "86 TCI frames arrived, none passed on; last drop: not_tx_client",
           "audio that stopped in the TCI layer names that layer's last drop");
    expect(DaxTxChain::build(chainState(), QJsonObject{}), "audio_reaching_radio", "no transmit audio has arrived",
           "no audio at all says so");
    check(!DaxTxChain::build(chainState({{"applicable", false}}), flowing).value("applicable").toBool()
          && !DaxTxChain::build(QJsonObject{}, flowing).value("applicable").toBool(),
          "a radio without DAX streams, or no radio, is not applicable");
    check(DaxTxChain::build(chainState({{"applicable", false}, {"can_transmit", false}}), flowing)
              .value("verdict").toString().contains(QLatin1String("cannot transmit"))
          && DaxTxChain::build(chainState({{"applicable", false}, {"can_transmit", true}}), flowing)
              .value("verdict").toString().contains(QLatin1String("without a DAX TX stream")),
          "a receive-only radio is told it cannot transmit, not that it needs no stream");
}

// DAX TX mode off is a specific refusal, even with a valid media context.
void chainNamesTheBridgeGate()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context context = coordinator.mediaContext(producer, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setDaxTxMode(false);
    f.audio.setRadioTransmitting(true, false);
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    const QJsonObject chain = DaxTxChain::build(chainState(), f.audio.daxTxFeedDiagnostics());
    std::printf("    keyed, bridge audio, DAX TX mode off: %s\n", qPrintable(chain.value("verdict").toString()));
    check(chain.value("first_missing").toString() == QLatin1String("audio_reaching_radio")
          && chain.value("verdict").toString().contains(QLatin1String("dropped as dax_tx_mode_off"))
          && !chain.value("verdict").toString().contains(QLatin1String("no transmit audio has reached AetherSDR")),
          "bridge audio stopped by DAX TX mode off is named, not reported as no audio");
    f.audio.setDaxTxMode(true);
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    check(DaxTxChain::build(chainState(), f.audio.daxTxFeedDiagnostics()).value("first_missing").toString().isEmpty(),
          "and bridge audio with the mode back on clears it");
    f.audio.setRadioTransmitting(false, false);
}

// Keep the owner thread idle until the gate or key has changed. The sender
// joins before each change, so the queue boundary needs no sleeps or races.
void queuedBridgeGates()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context context = coordinator.mediaContext(producer, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    const auto enqueue = [&](const TxCoordinator::Context& media) {
        std::thread sender([&] { f.audio.feedDaxBridgeTxAudio(pcm, media); });
        sender.join();
    };
    const auto drain = [&] {
        QCoreApplication::sendPostedEvents(&f.audio, QEvent::MetaCall);
        return f.audio.daxTxFeedDiagnostics();
    };
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setDaxTxMode(false);
    enqueue({});
    check(f.audio.daxTxFeedDiagnostics().value("blocks_in").toInt() == 0,
          "the sender leaves accounting to the engine thread");
    f.audio.setRadioTransmitting(true, true);
    QJsonObject feed = drain();
    check(feed.value("blocks_in").toInt() == 1
          && feed.value("dropped").toObject().value("dax_tx_mode_off").toInt() == 1
          && feed.value("last_drop").toString().isEmpty()
          && DaxTxChain::build(chainState(), feed).value("verdict").toString().contains(
              QLatin1String("no transmit audio has reached AetherSDR since the key-up")),
          "a receive-time refusal counts without supplying audio evidence for the new over");

    enqueue(context);
    f.audio.setRadioTransmitting(false, false);
    f.audio.setRadioTransmitting(true, true);
    feed = drain();
    check(feed.value("blocks_dropped").toInt() == 2 && feed.value("last_outcome_seq").toInteger() == 0,
          "a refusal queued across a re-key cannot set the next over's outcome");

    enqueue(context);
    f.audio.setDaxTxMode(true);
    feed = drain();
    check(f.packets.empty() && feed.value("dropped").toObject().value("dax_tx_mode_off").toInt() == 3
          && feed.value("last_drop").toString() == QLatin1String("dax_tx_mode_off"),
          "enabling DAX in the queue cannot release audio refused on arrival");
    enqueue(context);
    f.audio.setDaxTxMode(false);
    feed = drain();
    check(f.packets.empty() && feed.value("dropped").toObject().value("dax_tx_mode_off").toInt() == 4,
          "disabling DAX before delivery refuses a previously eligible block");

    f.audio.setDaxTxMode(true);
    enqueue(context);
    f.audio.setRadeMode(true);
    feed = drain();
    check(f.packets.empty() && feed.value("dropped").toObject().value("rade_active").toInt() == 1,
          "RADE taking ownership in the queue refuses the bridge block");
    enqueue(context);
    f.audio.setRadeMode(false);
    feed = drain();
    check(f.packets.empty() && feed.value("dropped").toObject().value("rade_active").toInt() == 2,
          "leaving RADE cannot release a bridge block refused on arrival");

    f.audio.setDaxTxMode(false);
    enqueue(context);
    f.audio.setDaxTxMode(true);
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    const QJsonObject sent = f.audio.daxTxFeedDiagnostics();
    feed = drain();
    check(f.packets.size() == 1 && feed.value("blocks_in").toInt() == 8
          && feed.value("blocks_dropped").toInt() == 7 && feed.value("last_outcome") == "sent"
          && feed.value("last_outcome_seq") == sent.value("last_outcome_seq"),
          "a delayed refusal counts once without replacing a newer send in the same over");
    f.audio.setRadioTransmitting(false, false);
}

// RADE's own modem audio and a program still writing to the DAX bridge, in one
// over: the bridge block is refused as rade_active, and RADE's over is healthy.
void chainIgnoresBridgeAudioUnderRade()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context context = coordinator.mediaContext(producer, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setDaxTxMode(true);
    f.audio.setRadeMode(true);
    f.audio.setRadioTransmitting(true, false);
    f.audio.setTransmitting(true);
    f.audio.sendModemTxAudio(pcm, context);
    const QJsonObject before = DaxTxChain::build(chainState(), f.audio.daxTxFeedDiagnostics());
    std::printf("    RADE over, modem block: %s\n", qPrintable(before.value("verdict").toString()));
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    const QJsonObject chain = DaxTxChain::build(chainState(), f.audio.daxTxFeedDiagnostics());
    std::printf("    RADE over, then a bridge block: %s\n", qPrintable(chain.value("verdict").toString()));
    check(before.value("first_missing").toString().isEmpty(), "fixture: RADE's own block reads as sent");
    check(chain.value("first_missing").toString().isEmpty(),
          "a bridge block refused under RADE does not fail RADE's over");
    check(f.audio.daxTxFeedDiagnostics().value("dropped").toObject().value("rade_active").toInt() == 1,
          "and it is still counted");
    f.audio.setTransmitting(false);
    f.audio.setRadioTransmitting(false, false);
    f.audio.setRadeMode(false);
}

// A RADE over that has sent nothing must not borrow the last over's good
// block: a bridge block refused as rade_active stamps no outcome.
void chainBridgeUnderRadeBorrowsNoOutcome()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context context = coordinator.mediaContext(producer, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setDaxTxMode(true);
    f.audio.setRadeMode(true);
    f.audio.setRadioTransmitting(true, false);
    f.audio.setTransmitting(true);
    f.audio.sendModemTxAudio(pcm, context);
    f.audio.setTransmitting(false);
    f.audio.setRadioTransmitting(false, false);
    f.audio.setRadioTransmitting(true, false);
    f.audio.setTransmitting(true);
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    const QJsonObject chain = DaxTxChain::build(chainState(), f.audio.daxTxFeedDiagnostics());
    check(!chain.value("first_missing").toString().isEmpty(),
          "a RADE over with only a refused bridge block does not read as sent");
    f.audio.setTransmitting(false);
    f.audio.setRadioTransmitting(false, false);
    f.audio.setRadeMode(false);
}

// A TCI over owns the outcome: bridge audio refused as tci_active during it is
// counted, but a healthy TCI over still reads as sent (#7827).
void chainIgnoresBridgeAudioDuringTciOver()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer tci = coordinator.registerProducer();
    const TxCoordinator::Producer bridge = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context tciContext = coordinator.mediaContext(tci, operation);
    const TxCoordinator::Context bridgeContext = coordinator.mediaContext(bridge, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setDaxTxMode(true);
    f.audio.setRadioTransmitting(true, false);
    f.audio.setTransmitting(true);
    f.audio.feedTciTxAudio(pcm, tciContext);
    f.audio.feedDaxBridgeTxAudio(pcm, bridgeContext);
    const QJsonObject chain = DaxTxChain::build(chainState(), f.audio.daxTxFeedDiagnostics());
    std::printf("    TCI over, then a bridge block: %s\n", qPrintable(chain.value("verdict").toString()));
    check(chain.value("first_missing").toString().isEmpty(),
          "a bridge block refused during a TCI over does not fail the TCI over");
    check(f.audio.daxTxFeedDiagnostics().value("dropped").toObject().value("tci_active").toInt() == 1,
          "and it is still counted");
    f.audio.setTransmitting(false);
    f.audio.setRadioTransmitting(false, false);
}

// With RADE on and the engine's DAX TX mode off together, a bridge block is
// still rade_active: RADE's own audio decides its over.
void chainNamesRadeFirstWithModeOff()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context context = coordinator.mediaContext(producer, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setDaxTxMode(false);
    f.audio.setRadeMode(true);
    f.audio.setRadioTransmitting(true, false);
    f.audio.setTransmitting(true);
    f.audio.sendModemTxAudio(pcm, context);
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    const QJsonObject feed = f.audio.daxTxFeedDiagnostics();
    const QJsonObject dropped = feed.value("dropped").toObject();
    check(DaxTxChain::build(chainState(), feed).value("first_missing").toString().isEmpty()
          && dropped.value("rade_active").toInt() == 1 && dropped.value("dax_tx_mode_off").toInt() == 0,
          "with RADE on and DAX TX mode off, a bridge block is rade_active and RADE's over stays healthy");
    f.audio.setTransmitting(false);
    f.audio.setRadioTransmitting(false, false);
    f.audio.setRadeMode(false);
}

// Both bridge gates are expected while a program plays all the time, so their
// lines are info under aether.dax, never warnings. Each reason gets its own
// engine: the drop log is rate-limited across reasons.
void bridgeGateDropLogsAtInfo(bool rade)
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context context = coordinator.mediaContext(producer, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setDaxTxMode(rade);
    f.audio.setRadeMode(rade);
    bridgeGateInfos = 0;
    bridgeGateWarnings = 0;
    QLoggingCategory::setFilterRules(QStringLiteral("aether.dax.info=true"));
    const QtMessageHandler previous = qInstallMessageHandler(
        [](QtMsgType type, const QMessageLogContext&, const QString& message) {
            if (!message.contains(QLatin1String("reason=rade_active"))
                && !message.contains(QLatin1String("reason=dax_tx_mode_off"))) {
                return;
            }
            bridgeGateInfos += type == QtInfoMsg;
            bridgeGateWarnings += type == QtWarningMsg || type == QtCriticalMsg;
        });
    f.audio.feedDaxBridgeTxAudio(pcm, context);
    qInstallMessageHandler(previous);
    QLoggingCategory::setFilterRules(QString());
    f.audio.setRadeMode(false);
    std::printf("    %s lines: %d info, %d warning\n", rade ? "rade_active" : "dax_tx_mode_off",
                bridgeGateInfos, bridgeGateWarnings);
    check(bridgeGateInfos == 1 && bridgeGateWarnings == 0,
          rade ? "a rade_active bridge drop logs one info line and no warning"
               : "a dax_tx_mode_off bridge drop logs one info line and no warning");
}

// A tci_active drop is expected while a TCI client transmits: it logs at info,
// like rade_active and dax_tx_mode_off, never as a warning (#7827).
void bridgeGateTciActiveLogsAtInfo()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer tci = coordinator.registerProducer();
    const TxCoordinator::Producer bridge = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context tciContext = coordinator.mediaContext(tci, operation);
    const TxCoordinator::Context bridgeContext = coordinator.mediaContext(bridge, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setDaxTxMode(true);
    // Keyed, so the TCI block itself is sent rather than logged as a drop
    // whose line would rate-limit the tci_active one.
    f.audio.setRadioTransmitting(true, false);
    f.audio.setTransmitting(true);
    f.audio.feedTciTxAudio(pcm, tciContext);
    bridgeGateInfos = 0;
    bridgeGateWarnings = 0;
    QLoggingCategory::setFilterRules(QStringLiteral("aether.dax.info=true"));
    const QtMessageHandler previous = qInstallMessageHandler(
        [](QtMsgType type, const QMessageLogContext&, const QString& message) {
            if (!message.contains(QLatin1String("reason=tci_active"))) {
                return;
            }
            bridgeGateInfos += type == QtInfoMsg;
            bridgeGateWarnings += type == QtWarningMsg || type == QtCriticalMsg;
        });
    f.audio.feedDaxBridgeTxAudio(pcm, bridgeContext);
    qInstallMessageHandler(previous);
    QLoggingCategory::setFilterRules(QString());
    f.audio.setTransmitting(false);
    f.audio.setRadioTransmitting(false, false);
    std::printf("    tci_active lines: %d info, %d warning\n", bridgeGateInfos, bridgeGateWarnings);
    check(bridgeGateInfos == 1 && bridgeGateWarnings == 0,
          "a tci_active bridge drop logs one info line and no warning");
}

// Only a TCI frame its over admits holds the bridge off. A frame that arrives
// with no live context (its over already closed) is dropped downstream as
// no_tx_context and must not open the tci_active window (#7827).
void tciFrameWithoutAnOverDoesNotHoldTheBridge()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer bridge = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context bridgeContext = coordinator.mediaContext(bridge, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setDaxTxMode(true);
    f.audio.feedTciTxAudio(pcm, TxCoordinator::Context{});
    f.audio.feedDaxBridgeTxAudio(pcm, bridgeContext);
    const int tciActive = f.audio.daxTxFeedDiagnostics().value("dropped").toObject().value("tci_active").toInt();
    std::printf("    TCI frame with no over, then a bridge block: tci_active %d\n", tciActive);
    check(tciActive == 0, "a TCI frame its over did not admit does not hold the bridge off");
}

// A TCI frame the WSPR beacon refuses is not TCI audio reaching the radio, so
// it must not open the tci_active window either: once the beacon's frame ends,
// bridge audio goes out at once rather than 200 ms later (#7827).
void tciFrameDuringWsprDoesNotHoldTheBridge()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer tci = coordinator.registerProducer();
    const TxCoordinator::Producer bridge = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context tciContext = coordinator.mediaContext(tci, operation);
    const TxCoordinator::Context bridgeContext = coordinator.mediaContext(bridge, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    const auto dropped = [&](const char* reason) {
        return f.audio.daxTxFeedDiagnostics().value("dropped").toObject().value(QLatin1String(reason)).toInt();
    };
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setRadioTransmitting(true, false);
    f.audio.wsprBeacon()->start(WsprBeacon::Symbols{}, 1500.0, -20.0f);
    f.audio.feedTciTxAudio(pcm, tciContext);
    f.audio.wsprBeacon()->stop();
    const auto packetsBefore = f.packets.size();
    f.audio.feedDaxTxAudio(pcm, bridgeContext);
    std::printf("    TCI frame during WSPR, then a bridge block: wspr_active %d, tci_active %d, packets +%zu\n",
                dropped("wspr_active"), dropped("tci_active"), f.packets.size() - packetsBefore);
    check(dropped("wspr_active") == 1, "a TCI frame during the WSPR beacon's frame is counted as wspr_active");
    check(dropped("tci_active") == 0 && f.packets.size() == packetsBefore + 1,
          "a TCI frame the WSPR beacon refused does not hold the bridge off");
}

// The counts run from app start. One good over must not hide a failing one:
// the audio stage is judged on the most recent block (#4640).
void chainJudgesTheLatestAudio()
{
    Fixture f;
    TxCoordinator coordinator([](const auto&, auto) {});
    const TxCoordinator::Actor actor = coordinator.registerActor({true, 0});
    const TxCoordinator::Producer producer = coordinator.registerProducer();
    const TxCoordinator::Operation operation = coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const TxCoordinator::Context context = coordinator.mediaContext(producer, operation);
    const QByteArray pcm(128 * 2 * sizeof(float), '\0');
    const auto verdict = [&](const char* when) {
        const QJsonObject chain = DaxTxChain::build(chainState(), f.audio.daxTxFeedDiagnostics());
        std::printf("    %s: %s\n", when, qPrintable(chain.value("verdict").toString()));
        return chain;
    };
    f.stream(false);
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    f.audio.setRadioTransmitting(true, false);
    check(verdict("keyed, nothing fed yet").value("first_missing").toString()
              == QLatin1String("audio_reaching_radio"),
          "before any audio the audio stage is the one missing");
    f.audio.feedDaxTxAudio(pcm, context);
    check(verdict("one good block").value("first_missing").toString().isEmpty()
          && f.audio.daxTxFeedDiagnostics().value("last_outcome").toString() == QLatin1String("sent"),
          "a block that went out reads as all stages present");
    for (int i = 0; i < 50; ++i) { f.audio.feedDaxTxAudio(pcm, TxCoordinator::Context{}); }
    const QJsonObject failing = verdict("then 50 blocks refused");
    const QJsonObject feed = f.audio.daxTxFeedDiagnostics();
    check(feed.value("packets_sent").toInt() == 1 && feed.value("blocks_dropped").toInt() == 50
          && feed.value("last_outcome").toString() == QLatin1String("dropped"),
          "the feed reports the last outcome and the dropped total");
    check(failing.value("first_missing").toString() == QLatin1String("audio_reaching_radio")
          && failing.value("verdict").toString().contains(QLatin1String("dropped as no_tx_context")),
          "a failing over after a good one names audio_reaching_radio and the drop reason");
    f.audio.feedDaxTxAudio(pcm, context);
    check(verdict("audio through again").value("first_missing").toString().isEmpty(),
          "audio getting through again clears it");

    // A new over that sends AetherSDR no audio is not judged by the last block
    // of the over before it.
    f.audio.setRadioTransmitting(false, false);
    f.audio.setRadioTransmitting(true, false);
    const QJsonObject silentOver = verdict("unkey, re-key, nothing fed");
    check(silentOver.value("first_missing").toString() == QLatin1String("audio_reaching_radio")
          && silentOver.value("verdict").toString().contains(QLatin1String("no transmit audio has reached AetherSDR since the key-up")),
          "a keyed over with no audio after a good one names audio_reaching_radio, not all stages present");
    f.audio.feedDaxTxAudio(pcm, context);
    check(verdict("then a good block").value("first_missing").toString().isEmpty(),
          "and its first good block clears it");

    // Nor by a block dropped in receive before the key-up.
    f.audio.setRadioTransmitting(false, false);
    f.audio.feedDaxTxAudio(pcm, context);
    check(f.audio.daxTxFeedDiagnostics().value("last_drop").toString() == QLatin1String("radio_not_transmitting"),
          "a trailing block at rest is dropped as radio_not_transmitting");
    f.audio.setRadioTransmitting(true, false);
    const QJsonObject staleDrop = verdict("re-key after a block dropped at rest");
    check(staleDrop.value("first_missing").toString() == QLatin1String("audio_reaching_radio")
          && staleDrop.value("verdict").toString().contains(QLatin1String("since the key-up"))
          && !staleDrop.value("verdict").toString().contains(QLatin1String("radio_not_transmitting")),
          "a drop from before the key-up is not given as this over's reason");

    // Nor by the TCI layer's drops in the over before.
    const auto tciCounters = std::make_shared<TciTxAudioCounters>();
    f.audio.setTciTxAudioCounters(tciCounters);
    f.audio.feedDaxTxAudio(pcm, context);
    (void)tciCounters->noteDrop(TciTxAudioDrop::Malformed, 0);
    check(verdict("keyed, TCI layer drops after a sent block").value("verdict").toString()
              .contains(QLatin1String("TCI layer dropped the transmit owner's frame as malformed")),
          "a TCI-layer drop in this over fails the audio stage with its reason");
    f.audio.setRadioTransmitting(false, false);
    f.audio.setRadioTransmitting(true, false);
    const QJsonObject staleTci = verdict("unkey, re-key, nothing this over");
    check(staleTci.value("first_missing").toString() == QLatin1String("audio_reaching_radio")
          && staleTci.value("verdict").toString().contains(QLatin1String("since the key-up"))
          && !staleTci.value("verdict").toString().contains(QLatin1String("malformed")),
          "the TCI layer's drops in the over before are not given as this over's reason");
    check(f.audio.daxTxFeedDiagnostics().value("keyed_seq").toInteger()
              > f.audio.daxTxFeedDiagnostics().value("last_outcome_seq").toInteger(),
          "the feed publishes the key-up's sequence number, newer than the last outcome");
    // A block goes out first: a second stamp would be newer than it.
    f.audio.feedDaxTxAudio(pcm, context);
    const qint64 keyedBefore = f.audio.daxTxFeedDiagnostics().value("keyed_seq").toInteger();
    f.audio.setRadioTransmitting(true, false);
    check(f.audio.daxTxFeedDiagnostics().value("keyed_seq").toInteger() == keyedBefore
          && verdict("a repeated transmit report").value("first_missing").toString().isEmpty(),
          "a repeated transmit report is not a new key-up");
    f.audio.setTciTxAudioCounters({});
    f.audio.setRadioTransmitting(false, false);

    // The TCI layer sits in front of the engine. A frame it dropped after the
    // engine's last good block makes that "sent" stale; an older drop, or a
    // client streaming without holding transmit, does not.
    const auto layered = [](qint64 engineSeq, const char* tciDrop, qint64 tciSeq) {
        return DaxTxChain::build(chainState(), QJsonObject{
            {"blocks_in", 40}, {"packets_sent", 160}, {"last_outcome", "sent"}, {"last_outcome_seq", engineSeq},
            {"tci", QJsonObject{{"frames_in", 90}, {"frames_forwarded", 40}, {"last_drop", tciDrop},
                                {"last_owner_drop", tciDrop},
                                {"last_owner_drop_seq", QLatin1String(tciDrop) == QLatin1String("not_tx_client") ? 0 : tciSeq},
                                {"last_outcome", "dropped"}, {"last_outcome_seq", tciSeq}}}});
    };
    const QJsonObject stale = layered(5, "tx_context_closed", 9);
    std::printf("    TCI dropped after the last sent block: %s\n", qPrintable(stale.value("verdict").toString()));
    check(stale.value("first_missing").toString() == QLatin1String("audio_reaching_radio")
          && stale.value("verdict").toString().contains(QLatin1String("TCI layer dropped the transmit owner's frame as tx_context_closed")),
          "a TCI-layer drop newer than the engine's last sent block fails the audio stage");
    check(layered(9, "tx_context_closed", 5).value("first_missing").toString().isEmpty(),
          "a TCI-layer drop older than the engine's last sent block does not");
    check(layered(5, "not_tx_client", 9).value("first_missing").toString().isEmpty(),
          "a client streaming without holding transmit does not fail another source's over");
    DaxTxFeedCounters engine;
    TciTxAudioCounters tciLayer;
    engine.notePacketSent();
    (void)tciLayer.noteDrop(TciTxAudioDrop::TxContextClosed, 0);
    QJsonObject realFeed = engine.toJson();
    realFeed["tci"] = tciLayer.toJson();
    check(tciLayer.toJson().value("last_outcome_seq").toInteger() > engine.toJson().value("last_outcome_seq").toInteger()
          && DaxTxChain::build(chainState(), realFeed).value("first_missing").toString()
                 == QLatin1String("audio_reaching_radio"),
          "the real counters order the two layers: a later TCI drop is the newer outcome");
    (void)tciLayer.noteDrop(TciTxAudioDrop::NotTxClient, 1);
    realFeed["tci"] = tciLayer.toJson();
    const QJsonObject interrupted = DaxTxChain::build(chainState(), realFeed);
    check(interrupted.value("first_missing").toString() == QLatin1String("audio_reaching_radio")
          && interrupted.value("verdict").toString().contains(QLatin1String("tx_context_closed")),
          "a non-owner frame cannot clear the transmit owner's newer fault");
    engine.notePacketSent();
    realFeed = engine.toJson();
    realFeed["tci"] = tciLayer.toJson();
    check(DaxTxChain::build(chainState(), realFeed).value("first_missing").toString().isEmpty(),
          "and a block sent after it clears the stage again");

    // A host hand-off between two reads cannot make packets_sent negative.
    DaxTxFeedCounters c;
    c.noteHostBlock();
    check(c.packetsSent() == 0 && c.toJson().value("packets_sent").toInt() == 0
          && c.toJson().value("last_outcome").toString() == QLatin1String("sent"),
          "a host-modulated block is not a sent packet, and counts as audio out");
}

// The model supplies that state; the bridge and the Slice Troubleshooting report publish the verdict.
void chainIsPublishedFromTheModel()
{
    Fixture f;
    check(f.model.daxTxChainState().value("stream_created").toBool() == false
          && DaxTxChain::build(f.model.daxTxChainState(), f.audio.daxTxFeedDiagnostics())
                 .value("first_missing").toString() == QLatin1String("stream_created"),
          "a fresh session's first missing stage is stream_created");
    f.stream(false);
    f.stream(true, QStringLiteral("0x0badcafe"), 0x4a000002);
    const QJsonObject state = f.model.daxTxChainState();
    check(state.contains(QLatin1String("can_transmit")) && state.value("can_transmit").toBool(),
          "the model state says whether the radio can transmit");
    std::printf("    model state: %s\n", QJsonDocument(state).toJson(QJsonDocument::Compact).constData());
    check(state.value("stream_created").toBool() && !state.value("stream_selected").toBool()
          && state.value("foreign_owner").toString() == QLatin1String("0x0badcafe"),
          "another client's selected dax_tx stream is reported as the foreign owner");
    const QJsonObject bridge = AutomationServerTestAccess::call(f.bridge, {{"cmd", "get"}, {"model", "daxtx"}});
    check(bridge.value("daxtx").toObject() == f.model.daxTxOwnershipSnapshot(),
          "the verdict sits beside the ownership snapshot and leaves it unchanged");
    const QJsonObject chain = bridge.value("txChain").toObject();
    std::printf("    get daxtx txChain: %s\n", qPrintable(chain.value("verdict").toString()));
    check(chain.value("first_missing").toString() == QLatin1String("stream_selected")
          && chain.value("verdict").toString().contains(QLatin1String("0x0badcafe"))
          && chain.value("feed").toObject().contains(QLatin1String("blocks_in")),
          "get daxtx carries the verdict, the foreign owner and the counters");
    const QJsonObject narrowed = AutomationServerTestAccess::call(
        f.bridge, {{"cmd", "get"}, {"model", "daxtx"}, {"property", "txChain"}});
    check(narrowed.value("ok").toBool() && narrowed.value("value").toObject() == chain,
          "the txChain property returns the verdict alone");
    const QJsonObject snapshot = f.model.troubleshootingSnapshot();
    check(snapshot.value("dax_tx").toObject().value("foreign_owner").toString() == QLatin1String("0x0badcafe"),
          "the troubleshooting snapshot carries the same state");
    // The Slice Troubleshooting report builds the verdict from that snapshot,
    // next to tx_route.
    const QJsonObject devices = DeviceDiagnostics::buildAudioDevicesSnapshot(&f.audio, snapshot);
    const QJsonObject reported = devices.value("tx_chain").toObject();
    std::printf("    audio_devices.tx_chain: %s\n", qPrintable(reported.value("verdict").toString()));
    check(devices.contains(QLatin1String("tx_route"))
          && reported.value("first_missing").toString() == QLatin1String("stream_selected")
          && reported.value("foreign_owner").toString() == QLatin1String("0x0badcafe")
          && reported.value("feed").toObject().contains(QLatin1String("blocks_in")),
          "the Slice Troubleshooting report carries tx_chain next to tx_route");
    check(DeviceDiagnostics::buildAudioDevicesSnapshot(nullptr, {}).value("tx_chain").toObject()
              .value("verdict").toString().contains(QLatin1String("no radio is connected")),
          "and without a radio it says so");
    f.action(QStringLiteral("take")); f.reply(0); f.stream(true);
    check(f.model.daxTxChainState().value("stream_selected").toBool(),
          "a radio-confirmed take reads as stream_selected");

    // Keyed with transmit dax=0 on the engine's low-latency route: both
    // readers must pass the engine's route in, or the flag reads as a fault.
    FlexStatusTestPeer::status(f.model, QStringLiteral("interlock"),
        {{QStringLiteral("state"), QStringLiteral("TRANSMITTING")},
         {QStringLiteral("tx_client_handle"), QStringLiteral("0x12345678")}});
    const QJsonObject keyedState = f.model.daxTxChainState();
    check(keyedState.value("radio_transmitting").toBool() && !keyedState.value("dax_on").toBool()
          && !f.audio.daxTxUseRadioRoute(),
          "keyed, transmit dax=0, low-latency route");
    const auto sourceStage = [](const QJsonObject& chain) {
        const QJsonObject source = chain.value("stages").toArray().at(2).toObject();
        std::printf("    dax_source_on: %s\n", qPrintable(source.value("detail").toString()));
        return source.value("stage").toString() == QLatin1String("dax_source_on")
            && source.value("judged").toBool() && source.value("ok").toBool();
    };
    check(sourceStage(AutomationServerTestAccess::call(f.bridge, {{"cmd", "get"}, {"model", "daxtx"}})
                          .value("txChain").toObject()),
          "get daxtx judges the DAX flag against the engine's route");
    check(sourceStage(DeviceDiagnostics::buildAudioDevicesSnapshot(&f.audio, f.model.troubleshootingSnapshot())
                          .value("tx_chain").toObject()),
          "and so does the Slice Troubleshooting report");

    FlexStatusTestPeer::status(f.model, QStringLiteral("transmit"), {{QStringLiteral("dax"), QStringLiteral("0")}});
    auto& tx = f.model.transmitModel();
    QObject::disconnect(&tx, &TransmitModel::controlRequested, nullptr, nullptr);
    quint64 ticket = 0;
    QObject observer;
    QObject::connect(&tx, &TransmitModel::controlRequested, &observer,
        [&](const TransmitControlRequest& request) { ticket = request.answerTicket; });
    f.model.acquireTransmitDax(RadioModel::DaxTxFlagHolder::Wspr);
    const auto source = [&](bool bridgeRead) {
        const QJsonObject result = bridgeRead
            ? AutomationServerTestAccess::call(f.bridge, {{"cmd", "get"}, {"model", "daxtx"}}).value("txChain").toObject()
            : DeviceDiagnostics::buildAudioDevicesSnapshot(&f.audio, f.model.troubleshootingSnapshot())
                  .value("tx_chain").toObject();
        return result.value("stages").toArray().at(2).toObject();
    };
    check(ticket != 0 && tx.daxOn() && !f.model.daxTxChainState().value("dax_on").toBool(true)
          && source(true).value("detail").toString().contains(QLatin1String("pending")),
          "an unanswered source request preserves the last radio report and is identified as pending");
    tx.handleControlAnswer(ticket, false);
    check(!f.model.daxTxChainState().value("dax_on").toBool(true)
          && !source(true).value("detail").toString().contains(QLatin1String("pending")),
          "a rejected DAX request cannot become a radio-confirmed setting");
    check(!source(true).value("ok").toBool(true) && !source(false).value("ok").toBool(true),
          "both reports require the radio DAX flag for WSPR on a low-latency engine default");
    FlexStatusTestPeer::status(f.model, QStringLiteral("transmit"), {{QStringLiteral("dax"), QStringLiteral("1")}});
    check(source(true).value("ok").toBool(), "a radio DAX-on report satisfies WSPR's source stage");
    FlexStatusTestPeer::status(f.model, QStringLiteral("transmit"), {{QStringLiteral("dax"), QStringLiteral("0")}});
    f.model.releaseTransmitDax(RadioModel::DaxTxFlagHolder::Wspr);
    check(source(true).value("ok").toBool(), "releasing the producer restores low-latency route diagnostics");
    DaxTxOwnershipTestAccess::disconnect(f.model);
    check(f.model.daxTxChainState().value("dax_on").isNull(),
          "a new session must obtain its own radio DAX observation");
}

// A DAX-audio key-up refused because this client's stream is deselected says
// so (#4640).
void deselectedStreamRefusalSaysWhy()
{
    const auto run = [](bool deselected, const char* claim) {
        Fixture f;
        if (deselected) { f.stream(false); }
        std::vector<QString> keys;
        f.backend->setTxCommandSinkForTest([&](const QString& command, const TxCoordinator::Command&) {
            keys.push_back(command);
            return true;
        });
        QStringList notices;
        QObject::connect(&f.model, &RadioModel::interlockNotificationRequested, &f.model,
                         [&](const QString& message, const QString&, const QString&) { notices << message; });
        const TxCoordinator::Producer producer = f.model.registerTxProducer(&f.audio);
        const TxCoordinator::Request first = producer.request();
        const bool keyed = f.model.setProducerTransmit(first, true, TransmitModel::PttSource::Dax);
        const TxCoordinator::Request second = producer.request();
        (void)f.model.setProducerTransmit(second, true, TransmitModel::PttSource::Dax);
        QCoreApplication::processEvents();
        std::printf("    stream %s: keyed=%d key commands=%zu notices=%lld \"%s\"\n",
                    deselected ? "deselected" : "absent", keyed, keys.size(),
                    static_cast<long long>(notices.size()),
                    notices.isEmpty() ? "" : qPrintable(notices.front()));
        check(!keyed && keys.empty(), "the DAX-audio key-up is still refused");
        check(deselected ? (notices.size() == 1 && notices.front().contains(QLatin1String("DAX TX stream"))
                            && notices.front().contains(QLatin1String("not selected")))
                         : notices.isEmpty(), claim);
        f.backend->setTxCommandSinkForTest({});
    };
    run(true, "a deselected stream's refusal names the DAX TX stream, once for a repeated key-up");
    run(false, "an absent stream, which a producer may still be creating, raises no notice");
}

// #8066: a FLEX-6500 reports an existing stream's tx= on a 5 s cycle, so its status can
// follow the command by almost that. In real time, since the guard is a real timer; the
// three radios wait together.
void selectionOutlastsTheStatusCycle()
{
    const auto wait = [](int milliseconds) {
        QEventLoop loop;
        QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
        loop.exec();
    };
    struct Beacon : Fixture {
        TxCoordinator::Producer producer;
        TxCoordinator::Request input;
        Beacon()
        {
            stream(false);
            producer = model.registerTxProducer(&audio);
            input = producer.request();
            check(model.prepareWsprTransmit(input) && writes.size() == 1, "the beacon selects the stream");
            reply(0);
        }
    };
    Beacon select;
    Beacon silent;
    Fixture release;
    release.stream(true);
    check(release.action(QStringLiteral("release")).value("ok").toBool(), "the operator deselects the stream");
    release.reply(0);

    wait(4700);
    check(select.input.valid(), "a beacon still waits for its status 4.7 s after the command");
    check(release.snapshot().value("pending").toBool(), "...and so does a release");
    select.stream(true);
    check(select.input.valid() && select.model.hasWsprTxStream(), "a status after 4.7 s arms the beacon");
    release.stream(false);
    const QJsonObject released = release.snapshot();
    check(!released.value("pending").toBool() && released.value("error").toString().isEmpty()
          && !released.value("owned").toBool(), "a status after 4.7 s completes a release");

    wait(4000);
    check(!silent.input.valid(), "without a status the selection still expires");
    silent.stream(true);
    check(!silent.input.valid() && !silent.model.hasWsprTxStream(), "a status after the deadline revives nothing");
}

// Silent while a take is in flight or its outcome is unconfirmed.
void pendingSelectionRefusalIsSilent()
{
    for (const bool timedOut : {false, true}) {
        Fixture f;
        f.stream(false);
        (void)f.action(QStringLiteral("take"));
        if (timedOut) { DaxTxOwnershipTestAccess::timeout(f.model); }
        QStringList notices;
        QObject::connect(&f.model, &RadioModel::interlockNotificationRequested, &f.model,
                         [&](const QString& message, const QString&, const QString&) { notices << message; });
        const TxCoordinator::Producer producer = f.model.registerTxProducer(&f.audio);
        const bool keyed = f.model.setProducerTransmit(producer.request(), true, TransmitModel::PttSource::Dax);
        QCoreApplication::processEvents();
        check(!keyed && notices.isEmpty(), timedOut
              ? "a refusal while selection is unconfirmed after a timeout raises no notice"
              : "a refusal while a take is in flight raises no notice");
    }
}

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("dax-tx-ownership-test"));
    qputenv("AETHER_AUTOMATION", "1");
    QCoreApplication app(argc, argv);
    check(settings.isValid(), "settings are isolated");
    hardwarePttBridge();
    softwarePttBridge();
    hardwarePttHandoff();
    ordering(false); ordering(true);
    failuresAndClients(); mediaAndSourceFlags(); lifecycle(); creationAndBusy();
    exactInputAndKeyFences(); cancellationAndMalformedStatus(); createOrderingAndGuardRefresh();
    creationKeepsTheNotedRequests();
    interruptBeforeDispatch(); catKeysWithForeignDaxStream(); moxKeysFlexDigitalMode();
    deselectedStreamRefusalSaysWhy(); pendingSelectionRefusalIsSilent();
    selectionOutlastsTheStatusCycle();
    feedDropsAreCountedByReason(); tciAudioOwnsTheStream(); packetRefusalsAndOversizedWarnings(); dropLogIsOncePerEpisode();
    chainNamesFirstMissingStage(); chainNamesTheBridgeGate(); chainIgnoresBridgeAudioUnderRade(); chainIgnoresBridgeAudioDuringTciOver();
    queuedBridgeGates(); chainBridgeUnderRadeBorrowsNoOutcome(); chainNamesRadeFirstWithModeOff();
    bridgeGateDropLogsAtInfo(true); bridgeGateDropLogsAtInfo(false);
    bridgeGateTciActiveLogsAtInfo(); tciFrameWithoutAnOverDoesNotHoldTheBridge();
    tciFrameDuringWsprDoesNotHoldTheBridge();
    chainJudgesTheLatestAudio(); chainIsPublishedFromTheModel();
    return failures ? 1 : 0;
}
