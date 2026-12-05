#include "core/tnc/AgwpeService.h"

#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/tnc/AgwpeServer.h"
#include "core/tnc/Ax25.h"
#include "models/TxController.h"

#include <QJsonDocument>
#include <QJsonObject>

namespace AetherSDR {

namespace {
constexpr auto kSettingsKey = "AetherModemAgwpe";
}

AgwpeSettings AgwpeSettings::load()
{
    AgwpeSettings s;
    const QString json = AppSettings::instance().value(kSettingsKey, QString{}).toString();
    if (json.isEmpty())
        return s;
    const QJsonObject o = QJsonDocument::fromJson(json.toUtf8()).object();
    s.enabled = o.value("enabled").toBool(false);
    const int port = o.value("port").toInt(kDefaultPort);
    s.port = (port < kMinPort || port > kMaxPort) ? kDefaultPort : port;
    s.autoSetup = o.value("autoSetup").toBool(true);
    s.transmitAllowed = o.value("transmitAllowed").toBool(false);
    return s;
}

void AgwpeSettings::save() const
{
    const QJsonObject o{{QStringLiteral("enabled"), enabled},
                        {QStringLiteral("port"), port},
                        {QStringLiteral("autoSetup"), autoSetup},
                        {QStringLiteral("transmitAllowed"), transmitAllowed}};
    auto& settings = AppSettings::instance();
    settings.setValue(kSettingsKey,
                      QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    settings.save();
}

AgwpeService::AgwpeService(QObject* parent)
    : QObject(parent)
    , m_server(new AgwpeServer(this))
    , m_settings(AgwpeSettings::load())
{
    m_armed = m_settings.transmitAllowed;
    m_server->setTransmitAllowed(m_armed);
    m_server->setTransmitGate([this] { return transmitBlockReason(); });

    // Every AGWPE event also goes to the log file, not only the modem window.
    connect(this, &AgwpeService::activity, this, [](const QString& message) {
        qCInfo(lcAx25Link).noquote() << message;
    });
    connect(m_server, &AgwpeServer::transmitFrame, this, &AgwpeService::onServerTransmit);
    connect(m_server, &AgwpeServer::connectRequested, this, &AgwpeService::connectRequested);
    connect(m_server, &AgwpeServer::activity, this, &AgwpeService::activity);
    connect(m_server, &AgwpeServer::stateChanged, this, &AgwpeService::stateChanged);
    connect(m_server, &AgwpeServer::clientConnected, this, [this](const QString&) {
        if (m_controller)
            m_controller->invalidate();
        m_controller = m_factory ? m_factory() : std::shared_ptr<TxController>{};
    });
    connect(m_server, &AgwpeServer::clientDisconnected, this, [this] {
        if (m_controller)
            m_controller->invalidate();
        m_controller.reset();
    });
}

AgwpeService::~AgwpeService()
{
    if (m_controller)
        m_controller->invalidate();
}

bool AgwpeService::setEnabled(bool on)
{
    m_settings.enabled = on;
    m_settings.save();
    if (!on) {
        m_server->stop();
        return true;
    }
    return m_server->start(static_cast<quint16>(m_settings.port));
}

void AgwpeService::setPort(int port)
{
    if (port < AgwpeSettings::kMinPort || port > AgwpeSettings::kMaxPort)
        port = AgwpeSettings::kDefaultPort;
    if (port == m_settings.port)
        return;
    m_settings.port = port;
    m_settings.save();
    if (m_server->isListening()) {
        emit activity(QStringLiteral("AGWPE port changed to %1; restarting listener.").arg(port));
        m_server->start(static_cast<quint16>(port)); // start() stops first
    }
}

void AgwpeService::setAutoSetup(bool on)
{
    m_settings.autoSetup = on;
    m_settings.save();
}

void AgwpeService::shutdown()
{
    m_server->stop();
}

bool AgwpeService::isListening() const { return m_server->isListening(); }
QString AgwpeService::lastError() const { return m_server->lastError(); }

void AgwpeService::setTransmitArmed(bool armed)
{
    if (armed == m_armed)
        return;
    m_armed = armed;
    m_settings.transmitAllowed = armed;
    m_settings.save();
    m_server->setTransmitAllowed(armed);
    if (!armed && m_controller) {
        // Frames already queued for the air carry requests minted from this
        // controller; invalidating it is what stops them keying after a disarm.
        m_controller->invalidate();
        m_controller = m_factory ? m_factory() : std::shared_ptr<TxController>{};
    }
    emit activity(armed ? QStringLiteral("AGWPE: transmit allowed.")
                        : QStringLiteral("AGWPE: transmit not allowed."));
    emit armedChanged(armed);
    emit stateChanged();
}

void AgwpeService::setLinkProfile(const ax25::LinkTimingProfile& profile, int paclenOverride)
{
    m_server->setPaclenOverride(paclenOverride);
    m_server->setLinkProfile(profile);
}

bool AgwpeService::offerFrame(const QByteArray& rawNoFcs, bool fcsOk)
{
    if (!fcsOk)
        return false;
    const auto frame = ax25::Frame::decode(rawNoFcs);
    if (!frame || !m_server->claimsFrame(*frame))
        return false;
    m_server->onAirFrame(rawNoFcs);
    return true;
}

std::optional<agwpe::AutoSetup> AgwpeService::setupForConnect(double frequencyMhz,
                                                              const QStringList& radioModes) const
{
    if (!m_settings.autoSetup || frequencyMhz <= 0.0)
        return std::nullopt;
    return agwpe::recommendedSetup(frequencyMhz, radioModes);
}

QString AgwpeService::transmitBlockReason() const
{
    return agwpe::txSliceBlockReason(m_txSlice ? m_txSlice() : AgwpeTxSlice{});
}

QString AgwpeService::statusSummary() const
{
    const QString s = m_server->statusSummary();
    if (!m_server->isListening())
        return s;
    return s + QStringLiteral(" — ")
        + agwpe::txStatus(m_armed, m_txSlice ? m_txSlice() : AgwpeTxSlice{});
}

void AgwpeService::onServerTransmit(const QByteArray& rawNoFcs)
{
    if (rawNoFcs.isEmpty())
        return;
    // The server already refuses to originate traffic while disarmed; this
    // catches anything it emits during the disarm itself.
    if (!m_armed) {
        emit activity(QStringLiteral("AGWPE TX dropped: transmit not allowed."));
        return;
    }
    if (!m_controller || !m_controller->valid()) {
        emit activity(QStringLiteral("AGWPE TX dropped: no transmit authority for the client."));
        return;
    }
    const TxCoordinator::Request input =
        m_controller->captureProgram(TxController::Activity::Mox).request();
    if (!input.valid()) {
        emit activity(QStringLiteral("AGWPE TX dropped: transmit authority not valid."));
        return;
    }
    emit transmitFrame(rawNoFcs, input);
}

} // namespace AetherSDR
