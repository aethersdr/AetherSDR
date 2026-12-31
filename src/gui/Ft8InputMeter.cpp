// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8InputMeter.h"

#include <QAccessible>

#include "core/ThemeManager.h"

#include <QFont>
#include <QFontMetrics>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr float kClipDb = 85.0f;
constexpr float kLowDb = 15.0f;
constexpr int kBarWidth = 110;
constexpr int kBarHeight = 10;

QColor token(const char* name)
{
    return ThemeManager::instance().color(QString::fromLatin1(name));
}

} // namespace

Ft8InputMeter::Ft8InputMeter(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("ft8InputMeter"));
    setAccessibleName(tr("Rx Signal"));
    setToolTip(tr("30dB recommended when only noise present\nGreen when good\nRed when clipping may occur\n"
                  "Yellow when too low"));
    m_animTimer.setTimerType(Qt::PreciseTimer);
    m_animTimer.setInterval(kMeterSmootherIntervalMs);
    connect(&m_animTimer, &QTimer::timeout, this, [this] {
        if (!m_smooth.tick(m_animElapsed.restart())) m_animTimer.stop();
        update();
    });
}

void Ft8InputMeter::setLevel(float pxDb, float pxMaxDb)
{
    const Level previous = state();
    m_px = pxDb;
    m_pxMax = pxMaxDb;
    m_recent[size_t(m_next)] = pxDb;
    m_next = (m_next + 1) % kPeakCount;
    if (state() != previous || accessibleDescription().isEmpty()) {
        setAccessibleDescription(readingText());
        QAccessibleValueChangeEvent event(this, readingText());
        QAccessible::updateAccessibility(&event);
    }
    m_smooth.setTarget(std::clamp(pxDb, 0.0f, kMaxDb) / kMaxDb);
    if (!isVisible()) {
        m_smooth.snapToTarget();
    } else if (m_smooth.needsAnimation() && !m_animTimer.isActive()) {
        m_animElapsed.start();
        m_animTimer.start();
    }
    update();
}

void Ft8InputMeter::hideEvent(QHideEvent* event)
{
    m_animTimer.stop();
    m_smooth.snapToTarget();
    QWidget::hideEvent(event);
}

float Ft8InputMeter::peakHold() const
{
    return *std::max_element(m_recent.begin(), m_recent.end());
}

Ft8InputMeter::Level Ft8InputMeter::levelFor(float peakHoldDb, float pxMaxDb)
{
    if (pxMaxDb > kClipDb) return Level::Clipping;
    if (peakHoldDb < kLowDb) return Level::TooLow;
    return Level::Good;
}

QColor Ft8InputMeter::barColor() const
{
    switch (state()) {
    case Level::Clipping: return token("color.accent.danger");
    case Level::TooLow: return token("color.accent.warning");
    case Level::Good: break;
    }
    return token("color.accent.success");
}

QColor Ft8InputMeter::markerColor() const
{
    return token("color.meter.peak");
}

QString Ft8InputMeter::readingText(float pxDb)
{
    return QStringLiteral("%1 dB").arg(int(pxDb + 0.5f));
}

QSize Ft8InputMeter::sizeHint() const
{
    QFont f = font();
    f.setPixelSize(11);
    return {kBarWidth + 6 + QFontMetrics(f).horizontalAdvance(tr("90 dB CLIP")),
            std::max(kBarHeight + 4, QFontMetrics(f).height())};
}

QSize Ft8InputMeter::minimumSizeHint() const
{
    return sizeHint();
}

void Ft8InputMeter::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF bar(0, (height() - kBarHeight) / 2.0, kBarWidth, kBarHeight);
    p.setPen(Qt::NoPen);
    p.setBrush(token("color.canon.control"));
    p.drawRoundedRect(bar, 3, 3);
    const auto xFor = [&](float db) { return bar.left() + bar.width() * std::clamp(db, 0.0f, kMaxDb) / kMaxDb; };
    QRectF fill = bar;
    fill.setRight(bar.left() + bar.width() * m_smooth.value());
    p.setBrush(barColor());
    p.drawRoundedRect(fill, 3, 3);
    const double hold = xFor(peakHold());
    p.setPen(QPen(markerColor(), 2));
    p.drawLine(QPointF(hold, bar.top() - 1), QPointF(hold, bar.bottom() + 1));
    QFont f = font();
    f.setPixelSize(11);
    p.setFont(f);
    p.setPen(token("color.canon.inkSoft"));
    p.drawText(QRectF(bar.right() + 6, 0, width() - bar.right() - 6, height()), Qt::AlignLeft | Qt::AlignVCenter,
               readingText());
}

} // namespace AetherSDR
