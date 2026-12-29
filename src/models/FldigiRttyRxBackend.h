#pragma once
#include "RttyRxModel.h"
#include "core/FldigiRttyDemod.h"
#include <QByteArray>
#include <QMutex>
#include <QThread>
#include <atomic>
#include <memory>
namespace AetherSDR {
// fldigi's RTTY receiver (FldigiRttyDemod) as an RTTY pane backend: its own worker thread, input
// resampled from 24 kHz to fldigi's 8 kHz. Typed input, its 4 s backlog and the revocation of
// stale deliveries follow RttyDecoder's rules.
class FldigiRttyRxBackend final : public RttyRxBackend {
    Q_OBJECT
public:
    FldigiRttyRxBackend();
    ~FldigiRttyRxBackend() override;
    void start() override;
    void stop() override;
    bool isRunning() const override { return m_running; }
    void feedPcmBlock(const DecoderPcmBlock& block) override;
    void resetInput() override;
    // An unchanged value must not restart the decoder: the pane sets all four on every refresh.
    void setMarkFreqHz(int hz) override { if (m_markHz.exchange(hz) != hz) { m_toneChanged = true; } }
    void setShiftHz(int hz) override { if (m_shiftHz.exchange(hz) != hz) { m_toneChanged = true; } }
    void setBaudRate(float baud) override { if (m_baud.exchange(baud) != baud) { m_toneChanged = true; } }
    void setReversePolarity(bool reverse) override { if (m_reverse.exchange(reverse) != reverse) { m_toneChanged = true; } }
    void setOptions(const QVariantMap& options) override;
    static FldigiRttyDemod::Settings settingsFrom(const QVariantMap& options);
private:
    void queueResetStats(quint64 generation);
    void decodeLoop();
    std::atomic<bool> m_running{false};
    std::atomic<int> m_markHz{2125};
    std::atomic<int> m_shiftHz{170};
    std::atomic<float> m_baud{45.45f};
    std::atomic<bool> m_reverse{false};
    std::atomic<bool> m_toneChanged{true};
    std::atomic<bool> m_settingsChanged{true};
    QMutex m_settingsMutex;
    FldigiRttyDemod::Settings m_settings;
    QMutex m_bufMutex;
    QByteArray m_ringBuf;   // mono float32 at 24 kHz
    PcmEpochLease m_source;
    bool m_typedSource{false};
    std::atomic<quint64> m_inputGeneration{0};
    std::unique_ptr<QThread> m_workerThread;
};
}
