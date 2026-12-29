#pragma once

#include "AetherPDTestNetwork.h"
#include "FlexDisplayStatusTestSupport.h"
#include "FlexCommandTestSupport.h"
#include "core/backends/flex/FlexBackend.h"
#include "models/RadioModel.h"
#include "models/AetherPDMeasurementModel.h"
#include "models/AetherPDOwnerKeyModel.h"
#include <functional>
#include <memory>
#include <utility>

namespace AetherSDR {
class SessionControlTestAccess {
public:
    static void install(RadioModel& model, Network& network, std::unique_ptr<AetherPDOwnerKeyModel> ownerKey = {})
    {
        std::unique_ptr<FlexBackend> backend = std::make_unique<InertSessionBackend<FlexBackend>>();
        FlexBackend* pointer = backend.get();
        model.setBackendForTest(std::move(backend), QStringLiteral("flex"));
        FlexCommandTestAccess::inject(model, pointer->connection());
        model.m_panStream = pointer->panStream();
        FlexCommandTestAccess::wire(model)->m_commandSinkForTest = [](quint32, const QString&) {};
        model.m_aetherPDModel = std::make_unique<AetherPDModel>(network, std::move(ownerKey));
    }
    static void measurement(RadioModel& model, Network& network)
    {
        model.m_aetherPDMeasurementModel = std::make_unique<AetherPDMeasurementModel>(model, network);
    }
    static void begin(RadioModel& model, quint32 handle = 7)
    {
        ++model.m_sessionGeneration;
        model.m_txSessionClosing = false;
        FlexCommandTestAccess::wire(model)->m_state.store(ConnectionState::Connected);
        FlexCommandTestAccess::wire(model)->m_handle.store(handle);
        model.m_sessionCommands = SessionCommandGuard::create();
        FlexCommandTestAccess::establish(model);
        FlexCommandTestAccess::session(model);
        model.m_guiClientRegistrationState.complete(0, {});
        model.m_clientInfoMap[handle].clientId = QStringLiteral("0D3EA0E8-B052-4AC6-9D32-D96918634469");
        model.m_lastInfo.address = QHostAddress(QStringLiteral("192.168.50.100"));
        model.m_lastInfo.serial = QStringLiteral("PD-TEST");
    }
    static PanadapterModel* pan(RadioModel& model, quint32 id, quint32 owner, int channel)
    {
        const QString key = QStringLiteral("0x%1").arg(id, 8, 16, QLatin1Char('0'));
        auto* pan = new PanadapterModel(key, &model);
        model.m_panadapters.insert(key, pan);
        pan->setClientHandle(QStringLiteral("0x%1").arg(owner, 8, 16, QLatin1Char('0')));
        pan->setCenterBandwidth(7.15, .2);
        applyPanReport(*pan, {{QStringLiteral("daxiq_channel"), QString::number(channel)}});
        emit model.panadapterAdded(pan);
        return pan;
    }
    static void retire(RadioModel& model) { model.resetSessionControls(); }
    static void changeGui(RadioModel& model)
    {
        model.m_clientInfoMap[7].clientId = QStringLiteral("replacement-gui");
        emit model.otherClientsChanged(0, {});
    }
    static void changeTransport(RadioModel& model) { ++FlexCommandTestAccess::wire(model)->m_sessionGeneration; }
    static void backendCommandSink(RadioModel& model, std::function<void(const QString&)> sink)
    {
        const RadioControlSession session = model.controlSession();
        static_cast<FlexBackend*>(model.m_backend.get())->setCommandSinkForTest(
            [&model, session, sink = std::move(sink)](const QString& command, FlexBackend::CommandReply) {
                if (!model.controlSessionCurrent(session)) { return false; }
                sink(command);
                return true;
            });
    }
};
}
