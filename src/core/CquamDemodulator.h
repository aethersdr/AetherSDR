#pragma once

#include <QObject>
#include <QPointer>
#include <QByteArray>
#include <QElapsedTimer>
#include <QString>
#include <QVector>

#include <algorithm>
#include <functional>
#include <memory>
#include <vector>

class QTimer;

namespace AetherSDR {

class CquamDsp;

// C-QUAM AM stereo decoder (#176): takes interleaved I,Q from whatever source
// the owner wires to feedIq() (Flex DAX IQ via DaxIqChannelLease), runs
// CquamDsp, and emits 24 kHz stereo float. flowingChanged() tells the
// owner when decoded audio is (or stops) being produced, so the radio's mono
// AM audio is muted only while there is stereo to replace it.
class CquamDemodulator : public QObject
{
    Q_OBJECT
public:
    static constexpr int DAX_CHANNEL = 1;

    explicit CquamDemodulator(QObject* parent = nullptr);
    ~CquamDemodulator() override;

    void start();
    void stop();
    bool isActive() const { return m_active; }
    bool isFlowing() const { return m_flowing; }

    void setVolume(float pct) { m_volume = std::clamp(pct / 100.0f, 0.0f, 1.0f); }
    // Slice audio_pan 0..100 as a balance control (50 = centre), the same law
    // AudioEngine applies to radio audio; the radio's own pan can't reach
    // audio decoded here.
    void setPan(int pan) { m_pan = std::clamp(pan, 0, 100); }
    void setAudioBandwidthHz(float hz);
    // The operator's slice mute, which applies to the decoded audio while it
    // stands in for the radio's.
    void setMuted(bool muted) { m_muted = muted; }
    bool isMuted() const { return m_muted; }
    void  setFreqOffsetHz(float offsetHz);
    // The carrier is outside the IQ window: stop producing audio, so the
    // radio's mono AM takes over, until it is back inside.
    void setSuspended(bool suspended);
    // Nothing can play the decoded audio: hand back to the radio's mono AM,
    // which has its own outputs.
    void setOutputAvailable(bool available);
    // While the station is keyed the IQ window holds noise, not the station,
    // and the radio mutes its own receive audio: emit nothing, and keep the
    // decoder state for unkey. Output stays gated for a short hold after
    // unkey, so the IQ window's transmit tail is not played.
    void setTransmitting(bool transmitting);
    float maxFreqOffsetHz() const;

signals:
    void audioReady(const QByteArray& stereoFloat24k);
    void pilotLockChanged(bool locked);
    void flowingChanged(bool flowing);
    // The stream reported its rate, so maxFreqOffsetHz() has changed.
    void iqRateChanged();

public slots:
    // Interleaved I,Q floats; ignored while stopped.
    void feedIq(QVector<float> iqInterleaved, int sampleRate);

private slots:
    void checkStall();
    void endTransmitHold();

private:
    void ensureDsp(int iqRateHz);
    void setFlowing(bool flowing);
    bool isIdle() const { return m_suspended || !m_outputAvailable; }
    void updateIdle(bool wasIdle);
    void clearPilot();

    bool    m_active{false};
    bool    m_flowing{false};
    bool    m_suspended{false};
    bool    m_outputAvailable{true};
    bool    m_transmitting{false};
    bool    m_muted{false};
    bool    m_lastPilotLocked{false};
    float   m_volume{1.0f};
    int     m_pan{50};
    float   m_freqOffsetHz{0.0f};
    float   m_bandwidthHz{9000.0f};

    std::unique_ptr<CquamDsp> m_dsp;
    std::vector<float>        m_audioBuf;
    QTimer*                   m_stallTimer{nullptr};
    QTimer*                   m_unkeyTimer{nullptr};
    QElapsedTimer             m_lastSamples;
    unsigned long long        m_loggedNonFinite{0};
    QElapsedTimer             m_nonFiniteLogTimer;
};

} // namespace AetherSDR
