#include "core/CquamDemodulator.h"
#include "core/CquamDsp.h"
#include "core/LogManager.h"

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
// After unkey the IQ can still carry the end of the transmission.
constexpr int kUnkeyHoldMs = 150;
} // namespace

CquamDemodulator::CquamDemodulator(QObject* parent)
    : QObject(parent)
    , m_stallTimer(new QTimer(this))
    , m_unkeyTimer(new QTimer(this))
{
    m_unkeyTimer->setSingleShot(true);
    m_unkeyTimer->setInterval(kUnkeyHoldMs);
    m_unkeyTimer->setTimerType(Qt::PreciseTimer);
    connect(m_unkeyTimer, &QTimer::timeout, this, &CquamDemodulator::endTransmitHold);
    m_stallTimer->setInterval(200);
    connect(m_stallTimer, &QTimer::timeout, this, &CquamDemodulator::checkStall);
}

CquamDemodulator::~CquamDemodulator()
{
    stop();
}

void CquamDemodulator::start()
{
    stop();
    m_suspended = false;
    m_active = true;
    m_lastSamples.invalidate();
    m_stallTimer->start();
    qCInfo(lcAudio) << "CquamDemodulator: started";
}

void CquamDemodulator::stop()
{
    if (!m_active) {
        return;
    }
    m_active = false;
    m_stallTimer->stop();
    m_dsp.reset();
    setFlowing(false);
    clearPilot();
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
    const bool wasIdle = isIdle();
    m_suspended = suspended;
    updateIdle(wasIdle);
}

void CquamDemodulator::setOutputAvailable(bool available)
{
    const bool wasIdle = isIdle();
    m_outputAvailable = available;
    updateIdle(wasIdle);
}

void CquamDemodulator::updateIdle(bool wasIdle)
{
    if (isIdle() == wasIdle) {
        return;
    }
    if (!isIdle()) {
        if (m_dsp) {
            m_dsp->reset();
        }
        return;
    }
    setFlowing(false);
    clearPilot();
}

void CquamDemodulator::setTransmitting(bool transmitting)
{
    if (transmitting) {
        m_unkeyTimer->stop();   // keyed again inside the hold
        m_transmitting = true;
    } else if (m_transmitting && !m_unkeyTimer->isActive()) {
        // Several unkey signals arrive per unkey; only the first starts the hold.
        m_unkeyTimer->start();
    }
}

void CquamDemodulator::endTransmitHold()
{
    m_transmitting = false;
    if (m_flowing) {
        m_lastSamples.start();   // time for the IQ to resume before a stall
    }
}

void CquamDemodulator::clearPilot()
{
    if (m_lastPilotLocked) {
        m_lastPilotLocked = false;
        emit pilotLockChanged(false);
    }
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
    m_loggedNonFinite = 0;   // the new DSP counts from zero
    m_dsp->setAudioBandwidthHz(m_bandwidthHz);
    m_dsp->setFreqOffsetHz(m_freqOffsetHz);
    qCInfo(lcAudio) << "CquamDemodulator: IQ rate" << iqRateHz << "Hz, max offset"
                    << m_dsp->maxFreqOffsetHz() << "Hz";
    emit iqRateChanged();
}

void CquamDemodulator::feedIq(QVector<float> iq, int sampleRate)
{
    if (!m_active) {
        return;
    }
    const int frames = static_cast<int>(iq.size() / 2);
    if (frames <= 0) {
        return;
    }
    ensureDsp(sampleRate > 0 ? sampleRate : 48000);
    if (isIdle() || m_transmitting) {
        return;
    }

    double power = 0.0;
    for (float v : iq) {
        power += static_cast<double>(v) * v;
    }
    const bool live = std::sqrt(power / frames) >= kIdleRms;

    m_dsp->process(iq.constData(), frames, m_audioBuf);

    // The DSP guards keep a bad sample from latching, but a guard firing means
    // bad IQ upstream: say so, at most once a second, rather than fail silently.
    if (m_dsp->nonFiniteCount() != m_loggedNonFinite
        && (!m_nonFiniteLogTimer.isValid() || m_nonFiniteLogTimer.elapsed() > 1000)) {
        qCWarning(lcAudio) << "CquamDemodulator: replaced" << (m_dsp->nonFiniteCount() - m_loggedNonFinite)
                           << "non-finite sample(s) in the IQ or decoder; check the IQ source";
        m_loggedNonFinite = m_dsp->nonFiniteCount();
        m_nonFiniteLogTimer.start();
    }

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
    if (!m_transmitting && m_flowing
        && (!m_lastSamples.isValid() || m_lastSamples.elapsed() > kStallMs)) {
        qCWarning(lcAudio) << "CquamDemodulator: DAX IQ stalled, falling back to mono";
        setFlowing(false);
        // Lock must be earned again once packets return.
        if (m_dsp) {
            m_dsp->reset();
        }
        clearPilot();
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
