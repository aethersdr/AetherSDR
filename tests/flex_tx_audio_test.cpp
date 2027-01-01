// The production queued connection ends at an in-memory capture. Never call
// PanadapterStream::init here: no socket, audio device or peer is needed.
#include "core/AudioEngine.h"
#include "core/backends/AudioControlRequest.h"
#include "core/OpusCodec.h"
#include "models/RadioSession.h"
#include "TestSettingsProfile.h"
#include "core/backends/flex/FlexReceiveData.h"
#include "core/backends/flex/FlexTxAudio.h"
#include "core/backends/flex/PanadapterStream.h"
#include <QCoreApplication>
#include <QEvent>
#include <QJsonObject>
#include <QList>
#include <QtEndian>
#include <cstdio>
#include <cstring>
#include <memory>

namespace AetherSDR {
class FlexTxAudioTestAccess {
public:
    static void record(PanadapterStream& stream, QList<QByteArray>& packets)
    {
        stream.m_packetSinkForTest = [&packets](const QByteArray& packet) { packets.append(packet); };
    }

    static void install(RadioModel& model, const TxAudioSession& session)
    {
        model.m_txAudioSession = session;
        emit model.txAudioSessionChanged(session);
    }

    static void observe(RadioModel& model, const AudioStreamDelta& delta)
    {
        model.applyAudioStreamDelta(delta);
    }

    static void owner(RadioModel& model, const AudioStreamDelta& delta, quint32 handle)
    {
        model.reconcileMicrophoneRoute(delta, handle);
    }

    static void reset(RadioModel& model) { model.resetAudioControls(); }

    static bool captureReady(const AudioEngine& audio) { return audio.hasAnyTxStream(); }

    static void microphone(AudioEngine& audio, const QByteArray& pcm, const TxCoordinator::Context& context)
    {
        audio.deliverMicrophoneAudio(pcm, context);
    }
};
}

using namespace AetherSDR;
namespace {
constexpr quint32 kDax = 0x4a000001;
constexpr quint32 kMic = 0x4b000001;
int failures = 0;

void check(bool condition, const char* message)
{
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
    if (!condition) { ++failures; }
}

bool header(const QByteArray& packet, quint32 id, quint16 code, int count)
{
    if (packet.size() < 28) { return false; }
    const quint32 prefix = code == 0x8005 ? 0x38d00000 : 0x18d00000;
    return qFromBigEndian<quint32>(packet.constData()) ==
               (prefix | (quint32(count) << 16) | quint32((packet.size() + 3) / 4))
        && qFromBigEndian<quint32>(packet.constData() + 4) == id
        && qFromBigEndian<quint32>(packet.constData() + 8) == 0x1c2d
        && qFromBigEndian<quint32>(packet.constData() + 12) == (0x534c0000u | code)
        && packet.mid(16, 12) == QByteArray(12, '\0');
}

struct Fixture {
    QList<QByteArray> packets;
    FlexReceiveData transport{[](quint64) {}};
    PanadapterStream stream;
    RadioSession session;
    AudioEngine audio;
    TxCoordinator coordinator{[](const auto&, auto) {}};
    TxCoordinator::Producer microphone{coordinator.registerProducer(true)};
    TxCoordinator::Context voice{coordinator.mediaContext(microphone)};
    TxCoordinator::Producer producer{coordinator.registerProducer()};
    DaxTxAudioPermit grant{DaxTxAudioPermit::confirmed(kDax)};
    MicrophoneRoute mic{kMic, std::make_shared<std::atomic_bool>(true)};
    std::shared_ptr<FlexTxAudio> writer;

    Fixture()
    {
        FlexTxAudioTestAccess::record(stream, packets);
        session.bindTransmitAudio(audio);
        transport.begin();
        bind();
    }

    void bind()
    {
        writer = std::make_shared<FlexTxAudio>(transport.sessionLease(), &stream);
        FlexTxAudioTestAccess::install(session.radioModel(), {writer, mic});
        session.radioModel().daxTxAudioRouteChanged(kDax, grant);
    }

