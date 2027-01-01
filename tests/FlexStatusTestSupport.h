#pragma once

#include "core/backends/MemoryWireCodec.h"
#include "core/backends/flex/CommandParser.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexStatusIngress.h"
#include "core/backends/flex/FlexSetupStatus.h"
#include "models/RadioModel.h"

#include <QMap>
#include <QString>
#include <QStringList>

namespace AetherSDR {

// Keep wire injection in tests. A Flex fixture runs the production decoders
// and the model's normal typed receivers, even with an injected backend.
class FlexStatusTestPeer {
public:
    static bool hasIngress(const RadioModel& model) { return ingress(model) != nullptr; }

    static quint64 beginSession(RadioModel& model)
    {
        FlexStatusIngress* decoder = ingress(model);
        model.m_statusEpoch = decoder ? decoder->beginSession() : 0;
        model.openObservationSession(model.m_statusEpoch);
        return model.m_statusEpoch;
    }

    static void line(RadioModel& model, const QString& raw)
    {
        deliver(model, CommandParser::parseLine(raw));
    }

    static void status(RadioModel& model, const QString& object, const QMap<QString, QString>& fields)
    {
        QStringList pairs;
        for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
            pairs << it.key() + u'=' + it.value();
        }
        // Preserve fixture fields containing spaces. For raw order-sensitive
        // objects (meter, GPS, profile lists, NTP), use line() instead.
        ParsedMessage message = CommandParser::parseLine(QStringLiteral("S00000000|") + object
            + (pairs.isEmpty() ? QString() : u' ' + pairs.join(u' ')));
        message.object = object;
        message.kvs = fields;
        deliver(model, message);
    }

private:
    static FlexStatusIngress* ingress(const RadioModel& model)
    {
        if (auto* flex = dynamic_cast<FlexBackend*>(model.m_backend.get())) {
            return flex->statusIngress();
        }
        if (model.m_flexBackend) {
            qFatal("Flex status fixture requires a backend installed with setBackendForTest()");
        }
        return nullptr;
    }

    static void deliver(RadioModel& model, const ParsedMessage& message)
    {
        if (FlexStatusIngress* decoder = ingress(model)) {
            decoder->deliverForTest(message);
            return;
        }
        // Non-Flex fixtures exercise shared model policy without a transport.
        if (message.type != MessageType::Status) { return; }
        if (const auto stream = FlexStatusIngress::streamStatus(message.object, message.kvs)) {
            model.applyStreamStatus(*stream);
        } else if (message.object == QLatin1String("interlock")) {
            model.applyInterlockStatus(FlexStatusIngress::interlockStatus(message.kvs));
        } else if (const auto memory = FlexStatusIngress::memoryStatus(message.object, message.kvs);
                   memory && model.usesLocalMemoryBank()) {
            model.applyMemoryChanges(MemoryWire::decodeStatus(memory->first, memory->second));
        }
    }
};

class FlexSetupStatusTestPeer {
public:
    // Through the backend's status ingress when the model has one, as a radio
    // line arrives; otherwise decoded here and stamped with the model's session.
    static void deliver(RadioModel& model, const QString& object, const QMap<QString, QString>& fields)
    {
        if (FlexStatusTestPeer::hasIngress(model)) {
            FlexStatusTestPeer::status(model, object, fields);
            return;
        }
        auto observation = decodeFlexSetupStatus(object, fields);
        if (!observation) { return; }
        // Without an ingress the session opens at connect, which a fixture skips.
        if (!model.m_observationSessionOpen) { FlexStatusTestPeer::beginSession(model); }
        observation->statusEpoch = model.m_observationEpoch;
        model.applySetupObservation(*observation);
    }
    static void reset(RadioModel& model) { model.resetSetupObservations(); }
    static void refreshLicense(RadioModel& model, const QDateTime& now)
    { model.refreshLicenseSubscription(now); }
    static void connectionError(RadioModel& model)
    { model.onConnectionError(QStringLiteral("timeout")); }
};

} // namespace AetherSDR
