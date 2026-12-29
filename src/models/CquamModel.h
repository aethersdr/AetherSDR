#pragma once

#include <QByteArray>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>
#include <memory>

namespace AetherSDR {

class CquamDemodulator;
class DaxIqChannelLease;
class PanadapterModel;
class RadioModel;
class SliceModel;

// Runs C-QUAM AM stereo (#176) for one slice at a time. It picks the IQ source
// (a KiwiSDR serving the slice decodes its own "mod=iq" stream; otherwise DAX
// IQ channel 1 on the slice's pan), owns the Flex decoder and channel lease,
// and holds the radio's audio muted only while decoded stereo replaces it, so
// every failure falls back to the radio's mono AM and never to silence.
//
// What lives outside the engine (KiwiSDR assignments, other users of the IQ
// channel, the audio sink) is supplied through hooks, so the GUI talks only to
// this class.
class CquamModel : public QObject
{
    Q_OBJECT
public:
    // A second source of IQ that decodes on its own, such as a KiwiSDR.
    struct ExternalSource {
        std::function<bool(int sliceId)> serves;
        std::function<void(int sliceId, bool on)> setEnabled;
    };

    explicit CquamModel(RadioModel& radio, QObject* parent = nullptr);
    ~CquamModel() override;

    void setExternalSource(ExternalSource source) { m_external = std::move(source); }
    // Returns why DAX IQ cannot be used right now, or an empty string.
    void setBlocker(std::function<QString()> blocker) { m_blocker = std::move(blocker); }
    // Whether the local RX sink can play decoded audio. Without it the Flex
    // path leaves the radio's mono AM alone, so it is never muted into silence.
    void setOutputAvailable(bool available);

    void setForSlice(int sliceId, bool on);
    void deactivate();
    // The slice C-QUAM is enabled on, or -1.
    int sliceId() const { return m_sliceId; }
    // True while the Flex DAX IQ decoder is running.
    bool flexActive() const { return static_cast<bool>(m_demod); }

    // An external source was assigned to or cleared from `sliceId`.
    void reroute(int sliceId);
    // Stop the Flex path, keeping C-QUAM enabled, before an external source
    // takes over `sliceId` and snapshots the slice's mute.
    void releaseFlex(int sliceId);
    void setExternalPilotLocked(int sliceId, bool locked);
    // While decoded audio plays the radio is held at audio_mute=1, and a FLEX
    // saves that into the band slot being left (#4209). Stop first, so the
    // operator's own mute goes out ahead of the band command.
    void endForBandRecall(const QString& panId);

signals:
    // 24 kHz stereo float from the Flex decoder.
    void audioReady(const QByteArray& stereoFloat24k);
    // Something the operator should be told.
    void statusMessage(const QString& text);

private:
    void route();
    bool startFlex(SliceModel* slice);
    void stopFlex();
    void setSliceReplaced(bool replaced);
    bool transmitting() const;
    void syncTransmitting();
    void reportNoOutput();

    RadioModel& m_radio;
    ExternalSource m_external;
    std::function<QString()> m_blocker;
    std::unique_ptr<CquamDemodulator> m_demod;
    std::unique_ptr<DaxIqChannelLease> m_lease;   // Flex DAX IQ channel, reused across starts
    int m_sliceId{-1};
    bool m_outputAvailable{true};
    QList<QMetaObject::Connection> m_conns;
    QList<QMetaObject::Connection> m_flexConns;   // Flex path only
    QMetaObject::Connection m_panConn;
    QPointer<PanadapterModel> m_iqPan;            // pan bound to the IQ channel
};

} // namespace AetherSDR
