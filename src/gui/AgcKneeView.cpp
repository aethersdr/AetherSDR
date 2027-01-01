#include "AgcKneeView.h"

#include <QLinearGradient>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kBottomInset = 16.0;
constexpr double kSide = 10.0;

QString decibels(int db)
{
    return db < 0 ? QChar(0x2212) + QString::number(-db) : QString::number(db);
}

}  // namespace

AgcKneeView::AgcKneeView(QWidget* parent)
    : StageView(parent)
{
    setObjectName(QStringLiteral("aetherAgcKneePicture"));
    setAccessibleName(tr("Noise level at each AGC-T"));
    setToolTip(tr("How loud the noise came out at each AGC-T of the last sweep. Left of the knee "
                  "weak signals stay quiet; right of it the AGC only lifts the noise."));
}

void AgcKneeView::setCurve(const QVector<AgcTCalibrator::Point>& points)
{
    m_curve = points;
    if (!m_curve.isEmpty()) {
        const auto [low, high] = std::minmax_element(m_curve.cbegin(), m_curve.cend(),
            [](const auto& a, const auto& b) { return a.rmsDb < b.rmsDb; });
        m_highDb = std::ceil((high->rmsDb + 4.0f) / 10.0f) * 10.0f;
        m_lowDb = std::min(std::floor((low->rmsDb - 2.0f) / 10.0f) * 10.0f, m_highDb - 30.0f);
    }
    invalidateStill();
}

void AgcKneeView::setKnee(int value)
{
    if (m_knee != value) {
        m_knee = value;
        invalidateStill();
    }
}

void AgcKneeView::setCurrent(int value, const QString& caption)
{
    if (m_current != value || m_caption != caption) {
        m_current = value;
        m_caption = caption;
        update();
    }
}

void AgcKneeView::setSweeping(bool sweeping)
{
    if (m_sweeping != sweeping) {
        m_sweeping = sweeping;
        invalidateStill();
    }
}

QString AgcKneeView::spokenState() const
{
    if (m_sweeping) {
        return tr("Sweeping");
    }
    if (m_curve.isEmpty()) {
        return tr("Not measured yet");
    }
    return m_knee >= 0 ? tr("Knee at %1").arg(m_knee) : tr("No knee");
}

// ── Geometry ────────────────────────────────────────────────────────────

QRectF AgcKneeView::field() const
{
    return {0.0, kTopInset, static_cast<double>(width()),
            std::max(0.0, height() - kTopInset - kBottomInset)};
}

double AgcKneeView::xOf(int value) const
{
    const QRectF r = field();
    return r.left() + kSide + value / 100.0 * (r.width() - 2.0 * kSide);
}

double AgcKneeView::yOf(float db) const
{
    const QRectF r = field();
    const double share = std::clamp(static_cast<double>((db - m_lowDb) / (m_highDb - m_lowDb)),
                                    0.0, 1.0);
    return r.bottom() - 4.0 - share * (r.height() - 8.0);
}

// ── Painting ────────────────────────────────────────────────────────────

