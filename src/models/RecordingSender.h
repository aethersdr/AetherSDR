#pragma once

#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QString>

#include "core/TxCoordinator.h"

namespace AetherSDR {

class ClientPuduMonitor;
class RadioModel;
class VoiceKeyerController;

// SEND: puts AetherTX's recording on the air, once. One click keys the radio,
// sends the recording as AetherTX processed it, and unkeys (RFC #8355).
//
// It transmits the way the voice keyer does, with the keyer's own route and
// transmitter, so what stops a voice keyer message stops this too, and only one
// of them can be on the air. A stop is final: nothing here ever resumes.
//
// The operator's own PTT is an unkey while the recording is on the air: it ends
// the recording and never puts the microphone on. The next press keys as usual.
class RecordingSender : public QObject
{
    Q_OBJECT
public:
    RecordingSender(RadioModel& radio, ClientPuduMonitor& monitor, VoiceKeyerController& keyer,
                    QObject* parent = nullptr);
    ~RecordingSender() override;

    [[nodiscard]] bool sending() const { return m_sending; }
    // There is a recording and nothing is being recorded.
    [[nodiscard]] bool canSend() const;
    // What the page says: that a recording is on the air, or why it is not.
    [[nodiscard]] QString notice() const { return m_notice; }

    // The operator's click: starts, or stops.
    void toggle();
    // The same from automation: admitted under its request, so that losing its
    // permission or reaching its time limit unkeys.
    void toggleFrom(const TxCoordinator::Request& origin);
    void stop(const QString& notice = {});

signals:
    void changed();

private:
    void start(const TxCoordinator::Request* origin = nullptr);
    void watchSlice();
    void onOperatorKeyed();
    void onFinished(bool failed, const QString& reason);

    RadioModel& m_radio;
    ClientPuduMonitor& m_monitor;
    VoiceKeyerController& m_keyer;
    bool m_sending{false};
    QString m_notice;
    QList<QMetaObject::Connection> m_watch;   // the transmit slice, while sending
};

} // namespace AetherSDR
