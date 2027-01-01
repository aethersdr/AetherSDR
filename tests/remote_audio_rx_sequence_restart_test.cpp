// Flex retires per-ID packet history even without a model or registered sink.
// A live stream's gaps must still count across ordinary status refreshes.
// Pre-connect PC Audio toggles also leave RX creation retryable: a real model's
// connection records writes in memory and delivers replies through its ordinary
// commandResponse signal. No radio peer is connected.

#include "FlexStatusTestSupport.h"
#include "FlexCommandTestSupport.h"
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/SpeakerFrameQueue.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/flex/CommandParser.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexStatusIngress.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/backends/flex/RadioConnection.h"
#include "models/RadioModel.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QMutexLocker>
#include <QPair>
#include <QString>
#include <QThread>
#include <QVariant>
#include <QtEndian>

#include <cstdio>
#include <memory>

namespace AetherSDR {
class TxOperationIntegrationTestAccess {
public:
    static void recordCommands(RadioModel& radio, QList<QPair<quint32, QString>>& commands)
    {
        RadioConnection* connection = FlexCommandTestAccess::wire(radio);
        QMetaObject::invokeMethod(connection, [connection, &commands]() {
            connection->m_commandSinkForTest = [connection, &commands](quint32 seq, const QString& command) {
                if (connection->isConnected()) {
                    commands.append({seq, command});
                }
            };
        }, Qt::BlockingQueuedConnection);
    }
    static void connectTransport(RadioModel& radio)
    {
        FlexCommandTestAccess::wire(radio)->m_handle = 0x12345678u;
        FlexCommandTestAccess::wire(radio)->m_state.store(ConnectionState::Connected);
        FlexCommandTestAccess::establish(radio);
        FlexCommandTestAccess::session(radio);
        radio.m_guiClientRegistrationState.begin();
    }
    static void acceptGuiRegistration(RadioModel& radio)
    {
        radio.m_guiClientRegistrationState.complete(0, {});
    }
    static void drainCommands(RadioModel& radio)
    {
        QMetaObject::invokeMethod(FlexCommandTestAccess::wire(radio), [] {}, Qt::BlockingQueuedConnection);
    }
    static void reply(RadioModel& radio, quint32 seq, const QString& body)
    {
        RadioConnection* connection = FlexCommandTestAccess::wire(radio);
        QMetaObject::invokeMethod(connection, [connection, seq, body]() {
            emit connection->commandResponse(seq, 0, body);
        }, Qt::BlockingQueuedConnection);
        QCoreApplication::processEvents();
    }
    static void finish(RadioModel& radio)
    {
        FlexCommandTestAccess::wire(radio)->m_state.store(ConnectionState::Disconnected);
        QMetaObject::invokeMethod(FlexCommandTestAccess::wire(radio), [connection = FlexCommandTestAccess::wire(radio)]() {
            connection->m_commandSinkForTest = {};
        }, Qt::BlockingQueuedConnection);
    }
};

class VitaSequenceLossLogTestAccess {
public:
    template <typename Action>
    static void onWorker(PanadapterStream& stream, Action action)
    {
        auto run = [&] {
            if (stream.m_rxReorderNowForTest < 0) {
                stream.m_rxReorderNowForTest = 0;
            }
            action();
        };
        if (stream.thread() == QThread::currentThread()) {
            run();
        } else if (!QMetaObject::invokeMethod(&stream, run, Qt::BlockingQueuedConnection)) {
            qFatal("Cannot invoke the stream worker");
        }
    }

    static void flush(PanadapterStream& stream)
    {
        onWorker(stream, [&] {
            stream.m_rxReorderNowForTest += VitaRxReorder::kWaitMs;
            stream.flushRxReorder();
        });
    }

    static qsizetype queued(PanadapterStream& stream)
    {
        QMutexLocker lock(&stream.m_statsMutex);
        return stream.m_queuedAudioBytes;
    }