void AgcKneeView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF r = field();
    if (r.height() < 4.0) {
        return;
    }
    const bool lit = isRunning();
    drawField(p, c, r, r.center());

    QFont small = font();
    small.setPixelSize(9);
    p.setFont(small);
    p.setPen(c.muted);
    for (int value = 0; value <= 100; value += 20) {
        p.drawText(QRectF(xOf(value) - 15.0, r.bottom() + 2.0, 30.0, 12.0), Qt::AlignCenter,
                   QString::number(value));
    }
    small.setPixelSize(10);
    if (m_curve.isEmpty()) {
        p.setFont(small);
        p.setPen(c.soft);
        p.drawText(r.adjusted(16.0, 0.0, -16.0, 0.0), Qt::AlignCenter | Qt::TextWordWrap,
                   m_sweeping ? tr("Measuring\u2026") : tr("Not measured yet"));
        return;
    }

    // The way it is drawn by hand: line, dots, and what each side means.
    small.setPixelSize(9);
    p.setFont(small);
    for (int db = static_cast<int>(m_lowDb) + 10; db < static_cast<int>(m_highDb); db += 10) {
        p.setPen(QPen(withAlpha(c.line, 0.8), 1.0));
        p.drawLine(QPointF(r.left(), yOf(db)), QPointF(r.right(), yOf(db)));
        p.setPen(c.muted);
        p.drawText(QRectF(r.right() - 30.0, yOf(db) + 1.0, 26.0, 12.0),
                   Qt::AlignRight | Qt::AlignVCenter, decibels(db));
    }
    const double knee = m_knee >= 0 ? xOf(m_knee) : 0.0;
    if (m_knee >= 0 && lit) {
        QLinearGradient above(knee, 0.0, r.right(), 0.0);
        above.setColorAt(0.0, withAlpha(c.peak, 0.03));
        above.setColorAt(1.0, withAlpha(c.peak, 0.16));
        p.setPen(Qt::NoPen);
        p.setBrush(above);
        p.drawRect(QRectF(knee, r.top(), r.right() - knee, r.height()));
    }
    QPolygonF line;
    for (const auto& point : m_curve) {
        line << QPointF(xOf(point.value), yOf(point.rmsDb));
    }
    p.save();
    p.setClipRect(r);
    drawLight(p, line, QBrush(lit ? c.bright : c.muted), withAlpha(c.bright, lit ? 0.30 : 0.0), 2.0);
    p.setPen(QPen(c.ground, 1.0));
    p.setBrush(lit ? c.accent : c.muted);
    for (const QPointF& at : line) {
        p.drawEllipse(at, 2.6, 2.6);
    }
    p.restore();
    drawKeys(p, c, {r.left(), 0.0, r.width(), kTopInset - 3.0},
             {{tr("Noise level at each AGC-T, measured"), tr("Noise, measured"), c.bright, 2.0}});
    if (m_knee < 0) {
        return;
    }
    const auto on = std::ranges::min_element(m_curve, {}, [this](const auto& point) {
        return std::abs(point.value - m_knee);
    });
    p.setPen(QPen(lit ? c.peak : c.muted, 1.3, Qt::DashLine));
    p.drawLine(QPointF(knee, r.top() + 18.0), QPointF(knee, r.bottom()));
    small.setPixelSize(10);
    small.setBold(true);
    p.setFont(small);
    p.drawText(QRectF(std::clamp(knee - 30.0, r.left(), r.right() - 60.0), r.top() + 4.0, 60.0, 13.0),
               Qt::AlignCenter, tr("Knee"));
    drawGlow(p, {knee, yOf(on->rmsDb)}, lit ? 1.0 : 0.0, true);
    p.setPen(QPen(c.ground, 1.4));
    p.setBrush(lit ? c.hot : c.muted);
    p.drawEllipse(QPointF(knee, yOf(on->rmsDb)), 5.0, 5.0);

    small.setPixelSize(9);
    small.setBold(false);
    p.setFont(small);
    const QFontMetricsF metrics(small);
    const auto note = [&](const QString& text, double from, double to, Qt::Alignment align,
                          const QColor& color) {
        if (metrics.horizontalAdvance(text) + 4.0 <= to - from) {
            p.setPen(lit ? color : c.muted);
            p.drawText(QRectF(from, r.bottom() - 18.0, to - from, 12.0), align, text);
        }
    };
    // Under the curve, where it leaves room.
    note(tr("The AGC lifts the noise"), knee + 8.0, r.right() - 8.0, Qt::AlignRight, c.peak);
}

void AgcKneeView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = field();
    if (r.height() < 4.0 || m_current < 0) {
        return;
    }
    const bool lit = isRunning();
    if (m_current != m_knee) {
        p.setPen(QPen(lit ? withAlpha(c.ink, 0.7) : c.muted, 1.0, Qt::DotLine));
        p.drawLine(QPointF(xOf(m_current), r.top()), QPointF(xOf(m_current), r.bottom()));
    }
    if (r.height() >= 90.0) {
        drawNumeral(p, c, QRectF(r.left() + 12.0, r.top() + 12.0, 120.0, 40.0),
                    QString::number(m_current), {}, m_caption);
    }
}

}  // namespace AetherSDR
