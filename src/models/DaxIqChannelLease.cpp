#include "models/DaxIqChannelLease.h"
#include "core/LogManager.h"
#include "models/RadioModel.h"   // DaxIqModel comes with it; no direct vendor include

namespace AetherSDR {

DaxIqChannelLease::DaxIqChannelLease(RadioModel& radio, int channel, QObject* parent)
    : QObject(parent)
    , m_daxIq(&radio.daxIqModel())
    , m_channel(channel)
{
}

DaxIqChannelLease::~DaxIqChannelLease()
{
    release();
}

std::shared_ptr<DaxIqChannelLease> DaxIqChannelLease::shared(RadioModel& radio, int channel)
{
    return {new DaxIqChannelLease(radio, channel), [](DaxIqChannelLease* lease) { lease->deleteLater(); }};
}

bool DaxIqChannelLease::acquire(const QString& panId, PanBinder binder)
{
    release();
    if (!m_daxIq) {
        return false;
    }
    const bool busy = m_daxIq->stream(m_channel).exists || m_daxIq->createPending(m_channel);
    const bool ourRemoval = busy && m_releasedRevision != 0
        && m_daxIq->streamRevision(m_channel) == m_releasedRevision;
    if (busy && !ourRemoval) {
        qCWarning(lcAudio) << "DaxIqChannelLease: DAX IQ channel" << m_channel << "is already in use";
        return false;
    }
    m_panId = panId;
    m_binder = std::move(binder);
    m_panSent = false;
    m_panConfirmed = false;
    m_waiting = ourRemoval;
    connect(m_daxIq, &DaxIqModel::iqSamplesReady, this, &DaxIqChannelLease::onIqSamples);
    connect(m_daxIq, &DaxIqModel::iqGap, this, [this](int channel) {
        if (channel == m_channel && m_held) {
            emit iqGap();
        }
    });
    connect(m_daxIq, &DaxIqModel::streamChanged, this, &DaxIqChannelLease::onStreamChanged);
    if (!m_waiting && !requestStream()) {
        disconnect(m_daxIq, nullptr, this, nullptr);
        return false;
    }
    m_held = true;
    return true;
}

bool DaxIqChannelLease::requestStream()
{
    m_requesting = true;
    const bool requested = m_daxIq->createStream(m_channel);
    m_requesting = false;
    m_revision = m_daxIq->streamRevision(m_channel);
    return requested;
}

void DaxIqChannelLease::release()
{
    if (!m_held) {
        return;
    }
    m_held = false;
    if (m_daxIq) {
        // Only remove the stream this lease created; a newer revision
        // belongs to someone else.
        if (!m_waiting && m_daxIq->streamRevision(m_channel) == m_revision) {
            m_releasedRevision = m_revision;
            m_daxIq->removeStream(m_channel);
        }
        disconnect(m_daxIq.data(), nullptr, this, nullptr);
    }
    m_waiting = false;
    m_binder = nullptr;
}

void DaxIqChannelLease::drop(const char* why)
{
    qCWarning(lcAudio) << "DaxIqChannelLease: DAX IQ channel" << m_channel << why << "- releasing";
    m_held = false;
    m_waiting = false;
    m_binder = nullptr;
    if (m_daxIq) {
        disconnect(m_daxIq.data(), nullptr, this, nullptr);
    }
    emit lost();
}

bool DaxIqChannelLease::stillOwner()
{
    if (!m_held || m_waiting) {
        return false;
    }
    if (m_daxIq && m_daxIq->streamRevision(m_channel) == m_revision) {
        return true;
    }
    // Removed (revision moved on) or recreated by someone else: that stream
    // and whatever pan it is bound to are not ours to read, bind or remove.
    drop("changed owner");
    return false;
}

void DaxIqChannelLease::rebindPan(const QString& panId, PanBinder binder)
{
    if (!m_held) {
        return;
    }
    m_panId = panId;
    m_binder = std::move(binder);
    m_panSent = false;
    m_panConfirmed = false;
    onStreamChanged(m_channel);
}

void DaxIqChannelLease::onIqSamples(int channel, QVector<float> iq, int sampleRate, qint64 radioTimeNs)
{
    // Until the radio confirms the binding this could be another pan's IQ.
    if (channel == m_channel && stillOwner() && m_panConfirmed) {
        emit iqSamples(std::move(iq), sampleRate, radioTimeNs);
    }
}

void DaxIqChannelLease::onStreamChanged(int channel)
{
    if (!m_held || m_requesting || !m_daxIq || channel != m_channel) {
        return;
    }
    const auto& s = m_daxIq->stream(m_channel);
    const bool pending = m_daxIq->createPending(m_channel);
    if (m_waiting) {
        if (!s.exists && !pending) {
            m_waiting = false;
            if (!requestStream()) {
                drop("could not be requested");
            }
        } else if (m_daxIq->streamRevision(m_channel) != m_releasedRevision) {
            m_waiting = false;
            drop("was taken before it could be requested");
        }
        return;
    }
    if (!stillOwner()) {
        return;
    }
    if (!s.exists) {
        if (!pending) {
            drop("was refused by the radio");
        }
        return;
    }
    if (s.streamId == 0 || m_panId.isEmpty()) {
        return;
    }
    const bool onOurPan = s.panId.toUInt(nullptr, 16) == m_panId.toUInt(nullptr, 16);
    if (m_panConfirmed && !onOurPan) {
        drop("was moved to another pan");
        return;
    }
    m_panConfirmed = onOurPan;
    if (!m_panSent) {
        m_panSent = m_binder && m_binder(m_panId, m_channel);
        if (!m_panSent) {
            qCWarning(lcAudio) << "DaxIqChannelLease: could not bind DAX IQ channel to pan" << m_panId;
        }
    }
}

} // namespace AetherSDR