    void flush() { QCoreApplication::sendPostedEvents(&stream, QEvent::MetaCall); }
    void speak(const QByteArray& pcm) { FlexTxAudioTestAccess::microphone(audio, pcm, voice); }
};

void daxDelivery()
{
    Fixture f;
    const auto actor = f.coordinator.registerActor({true, 0});
    const auto op = f.coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const auto context = f.coordinator.mediaContext(f.producer, op);
    f.audio.setRadioTransmitting(true, false);
    const QByteArray sample = QByteArray::fromHex("3e800000bf000000");
    QByteArray stereo(128 * 8, '\0');
    for (int i = 0; i < 128; ++i) {
        const float pair[] = {0.25f, -0.5f};
        std::memcpy(stereo.data() + i * 8, pair, 8);
    }
    f.audio.feedTciTxAudio(stereo.first(127 * 8), context);
    f.audio.feedTciTxAudio(stereo.last(8) + stereo.repeated(16), context);
    check(f.packets.isEmpty(), "terminal dispatch is queued");
    f.flush();
    bool exact = f.packets.size() == 17;
    for (int i = 0; i < f.packets.size(); ++i) {
        exact &= header(f.packets[i], kDax, 0x03e3, i % 16)
            && f.packets[i].mid(28) == sample.repeated(128);
    }
    check(exact, "authorized TCI audio with radio TX readback preserves split input and sequence wrap");
    f.packets.clear();
    f.audio.feedTciTxAudio(stereo, context);
    f.grant.revoke();
    f.grant = DaxTxAudioPermit::confirmed(kDax);
    f.audio.setDaxTxAudioRoute(kDax, f.grant);
    f.audio.feedTciTxAudio(stereo, context);
    f.flush();
    check(f.packets.size() == 1 && header(f.packets.first(), kDax, 0x03e3, 2),
          "same-ID grant cannot admit a retired packet waiting for UDP");
    f.packets.clear();
    f.audio.setDaxTxUseRadioRoute(true);
    const float pair[] = {0.5f, 0.5f};
    const QByteArray monoInput(reinterpret_cast<const char*>(pair), sizeof(pair));
    f.audio.feedTciTxAudio(monoInput.repeated(127), context);
    f.audio.feedTciTxAudio(monoInput, context);
    f.flush();
    check(f.packets.size() == 1 && header(f.packets.first(), kDax, 0x0123, 3)
          && f.packets.first().mid(28) == QByteArray::fromHex("3fff").repeated(128),
          "split radio DAX input delivers 128 big-endian mono samples");
    f.packets.clear();
    f.audio.feedTciTxAudio(stereo, context);
    f.audio.setDaxTxUseRadioRoute(false);
    f.audio.feedTciTxAudio(stereo.first(127 * 8), context);
    f.audio.setDaxTxUseRadioRoute(true);
    f.audio.feedTciTxAudio(QByteArray(128 * 8, '\0'), context);
    f.flush();
    check(f.packets.size() == 1 && f.packets.first().mid(28) == QByteArray(256, '\0'),
          "switching routes twice fences both the old network event and partial input");
    f.packets.clear();
    f.audio.feedTciTxAudio(stereo, context);
    f.transport.rebind();
    f.bind();
    f.audio.feedTciTxAudio(stereo, context);
    f.flush();
    check(f.packets.size() == 1, "a rebind fences old events and registers one new writer");
    f.packets.clear();
    f.audio.feedTciTxAudio(stereo, context);
    (void)f.coordinator.cancel(actor, op);
    f.flush();
    check(f.packets.isEmpty(), "cancellation between packetization and UDP suppresses dispatch");
}

void completionAndAbort()
{
    Fixture f;
    const auto actor = f.coordinator.registerActor({true, 0});
    const auto op = f.coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const auto context = f.coordinator.mediaContext(f.producer, op);
    QList<quint64> finished;
    int barriers = 0;
    f.session.bindTransmitAudio(f.audio);
    QObject::connect(&f.audio, &AudioEngine::modemTxAudioFinished, [&] { ++barriers; });
    QObject::connect(&f.session.radioModel(), &RadioModel::txAudioFinished,
                     [&](quint64 token, int) { finished.append(token); });
    f.audio.setTransmitting(true);
    f.audio.sendModemTxAudio(QByteArray(128 * 8, '\0'), context);
    f.audio.finishModemTxAudio(7, context);
    f.flush();
    check(f.packets.size() == 1 && finished == QList<quint64>{7},
          "binding twice does not duplicate modem delivery or completion");
    (void)f.coordinator.cancel(actor, op);
    f.audio.finishModemTxAudio(8, context);
    check(barriers == 2 && finished == QList<quint64>{7},
          "audio still signals a cancelled barrier and the model rejects stale completion");
}

void sharedPacketCount()
{
    Fixture f;
    const auto actor = f.coordinator.registerActor({true, 0});
    const auto op = f.coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const auto context = f.coordinator.mediaContext(f.producer, op);
    f.writer->microphone(QByteArray(240 * 4, '\0'), f.voice, f.mic, false);
    f.writer->dax(QByteArray(128 * 8, '\0'), TxAudioOutput::Format::FloatStereo,
                  TxAudioSource::ClientLeveled, context, kDax, f.grant);
    f.writer->tick(0);
    f.flush();
#ifdef HAVE_OPUS
    check(f.packets.size() == 2 && header(f.packets.first(), kDax, 0x03e3, 0)
          && header(f.packets.last(), kMic, 0x8005, 1),
          "DAX and microphone share one sequence in dispatch order, independent of capture order");
#else
    check(f.packets.size() == 1 && header(f.packets.first(), kDax, 0x03e3, 0),
          "unavailable microphone codec consumes no DAX sequence number");
#endif
}

void microphoneOwnership()
{
    Fixture f;
    RadioModel& model = f.session.radioModel();
    const QByteArray frame(240 * 4, '\0');
    int host = 0;
    QObject::connect(&f.audio, &AudioEngine::txTransportPcmReady, [&] { ++host; });
    AudioStreamDelta unrelated;
    unrelated.streamId = kDax;
    unrelated.removed = true;
    FlexTxAudioTestAccess::observe(model, unrelated);
    AudioStreamDelta update;
    update.streamId = kMic;
    update.kind = AudioStreamKind::RemoteTransmit;
    FlexTxAudioTestAccess::observe(model, update);
    check(f.mic.current(), "partial microphone update and unrelated removal preserve the allocation");
    constexpr quint32 local = 0x1abc;
    update.clientHandle = local;
    FlexTxAudioTestAccess::observe(model, update);
    check(model.microphoneStreamReady(), "an unknown local handle does not invalidate the create reply");
    FlexTxAudioTestAccess::owner(model, update, local);
    update.clientHandle = 0;
    FlexTxAudioTestAccess::owner(model, update, local);
    check(model.microphoneStreamReady(), "a matching or unknown owner preserves the microphone route");
    for (int i = 0; i < 5; ++i) {
        AudioStreamDelta loss;
        loss.streamId = kMic;
        switch (i) {
        case 0: loss.removed = true; break;
        case 1: loss.invalidOwner = true; break;
        case 2: loss.orphaned = true; break;
        case 3: loss.kind = AudioStreamKind::RemoteReceive; break;
        case 4: loss.clientHandle = 0x12345678; break;
        }
        f.speak(frame);
        f.writer->tick(0);
        if (i == 4) {
            FlexTxAudioTestAccess::owner(model, loss, local);
        } else {
            FlexTxAudioTestAccess::observe(model, loss);
        }
        check(!f.mic.current(), "loss of microphone identity revokes the old allocation immediately");
        f.mic = {kMic, std::make_shared<std::atomic_bool>(true)};
        FlexTxAudioTestAccess::install(model, {f.writer, f.mic});
        f.flush();
    }
    check(f.packets.isEmpty(), "same-id replacement after a status change never revives pending audio");
    FlexTxAudioTestAccess::reset(model);
    f.speak(frame);
    check(!f.mic.current() && !host, "a detached Flex writer cannot redirect microphone audio to another backend");
    f.audio.setHostModulation(true);
    f.speak(frame);
    check(host == 1, "only an explicitly selected host modulator receives microphone PCM");
}

void captureReadiness()
{
    Fixture f;
    RadioModel& model = f.session.radioModel();
    f.audio.setDaxTxAudioRoute(0, DaxTxAudioPermit::blocked());
    f.audio.setTxAudioSession({});
    check(model.microphoneStreamReady() && !FlexTxAudioTestAccess::captureReady(f.audio),
          "PC selection sees the model allocation before the queued audio update");
    f.audio.setTxAudioSession({f.writer, f.mic});
    check(FlexTxAudioTestAccess::captureReady(f.audio), "capture accepts the published allocation");
    f.mic.revoke();
    check(!model.microphoneStreamReady() && !FlexTxAudioTestAccess::captureReady(f.audio),
          "both readers observe immediate revocation before a replacement is delivered");
}

void bridgeRequiresLocalContext()
{
    Fixture f;
    f.audio.setDaxTxMode(true);
    f.audio.setDaxTxUseRadioRoute(true);
    f.audio.setRadioTransmitting(true, false);
    const QByteArray block(128 * 8, '\0');
    f.audio.feedDaxBridgeTxAudio(block, {});
    f.flush();
    const auto feed = f.audio.daxTxFeedDiagnostics();
    check(f.packets.isEmpty() && feed.value(QStringLiteral("last_drop")).toString() == QStringLiteral("no_tx_context"),
          "radio TX readback and DAX selection alone do not grant a bridge producer intent");

    const auto actor = f.coordinator.registerActor({true, 0});
    const auto op = f.coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const auto context = f.coordinator.mediaContext(f.producer, op);
    f.audio.feedDaxBridgeTxAudio(block, context);
    f.flush();
    check(f.packets.size() == 1 && header(f.packets.first(), kDax, 0x0123, 0),
          "the same DAX bridge block reaches the writer with a live local operation");
    (void)f.coordinator.cancel(actor, op);
    f.audio.feedDaxBridgeTxAudio(block, context);
    f.flush();
    check(f.packets.size() == 1, "continuing radio TX cannot keep cancelled DAX media alive");
}

void refusedDaxPackets()
{
    Fixture f;
    const auto actor = f.coordinator.registerActor({true, 0});
    const auto op = f.coordinator.acquire(actor, TxCoordinator::monotonicMs()).operation;
    const auto context = f.coordinator.mediaContext(f.producer, op);
    const QByteArray block(129 * 8, '\0');
    const auto denied = f.writer->dax(block, TxAudioOutput::Format::FloatStereo,
        TxAudioSource::ClientLeveled, context, kDax, DaxTxAudioPermit::blocked());
    const auto tail = f.writer->dax(QByteArray(2, '\0'), TxAudioOutput::Format::Int16MonoBigEndian,
        TxAudioSource::ClientLeveled, context, kDax, DaxTxAudioPermit::blocked());
    check(denied.refused == 2 && tail.refused == 1, "refused DAX tails count in both sample formats");
    f.audio.setRadioTransmitting(true, false);
    f.audio.setTxAudioSession({});
    f.audio.feedTciTxAudio(block, context);
    f.flush();
    check(f.audio.daxTxFeedDiagnostics().value(QStringLiteral("packets_dropped")).toInt() == 2
          && f.packets.isEmpty(), "a missing writer counts lost packets on the selected route");
}

void encoderContinuity()
{
    Fixture f;
    OpusCodec reference;
    if (!reference.isValid()) { return; }
    QByteArray frame(240 * 4, '\0');
    for (int i = 0; i < frame.size(); ++i) { frame[i] = char(i % 97); }
    const QByteArray first = reference.encode(frame);
    const QByteArray second = reference.encode(frame);
    f.speak(frame + frame.left(4));
    f.writer->tick(0);
    f.flush();
    f.writer->clearMicrophone();
    f.speak(frame);
    f.writer->tick(10);
    f.flush();
    check(first != second && f.packets.size() == 2 && f.packets.first().mid(28) == first
          && f.packets.last().mid(28) == second, "key edges flush partial audio but retain encoder history");
    f.mic.revoke();
    f.mic = {kMic, std::make_shared<std::atomic_bool>(true)};
    f.audio.setTxAudioSession({f.writer, f.mic});
    f.speak(frame);
    f.writer->tick(20);
    f.flush();
    check(f.packets.size() == 3 && f.packets.last().mid(28) == first,
          "a new allocation starts a fresh encoder even when the stream id is reused");
}

void microphoneDelivery()
{
    Fixture f;
    const QByteArray frame(240 * 4, '\0');
    OpusCodec reference;
    int duplicates = 0;
    QObject::connect(&f.audio, &AudioEngine::txTransportPcmReady, [&] { ++duplicates; });
    f.speak(frame.first(239 * 4));
    f.writer->tick(0);
    f.flush();
    check(f.packets.isEmpty(), "partial microphone frame remains pending");
    f.speak(frame.last(4) + frame);
    f.writer->tick(10);
    f.flush();
#ifdef HAVE_OPUS
    check(reference.isValid(), "an Opus-enabled build has a working codec");
#endif
    if (!reference.isValid()) {
        check(f.packets.isEmpty() && duplicates == 0, "codec failure never redirects voice to DAX or host");
        return;
    }
    const QByteArray expected = reference.encode(frame);
    check(f.packets.size() == 1 && header(f.packets.first(), kMic, 0x8005, 0)
          && f.packets.first().mid(28) == expected && duplicates == 0,
          "continuous RX microphone uses one unpadded Opus packet without host duplication");
    f.writer->tick(19);
    f.flush();
    check(f.packets.size() == 1, "no microphone delivery before the next 10 ms deadline");
    f.writer->tick(20);
    f.mic.revoke();
    f.mic = {kMic, std::make_shared<std::atomic_bool>(true)};
    f.audio.setTxAudioSession({f.writer, f.mic});
    f.flush();
    check(f.packets.size() == 1, "new microphone allocation cannot revive queued old audio");
    f.speak(frame.repeated(22));
    f.writer->tick(30);
    f.writer->tick(150);
    f.flush();
    const auto stats = f.writer->pacing();
    check(f.packets.size() == 5 && stats.peak == 20 && stats.dropped == 2 && stats.catchUp == 2
          && header(f.packets.last(), kMic, 0x8005, 5), "overflow and bounded catch-up preserve pacing and sequence");
    f.writer->tick(160);
    f.transport.retire();
    f.writer->tick(170);
    f.flush();
    check(f.packets.size() == 5 && !f.writer->pacing().depth, "retirement fences both queued hops");
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("flex-tx-audio"));
    QCoreApplication app(argc, argv);
    daxDelivery();
    sharedPacketCount();
    microphoneOwnership();
    captureReadiness();
    bridgeRequiresLocalContext();
    refusedDaxPackets();
    encoderContinuity();
    microphoneDelivery();
    completionAndAbort();
    return failures ? 1 : 0;
}
