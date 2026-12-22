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

bool DaxIqChannelLease::acquire(const QString& panId, PanBinder binder)
{
    release();
    if (!m_daxIq || m_daxIq->stream(m_channel).exists || m_daxIq->createPending(m_channel)) {
        qCWarning(lcAudio) << "DaxIqChannelLease: DAX IQ channel" << m_channel << "is already in use";
        return false;
    }
    m_panId = panId;
    m_binder = std::move(binder);
    m_panSent = false;
    connect(m_daxIq, &DaxIqModel::iqSamplesReady, this, &DaxIqChannelLease::onIqSamples);
    connect(m_daxIq, &DaxIqModel::streamChanged, this, &DaxIqChannelLease::onStreamChanged);
    if (!m_daxIq->createStream(m_channel)) {
        disconnect(m_daxIq, nullptr, this, nullptr);
        return false;
    }
    m_revision = m_daxIq->streamRevision(m_channel);
    m_held = true;
    return true;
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
        if (m_daxIq->streamRevision(m_channel) == m_revision) {
            m_daxIq->removeStream(m_channel);
        }
        disconnect(m_daxIq.data(), nullptr, this, nullptr);
    }
    m_binder = nullptr;
}

bool DaxIqChannelLease::stillOwner()
{
    if (!m_held) {
        return false;
    }
    if (m_daxIq && m_daxIq->streamRevision(m_channel) == m_revision) {
        return true;
    }
    // Removed (revision moved on) or recreated by someone else: that stream
    // and whatever pan it is bound to are not ours to read, bind or remove.
    qCWarning(lcAudio) << "DaxIqChannelLease: DAX IQ channel" << m_channel << "changed owner; releasing";
    m_held = false;
    m_panSent = false;
    m_binder = nullptr;
    if (m_daxIq) {
        disconnect(m_daxIq.data(), nullptr, this, nullptr);
    }
    emit lost();
    return false;
}

void DaxIqChannelLease::rebindPan(const QString& panId, PanBinder binder)
{
    if (!stillOwner()) {
        return;
    }
    m_panId = panId;
    m_binder = std::move(binder);
    m_panSent = false;
    onStreamChanged(m_channel);
}

void DaxIqChannelLease::onIqSamples(int channel, QVector<float> iq, int sampleRate)
{
    if (channel == m_channel && stillOwner()) {
        emit iqSamples(std::move(iq), sampleRate);
    }
}

void DaxIqChannelLease::onStreamChanged(int channel)
{
    if (!m_held || !m_daxIq || channel != m_channel || !stillOwner()) {
        return;
    }
    if (m_panSent || m_panId.isEmpty()) {
        return;
    }
    const auto& s = m_daxIq->stream(m_channel);
    if (!s.exists || s.streamId == 0) {
        return;
    }
    m_panSent = m_binder && m_binder(m_panId, m_channel);
    if (!m_panSent) {
        qCWarning(lcAudio) << "DaxIqChannelLease: could not bind DAX IQ channel to pan" << m_panId;
    }
}

} // namespace AetherSDR
