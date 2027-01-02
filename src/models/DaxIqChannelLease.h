#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>

namespace AetherSDR {

class DaxIqModel;
class RadioModel;

// Holds one Flex DAX IQ channel for a client-side decoder: creates the stream,
// binds it to a panadapter once the radio confirms it, forwards its IQ, and
// removes it on release. It is the Flex-specific half of a decoder such as
// CquamDemodulator, which then consumes IQ without knowing where it came from
// (aetherd RFC §5.5: code above the radio seam reaches the radio only through
// IRadioBackend). It reaches DaxIqModel through RadioModel, whose header
// already carries that baseline row, and adds no vendor include of its own.
class DaxIqChannelLease : public QObject
{
    Q_OBJECT
public:
    // Binds `channel` to `panId`; true when the radio-side binding was sent.
    using PanBinder = std::function<bool(const QString& panId, int channel)>;

    DaxIqChannelLease(RadioModel& radio, int channel, QObject* parent = nullptr);
    ~DaxIqChannelLease() override;
    // For two listeners on one panadapter, which the radio sends on one channel
    // only: TX Linearity and Auto ESC. Whoever lets go last releases it, and gives
    // the channel its rate back. Safe to drop inside its own signal.
    static std::shared_ptr<DaxIqChannelLease> shared(RadioModel& radio, int channel);
    struct Rates {
        int before{0};  // the operator's
        int set{0};     // while it is held
    };
    Rates rates;
    int panChannel{0};  // what the operator had set on the panadapter

    // False (and nothing held) when the channel is already in use or the
    // stream request could not be made. If the channel is still busy with this
    // lease's own removal, the new stream is requested once that completes.
    bool acquire(const QString& panId, PanBinder binder);
    // Removes the stream, unless a newer owner has replaced it.
    void release();
    bool isHeld() const { return m_held; }
    int channel() const { return m_channel; }
    // Move the channel to another pan without recreating the stream.
    void rebindPan(const QString& panId, PanBinder binder);

signals:
    // Interleaved I,Q floats from the held channel only.
    void iqSamples(QVector<float> iqInterleaved, int sampleRate, qint64 radioTimeNs);
    // Samples were lost before the next iqSamples().
    void iqGap();
    // The radio refused the stream, or it was removed, replaced or moved to
    // another pan by another owner. The lease is already released (without touching the successor's stream or pan
    // binding); the owner should stop decoding and restore mono.
    void lost();

private slots:
    void onIqSamples(int channel, QVector<float> iqInterleaved, int sampleRate, qint64 radioTimeNs);
    void onStreamChanged(int channel);

private:
    // True while this lease still owns the stream it created. Otherwise drops
    // the lease, leaves the successor alone, and emits lost().
    bool stillOwner();
    bool requestStream();
    void drop(const char* why);

    QPointer<DaxIqModel> m_daxIq;
    const int m_channel;
    PanBinder m_binder;
    QString m_panId;
    quint64 m_revision{0};
    bool m_panSent{false};
    bool m_held{false};
    bool m_waiting{false};        // for our own removal to finish
    bool m_requesting{false};     // inside createStream()
    bool m_panConfirmed{false};   // the radio reports the stream on m_panId
    quint64 m_releasedRevision{0};
};

} // namespace AetherSDR
