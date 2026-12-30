#pragma once

#include "AnalyticFilter.h"
#include "CaptureRing.h"
#include "LiveAnalyzer.h"
#include "TxAudioTap.h"

#include <QObject>
#include <QThread>
#include <QVector>

#include <atomic>
#include <memory>

class QTimer;

// Runs the live analyzer on its own thread while a view is showing.
//
// It holds samples in and snapshots out and nothing else: no radio, no model,
// no command. Live mode therefore cannot key, extend or change a transmission.
namespace AetherSDR::txlin {

class LiveMonitor : public QObject {
    Q_OBJECT
public:
    using SnapshotPtr = std::shared_ptr<const LiveSnapshot>;
    static constexpr int kTickMs = 33;   // 30 pictures a second at most

    explicit LiveMonitor(QObject* parent = nullptr);
    ~LiveMonitor() override;

    // The audio leaving the app. Shared with the audio engine.
    void setAudioTap(std::shared_ptr<TxAudioTap> tap);

    // Running costs a timer; stopped costs nothing at all.
    void setRunning(bool on);
    [[nodiscard]] bool running() const { return m_running; }

    void setConfig(const LiveConfig& config);   // sampleRateHz of IQ follows the stream
    void setFullScale(double fullScale) { m_fullScale.store(fullScale); }
    void setKeyed(bool keyed) { m_keyed.store(keyed); }

    // Never blocks. The block is shared, not copied.
    void submitIq(const QVector<float>& interleaved, int sampleRateHz);
    void noteGap() { m_gap.store(true); }

    // For replays and tests: no thread and no timer; step() does one tick at
    // the given time.
    void setStepped() { m_stepped = true; }
    void step(qint64 nowEpochMs, double elapsedSec);

    [[nodiscard]] std::uint64_t transforms() const { return m_transforms.load(); }

signals:
    void snapshotReady(const AetherSDR::txlin::LiveMonitor::SnapshotPtr& snapshot);

private:
    struct IqBlock {
        QVector<float> samples;
        int rate = 0;
        bool gapBefore = false;
    };
    void tick(qint64 nowEpochMs, double elapsedSec);
    void drainIq(qint64 nowMs);
    void drainAudio(qint64 nowMs);

    std::shared_ptr<TxAudioTap> m_tap;
    std::atomic<bool> m_keyed{false};
    std::atomic<bool> m_gap{false};
    std::atomic<double> m_fullScale{1.0};
    std::atomic<std::uint64_t> m_transforms{0};
    CaptureRing<IqBlock> m_iq{512};
    bool m_running = false;
    bool m_stepped = false;
    LiveConfig m_wanted;   // the owner thread's copy of m_config

    // Everything below belongs to the analysis thread while it runs.
    QThread m_thread;
    QObject* m_context = nullptr;
    LiveConfig m_config;
    LiveAnalyzer m_analyzer;
    AnalyticFilter m_analytic;
    int m_iqRate = 0;
    int m_railRun = 0;
    std::vector<float> m_audio;
    std::vector<std::complex<float>> m_samples;
};

}  // namespace AetherSDR::txlin

Q_DECLARE_METATYPE(AetherSDR::txlin::LiveMonitor::SnapshotPtr)
