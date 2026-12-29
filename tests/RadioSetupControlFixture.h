#pragma once
#include "FlexCommandTestSupport.h"
#include "FlexSetupStatusTestSupport.h"

#include "core/backends/flex/CommandParser.h"
#include "core/backends/flex/FlexBackend.h"
#include "models/RadioModel.h"
#include "models/AetherPDModel.h"

#include <QStringList>
#include <memory>
#include <vector>

namespace AetherSDR {
class RadioSetupControlTestAccess {
public:
    static void installationModel(RadioModel& radio, std::unique_ptr<AetherPDInstallationModel> model);
    static void aetherPDTransport(RadioModel& radio, QNetworkAccessManager& network)
    { radio.m_aetherPDModel = std::make_unique<AetherPDModel>(network); }
    static void observe(RadioModel& radio, const RadioDelta& observation)
    { radio.applyRadioChanges(observation); }
    static void band(RadioModel& radio, int id)
    {
        radio.handleStatusForTest(QStringLiteral("transmit band %1").arg(id),
            {{QStringLiteral("band_name"), QStringLiteral("20m")},
             {QStringLiteral("rfpower"), QStringLiteral("37")}});
    }
    static void transverter(RadioModel& radio, int id)
    {
        FlexSetupStatusTestPeer::deliver(radio, QStringLiteral("xvtr %1").arg(id),
            {{QStringLiteral("name"), QStringLiteral("2m")},
             {QStringLiteral("rf_freq"), QStringLiteral("144")},
             {QStringLiteral("if_freq"), QStringLiteral("28")}});
    }
    static void status(RadioModel& radio, const QString& object, const QMap<QString, QString>& kvs)
    { radio.handleStatusForTest(object, kvs); }
    // A raw radio line through the real parser and the status ingress.
    static void line(RadioModel& radio, const QString& raw)
    { radio.deliverLineForTest(CommandParser::parseLine(raw)); }
    static void disconnected(RadioModel& radio) { radio.onDisconnected(); }
    static void serial(RadioModel& model, const QString& value) { model.m_lastInfo.serial = value; }
    static void replaceConnectionGeneration(RadioModel& radio) { ++radio.m_sessionGeneration; }
    static void transmitting(RadioModel& radio, bool active) { radio.m_radioTransmitting = active; }
    static void peer(RadioModel& radio, const QHostAddress& address) { radio.m_lastInfo.address = address; }
    static void identity(RadioModel& radio, const QString& serial, const QString& version)
    { radio.m_lastInfo.serial = serial; radio.m_version = version; }
    static void closing(RadioModel& radio, bool value) { radio.m_txSessionClosing = value; }
    static void retireBackend(RadioModel& radio) { radio.teardownBackend(); }
    static PanadapterModel* addPan(RadioModel& radio, const QString& id)
    {
        PanadapterModel* pan = new PanadapterModel(id, &radio);
        radio.m_panadapters[id] = pan;
        return pan;
    }
    static SliceModel* addSlice(RadioModel& radio, int id)
    {
        SliceModel* slice = new SliceModel(id, &radio);
        // Keep retired fixtures parent-owned so stale-object guards can be tested.
        if (SliceModel* old = radio.slice(id)) { radio.m_slices.removeOne(old); }
        radio.m_slices.append(slice);
        return slice;
    }
    static void pendingDisconnectState(RadioModel& radio)
    {
        radio.m_multiFlexContinuation = [] {};
        radio.m_pendingProfileLoadPanWrites.deferCenter(QStringLiteral("0x40000000"), 14.1);
    }
    static bool disconnectStateRetired(const RadioModel& radio)
    { return !radio.m_multiFlexContinuation && radio.m_pendingProfileLoadPanWrites.isEmpty(); }
};

// Recording injection, never a radio peer or an opened transport.
class RadioSetupTestBackend final : public InertSessionBackend<FlexBackend> {
public:
    bool live{true};
    bool accept{true};
    // Setup-sink commands starting with this are refused (as the profile-load
    // hold refuses slice writes); empty refuses nothing.
    QString refusePrefix;
    QStringList commands;
    std::vector<RadioSetupCompletion> replies;
    std::shared_ptr<bool> retired;
    bool isConnected() const override { return live; }
    ~RadioSetupTestBackend() override
    {
        if (retired) { *retired = true; }
    }
    void replyLast(const RadioSetupReply& reply)
    {
        if (replies.empty()) { return; }
        const RadioSetupCompletion callback = replies.back();
        callback(reply);
    }
    void acceptCalibrationPrelude()
    {
        replyLast({RadioSetupReply::Kind::Accepted, 0, {}});
        replyLast({RadioSetupReply::Kind::Accepted, 0, {}});
    }
    RadioSetupTestBackend()
    {
        setAdministrationCommandSinkForTest([this](const QString& command,
            const RadioControlCompletion& completion, const RadioControlFence& current,
            const std::function<void()>& written) {
            if (!live || !accept || !current || !current()) { return false; }
            commands.append(command);
            if (completion) { replies.push_back(completion); }
            if (written) { written(); }
            return true;
        });
        setModelProvider([] { return QStringLiteral("FLEX-6700"); });
        setServiceCommandSinkForTest([this](const QString& command, const RadioControlFence& current, CommandReply completion) {
            if (!live || !accept || (current && !current())) { return false; }
            commands.append(command);
            if (completion) {
                replies.push_back([completion](const RadioSetupReply& reply) { completion(reply.code, reply.message); });
            }
            return true;
        });
        setSetupCommandSinkForTest([this](const QString& command, const RadioSetupCompletion& completion) {
            if (!live || !accept) { return false; }
            if (!refusePrefix.isEmpty() && command.startsWith(refusePrefix)) { return false; }
            commands.append(command);
            if (completion) { replies.push_back(completion); }
            return true;
        });
    }
};

inline RadioSetupTestBackend* installRadioSetupBackend(RadioModel& radio)
{
    auto owned = std::make_unique<RadioSetupTestBackend>();
    RadioSetupTestBackend* backend = owned.get();
    radio.setBackendForTest(std::move(owned), QStringLiteral("flex"));
    QObject::connect(backend, &IRadioBackend::radioChanged, &radio,
        [&radio](const RadioDelta& delta) { RadioSetupControlTestAccess::observe(radio, delta); });
    return backend;
}

} // namespace AetherSDR
