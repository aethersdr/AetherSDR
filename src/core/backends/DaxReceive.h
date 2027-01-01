#pragma once

#include "core/PcmFrame.h"

#include <QObject>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>

namespace AetherSDR {

enum class DaxConsumer : quint8 {
    Bridge = 0,   // DAX virtual-audio bridge (macOS CoreAudio / PipeWire)
    Tci    = 1,   // TCI server audio clients (WSJT-X etc.)
    // 2 is unused.
    Clock  = 3,   // AetherClock time-signal decode engine
    CwDecoder = 4, // selected receiver CW decoder (pre-monitor DAX)
    RttyDecoder = 5, // selected receiver RTTY decoder (pre-monitor DAX)
    Ax25Decoder = 6, // selected receiver AX.25/APRS decoder (pre-monitor DAX)
    TuningIndicator = 7, // CW tuning indicator (pre-monitor DAX, #1494)
    Ft8Decoder = 8, // selected receiver FT8/FT4 decoder (pre-monitor DAX, RFC #8044)
};

struct DaxChannelSnapshot {
    int         channel{0};
    quint32     streamId{0};
    bool        createPending{false};
    QStringList holders;   // daxConsumerName() strings
};

// Native float32 I,Q pairs. The lease covers the stream, pan, packet rate
// and UDP binding. A numeric stream ID alone cannot identify a queued block.
struct DaxIqFrame {
    int channel{};
    quint32 streamId{};
    int sampleRate{};
    QVector<float> samples;
    std::shared_ptr<const std::atomic_bool> active;
    qint64 producedNs{};
    // The radio's own time of the first sample; 0 if the packet has none. The
    // streams of one radio share this clock.
    qint64 radioTimeNs{};
    bool discontinuity{};

    bool current() const { return active && active->load(std::memory_order_acquire); }
};

// Subscription endpoints own no radio or worker. Ordinary subscribers drain
// on their context thread. Only a thread-safe queue may accept direct PCM.
class DaxReceive {
public:
    using PcmSink = std::function<void(int, const PcmFrame&)>;
    using IqSink = std::function<void(const DaxIqFrame&)>;
    struct ControlConnections {
        QMetaObject::Connection create;
        QMetaObject::Connection remove;
        QMetaObject::Connection retired;

        void disconnect()
        {
            QObject::disconnect(create);
            QObject::disconnect(remove);
            QObject::disconnect(retired);
            *this = {};
        }
    };

    virtual ~DaxReceive() = default;
    virtual QMetaObject::Connection subscribePcm(QObject* context, PcmSink sink) = 0;
    virtual QMetaObject::Connection bindPcmQueue(QObject* context, PcmSink enqueue) = 0;
    virtual QMetaObject::Connection subscribeIq(QObject* context, IqSink sink) = 0;
    [[nodiscard]] virtual ControlConnections bindControl(
        QObject* context, std::function<void(int, quint64)> create,
        std::function<void(quint32, int, quint64)> remove,
        std::function<void(int, quint32)> retired) = 0;
    virtual quint32 acquireDaxChannel(int channel, DaxConsumer who, const QObject* subscriber = nullptr) = 0;
    virtual void releaseDaxChannel(int channel, DaxConsumer who, const QObject* subscriber = nullptr) = 0;
    virtual void releaseAllDaxChannels(DaxConsumer who, const QObject* subscriber = nullptr) = 0;
    virtual bool daxChannelHeldBy(int channel, DaxConsumer who) const = 0;
    virtual QVector<DaxChannelSnapshot> daxChannelSnapshot() const = 0;
    virtual void notifyDaxCreateFailed(int channel, quint64 ticket) = 0;
    virtual bool registerDaxStream(quint32 streamId, int channel) = 0;
    virtual void unregisterDaxStream(quint32 streamId) = 0;
    virtual void registerIqStream(quint32 streamId, int channel, const QString& pan, int rate) = 0;
    virtual void unregisterIqStream(quint32 streamId) = 0;
    virtual bool currentDaxRemoval(quint32 id, quint64 session) const = 0;
    virtual bool currentDaxCommand(int channel, quint64 ticket) const = 0;
    virtual quint64 pcmBlocks() const = 0;
    virtual quint64 iqBlocks() const = 0;
    virtual quint64 deliveryDrops() const = 0;
};

} // namespace AetherSDR
