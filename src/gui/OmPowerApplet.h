#pragma once

#include "core/OmPowerProtocol.h"

#include "CanonSurface.h"
#include <optional>
#include <array>
#include <QTimer>
#include <QElapsedTimer>
#include "OmPowerStatistics.h"
#include "OmPowerCalibration.h"
#include <QString>

class QLabel;
class QPushButton;
class QStackedLayout;

namespace AetherSDR {
class HGauge;

// Presentation-only draft. No connection or transmit control is owned here.
class OmPowerApplet : public CanonApplet {
    Q_OBJECT
public:
    explicit OmPowerApplet(QWidget* parent = nullptr);
    void setSnapshot(bool connected, std::optional<int> raw,
                     std::optional<OmPower::EventKind> mode,
                     bool modeFresh, bool faultLatched);
    void setDrivePower(std::optional<double> watts);
    void recordPowerSample(int raw);
    QString meterConfiguration() const;
    bool restoreMeterConfiguration(const QString& json);
    void reportMeterConfigurationSaveFailure();
    Q_SIGNAL void meterConfigurationChanged();
    void setRadioSafety(const QString& text, int state);
    void setCommandStatus(const QString& text, bool timedOut);
    void setCommandAcknowledgement(bool visible, bool enabled);
    void setCommandEnabled(int commandIndex, bool enabled);
    void setConnectionControl(bool configured, bool connected, bool requested);
signals:
    void commandRequested(int commandIndex);
    void connectionToggleRequested();
    void acknowledgeCommandRequested();
private:
    HGauge* m_drive{};
    HGauge* m_output{};
    QStackedLayout* m_driveStack{};
    QStackedLayout* m_outputStack{};
    QLabel* m_driveText{};
    QLabel* m_outputText{};
    QLabel* m_link{};
    QLabel* m_radioSafety{};
    QLabel* m_mode{};
    QLabel* m_fault{};
    QLabel* m_commandStatus{};
    QPushButton* m_ackCommandButton{};
    QPushButton* m_linkButton{};
    std::array<QPushButton*, 5> m_controls{};
    QTimer m_faultBlinkTimer;
    bool m_faultBlink = false;
    bool m_faultLatched = false;
    void updateFaultButton();
    void applyOutputScale();
    void renderOutput(std::optional<int> raw);
    std::optional<int> m_liveRaw;
    int m_amplifierModel{3500};
    QLabel* m_rawText{};
    std::array<QLabel*, 4> m_stats{};
    QElapsedTimer m_sampleClock;
    OmPowerStatistics m_statistics;
    int m_avgWindowMs{3000};
    int m_peakWindowMs{3000};
    void refreshStatistics();
    void showMeterSettings();
    OmPowerCalibration::Points m_points3500 = OmPowerCalibration::defaults(3500);
    OmPowerCalibration::Points m_points2500;
    bool m_meterConfigWritable{true};
    const OmPowerCalibration::Points& activePoints() const {
        return m_amplifierModel == 3500 ? m_points3500 : m_points2500;
    }
};
} // namespace AetherSDR
