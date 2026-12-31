#pragma once

#ifdef AETHER_ENABLE_RADE_V2

#include "core/backends/WaveformSession.h"
#include "core/TxCoordinator.h"
#include "models/TransmitModel.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <optional>

class QThread;

namespace AetherSDR {

class AudioEngine;
class RADEV2Engine;
class RadioModel;

// RADE V2 (RAD2) on a radio that hosts client waveforms
// (capabilities().waveformHost). Registers the waveform when the radio
// connects, runs the codec on a worker thread while a slice is in RAD2, and
// owns the transmit sequence: key, clock out the end-of-over tail after the
// operator unkeys, and only then release PTT. Entering RAD2 never moves transmit
// to its slice, as no other mode does. It takes the PC mic and holds the
// unkey only while the RAD2 slice is the TX slice; otherwise the slice receives
// and transmitting on another slice is none of its business.
//
// The GUI keeps what is GUI: the VFO and applet telemetry (relayed here as
// signals), and starting and stopping mic capture on engaged()/disengaged().
class RadeV2Controller : public QObject {
    Q_OBJECT

public:
    explicit RadeV2Controller(RadioModel& radio, QObject* parent = nullptr);
    ~RadeV2Controller() override;

    void setAudioEngine(AudioEngine* audio);

    // What RAD2 asks the radio to host. Built from the registry's RAD2 entry. The
    // name is the registry's plus a random tag, new on every call: the radio applies
    // settings by name, to whichever client registered it first.
    static WaveformSpec waveformSpec();

    // On connect: register the waveform, so the radio offers RAD2 in every
    // slice's mode list. Must not wait for RAD2 to be selected, because RAD2
    // cannot be selected until it is registered.
    void ensureRegistered();
    // On disconnect: stop the codec and drop the registration.
    void teardown();

    // The slice entered RAD2 (by any route: our controls, another client, a
    // profile, TCI) or left it.
    void activate(int sliceId);
    void deactivate();

    int sliceId() const { return m_sliceId; }
    int tuneHint() const { return m_tuneHint; }
    bool isRegistered() const { return m_registered; }
    const QString& waveformName() const { return m_waveformName; }

signals:
    // The radio would not register the waveform, so RAD2 is not offered on this
    // connection. Not sent when the connection simply ended.
    void unavailable(const QString& reason);

    // Another client provides RAD2, so it is not available here (true; again each time
    // a slice is refused it), or that client has gone and it is (false).
    void providedElsewhere(bool elsewhere);

    // An over was stopped because the radio did not ask for its audio.
    void overNotClocked();

    // The radio was already transmitting when RAD2 took it, and was stopped.
    void transmissionStopped();

    // The codec could not start on a slice in RAD2, which goes back to the mode it had.
    void codecFailed();

    // The codec is running on sliceId. Fired before the raw-mic tap is enabled,
    // so the GUI can start mic capture first.
    void engaged(int sliceId);
    // The codec stopped on sliceId. Fired before the raw-mic tap is disabled.
    void disengaged(int sliceId);

    // RAD2 took the PC mic for transmit, or gave it back. It has it only while
    // its slice is the TX slice.
    void microphoneTaken(bool taken);

    // False when the radio has sent this RAD2 slice no waveform data for a whole
    // receive window, and again after each further one; true when data arrives
    // after that. Without it RAD2 is only silent, as on a quiet band.
    void receivingData(bool receiving);

    void syncChanged(bool synced);
    void snrChanged(float snrDb);
    void freqOffsetChanged(float hz);
    void tuneHintChanged(int direction);
    void textDecoded(const QString& text, float confidence);

private:
    void onSessionEvent(const WaveformSessionEvent& event);
    void request(WaveformSessionRequest::Action action, const QString& reason = {});
    void updateTxRouting();
    void checkReceiving();
    void checkTxClock();
    void watchTxClock();
    void leaveForeignRad2();
    void leaveWithoutCodec(int sliceId);
    void beginOver();
    void adoptTransmission();
    void onInterlock(const QString& state);
    bool carrierUp() const;
    void cancelCodecOver();
    void holdUnkey();
    void onReadyToUnkey();
    void cancelOver(const QString& reason);
    bool transmitInhibited() const;
    bool tuning() const;
    void setRawMicrophoneContext(const TxCoordinator::Context& context);
    void applyTxCallsign();
    void setTuneHint(int direction);

    RadioModel& m_radio;
    QString m_waveformName;  // of the current registration
    QPointer<AudioEngine> m_audio;

    RADEV2Engine* m_engine{nullptr};  // lives on m_thread; deleted when it finishes
    QThread* m_thread{nullptr};
    // A codec that did not stop in time. It deletes itself if it ever does, and no other
    // is started before then.
    QPointer<QThread> m_wedged;
    int m_sliceId{-1};
    int m_tuneHint{0};
    bool m_registering{false};
    bool m_registered{false};
    bool m_elsewhere{false};  // another client provides RAD2; the session waits
    bool m_ownsTx{false};  // the RAD2 slice is the TX slice
    bool m_txActive{false};
    bool m_overWaiting{false};  // keyed while the radio still ends the last over
    // Overs are numbered, because a stalled codec can still be in an earlier one when
    // the operator keys again. m_codecOver is the last one it has begun.
    quint64 m_over{0};
    quint64 m_codecOver{0};
    // The radio has reported TRANSMITTING since the current or last over began.
    bool m_radioKeyed{false};
    // The radio reports an unkey some time after we send it, which can be after the
    // operator has keyed again.
    bool m_unkeyReported{true};   // since the current or last over began
    bool m_lateUnkeyDue{false};   // the next report belongs to the over before
    bool m_unkeySwallowed{false}; // it was taken for that, and the radio is still unkeying
    QElapsedTimer m_overEnded;
    bool m_unkeyPending{false};
    // Fenced to the over whose tail is draining; see TransmitModel::PttRelease.
    TransmitModel::PttRelease m_pttRelease;
    // Started when the unkey is held. The host times the tail out itself, but
    // only from the moment the codec says it is queued; this covers a codec
    // that never says so.
    QTimer m_unkeyDeadline;
    std::optional<TxCoordinator::Producer> m_producer;
    std::optional<TxCoordinator::Producer> m_hardwareMic;

    // Runs from the keying to the unkey, while the radio's clock drives the over, and
    // whenever the RAD2 slice transmits with no over open.
    QTimer m_txClockWatch{this};
    bool m_txClockSeen{false};
    int m_txClockMisses{0};

    // Runs while the codec does. Each period is one receive window.
    QTimer m_receiveWindow{this};
    bool m_dataInWindow{false};
    bool m_txInWindow{false};  // any client's: the radio blanks receive meanwhile
    bool m_noData{false};      // reported by receivingData(false)

    QMetaObject::Connection m_pttIntentConn;
    QMetaObject::Connection m_moxConn;
    QMetaObject::Connection m_interlockConn;
    QMetaObject::Connection m_txInhibitConn;
    QMetaObject::Connection m_radioTxConn;
    QMetaObject::Connection m_sliceModeConn;
    QMetaObject::Connection m_sliceTxConn;
};

} // namespace AetherSDR

#endif // AETHER_ENABLE_RADE_V2