    static void feedMix(PanadapterStream& stream, quint32 streamId, int seq)
    {
        onWorker(stream, [&] {
            QByteArray packet(PanadapterStream::VITA49_HEADER_BYTES + 256, char(1));
            auto* raw = reinterpret_cast<uchar*>(packet.data());
            qToBigEndian<quint32>(0x38500000u | (quint32(seq & 15) << 16), raw);
            qToBigEndian<quint32>(streamId, raw + 4);
            qToBigEndian<quint32>(0x0123, raw + 12);
            stream.processDatagram(packet);
        });
    }

    static void feedMeter(PanadapterStream& stream, quint32 streamId, int seq)
    {
        onWorker(stream, [&] {
            QByteArray packet(PanadapterStream::VITA49_HEADER_BYTES + 4, '\0');
            auto* raw = reinterpret_cast<uchar*>(packet.data());
            qToBigEndian<quint32>(0x18000000u | (quint32(seq & 0x0F) << 16), raw);
            qToBigEndian<quint32>(streamId, raw + 4);
            qToBigEndian<quint32>(PanadapterStream::PCC_METER, raw + 12);
            qToBigEndian<quint16>(1, raw + PanadapterStream::VITA49_HEADER_BYTES);
            stream.processDatagram(packet);
        });
    }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) {
        ++g_failed;
    }
}

class Backend final : public IRadioBackend {
public:
    RadioCapabilities capabilities() const override { return {}; }
    bool ownsRxAudio() const override { return true; }
    void connectRadio(const RadioConnectRequest&) override { emit connected(); }
    void disconnectRadio() override { emit disconnected(); }
    bool isConnected() const override { return false; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&,
                   const TxCoordinator::Completion&) override {} // no TX transport
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
    std::unique_ptr<PanadapterStream> stream = std::make_unique<PanadapterStream>();
};

using Packets = VitaSequenceLossLogTestAccess;
constexpr quint32 kId = 0x04000008u;

void unrelatedBackend()
{
    RadioModel radio;
    auto backend = std::make_unique<Backend>();
    PanadapterStream* stream = backend->stream.get();  // no init(), no socket
    radio.setBackendForTest(std::move(backend), QStringLiteral("rtl"), stream);

    Packets::feedMeter(*stream, kId, 0);
    Packets::feedMeter(*stream, kId, 3);
    FlexStatusTestPeer::status(radio, QStringLiteral("stream 0x04000008 removed"), {});
    Packets::flush(*stream);
    report("model policy cannot retire another backend's packets", stream->packetErrorCount() == 2);
}

