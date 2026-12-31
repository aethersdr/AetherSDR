#pragma once

#include "core/DaxTxAudioPermit.h"
#include "core/TxCoordinator.h"
#include "core/backends/TxAudioSource.h"
#include <QByteArray>
#include <QMetaType>
#include <atomic>
#include <memory>

namespace AetherSDR {

// The model revokes the original allocation synchronously. Reusing its numeric
// id never renews a microphone frame already waiting on either worker.
struct MicrophoneRoute {
    quint32 streamId = 0;
    std::shared_ptr<std::atomic_bool> live;
    bool current() const { return streamId && live && live->load(std::memory_order_acquire); }
    void revoke() const
    {
        if (live) { live->store(false, std::memory_order_release); }
    }
};

struct TxPacingStats {
    int depth = 0;
    int peak = 0;
    quint64 sent = 0;
    quint64 catchUp = 0;
    quint64 dropped = 0;
};

// Created on the backend owner thread for one registered transport. Only
// the audio thread runs these methods. No call reaches back into the model.
class TxAudioOutput {
public:
    enum class Format { FloatStereo, Int16MonoBigEndian };
    // A refused tail counts as one lost DAX packet, including when
    // the writer retired before an admitted block reached the audio thread.
    static constexpr int kDaxFramesPerPacket = 128;
    static int daxPacketCount(qsizetype bytes, Format format)
    {
        const int stride = format == Format::FloatStereo ? 2 * sizeof(float) : sizeof(qint16);
        const int size = kDaxFramesPerPacket * stride;
        return bytes > 0 ? int(1 + (bytes - 1) / size) : 0;
    }
    struct Result {
        int queued = 0;
        int refused = 0;
    };
    virtual ~TxAudioOutput() = default;
    virtual void microphone(const QByteArray& int16Stereo, const TxCoordinator::Context& context,
                            const MicrophoneRoute& route, bool transmitting) = 0;
    virtual Result dax(const QByteArray& pcm, Format format, TxAudioSource source,
                       const TxCoordinator::Context& context, quint32 id, const DaxTxAudioPermit& permit) = 0;
    virtual void tick(qint64 elapsedMs) = 0;
    virtual void clearDax() = 0;
    virtual void clearMicrophone() = 0;
    virtual void resetSequence() = 0;
    virtual TxPacingStats pacing() const = 0;
};

struct TxAudioSession {
    std::shared_ptr<TxAudioOutput> output;
    MicrophoneRoute microphone;
};

} // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::TxAudioSession)
Q_DECLARE_METATYPE(AetherSDR::MicrophoneRoute)
