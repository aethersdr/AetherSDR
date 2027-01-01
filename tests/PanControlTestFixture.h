#pragma once
#include "FlexStatusTestSupport.h"
#include "FlexCommandTestSupport.h"

#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/RadioConnection.h"
#include "models/RadioModel.h"
#include "FlexDisplayStatusTestSupport.h"

#include <QDateTime>
#include <QStringList>
#include <functional>
#include <memory>
#include <vector>

namespace AetherSDR {

class TxOperationIntegrationTestAccess {
public:
    static void identity(RadioModel& radio, RadioConnection& connection, FlexBackend* backend)
    {
        connection.m_handle = 0x71;
        FlexCommandTestAccess::inject(radio, &connection);
        radio.m_flexBackend = backend;
    }
    static void serial(RadioModel& radio, const QString& serial) { radio.m_lastInfo.serial = serial; }
    static void release(RadioModel& radio) { FlexCommandTestAccess::inject(radio, nullptr); }
    static void status(RadioModel& radio, const QString& object, const QMap<QString, QString>& values)
    { FlexStatusTestPeer::status(radio, object, values); }
    static int pending(const RadioModel& radio) { return radio.m_pendingPanCreations.size(); }
    static int history(const RadioModel& radio) { return radio.m_displayRetirements.size(); }
    static void retire(RadioModel& radio, const QString& id) { radio.retireDisplayResource(id); }
    static void settle(RadioModel& radio) { radio.settlePanCreations(); }
    static void newSession(RadioModel& radio) { ++radio.m_sessionGeneration; radio.settlePanCreations(); }
    static void disconnected(RadioModel& radio) { radio.onDisconnected(); }
    static void connected(RadioModel& radio) { radio.onConnected(); }
    static void resetAudio(RadioModel& radio) { radio.resetAudioControls(); }
    static int pendingAudio(const RadioModel& radio) { return radio.m_audioPending.size(); }
    static void audioTransport(RadioModel& radio, RadioConnection& connection, FlexBackend& backend,
                               std::function<void(quint32, const QString&)> writer)
    {
        connection.m_state.store(ConnectionState::Connected);
        connection.m_commandSinkForTest = std::move(writer);
        FlexCommandTestAccess::bind(radio, backend);
    }
    static void acceptGuiRegistration(RadioModel& radio)
    {
        radio.m_guiClientRegistrationState.begin();
        radio.m_guiClientRegistrationState.complete(0, {});
    }
    static void startRx(RadioModel& radio) { radio.createRxAudioStream(); }
    static void stopRx(RadioModel& radio) { radio.removeRxAudioStream(); }
    static void hold(RadioModel& radio) { radio.m_profileLoadRadioStateWriteHoldUntilMs = QDateTime::currentMSecsSinceEpoch() + 60000; }
    static void flush(RadioModel& radio)
    { radio.m_profileLoadRadioStateWriteHoldUntilMs = 0; radio.flushPendingProfileLoadPanWrites(); }
    static bool profileRecoveryArmed(const RadioModel& radio) { return radio.m_profileLoadRecoveryTimer.isActive(); }
    static void expireProfileRecovery(RadioModel& radio)
    { if (radio.m_profileLoadRecoveryTimer.isActive()) { radio.m_profileLoadRecoveryTimer.start(0); } }
};

// Records production encoder requests without binding or connecting a transport.
class RecordingPanBackend final : public InertSessionBackend<FlexBackend> {
public:
    struct Write { QString command; RadioControlCompletion completion; };
    std::vector<Write> writes;
    std::function<void(const QString&)> onWrite;
    bool admit{true};
    bool connected{true};
    bool isConnected() const override { return connected; }
    RecordingPanBackend()
    {
        setModelProvider([] { return QStringLiteral("FLEX-6700"); });
        setSetupCommandSinkForTest([this](const QString& command, const RadioControlCompletion& completion) {
            if (!admit) { return false; }
            writes.push_back({command, completion});
            const auto callback = onWrite;
            if (callback) { callback(command); }
            return true;
        });
        setAudioCommandSinkForTest([this](const QString& command, CommandReply reply, const AudioControlGuard& guard) {
            if (!admit || !guard.permits()) { return false; }
            writes.push_back({command, [reply](const RadioControlReply& result) {
                if (reply) { reply(result.code, result.message); }
            }});
            const auto callback = onWrite;
            if (callback) { callback(command); }
            return true;
        });
    }
    QStringList commands() const
    {
        QStringList result;
        for (const Write& write : writes) { result.append(write.command); }
        return result;
    }
    void answer(size_t index, const RadioControlReply& reply = {RadioControlReply::Kind::Accepted, 0, {}})
    {
        const RadioControlCompletion callback = writes.at(index).completion;
        if (callback) { callback(reply); }
    }
};

struct PanControlFixture {
    RadioConnection identity; // Unopened, used only for the client-handle value.
    RadioModel radio;
    RecordingPanBackend* backend{nullptr};
    PanControlFixture()
    {
        auto owned = std::make_unique<RecordingPanBackend>();
        backend = owned.get();
        radio.setBackendForTest(std::move(owned), QStringLiteral("flex"), backend->panStream());
        TxOperationIntegrationTestAccess::identity(radio, identity, backend);

    }
    ~PanControlFixture() { TxOperationIntegrationTestAccess::release(radio); }
    void status(const QString& object, const QMap<QString, QString>& values)
    { TxOperationIntegrationTestAccess::status(radio, object, values); }
    PanadapterModel* publish(const QString& id, const QString& waterfall = {})
    {
        QMap<QString, QString> values{{QStringLiteral("client_handle"), QStringLiteral("0x71")},
            {QStringLiteral("center"), QStringLiteral("14.1")}, {QStringLiteral("bandwidth"), QStringLiteral("0.2")}};
        if (!waterfall.isEmpty()) { values.insert(QStringLiteral("waterfall"), waterfall); }
        status(QStringLiteral("display pan %1").arg(id), values);
        return radio.panadapter(id);
    }
    void remove(const QString& id) { status(QStringLiteral("display pan %1 removed").arg(id), {}); }
    void clear() { backend->writes.clear(); backend->onWrite = {}; }
};

} // namespace AetherSDR