void backendRetirement()
{
    int relays = 0;
    FlexBackend flex;
    PanadapterStream& stream = *flex.panStream();
    FlexStatusIngress& ingress = *flex.statusIngress();
    const auto line = [](const QString& text) {
        return CommandParser::parseLine(QStringLiteral("S0|") + text);
    };
    const auto removal = line(QStringLiteral("stream 0x04000008 removed"));
    QObject::connect(&flex, &FlexBackend::streamStatusObserved, &flex,
                     [&](const StreamStatusDelta&) { ++relays; });
    auto feed = [&](int seq) { Packets::feedMeter(stream, kId, seq); };
    for (int seq : {15, 0, 0, 1, 4}) {
        feed(seq);
    }
    ingress.deliverForTest(line(QStringLiteral("stream 0x04000008 type=remote_audio_rx")));
    ingress.deliverForTest(line(QStringLiteral("stream 0x04000009 removed")));
    ingress.deliverForTest(line(QStringLiteral("stream 0 removed")));
    ingress.deliverForTest(line(QStringLiteral("stream invalid removed")));
    ingress.deliverForTest(line(QStringLiteral("tx_audio_stream 0x04000008 removed")));
    Packets::flush(stream);
    report("wrap and duplicate are harmless, unrelated status preserves loss",
           relays == 3 && stream.packetErrorCount() == 2);

    for (const auto& status : {removal, line(QStringLiteral("stream 0x04000008 removed=1")),
                              line(QStringLiteral("stream 0x04000008 in_use=0"))}) {
        feed(7);
        ingress.deliverForTest(status);
        feed(4);
        Packets::flush(stream);
    }
    report("all removal forms cancel pending gaps without a model",
           relays == 6 && stream.packetErrorCount() == 2);

    feed(8);
    emit flex.connection()->lineReceived(removal, ingress.epoch());
    ingress.beginSession();
    emit flex.connection()->lineReceived(removal, ingress.epoch());
    ingress.bind(flex.connection());
    QCoreApplication::sendPostedEvents(&ingress);
    int callbacks = 0;
    const auto retire = QObject::connect(&flex, &IRadioBackend::audioStreamChanged, &flex, [&] {
        ++callbacks;
        ingress.beginSession();
    });
    ingress.deliverForTest(removal);
    QObject::disconnect(retire);
    Packets::flush(stream);
    report("retired epochs, routes and reentrant audio status cannot retire a live gap",
           callbacks == 1 && relays == 6 && stream.packetErrorCount() == 5);

    QObject::connect(&flex, &FlexBackend::streamStatusObserved, &flex,
                     [&](const StreamStatusDelta& delta) {
        if (delta.removed && delta.streamId == kId) {
            feed(0);
            feed(3);
        }
    });
    emit flex.connection()->lineReceived(removal, ingress.epoch());
    QCoreApplication::sendPostedEvents(&ingress);
    Packets::flush(stream);
    report("the replacement started by a listener survives exactly one relay",
           relays == 7 && stream.packetErrorCount() == 7);
}

void pendingAudio()
{
    FlexBackend flex;
    PanadapterStream& stream = *flex.panStream();
    QObject device;
    int played = 0;
    auto queue = std::make_shared<SpeakerFrameQueue>(&device, [&](const PcmFrame&) { ++played; });
    flex.bindSpeakerPlayback(queue);
    // Use the worker fixture directly. An offline backend declines playback selection.
    stream.selectSpeakerStream(kId);
    Packets::feedMix(stream, kId, 0);
    QCoreApplication::sendPostedEvents(&device);
    Packets::feedMix(stream, kId, 2);
    Packets::feedMeter(stream, kId + 1, 0);
    Packets::feedMeter(stream, kId + 1, 3);
    report("audio is held for reordering", played == 1 && Packets::queued(stream) > 0);
    flex.statusIngress()->deliverForTest(
        CommandParser::parseLine(QStringLiteral("S0|stream 0x04000008 removed")));
    report("retirement releases held audio immediately", Packets::queued(stream) == 0);
    Packets::feedMix(stream, kId, 0);
    Packets::flush(stream);
    QCoreApplication::sendPostedEvents(&device);
    report("only replacement audio plays and the other stream's loss counts",
           played == 2 && stream.packetErrorCount() == 2 && Packets::queued(stream) == 0);
}

