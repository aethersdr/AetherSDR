#include "RangeSlider.h"

#include "TileGlass.h"

#include <QAccessible>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>

using AetherSDR::ThemeManager;
namespace tileglass = AetherSDR::tileglass;

RangeSlider::RangeSlider(int min, int max, int low, int high,
                         const QString& label, const QString& unit,
                         QWidget* parent)
    : QWidget(parent)
    , m_min(min), m_max(max)
    , m_low(std::clamp(low,  min, max))
    , m_high(std::clamp(high, min, max))
    , m_label(label)
    , m_unit(unit)
    , m_leftLabelW(label.isEmpty() ? kRightLabelW : 55)
{
    setMouseTracking(false);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName(label.isEmpty() ? tr("Range slider") : label);

    m_accessibilityTimer.setSingleShot(true);
    m_accessibilityTimer.setInterval(kAccessibilityAnnouncementIntervalMs);
    connect(&m_accessibilityTimer, &QTimer::timeout,
            this, &RangeSlider::publishAccessibleAnnouncement);
}

void RangeSlider::setLow(int v)
{
    setHandle(Handle::Low, v);
}

void RangeSlider::setHigh(int v)
{
    setHandle(Handle::High, v);
}

void RangeSlider::setMinimumGap(int gap)
{
    m_minimumGap = std::clamp(gap, 0, m_max - m_min);
    setHandle(Handle::Low, m_low);
}

void RangeSlider::moveHandle(Handle handle, int v)
{
    if (handle == Handle::Low) {
        if (m_minimumGap > 0) {
            m_low  = std::clamp(v, m_min, m_max - m_minimumGap);
            m_high = std::max(m_high, m_low + m_minimumGap);
        } else {
            m_low  = std::clamp(v, m_min, m_high);
        }
    } else if (handle == Handle::High) {
        if (m_minimumGap > 0) {
            m_high = std::clamp(v, m_min + m_minimumGap, m_max);
            m_low  = std::min(m_low, m_high - m_minimumGap);
        } else {
            m_high = std::clamp(v, m_low, m_max);
        }
    }
}

void RangeSlider::setHandle(Handle handle, int v)
{
    const int oldLow = m_low;
    const int oldHigh = m_high;
    moveHandle(handle, v);
    if (m_low == oldLow && m_high == oldHigh) return;
    update();
    if (m_low != oldLow && m_high != oldHigh) {
        scheduleAccessibleAnnouncement(
            tr("Low %1%2, high %3%2").arg(m_low).arg(m_unit).arg(m_high));
    } else if (m_low != oldLow) {
        scheduleAccessibleAnnouncement(tr("Low %1%2").arg(m_low).arg(m_unit));
    } else {
        scheduleAccessibleAnnouncement(tr("High %1%2").arg(m_high).arg(m_unit));
    }
    emit rangeChanged(m_low, m_high);
}

void RangeSlider::scheduleAccessibleAnnouncement(const QString& text)
{
    m_pendingAccessibleText = text;
    if (hasFocus() && QAccessible::isActive() && !m_accessibilityTimer.isActive()) {
        m_accessibilityTimer.start();
    }
}

void RangeSlider::announceAccessibleNow(const QString& text)
{
    // Handle-focus moves are discrete, user-triggered events, not high-rate
    // updaters. Cancel any pending value announcement and publish immediately,
    // then record it as the last published text so the debounce's dedup stays
    // coherent. Routing these through the timer instead lets a following arrow
    // key overwrite the pending text, silently dropping the focus move.
    m_accessibilityTimer.stop();
    m_pendingAccessibleText = text;
    if (!hasFocus() || !QAccessible::isActive()) {
        return;
    }
    m_lastAccessibleText = text;
    QAccessibleValueChangeEvent ev(this, text);
    QAccessible::updateAccessibility(&ev);
}

void RangeSlider::publishAccessibleAnnouncement()
{
    if (!hasFocus() || !QAccessible::isActive()) {
        return;
    }
    if (m_pendingAccessibleText == m_lastAccessibleText) {
        return;
    }
    m_lastAccessibleText = m_pendingAccessibleText;
    QAccessibleValueChangeEvent ev(this, m_pendingAccessibleText);
    QAccessible::updateAccessibility(&ev);
}

