#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexReceiveData.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/LogManager.h"
#include "core/NetworkSettings.h"
#include "core/UdpRegistrationPolicy.h"
#include <QPointer>
#include <QScopeGuard>
#include <QThread>
#include <QTimer>
#include <memory>
#include <type_traits>
#include <utility>

namespace AetherSDR {

void FlexBackend::initializeReceiveData()
{
    m_receiveData = std::make_shared<FlexReceiveData>([this](quint64 generation) {
        // close() synchronizes with this event-posting callback before teardown.
        QMetaObject::invokeMethod(this, [this, generation] { drainReceiveData(generation); },
                                  Qt::QueuedConnection);
    });
}

void FlexBackend::retireReceiveData()
{
    selectReceiveAudioStream(0);
    if (!m_receiveData->sessionLease()) { return; }
    ++m_receiveBinding;
    m_receiveData->retire();
    m_panStream->retireDisplaySession();
    resetReceiveObservations();
}

void FlexBackend::resetReceiveObservations()
{
    // Traffic counters are cumulative for this transport's lifetime. Only
    // session-local observations disappear at disconnect.
    m_receiveTelemetry.lease.reset();
    m_receiveTelemetry.localEndpoint.clear();
    m_receiveTelemetry.firstPacketSeen = false;
    m_receiveTelemetry.gapMs = 0;
    m_receiveTelemetry.gapMaxMs = 0;
    m_receiveTelemetry.jitterMs = 0;
}

void FlexBackend::syncReceiveDisplays(const ReceiveDisplays& desired)
{
    // Release first so replacements can use a slot even at the admission limit.
    // Unchanged registrations retain their leases, in-flight rows and calibration.
    const ReceiveDisplays active = m_panStream->registeredDisplays();
    for (quint32 id : active.pans) {
        if (!desired.pans.contains(id)) { m_panStream->unregisterPanStream(id); }
    }
    for (quint32 id : active.waterfalls) {
        if (!desired.waterfalls.contains(id)) { m_panStream->unregisterWfStream(id); }
    }
    for (quint32 id : desired.pans) {
        if (!active.pans.contains(id)) { m_panStream->registerPanStream(id); }
    }
    for (quint32 id : desired.waterfalls) {
        if (!active.waterfalls.contains(id)) { m_panStream->registerWfStream(id); }
    }
}

SpectrumDecodeScale FlexBackend::setReceiveRange(quint32 id, float low, float high, bool waitForEcho)
{
    return m_panStream->setDbmRange(id, low, high, waitForEcho);
}

void FlexBackend::cancelReceiveRange(quint32 id)
{
    m_panStream->cancelPendingDbmRange(id);
}

void FlexBackend::setReceiveHeight(quint32 id, int pixels)
{
    m_panStream->setYPixels(id, pixels);
}

std::optional<ReceiveStreamDiagnostics> FlexBackend::receiveStreamDiagnostics() const
{
    if (!m_receiveData->sessionLease()) { return ReceiveStreamDiagnostics{}; }
    return m_panStream->streamDiagnostics();
}

void FlexBackend::resetReceiveOrphans()
{
    m_panStream->resetOrphanStreams();
}

void FlexBackend::setReceiveBufferBytes(int bytes)
{
    if (bytes < NetworkSettings::kMinRcvBufBytes || bytes > NetworkSettings::kMaxRcvBufBytes) { return; }
    const ReceiveDataLease binding = m_receiveData->sessionLease();
    if (!binding) { return; }
    QMetaObject::invokeMethod(m_panStream, [stream = m_panStream, bytes, binding] {
        if (binding->current()) { stream->setReceiveBufferSizeBytes(bytes); }
    }, Qt::QueuedConnection);
}

void FlexBackend::setReceiveConcealment(bool enabled)
{
    const ReceiveDataLease binding = m_receiveData->sessionLease();
    if (!binding) { return; }
    QMetaObject::invokeMethod(m_panStream, [stream = m_panStream, enabled, binding] {
        if (binding->current()) { stream->setPacketLossConcealment(enabled); }
    }, Qt::QueuedConnection);
}

QVector<AudioStreamDiagnostics> FlexBackend::audioStreamDiagnostics() const
{
    return m_panStream->audioStreamDiagnostics();
}

void FlexBackend::resetAudioStreamDiagnostics()
{
    const ReceiveDataLease binding = m_receiveData->sessionLease();
    if (!binding) { return; }
    QMetaObject::invokeMethod(m_panStream, [stream = m_panStream, binding] {
        if (binding->current()) { stream->resetAudioStreamDiagnostics(); }
    }, Qt::QueuedConnection);
}

void FlexBackend::registerReceiveTransport(const SessionCommandGuard& guard, const RadioControlCompletion& done)
{
    registerReceivePort(guard, done, false);
}

void FlexBackend::registerReceivePort(const SessionCommandGuard& guard, const RadioControlCompletion& done,
                                      bool retry)
{
    using Kind = RadioControlReply::Kind;
    if (!guard.current() || !isConnected() || !done) { return; }
    const quint64 binding = ++m_receiveBinding;
    const QPointer<FlexBackend> owner(this);
    const ReceiveTransportResult transport = startReceiveTransport(retry);
    if (!owner || binding != m_receiveBinding || !guard.current() || !isConnected()) { return; }
    if (retry) { resetReceiveObservations(); }
    if (transport.ready && !m_wanMode && !retry && transport.transport == ReceiveTransportResult::Transport::Synthetic) {
        done({Kind::Accepted, 0, {}});
        return;
    }
    const bool wan = transport.transport == ReceiveTransportResult::Transport::Wan;
    const quint16 port = transport.localPort;
    if (!transport.ready || !port || wan != m_wanMode) {
        qCWarning(lcProtocol) << "Flex: UDP stream setup failed";
        done({Kind::Failed, -1, retry
            ? tr("UDP port is already in use by another Flex client, and AetherSDR could not switch to a free UDP port.")
            : tr("UDP stream setup failed. If connecting over VPN, ensure UDP traffic from the radio is routable.")});
        return;
    }
    qCInfo(lcProtocol) << "Flex: client udpport requested" << port;
    const auto answered = std::make_shared<bool>(false);
    const auto reply = [owner, binding, guard, done, retry, port, wan, answered](const SessionControlReply& reply) {
        // A stale reply completes nothing. Its binding or session was replaced,
        // and RadioModel's continuation is fenced on that same session.
        if (std::exchange(*answered, true) || !owner || binding != owner->m_receiveBinding
            || !guard.current() || !owner->isConnected()) { return; }
        const RadioControlReply& result = reply.result;
        if (!retry && result.kind == Kind::Refused
            && shouldRetryLanUdpPortRegistration(wan, result.code, result.message)) {
            qCWarning(lcProtocol) << "Flex: client udpport collision" << port;
            owner->registerReceivePort(guard, done, true);
            return;
        }
        // Some LAN firmware refuses the compatibility command after accepting
        // the UDP probe. That refusal is tolerated, but a LAN reply that never
        // arrived or was never sent (Failed, Cancelled) ends the connection.
        // WAN registers through udp_register, and FlexLib sends no client
        // udpport there (Radio.cs:2384, v4.3.16), so any first WAN reply is
        // tolerated. Nothing masks a failed retry, which is LAN-only.
        if (!reply.accepted() && (retry || (!wan && result.kind != Kind::Refused))) {
            qCWarning(lcProtocol) << "Flex: UDP stream setup failed" << port << result.code;
            done({Kind::Failed, result.code,
                  tr("UDP port registration failed on port %1: %2").arg(port).arg(result.message)});
            return;
        }
        if (reply.accepted()) {
            qCInfo(lcProtocol) << "Flex: client udpport registered" << port;
        } else {
            qCDebug(lcProtocol) << "Flex: using UDP probe after registration reply" << result.code;
        }
        if (!wan) {
            auto* watchdog = new QTimer(owner.data());
            watchdog->setSingleShot(true);
            // A coarse timeout can report a missing packet before the 10 s grace period ends.
            watchdog->setTimerType(Qt::PreciseTimer);
            connect(watchdog, &QTimer::timeout, watchdog, &QObject::deleteLater);
            connect(watchdog, &QTimer::timeout, owner.data(), [owner, binding, guard] {
                if (owner && binding == owner->m_receiveBinding && guard.current()
                    && owner->isConnected() && !owner->m_panStream->hasReceivedPackets()) {
                    emit owner->receiveDataMissing();
                }
            });
            watchdog->start(10000);
        }
        done({Kind::Accepted, 0, {}});
    };
    if (requestSessionControl(SessionControlRequest::udpPort(port), guard, reply) != ReceiveDispatch::Dispatched) {
        reply({{Kind::Cancelled, -1, tr("Registration was not dispatched.")}});
    }
}

void FlexBackend::drainReceiveData(quint64 generation)
{
    Q_ASSERT(QThread::currentThread() == thread());
    // A nested event loop in a consumer must not drain newer rows before the
    // remainder of this batch. The buffer also survives reentrant destruction.
    const std::shared_ptr<FlexReceiveData> buffer = m_receiveData;
    if (!buffer->beginDrain()) { return; }
    const auto finish = qScopeGuard([buffer] { buffer->endDrain(); });
    const QVector<FlexReceiveData::Event> events = buffer->take(generation);
    const QPointer<FlexBackend> owner(this);
    for (const FlexReceiveData::Event& event : events) {
        if (!owner) { return; }
        std::visit([&owner](const auto& payload) {
            if (!payload.current()) { return; }
            using Payload = std::decay_t<decltype(payload)>;
            if constexpr (std::is_same_v<Payload, ReceiveSpectrumFrame>) {
                emit owner->receiveSpectrumReady(payload);
            } else if constexpr (std::is_same_v<Payload, ReceiveWaterfallRow>) {
                emit owner->receiveWaterfallReady(payload);
            } else if constexpr (std::is_same_v<Payload, ReceiveMeterBatch>) {
                emit owner->receiveMetersReady(payload);
            } else {
                // Read on demand through receiveTelemetry().
                owner->m_receiveTelemetry = payload;
            }
        }, event);
    }
}

} // namespace AetherSDR
