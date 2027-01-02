#pragma once

#include <QObject>
#include <QString>
#include <QTimer>

namespace AetherSDR {

class ClientPuduMonitor;
class TxLinearityModel;

// REC and PLAY for both versions of a recording: what AetherTX sent, and what
// the radio put out, heard through the sampler input.
//
// With "on air" off, REC records AetherTX at once. With it on, REC waits: the
// radio's output exists only while the operator transmits, so the recording
// starts when they key and ends when they unkey. Nothing here can key.
class OnAirMonitor : public QObject
{
    Q_OBJECT
public:
    enum class State {
        Idle,
        Preparing,   // the receiver goes to the sampler input
        Waiting,     // for the operator to transmit
        Recording,   // on air
    };
    // The last of what was sent reaches the sampler after the unkey.
    static constexpr int kTailMs = 500;

    OnAirMonitor(ClientPuduMonitor& monitor, TxLinearityModel& model, QObject* parent = nullptr);
    ~OnAirMonitor() override;

    // The mode of the next REC, and the version PLAY plays, also while it plays.
    void setOnAir(bool on);
    [[nodiscard]] bool onAir() const { return m_onAir && available(); }
    // Whether this radio can hear its own transmitter, or there is a recording
    // of one that did. Without either, REC and PLAY work as with it off.
    [[nodiscard]] bool available() const;
    // The sampler input that is or was listened to, "RX_A".
    [[nodiscard]] QString input() const { return m_input; }
    [[nodiscard]] State state() const { return m_state; }
    // Why there is no recording, or what is wrong with it; empty: nothing.
    [[nodiscard]] QString notice() const { return m_notice; }
    [[nodiscard]] bool playbackPending() const { return m_playWhenUnkeyed; }

    // The operator's clicks.
    void toggleRecord();
    void togglePlay();
    // Ends the wait for a transmission. A recording goes on.
    void cancelWaiting();
    // While a recording is transmitted neither REC nor PLAY acts.
    void setSending(bool sending);

signals:
    void changed();

private:
    [[nodiscard]] bool radioHearsItself() const;
    void arm();
    void onFeedback();
    void onVoiceKeyed(bool keyed);
    void begin();
    void onRecordingStopped();
    void setState(State state);

    ClientPuduMonitor& m_monitor;
    TxLinearityModel& m_model;
    State m_state{State::Idle};
    bool m_onAir{false};
    bool m_playWhenUnkeyed{false};
    bool m_sending{false};
    QString m_notice;
    QString m_input;
    QTimer m_end;
};

} // namespace AetherSDR
