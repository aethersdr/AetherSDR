#include "TxPowerBar.h"

#include <QAccessibilityHints>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QLinearGradient>
#include <QPainter>
#include <QStyleHints>

#include <algorithm>
#include <array>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr qint64 kPeakHoldMs = 2000;
constexpr double kPullPerMs = 0.04;    // of the spring: nine tenths of the way in 0.1 s
constexpr double kLongestStepMs = 20.0;
constexpr double kNumberWidth = 78.0;
constexpr double kPitch = 4.0;         // from pill to pill
constexpr double kPill = 2.4;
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
    const bool changed = reading.watts != m_reading.watts || m_peak != before || scale != m_fullScale
        || idle != m_idle;
    m_reading = reading;
    m_fullScale = scale;
    m_idle = idle;

    if (changed) {
        setAccessibleDescription(spokenState());
        update();
    }
    // After a pause it goes on from where it stood, and doesn't jump either.
    const double sinceMs = m_frame.isValid() ? double(m_frame.nsecsElapsed()) * 1e-6 : 0.0;
    m_frame.start();
    advance(std::min(sinceMs, kLongestStepMs));
}

// A critically damped spring: the row runs through every value on its way, and
// a new reading bends its course without a stop.
void TxPowerBar::advance(double ms)
{
    const double target = m_reading.watts ? share(m_reading.nowWatts) : 0.0;
    const double before = m_lit;
    const double away = m_lit - target;
    const double push = m_speed + kPullPerMs * away;
    const double fade = std::exp(-kPullPerMs * ms);
    const double left = (away + push * ms) * fade;
    m_speed = (m_speed - kPullPerMs * push * ms) * fade;
    m_lit = std::clamp(target + left, 0.0, 1.0);
    const bool still = QGuiApplication::styleHints()->accessibility()->motionPreference()
        == Qt::MotionPreference::ReducedMotion;
    if (still || (std::abs(left) < 5e-4 && std::abs(m_speed) < 5e-5)) {
        m_lit = target;
        m_speed = 0.0;
    }
    if (m_lit != before) {
        update();
    }
}

QString TxPowerBar::spokenState() const
{
    return m_reading.watts ? tr("%1 watts, peak %2 watts").arg(inWatts(*m_reading.watts), inWatts(m_peak))
                           : m_idle;
}

double TxPowerBar::trackWidth() const
{
    return pillCount() * kPitch;
}

int TxPowerBar::pillCount() const
{
    return std::max(10, int((width() - kNumberWidth) / kPitch));
}

void TxPowerBar::renderPills(const stagelight::Palette& c)
{
    using namespace stagelight;
    const double ratio = devicePixelRatioF();
    const QSize size = (QSizeF(trackWidth(), height()) * ratio).toSize();
    const QList<QColor> colors{c.ground, c.ink, c.accent, c.bright};
    if (m_litPills.size() == size && m_litPills.devicePixelRatio() == ratio && m_pillColors == colors) {
        return;
    }
    m_pillColors = colors;
    // Whole pixels, or some pills would look wider than others.
    const double wide = std::max(1.0, std::floor(kPill * ratio)) / ratio;
    const auto row = [&](const QBrush& brush) {
        QPixmap out(size);
        out.setDevicePixelRatio(ratio);
        out.fill(Qt::transparent);
        QPainter p(&out);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(brush);
        for (int i = 0; i < pillCount(); ++i) {
            const double x = std::round(i * kPitch * ratio) / ratio;
            p.drawRoundedRect(QRectF(x, 0.0, wide, height()), 0.5 * wide, 0.5 * wide);
        }
        return out;
    };
    QLinearGradient light(0.0, 0.0, trackWidth(), 0.0);
    light.setColorAt(0.0, mixed(c.ground, c.accent, 0.65));
    light.setColorAt(0.6, c.accent);
    light.setColorAt(1.0, c.bright);
    m_unlitPills = row(mixed(c.ground, c.ink, 0.16));
    m_litPills = row(light);
}

void TxPowerBar::paintEvent(QPaintEvent*)
{
    using namespace stagelight;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const Palette c = paletteFor(this);
    renderPills(c);
    const double wide = trackWidth();
    const auto pills = [&](const QPixmap& from, double left, double right) {
        const double ratio = from.devicePixelRatio();
        p.drawPixmap(QRectF(left, 0.0, right - left, height()), from,
                     QRectF(left * ratio, 0.0, (right - left) * ratio, from.height()));
    };
    pills(m_unlitPills, 0.0, wide);

    QFont small = font();
    small.setPixelSize(10);
    if (!m_reading.watts) {
        p.setFont(small);
        const QFontMetricsF metrics(small);
        const QString text = metrics.elidedText(m_idle, Qt::ElideRight, wide - 24.0);
        const double half = 0.5 * metrics.horizontalAdvance(text) + 8.0;
        const QRectF plate(0.5 * wide - half, 3.0, 2.0 * half, height() - 6.0);
        p.setPen(Qt::NoPen);
        p.setBrush(c.ground);
        p.drawRoundedRect(plate, 6.0, 6.0);
        p.setPen(c.soft);
        p.drawText(plate, Qt::AlignCenter, text);
        return;
    }
    // Whole pills, and the one at the end as bright as its share.
    const double count = m_lit * pillCount();
    const double whole = std::floor(count);
    if (whole >= 1.0) {
        pills(m_litPills, 0.0, whole * kPitch);
    }
    if (count - whole > 0.02) {
        p.setOpacity(count - whole);
        pills(m_litPills, whole * kPitch, (whole + 1.0) * kPitch);
        p.setOpacity(1.0);
    }
    if (m_peak >= 0.1) {
        const double pill = std::min(std::floor(share(m_peak) * pillCount()), pillCount() - 1.0);
        p.setPen(Qt::NoPen);
        p.setBrush(c.peak);
        p.drawRoundedRect(QRectF(pill * kPitch - 0.5, 0.0, 3.0, height()), 1.5, 1.5);
    }

    const double left = wide + 6.0;
    const auto line = [&](const QFont& face, const QColor& color, double base, const QString& text) {
        p.setFont(face);
        p.setPen(color);
        p.drawText(QPointF(std::max(left, width() - QFontMetricsF(face).horizontalAdvance(text)), base), text);
    };
    QFont large = font();
    large.setPixelSize(16);
    large.setWeight(QFont::DemiBold);
    line(large, c.ink, 12.0, tr("%1 W").arg(inWatts(*m_reading.watts)));
    line(small, c.muted, height() - 2.5, tr("peak %1 W").arg(inWatts(m_peak)));
}

} // namespace AetherSDR
