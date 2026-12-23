#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QTimer>
#include <QWidget>

class QLabel;
class QPushButton;

namespace AetherSDR {

class HGauge;

// Applet for an MFJ-998 IntelliTuner on a serial port. It shows the snapshot
// Mfj998Connection publishes and asks for commands through its signals; the
// connection decides, and a refusal comes back through showRefusal(). It has
// no link to any amplifier: PWR and SWR are the tuner's own readings.
class Mfj998Applet : public QWidget {
    Q_OBJECT

public:
    explicit Mfj998Applet(QWidget* parent = nullptr);

    void setSnapshot(const QJsonObject& snapshot);
    // A reason code from Mfj998Connection ("rf", "power", ...).
    void showRefusal(const QString& reason);
    QString refusalText(const QString& reason) const;

signals:
    void tuneRequested();
    // action: lUp, lDown, cUp, cDown (one step), cSide (toggle the
    // capacitor side), antenna (1 / 2), ampRelay (0 / 1), mode (0 auto,
    // 1 semi), store, bypass, restore.
    // No typed L / C: the 998 ignores set L / set C with no RF.
    void controlRequested(const QString& action, double value);

private:
    void refresh();
    void updatePower();
    void setPower(double watts);  // the PWR bar, with the manual's auto range

    HGauge* m_pwrGauge{nullptr};
    bool m_pwrHighRange{false};
    QElapsedTimer m_pwrHighAt;  // the last reading of 250 W or more
    HGauge* m_swrGauge{nullptr};
    QLabel* m_pwrName{nullptr};
    QLabel* m_swrName{nullptr};
    QLabel* m_pwrSub{nullptr};       // average / last over under the meter
    QLabel* m_statusPill{nullptr};
    QLabel* m_antTile{nullptr};
    QLabel* m_netTile{nullptr};
    QPushButton* m_sticky{nullptr};  // StickyTune (11 05): shows and switches it
    QLabel* m_tuneTile{nullptr};
    QLabel* m_lValue{nullptr};  // read only
    QLabel* m_cValue{nullptr};  // read only
    QPushButton* m_lDown{nullptr};
    QPushButton* m_lUp{nullptr};
    QPushButton* m_cDown{nullptr};
    QPushButton* m_cUp{nullptr};
    QPushButton* m_ant1{nullptr};
    QPushButton* m_ant2{nullptr};
    QPushButton* m_ampRelay{nullptr};
    QPushButton* m_mode{nullptr};
    QPushButton* m_cSide{nullptr};  // C TX / C ANT: shows and toggles the capacitor side
    QPushButton* m_bypassRestore{nullptr};  // BYPASS while engaged, RESTORE while bypassed
    QLabel* m_saved{nullptr};  // the bypass snapshot and whether RESTORE may use it
    QLabel* m_freq{nullptr};  // last measured frequency (11 80)
    QPushButton* m_store{nullptr};
    QPushButton* m_tune{nullptr};
    QLabel* m_lastCommand{nullptr};
    QLabel* m_noPower{nullptr};
    QLabel* m_refusal{nullptr};

    QJsonObject m_snap;
    QTimer m_refusalTimer;
    // STORE flashes its result for 3 s: "good" ACK'D (the tuner acknowledged)
    // or "bad" NO REPLY. An acknowledgement is not proof the memory changed.
    void flashStore(const QString& flash);
    bool m_storePending = false;  // a STORE was sent; its result not yet seen
    QString m_storeFlash;  // "", "good" or "bad"
    QTimer m_storeFlashTimer;
    // The state box flashes amber while the tuner tunes, and for at least 2 s:
    // many tunes end within 0.3 s. Steady amber under reduced motion.
    void showTuneAlert(bool on);
    QTimer m_tuneHoldTimer;
    QTimer m_tuneFlashTimer;
    bool m_tuneFlashOn = true;
};

}  // namespace AetherSDR
