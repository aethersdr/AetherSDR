#include "core/CquamDemodulator.h"
#include "core/CquamDsp.h"
#include "core/LogManager.h"
#include "models/DaxIqModel.h"

#include <QTimer>

#include <cmath>

namespace AetherSDR {

namespace {
// A DAX IQ stream delivers packets every few ms; this long without one means
// the stream stalled or was removed, and mono must take over again.
constexpr int kStallMs = 600;
// A stopped stream still sends zeros or ±1 LSB dither; below this the decoded
// "audio" is meaningless, so it counts as not flowing.
constexpr float kIdleRms = 1e-4f;
} // namespace

CquamDemodulator::CquamDemodulator(QObject* parent)
    : QObject(parent)
    , m_stallTimer(new QTimer(this))
{
    m_stallTimer->setInterval(200);
    connect(m_stallTimer, &QTimer::timeout, this, &CquamDemodulator::checkStall);
}

CquamDemodulator::~CquamDemodulator()
{
    stop();
}

bool CquamDemodulator::start(DaxIqModel* daxIq, const QString& panId)
{
    stop();
    if (!daxIq || daxIq->stream(DAX_CHANNEL).exists || daxIq->createPending(DAX_CHANNEL)) {
        qCWarning(lcAudio) << "CquamDemodulator: DAX IQ channel" << DAX_CHANNEL << "is already in use";
        return false;
    }
    m_daxIq = daxIq;
    m_panId = panId;
    m_panSent = false;
    m_suspended = false;
    connect(daxIq, &DaxIqModel::iqSamplesReady, this, &CquamDemodulator::onIqSamples);
    connect(daxIq, &DaxIqModel::streamChanged, this, &CquamDemodulator::onStreamChanged);
    if (!daxIq->createStream(DAX_CHANNEL)) {
        disconnect(daxIq, nullptr, this, nullptr);
        m_daxIq = nullptr;
        return false;
    }
    m_iqRevision = daxIq->streamRevision(DAX_CHANNEL);
    m_active = true;
    m_lastSamples.invalidate();
    m_stallTimer->start();
    qCInfo(lcAudio) << "CquamDemodulator: started, pan" << panId;
    return true;
}

void CquamDemodulator::stop()
{
    if (!m_active) {
        return;
    }
    m_active = false;
    m_stallTimer->stop();
    if (m_daxIq) {
        // Only remove the stream this demodulator created; a newer revision
        // belongs to someone else.
        if (m_daxIq->streamRevision(DAX_CHANNEL) == m_iqRevision) {
            m_daxIq->removeStream(DAX_CHANNEL);
        }
        disconnect(m_daxIq.data(), nullptr, this, nullptr);
        m_daxIq = nullptr;
    }
    m_dsp.reset();
    setFlowing(false);
    if (m_lastPilotLocked) {
        m_lastPilotLocked = false;
        emit pilotLockChanged(false);
    }
}

void CquamDemodulator::setAudioBandwidthHz(float hz)
{
    m_bandwidthHz = hz;
    if (m_dsp) {
        m_dsp->setAudioBandwidthHz(hz);
    }
}

void CquamDemodulator::setFreqOffsetHz(float offsetHz)
{
    // A retune of more than the carrier loop's range is a new station:
    // reacquire from scratch rather than slewing the loop to its limit.
    const bool newCarrier = std::abs(offsetHz - m_freqOffsetHz) > 100.0f;
    m_freqOffsetHz = offsetHz;
    if (m_dsp) {
        if (newCarrier) {
            m_dsp->reset();
        }
        m_dsp->setFreqOffsetHz(offsetHz);
    }
}

void CquamDemodulator::setSuspended(bool suspended)
{
    if (suspended == m_suspended) {
        return;
    }
    m_suspended = suspended;
    if (!suspended) {
        if (m_dsp) {
            m_dsp->reset();
        }
        return;
    }
    setFlowing(false);
    if (m_lastPilotLocked) {
        m_lastPilotLocked = false;
        emit pilotLockChanged(false);
    }
}

void CquamDemodulator::rebindPan(const QString& panId,
                                 std::function<bool(const QString&, int)> binder)
{
    m_panId = panId;
    m_iqPanBinder = std::move(binder);
    m_panSent = false;
    onStreamChanged(DAX_CHANNEL);
}

float CquamDemodulator::maxFreqOffsetHz() const
{
    // The 48 kHz default rate's value until the stream reports its own rate.
    return m_dsp ? m_dsp->maxFreqOffsetHz() : 13800.0f;
}

void CquamDemodulator::ensureDsp(int iqRateHz)
{
    if (m_dsp && std::lround(m_dsp->iqRateHz()) == iqRateHz) {
        return;
    }
    m_dsp = std::make_unique<CquamDsp>(iqRateHz);
    m_dsp->setAudioBandwidthHz(m_bandwidthHz);
    m_dsp->setFreqOffsetHz(m_freqOffsetHz);
    qCInfo(lcAudio) << "CquamDemodulator: IQ rate" << iqRateHz << "Hz, max offset"
                    << m_dsp->maxFreqOffsetHz() << "Hz";
    emit iqRateChanged();
}

void CquamDemodulator::onStreamChanged(int channel)
{
    if (!m_daxIq || channel != DAX_CHANNEL || m_panSent || m_panId.isEmpty()) {
        return;
    }
    const auto& s = m_daxIq->stream(DAX_CHANNEL);
    if (!s.exists || s.streamId == 0) {
        return;
    }
    m_panSent = m_iqPanBinder && m_iqPanBinder(m_panId, DAX_CHANNEL);
    if (!m_panSent) {
        qCWarning(lcAudio) << "CquamDemodulator: could not bind DAX IQ channel to pan" << m_panId;
    }
}

void CquamDemodulator::onIqSamples(int channel, QVector<float> iq, int sampleRate)
{
    if (channel != DAX_CHANNEL || !m_active) {
        return;
    }
    const int frames = static_cast<int>(iq.size() / 2);
    if (frames <= 0) {
        return;
    }
    ensureDsp(sampleRate > 0 ? sampleRate : 48000);
    if (m_suspended) {
        return;
    }

    double power = 0.0;
    for (float v : iq) {
        power += static_cast<double>(v) * v;
    }
    const bool live = std::sqrt(power / frames) >= kIdleRms;

    m_dsp->process(iq.constData(), frames, m_audioBuf);

    const bool locked = m_dsp->pilotLocked();
    if (locked != m_lastPilotLocked) {
        m_lastPilotLocked = locked;
        qCInfo(lcAudio) << "CquamDemodulator: pilot" << (locked ? "locked" : "lost")
                        << "level" << m_dsp->pilotLevel()
                        << "carrier offset" << m_dsp->carrierOffsetHz() << "Hz";
        emit pilotLockChanged(locked);
    }

    if (!live) {
        return;   // stall timer turns flowing off
    }
    m_lastSamples.start();
    setFlowing(true);

    if (m_muted || m_audioBuf.empty()) {
        return;
    }
    QByteArray pcm(static_cast<qsizetype>(m_audioBuf.size() * sizeof(float)), Qt::Uninitialized);
    auto* out = reinterpret_cast<float*>(pcm.data());
    const float gainL = m_volume * (m_pan >= 50 ? (100 - m_pan) / 50.0f : 1.0f);
    const float gainR = m_volume * (m_pan <= 50 ? m_pan / 50.0f : 1.0f);
    for (size_t i = 0; i + 1 < m_audioBuf.size(); i += 2) {
        out[i] = m_audioBuf[i] * gainL;
        out[i + 1] = m_audioBuf[i + 1] * gainR;
    }
    emit audioReady(pcm);
}

void CquamDemodulator::checkStall()
{
    if (m_flowing && (!m_lastSamples.isValid() || m_lastSamples.elapsed() > kStallMs)) {
        qCWarning(lcAudio) << "CquamDemodulator: DAX IQ stalled, falling back to mono";
        setFlowing(false);
    }
}

void CquamDemodulator::setFlowing(bool flowing)
{
    if (flowing == m_flowing) {
        return;
    }
    m_flowing = flowing;
    emit flowingChanged(flowing);
}

} // namespace AetherSDR
