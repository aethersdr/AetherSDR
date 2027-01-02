#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexLanSession.h"
#include "core/backends/flex/FlexWanSession.h"
#include "FlexSessionControls.h"
#include "FlexDspParameterWire.h"
#include "core/backends/TuneOutputPolicy.h"
#include "core/AppActivity.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaObject>
#include <QPointer>
#include <QRegularExpression>
#include <QThread>
#include <QStringView>
#include <QVersionNumber>

#include "core/AppSettings.h"
#include "core/FirmwareCurrency.h"  // publishedVersionIsStale() — the one freshness rule
#include "core/FirmwareStager.h"    // reads FlexRadio's published release list
#include "core/LogManager.h"
#ifdef Q_OS_LINUX
#include "core/backends/flex/FlexDesktopPd.h"
#endif
#include "core/backends/flex/RadioConnection.h"
#include "core/backends/flex/WanConnection.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/backends/flex/FlexReceiveData.h"
#include "core/SpeakerFrameQueue.h"
#include "core/backends/MemoryWireCodec.h"
#include "core/backends/StreamStatusDelta.h"
#include "core/backends/flex/FlexKvCarry.h"
#include "models/ModelCapabilities.h"

namespace AetherSDR {

// Shared present-only + ok-guarded Flex status carriers (#4070), used by the
// pan/slice/meter/transmit decoders below (one overloaded carry() family).
using namespace flexkv;

namespace {

struct DaxTxReplyState {
    DaxTxOwnershipCompletion completion;
    bool sinkReturned{false};
    bool received{false};
    bool finished{false};
    int code{0};
    QString body;
};

} // namespace

FlexBackend::FlexBackend(QObject* parent)
    : IRadioBackend(parent)
{
    // Own the wire objects + their worker threads. Order is load-bearing and
    // preserved verbatim from the former RadioModel ctor (#502): PanadapterStream
    // thread FIRST, then RadioConnection thread. Both objects are parentless and
    // moved onto their thread; the thread is this-parented.
    initializeReceiveData();
    m_networkThread = new QThread(this);
    m_networkThread->setObjectName("PanadapterStream");
    m_speaker = std::make_shared<SpeakerFrameQueue>(this, [this](const PcmFrame& frame) {
        if (isConnected() && !connectionClosing()) {
            emit audioFrameReady(frame);
        }
    }, &PcmFrame::clockNs, SpeakerFrameQueue::Delivery::Model, [](quint64 lost) {
        qCWarning(lcAudio) << "Flex RX dropped" << lost
                           << "audio blocks before recording and decoding";
    });
    m_panStream = new PanadapterStream(nullptr, m_receiveData, m_speaker);   // no parent — moved to thread
    m_panStream->moveToThread(m_networkThread);
    connect(m_networkThread, &QThread::started, m_panStream, &PanadapterStream::init);
    // The notice carries no cached grant. Readers always sample the current socket,
    // including if another bind completed while this wake was queued.
    connect(m_panStream, &PanadapterStream::receiveBufferApplied, this, [this] {
        if (isConnected()) { emit receiveBufferChanged(); }
    }, Qt::QueuedConnection);
    AetherSDR::startStreamThread(m_networkThread);   // High QoS; see AppActivity.h

    m_connThread = new QThread(this);
    m_connThread->setObjectName("RadioConnection");
    m_connection = new RadioConnection;   // no parent — moved to thread
    m_connection->moveToThread(m_connThread);
    connect(m_connThread, &QThread::started, m_connection, &RadioConnection::init);
    m_connThread->start();
    m_cwControls = std::make_unique<FlexCwControls>(m_panStream);
    m_statusIngress.bind(m_connection);
    // The ingress decodes every accepted line; its typed results are ours.
    connect(&m_statusIngress, &FlexStatusIngress::transmitChanged, this, &IRadioBackend::transmitChanged);
    // The receive buffer converts meter values with the definitions the
    // ingress decodes, so it learns each one before the model does.
    connect(&m_statusIngress, &FlexStatusIngress::meterDefined, this, [this](const MeterDef& definition) {
        if (m_receiveData) { m_receiveData->defineMeter(definition); }
        emit meterDefined(definition);
    });
    connect(&m_statusIngress, &FlexStatusIngress::meterRemoved, this, [this](int index) {
        if (m_receiveData) { m_receiveData->removeMeter(index); }
        emit meterRemoved(index);
    });
    connect(&m_statusIngress, &FlexStatusIngress::gpsChanged, this, &IRadioBackend::gpsChanged);
    connect(&m_statusIngress, &FlexStatusIngress::ntpSourceChanged, this, &IRadioBackend::ntpSourceChanged);
    connect(&m_statusIngress, &FlexStatusIngress::memoryChanged, this, &IRadioBackend::memoryChanged);
    connect(&m_statusIngress, &FlexStatusIngress::profileChanged, this, &IRadioBackend::profileChanged);
    connect(&m_statusIngress, &FlexStatusIngress::audioStreamChanged, this, &IRadioBackend::audioStreamChanged);
    connect(&m_statusIngress, &FlexStatusIngress::daxTxStreamChanged, this, &IRadioBackend::daxTxStreamChanged);
    connect(&m_statusIngress, &FlexStatusIngress::clientHandleReceived, this, &FlexBackend::clientHandleReceived);
    connect(&m_statusIngress, &FlexStatusIngress::radioMessageReceived, this, &FlexBackend::radioMessageReceived);
    connect(&m_statusIngress, &FlexStatusIngress::tuneOutputAvailabilityChanged,
            this, &FlexBackend::tuneOutputAvailabilityChanged);
    connect(&m_statusIngress, &FlexStatusIngress::fileUpdateReported, this, &FlexBackend::fileUpdateReported);
    connect(&m_statusIngress, &FlexStatusIngress::txBandChanged, this, &FlexBackend::txBandChanged);
    connect(&m_statusIngress, &FlexStatusIngress::streamStatusObserved, this,
            [this](const StreamStatusDelta& delta) {
        // A listener can start a replacement with the same ID during delivery.
        if (delta.object == StreamStatusDelta::Object::Stream && delta.streamId != 0 && delta.removed) {
            m_panStream->restartStreamSequence(delta.streamId);
        }
        emit streamStatusObserved(delta);
    });
    connect(&m_statusIngress, &FlexStatusIngress::spotStatusObserved, this, &FlexBackend::spotStatusObserved);
    connect(&m_statusIngress, &FlexStatusIngress::cwxStatusObserved, this, &FlexBackend::cwxStatusObserved);
    connect(&m_statusIngress, &FlexStatusIngress::graphicEqStatusObserved, this, &FlexBackend::graphicEqStatusObserved);
    connect(&m_statusIngress, &FlexStatusIngress::waveformStatusObserved, this, &FlexBackend::waveformStatusObserved);
    connect(&m_statusIngress, &FlexStatusIngress::amplifierChanged, this, &IRadioBackend::amplifierChanged);
    connect(&m_statusIngress, &FlexStatusIngress::tunerChanged, this, &IRadioBackend::tunerChanged);
    connect(&m_statusIngress, &FlexStatusIngress::unaddressedTunerStatus, this, &FlexBackend::unaddressedTunerStatus);
    connect(&m_statusIngress, &FlexStatusIngress::interlockStatusObserved, this, &FlexBackend::interlockStatusObserved);
    connect(&m_statusIngress, &FlexStatusIngress::notchChanged, this, &IRadioBackend::notchChanged);
    connect(&m_statusIngress, &FlexStatusIngress::notchRemoved, this, &IRadioBackend::notchRemoved);
    connect(&m_statusIngress, &FlexStatusIngress::displayObserved, &m_antennaIq,
            qOverload<const DisplayObservation&>(&FlexAntennaIqSource::filter));
    initializeDesktopPd();
    connect(&m_antennaIq, &FlexAntennaIqSource::displayObserved, this, &IRadioBackend::displayObserved);
    connect(&m_antennaIq, &FlexAntennaIqSource::displayObserved, this,
            qOverload<const DisplayObservation&>(&FlexBackend::noteDisplayLook));
    connect(&m_antennaIq, &FlexAntennaIqSource::swapped, this,
            [this](const QString& pan, const QString& waterfall, const QString& sourcePan, const QString& sourceWaterfall) {
        const auto number = [](const QString& id) { return id.toUInt(nullptr, 16); };
        m_panStream->swapDisplay({number(pan), number(waterfall), number(sourcePan), number(sourceWaterfall)});
    });
    connect(this, &IRadioBackend::connectionSessionStarting, this, [this] { m_displayLooks.clear(); });
    connect(&m_antennaIq, &FlexAntennaIqSource::sliceObserved, this, &IRadioBackend::sliceObserved);
    connect(&m_antennaIq, &FlexAntennaIqSource::lost, this, &IRadioBackend::antennaIqLost);
    connect(this, &IRadioBackend::connectionSessionStarting, &m_antennaIq, &FlexAntennaIqSource::sessionEnded);
    connect(this, &IRadioBackend::disconnected, &m_antennaIq, &FlexAntennaIqSource::sessionEnded);
    m_antennaIq.setSink([this](const QString& command, const RadioControlCompletion& reply) {
        return m_setupSink && m_setupSink(command, reply);
    });
    m_antennaIq.setClientHandleProvider([this] {
        return m_daxTxClientHandleProvider ? m_daxTxClientHandleProvider() : 0;
    });
    connect(&m_statusIngress, &FlexStatusIngress::dvkStatusObserved, this, &IRadioBackend::dvkStatusObserved);
    connect(&m_statusIngress, &FlexStatusIngress::navtexStatusObserved, this, &IRadioBackend::navtexStatusObserved);
    connect(&m_statusIngress, &FlexStatusIngress::radioStatusObserved, this, &FlexBackend::acceptRadioStatus);
    connect(&m_statusIngress, &FlexStatusIngress::setupStatusObserved, this, &IRadioBackend::setupStatusObserved);
    connect(&m_statusIngress, &FlexStatusIngress::tuneOutputSuppressionObserved,
            this, &IRadioBackend::tuneOutputSuppressionObserved);
    connect(&m_statusIngress, &FlexStatusIngress::cwStreamRemoved, this,
            [this](quint32 streamId) { if (m_cwControls) { m_cwControls->observeStreamRemoved(streamId); } });

    m_lanSession = std::make_unique<FlexLanSession>(m_connection, m_panStream, &m_statusIngress);
    m_wanSession = std::make_unique<FlexWanSession>(m_panStream, &m_statusIngress);
    initializeCommands();
    connect(m_wanSession.get(), &FlexWanSession::starting, this, &IRadioBackend::connectionSessionStarting);
    connect(m_wanSession.get(), &FlexWanSession::connected, this, &IRadioBackend::connected);
    // The radio reaps a disconnected client's streams itself, so session end
    // forgets the DAX channel ownership table without emitting removals
    // (#3305). Consumers re-acquire on their reconnect paths.
    connect(m_wanSession.get(), &FlexWanSession::disconnected, this, [this] {
        retireReceiveData();
        clearExtensionHandles();
        m_panStream->resetDaxChannelsForDisconnect();
        emit disconnected();
    });
    connect(m_wanSession.get(), &FlexWanSession::errorOccurred, this, &IRadioBackend::connectionError);
    connect(m_wanSession.get(), &FlexWanSession::refused, this, &IRadioBackend::connectionRefused);
    connect(m_wanSession.get(), &FlexWanSession::versionReceived, this, &IRadioBackend::connectionVersionReceived);
    connect(m_wanSession.get(), &FlexWanSession::certificateRequired, this, &IRadioBackend::connectionCertificateRequired);
    connect(m_wanSession.get(), &FlexWanSession::pingMeasured, this, &IRadioBackend::connectionPingMeasured);
    connect(m_lanSession.get(), &FlexLanSession::pingMeasured, this, &IRadioBackend::connectionPingMeasured);
    connect(m_lanSession.get(), &FlexLanSession::starting, this, &IRadioBackend::connectionSessionStarting);
    connect(m_lanSession.get(), &FlexLanSession::connected, this, &IRadioBackend::connected);
    connect(m_lanSession.get(), &FlexLanSession::disconnected, this, [this] {
        retireReceiveData();
        // Rule 6: the waveform's Closed is the last thing it reports, and it
        // precedes disconnected().
        closeWaveformSession(QStringLiteral("radio disconnected"));
#ifdef Q_OS_LINUX
        m_desktopPd->sessionEnded();
#endif
        clearExtensionHandles();
        m_panStream->resetDaxChannelsForDisconnect();
        emit disconnected();
    });
    connect(m_lanSession.get(), &FlexLanSession::errorOccurred, this, &IRadioBackend::connectionError);
    connect(m_lanSession.get(), &FlexLanSession::versionReceived, this, &IRadioBackend::connectionVersionReceived);
    connect(m_connection, &RadioConnection::independentPttStopped,
            this, [this](const TxStopEvidence& evidence) {
        if (isConnected() && evidence.valid()) {
            emit independentTxStopped(evidence);
        }
    });
}

void FlexBackend::selectReceiveAudioStream(quint32 streamId)
{
    // A late allocation or status cannot reopen the independent device
    // path during teardown. Zero must always revoke, even in the destructor.
    if (streamId && (!isConnected() || connectionClosing())) {
        streamId = 0;
    }
    m_panStream->selectSpeakerStream(streamId);
}

bool FlexBackend::bindSpeakerPlayback(std::weak_ptr<SpeakerFrameQueue> playback)
{
    m_panStream->setSpeakerPlayback(std::move(playback));
    return true;
}

DaxReceive* FlexBackend::daxReceive() const
{
    return m_panStream;
}

FlexBackend::~FlexBackend()
{
    // While the command path still exists: the transport's teardown sends
    // `waveform remove` through it.
    closeWaveformSession({}, /*report=*/false);
#ifdef Q_OS_LINUX
    m_desktopPd->disconnect(this);
    m_desktopPd->leaveRadio();
    delete std::exchange(m_desktopPd, nullptr);
#endif
    m_speaker->close();
    selectReceiveAudioStream(0);
    m_wanSession.reset();
    m_lanSession.reset();
    m_receiveData->close();
    m_cwControls.reset();
    // Sever our own lifecycle observation of the connection FIRST — as the old
    // ~RadioModel's earlier m_backend.reset() effectively did (the backend was
    // destroyed, auto-disconnecting these links, before the wire teardown ran).
    // Otherwise disconnectFromRadio below could re-emit connected/disconnected
    // through this half-destroyed backend. (#4058 review)
    m_statusIngress.unbind();
    if (m_connection) {
        disconnect(m_connection, nullptr, this, nullptr);
    }

    // Teardown in the exact #502 order the former RadioModel dtor used:
    // connection first (BlockingQueued disconnect → deleteLater → thread
    // quit/wait), then panStream (BlockingQueued stop → …).
    if (m_connection && m_connThread && m_connThread->isRunning()) {
        RadioConnection* connection = m_connection;
        QMetaObject::invokeMethod(connection, &RadioConnection::disconnectFromRadio,
                                  Qt::BlockingQueuedConnection);
        connection->deleteLater();
        m_connThread->quit();
        m_connThread->wait(3000);
    } else {
        delete m_connection;
    }
    if (m_connThread && m_connThread->isRunning()) {
        m_connThread->quit();
        m_connThread->wait(3000);
    }
    m_connection = nullptr;

    if (m_panStream && m_networkThread && m_networkThread->isRunning()) {
        PanadapterStream* panStream = m_panStream;
        QMetaObject::invokeMethod(panStream, &PanadapterStream::stop,
                                  Qt::BlockingQueuedConnection);
        panStream->deleteLater();
        m_networkThread->quit();
        m_networkThread->wait(3000);
    } else {
        delete m_panStream;
    }
    if (m_networkThread && m_networkThread->isRunning()) {
        m_networkThread->quit();
        m_networkThread->wait(3000);
    }
    m_panStream = nullptr;
}

void FlexBackend::setCwControlSinkForTest(FlexCwControls::ControlSink sink)
{
    m_cwControls->setControlSink(std::move(sink));
}
ReceiveDispatch FlexBackend::requestCwControl(const CwControlRequest& request,
                                             const TxCoordinator::Command& command)
{
    return m_cwControls->request(request, command);
}
void FlexBackend::prepareCwTransport(quint32 handle, const RadioControlFence& current)
{
    m_cwControls->prepare(handle, current);
}
void FlexBackend::retireCwTransport() { m_cwControls->retire(); }
ReceiveDispatch FlexBackend::requestLocalPtt(const RadioControlCompletion& completion,
                                            const RadioControlFence& current)
{
    return m_cwControls->requestLocalPtt(completion, current);
}

void FlexBackend::setCommandSinkForTest(std::function<void(const QString&)> sink)
{
    ++m_commandSinkGeneration;
    m_dspCommandSink = {};
    if (!sink) {
        m_sink = {};
        return;
    }
    m_sink = [sink = std::move(sink)](const QString& command, CommandReply reply) {
        if (reply) {
            return false;
        }
        sink(command);
        return true;
    };
}

void FlexBackend::setCommandSinkForTest(std::function<bool(const QString&, CommandReply)> sink)
{
    ++m_commandSinkGeneration;
    m_dspCommandSink = {};
    m_sink = std::move(sink);
}

void FlexBackend::setDaxTxClientHandleProviderForTest(std::function<quint32()> provider)
{
    m_daxTxClientHandleProvider = std::move(provider);
}

void FlexBackend::setDaxTxCommandSinkForTest(
    std::function<bool(const QString&, CommandReply, const DaxTxRequestGuard&)> sink)
{
    m_daxTxSink = std::move(sink);
}

ReceiveDispatch FlexBackend::requestDaxTxOwnership(const DaxTxOwnershipRequest& request,
                                                  DaxTxOwnershipCompletion completion)
{
    const auto refuse = [&completion](const QString& reason) {
        if (completion) {
            completion(false, reason);
        }
        return ReceiveDispatch::Unsupported;
    };
    if (QThread::currentThread() != thread() || request.streamId == 0) {
        return refuse(QStringLiteral("DAX TX ownership requires a valid stream on the backend thread."));
    }
    if (!request.guard.permits()) {
        return refuse(QStringLiteral("The DAX TX ownership request is no longer current."));
    }
    const quint32 owner = m_daxTxClientHandleProvider ? m_daxTxClientHandleProvider() : 0;
    const FlexStatusIngress::DaxTxStreamState* stream = m_statusIngress.daxTxStream(request.streamId);
    if (owner == 0 || !stream
        || stream->clientHandle != owner || !stream->tx.has_value()) {
        return refuse(QStringLiteral("DAX TX ownership requires a confirmed stream owned by this client."));
    }
    if (!m_daxTxSink) {
        return refuse(QStringLiteral("DAX TX ownership has no guarded command transport."));
    }

    const quint64 session = m_daxTxSession;
    const quint64 incarnation = stream->incarnation;
    const quint32 streamId = request.streamId;
    const DaxTxRequestGuard guard = request.guard;
    const QPointer<FlexBackend> receiver(this);
    const auto reply = std::make_shared<DaxTxReplyState>();
    reply->completion = std::move(completion);
    const auto finish = [receiver, session, incarnation, streamId, owner, guard, reply]
                        (int code, const QString& body) {
        if (!receiver || reply->finished) {
            return;
        }
        if (!reply->sinkReturned) {
            if (!reply->received) {
                reply->received = true;
                reply->code = code;
                reply->body = body;
            }
            return;
        }
        const FlexStatusIngress::DaxTxStreamState* current = receiver->m_statusIngress.daxTxStream(streamId);
        const bool valid = guard.permits() && session == receiver->m_daxTxSession
            && current
            && current->incarnation == incarnation && current->clientHandle == owner
            && current->tx.has_value() && receiver->m_daxTxClientHandleProvider
            && receiver->m_daxTxClientHandleProvider() == owner;
        reply->finished = true;
        DaxTxOwnershipCompletion completed = std::move(reply->completion);
        if (completed) {
            const QString reason = !valid
                ? QStringLiteral("The DAX TX request or stream changed before the command reply.")
                : code != 0
                    ? QStringLiteral("Radio rejected DAX TX ownership (0x%1): %2")
                          .arg(static_cast<quint32>(code), 0, 16).arg(body)
                    : QString();
            completed(valid && code == 0, reason);
        }
    };
    const std::function<bool(const QString&, CommandReply, const DaxTxRequestGuard&)> sink = m_daxTxSink;
    const bool dispatched = sink(QStringLiteral("stream set 0x%1 tx=%2")
                                    .arg(request.streamId, 0, 16).arg(request.take ? 1 : 0),
        [receiver, finish](int code, const QString& body) {
            if (!receiver) {
                return;
            }
            if (QThread::currentThread() != receiver->thread()) {
                QMetaObject::invokeMethod(receiver, [finish, code, body] { finish(code, body); });
            } else {
                finish(code, body);
            }
        }, guard);
    reply->sinkReturned = true;
    if (!receiver) {
        return ReceiveDispatch::Unsupported;
    }
    if (!dispatched) {
        reply->finished = true;
        DaxTxOwnershipCompletion completed = std::move(reply->completion);
        if (completed) {
            completed(false, QStringLiteral("DAX TX ownership was not dispatched to the radio."));
        }
        return ReceiveDispatch::Unsupported;
    }
    if (reply->received) {
        finish(reply->code, reply->body);
    }
    return ReceiveDispatch::Dispatched;
}

void FlexBackend::requestTuneOutputSuppression(int bandId, bool suppressed, quint64 requestId)
{
    const QString version = m_firmwareVersionProvider ? m_firmwareVersionProvider() : QString();
    if (!TuneOutputPolicy::firmwareSupportsSuppression(version)
        || !TuneOutputPolicy::validBandId(bandId) || !m_statusIngress.tuneOutputBandKnown(bandId)
        || requestId == 0 || !m_sink) {
        emit tuneOutputSuppressionCommandFinished(requestId, false,
            QStringLiteral("TUNE output suppression requires SmartSDR 4.3 or later and a reported band row."));
        return;
    }
    m_tuneOutputRequests[bandId] = requestId;
    const quint64 session = m_tuneOutputSession;
    const QPointer<FlexBackend> receiver(this);
    // Verified on FLEX-6700 4.3.16: this exact key changes the addressed
    // band's separately persisted setting, independently of the active band.
    const bool dispatched = m_sink(QStringLiteral("interlock bandset %1 tune_tx_suppress=%2")
                    .arg(bandId).arg(suppressed ? 1 : 0),
        [receiver, session, bandId, requestId](int code, const QString& body) {
            if (!receiver || receiver->m_tuneOutputSession != session
                || receiver->m_tuneOutputRequests.value(bandId) != requestId) {
                return;
            }
            receiver->m_tuneOutputRequests.remove(bandId);
            emit receiver->tuneOutputSuppressionCommandFinished(requestId, code == 0,
                code == 0 ? QString() : QStringLiteral("Radio rejected TUNE output suppression (%1): %2")
                    .arg(static_cast<quint32>(code), 0, 16).arg(body));
            // An ACK can succeed for an unknown bandset key. Only the per-band
            // interlock observation confirms this radio-persisted setting.
            if (code == 0 && receiver && receiver->m_tuneOutputSession == session
                && !receiver->m_tuneOutputRequests.contains(bandId)) {
                receiver->send(QStringLiteral("sub tx all"));
            }
        });
    if (!dispatched && receiver && receiver->m_tuneOutputSession == session
        && receiver->m_tuneOutputRequests.value(bandId) == requestId) {
        receiver->m_tuneOutputRequests.remove(bandId);
        emit receiver->tuneOutputSuppressionCommandFinished(requestId, false,
            QStringLiteral("TUNE output suppression was not dispatched to the radio."));
    }
}


void FlexBackend::setFirmwareVersionProvider(std::function<QString()> provider)
{
    m_firmwareVersionProvider = std::move(provider);
}

void FlexBackend::setAutoAgcThresholdLicenseProvider(std::function<bool()> provider)
{
    m_autoAgcThresholdLicenseProvider = std::move(provider);
}

void FlexBackend::setDspResetLicenseProvider(std::function<std::optional<bool>()> provider)
{
    m_dspResetLicenseProvider = std::move(provider);
}

bool FlexBackend::firmwareAtLeast(const QVersionNumber& minimum) const
{
    const QString text = m_firmwareVersionProvider ? m_firmwareVersionProvider() : QString();
    qsizetype suffixIndex = 0;
    const QVersionNumber version = QVersionNumber::fromString(text, &suffixIndex);
    return suffixIndex == text.size() && version >= minimum;
}

int FlexBackend::nrsLevelMaximum() const
{
    // Published FlexLib 4.3.16 Slice.NRSLevel reduces the maximum from 100 to 50.
    return firmwareAtLeast(QVersionNumber(4, 3, 16)) ? 50 : 100;
}

void FlexBackend::refreshFirmwareCapabilities()
{
    const int maximum = nrsLevelMaximum();
    const bool cwProfiles = firmwareAtLeast(QVersionNumber(4, 3, 16));
    if (maximum == m_announcedNrsLevelMaximum && cwProfiles == m_announcedCwProfiles) {
        return;
    }
    m_announcedNrsLevelMaximum = maximum;
    m_announcedCwProfiles = cwProfiles;
    emit capabilitiesChanged();
}

ReceiveDispatch FlexBackend::requestRadioNickname(const QString& nickname,
                                                 NicknameCompletion completion)
{
    if (!m_sink) {
        return ReceiveDispatch::Unsupported;
    }
    // FlexLib Nickname uses StringHelper.Sanitize: drop unsupported characters,
    // including spaces; sanitized-empty input selects the clear operation.
    QString sanitized;
    sanitized.reserve(nickname.size());
    for (const QChar ch : nickname) {
        if ((ch >= QLatin1Char('a') && ch <= QLatin1Char('z'))
            || (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z'))
            || (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
            || ch == QLatin1Char('.') || ch == QLatin1Char(',')
            || ch == QLatin1Char('/') || ch == QLatin1Char('-')) {
            sanitized.append(ch);
        }
    }
    QString command;
    if (sanitized.isEmpty()) {
        // Older firmware interprets an empty name argument as a query, not a clear.
        if (!firmwareAtLeast(QVersionNumber(4, 3))) {
            qCWarning(lcProtocol) << "FlexBackend: nickname clear refused:"
                                 << "firmware 4.3 or later is required";
            return ReceiveDispatch::Unsupported;
        }
        command = QStringLiteral("radio clear_name");
    } else {
        command = QStringLiteral("radio name ") + sanitized;
    }
    const QPointer<FlexBackend> self(this);
    const quint64 session = m_nicknameSession;
    const quint64 request = ++m_nicknameRequest;
    const bool dispatched = m_sink(command,
        [self, session, request, sanitized, completion = std::move(completion)]
        (int code, const QString&) {
            const bool current = self && session == self->m_nicknameSession;
            const bool accepted = current && code == 0;
            // SmartSDR 4.3.16 confirms identity writes with R|0 but no status echo.
            // A full radio status before this reply can still carry the old name.
            // Status received after confirmation continues to update the model.
            if (accepted && request > self->m_nicknameAppliedRequest) {
                self->m_nicknameAppliedRequest = request;
                RadioDelta delta;
                delta.nickname = sanitized;
                emit self->radioChanged(delta);
            }
            if (completion) {
                completion(accepted);
            }
        });
    return dispatched ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
}

void FlexBackend::setSetupCommandSinkForTest(
    std::function<bool(const QString&, const RadioSetupCompletion&)> sink)
{
    m_setupSink = std::move(sink);
    m_ntpListSink = m_setupSink;
    m_setupEntitySink = {}; // Encoding fixtures use the setup fallback.
}

void FlexBackend::setTxCommandSinkForTest(std::function<bool(const QString&, const TxCoordinator::Command&)> sink)
{
    m_txSink = std::move(sink);
    m_cwControls->setTxSink(m_txSink);
}

void FlexBackend::setSliceCommandSinkForTest(std::function<void(const QString&)> sink)
{
    m_sliceSink = std::move(sink);
}

void FlexBackend::setModelProvider(std::function<QString()> provider)
{
    m_modelProvider = std::move(provider);
}

void FlexBackend::setIndependentTxSequenceProviderForTest(std::function<quint32()> sequence)
{
    m_sequenceProvider = std::move(sequence);
}

IndependentTxControl FlexBackend::independentTxControl() const
{
    // Shared SmartSDR protocol eligibility, not a model/firmware allowlist.
    // Actual admission also requires complete, TX-allowed live idle readback;
    // every handoff still needs the original operation's ordered stop proof.
    // SmartLink uses another transport and remains unavailable on this path.
    if (m_wanMode || !m_connection || !m_connection->independentPttSupported() || !m_sequenceProvider) {
        return {};
    }
    return {static_cast<unsigned>(TxCoordinator::Activity::Mox)};
}

bool FlexBackend::independentTxReady() const
{
    return independentTxControl().activities != 0 && m_connection->independentPttReady();
}

void FlexBackend::stopIndependentTx(const TxCoordinator::Operation& operation,
                                    const TxCoordinator::StopRequest& request)
{
    // Cleanup must remain available even if a capability/provider changed.
    if (!m_connection || !m_sequenceProvider || !request.matchesOperation(operation)) {
        return;
    }
    const quint32 sequence = m_sequenceProvider();
    QMetaObject::invokeMethod(m_connection, [connection = m_connection, sequence, operation, request] {
        connection->stopIndependentPtt(sequence, operation, request);
    }, Qt::QueuedConnection);
}

void FlexBackend::setRadioReportedCapacity(int maxSlices, int maxPanadapters)
{
    const bool slicesMoved = maxSlices > 0 && maxSlices != m_reportedMaxSlices;
    const bool pansMoved = maxPanadapters > 0 && maxPanadapters != m_reportedMaxPanadapters;
    if (!slicesMoved && !pansMoved)
        return;
    if (slicesMoved)
        m_reportedMaxSlices = maxSlices;
    if (pansMoved)
        m_reportedMaxPanadapters = maxPanadapters;
    // A real revision of the descriptor the control protocol serializes, so it
    // is announced like any other (#5594 item 1). Guarded above: the caller
    // republishes on every capacity-bearing edge, and an announcement per call
    // would be the storm the model guard already avoids.
    emit capabilitiesChanged();
}

// Publish the newest SmartSDR release, looking it up only when we must.
//
// Called on every connect to a Flex. The cache is a family-wide AppSettings
// feature document — not per-radio, because what FlexRadio publishes is the
// same answer for every radio this backend will ever reach, and not in-memory,
// because the point is that a later LAUNCH reuses it too. A whole-document
// write is the atomic update (Principle V, XIV).
//
// Order matters: the cached answer is adopted first, so a station with no route
// to the internet still shows a verdict from whatever it learned last, and the
// status bar never blanks while a lookup is in flight.
//
// Reaching a radio is the only thing that may contact flexradio.com, and even
// then only if the cached answer has aged out. Hung off the seam's
// session-established verb rather than this backend's own RadioConnection,
// because a SmartLink session never dials that connection — RadioModel drives a
// WanConnection the backend never sees, so the LAN-only hook left every WAN
// operator without a verdict (PR #6177 review).
void FlexBackend::onRadioSessionEstablished()
{
    // A replacement session can arrive without an intervening disconnect.
    // Revoke the worker's display registrations along with their delivery leases.
    if (m_receiveData->sessionLease()) {
        retireReceiveData();
    }
    m_receiveData->begin();
    refreshPublishedFirmwareVersion();
}

// Record a completed lookup: cache it, and publish it if it changed.
//
// Split out of the completion lambda so it can be driven directly in a test —
// the schema re-read below is the whole point of the split, and pinning it
// otherwise would need a live HTTP peer.
void FlexBackend::applyPublishedReleases(const QMap<int, QString>& releases)
{
    m_firmwareLookupInFlight = false;

    QJsonObject doc;
    QJsonObject obj;
    for (auto it = releases.constBegin(); it != releases.constEnd(); ++it)
        obj.insert(QString::number(it.key()), it.value());
    doc.insert(QLatin1String("releases"), obj);
    doc.insert(QLatin1String("checkedAt"),
               QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    // RE-READ THE SCHEMA HERE, not at the start of the lookup. This
    // connection is made once, when the stager is first created, so a
    // schema captured then would be frozen for the life of the backend:
    // every later session would judge its write against the first
    // session's answer. The document can also change while a request is
    // in flight. The only value worth trusting is the one read
    // immediately before the write.
    int storedSchema = 0;
    AppSettings::instance().radioFeatureExact(
        QStringLiteral("flex"), QString(),
        QLatin1String(kPublishedFirmwareFeature), &storedSchema);

    // Never overwrite a document a NEWER client wrote: its shape is
    // one this build does not know, and replacing it would silently
    // downgrade that client's cache (docs/agents/settings.md).
    if (storedSchema > kPublishedFirmwareSchema) {
        qCWarning(lcFirmware).nospace()
            << "FlexBackend: published-release cache left alone; stored "
               "schema " << storedSchema << " is newer than this build's "
            << kPublishedFirmwareSchema;
    } else if (!AppSettings::instance().setRadioFeature(
                   QStringLiteral("flex"), QString(),
                   QLatin1String(kPublishedFirmwareFeature),
                   kPublishedFirmwareSchema, doc)) {
        // A refused write is the worst shape to swallow: the verdict
        // would repaint from memory while nothing persisted, and the
        // next launch would silently ask again.
        qCWarning(lcFirmware)
            << "FlexBackend: published-release cache did not persist";
    }

    if (m_publishedReleases == releases)
        return;
    m_publishedReleases = releases;
    // A real revision of the descriptor, announced like any other.
    emit capabilitiesChanged();
}

void FlexBackend::refreshPublishedFirmwareVersion()
{
    // EXACT read, not the family-wide fallback: docs/agents/settings.md reserves
    // the fallback for consumers, and a writer must judge the row it is about to
    // replace. This read is for the cached RELEASES only — deliberately not for
    // the schema, which is re-read at the write below. See there for why.
    const QJsonObject cache = AppSettings::instance().radioFeatureExact(
        QStringLiteral("flex"), QString(),
        QLatin1String(kPublishedFirmwareFeature));
    const QJsonObject cachedReleases =
        cache.value(QLatin1String("releases")).toObject();
    const QDateTime checkedAt = QDateTime::fromString(
        cache.value(QLatin1String("checkedAt")).toString(), Qt::ISODate);

    QMap<int, QString> fromCache;
    for (auto it = cachedReleases.constBegin(); it != cachedReleases.constEnd(); ++it) {
        bool ok = false;
        const int major = it.key().toInt(&ok);
        if (ok && it.value().isString())
            fromCache.insert(major, it.value().toString());
    }

    if (!fromCache.isEmpty() && fromCache != m_publishedReleases) {
        m_publishedReleases = fromCache;
        emit capabilitiesChanged();
    }

    if (!FirmwareCurrency::publishedVersionIsStale(
            fromCache.isEmpty() ? QString() : QStringLiteral("cached"),
            checkedAt, QDateTime::currentDateTimeUtc())) {
        return;
    }
    // One in flight is enough: a reconnect while the first is outstanding must
    // not start a second.
    if (m_firmwareLookupInFlight)
        return;

    if (!m_firmwareVersions) {
        m_firmwareVersions = new FirmwareStager(this);
        connect(m_firmwareVersions, &FirmwareStager::publishedReleasesKnown, this,
                [this](const QMap<int, QString>& releases) {
            applyPublishedReleases(releases);
        });
        connect(m_firmwareVersions, &FirmwareStager::latestVersionUnavailable, this,
                [this](const QString& reason) {
            // Not an error state: nothing is written, nothing is retried, and
            // whatever was already cached stays. Because nothing is written, no
            // window starts either, so the next connect asks again.
            m_firmwareLookupInFlight = false;
            // Warning, not info: `aether.firmware` defaults to Warning, so an
            // info line would not appear in the log the Known limits section
            // points an operator at (PR #6177 review, N4).
            qCWarning(lcFirmware)
                << "FlexBackend: published SmartSDR releases unknown:" << reason;
        });
    }

    m_firmwareLookupInFlight = true;
    m_firmwareVersions->fetchLatestVersion();
}

RadioCapabilities FlexBackend::capabilities() const
{
    RadioCapabilities caps;
    const QString tuneVersion = m_firmwareVersionProvider ? m_firmwareVersionProvider() : QString();
    if (TuneOutputPolicy::firmwareSupportsSuppression(tuneVersion)) {
        caps.tuneOutputSuppression = TuneOutputSuppressionControl{};
    }
    caps.broadcastFmReceive = std::nullopt;
    // FlexLib 4.2.18 Slice.Freq delegates range refusal to firmware; its old
    // bounds are commented out. Do not guess coverage (including transverters).
    caps.sliceFrequencyControl = {SliceFrequencyControl::Authority::Radio, 0, 0};
    // FlexLib 4.2.18 Slice.DemodMode and FilterLow/High. Waveform modes and
    // pitch/mark-dependent CW/RTTY filters require a separate runtime contract.
    caps.receiveModeControl = ReceiveModeControl{SliceFrequencyControl::Authority::Radio,
        {QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("DIGU"),
         QStringLiteral("DIGL"), QStringLiteral("AM"), QStringLiteral("SAM"),
         QStringLiteral("DSB"), QStringLiteral("CW"), QStringLiteral("FM"), QStringLiteral("NFM")}};
    caps.receiveFilterControl = ReceiveFilterControl{SliceFrequencyControl::Authority::Radio, {
        {QStringLiteral("USB"), 0, 11990, 10, 12000, 10, 12000},
        {QStringLiteral("DIGU"), 0, 11990, 10, 12000, 10, 12000},
        {QStringLiteral("LSB"), -12000, -10, -11990, 0, 10, 12000},
        {QStringLiteral("DIGL"), -12000, -10, -11990, 0, 10, 12000},
        {QStringLiteral("AM"), -12000, -10, 10, 12000, 20, 24000},
        {QStringLiteral("SAM"), -12000, -10, 10, 12000, 20, 24000},
        {QStringLiteral("DSB"), -12000, -10, 10, 12000, 20, 24000}}, 50};
    caps.receiveAudioControl = std::nullopt; // legacy wire mixer path has not migrated
    caps.sliceAudioControl = std::nullopt;
    caps.receiveAudioExport = std::nullopt; // native DAX export not qualified for this backend
    // Flex can deliver 5 ms blocks in bursts. Allow for an 80 ms gap
    // plus one 10 ms speaker drain interval on either transport.
    if (connectionSession() && !connectionClosing()) {
        caps.receiveAudioPlayout = ReceiveAudioPlayout{90, 0};
    }
    caps.dspParameterReset = std::nullopt;
    caps.dspParameters = std::nullopt;
    caps.receivePanCenterControl = std::nullopt; // unknown coverage including transverters
    caps.receivePanBandwidthControl = std::nullopt; // legacy coupled geometry path
    caps.txPowerBands = {};
    caps.declaredBandRanges = {};
    caps.family = QStringLiteral("flex");
    using PanField = PanDisplayField;
    caps.panDisplayControl = PanDisplayControl{{PanField::Geometry, PanField::Band,
        PanField::LevelRange, PanField::Pixels, PanField::Average, PanField::FrameRate,
        PanField::WeightedAverage, PanField::RfGain, PanField::Wnb, PanField::WnbLevel, PanField::LoopA, PanField::LoopB,
        PanField::NoiseFloorPosition, PanField::NoiseFloorEnabled, PanField::DaxIqChannel, PanField::WaterfallRate,
        PanField::WaterfallColorGain, PanField::WaterfallBlackLevel, PanField::WaterfallAutoBlack,
        PanField::WaterfallDefaults}, {PanGeometryComponent::Center, PanGeometryComponent::Bandwidth},
        // A repeated `display pan set <id> rfgain=N` changes nothing (#7445).
        {PanField::RfGain}};
    caps.panLifecycleControl = PanLifecycleControl{PanLifecycleControl::Creation::Answered,
        {PanLifecycleAction::Create, PanLifecycleAction::Remove,
         PanLifecycleAction::RefreshInventory, PanLifecycleAction::RfGainInfo}};
    // SmartSDR `transmit set tune_mode=two_tone` is a real on-radio two-tone
    // generator; FlexBackend is the only consumer of that key.
    caps.twoToneGenerator = RadioCapabilities::TwoToneGenerator{
        QStringLiteral("transmit set tune_mode=two_tone")};
    caps.manufacturer = QStringLiteral("FlexRadio");
    // A Flex reports a SmartSDR version, and SmartSDR versions are published on
    // FlexRadio's software page — which FirmwareStager already reads. Declaring
    // this is what lets the status bar say the firmware is behind without any
    // part of the shared chrome knowing which family answered. The version is
    // empty until a connect has filled it (refreshPublishedFirmwareVersion).
    //
    // Only the release-notes URL shape is family knowledge worth compiling in;
    // the version itself is fetched, never hard-coded. The "%1" is the release
    // with dots as dashes, verified against every release from 3.8.23 to 4.2.20.
    caps.firmwareUpdateSource = FirmwareUpdateSource{
        QStringLiteral(
            "https://www.flexradio.com/documentation/smartsdr-v%1-release-notes/"),
        m_publishedReleases};
    caps.model = m_modelProvider ? m_modelProvider() : QString();
    // The model string is this family's identity; no support tier reads a board.
    caps.boardIdentity = std::nullopt;
    caps.fmTonePresentation = FmTonePresentation::Legacy;
    caps.fmDtcsCodes = {};
    // squelch_level 0..100 is dBm above -160 on the calibrated pan axis, in
    // eligible voice modes, so the pan floor plus a margin is the level to send.
    caps.squelchLevelScale = legacyDbmSquelchScale();
    caps.squelchLevelScale->perModeMemory = true;
    caps.squelchLevelScale->controlUnavailableModes = {
        "DIGU", "DIGL", "RTTY", "NT", "CW", "CWU", "CWL", "DFM"};

    // Seed from the FlexLib-sourced platform table (Principle I). This is the
    // derived-from-name truth used to *seed* the reported capabilities; a fuller
    // FlexBackend refines these from live radio status as touchpoints convert.
    const ModelCapabilities mc = capabilitiesFor(caps.model);
    caps.canCreateSlices = true;
    // What the radio declared wins over the model table when it said anything
    // (#5594 item 3). The table is a per-model estimate keyed off the model
    // string; these are what THIS radio reports for its own hardware and
    // licence. Both fall back to the table at 0, so firmware that never sends
    // the discovery keys behaves exactly as before.
    caps.maxSlices = m_reportedMaxSlices > 0 ? m_reportedMaxSlices : mc.maxSlices;
    // Pan capacity is no longer assumed equal to slice capacity. That was a
    // documented approximation ("pan capacity tracks the radio's SCU/slice
    // capacity, which is identical across every current model",
    // ModelCapabilities.h) — true of the current line-up, but an assumption the
    // radio settles for itself: a FLEX-8600 broadcasts max_panadapters=4 and
    // max_slices=4 as separate keys, and nothing guarantees they stay equal.
    caps.maxPanadapters =
        m_reportedMaxPanadapters > 0 ? m_reportedMaxPanadapters : mc.maxSlices;
    if (mc.isDiversityAllowed) {
        // FlexLib v4.3.16 FeatureLicense.cs:191; the gain as measured (#8354).
        caps.diversityControl = RadioCapabilities::DiversityControl{
            QStringLiteral("div_esc")};
    }
    caps.hasExtendedDsp = mc.hasExtendedDsp();
    caps.daxIqSampleRates = mc.daxIqSampleRates();
    caps.nrsLevelControl = RadioCapabilities::NrsLevelControl{nrsLevelMaximum()};
    const QString resetVersionText = m_firmwareVersionProvider
        ? m_firmwareVersionProvider() : QString();
    qsizetype resetVersionEnd = 0;
    const QVersionNumber resetVersion = QVersionNumber::fromString(resetVersionText, &resetVersionEnd);
    const bool numericResetVersion = std::ranges::all_of(resetVersionText, [](QChar ch) {
        return (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) || ch == QLatin1Char('.');
    });
    if (numericResetVersion && resetVersionEnd == resetVersionText.size() && resetVersion.segmentCount() >= 3
        && resetVersion >= QVersionNumber(4, 3, 16) && mc.platform != RadioPlatform::Unknown) {
        using Target = DspParameterResetTarget;
        DspParameterResetControl reset;
        reset.hardwareTargets = {Target::All, Target::Nr, Target::Anf, Target::Nrl,
                                 Target::Anfl, Target::Anft};
        if (mc.hasExtendedDsp()) {
            reset.hardwareTargets.append({Target::Nrf, Target::Nrs});
        }
        const std::optional<bool> licensed = m_dspResetLicenseProvider
            ? m_dspResetLicenseProvider() : std::nullopt;
        reset.advancedAccess = !licensed ? DspParameterResetControl::AdvancedAccess::Unknown
            : *licensed ? DspParameterResetControl::AdvancedAccess::Granted
                        : DspParameterResetControl::AdvancedAccess::Denied;
        reset.modes = {QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("AM"),
            QStringLiteral("SAM"), QStringLiteral("DSB"), QStringLiteral("CW"),
            QStringLiteral("RTTY"), QStringLiteral("DIGU"), QStringLiteral("DIGL"),
            QStringLiteral("FDVU"), QStringLiteral("FDVL")};
        reset.notchModes = {QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("AM"),
                           QStringLiteral("SAM"), QStringLiteral("DSB")};
        caps.dspParameterReset = reset;
        DspParameterControl parameters;
        parameters.modes = reset.modes;
        parameters.notchModes = reset.notchModes;
        parameters.advancedAccess = reset.advancedAccess;
        for (const DspParameterSpec& spec : dspParameterSpecs()) {
            if (reset.hardwareTargets.contains(spec.algorithm)) {
                parameters.parameters.append(spec.parameter);
            }
        }
        caps.dspParameters = parameters;
    }
    // The LMS/FFT family is base Flex firmware, not an 8000-series extra —
    // every radio with hasRadioSideDsp below also has NRL/ANFL/ANFT.
    caps.hasLmsNoiseFilters = true;
    // An unlicensed FLEX-6500 (4.3.16, noise_reduction enabled=0) accepts
    // lms_nr and lms_anf and refuses anft with 50004001. NRS, RNN and NRF are
    // SmartSDR+ features in FlexRadio's v4.0.1 release notes; no unlicensed
    // 8000-series radio has been tried.
    {
        using Filter = RadioCapabilities::RadioNoiseFilterControl::Filter;
        const QString licensed = QStringLiteral("noise_reduction");
        RadioCapabilities::RadioNoiseFilterControl filters;
        filters.requiredLicenseFeature = {
            {Filter::Nrl, {}}, {Filter::Anfl, {}}, {Filter::Anft, licensed}};
        if (mc.hasExtendedDsp()) {
            filters.requiredLicenseFeature.insert(Filter::Nrs, licensed);
            filters.requiredLicenseFeature.insert(Filter::Rnn, licensed);
            filters.requiredLicenseFeature.insert(Filter::Nrf, licensed);
        }
        caps.radioNoiseFilterControl = filters;
    }
    // CW audio peaking filter is base Flex firmware (`slice set <n> apf=`).
    caps.hasAudioPeakingFilter = true;
    // A Flex notches with TNFs, which are pinned to absolute frequencies and
    // are a different instrument. No single in-passband manual notch.
    caps.hasManualNotch = false;
    caps.hasTransmitFrequencyCheck = false;
    caps.hasDdcPanEdgeRolloff = false;  // superhet/direct-sampling, no DDC decimation edge
    // Per-pan band/segment zoom. `display pan set <pan> band_zoom=|segment_zoom=`
    // is FlexLib's own wire text and the radio owns the resulting flags, which is
    // why this is the only backend that engages the record. The string is the
    // declaration naming what it grants; the gate reads only that the record is
    // engaged (gui/PanZoomModeGate.h).
    caps.panZoomModes = RadioCapabilities::PanZoomModes{
        QStringLiteral("display pan set")};
    // The pan center is independent of the slice: tunes go out with autopan=0
    // (only an explicit tuneAndRecenter() jump omits it), so a held slice
    // never moves the view.
    caps.panViewHold = RadioCapabilities::PanViewHold{1.0};
    // The radio stores a pan's FFT frame rate and reports it on connect.
    caps.panFrameRateShaping = std::nullopt;
    // Likewise the waterfall line duration: the radio's, never the client's.
    caps.panWaterfallRateShaping = std::nullopt;
    // A Flex blanks impulses in its OWN DDC, so NB is already the radio's under
    // hasRadioSideDsp above and the host has nothing to add. This flag says
    // where the blanker runs, not whether the radio has one.
    caps.hasHostNoiseBlanker = false;

    // Every current FlexRadio transmits; RX-only WAN/observer nuance is layered
    // in later. Sample rates and TX power range are refined as their touchpoints
    // convert (they are not part of this skeleton).
    caps.canTransmit = true;
    // Flex meter samples retain the established client-side PEP response.
    caps.forwardPowerRequiresSmoothing = true;
    // `transmit rfpower=` is parsed off radio status, so the value the model
    // carries is confirmed radio state rather than this client's request
    // (#5518, Principle II).
    // Tune power reaches a Flex as command-plane text, not setTunePower().
    caps.transmitDriveControl = RadioCapabilities::TransmitDriveControl{
        SliceFrequencyControl::Authority::Radio, /*tunePowerAppliesLive=*/false};
    caps.transmitDriveCeiling = std::nullopt;  // no watts-to-drive mapping
    // A Flex transmits in every mode it demodulates, so there is nothing for the
    // receive-only mode guard to refuse. Stated rather than defaulted, per the
    // "adding a field" rule in RadioCapabilities.h.
    caps.receiveOnlyModes = {};
    caps.hasRadioDialLock = false;
    caps.hasTuner = true;
    caps.hasTunerMemories = true;
    caps.canReboot = true;   // SmartSDR "radio reboot" (#4448 F3)
    caps.hasRemoteOnControl = true;
    caps.canUpgradeFirmware = true;
    caps.digitalVoiceControl = DigitalVoiceControl::DStar;
    caps.waveformControl = WaveformControl{{WaveformAction::Uninstall,
        WaveformAction::RemoveContainer, WaveformAction::Restart, WaveformAction::Unregister}};
    caps.fileTransferControl = FileTransferControl{{FileTransferPurpose::Firmware,
        FileTransferPurpose::LegacyWaveform, FileTransferPurpose::ProfileMetadata,
        FileTransferPurpose::ProfileImport, FileTransferPurpose::ProfileExport,
        FileTransferPurpose::DvkUpload, FileTransferPurpose::DvkDownload}};
    if (mc.platform != RadioPlatform::Microburst && mc.platform != RadioPlatform::DeepEddy) {
        caps.fileTransferControl->purposes.insert(FileTransferPurpose::DockerWaveform);
    }
    caps.hasSmartLink = true;
    caps.hasLicenseInfo = true;
    caps.hasClientNetworkConfig = true;
    caps.hasFlexControlIntegration = true;
    caps.hasAudioCompression = true;
    caps.hasSharpFilters = true;
    RadioSetupControl setup;
    for (int field = 0; field < int(RadioSetupRequest::Field::Count); ++field) {
        setup.fields.insert(static_cast<RadioSetupRequest::Field>(field));
    }
    caps.radioSetupControl = setup;
    SessionControl session;
    for (int field = 0; field < static_cast<int>(SessionControlField::Count); ++field) {
        session.fields.insert(static_cast<SessionControlField>(field));
    }
    caps.sessionControl = session;
    caps.cwReceiveControl = CwReceiveControl{{CwAutoTuneAction::Once,
        CwAutoTuneAction::Start, CwAutoTuneAction::Stop}};
    caps.spotControl = SpotControl{{SpotAction::Add, SpotAction::Remove,
                                    SpotAction::Clear, SpotAction::Trigger}};
    caps.panControl = PanControl{{PanControlField::BandZoom, PanControlField::SegmentZoom,
                                  PanControlField::ReceiveAntenna}};
    caps.slicePresetControl = SlicePresetControl{{SlicePresetField::Step, SlicePresetField::RepeaterOffset,
                                                  SlicePresetField::ToneMode, SlicePresetField::ToneValue}};
    caps.usesVita49Transport = true;
    caps.hasNetworkConfigurationReadback = true;
    caps.hasPrivateIpConnectionPolicy = true;
    // The radio owns its reference and its own calibration ("radio set cal_freq",
    // "radio pll_start", freq_error_ppb) — that surface is the Frequency Offset
    // group on the Receive page, and it is NOT this flag. False here means "the
    // client does not apply a frequency scalar", which is correct for a Flex.
    caps.hostFrequencyCalibration = false;
    caps.hostDroopCalibration = false;   // no known DDC edge droop on this radio
    // Global / TX / mic profiles are a SmartSDR feature on every current model.
    caps.hasProfiles = true;
    // Published FlexLib 4.3.16 adds the CW profile type (Radio.cs:8780-8919).
    if (firmwareAtLeast(QVersionNumber(4, 3, 16))) {
        caps.cwProfileControl = RadioCapabilities::CwProfileControl{};
    }
    caps.hasSelectableMicInputs = true;
    // SmartSDR's compander command is the authoritative DEXP path used by
    // TransmitModel::setDexp/setDexpLevel.
    caps.hasDownwardExpander = true;
    using Processing = RadioCapabilities::WsprProcessingControl;
    caps.wsprProcessingControl = Processing{{Processing::Field::Processor,
        Processing::Field::Expander, Processing::Field::Vox, Processing::Field::TxEq}};
    caps.hasAgcThreshold = true;
    // audio_level, measured on a FLEX-8600 with firmware 4.3.19: 60 * log10 of
    // the setting from 2 to 100, within 0.6 dB.
    caps.clientAgc = RadioCapabilities::ClientAgc{3.0};
    const QString firmware = m_firmwareVersionProvider ? m_firmwareVersionProvider() : QString();
    qsizetype versionEnd = 0;
    const QVersionNumber firmwareVersion = QVersionNumber::fromString(firmware, &versionEnd);
    if (!firmware.isEmpty() && versionEnd == firmware.size()
        && firmwareVersion >= QVersionNumber(4, 3, 16)) {
        caps.autoAgcThresholdControl = RadioCapabilities::AutoAgcThresholdControl{
            QStringLiteral("auto_agc_t")};
        // FLEX-8000 and Aurora only, under the Relative Noise Floor Scaling
        // license (FlexLib v4.3.16 FeatureLicense.cs:212, Panadapter.cs:549).
        if (mc.platform == RadioPlatform::BigBend) {
            caps.noiseFloorRangeControl = RadioCapabilities::NoiseFloorRangeControl{
                QStringLiteral("noise_floor")};
        }
    }
    caps.hasAmCarrierLevel = true;
    caps.voxControl = RadioCapabilities::VoxControl{/*hasDelay*/ true};
    caps.radioBandStack = RadioCapabilities::RadioBandStack{};
    caps.txMonitorControl = RadioCapabilities::TxMonitorControl{};
    caps.networkModulationRouting = std::nullopt;
    caps.lineoutControl = RadioCapabilities::LineoutControl{};
    caps.predistortionControl = std::nullopt;
    // The radio stores "Show TX in Waterfall" and echoes it in transmit status.
    caps.txWaterfallClientFlag = std::nullopt;

    // FALSE, and stated rather than left to the default. A Flex modulates on
    // the radio AND takes its transmit audio over DAX/VITA-49, so it is the one
    // family for which "the host ships the audio" is wrong — the seam verb is
    // never called and MainWindow's transmit-audio gate must stay closed. An
    // omitted field is indistinguishable here from a considered false, which is
    // what this file's ADDING-A-FIELD note exists to prevent.
    caps.takesTxAudioOverSeam = false;
    // The keyed edge is decoded from `interlock` status inside RadioModel, not
    // published through this seam — see RadioCapabilities::hasRadioPttReadback.
    caps.hasRadioPttReadback = false;
    caps.radioPttObservation = std::nullopt;   // same reason: interlock, not this seam
    caps.txSliceControl = std::nullopt;

    // EMPTY = continuous or unknown, so the RX applet keeps the operator's own
    // configurable width list. A Flex's filters are continuous.
    caps.rxFilterWidthsHz = {};
    caps.hasTxFilterControls = true;
    // DAX audio + DAX IQ ride PanadapterStream's VITA-49 plane, which only this
    // backend owns.
    caps.hasDaxStreams = true;
    caps.audioStreamControl = AudioStreamControl{{AudioStreamKind::RemoteReceive,
        AudioStreamKind::RemoteTransmit, AudioStreamKind::DaxReceive,
        AudioStreamKind::DaxTransmit, AudioStreamKind::Iq}};
    caps.radioGraphicEqControl = GraphicEqControl{{GraphicEqRequest::Path::Receive, GraphicEqRequest::Path::Transmit}};
    // NR/NB/ANF/NRL/ANFL/ANFT, the APD predistorter and the wideband noise
    // blanker all run in the radio's firmware, driven by command-plane verbs.
    caps.hasRadioSideDsp = true;
    // The radio embeds a per-tile black level in the waterfall stream when
    // asked (`display panafall set <id> auto_black=1`), so HW is a real
    // choice on the Display panel's Black Level button.
    caps.hasRadioSideWaterfallAutoBlack = true;
    // The CWX text keyer, the digital voice keyer and full duplex are SmartSDR
    // command-plane features carried by this backend: `cwx …`, `dvk …`,
    // `radio set full_duplex_enabled=`. hasVoiceKeyer says the radio HAS a
    // voice keyer; whether this operator is licensed for it is the separate
    // SmartSDR+ entitlement gate.
    caps.hasRadioSideCwKeyer = true;
    caps.cwTextKeyerName = QStringLiteral("CWX");
    using CwField = CwTextRequest::Field;
    caps.cwTextControl = CwTextControl{{CwField::Send, CwField::SendMacro,
        CwField::SaveMacro, CwField::Speed, CwField::Delay, CwField::Qsk,
        CwField::Erase, CwField::Clear}, CwTextControl::Completion::RadioCharacterIndex};
    caps.cwStoredMacrosControl = CwStoredMacrosControl{12, 0, false, true, true, true};
    // Carrier edges use FlexCwControls. CW text uses the radio's CWX buffer.
    caps.hostCwKeyingControl = std::nullopt;
    caps.cwTextMinWpm = 5;
    caps.cwTextMaxWpm = 100;
    caps.cwTextMaxMessageChars = 0;
    caps.cwTextHasProgress = true;
    caps.cwTextHasStoredMacros = true;
    caps.cwTextSupportsLive = true;
    caps.cwTextSupportsSpeedModifiers = true;
    caps.hasVoiceKeyer = true;
    caps.hasFullDuplex = true;
    caps.hasWaveforms = true;            // installable SmartSDR waveforms
    // Container environments (FlexLib 4.3.16 Radio.cs:8841-8861) need firmware
    // that has them and a platform with a Waveform Processor.
    if (firmwareAtLeast(QVersionNumber(4, 3, 16)) && mc.platform != RadioPlatform::Unknown
        && !isKnownNonWfpPlatform(mc.platform)) {
        caps.waveformEnvControl = RadioCapabilities::WaveformEnvControl{};
    }
    // A client-hosted waveform (`waveform create` on this connection, its
    // streams as UDP to the radio), on a LAN session only, which includes a VPN
    // to the radio's network. LAN-only is a deliberate trade-off (design doc §6
    // decision 11). Over SmartLink the radio accepts the registration and offers
    // the mode, but sends no waveform data down SmartLink's UDP path (measured on
    // a FLEX-8400, §16 Q12), so the mode is not offered there. No platform is
    // excluded: the D-STAR helper uses the same API from a PC against every
    // SmartSDR platform.
    if (!m_wanMode) {
        caps.waveformHost = RadioCapabilities::WaveformHost{1};
        // The same transport. Only an 8600 has been measured
        // (docs/architecture/aetherpd-desktop.md).
        caps.desktopPredistortion = RadioCapabilities::DesktopPredistortion{
            m_desktopPd != nullptr, caps.model == QLatin1String("FLEX-8600")};
    }
    // The radio's own NTP time sources (FlexLib 4.3.16.42034 NtpSource.cs). FlexLib
    // gates them on no platform: Radio.cs:2348 sends `sub ntp_sources all` on
    // every radio and RequestNtpSource (Radio.cs:14535) validates only its
    // inputs. A FLEX-6300 on 4.3.16.42034 reports the same status as the 8600
    // (#7127), so the gate is the firmware, for any model we know.
    if (firmwareAtLeast(QVersionNumber(4, 3, 16)) && mc.platform != RadioPlatform::Unknown) {
        caps.ntpSourceControl = RadioCapabilities::NtpSourceControl{NtpSourceRules::kMaxSources};
    }
    caps.hasMultiClientSessions = true;  // multiFLEX
    caps.alwaysUseClientSideSpots = false;
    // TNFs. Neither FlexLib nor the `tnf` status declares a ceiling — Radio.cs
    // keeps an unbounded list — so this is a UI-side sanity limit rather than a
    // radio-reported one, and it is set high enough never to be the thing that
    // stops an operator. Do NOT read it as a measured hardware figure.
    caps.maxNotchFilters = 1000;
    // A Flex TNF has three depths (normal / deep / very deep), unlike a
    // host-DSP null.
    caps.notchHasDepth = true;
    // TnfModel's own floor. The radio reports width in Hz and accepts small
    // values; 10 Hz is where the model clamps.
    caps.notchMinWidthHz = 10.0;
    caps.notchMaxWidthHz = 6000.0;
    // GPSDO / on-board GNSS via the `gps` status. True for every Flex: a family fact,
    // coarser than RadioModel::hasGpsHardware() (this unit: model name, oscillator
    // presence, OR a `gps` status other than "Not Present"). Do not narrow this to
    // the model-name test: a FLEX-6700 with an optional GPSDO is detected only via
    // the status clause. MainWindow combines both while connected.
    caps.hasGpsLocation = true;
    caps.hasGpsSatelliteTelemetry = true;
    caps.hasGpsFrequencyReference = true;
    caps.hasGpsTimeConfiguration = false;
    caps.hasGpsHardware = true;
    caps.gpsHardwareRequiresPresence = true;
    // The radio owns the memory slots and re-dumps them on every connect, so
    // the client must NOT keep a local bank for a Flex — two stores that both
    // believe they are authoritative would fight over slot indices.
    caps.persistsMemories = true;
    caps.canWriteMemories = true;
    caps.canApplyMemories = true;
    // The radio persists its own operating state (frequency, mode, filters,
    // power) and restores it via GUIClientID session restore — the client must
    // never re-assert any of it (Constitution II/III; the #2465/#4126/#4261
    // bug class). Declared empty EXPLICITLY per the ADDING-A-FIELD contract.
    caps.clientSettingsDomains = {};
    // The "+13.8A" meter carries the PA supply rail (measurement point A,
    // before the fuse), which the status bar renders under the PA temperature.
    caps.hasSupplyVoltageTelemetry = true;
    caps.hasPaTemperatureTelemetry = true;
    // FLEX PACURRENT is known to clip below real full-power draw, so it is not
    // an honest substitute for the calibrated PA-temperature instrument.
    caps.hasPaCurrentTelemetry = false;
    caps.speechProcessorControl = RadioCapabilities::SpeechProcessorControl{
        2, QStringLiteral("PROC")};
    caps.hasMainFanTelemetry = true;

    // Advertise the "flex" extension namespace: the amp/tuner operate/bypass/
    // autotune verbs are now routed through invokeExtension() (#4092/#4094), and
    // it honors the async contract — an awaited call (requestId != 0) always
    // gets exactly one extensionResult/Error, never a hang.
    caps.extensionNamespaces << QStringLiteral("flex");
    return caps;
}

void FlexBackend::connectRadio(const RadioConnectRequest& request)
{
    if (m_wanSession->active() || m_lanSession->active()) { return; }
    if (request.remote && m_lanSession->closing()) { m_lanSession->disconnectRadio(); }
    m_wanMode = request.remote.has_value();
    m_profileWriteHoldUtcMs = 0;
    if (request.remote) { m_wanSession->connectRadio(*request.remote); }
    else {
        m_statusIngress.bind(m_connection);
        m_lanSession->connectRadio(request);
    }
}

void FlexBackend::disconnectRadio()
{
    disconnectRadio({});
}

void FlexBackend::disconnectRadio(const RadioDisconnectRequest& request)
{
#ifdef Q_OS_LINUX
    m_desktopPd->leaveRadio();
#endif
    selectReceiveAudioStream(0);
    if (m_wanMode) { m_wanSession->disconnectRadio(request); return; }
    const quint32 keepaliveSequence = m_sequenceProvider ? m_sequenceProvider() : 0;
    const quint32 sequence = request.receiveStreamId && m_sequenceProvider ? m_sequenceProvider() : 0;
    m_lanSession->disconnectRadio(request, sequence, keepaliveSequence);
}

std::optional<ConnectionSession> FlexBackend::connectionSession() const
{
    return m_wanMode ? m_wanSession->snapshot() : m_lanSession->snapshot();
}

ReceiveTransportResult FlexBackend::startReceiveTransport(bool rebind)
{
    return m_wanMode ? m_wanSession->startReceiveTransport() : m_lanSession->startReceiveTransport(rebind);
}

bool FlexBackend::acceptsClosedRegistration(quint64 epoch) const
{
    if (m_wanMode || !m_lanSession->active() || !epoch || m_connection->lineEpoch() != epoch) {
        return false;
    }
    const ConnectionState state = m_connection->state();
    return state == ConnectionState::Disconnected || state == ConnectionState::Error;
}

bool FlexBackend::isConnected() const
{
    return m_wanMode ? m_wanSession->isConnected()
        : m_connection && !m_lanSession->closing() && m_connection->isConnected();
}

bool FlexBackend::connectionClosing() const
{
    return m_wanSession->closing() || m_lanSession->closing();
}

void FlexBackend::decideConnectionCertificate(quint64 attempt, bool accept)
{
    if (m_wanMode) { m_wanSession->decideCertificate(attempt, accept); }
}

void FlexBackend::setSliceFrequency(int sliceId, double hz)
{
    sendSliceTune(sliceId, {hz, SliceTuneRequest::PanIntent::PreservePan});
}

void FlexBackend::requestSliceTune(int sliceId, const SliceTuneRequest& request)
{
    sendSliceTune(sliceId, request);
}

void FlexBackend::sendSliceTune(int sliceId, const SliceTuneRequest& request)
{
    // FlexLib 4.2.18 Slice.Freq: MHz/f6, with autopan=0 only when the caller
    // wants to retain the pan. Every variant uses the guarded slice sink.
    QString command = QStringLiteral("slice tune %1 %2")
        .arg(sliceId).arg(request.frequencyHz / 1'000'000.0, 0, 'f', 6);
    if (request.panIntent == SliceTuneRequest::PanIntent::PreservePan) {
        command += QStringLiteral(" autopan=0");
    }
    sendSlice(command);
}

void FlexBackend::requestSliceFilter(int sliceId, const SliceFilterRequest& request)
{
    // The radio restores its per-mode passband. A desktop polarity repair
    // must not overwrite it; explicit operator and adaptive edits still do.
    if (request.origin != SliceFilterRequest::Origin::ModeNormalization) {
        setSliceFilter(sliceId, request.lowHz, request.highHz);
    }
}

ReceiveDispatch FlexBackend::requestSliceAgcThresholdMode(int sliceId, AgcThresholdMode mode)
{
    if (sliceId < 0 || (mode != AgcThresholdMode::Manual && mode != AgcThresholdMode::Automatic)
        || !capabilities().autoAgcThresholdControl || !m_autoAgcThresholdLicenseProvider
        || !m_autoAgcThresholdLicenseProvider() || (!m_sliceSink && !m_sink)) {
        return ReceiveDispatch::Unsupported;
    }
    // FlexLib 4.3.16 Slice.AGCThresholdMode writes only the selected mode.
    sendSlice(QStringLiteral("slice set %1 agc_threshold_mode=%2").arg(sliceId).arg(
        mode == AgcThresholdMode::Automatic ? QStringLiteral("auto") : QStringLiteral("manual")));
    return ReceiveDispatch::Dispatched;
}

void FlexBackend::requestSliceAgc(int sliceId, const SliceAgcRequest& request)
{
    if (sliceId < 0 || !request.valid()) { return; }
    // FlexLib 4.2.18 Slice: each AGC setter writes only its own field.
    switch (request.field) {
    case SliceAgcRequest::Field::Mode:
        sendSlice(QStringLiteral("slice set %1 agc_mode=%2").arg(sliceId).arg(request.mode));
        break;
    case SliceAgcRequest::Field::Threshold:
        sendSlice(QStringLiteral("slice set %1 agc_threshold=%2").arg(sliceId).arg(request.threshold));
        break;
    case SliceAgcRequest::Field::OffLevel:
        sendSlice(QStringLiteral("slice set %1 agc_off_level=%2").arg(sliceId).arg(request.offLevel));
        break;
    }
}

ReceiveDispatch FlexBackend::requestDspParameterReset(int sliceId, DspParameterResetTarget target,
                                                       const RadioControlFence& current,
                                                       const RadioControlCompletion& completion)
{
    if (QThread::currentThread() != thread()) {
        return ReceiveDispatch::Unsupported;
    }
    const QPointer<FlexBackend> self(this);
    const quint64 generation = m_commandSinkGeneration;
    const RadioCapabilities caps = capabilities();
    const std::optional<DspParameterResetControl> control = caps.dspParameterReset;
    if (sliceId < 0 || sliceId >= caps.maxSlices || !control || !control->permits(target)
        || (current && !current()) || !self || generation != m_commandSinkGeneration) {
        return ReceiveDispatch::Unsupported;
    }
    QString algorithm;
    // FlexLib 4.3.16 Slice.SendDspControlsResetCommand: fixed protocol whitelist.
    switch (target) {
    case DspParameterResetTarget::All: algorithm = QStringLiteral("all"); break;
    case DspParameterResetTarget::Nr: algorithm = QStringLiteral("nr"); break;
    case DspParameterResetTarget::Anf: algorithm = QStringLiteral("anf"); break;
    case DspParameterResetTarget::Nrl: algorithm = QStringLiteral("lms_nr"); break;
    case DspParameterResetTarget::Anfl: algorithm = QStringLiteral("lms_anf"); break;
    case DspParameterResetTarget::Nrf: algorithm = QStringLiteral("nrf"); break;
    case DspParameterResetTarget::Nrs: algorithm = QStringLiteral("speex_nr"); break;
    case DspParameterResetTarget::Anft: algorithm = QStringLiteral("anft"); break;
    default: return ReceiveDispatch::Unsupported;
    }
    const QString command = QStringLiteral("slice reset %1 dsp_param=%2").arg(sliceId).arg(algorithm);
    if (const auto observer = m_sliceSink; observer && !completion) {
        observer(command);
        return ReceiveDispatch::Dispatched;
    }
    const auto sink = m_dspCommandSink;
    const auto fallback = m_sink;
    const CommandReply reply = [self, generation, current, completion](int code, const QString&) {
        if (!completion) {
            return;
        }
        using Kind = RadioControlReply::Kind;
        if (!self || generation != self->m_commandSinkGeneration || (current && !current())) {
            completion({Kind::Cancelled, -1, {}});
            return;
        }
        completion({code == 0 ? Kind::Accepted : code == -1 ? Kind::Failed : Kind::Refused, code, {}});
    };
    const bool dispatched = sink ? sink(command, current, reply, std::nullopt)
                                 : fallback && fallback(command, reply);
    return dispatched ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
}

ReceiveDispatch FlexBackend::requestDspParameter(int sliceId, const DspParameterRequest& request,
                                                  const RadioControlFence& current,
                                                  const RadioControlCompletion& completion,
                                                  const std::optional<SessionCommandGuard>& editGuard)
{
    if (QThread::currentThread() != thread() || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    const QPointer<FlexBackend> self(this);
    const quint64 sinkGeneration = m_commandSinkGeneration;
    const RadioControlFence fence = current;
    const auto sink = m_dspCommandSink;
    const auto fallback = m_sink;
    const auto writer = [sink, fallback, fence](const QString& command, CommandReply reply,
                                                const std::optional<SessionCommandGuard>& edit) {
        return sink ? sink(command, fence, std::move(reply), edit) : fallback(command, std::move(reply));
    };
    const auto permitted = [self, sinkGeneration, fence] {
        if (!self || QThread::currentThread() != self->thread()
            || sinkGeneration != self->m_commandSinkGeneration) {
            return false;
        }
        const bool allowed = !fence || fence();
        // Trusted composition may synchronously retire or rebind the backend.
        return allowed && self && sinkGeneration == self->m_commandSinkGeneration;
    };
    if ((!sink && !fallback) || !permitted()) {
        return ReceiveDispatch::Unsupported;
    }
    const RadioCapabilities caps = capabilities();
    if (sliceId < 0 || sliceId >= caps.maxSlices || !caps.dspParameters
        || !caps.dspParameters->permits(request.parameter) || !permitted()) {
        return ReceiveDispatch::Unsupported;
    }
    const DspParameterSpec* spec = dspParameterSpec(request.parameter);
    const QString value = spec->choices.isEmpty() ? QString::number(request.value)
        : spec->choices.at(request.value);
    for (const DspParameterWire& wire : kDspParameterWire) {
        if (wire.parameter != request.parameter) {
            continue;
        }
        struct ReadbackState {
            bool dispatchKnown{false};
            bool dispatched{false};
            bool replied{false};
            int code{-1};
            bool queued{false};
        };
        const auto state = std::make_shared<ReadbackState>();
        const auto queueReply = [self, sinkGeneration, writer, permitted, state, completion] {
            if (!state->dispatchKnown || !state->dispatched || !state->replied || state->queued) {
                return;
            }
            state->queued = true;
            if (!self || sinkGeneration != self->m_commandSinkGeneration) {
                return;
            }
            QMetaObject::invokeMethod(self.data(), [self, sinkGeneration, writer, permitted, completion,
                                                    code = state->code] {
                using Kind = RadioControlReply::Kind;
                if (!permitted()) {
                    // The radio answered after this edit lost its authority. Say
                    // so, with the radio's code, while this writer is current.
                    if (completion && self && sinkGeneration == self->m_commandSinkGeneration) {
                        completion({Kind::Cancelled, code, {}});
                    }
                    return;
                }
                if (completion) {
                    completion({code == 0 ? Kind::Accepted : code == -1 ? Kind::Failed : Kind::Refused,
                                code, {}});
                }
                if (code == 0 && (!completion || permitted())) {
                    writer(QStringLiteral("sub slice all"), {}, std::nullopt);
                }
            }, Qt::QueuedConnection);
        };
        // Firmware can acknowledge this receive-only whitelist without a status
        // echo. Ask once for authoritative readback after acceptance, never retry.
        const bool dispatched = writer(QStringLiteral("slice set %1 %2=%3").arg(sliceId)
            .arg(QString::fromLatin1(wire.command), value),
            [state, queueReply](int code, const QString&) {
                if (state->replied) {
                    return;
                }
                state->replied = true;
                state->code = code;
                queueReply();
            }, editGuard);
        state->dispatched = dispatched;
        state->dispatchKnown = true;
        queueReply();
        return dispatched ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Unsupported;
}

ReceiveDispatch FlexBackend::requestSliceDsp(int sliceId, const SliceDspRequest& request)
{
    if (sliceId < 0 || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    // FlexLib 4.2.18 Slice.cs: the enable and level setters are independent.
    // Manual notch is not a Flex slice feature (TNF is a different resource).
    QString key;
    switch (request.feature) {
    case SliceDspRequest::Feature::Nb: key = QStringLiteral("nb"); break;
    case SliceDspRequest::Feature::Nr: key = QStringLiteral("nr"); break;
    case SliceDspRequest::Feature::Anf: key = QStringLiteral("anf"); break;
    case SliceDspRequest::Feature::Apf: key = QStringLiteral("apf"); break;
    case SliceDspRequest::Feature::Nrl: key = QStringLiteral("lms_nr"); break;
    case SliceDspRequest::Feature::Nrs: key = QStringLiteral("speex_nr"); break;
    case SliceDspRequest::Feature::Rnn: key = QStringLiteral("rnnoise"); break;
    case SliceDspRequest::Feature::Nrf: key = QStringLiteral("nrf"); break;
    case SliceDspRequest::Feature::Anfl: key = QStringLiteral("lms_anf"); break;
    case SliceDspRequest::Feature::Anft: key = QStringLiteral("anft"); break;
    case SliceDspRequest::Feature::Mn: return ReceiveDispatch::Unsupported;
    }
    // The blanker fill belongs to a host-side blanker; a Flex has no command
    // for it. (A change of blanker arrives as Enabled, which a Flex reads as
    // its one blanker on or off.)
    if (request.field == SliceDspRequest::Field::Fill) {
        return ReceiveDispatch::Unsupported;
    }
    if (request.field == SliceDspRequest::Field::Level) {
        if (request.feature == SliceDspRequest::Feature::Rnn
            || request.feature == SliceDspRequest::Feature::Anft
            || (request.feature == SliceDspRequest::Feature::Nrf && capabilities().dspParameters)) {
            return ReceiveDispatch::Unsupported;
        }
        key += QStringLiteral("_level");
    }
    const int level = request.feature == SliceDspRequest::Feature::Nrs
        ? std::min(request.level, nrsLevelMaximum()) : request.level;
    if (request.field == SliceDspRequest::Field::Level && level != request.level) {
        qCDebug(lcProtocol) << "FlexBackend: NRS level request clamped"
                           << "slice" << sliceId << "requested" << request.level << "sent" << level;
    }
    sendSlice(QStringLiteral("slice set %1 %2=%3").arg(sliceId).arg(key)
                  .arg(request.field == SliceDspRequest::Field::Enabled
                           ? int(request.enabled) : level));
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch FlexBackend::requestSliceAudio(int sliceId, const SliceAudioRequest& request)
{
    if (sliceId < 0 || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    QString key;
    switch (request.field) {
    case SliceAudioRequest::Field::Gain: key = QStringLiteral("audio_level"); break;
    case SliceAudioRequest::Field::Mute: key = QStringLiteral("audio_mute"); break;
    case SliceAudioRequest::Field::Pan: key = QStringLiteral("audio_pan"); break;
    }
    sendSlice(QStringLiteral("slice set %1 %2=%3").arg(sliceId).arg(key).arg(request.value));
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch FlexBackend::requestSliceSquelch(int sliceId, const SliceSquelchRequest& request)
{
    if (request.kind != SliceSquelchRequest::Kind::Manual) {
        return ReceiveDispatch::Unsupported;
    }
    if (sliceId < 0 || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    // FlexLib uses separate commands; a combined write is rejected by some
    // firmware/mode combinations. Repeated UI intent need not rewrite either.
    if (request.enabledChanged) {
        sendSlice(QStringLiteral("slice set %1 squelch=%2").arg(sliceId).arg(int(request.enabled)));
    }
    if (request.levelChanged) {
        sendSlice(QStringLiteral("slice set %1 squelch_level=%2").arg(sliceId).arg(request.level));
    }
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch FlexBackend::requestSliceRxAntenna(int sliceId, const QString& antenna)
{
    // Port names are a single protocol token, not caller-supplied wire text.
    if (sliceId < 0 || antenna.isEmpty() || antenna.size() > 64) {
        return ReceiveDispatch::Unsupported;
    }
    for (const QChar ch : antenna) {
        if (!((ch >= QLatin1Char('A') && ch <= QLatin1Char('Z'))
              || (ch >= QLatin1Char('a') && ch <= QLatin1Char('z'))
              || (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
              || ch == QLatin1Char('_') || ch == QLatin1Char('-')
              || ch == QLatin1Char('/'))) {
            return ReceiveDispatch::Unsupported;
        }
    }
    sendSlice(QStringLiteral("slice set %1 rxant=%2").arg(sliceId).arg(antenna));
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch FlexBackend::requestSliceLock(int sliceId, bool locked)
{
    if (sliceId < 0) {
        return ReceiveDispatch::Unsupported;
    }
    // Per-slice lock, NOT the radio-wide hasRadioDialLock capability.
    sendSlice(QStringLiteral("slice %1 %2")
                  .arg(locked ? QStringLiteral("lock") : QStringLiteral("unlock")).arg(sliceId));
    return ReceiveDispatch::Dispatched;
}

void FlexBackend::setSliceMode(int sliceId, const QString& mode)
{
#ifdef Q_OS_LINUX
    if (m_desktopPd->takeMode(sliceId, mode)) { return; }
#endif
    sendSlice(QStringLiteral("slice set %1 mode=%2").arg(sliceId).arg(mode));
}

void FlexBackend::setSliceFilter(int sliceId, int lowHz, int highHz)
{
#ifdef Q_OS_LINUX
    if (m_desktopPd->takeFilter(sliceId, lowHz, highHz)) { return; }
#endif
    sendSlice(QStringLiteral("filt %1 %2 %3").arg(sliceId).arg(lowHz).arg(highHz));
}

void FlexBackend::setSliceAgc(int sliceId, const QString& mode, int thresholdDb)
{
    // Compatibility paired operation; desktop edits use requestSliceAgc so
    // an edit to one field never reasserts a stale value for another.
    if (!mode.trimmed().isEmpty()) {
        sendSlice(QStringLiteral("slice set %1 agc_mode=%2").arg(sliceId).arg(mode));
    }
    sendSlice(QStringLiteral("slice set %1 agc_threshold=%2").arg(sliceId).arg(thresholdDb));
}

// Manual notch filters (TNF). The radio REPORTS width in Hz but is WRITTEN in
// MHz; keep that wire format. No id is minted locally: `tnf create` makes the
// radio assign one and report `tnf <id> …` status, which RadioModel decodes, so
// this backend never emits notchChanged().
void FlexBackend::createNotch(double centerHz, double widthHz)
{
    // Width is not settable at create time on the Flex wire; the radio picks a
    // default and a follow-up `tnf set` resizes it. Accepted here so the seam
    // reads the same for every backend.
    Q_UNUSED(widthHz);
    send(QStringLiteral("tnf create freq=%1").arg(centerHz / 1.0e6, 0, 'f', 6));
}

void FlexBackend::setNotch(int notchId, const AetherSDR::NotchDelta& delta)
{
    // One command per changed field, which is what the Flex wire takes. A drag
    // therefore still sends two — that is the radio's protocol, not a lost
    // optimization; the delta exists so a HOST-DSP backend can coalesce.
    if (delta.centerHz)
        send(QStringLiteral("tnf set %1 freq=%2")
                 .arg(notchId).arg(*delta.centerHz / 1.0e6, 0, 'f', 6));
    if (delta.widthHz)
        send(QStringLiteral("tnf set %1 width=%2")
                 .arg(notchId).arg(std::max(10.0, *delta.widthHz) / 1.0e6, 0, 'f', 6));
    if (delta.depthDb)
        send(QStringLiteral("tnf set %1 depth=%2")
                 .arg(notchId).arg(std::clamp(*delta.depthDb, 1, 3)));
    if (delta.permanent)
        send(QStringLiteral("tnf set %1 permanent=%2")
                 .arg(notchId).arg(*delta.permanent ? 1 : 0));
    // `active` has no Flex wire equivalent — a TNF is present or removed, and
    // the only bypass is the global tnf_enabled. Ignored rather than emulated
    // by removing and recreating, which would change the notch's id.
}

void FlexBackend::removeNotch(int notchId)
{
    send(QStringLiteral("tnf remove %1").arg(notchId));
}

void FlexBackend::setNotchesEnabled(bool on)
{
    send(QStringLiteral("radio set tnf_enabled=%1").arg(on ? 1 : 0));
}

// Intent ignored: a Flex panadapter's window is genuinely independent of the
// slice, so a drag and a zoom mean the same thing here.
void FlexBackend::setPanCenter(const QString& panId, double hz, PanCenterIntent)
{
    // Flex owns the pan; this is the same write RadioModel already makes on the
    // Flex path, expressed through the seam so a non-Flex backend can implement
    // the same intent its own way.
    sendSlice(QStringLiteral("display pan set %1 center=%2")
                  .arg(panId).arg(hz / 1.0e6, 0, 'f', 6));
}

void FlexBackend::sendTx(const QString& command, const TxCoordinator::Command& fence)
{
    if (!fence.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_txSink) {
        qCWarning(lcProtocol) << "FlexBackend: no operation-fenced TX command sink; refusing command";
        return;
    }
    m_txSink(command, fence);
}

void FlexBackend::setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (operation.independent()) {
        if (key && independentTxControl().activities != 0) {
            const quint32 sequence = m_sequenceProvider();
            const TxCoordinator::Command command{operation, true, completion};
            QMetaObject::invokeMethod(m_connection, [connection = m_connection, sequence, command] {
                connection->writeIndependentPtt(sequence, command);
            }, Qt::QueuedConnection);
        } else {
            // The qualified stop verb owns unkey and its stop-attempt token.
            completion.finish();
        }
        return;
    }
    // Keying is only translated here; the interlock/authorization decision is
    // made above the seam (RFC §6). Matches RadioModel::setTransmit's wire form.
    sendTx(QStringLiteral("xmit %1").arg(key ? 1 : 0), {operation, key, completion});
}

void FlexBackend::setTune(bool on, int tunePowerPercent, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    // FlexLib 4.2.18 Radio.TXTune. Power is a separate radio setting; do not
    // re-send it here. Host-modulating backends need it on this same verb.
    Q_UNUSED(tunePowerPercent);
    sendTx(QStringLiteral("transmit tune %1").arg(on ? 1 : 0), {operation, on, completion});
}

void FlexBackend::setAtu(bool start, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    // FlexLib 4.2.18 Radio.ATUTuneStart / ATUTuneBypass.
    sendTx(start ? QStringLiteral("atu start") : QStringLiteral("atu bypass"), {operation, start, completion});
}

void FlexBackend::abortCwText(const TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    sendTx(QStringLiteral("cwx clear"), {operation, false, completion});
}

void FlexBackend::invokeExtension(const QString& ns, const QString& verb,
                                  quint64 requestId, const QVariant& arg)
{
    // Translate a neutral amp/tuner intent (#4092/#4094) into the SmartSDR relay
    // wire. The device object handle is a Flex detail resolved from this backend's
    // status ingress's decode-side state (ampHandle()/tunerHandle(), #4198) — the intent no
    // longer carries it. Async contract: an awaited call (requestId != 0) gets
    // exactly one reply, never a hang.
    const auto fail = [&](const QString& why) {
        if (requestId != 0)
            emit extensionError(requestId, why);
    };
    if (ns != QLatin1String("flex")) {
        fail(QStringLiteral("unknown extension namespace: %1").arg(ns));
        return;
    }

    const bool on = arg.toMap().value(QStringLiteral("on")).toBool();
    QString cmd;
    if (verb == QLatin1String("amp.operate")) {
        if (m_statusIngress.ampHandle().isEmpty()) { fail(QStringLiteral("flex amp.operate: no amp handle")); return; }
        cmd = QStringLiteral("amplifier set %1 operate=%2").arg(m_statusIngress.ampHandle()).arg(on ? 1 : 0);
    } else if (verb == QLatin1String("tuner.operate")) {
        if (m_statusIngress.tunerHandle().isEmpty()) { fail(QStringLiteral("flex tuner.operate: no tuner handle")); return; }
        cmd = QStringLiteral("tgxl set handle=%1 mode=%2").arg(m_statusIngress.tunerHandle()).arg(on ? 1 : 0);
    } else if (verb == QLatin1String("tuner.bypass")) {
        if (m_statusIngress.tunerHandle().isEmpty()) { fail(QStringLiteral("flex tuner.bypass: no tuner handle")); return; }
        cmd = QStringLiteral("tgxl set handle=%1 bypass=%2").arg(m_statusIngress.tunerHandle()).arg(on ? 1 : 0);
    } else if (verb == QLatin1String("tuner.autotune")) {
        if (m_statusIngress.tunerHandle().isEmpty()) { fail(QStringLiteral("flex tuner.autotune: no tuner handle")); return; }
        cmd = QStringLiteral("tgxl autotune handle=%1").arg(m_statusIngress.tunerHandle());
    } else {
        fail(QStringLiteral("unknown flex verb: %1").arg(verb));
        return;
    }

    send(cmd);
    // Fire-and-forget on the wire: the real device state returns asynchronously
    // via the amplifier/tgxl status decode. Acknowledge dispatch so an awaiting
    // caller (requestId != 0) completes; our own RadioModel routes pass 0.
    if (requestId != 0)
        emit extensionResult(requestId, QVariant(true));
}

void FlexBackend::acceptRadioStatus(const RadioStatusObservation& observation)
{
    const quint64 revision = observation.radio.model ? ++m_radioModelRevision : m_radioModelRevision;
    const QPointer<FlexBackend> alive(this);
    emit radioStatusObserved(observation);
    // Announce the capability revision a model-name change causes (#5594 M1),
    // after RadioModel applied it: capabilities() reads the model back through
    // m_modelProvider. Guarded against the last announced name, because
    // `radio ...` repeats on unrelated edits, and against a newer report that
    // ran during the notification.
    if (!alive || observation.kind != RadioStatusObservation::Kind::Radio || !observation.radio.model
        || revision != m_radioModelRevision || *observation.radio.model == m_announcedModel
        // Only a model the receiver applied: RadioModel drops a report from a
        // session that has begun to end, and capabilities() reads its model.
        || (m_modelProvider && m_modelProvider() != *observation.radio.model)) { return; }
    m_announcedModel = *observation.radio.model;
    emit capabilitiesChanged();
}

void FlexBackend::clearExtensionHandles()
{
    ++m_daxTxSession;
    m_statusIngress.clearDaxTxStreams();
    // Identity replies belong to the same session as the cached encode handles.
    ++m_nicknameSession;
    ++m_tuneOutputSession;
    m_tuneOutputRequests.clear();
    m_statusIngress.clearTuneOutputBands();
    // #4198: forget the amp/tuner encode handles on disconnect/reset so a stale
    // handle can't survive into a reconnect (possibly a different radio).
    m_statusIngress.clearExtensionHandles();
    // #5594 (M1): a reconnect must be able to announce its model again, even if
    // it is the same radio — capabilities were republished from scratch at the
    // connect edge, so the previous session's announcement describes nothing.
    m_announcedModel.clear();
    // #5594 item 3: and it must not inherit the previous radio's capacity — a
    // FLEX-6700 followed by a FLEX-6400 would otherwise keep reporting 8.
    //
    // Deliberately silent. Every other capacity change announces, but this one
    // runs on the disconnect edge, where RadioModel republishes capabilities
    // through connectionStateChanged anyway; announcing here as well would be a
    // duplicate on a path where no client can act on it.
    m_reportedMaxSlices = 0;
    m_reportedMaxPanadapters = 0;
}

void FlexBackend::send(const QString& cmd)
{
    if (m_sink) {
        m_sink(cmd, {});
    }
}

void FlexBackend::sendSlice(const QString& cmd)
{
    if (m_sliceSink) {
        m_sliceSink(cmd);
    } else if (m_sink) {
        m_sink(cmd, {});
    }
}

}  // namespace AetherSDR
