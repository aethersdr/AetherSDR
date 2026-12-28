#pragma once

#include "core/ThemeManager.h"

#include <QElapsedTimer>
#include <QLabel>
#include <QPainter>
#include <QRadialGradient>
#include <QTimer>

namespace AetherSDR {

// A small status dot for an applet's title bar, animated like the dot in the
// radio tab (RadioTabBar): its glow swells and decays with traffic on the link,
// and it blinks when the link is lost. The caller owns what the state means:
// the color token, the accessible text and the tooltip. A QLabel, so screen
// readers read it as text and presses fall through to the title bar's drag.
class LinkStatusLight : public QLabel {
public:
    explicit LinkStatusLight(QWidget* parent = nullptr)
        : QLabel(parent)
    {
        setFixedSize(kSize, kSize);
        // Not the title bar's own ground and bottom border.
        setStyleSheet(QStringLiteral("background: transparent; border: none;"));
        m_pulseTimer.setInterval(kPulseTickMs);
        connect(&m_pulseTimer, &QTimer::timeout, this, [this]() {
            m_pulse = qMax(0.0, m_pulse - qreal(kPulseTickMs) / kPulseDecayMs);
            if (m_pulse <= 0.0) {
                m_pulseTimer.stop();
            }
            update();
        });
        m_alarmTimer.setInterval(kAlarmBlinkMs);
        connect(&m_alarmTimer, &QTimer::timeout, this, [this]() {
            m_lit = !m_lit;
            update();
        });
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                this, qOverload<>(&QWidget::update));
    }

    // `alarm`: the link is lost, so blink instead of pulsing with traffic.
    void setStatus(const QString& colorToken, bool alarm)
    {
        if (m_colorToken == colorToken && m_alarm == alarm) {
            return;
        }
        m_colorToken = colorToken;
        m_alarm = alarm;
        m_pulse = 0.0;
        m_sincePulse.invalidate();
        updateTimers();
    }

    // Traffic arrived. Limited to one swell a second, the radio tab's rhythm,
    // so a fast poll still reads as a pulse.
    void pulse()
    {
        if (m_alarm || !m_blinkEnabled || !isVisible()
            || (m_sincePulse.isValid() && m_sincePulse.elapsed() < kMinPulseGapMs)) {
            return;
        }
        m_sincePulse.start();
        m_pulse = 1.0;
        m_pulseTimer.start();
        update();
    }

    // View > Blink Status Indicator. Off, the dot keeps its color and holds
    // steady, a lost link included.
    void setBlinkEnabled(bool on)
    {
        m_blinkEnabled = on;
        updateTimers();
    }

    QString colorToken() const { return m_colorToken; }
    bool isPulsing() const { return m_pulseTimer.isActive(); }
    bool isBlinking() const { return m_alarmTimer.isActive(); }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor color = ThemeManager::instance().color(this, m_colorToken);
        const QPointF center = QRectF(rect()).center();
        if (m_pulse > 0.0) {
            const qreal radius = kSize / 2.0;
            QRadialGradient glow(center, radius);
            QColor inner = color;
            inner.setAlphaF(kGlowAlpha * m_pulse * m_pulse);
            QColor outer = color;
            outer.setAlphaF(0.0);
            glow.setColorAt(0.0, inner);
            glow.setColorAt(kDotDiameter / kSize, inner);
            glow.setColorAt(1.0, outer);
            p.setPen(Qt::NoPen);
            p.setBrush(glow);
            p.drawEllipse(center, radius, radius);
        }
        const qreal r = kDotDiameter / 2.0;
        if (m_lit) {
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawEllipse(center, r, r);
        } else {
            // A hollow ring, so the dot never disappears.
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(color, 1));
            p.drawEllipse(center, r - 0.5, r - 0.5);
        }
    }

    void showEvent(QShowEvent* event) override
    {
        QLabel::showEvent(event);
        updateTimers();
    }

    void hideEvent(QHideEvent* event) override
    {
        QLabel::hideEvent(event);
        updateTimers();
    }

private:
    static constexpr int   kSize = 17;            // the title bar inside its border
    static constexpr qreal kDotDiameter = 7.0;
    static constexpr qreal kGlowAlpha = 0.75;
    static constexpr int   kPulseDecayMs = 850;
    static constexpr int   kPulseTickMs = 80;
    static constexpr int   kMinPulseGapMs = 950;
    static constexpr int   kAlarmBlinkMs = 500;

    // Hidden or steady, the light runs no timer.
    void updateTimers()
    {
        m_lit = true;
        const bool animate = m_blinkEnabled && isVisible();
        if (!animate || m_alarm) {
            m_pulse = 0.0;
            m_pulseTimer.stop();
        }
        if (animate && m_alarm) {
            m_alarmTimer.start();
        } else {
            m_alarmTimer.stop();
        }
        update();
    }

    QString       m_colorToken{QStringLiteral("color.titlebar.applet.link.offline")};
    QTimer        m_pulseTimer;
    QTimer        m_alarmTimer;
    QElapsedTimer m_sincePulse;
    qreal         m_pulse{0.0};
    bool          m_alarm{false};
    bool          m_lit{true};
    bool          m_blinkEnabled{true};
};

} // namespace AetherSDR
