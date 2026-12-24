#pragma once
#include "core/DecoderPcmAdapter.h"
#include <QObject>
#include <QHash>
#include <QStringList>
#include <QVariantMap>
#include <memory>
namespace AetherSDR {
// Owner-thread interface for RTTY receive decoders. Implementations own their workers and
// deliver their signals on the owner thread. Tones: mark at the slice's Mark, space Shift
// above it in RTTY-mode audio; REV reads the space tone as mark (#7408).
class RttyRxBackend : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void start() = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;
    virtual void feedPcmBlock(const DecoderPcmBlock& block) = 0;
    virtual void resetInput() = 0;
    virtual void setMarkFreqHz(int hz) = 0;
    virtual void setShiftHz(int hz) = 0;
    virtual void setBaudRate(float baud) = 0;
    virtual void setReversePolarity(bool reverse) = 0;
    // The backend's own settings (the pane's gear menu); keys are the backend's.
    virtual void setOptions(const QVariantMap&) {}
    // A backend that prepares something before it decodes (a model download), or has a reason
    // why no text comes yet, reports it here; the others keep these defaults.
    virtual QString status() const { return {}; }
    virtual QString detail() const { return {}; }
    virtual bool preparing() const { return false; }
    virtual bool canRetry() const { return false; }
    virtual void cancelPreparation() {}
    virtual void retry() {}
    // How late the text comes, for a backend where that is seconds.
    virtual QString delayNote() const { return {}; }
signals:
    // RttyDecoder's contracts: confidence 0.5 (the two tones equal) to 1.0 (clean); statistics
    // about twice a second, and statsReset() just before a neutral statsUpdated(0, 0, false).
    void textDecoded(const QString& text, float confidence);
    void statsUpdated(float level, float snrDb, bool locked);
    void statsReset();
    // A decoder that tracks the signal (fldigi's AFC): how far it has moved from Mark, in Hz.
    void offsetChanged(float hz);
    void statusChanged();
};
// The RTTY pane's receive decoder. Signals pass through unfiltered: each backend owns the
// revocation of its own stale deliveries.
class RttyRxModel final : public QObject {
    Q_OBJECT
public:
    explicit RttyRxModel(QObject* parent = nullptr);
    ~RttyRxModel() override;
    static QStringList availableBackends();
    // A backend's own settings at their defaults; empty when it has none.
    static QVariantMap defaultOptions(const QString& key);
    // False for a backend that cannot measure an SNR (DeepRTTY): the pane hides the dB figure.
    static bool hasSnr(const QString& key);
    QString backendKey() const { return m_key; }
    // Stops the current backend; the caller starts the selected one. Mark, Shift, Baud and
    // REV carry over. An unknown key changes nothing and returns false.
    bool selectBackend(const QString& key);
    void start() { m_backend->start(); }
    void stop() { m_backend->stop(); }
    bool isRunning() const { return m_backend->isRunning(); }
    QString status() const { return m_backend->status(); }
    QString detail() const { return m_backend->detail(); }
    bool preparing() const { return m_backend->preparing(); }
    bool canRetry() const { return m_backend->canRetry(); }
    void cancelPreparation() { m_backend->cancelPreparation(); }
    void retry() { m_backend->retry(); }
    QString delayNote() const { return m_backend->delayNote(); }
public slots:
    void feedPcmBlock(const AetherSDR::DecoderPcmBlock& block) { m_backend->feedPcmBlock(block); }
    void resetInput() { m_backend->resetInput(); }
    void setMarkFreqHz(int hz) { m_markHz = hz; m_backend->setMarkFreqHz(hz); }
    void setShiftHz(int hz) { m_shiftHz = hz; m_backend->setShiftHz(hz); }
    void setBaudRate(float baud) { m_baud = baud; m_backend->setBaudRate(baud); }
    void setReversePolarity(bool reverse) { m_reverse = reverse; m_backend->setReversePolarity(reverse); }
    // Held per backend and handed to it whenever it is selected.
    void setBackendOptions(const QString& key, const QVariantMap& options);
signals:
    void textDecoded(const QString& text, float confidence);
    void statsUpdated(float level, float snrDb, bool locked);
    void statsReset();
    void offsetChanged(float hz);
    void statusChanged();
private:
    void bind();
    std::unique_ptr<RttyRxBackend> m_backend;
    QString m_key = QStringLiteral("aethersdr");
    // RttyDecoder's defaults until set; handed to each selected backend.
    int m_markHz = 2125;
    int m_shiftHz = 170;
    float m_baud = 45.45f;
    bool m_reverse = false;
    QHash<QString, QVariantMap> m_options;
};
}