void RangeSlider::setRange(int min, int max)
{
    m_min  = min;
    m_max  = max;
    m_low  = std::clamp(m_low,  min, max);
    m_high = std::clamp(m_high, min, max);
    update();
}

// ── geometry helpers ────────────────────────────────────────────────────────

QRect RangeSlider::grooveRect() const
{
    int gy = (height() - kGrooveH) / 2;
    return QRect(m_leftLabelW, gy, width() - m_leftLabelW - kRightLabelW, kGrooveH);
}

int RangeSlider::valueToX(int val) const
{
    const QRect g = grooveRect();
    if (m_max == m_min) return g.left();
    return g.left() + (val - m_min) * g.width() / (m_max - m_min);
}

int RangeSlider::xToValue(int x) const
{
    const QRect g = grooveRect();
    if (g.width() <= 0) return m_min;
    return m_min + std::clamp(x - g.left(), 0, g.width())
                   * (m_max - m_min) / g.width();
}

QRect RangeSlider::handleRect(int val) const
{
    int cx = valueToX(val);
    int hy = (height() - kHandleH) / 2;
    return QRect(cx - kHandleW / 2, hy, kHandleW, kHandleH);
}

// ── painting ────────────────────────────────────────────────────────────────

void RangeSlider::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    const QRect g = grooveRect();
    const int   xLo = valueToX(m_low);
    const int   xHi = valueToX(m_high);

    // Groove background
    p.setPen(Qt::NoPen);
    const bool glass = tileglass::active(this);
    const QColor light = glass ? ThemeManager::instance().color(this, QStringLiteral("color.slider.foreground"))
                               : QColor(0x19, 0x76, 0xd2);   // Material blue 700
    const QColor prefixInk = tileglass::color(this, "muted", QColor(0x66, 0x66, 0x66));
    const QColor valueInk = tileglass::color(this, "inkSoft", QColor(0xaa, 0xaa, 0xaa));
    p.setBrush(glass ? ThemeManager::instance().color(this, QStringLiteral("color.slider.background"))
                     : QColor(0x33, 0x33, 0x33));
    p.drawRoundedRect(g, 2, 2);

    // Highlighted range
    QRect fill(xLo, g.top(), xHi - xLo, g.height());
    p.setBrush(light);
    p.drawRect(fill);

    // Handles — focused handle gets a white focus ring
    auto drawHandle = [&](int val, Handle h) {
        QRect hr = handleRect(val);
        p.setBrush(glass ? ThemeManager::instance().color(this, QStringLiteral("color.slider.handle"))
                         : QColor(0xcc, 0xcc, 0xcc));
        p.setPen(QPen(light, 1));
        p.drawRoundedRect(hr, glass ? hr.width() / 2.0 : 2.0, glass ? hr.width() / 2.0 : 2.0);
        if (hasFocus() && m_focused == h) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(0xff, 0xff, 0xff), 1, Qt::DotLine));
            const double ring = glass ? hr.width() / 2.0 + 2.0 : 3.0;
            p.drawRoundedRect(hr.adjusted(-2, -2, 2, 2), ring, ring);
        }
    };
    drawHandle(m_low,  Handle::Low);
    drawHandle(m_high, Handle::High);

    // Labels
    QFont f = font();
    f.setPixelSize(9);
    p.setFont(f);

    // Left: dim label prefix, bright value
    const QString loVal = QString::number(m_low) + m_unit;
    if (!m_label.isEmpty()) {
        // Draw the prefix in a dimmer color, value in normal color
        const QString prefix = m_label + " ";
        QFontMetrics fm(f);
        const int prefixW = fm.horizontalAdvance(prefix);
        const int totalW  = prefixW + fm.horizontalAdvance(loVal);
        const int startX  = m_leftLabelW - 2 - totalW;

        p.setPen(prefixInk);
        p.drawText(startX, 0, prefixW, height(),
                   Qt::AlignLeft | Qt::AlignVCenter, prefix);
        p.setPen(valueInk);
        p.drawText(startX + prefixW, 0, fm.horizontalAdvance(loVal) + 2, height(),
                   Qt::AlignLeft | Qt::AlignVCenter, loVal);
    } else {
        p.setPen(valueInk);
        p.drawText(QRect(0, 0, m_leftLabelW - 2, height()),
                   Qt::AlignRight | Qt::AlignVCenter, loVal);
    }

    // Right: value only
    const QString hiStr = QString::number(m_high) + m_unit;
    p.setPen(valueInk);
    p.drawText(QRect(width() - kRightLabelW + 2, 0, kRightLabelW - 2, height()),
               Qt::AlignLeft | Qt::AlignVCenter, hiStr);
}

