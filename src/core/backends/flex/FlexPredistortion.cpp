#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/RadioConnection.h"
#ifdef Q_OS_LINUX
#include "core/backends/flex/FlexDesktopPd.h"
#endif

#include <QPointer>

#include <utility>

namespace AetherSDR {

void FlexBackend::initializeDesktopPd()
{
#ifdef Q_OS_LINUX
    m_desktopPd = new FlexDesktopPd(this);
    m_desktopPdAudio = m_desktopPd->audioTap();
    // On the connection's own thread, before the line is queued for this one.
    connect(m_connection, &RadioConnection::lineReceived, m_connection,
            [tap = m_desktopPd->lineTap()](const ParsedMessage& line, quint64) { tap(line); },
            Qt::DirectConnection);
    connect(m_desktopPd, &FlexDesktopPd::statusChanged, this, &IRadioBackend::predistortionStatusChanged);
    connect(m_desktopPd, &FlexDesktopPd::observed, &m_antennaIq,
            qOverload<const SliceObservation&>(&FlexAntennaIqSource::filter));
    connect(&m_statusIngress, &FlexStatusIngress::sliceObserved, this, [this](SliceObservation slice) {
        if (!m_desktopPd) { return; }   // on the way down
        if (slice.values.mode == FlexDesktopPd::kMode && !m_desktopPd->engaged()) { lendRadioToDesktopPd(); }
        m_desktopPd->mask(slice);
        m_antennaIq.filter(slice);
    });
#else
    connect(&m_statusIngress, &FlexStatusIngress::sliceObserved, &m_antennaIq,
            qOverload<const SliceObservation&>(&FlexAntennaIqSource::filter));
#endif
}

bool FlexBackend::desktopPdEngaged() const
{
#ifdef Q_OS_LINUX
    return m_desktopPd && m_desktopPd->engaged();
#else
    return false;
#endif
}

void FlexBackend::lendRadioToDesktopPd()
{
#ifdef Q_OS_LINUX
    const QPointer<FlexBackend> self(this);
    m_desktopPd->setRadio({[self](const QString& command, FlexDesktopPd::Reply reply) {
        if (!self || !self->m_sink) { return false; }
        if (!reply) { return self->m_sink(command, {}); }
        // A sink that fails to write may answer and also report the failure.
        const auto pending = std::make_shared<FlexDesktopPd::Reply>(std::move(reply));
        return self->m_sink(command, [pending](int code, const QString& body) {
            if (const auto answer = std::exchange(*pending, {})) { answer(code, body); }
        });
    }, m_connection->radioAddress(), m_daxTxClientHandleProvider ? m_daxTxClientHandleProvider() : 0});
#endif
}

ReceiveDispatch FlexBackend::requestPredistortion(const PredistortionRequest& request)
{
#ifdef Q_OS_LINUX
    if (request.action == PredistortionRequest::Action::Engage) {
        if (!isConnected() || m_wanMode || !m_connection) { return ReceiveDispatch::Unsupported; }
        lendRadioToDesktopPd();
    }
    return m_desktopPd->request(request) ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
#else
    Q_UNUSED(request);
    return ReceiveDispatch::Unsupported;
#endif
}

void FlexBackend::submitPredistortionFeedback(std::span<const float> iq, double fullScale, bool gap)
{
#ifdef Q_OS_LINUX
    m_desktopPd->submitFeedback(iq, fullScale, gap);
#else
    Q_UNUSED(iq);
    Q_UNUSED(fullScale);
    Q_UNUSED(gap);
#endif
}

} // namespace AetherSDR