void headlessSpeaker()
{
    using Access = TxOperationIntegrationTestAccess;
    QList<QPair<quint32, QString>> commands;
    RadioModel radio;
    Access::recordCommands(radio, commands);
    Access::connectTransport(radio);
    Access::acceptGuiRegistration(radio);
    report("Flex speaker ownership does not exempt client recording from PC Audio",
           radio.backend()->ownsRxAudio() && !radio.canRecordWithoutPcAudio());
    QList<PcmFrame> mix;
    QList<PcmFrame> demod;
    QObject::connect(&radio, &RadioModel::backendAudioFrameReady, &radio,
                     [&](const PcmFrame& frame) { mix.append(frame); });
    QObject::connect(&radio, &RadioModel::rxDemodAudioReady, &radio,
                     [&](const PcmFrame& frame) { demod.append(frame); });
    const QString object = QStringLiteral("stream 0x04000008");
    auto status = [&](const QString& owner) {
        FlexStatusTestPeer::status(radio, object, {{QStringLiteral("type"), QStringLiteral("remote_audio_rx")},
                                           {QStringLiteral("client_handle"), owner}});
    };
    auto feed = [&](int seq) {
        VitaSequenceLossLogTestAccess::feedMix(*radio.panStream(), 0x04000008, seq);
        QCoreApplication::sendPostedEvents(radio.backend());
    };
    feed(0);
    report("unconfirmed audio cannot refresh liveness", mix.isEmpty() && radio.dataLiveness().audioMs < 0);
    status(QStringLiteral("0x12345678"));
    feed(0);
    status(QStringLiteral("0x12345678"));
    feed(1);
    report("one mix and one decoder tap share the same PCM and cursor",
           mix.size() == 2 && demod.size() == 2 && mix[0].firstSample() == 0
           && mix[1].firstSample() == 128 && mix[0].stream() == mix[1].stream()
           && mix[0].samples().constData() == demod[0].samples().constData()
           && radio.dataLiveness().audioMs >= 0);
    status(QStringLiteral("0x22222222"));
    FlexStatusTestPeer::status(radio, object, {{QStringLiteral("compression"), QStringLiteral("NONE")}});
    feed(2);
    report("conflicting client revokes delivery and freshness",
           mix.size() == 2 && !mix[0].current() && radio.dataLiveness().audioMs < 0);
    status(QStringLiteral("0x12345678"));
    feed(3);
    status(QStringLiteral("invalid"));
    feed(4);
    report("malformed owner revokes a selected mix", mix.size() == 3 && !mix[2].current());
    status(QStringLiteral("0x12345678"));
    feed(5);
    FlexStatusTestPeer::status(radio, object + QStringLiteral(" removed"), {});
    feed(6);
    report("readoption starts fresh and removal stops both taps",
           mix.size() == 4 && demod.size() == 4 && mix[3].firstSample() == 0
           && mix[3].stream() != mix[0].stream() && !mix[3].current());
    // A device consumer may drain while the backend owner is stalled.
    // Both bindings survive setup re-entry without duplicating delivery.
    QObject device;
    QList<PcmFrame> played;
    auto playback = std::make_shared<SpeakerFrameQueue>(&device, [&](const PcmFrame& frame) {
        played.append(frame);
    });
    report("the device queue replaces relayed playback",
           radio.backend()->bindSpeakerPlayback(playback) && radio.backend()->bindSpeakerPlayback(playback));
    status(QStringLiteral("0x12345678"));
    VitaSequenceLossLogTestAccess::feedMix(*radio.panStream(), 0x04000008, 0);
    QCoreApplication::sendPostedEvents(&device);
    report("playback does not wait for the model", played.size() == 1 && mix.size() == 4);
    QCoreApplication::sendPostedEvents(radio.backend());
    report("the backend reports the same block independently",
           mix.size() == 5 && played.size() == 1 && mix.last().stream() == played.last().stream()
           && mix.last().samples().constData() == played.last().samples().constData()
           && mix.last().producedNs() == played.last().producedNs());
    feed(1);
    playback->mute(true);
    feed(2);
    playback->mute(false);
    QCoreApplication::sendPostedEvents(&device);
    report("playback mute drops queued and incoming blocks without muting decoders",
           played.size() == 1 && demod.size() == 7);
    feed(3);
    QCoreApplication::sendPostedEvents(&device);
    report("resumed playback preserves the original cursor",
           played.size() == 2 && played.last().firstSample() == 3 * 128);
    feed(4);
    FlexStatusTestPeer::status(radio, object + QStringLiteral(" removed"), {});
    QCoreApplication::sendPostedEvents(&device);
    report("stream retirement revokes both device and model PCM",
           played.size() == 2 && !played.last().current() && !mix.last().current());
    status(QStringLiteral("0x12345678"));
    VitaSequenceLossLogTestAccess::feedMix(*radio.panStream(), 0x04000008, 0);
    FlexStatusTestPeer::status(radio, object, {{QStringLiteral("type"), QStringLiteral("dax_rx")},
                                       {QStringLiteral("client_handle"), QStringLiteral("0x12345678")}});
    FlexStatusTestPeer::status(radio, object, {{QStringLiteral("compression"), QStringLiteral("NONE")}});
    feed(1);
    QCoreApplication::sendPostedEvents(&device);
    report("reassignment to DAX retires both queues even after partial status",
           played.size() == 2 && demod.size() == 9 && radio.dataLiveness().audioMs < 0);
    playback->close();
    FlexStatusTestPeer::status(radio, object + QStringLiteral(" removed"), {});
    status(QStringLiteral("0x12345678"));
    demod.clear();
    // Hold the owner event loop while the worker delivers 512 ms of PCM.
    constexpr int kBlocks = 96;
    for (int i = 0; i < kBlocks; ++i) {
        VitaSequenceLossLogTestAccess::feedMix(*radio.panStream(), 0x04000008, i);
    }
    bool contiguous = demod.isEmpty();
    for (int i = 0; i < kBlocks; i += SpeakerFrameQueue::kMaxBatch) {
        QCoreApplication::sendPostedEvents(radio.backend());
    }
    contiguous = contiguous && demod.size() == kBlocks;
    for (qsizetype i = 0; i < demod.size(); ++i) {
        contiguous = contiguous && demod[i].firstSample() == quint64(i * 128)
            && demod[i].current() && demod[i].stream() == demod.first().stream();
    }
    report("a stalled owner preserves contiguous recording and decoder audio", contiguous);
    Access::drainCommands(radio);
    report("headless observation creates no speaker demand", commands.isEmpty());
    Access::finish(radio);
}

