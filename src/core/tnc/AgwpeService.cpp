#include "core/tnc/AgwpeService.h"

#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/tnc/AgwpeServer.h"
#include "core/tnc/Ax25.h"
#include "models/TxController.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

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
    m_server->setChannelProvider([this] { return m_txSlice ? m_txSlice() : AgwpeTxSlice{}; });
    m_server->setOtherSessionCheck([this] { return otherSessionReason(); });
    m_server->setInboundOwner([this](const ax25::Address& call) { return inboundOwnerReason(call); });

    // Every AGWPE event also goes to the log file, not only the modem window.
    connect(this, &AgwpeService::activity, this, [](const QString& message) {
        qCInfo(lcAx25Link).noquote() << message;
    });
    connect(m_server, &AgwpeServer::transmitFrame, this, &AgwpeService::onServerTransmit);
    connect(m_server, &AgwpeServer::connectRequested, this, [this](const QString& peer) {
        // A dial is a deliberate act. If the client's transmit authority was
        // lost since it connected (an operator Stop, a radio session reset),
        // give it a fresh one rather than accept the dial and drop every frame.
        if (m_armed && m_server->hasClient() && (!m_controller || !m_controller->valid()))
            renewController();
        emit connectRequested(peer);
    });
    connect(m_server, &AgwpeServer::activity, this, &AgwpeService::activity);
    connect(m_server, &AgwpeServer::stateChanged, this, &AgwpeService::stateChanged);
    connect(m_server, &AgwpeServer::clientConnected, this, [this](const QString&) {
        if (m_controller)
            m_controller->invalidate();
        m_controller = m_factory ? m_factory() : std::shared_ptr<TxController>{};
    });
    // A dropped session's frames may still be waiting in the transmit queue
    // (CSMA can hold one for up to a minute). Invalidating the controller
    // voids their requests, so they never key on the new channel.
    connect(m_server, &AgwpeServer::sessionDropped, this, [this] { renewController(); });
    connect(m_server, &AgwpeServer::clientDisconnected, this, [this] {
        if (m_controller)
            m_controller->invalidate();
        m_controller.reset();
        m_queuedOn.reset();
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
    if (!armed) {
        // Frames already queued for the air carry requests minted from this
        // controller; invalidating it is what stops them keying after a disarm.
        renewController();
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

void AgwpeService::renewController()
{
    if (m_controller)
        m_controller->invalidate();
    m_controller = m_factory && m_server->hasClient() ? m_factory() : std::shared_ptr<TxController>{};
    m_queuedOn.reset();
}

void AgwpeService::channelChanged()
{
    m_server->channelChanged(); // a live session drops; sessionDropped renews
    if (!m_queuedOn)
        return;
    const AgwpeTxSlice now = m_txSlice ? m_txSlice() : AgwpeTxSlice{};
    const QString gate = agwpe::txSliceBlockReason(now);
    const QString changed = agwpe::channelChangeReason(*m_queuedOn, now);
    if (gate.isEmpty() && changed.isEmpty())
        return;
    emit activity(QStringLiteral("AGWPE: frames queued for the old channel will not be sent (%1).")
        .arg(gate.isEmpty() ? changed : gate));
    renewController();
}

void AgwpeService::modemTurnedOff()
{
    if (m_server->sessionActive())
        m_server->dropSession(QStringLiteral("the modem was turned off"));
    renewController();
}

void AgwpeService::setExternalTxPacing(std::function<bool()> channelBusy)
{
    m_server->setExternalTxPacing(std::move(channelBusy));
}

void AgwpeService::notifyTxStarted(const QByteArray& rawNoFcs) { m_server->notifyTxStarted(rawNoFcs); }
void AgwpeService::notifyTxCompleted(const QByteArray& rawNoFcs) { m_server->notifyTxCompleted(rawNoFcs); }
void AgwpeService::notifyTxDropped(const QByteArray& rawNoFcs) { m_server->notifyTxDropped(rawNoFcs); }

void AgwpeService::dropLinkFrame(const QByteArray& rawNoFcs, const QString& why)
{
    emit activity(QStringLiteral("AGWPE TX dropped: %1.").arg(why));
    // Queued: the link arms its timer after it hands the frame over.
    QTimer::singleShot(0, this, [this, rawNoFcs] { m_server->notifyTxDropped(rawNoFcs); });
}

void AgwpeService::setOtherSessionCheck(std::function<QString()> check)
{
    m_otherSession = std::move(check);
    emit stateChanged();
}

void AgwpeService::setInboundOwner(std::function<QString(const ax25::Address&)> owner)
{
    m_inboundOwner = std::move(owner);
    emit stateChanged();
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
        dropLinkFrame(rawNoFcs, QStringLiteral("transmit not allowed"));
        return;
    }
    if (!m_controller || !m_controller->valid()) {
        dropLinkFrame(rawNoFcs, QStringLiteral("no transmit authority for the client"));
        return;
    }
    const TxCoordinator::Request input =
        m_controller->captureProgram(TxController::Activity::Mox).request();
    if (!input.valid()) {
        dropLinkFrame(rawNoFcs, QStringLiteral("transmit authority not valid"));
        return;
    }
    // channelChanged() voids this frame if the channel changes before it keys.
    if (m_txSlice)
        m_queuedOn = m_txSlice();
    emit transmitFrame(rawNoFcs, input);
}

} // namespace AetherSDR
