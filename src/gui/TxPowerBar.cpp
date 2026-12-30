#include "TxPowerBar.h"

#include "StageLight.h"

#include <QLinearGradient>
#include <QPainter>

#include <algorithm>
#include <array>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr qint64 kPeakHoldMs = 2000;
constexpr double kNumberWidth = 104.0;
constexpr double kBarHeight = 12.0;
constexpr std::array kScales{12.0, 25.0, 60.0, 120.0, 250.0, 600.0, 1200.0, 2000.0, 3000.0, 6000.0, 12000.0};

double scaleFor(double watts)
{
    const auto it = std::find_if(kScales.begin(), kScales.end(), [=](double s) { return s >= watts; });
    return it == kScales.end() ? watts : *it;
}

QString inWatts(double watts)
{
    return QString::number(watts, 'f', watts < 9.95 ? 1 : 0);
}

} // namespace

TxPowerBar::TxPowerBar(QWidget* parent) : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(tr("Output power"));
}

double TxPowerBar::share(double watts) const
{
    return std::sqrt(std::clamp(watts / m_fullScale, 0.0, 1.0));
}

void TxPowerBar::setReading(const TxLinearityModel::PowerReading& reading, const QString& idle)
{
    const double before = m_peak;
    if (!reading.watts || (m_peakAge.isValid() && m_peakAge.elapsed() > kPeakHoldMs)) {
        m_peak = 0.0;
    }
    if (reading.watts && reading.peakWatts >= m_peak) {
        m_peak = reading.peakWatts;
        m_peakAge.start();
    }
    // What the source is rated for, and more when it delivers more.
    const double scale = std::max(scaleFor(std::max(reading.fullScaleWatts, m_peak)),
                                  reading.fullScaleWatts == m_reading.fullScaleWatts ? m_fullScale : 0.0);
    if (reading.watts == m_reading.watts && m_peak == before && scale == m_fullScale && idle == m_idle) {
        return;
    }
    m_reading = reading;
    m_fullScale = scale;
    m_idle = idle;
    setAccessibleDescription(spokenState());
    update();
}

QString TxPowerBar::spokenState() const
{
    return m_reading.watts ? tr("%1 watts, peak %2 watts").arg(inWatts(*m_reading.watts), inWatts(m_peak))
                           : m_idle;
}

QRectF TxPowerBar::track() const
{
    return {0.5, 3.5, std::max(20.0, width() - kNumberWidth), kBarHeight};
}

void TxPowerBar::paintEvent(QPaintEvent*)
{
    using namespace stagelight;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const Palette c = paletteFor(this);
    const QRectF bar = track();

    p.setPen(QPen(c.line, 1.0));
    p.setBrush(mixed(c.ground, c.ink, 0.04));
    p.drawRoundedRect(bar, 4.0, 4.0);

    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    // 1-2-5 marks from the top down, as many as can be read.
    double free = bar.right() + 100.0;
    for (double decade = std::pow(10.0, std::floor(std::log10(m_fullScale))); decade >= 1.0; decade /= 10.0) {
        for (const double step : {5.0, 2.0, 1.0}) {
            const double watts = step * decade;
            const double x = bar.left() + bar.width() * share(watts);
            const double half = 0.5 * p.fontMetrics().horizontalAdvance(QString::number(watts)) + 4.0;
            if (watts > m_fullScale || x + half > free || x - half < bar.left() + 10.0) {
                continue;
            }
            free = x - half;
            p.setPen(QPen(c.line, 1.0));
            p.drawLine(QPointF(x, bar.top() + 1.0), QPointF(x, bar.bottom() + 3.0));
            p.setPen(c.muted);
            p.drawText(QRectF(x - half, bar.bottom() + 3.0, 2.0 * half, 13.0), Qt::AlignCenter,
                       QString::number(watts));
        }
    }
    p.setPen(c.muted);
    p.drawText(QRectF(bar.left(), bar.bottom() + 3.0, 10.0, 13.0), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("0"));

    if (!m_reading.watts) {
        p.setPen(c.soft);
        p.drawText(bar.adjusted(8.0, 0.0, -4.0, 0.0), Qt::AlignLeft | Qt::AlignVCenter,
                   p.fontMetrics().elidedText(m_idle, Qt::ElideRight, int(bar.width()) - 12));
        return;
    }
    const double length = bar.width() * share(*m_reading.watts);
    if (length >= 1.0) {
        QLinearGradient light(bar.topLeft(), bar.topRight());
        light.setColorAt(0.0, withAlpha(c.accent, 0.55));
        light.setColorAt(1.0, c.accent);
        p.save();
        p.setClipRect(QRectF(bar.left(), bar.top(), length, bar.height()));
        p.setPen(Qt::NoPen);
        p.setBrush(light);
        p.drawRoundedRect(bar.adjusted(1.0, 1.0, -1.0, -1.0), 3.0, 3.0);
        p.restore();
    }
    if (m_peak >= 0.1) {
        const double x = bar.left() + bar.width() * share(m_peak);
        p.setPen(QPen(c.peak, 2.0));
        p.drawLine(QPointF(x, bar.top() + 1.0), QPointF(x, bar.bottom() - 1.0));
    }

    const QRectF number(bar.right() + 8.0, 0.0, kNumberWidth - 8.0, 19.0);
    QFont large = font();
    large.setPixelSize(17);
    large.setWeight(QFont::DemiBold);
    p.setFont(large);
    p.setPen(c.ink);
    p.drawText(number, Qt::AlignRight | Qt::AlignVCenter, tr("%1 W").arg(inWatts(*m_reading.watts)));
    p.setFont(small);
    p.setPen(c.muted);
    p.drawText(QRectF(number.left(), bar.bottom() + 3.0, number.width(), 13.0),
               Qt::AlignRight | Qt::AlignVCenter, tr("peak %1 W").arg(inWatts(m_peak)));
}

} // namespace AetherSDR