void preconnectAudioDoesNotBlockRegisteredReceive()
{
    RadioModel radio;
    QList<QPair<quint32, QString>> commands;
    using Access = TxOperationIntegrationTestAccess;
    Access::recordCommands(radio, commands);

    radio.createRxAudioStream();
    radio.removeRxAudioStream();
    radio.createRxAudioStream();
    Access::drainCommands(radio);
    QJsonObject state = radio.troubleshootingSnapshot()["radio"].toObject()["remote_audio_rx"].toObject();
    report("disconnected PC Audio toggles leave RX creation retryable",
           !state["create_pending"].toBool() && !state["remove_requested"].toBool());
    report("disconnected PC Audio emits no transport command", commands.isEmpty());

    Access::connectTransport(radio);
    radio.createRxAudioStream();
    Access::drainCommands(radio);
    state = radio.troubleshootingSnapshot()["radio"].toObject()["remote_audio_rx"].toObject();
    report("pending GUI registration leaves RX creation retryable",
           !state["create_pending"].toBool() && !state["remove_requested"].toBool());
    report("RX creation waits for accepted GUI registration", commands.isEmpty());

    Access::acceptGuiRegistration(radio);
    radio.createRxAudioStream();
    Access::drainCommands(radio);
    quint32 createSeq = 0;
    int createCount = 0;
    for (const QPair<quint32, QString>& command : commands) {
        if (command.second.startsWith(QStringLiteral("stream create type=remote_audio_rx "))) {
            createSeq = command.first;
            ++createCount;
        }
    }
    report("registered transport receives exactly one RX creation request", createCount == 1);
    if (createSeq != 0) {
        Access::reply(radio, createSeq, QStringLiteral("0x04000008"));
    }
    state = radio.troubleshootingSnapshot()["radio"].toObject()["remote_audio_rx"].toObject();
    report("successful creation response adopts our RX stream",
           state["stream_id_known"].toBool() && state["owned_by_us"].toBool()
           && !state["create_pending"].toBool() && !state["remove_requested"].toBool());
    Access::finish(radio);
}

