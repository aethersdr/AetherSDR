#include "core/backends/flex/FlexBackend.h"

#include "core/backends/flex/FlexWaveformTransport.h"
#include "core/backends/flex/RadioConnection.h"

#include <memory>
#include <utility>

namespace AetherSDR {

namespace {

WaveformTxState toSeam(FlexWaveformTransport::TxState state)
{
    switch (state) {
    case FlexWaveformTransport::TxState::Idle: return WaveformTxState::Idle;
    case FlexWaveformTransport::TxState::Voice: return WaveformTxState::Voice;
    case FlexWaveformTransport::TxState::Draining: return WaveformTxState::Draining;
    case FlexWaveformTransport::TxState::Cancelled: return WaveformTxState::Cancelled;
    }
    return WaveformTxState::Idle;
}

} // namespace

// A client-hosted waveform: `waveform create` and its `waveform set` tail on this
// connection, then VITA-49 passband to and from the radio on a UDP port we bind.
// The wire sequence and the stream handling live in FlexWaveformTransport; this
// is the seam around it. Everything it emits, it emits from this thread, because
// the transport lives here too.
ReceiveDispatch FlexBackend::requestWaveformSession(const WaveformSessionRequest& request,
                                                    const RadioControlCompletion& completion,
                                                    const RadioControlFence& current)
{
    using Action = WaveformSessionRequest::Action;
    if (!request.valid() || !m_sink || (current && !current())
        || !capabilities().waveformHost.has_value()) {
        return ReceiveDispatch::Unsupported;
    }
    const auto answer = [&completion] {
        if (completion) { completion({RadioControlReply::Kind::Accepted, 0, {}}); }
    };

    if (request.action == Action::Open) {
        const QHostAddress radio = !m_waveformRadioAddressForTest.isNull()
            ? m_waveformRadioAddressForTest
            : m_connection ? m_connection->radioAddress() : QHostAddress();
        if (m_waveformSession || radio.isNull()) { return ReceiveDispatch::Unsupported; }
        const QString name = request.name;
        auto* transport = new FlexWaveformTransport(this);
        m_waveformSession = transport;
        m_waveformSessionName = name;
        m_waveformOpenCompletion = completion;

        // A reply can arrive after the session closed. The provider sorts that
        // out itself, because an unanswered create still needs cleaning up; it
        // may then send through this sink, so the sink must not outlive us.
        const QPointer<FlexBackend> self(this);
        transport->setCommandSink(
            [self, this](const QString& command, FlexWaveformProvider::ReplyFn reply) {
                if (!self) { return; }
                // A sink that fails to write may answer and also report the failure.
                const auto pending = std::make_shared<FlexWaveformProvider::ReplyFn>(std::move(reply));
                const auto once = [pending](int code, const QString& body) {
                    if (const auto answer = std::exchange(*pending, {})) { answer(code, body); }
                };
                if (!m_sink || !m_sink(command, *pending ? CommandReply(once) : CommandReply{})) {
                    once(-1, QStringLiteral("not dispatched"));
                }
            });
        transport->setRadioAddress(radio);
        if (m_waveformContestTimingForTest) {
            transport->provider()->setContestTimingForTest(m_waveformContestTimingForTest->first,
                                                           m_waveformContestTimingForTest->second);
        }
        connect(this, &IRadioBackend::sliceObserved, transport,
                [transport](const SliceObservation& slice) {
            if (slice.reportedModeList) {
                transport->provider()->onModeOffers(
                    slice.reportedModeList->split(QLatin1Char(','), Qt::SkipEmptyParts));
            }
        });

        connect(transport, &FlexWaveformTransport::ready, this, [this, name] {
            if (const auto done = std::exchange(m_waveformOpenCompletion, {})) {
                done({RadioControlReply::Kind::Accepted, 0, {}});
            }
            emit waveformSessionEvent({name, WaveformSessionEvent::Kind::Opened,
                                       WaveformTxState::Idle, {}});
        });
        connect(transport, &FlexWaveformTransport::failed, this, [this, name](const QString& reason) {
            if (const auto done = std::exchange(m_waveformOpenCompletion, {})) {
                done({RadioControlReply::Kind::Failed, -1, reason});
            }
            emit waveformSessionEvent({name, WaveformSessionEvent::Kind::Failed,
                                       WaveformTxState::Idle, reason});
            closeWaveformSession(reason);
        });
        connect(transport, &FlexWaveformTransport::yielded, this, [this, name] {
            // The session is open and waits. Left unanswered, the request times out and
            // is reported as a refusal.
            if (const auto done = std::exchange(m_waveformOpenCompletion, {})) {
                done({RadioControlReply::Kind::Accepted, 0, {}});
            }
            emit waveformSessionEvent({name, WaveformSessionEvent::Kind::Yielded,
                                       WaveformTxState::Idle, {}});
        });
        connect(transport, &FlexWaveformTransport::rxPassband, this,
                [this, name](const std::vector<std::complex<float>>& block) {
            emit waveformRxBlock({name, block});
        });
        connect(transport, &FlexWaveformTransport::txClockTick, this,
                [this, name](int samples, bool synthesized) {
            emit waveformTxClock(name, samples, synthesized);
        });
        connect(transport, &FlexWaveformTransport::txStateChanged, this,
                [this, name](FlexWaveformTransport::TxState state) {
            emit waveformSessionEvent({name, WaveformSessionEvent::Kind::TxStateChanged,
                                       toSeam(state), {}});
        });
        connect(transport, &FlexWaveformTransport::readyToUnkey, this, [this, name] {
            emit waveformSessionEvent({name, WaveformSessionEvent::Kind::ReadyToUnkey,
                                       WaveformTxState::Idle, {}});
        });
        connect(transport, &FlexWaveformTransport::txCancelled, this,
                [this, name](const QString& reason) {
            emit waveformSessionEvent({name, WaveformSessionEvent::Kind::TxCancelled,
                                       WaveformTxState::Cancelled, reason});
        });

        // A bind failure reports through failed() before start() returns, which
        // answers the completion and closes the session, so either way the
        // caller hears the outcome there.
        transport->start(request.spec);
        return ReceiveDispatch::Dispatched;
    }

    if (!m_waveformSession || request.name != m_waveformSessionName) {
        return ReceiveDispatch::Unsupported;
    }
    switch (request.action) {
    case Action::Open: break;
    case Action::Close: closeWaveformSession(QStringLiteral("closed by the client")); break;
    case Action::BeginTx: m_waveformSession->beginTx(); break;
    case Action::EndTx: m_waveformSession->requestEndTx(); break;
    case Action::TailComplete: m_waveformSession->notifyTxTailComplete(); break;
    case Action::CancelTx: m_waveformSession->cancelTx(request.reason); break;
    }
    answer();
    return ReceiveDispatch::Dispatched;
}

void FlexBackend::submitWaveformAudio(const QString& name, WaveformAudioPath path,
                                      const std::vector<float>& mono)
{
    if (!m_waveformSession || name != m_waveformSessionName) { return; }
    switch (path) {
    case WaveformAudioPath::Receive: m_waveformSession->submitDecodedAudio(mono); break;
    case WaveformAudioPath::Transmit: m_waveformSession->submitModulatedAudio(mono); break;
    }
}

void FlexBackend::closeWaveformSession(const QString& reason, bool report)
{
    FlexWaveformTransport* transport = m_waveformSession.data();
    if (!transport) { return; }
    const QString name = std::exchange(m_waveformSessionName, {});
    m_waveformSession.clear();
    disconnect(transport, nullptr, this, nullptr);
    if (const auto done = std::exchange(m_waveformOpenCompletion, {}); done && report) {
        done({RadioControlReply::Kind::Cancelled, -1, reason});
    }
    transport->stop();  // `waveform remove`, then the socket
    if (!report) {
        delete transport;  // the destructor: no event loop left to defer to
        return;
    }
    // Possibly inside one of its own signals (failed), so not a plain delete.
    transport->deleteLater();
    emit waveformSessionEvent({name, WaveformSessionEvent::Kind::Closed,
                               WaveformTxState::Idle, reason});
}

} // namespace AetherSDR
