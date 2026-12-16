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
    static QString refusalText(const QString& reason);

signals:
    void tuneRequested();
    // action: setL (uH), setC (pF), cUp, cDown, antenna (1 / 2),
    // ampRelay (0 / 1), mode (0 auto, 1 semi), store.
    void controlRequested(const QString& action, double value);
    void bypassRequested(bool on);
    void telemetryRequested(int config);
    void diagnosticToggled(bool on);

private:
    void refresh();
    void tickMeter();
    void askValue(bool inductance);

    HGauge* m_pwrGauge{nullptr};
    HGauge* m_swrGauge{nullptr};
    QLabel* m_pwrName{nullptr};
    QLabel* m_swrName{nullptr};
    QLabel* m_pwrSub{nullptr};       // average / last over under the meter
    QLabel* m_statusPill{nullptr};
    QLabel* m_antTile{nullptr};
    QLabel* m_netTile{nullptr};
    QLabel* m_matchTile{nullptr};
    QLabel* m_tuneTile{nullptr};
    QPushButton* m_lBtn{nullptr};
    QPushButton* m_cBtn{nullptr};
    QPushButton* m_lDown{nullptr};
    QPushButton* m_lUp{nullptr};
    QPushButton* m_cDown{nullptr};
    QPushButton* m_cUp{nullptr};
    QPushButton* m_ant1{nullptr};
    QPushButton* m_ant2{nullptr};
    QPushButton* m_ampRelay{nullptr};
    QPushButton* m_mode{nullptr};
    QPushButton* m_store{nullptr};
    QPushButton* m_bypass{nullptr};
    QPushButton* m_tune{nullptr};
    QPushButton* m_telA{nullptr};
    QPushButton* m_telB{nullptr};
    QPushButton* m_telC{nullptr};
    QPushButton* m_diag{nullptr};
    QLabel* m_lastCommand{nullptr};
    QLabel* m_refusal{nullptr};

    QJsonObject m_snap;
    // PWR: instant attack, kHoldMs hold, then an exponential fall (kFallMs).
    static constexpr int kHoldMs = 1500;
    static constexpr double kFallMs = 500.0;
    QTimer m_meterTimer;
    QElapsedTimer m_clock;
    double m_peakW{0.0};
    qint64 m_holdUntilMs{0};
    qint64 m_lastTickMs{0};
    QTimer m_refusalTimer;
};

}  // namespace AetherSDR
