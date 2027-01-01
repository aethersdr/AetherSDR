#pragma once

#include "core/backends/DaxReceive.h"
#include "core/iq/IqGapTracker.h"
#include "core/iq/SigMfWriter.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

#include <atomic>
#include <memory>

namespace AetherSDR {

struct IqRecorderStatus {
    enum class State { Idle, Waiting, Recording };

    State state = State::Idle;
    // Of the running recording, or of the last one while idle.
    int channel = 0;
    int sampleRate = 0;
    QString dataPath;           // empty when no file was made
    double seconds = 0.0;       // in the file, without the gaps
    qint64 bytes = 0;
    int gaps = 0;
    double gapSeconds = 0.0;
    bool gapsExact = true;
    QString endReason;          // empty unless it ended by itself
};

// Records one DAX IQ channel that something else has turned on. It only
// receives: it never creates, moves or releases a stream. Lives on its own
// thread, as the context of a DaxReceive::subscribeIq() subscription, whose
// bounded queue is the write queue: what a slow disk makes it drop leaves the
// same step in the radio's time as a lost packet, so it is marked as a gap.
class IqRecorder : public QObject {
    Q_OBJECT

public:
    explicit IqRecorder(QObject* parent = nullptr);

    static QString rateChangedText(int fromHz, int toHz);

    void receive(const DaxIqFrame& frame);

public slots:
    // Waits for the channel's first packet, which decides the sample rate.
    void start(const QString& basePath, int channel, double centerHz, const QString& hardware);
    void stop();
    // The channel's stream was turned off or changed; reason is shown to the
    // operator.
    void endStream(const QString& reason);
    void setCenter(double centerHz);
    void setTransmitting(bool keyed);
    void addLevelReading(double dbm, double lowHz, double highHz);
    void dropLevelReference();

signals:
    void statusChanged(const AetherSDR::IqRecorderStatus& status);

private:
    QString open(const DaxIqFrame& frame);
    void finish(const QString& reason);
    void check();
    void publish();

    SigMfWriter m_writer;
    IqGapTracker m_gaps;
    IqRecorderStatus m_status;
    std::shared_ptr<const std::atomic_bool> m_lease;
    QTimer m_timer{this};
    QElapsedTimer m_sincePacket;
    QElapsedTimer m_sinceSave;
    qint64 m_lastSaveMs = 0;    // how long it took
    QElapsedTimer m_sinceDiskCheck;
    QString m_basePath;
    QString m_hardware;
    double m_centerHz = 0.0;
    bool m_keyed = false;
    bool m_revoked = false;
};

} // namespace AetherSDR
