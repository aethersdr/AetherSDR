#pragma once

#include "core/GeneratedAudioTransmitter.h"
#include "core/TxCoordinator.h"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>

namespace AetherSDR {

class AudioEngine;
class RadioModel;
class SliceModel;

// The RTTY pane's way onto the air (#7814): its AFSK goes to the radio over the
// client's own DAX TX stream, under one TxCoordinator request admitted as RTTY.
// It transmits only while the pane's slice is the transmit slice and is in RTTY
// mode, asked at the start and again at the key. Radios without DAX streams are
// refused: transmitting through them in their RTTY mode has not been measured.
class RttyTxRoute : public QObject, public TxAudioRoute {
    Q_OBJECT
public:
    RttyTxRoute(RadioModel& radio, AudioEngine* audio, QObject* parent = nullptr);
    ~RttyTxRoute() override;

    // The slice the RTTY pane shows; null while the pane is closed.
    void setPaneSlice(const SliceModel* slice);
    // Why the connected radio cannot transmit RTTY at all; empty on a Flex that
    // can. Also asked with no radio connected: then it is not empty.
    QString familyRefusal() const;
    // Why the pane's slice may not transmit, whatever the radio is doing now.
    QString sliceRefusal() const;
    // Why the last keyOn() was refused by startRefusal(); empty otherwise.
    QString keyRefusal() const { return m_keyRefusal; }

    QString startRefusal() const override;
    bool admitOperation() override;
    bool admitOperationFrom(const TxCoordinator::Request& origin) override;

    bool needsStream() const override { return true; }
    bool streamReady() const override;
    bool requestStream() override;

    void claimAudioPath() override;
    void releaseAudioPath() override;

    bool keyOn() override;
    void keyOff() override;
    bool isKeyed() const override;
    bool waitsForRadioPtt() const override;
    bool isRadioKeyed() const override;

    void sendAudio(const QByteArray& float32Stereo24k) override;
    bool finishAudio(quint64 token) override;
    void clearAudio() override;

private:
    RadioModel& m_radio;
    QPointer<AudioEngine> m_audio;
    QPointer<const SliceModel> m_paneSlice;
    QString m_keyRefusal;
    // One producer for the life of the route; one request per transmission.
    TxCoordinator::Producer m_producer;
    TxCoordinator::Request m_request;
    TxCoordinator::Context m_context;
    bool m_prevAudioDax{false};
    // PTT was asked for against m_request, so keyOff() has a key to release.
    bool m_pttRequested{false};
};

} // namespace AetherSDR
