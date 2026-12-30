#pragma once

#include "TxController.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

namespace AetherSDR {

class RadioModel;
class TunerModel;

// Coordinates a client-supplied radio tune carrier with a direct-only TGXL
// autotune cycle (no FlexRadio relay handle). A captured Tune input is carried
// from the operator click through every asynchronous step; status updates and
// timers never manufacture TX authority (Constitution Principle VI).
//
// Order is carrier-first: TGXL firmware raises LOW RF POWER ~40 ms after
// `autotune` if RF drive is absent, so the radio carrier starts and settles
// before `autotune` is sent, and stops immediately on completion, alert,
// cancel, timeout, or any change in radio/tuner/frequency state.
class TgxlTxController final : public QObject {
    Q_OBJECT

public:
    TgxlTxController(RadioModel* radio, TunerModel* tuner, QObject* parent = nullptr);
    ~TgxlTxController() override;

    bool busy() const { return m_phase != Phase::Idle; }
    bool isCancelling() const { return m_phase == Phase::Cancelling; }
    QString unavailableReason() const;

    bool start(const TxController::Input& carrier);
    void cancel();

    // Test seam: shorten timers in socket-free unit tests without waiting on
    // real-time delays.
    void setTimingsForTest(int fwdReadySettleMs, int txConfirmSettleMs,
                           int carrierWaitTimeoutMs, int tunerStartTimeoutMs,
                           int tuneTimeoutMs, int cancelSettleMs = 200,
                           int cancelHoldMs = 60);

    static constexpr float kMinCarrierWatts = 5.0f;
    static constexpr int kDefaultFwdReadySettleMs = 200;
    static constexpr int kDefaultTxConfirmSettleMs = 700;
    static constexpr int kDefaultCarrierWaitTimeoutMs = 3000;
    static constexpr int kDefaultTunerStartTimeoutMs = 3000;
    static constexpr int kDefaultTuneTimeoutMs = 20000;
    static constexpr int kDefaultCancelSettleMs = 2000;
    static constexpr int kDefaultCancelHoldMs = 500;

signals:
    void busyChanged(bool busy);
    void cancelStarted();
    void noticeRaised(const QString& message);

private:
    enum class Phase {
        Idle,
        StartingCarrier,
        WaitingForTunerStart,
        Tuning,
        Cancelling,
    };

    bool originalIntentValid() const;
    void evaluateCarrierReady();
    void scheduleAutotune(int delayMs);
    void triggerAutotune();
    void onTunerTuningChanged(bool tuning);
    void onTunerAlertReceived(const QString& text);
    void onTimeout();
    void refresh();
    void finishCancel();

    // What stop() does once the carrier is down, when the tuner is not (yet)
    // reporting tuning=1.
    enum class AfterStop {
        Release,             // back to Idle at once
        AbortIfTunerStarts,  // `autotune` is out: stay Cancelling and abort a late tuning=1
        HoldBriefly,         // stay Cancelling for the hold window, then Idle
    };
    AfterStop afterStopForPhase() const;
    void stop(const QString& notice, bool abortTuner,
              bool fenceWhileTuning = false, bool emitCancelNotice = false,
              AfterStop afterStop = AfterStop::Release);

    QPointer<RadioModel> m_radio;
    QPointer<TunerModel> m_tuner;
    TxController::Input  m_carrier;
    QTimer               m_deadline;
    QTimer               m_settleTimer;
    Phase                m_phase{Phase::Idle};
    bool                 m_refreshing{false};
    bool                 m_sawFreshFwdPower{false};
    // `autotune` was sent and the tune was given up before tuning=1 arrived.
    // The verb is a toggle, so the abort can only be sent once the tuner
    // reports the cycle has started.
    bool                 m_abortOwed{false};
    int                  m_startFreqKhz{0};
    int                  m_fwdReadySettleMs{kDefaultFwdReadySettleMs};
    int                  m_txConfirmSettleMs{kDefaultTxConfirmSettleMs};
    int                  m_carrierWaitTimeoutMs{kDefaultCarrierWaitTimeoutMs};
    int                  m_tunerStartTimeoutMs{kDefaultTunerStartTimeoutMs};
    int                  m_tuneTimeoutMs{kDefaultTuneTimeoutMs};
    int                  m_cancelSettleMs{kDefaultCancelSettleMs};
    int                  m_cancelHoldMs{kDefaultCancelHoldMs};
};

} // namespace AetherSDR