QList<quint32> receiveCreateSequences(const QList<QPair<quint32, QString>>& commands)
{
    QList<quint32> sequences;
    for (const auto& command : commands) {
        if (command.second.startsWith(QStringLiteral("stream create type=remote_audio_rx "))) {
            sequences.append(command.first);
        }
    }
    return sequences;
}

bool removesStream(const QList<QPair<quint32, QString>>& commands, quint32 streamId)
{
    const QString prefix = QStringLiteral("stream remove ");
    for (const auto& command : commands) {
        if (!command.second.startsWith(prefix)) { continue; }
        bool ok = false;
        const quint32 removed = command.second.mid(prefix.size()).toUInt(&ok, 16);
        if (ok && removed == streamId) { return true; }
    }
    return false;
}

void lineOutOwnsReceiveWithoutPcPlayback()
{
    auto& settings = AppSettings::instance();
    const QVariant previous = settings.value("PcAudioEnabled", "True");
    for (bool pcPlaybackRemains : {false, true}) {
        settings.setValue("PcAudioEnabled", "False");
        RadioModel radio;
        radio.setLineOutPcAudioOffConsent(true);
        QList<QPair<quint32, QString>> commands;
        using Access = TxOperationIntegrationTestAccess;
        Access::recordCommands(radio, commands);
        Access::connectTransport(radio);
        Access::acceptGuiRegistration(radio);
        radio.setLineOutAudioRequested(true);
        Access::drainCommands(radio);
        const QList<quint32> initial = receiveCreateSequences(commands);
        report("recording alone starts exactly one RX allocation", initial.size() == 1);
        if (initial.size() != 1) { Access::finish(radio); continue; }
        radio.setLineOutAudioRequested(false);
        radio.setLineOutAudioRequested(true);
        radio.removeRxAudioStream();
        Access::drainCommands(radio);
        report("restored recording demand waits for the canceled allocation receipt",
               receiveCreateSequences(commands).size() == 1);
        Access::reply(radio, initial.first(), QStringLiteral("0x04000008"));
        QCoreApplication::processEvents(); // dispatch the queued replacement after cancellation
        Access::drainCommands(radio);
        const QList<quint32> replacements = receiveCreateSequences(commands);
        report("canceled recording allocation is cleaned and replaced exactly once",
               replacements.size() == 2 && removesStream(commands, 0x04000008u));
        if (replacements.size() != 2) { Access::finish(radio); continue; }
        Access::reply(radio, replacements.last(), QStringLiteral("0x04000009"));
        auto state = radio.troubleshootingSnapshot()["radio"].toObject()["remote_audio_rx"].toObject();
        report("replacement reply adopts the current recording stream",
               state["stream_id_known"].toBool() && state["owned_by_us"].toBool()
               && !state["create_pending"].toBool() && !state["remove_requested"].toBool());
        FlexStatusTestPeer::status(radio, QStringLiteral("stream 0x04000009"),
            {{QStringLiteral("type"), QStringLiteral("remote_audio_rx")},
             {QStringLiteral("client_handle"), QStringLiteral("0x12345678")}});
        Access::drainCommands(radio);
        state = radio.troubleshootingSnapshot()["radio"].toObject()["remote_audio_rx"].toObject();
        report("PC Audio off and restored status preserve the recording stream",
               state["stream_id_known"].toBool() && !state["remove_requested"].toBool());
        report("PC Audio preference stays off during recording",
               settings.value("PcAudioEnabled").toString() == "False");
        settings.setValue("PcAudioEnabled", pcPlaybackRemains ? "True" : "False");
        radio.setLineOutAudioRequested(false);
        Access::drainCommands(radio);
        state = radio.troubleshootingSnapshot()["radio"].toObject()["remote_audio_rx"].toObject();
        report("last recording listener releases only when PC playback does not need the stream",
               state["stream_id_known"].toBool() == pcPlaybackRemains
               && removesStream(commands, 0x04000009u) == !pcPlaybackRemains);
        Access::finish(radio);
    }
    settings.setValue("PcAudioEnabled", previous);
}

