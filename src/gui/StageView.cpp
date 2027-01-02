#include "StageView.h"

#include "core/ThemeManager.h"

#include <QAccessible>
#include <QAccessibilityHints>
#include <QAccessibleWidget>
#include <QEvent>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QRadialGradient>
#include <QStyleHints>
#include <QTimer>
#include <QWindow>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kGlowRadius = 18.0;

class StageViewAccessible final : public QAccessibleWidget {
public:
    explicit StageViewAccessible(StageView* view)
        : QAccessibleWidget(view, QAccessible::Graphic) {}

    QString text(QAccessible::Text type) const override
    {
        const auto* view = static_cast<StageView*>(widget());
        return type == QAccessible::Value || type == QAccessible::Description
            ? view->spokenState() : QAccessibleWidget::text(type);
    }
};

}  // namespace

StageView::StageView(QWidget* parent)
    : QWidget(parent)
{
    static const bool factoryInstalled = [] {
        QAccessible::installFactory([](const QString&, QObject* object) -> QAccessibleInterface* {
            auto* view = qobject_cast<StageView*>(object);
            return view ? new StageViewAccessible(view) : nullptr;
        });
        return true;
    }();
    Q_UNUSED(factoryInstalled);

    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    m_clock.start();
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, [this]() { frame(m_clock.elapsed()); });

    const auto* hints = QGuiApplication::styleHints()->accessibility();
    setMotionPreference(hints->motionPreference());
    connect(hints, &QAccessibilityHints::motionPreferenceChanged,
            this, &StageView::setMotionPreference);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &StageView::invalidateStill);
}

void StageView::setRunning(bool running)
{
    if (m_running == running) {
        return;
    }
    m_running = running;
    m_hearing = false;
    settle();
    updateTimer();
    invalidateStill();
}

void StageView::setReceiving(bool receiving)
{
    m_receiving = receiving;
    invalidateStill();
}

void StageView::setMotionPreference(Qt::MotionPreference preference)
{
    m_motionReduced = preference == Qt::MotionPreference::ReducedMotion;
    update();
}

bool StageView::isPolling() const
{
    return m_timer->isActive();
}

bool StageView::isAnimating() const
{
    return m_timer->isActive() && m_hearing;
}

void StageView::updateTimer()
{
    if (!isVisible() || !wantsFrames() || (!m_running && !listensWhenOff())) {
        m_timer->stop();
    } else if (!m_timer->isActive()) {
        m_timer->start(kFrameMs);
    }
}

void StageView::frame(qint64 nowMs)
{
    if (!m_running && !listensWhenOff()) {
        return;
    }
    // Qt sends no hideEvent for a minimized or covered window.
    const QWindow* handle = window()->windowHandle();
    if (handle && !handle->isExposed()) {
        m_timer->setInterval(kWatchMs);
        return;
    }
    const bool wasHearing = m_hearing;
    m_hearing = advance(nowMs);
    if (wasHearing && !m_hearing) {
        settle();
    }
    if (m_timer->isActive() && m_timer->interval() != kFrameMs) {
        m_timer->setInterval(kFrameMs);
    }
    if (m_hearing || wasHearing) {
        update();
    }
    if (!wantsFrames()) {
        m_timer->stop();
    }
}

void StageView::syncSettings()
{
    if (takeSettingsChange()) {
        invalidateStill();
    }
}

void StageView::invalidateStill()
{
    m_stillStale = true;
    update();
}

bool StageView::sounds(std::span<const float> samples, float floorDb)
{
    // A windowed spectrum's bins, summed and corrected for the window, hold
    // less than 8 dB over the peak.
    const float least = std::pow(10.0f, (floorDb - 8.0f) / 20.0f);
    return std::ranges::any_of(samples, [least](float x) { return std::abs(x) > least; });
}

float StageView::toward(float from, float to, float up, float down) const
{
    return m_motionReduced || !m_hearing ? to : from + (to > from ? up : down) * (to - from);
}

// ── Light ───────────────────────────────────────────────────────────────

void StageView::drawField(QPainter& p, const Palette& c, const QRectF& rect,
                          const QPointF& bloomAt) const
{
    p.save();
    p.setPen(Qt::NoPen);
    QLinearGradient deep(rect.topLeft(), rect.bottomLeft());
    deep.setColorAt(0.0, withAlpha(c.ground, 0.35));
    deep.setColorAt(0.45, withAlpha(c.ground, 0.80));
    deep.setColorAt(1.0, withAlpha(c.ground, 0.92));
    p.setBrush(deep);
    p.drawRoundedRect(rect, 8.0, 8.0);
    if (m_running) {
        QRadialGradient bloom(bloomAt, std::max(rect.width(), rect.height()) * 0.62);
        bloom.setColorAt(0.0, withAlpha(c.accent, 0.15));
        bloom.setColorAt(0.5, withAlpha(c.accent, 0.05));
        bloom.setColorAt(1.0, withAlpha(c.accent, 0.0));
        p.setBrush(bloom);
        p.drawRoundedRect(rect, 8.0, 8.0);
    }
    p.restore();
    drawGlassLip(p, c, rect, 8.0);
}

