#pragma once

#include "core/Lp500Protocol.h"

#include <QWidget>

class QLabel;
class QPushButton;
class QTimer;

namespace AetherSDR {

class HGauge;

// TelePost LP-500 / LP-700 station monitor applet, a sibling of LpMeterApplet
// (docs/architecture/lp-500-wattmeter-design.md). The AVG bar shows average
// power with the meter's own peak as its marker, the PK bar fills to that peak,
// and SWR is a ratio on a fixed axis. Reflected power is not on the wire and is never derived.
class Lp500MeterApplet : public QWidget {
    Q_OBJECT

public:
    explicit Lp500MeterApplet(QWidget* parent = nullptr);

    // Labels refresh at most at 10 Hz; gauges take every reading.
    void setReading(const Lp500::Reading& reading);
    void setSource(const QString& text);  // product name, e.g. "LP-500"
    void setConnected(bool connected);    // clears readouts on disconnect
    // Link up but no valid report: shown, never hidden or substituted.
    void setDataFlowing(bool flowing);

signals:
    void stepChannelRequested();
    void stepRangeRequested();

private:
    void applyFullScale(int watts);
    void refreshLabels();
    void refreshStatusPill();
    void refreshControls();

    HGauge* m_pwrGauge{nullptr};
    HGauge* m_peakGauge{nullptr};
    HGauge* m_swrGauge{nullptr};
    QLabel* m_pwrValue{nullptr};
    QLabel* m_peakValue{nullptr};
    QLabel* m_swrValue{nullptr};
    QLabel* m_avgCaption{nullptr};
    QLabel* m_peakCaption{nullptr};
    QLabel* m_swrCaption{nullptr};
    QLabel* m_statusPill{nullptr};
    QLabel* m_sourceLabel{nullptr};
    QLabel* m_modeLabel{nullptr};
    QLabel* m_peakLabel{nullptr};
    QLabel* m_rangeLabel{nullptr};
    QLabel* m_channelLabel{nullptr};
    QPushButton* m_channelBtn{nullptr};
    QPushButton* m_rangeBtn{nullptr};

    Lp500::Reading m_reading;
    int m_fullScaleW{0};
    bool m_hasReading{false};  // a report has arrived since the meter connected
    bool m_connected{false};
    bool m_dataFlowing{false};

    QTimer* m_labelTimer{nullptr};
    bool m_labelsDirty{false};
};

}  // namespace AetherSDR