void lineOutRequiresConsentWhenPcAudioIsOff()
{
    auto& settings = AppSettings::instance();
    const QVariant previous = settings.value("PcAudioEnabled", "True");
    settings.setValue("PcAudioEnabled", "False");

    RadioModel radio;
    QList<QPair<quint32, QString>> commands;
    using Access = TxOperationIntegrationTestAccess;
    Access::recordCommands(radio, commands);
    Access::connectTransport(radio);
    Access::acceptGuiRegistration(radio);

    radio.setLineOutAudioRequested(true);
    Access::drainCommands(radio);
    int creates = 0;
    for (const auto& command : commands) {
        if (command.second.startsWith(QStringLiteral("stream create type=remote_audio_rx "))) {
            ++creates;
        }
    }
    report("Line Out does not open remote_audio_rx while PC Audio is off without consent",
           creates == 0 && !radio.lineOutAudioStreamDemanded());

    radio.setLineOutPcAudioOffConsent(true);
    Access::drainCommands(radio);
    quint32 createSeq = 0;
    for (const auto& command : commands) {
        if (command.second.startsWith(QStringLiteral("stream create type=remote_audio_rx "))) {
            ++creates;
            createSeq = command.first;
        }
    }
    report("explicit PC Audio-off consent starts the radio audio stream", creates == 1
           && radio.lineOutAudioStreamDemanded());
    if (createSeq != 0) { Access::reply(radio, createSeq, QStringLiteral("0x04000008")); }
    radio.setLineOutPcAudioOffConsent(false);
    Access::drainCommands(radio);
    report("withdrawing consent releases the stream and stops Line Out demand",
           removesStream(commands, 0x04000008u) && !radio.lineOutAudioStreamDemanded());
    Access::finish(radio);
    settings.setValue("PcAudioEnabled", previous);
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("remote-audio-rx-seq-restart"));
    QCoreApplication app(argc, argv);

    headlessSpeaker();
    preconnectAudioDoesNotBlockRegisteredReceive();
    lineOutOwnsReceiveWithoutPcPlayback();
    lineOutRequiresConsentWhenPcAudioIsOff();

    backendRetirement();
    pendingAudio();
    unrelatedBackend();

    RadioModel radio;
    PanadapterStream* stream = radio.panStream();
    const quint32 id = 0x04000008u;
    const QString object = QStringLiteral("stream 0x04000008");
    for (int seq = 0; seq < 3; ++seq) {
        VitaSequenceLossLogTestAccess::feedMeter(*stream, id, seq);
    }
    report("in-order packets count no error", stream->packetErrorCount() == 0);

    // The radio reports the stream; it keeps flowing, so a gap across the
    // status line is a real one.
    FlexStatusTestPeer::status(radio, object, {{QStringLiteral("type"), QStringLiteral("remote_audio_rx")},
                                       {QStringLiteral("compression"), QStringLiteral("none")}});
    VitaSequenceLossLogTestAccess::feedMeter(*stream, id, 5);  // 3..4 missing
    VitaSequenceLossLogTestAccess::flush(*stream);
    report("adopted: a gap in a stream still flowing counts", stream->packetErrorCount() == 2);
    VitaSequenceLossLogTestAccess::feedMeter(*stream, id, 6);

    // The radio removes it; the next stream with this id starts over.
    FlexStatusTestPeer::status(radio, object + QStringLiteral(" removed"), {});
    VitaSequenceLossLogTestAccess::feedMeter(*stream, id, 0);  // old instance ended at 6
    report("removed: a re-created stream's first packet counts no error",
           stream->packetErrorCount() == 2);

    VitaSequenceLossLogTestAccess::feedMeter(*stream, id, 4);  // 1..3 missing
    VitaSequenceLossLogTestAccess::flush(*stream);
    report("a real gap still counts", stream->packetErrorCount() == 5);

    std::printf("%s\n", g_failed ? "FAILED" : "PASSED");
    return g_failed ? 1 : 0;
}
