// The first transmit on a Flex that has no dax_tx stream yet (#8069), through the real
// AX.25 window, RX playback and voice keyer: each asks for the stream, waits for the
// radio to confirm it, and keys under its original request.
//
// AudioEngine runs on its own thread, as in the app: it learns the stream ID through a
// queued call, after RadioModel has it. A fake Flex; no socket is opened to a radio.

#include "FlexStatusTestSupport.h"
#include "FlexCommandTestSupport.h"
#include "FlexSliceStatusTestSupport.h"
#include "TestSettingsProfile.h"
#include "core/AudioEngine.h"
#include "core/GeneratedAudioTransmitter.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/RadioConnection.h"
#include "gui/Ax25HfPacketDecodeDialog.h"
#include "gui/RxPlaybackTransmitter.h"
#include "models/RadioModel.h"
#include "models/TransmitModel.h"
#include "models/VoiceKeyerController.h"

#include <QApplication>
#include <QEventLoop>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <memory>

namespace AetherSDR {
class TxOperationIntegrationTestAccess {
public:
    static void connected(RadioConnection& connection)
    {
        connection.m_handle.store(0x12345678);
        connection.m_commandSinkForTest = [](quint32, const QString&) {};
        connection.m_state.store(ConnectionState::Connected);
    }
};
struct Ax25DialogTestAccess {
    static void transmit(Ax25HfPacketDecodeDialog& dialog, const QString& text) { dialog.startTransmit(text); }
    static bool waiting(const Ax25HfPacketDecodeDialog& dialog) { return dialog.m_txPendingStream; }
};
}

using namespace AetherSDR;

namespace {

int failures = 0;
QStringList* logLines = nullptr;
QtMessageHandler forward = nullptr;

void check(bool ok, const QString& name)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", qPrintable(name));
    failures += !ok;
}

void captureLog(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (logLines) { *logLines << message; }
    if (forward && type != QtInfoMsg && type != QtDebugMsg) { forward(type, context, message); }
}

void wait(int milliseconds)
{
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec();
}

struct Radio {
    RadioModel model;
    QThread audioThread;
    AudioEngine* audio{new AudioEngine};
    FlexBackend* backend{nullptr};
    int keyed{0};
    QStringList notices;

    Radio()
    {
        audio->moveToThread(&audioThread);
        QObject::connect(&audioThread, &QThread::finished, audio, &QObject::deleteLater);
        audioThread.start();
        model.rebuildBackendForTest(QStringLiteral("flex"));
        backend = static_cast<FlexBackend*>(model.backend());
        RadioConnection* connection = backend->connection();
        QMetaObject::invokeMethod(connection, [connection] {
            TxOperationIntegrationTestAccess::connected(*connection);
        }, Qt::BlockingQueuedConnection);
        FlexCommandTestAccess::establish(model);
        FlexCommandTestAccess::bind(model, *backend);
        backend->setTxCommandSinkForTest([this](const QString& command, const TxCoordinator::Command&) {
            keyed += command == QLatin1String("xmit 1");
            return true;
        });
        // As MainWindow connects it: queued, because the engine is on its own thread.
        QObject::connect(&model, &RadioModel::daxTxAudioRouteChanged, audio, &AudioEngine::setDaxTxAudioRoute);
        QObject::connect(&model, &RadioModel::interlockNotificationRequested, &model,
                         [this](const QString& message, const QString&, const QString&) { notices << message; });
        applyFlexSliceStatus(model, 0, {{QStringLiteral("in_use"), QStringLiteral("1")},
            {QStringLiteral("client_handle"), QStringLiteral("0x12345678")},
            {QStringLiteral("tx"), QStringLiteral("1")}, {QStringLiteral("mode"), QStringLiteral("USB")},
            {QStringLiteral("RF_frequency"), QStringLiteral("14.200000")}});
        // A stream that came and went leaves the state of a session that never had one.
        status(QStringLiteral("0x4a000001"), false);
        FlexStatusTestPeer::status(model, QStringLiteral("stream 0x4a000001 removed"), {});
        while (FlexCommandTestAccess::takeFirstReply(model)) {}
    }
    ~Radio()
    {
        backend->setTxCommandSinkForTest({});
        audioThread.quit();
        audioThread.wait();
    }
    void status(const QString& id, bool selected)
    {
        FlexStatusTestPeer::status(model, QStringLiteral("stream ") + id, {
            {QStringLiteral("type"), QStringLiteral("dax_tx")},
            {QStringLiteral("client_handle"), QStringLiteral("0x12345678")},
            {QStringLiteral("tx"), selected ? QStringLiteral("1") : QStringLiteral("0")}});
    }
};

// One producer on one radio. `waiting` is its wait for the stream; `log` holds the
// reason it gives when it ends.
struct Producer {
    std::function<bool()> start;
    std::function<bool()> waiting;
    std::shared_ptr<void> owner;
};

