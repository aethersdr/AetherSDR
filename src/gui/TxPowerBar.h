#pragma once

#include "models/TxLinearityModel.h"

#include <QElapsedTimer>
#include <QWidget>

namespace AetherSDR {

// The transmitter's output power as one horizontal bar, with the watts beside
// it and the peak of the last two seconds. The scale is that of a wattmeter:
// the bar grows with the square root of the power, so a few watts still show.
class TxPowerBar : public QWidget
{
    Q_OBJECT
public:
    explicit TxPowerBar(QWidget* parent = nullptr);
    // `idle` stands in the bar while there is no reading.
    void setReading(const TxLinearityModel::PowerReading& reading, const QString& idle);

    [[nodiscard]] double fullScale() const { return m_fullScale; }
    // The bar's length for `watts`, 0 to 1.
    [[nodiscard]] double share(double watts) const;
    [[nodiscard]] QString spokenState() const;

    QSize sizeHint() const override { return {320, 34}; }
    QSize minimumSizeHint() const override { return {120, 34}; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    [[nodiscard]] QRectF track() const;

    TxLinearityModel::PowerReading m_reading;
    QString m_idle;
    double m_fullScale{120.0};
    double m_peak{0.0};
    QElapsedTimer m_peakAge;
};

} // namespace AetherSDR
