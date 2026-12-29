#pragma once
#include "RttyRxModel.h"
#include <QByteArray>
#include <QMutex>
#include <QString>
#include <atomic>
#include <memory>
class QNetworkAccessManager;
class QThread;
namespace AetherSDR {
class CwModelAssets;
// DeepRTTY (e04/DeepRTTY, DeepRttyEngine) as an RTTY pane backend. start() first prepares the
// model: the cached file verified, else downloaded from e04's repository at a pinned commit
// (upstream source only). Its worker moves the slice's tones to the model's 800 Hz pair at
// 3200 Hz and decodes. Level and LOCKED come from the letter scores; the model gives no SNR.
class DeepRttyRxBackend final : public RttyRxBackend {
    Q_OBJECT
public:
    DeepRttyRxBackend();
    // Directory, source and network are injectable so tests need no real cache.
    DeepRttyRxBackend(QString directory, QString baseUrl, QNetworkAccessManager* network);
    ~DeepRttyRxBackend() override;
    static QString modelDirectory();
    static QString modelBaseUrl();
    // The model file in use and the SHA-256 (hex) it must have.
    static QString modelPath();
    static QByteArray modelSha256();
    void start() override;
    void stop() override;
    bool isRunning() const override { return m_started; }
    void feedPcmBlock(const DecoderPcmBlock& block) override;
    void resetInput() override;
    // An unchanged value must not restart the decoder: the pane sets all four on every refresh,
    // and a restart is a whole window without text.
    void setMarkFreqHz(int hz) override;
    void setShiftHz(int hz) override;
    void setBaudRate(float baud) override;
    void setReversePolarity(bool reverse) override { if (m_reverse.exchange(reverse) != reverse) { m_restart = true; } }
    void setOptions(const QVariantMap& options) override;
    QString status() const override { return m_status; }
    QString detail() const override { return m_detail; }
    QString delayNote() const override;
    bool preparing() const override { return m_preparing; }
    bool canRetry() const override { return m_canRetry; }
    void cancelPreparation() override;
    void retry() override;
private:
    void prepare();
    void launchWorker();
    void stopWorker();
    void refreshStatus();
    void setStatus(const QString& status);
    void queueResetStats(quint64 generation);
    void decodeLoop(quint64 runId, const QString& modelPath);
    std::unique_ptr<CwModelAssets> m_assets;
    QString m_directory;
    // Owner thread.
    bool m_started{false};
    bool m_preparing{false};
    bool m_canRetry{false};
    bool m_canceled{false};   // outlives stop(); only Retry clears it
    bool m_ready{false};   // the worker loaded the model
    bool m_listening{true};   // the first window since the last restart is still filling
    QString m_status;
    QString m_detail;
    quint64 m_runId{0};
    // Shared with the worker.
    std::atomic<bool> m_workerRun{false};
    std::atomic<int> m_markHz{2125};
    std::atomic<int> m_shiftHz{170};
    std::atomic<float> m_baud{45.45f};
    std::atomic<bool> m_reverse{false};
    std::atomic<bool> m_restart{true};
    std::atomic<int> m_intervalSeconds{1};
    std::atomic<bool> m_unshiftOnSpace{true};
    QMutex m_bufMutex;
    QByteArray m_ringBuf;   // mono float32 at 24 kHz
    PcmEpochLease m_source;
    bool m_typedSource{false};
    std::atomic<quint64> m_inputGeneration{0};
    QThread* m_worker{nullptr};
};
}
