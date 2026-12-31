#pragma once

#include "StageLight.h"
#include "models/TxLinearityModel.h"

#include <QElapsedTimer>
#include <QList>
#include <QPixmap>
#include <QWidget>

namespace AetherSDR {

// The transmitter's output power as a row of thin upright pills, with the watts
// beside it and the peak of the last two seconds. The scale is that of a
// wattmeter: the row grows with the square root of the power, so a few watts
// still show. It never jumps: it runs through every pill to the next reading.
class TxPowerBar : public QWidget
{
    Q_OBJECT
public:
    explicit TxPowerBar(QWidget* parent = nullptr);
    // Call it for every frame: that is what moves the row. `idle` stands in it
    // while there is no reading.
    void setReading(const TxLinearityModel::PowerReading& reading, const QString& idle);

    [[nodiscard]] double fullScale() const { return m_fullScale; }
    // The bar's length for `watts`, 0 to 1.
    [[nodiscard]] double share(double watts) const;
    // The row as it is lit now, 0 to 1.
    [[nodiscard]] double lit() const { return m_lit; }
    [[nodiscard]] int pillCount() const;
    void advance(double ms);   // setReading() does it by the clock
    [[nodiscard]] QString spokenState() const;

    QSize sizeHint() const override { return {320, 24}; }
    QSize minimumSizeHint() const override { return {120, 24}; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    [[nodiscard]] double trackWidth() const;
    void renderPills(const stagelight::Palette& c);

    TxLinearityModel::PowerReading m_reading;
    QString m_idle;
    double m_fullScale{120.0};
    double m_peak{0.0};
    QElapsedTimer m_peakAge;
    double m_lit{0.0};
    double m_speed{0.0};   // of the row, per millisecond
    QElapsedTimer m_frame;
    // The whole row, unlit and lit: a frame only copies from them.
    QPixmap m_unlitPills;
    QPixmap m_litPills;
    QList<QColor> m_pillColors;
};

} // namespace AetherSDR