Producer packet(Radio& radio, QStringList&)
{
    auto dialog = std::make_shared<Ax25HfPacketDecodeDialog>(radio.audio, &radio.model, nullptr);
    return {[dialog] { Ax25DialogTestAccess::transmit(*dialog, QStringLiteral("N0CALL>TEST:first")); return true; },
            [dialog] { return Ax25DialogTestAccess::waiting(*dialog); }, dialog};
}

Producer playback(Radio& radio, QStringList& reasons)
{
    struct Session {
        RxPlaybackTransmitter transmitter;
        TxCoordinator::Producer producer;
        explicit Session(Radio& r) : transmitter(&r.model, r.audio), producer(r.model.registerTxProducer(&transmitter)) {}
    };
    auto session = std::make_shared<Session>(radio);
    QObject::connect(&session->transmitter, &RxPlaybackTransmitter::finished, &session->transmitter,
                     [&reasons](bool, const QString& reason) { reasons << reason; });
    return {[session, &reasons] {
                QString why;
                const bool ok = session->transmitter.start(
                    QByteArray(RxPlaybackTransmitter::bytesForSeconds(2), '\0'), nullptr,
                    session->producer.request(), &why);
                if (!ok) { reasons << why; }
                return ok;
            },
            [session, &radio] { return session->transmitter.active() && radio.keyed == 0; }, session};
}

Producer voiceKeyer(Radio& radio, QStringList& reasons)
{
    auto controller = std::make_shared<VoiceKeyerController>(radio.model, radio.audio, nullptr);
    auto* transmitter = controller->findChild<GeneratedAudioTransmitter*>();
    if (!transmitter) { check(false, QStringLiteral("the voice keyer has a transmitter")); return {}; }
    QObject::connect(transmitter, &GeneratedAudioTransmitter::finished, transmitter,
        [&reasons](GeneratedAudioTransmitter::Outcome, const QString& reason) { reasons << reason; });
    return {[transmitter, &reasons] {
                QString error;
                const bool ok = transmitter->start(QByteArray(2 * 24000 * 8, '\0'), error);
                if (!ok) { reasons << error; }
                return ok;
            },
            [transmitter] { return transmitter->phase() == GeneratedAudioTransmitter::Phase::WaitingForStream; },
            controller};
}

enum class Radio6500 { ReplyFirst, StatusFirst, CreatedDeselected };

void firstTransmit(const QString& name, Producer (*make)(Radio&, QStringList&), Radio6500 order)
{
    const QString stream = QStringLiteral("0x4a000002");
    Radio radio;
    QStringList reasons;
    logLines = &reasons;
    {
        Producer producer = make(radio, reasons);
        while (FlexCommandTestAccess::takeFirstReply(radio.model)) {}
        reasons.clear();
        check(producer.start && producer.start() && producer.waiting(), name + QStringLiteral(": waits for a stream"));
        const auto create = FlexCommandTestAccess::takeFirstReply(radio.model);
        check(bool(create), name + QStringLiteral(": asks the radio for one"));
        if (order == Radio6500::StatusFirst) {
            radio.status(stream, true);
            if (create) { create(0, stream); }
        } else {
            if (create) { create(0, stream); }
            wait(400);   // longer than any producer's settle time before it keys
            check(producer.waiting() && radio.keyed == 0,
                  name + QStringLiteral(": still waits after the create reply, until the radio confirms"));
            radio.status(stream, order == Radio6500::ReplyFirst);
        }
        wait(500);
        const QString said = reasons.filter(QRegularExpression(QStringLiteral("abort|refused|not selected|no longer"))).join(" / ");
        if (order == Radio6500::CreatedDeselected) {
            check(!producer.waiting() && radio.keyed == 0 && said.contains(QLatin1String("not selected"))
                      && radio.notices.size() == 1,
                  name + QStringLiteral(": a stream created unselected ends it at once, saying why (%1)").arg(said));
        } else {
            check(radio.keyed == 1 && said.isEmpty(),
                  name + QStringLiteral(": keys once under its original request (%1)").arg(said));
        }
    }
    logLines = nullptr;
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("dax-tx-first-stream"));
    if (!settings.isValid()) { return 1; }
    QApplication app(argc, argv);
    QLoggingCategory::setFilterRules(QStringLiteral("aether.ax25.info=true"));
    forward = qInstallMessageHandler(captureLog);
    struct { const char* name; Producer (*make)(Radio&, QStringList&); } producers[] = {
        {"AX.25", packet}, {"RX playback", playback}, {"voice keyer", voiceKeyer}};
    struct { const char* name; Radio6500 order; } orders[] = {
        {"create reply first", Radio6500::ReplyFirst}, {"status first", Radio6500::StatusFirst},
        {"created unselected", Radio6500::CreatedDeselected}};
    for (const auto& producer : producers) {
        for (const auto& order : orders) {
            firstTransmit(QStringLiteral("%1, %2").arg(producer.name, order.name), producer.make, order.order);
        }
    }
    qInstallMessageHandler(forward);
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