// ── mouse ────────────────────────────────────────────────────────────────────

void RangeSlider::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) return;

    const int px = e->pos().x();
    const bool nearLow  = std::abs(px - valueToX(m_low))  <= kHandleW;
    const bool nearHigh = std::abs(px - valueToX(m_high)) <= kHandleW;

    if (nearLow && nearHigh) {
        m_dragging = (px <= valueToX(m_low)) ? Handle::Low : Handle::High;
    } else if (nearLow) {
        m_dragging = Handle::Low;
    } else if (nearHigh) {
        m_dragging = Handle::High;
    } else {
        int v = xToValue(px);
        m_dragging = (std::abs(v - m_low) <= std::abs(v - m_high))
                     ? Handle::Low : Handle::High;
    }
    m_focused = m_dragging;  // clicked handle becomes keyboard target
    setFocus();
    mouseMoveEvent(e);
}

// Intercept Tab/Backtab before Qt's focus framework consumes them.
// Toggle the focused handle when there is a sibling handle to move to;
// otherwise let the event propagate so focus can leave the widget normally.
bool RangeSlider::event(QEvent* e)
{
    if (e->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(e);
        if (ke->key() == Qt::Key_Tab && m_focused == Handle::Low) {
            m_focused = Handle::High;
            update();
            announceAccessibleNow(
                tr("High handle focused, %1%2").arg(m_high).arg(m_unit));
            return true;
        }
        if (ke->key() == Qt::Key_Backtab && m_focused == Handle::High) {
            m_focused = Handle::Low;
            update();
            announceAccessibleNow(
                tr("Low handle focused, %1%2").arg(m_low).arg(m_unit));
            return true;
        }
    }
    return QWidget::event(e);
}

void RangeSlider::keyPressEvent(QKeyEvent* e)
{
    // On first key press with no focused handle, default to Low
    if (m_focused == Handle::None)
        m_focused = Handle::Low;

    switch (e->key()) {
    case Qt::Key_Left:
    case Qt::Key_Down:
        if (m_focused == Handle::Low)
            setLow(m_low - 1);
        else
            setHigh(m_high - 1);
        e->accept();
        return;
    case Qt::Key_Right:
    case Qt::Key_Up:
        if (m_focused == Handle::Low)
            setLow(m_low + 1);
        else
            setHigh(m_high + 1);
        e->accept();
        return;
    default:
        QWidget::keyPressEvent(e);
    }
}

void RangeSlider::focusInEvent(QFocusEvent* e)
{
    if (m_focused == Handle::None)
        m_focused = Handle::Low;
    update();
    QWidget::focusInEvent(e);
}

void RangeSlider::focusOutEvent(QFocusEvent* e)
{
    // Values can move while unfocused with no announcement (the schedule and
    // publish gates both require focus). Forget the last published text so a
    // value that wandered away and back is not mistaken for "unchanged" and
    // silently swallowed by the dedup on the next focused change.
    m_accessibilityTimer.stop();
    m_lastAccessibleText.clear();
    update();
    QWidget::focusOutEvent(e);
}

void RangeSlider::mouseMoveEvent(QMouseEvent* e)
{
    if (m_dragging == Handle::None) return;
    moveHandle(m_dragging, xToValue(e->pos().x()));
    update();
    emit rangeChanged(m_low, m_high);
}

void RangeSlider::mouseReleaseEvent(QMouseEvent*)
{
    m_dragging = Handle::None;
}
