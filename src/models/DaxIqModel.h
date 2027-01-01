#pragma once

#include <QObject>
#include <QByteArray>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QVector>
#include <QList>
#include <functional>
#include <array>
#include <utility>
#include "core/backends/AudioControlRequest.h"
#include "core/backends/DaxReceive.h"
#include "core/backends/ReceiveCommand.h"

namespace AetherSDR {

// Manages up to 4 DAX IQ channels for raw I/Q streaming to SDR apps.
// Each channel provides complex float32 data (I=left, Q=right) from the
// radio's DDC at 24/48/96/192 kHz. The radio is authoritative for all
// stream state — we send commands and reflect status.
//
// Sample delivery and optional desktop output have independent queues.
class DaxIqWorker;

class DaxIqModel : public QObject {
    Q_OBJECT

public:
    static constexpr int NUM_CHANNELS = 4;

    struct IqStream {
        quint32 streamId{0};
        int     channel{0};        // 1-4
        int     sampleRate{48000}; // 24000, 48000, 96000, 192000
        QString panId;
        bool    active{false};
        bool    exists{false};
        bool    rateSettling{false}; // true while a non-default daxiq_rate re-apply
                                     // is in flight: the stream reports the radio's
                                     // 48k default transiently, so the applet holds
                                     // its rate combo until the real rate arrives.
    };

    explicit DaxIqModel(QObject* parent = nullptr);
    ~DaxIqModel() override;

    // Typed control requests; observations remain radio-authoritative.
    bool createStream(int channel);
    void removeStream(int channel);
    void setSampleRate(int channel, int rate);
    using ControlDispatcher = std::function<ReceiveDispatch(AudioStreamRequest, const AudioStreamCompletion&)>;
    void setControlDispatcher(ControlDispatcher dispatcher) { m_dispatcher = std::move(dispatcher); }
    bool createPending(int channel) const;
    bool retiringCreate(int channel) const;
    quint64 streamRevision(int channel) const;

    // Queried on the owner thread at request time so model/backend replacement
    // cannot leave a cached limit from the previous radio.
    void setSampleRateProvider(std::function<QList<int>()> provider);

    // Tests only: replaces the `pactl` call every worker makes to load or
    // unload an IQ pipe's module-pipe-source, so a test launches no process
    // from the worker thread (#6726). Returns the module index, 0 on failure.
    // Set it before any DaxIqModel exists; it is read on the worker threads.
    using PactlRunner = std::function<quint32(const QStringList&)>;
    static void setPactlRunnerForTest(PactlRunner runner);

    QList<int> supportedSampleRates() const;
    bool supportsSampleRate(int rate) const;
    int sampleRateForPreference(int rate) const;
    // Pending intent at a supported rate; stream().sampleRate is radio-confirmed.
    int requestedSampleRate(int channel) const;

    // State
    const IqStream& stream(int channel) const;    // channel 1-4
    int capacity() const  { return m_capacity; }
    int available() const { return m_available; }
    void setCapacity(int cap)   { m_capacity = cap; }
    void setAvailable(int avail){ m_available = avail; }

    // Called by RadioModel when stream status arrives
    // One of our IQ streams as the radio reported it (RadioModel filters
    // ownership and removal first).
    void applyStreamDelta(const AudioStreamDelta& delta);
    void handleStreamRemoved(quint32 streamId);

    // Radio disconnected: reset all IQ stream state and destroy pipes. A hard
    // disconnect never delivers a per-stream "removed" status, so without this
    // the stale exists/streamId survive into the next session and the applet's
    // restore-on-reconnect skips re-creating the persisted channels — leaving
    // them shown "On" with no stream on the radio. (#3522)
    void handleDisconnect();

    void bindReceive(DaxReceive* source);
    void enableOutputs();
    bool outputsEnabled() const { return m_outputs; }

signals:
    void streamChanged(int channel);
    void controlRequested(const AetherSDR::AudioStreamRequest& request);
    void iqLevelReady(int channel, float rms);
    // radioTimeNs: the radio's own time of the first sample, 0 if unknown.
    void iqSamplesReady(int channel, QVector<float> iqInterleaved, int sampleRate, qint64 radioTimeNs = 0);
    // Samples were lost before the next iqSamplesReady().
    void iqGap(int channel);

private:
    ReceiveDispatch dispatch(AudioStreamRequest request, const AudioStreamCompletion& completion = {});
    bool issueCreate(int channel);
    ControlDispatcher m_dispatcher;
    std::array<quint64, NUM_CHANNELS> m_createAttempts{};
    std::array<bool, NUM_CHANNELS> m_createPending{};
    std::array<bool, NUM_CHANNELS> m_wanted{};
    std::array<bool, NUM_CHANNELS> m_intentKnown{};
    std::array<bool, NUM_CHANNELS> m_retryAfterCancel{};
    std::array<quint32, NUM_CHANNELS> m_createdIds{};
    QSet<quint32> m_ignoredStreams;
    std::array<quint64, NUM_CHANNELS> m_streamRevisions{};
    std::array<AudioControlGuard, NUM_CHANNELS> m_createGuards;
    quint64 m_controlSession{0};
    bool m_outputs{};
    DaxReceive* m_receive{};
    QMetaObject::Connection m_samples;
    QMetaObject::Connection m_pipe;
    void bindOutput();
    void receive(const DaxIqFrame& frame);
    struct Meter {
        double sumSq{};
        int count{};
        std::shared_ptr<const std::atomic_bool> lease;
    };
    std::array<Meter, NUM_CHANNELS> m_meters;

    IqStream m_streams[NUM_CHANNELS];  // index 0-3 for channels 1-4
    int      m_desiredRate[NUM_CHANNELS]{48000, 48000, 48000, 48000};  // user-selected rate, applied after (re)create
    std::function<QList<int>()> m_sampleRateProvider;
    int m_capacity{0};
    int m_available{0};

    // Optional desktop pipe writer
    QThread m_workerThread;
    DaxIqWorker* m_worker{nullptr};

    int channelIndex(int channel) const { return channel - 1; }
};

// Pipe operations live on the worker thread.
class DaxIqWorker : public QObject {
    Q_OBJECT

public:
    explicit DaxIqWorker(QObject* parent = nullptr);
    ~DaxIqWorker() override;

    // Pipe management (called from main thread before/after worker processes data)
    void createPipe(int channel, int sampleRate, quint32 streamId);
    void destroyPipe(int channel);

    void writeFrame(const DaxIqFrame& frame);

private:
    int m_pipeFds[DaxIqModel::NUM_CHANNELS]{-1, -1, -1, -1};
    quint32 m_pipeModuleIdx[DaxIqModel::NUM_CHANNELS]{};  // pactl module idx per pipe (0=none)
    quint32 m_pipeStream[DaxIqModel::NUM_CHANNELS]{};
    int m_pipeRate[DaxIqModel::NUM_CHANNELS]{};
};

} // namespace AetherSDR