void StageView::drawGlow(QPainter& p, const QPointF& at, double opacity, bool output) const
{
    const double before = p.opacity();
    p.setOpacity(before * std::clamp(opacity, 0.0, 1.0));
    p.drawPixmap(at - QPointF(kGlowRadius, kGlowRadius), output ? m_glowOut : m_glowIn);
    p.setOpacity(before);
}

void StageView::drawNumeral(QPainter& p, const Palette& c, const QRectF& box,
                            const QString& number, const QString& unit,
                            const QString& caption) const
{
    QFont big = font();
    big.setPixelSize(std::clamp(qRound(box.height() * 0.62), 18, 54));
    big.setWeight(QFont::DemiBold);
    big.setLetterSpacing(QFont::PercentageSpacing, 96.0);
    QFont small = font();
    small.setPixelSize(std::clamp(qRound(box.height() * 0.24), 10, 16));
    QFont label = font();
    label.setPixelSize(11);
    const QFontMetricsF bigMetrics(big);
    const double base = box.top() + bigMetrics.capHeight();
    p.setFont(big);
    p.setPen(m_running ? c.ink : c.muted);
    p.drawText(QPointF(box.left(), base), number);
    p.setFont(small);
    p.setPen(m_running ? c.accent : c.muted);
    p.drawText(QPointF(box.left() + bigMetrics.horizontalAdvance(number) + 5.0, base), unit);
    p.setFont(label);
    p.setPen(m_running ? c.soft : c.muted);
    p.drawText(QPointF(box.left() + 1.0, base + 6.0 + QFontMetricsF(label).ascent()), caption);
}

void StageView::drawKeys(QPainter& p, const Palette& c, const QRectF& rect,
                         const QList<Key>& keys) const
{
    constexpr double kStroke = 10.0;
    constexpr double kGap = 4.0;
    constexpr double kApart = 12.0;
    QFont small = font();
    small.setPixelSize(10);
    const QFontMetricsF metrics(small);
    const auto width = [&](bool brief) {
        double sum = -kApart;
        for (const Key& key : keys) {
            sum += kStroke + kGap + metrics.horizontalAdvance(brief ? key.brief : key.text) + kApart;
        }
        return sum;
    };
    const bool brief = width(false) + kApart > rect.width();
    double x = rect.center().x() - 0.5 * width(brief);
    p.setFont(small);
    for (const Key& key : keys) {
        const QString& text = brief ? key.brief : key.text;
        // A block ends where it should; a line keeps its square ends.
        p.setPen(QPen(m_running ? key.color : c.muted, key.width, Qt::SolidLine,
                      key.width > 4.0 ? Qt::FlatCap : Qt::SquareCap));
        p.drawLine(QPointF(x, rect.center().y()), QPointF(x + kStroke, rect.center().y()));
        x += kStroke + kGap;
        const double advance = metrics.horizontalAdvance(text);
        p.setPen(m_running ? c.soft : c.muted);
        p.drawText(QRectF(x, rect.top(), advance + 2.0, rect.height()),
                   Qt::AlignLeft | Qt::AlignVCenter, text);
        x += advance + kApart;
    }
}

// ── Painting ────────────────────────────────────────────────────────────

void StageView::renderStill(const Palette& c)
{
    const qreal dpr = devicePixelRatioF();
    const auto glow = [&](const QColor& color) {
        QPixmap dot(QSizeF(2.0 * kGlowRadius * dpr, 2.0 * kGlowRadius * dpr).toSize());
        dot.setDevicePixelRatio(dpr);
        dot.fill(Qt::transparent);
        QPainter p(&dot);
        QRadialGradient g(kGlowRadius, kGlowRadius, kGlowRadius);
        g.setColorAt(0.0, withAlpha(color, 0.95));
        g.setColorAt(0.22, withAlpha(color, 0.45));
        g.setColorAt(0.55, withAlpha(color, 0.12));
        g.setColorAt(1.0, withAlpha(color, 0.0));
        p.fillRect(QRectF(0.0, 0.0, 2.0 * kGlowRadius, 2.0 * kGlowRadius), g);
        return dot;
    };
    m_glowIn = glow(c.accent);
    m_glowOut = glow(c.bright);

    m_still = QPixmap((QSizeF(size()) * dpr).toSize());
    m_still.setDevicePixelRatio(dpr);
    m_still.fill(Qt::transparent);
    m_stillStale = false;
    QPainter p(&m_still);
    p.setRenderHint(QPainter::Antialiasing);
    p.setFont(font());
    paintStill(p, c);
}

void StageView::paintEvent(QPaintEvent*)
{
    if (size().isEmpty()) {
        return;
    }
    const Palette c = stagelight::paletteFor(this);
    const qreal dpr = devicePixelRatioF();
    if (takeSettingsChange() || m_stillStale || m_still.isNull()
        || m_still.size() != (QSizeF(size()) * dpr).toSize()
        || !qFuzzyCompare(m_still.devicePixelRatio(), dpr)) {
        renderStill(c);
    }
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.drawPixmap(0, 0, m_still);
    paintLive(p, c);
}

// ── Events ──────────────────────────────────────────────────────────────

void StageView::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    updateTimer();
}

void StageView::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    m_hearing = false;
    settle();
    updateTimer();
}

void StageView::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::EnabledChange) {
        invalidateStill();
    }
}

}  // namespace AetherSDR
