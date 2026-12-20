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
class DaxIqModel;

// Flex C-QUAM source (#176): owns DAX IQ channel 1 bound to the slice's pan,
// runs CquamDsp, and emits 24 kHz stereo float. flowingChanged() tells the
// owner when decoded audio is (or stops) being produced, so the radio's mono
// AM audio is muted only while there is stereo to replace it.
class CquamDemodulator : public QObject
{
    Q_OBJECT
public:
    static constexpr int DAX_CHANNEL = 1;

    explicit CquamDemodulator(QObject* parent = nullptr);
    ~CquamDemodulator() override;

    // Returns false (and stays inactive) if DAX IQ channel 1 is in use.
    bool start(DaxIqModel* daxIq, const QString& panId);
    void stop();
    bool isActive() const { return m_active; }
    bool isFlowing() const { return m_flowing; }

    void setIqPanBinder(std::function<bool(const QString&, int)> binder) { m_iqPanBinder = std::move(binder); }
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
    // Move the channel to another pan without recreating the stream.
    void rebindPan(const QString& panId, std::function<bool(const QString&, int)> binder);
    float maxFreqOffsetHz() const;

signals:
    void audioReady(const QByteArray& stereoFloat24k);
    void pilotLockChanged(bool locked);
    void flowingChanged(bool flowing);
    // The stream reported its rate, so maxFreqOffsetHz() has changed.
    void iqRateChanged();

private slots:
    void onIqSamples(int channel, QVector<float> iqInterleaved, int sampleRate);
    void onStreamChanged(int channel);
    void checkStall();

private:
    void ensureDsp(int iqRateHz);
    void setFlowing(bool flowing);

    std::function<bool(const QString&, int)> m_iqPanBinder;
    QPointer<DaxIqModel> m_daxIq;
    quint64 m_iqRevision{0};
    QString m_panId;
    bool    m_panSent{false};
    bool    m_active{false};
    bool    m_flowing{false};
    bool    m_suspended{false};
    bool    m_muted{false};
    bool    m_lastPilotLocked{false};
    float   m_volume{1.0f};
    int     m_pan{50};
    float   m_freqOffsetHz{0.0f};
    float   m_bandwidthHz{9000.0f};

    std::unique_ptr<CquamDsp> m_dsp;
    std::vector<float>        m_audioBuf;
    QTimer*                   m_stallTimer{nullptr};
    QElapsedTimer             m_lastSamples;
};

} // namespace AetherSDR
