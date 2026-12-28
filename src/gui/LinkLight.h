#pragma once

#include "PeripheralConnectionSource.h"
#include "core/ThemeManager.h"

#include <QElapsedTimer>
#include <QPainter>
#include <QRadialGradient>
#include <QTimer>
#include <QWidget>

#include <algorithm>

namespace AetherSDR {

// The link indicator of the title bar's radio tabs: a dot that swells with
// each sign of life from the device and blinks while the link is lost.
namespace LinkDot {

constexpr int kDiameter = 7;
// Below the usual beat interval (~1 s), so the ticker rests between beats.
constexpr int kPulseDecayMs = 850;
constexpr int kPulseTickMs = 80;    // 12.5 Hz: smooth enough, cheap enough
constexpr int kAlarmBlinkMs = 500;

// `pulse` is 0 to 1. `hollow` is the blink's trough: a ring, so that the dot
// never disappears.
inline void paint(QPainter& p, const QRectF& dotRect, const QColor& dot, const QColor& glowBase,
                  qreal pulse, qreal glowRadius, bool hollow)
{
    p.setPen(Qt::NoPen);
    if (pulse > 0.0) {
        // Under the dot, so the dot itself never loses contrast.
        QRadialGradient glow(dotRect.center(), glowRadius);
        QColor inner = glowBase;
        inner.setAlphaF(0.45 * pulse);
        QColor outer = glowBase;
        outer.setAlphaF(0.0);
        glow.setColorAt(0.0, inner);
        glow.setColorAt(1.0, outer);
        p.setBrush(glow);
        p.drawEllipse(dotRect.center(), glowRadius, glowRadius);
    }
    if (hollow) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(dot, 1));
        p.drawEllipse(dotRect.adjusted(0.5, 0.5, -0.5, -0.5));
    } else {
        p.setBrush(dot);
        p.drawEllipse(dotRect);
    }
}

} // namespace LinkDot

// That indicator as a widget, for an applet's title bar: green for a direct
// link, yellow through the radio, red for none. The tooltip and the accessible
// name say the same in words.
class LinkLight : public QWidget {
public:
    using Source = PeripheralConnectionSource::Source;

    explicit LinkLight(QWidget* parent = nullptr) : QWidget(parent)
    {
        setObjectName(QStringLiteral("containerLinkLight"));
        setFixedSize(18, 18);
        m_pulseTimer.setInterval(LinkDot::kPulseTickMs);
        connect(&m_pulseTimer, &QTimer::timeout, this, [this]() {
            m_pulse = std::max(0.0, m_pulse - qreal(LinkDot::kPulseTickMs) / LinkDot::kPulseDecayMs);
            if (m_pulse <= 0.0) {
                m_pulseTimer.stop();
            }
            update();
        });
        m_alarmTimer.setInterval(LinkDot::kAlarmBlinkMs);
        connect(&m_alarmTimer, &QTimer::timeout, this, [this]() {
            m_hollow = !m_hollow;
            update();
        });
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() { update(); });
    }

    void setSource(Source source, const QString& name, const QString& description)
    {
        setAccessibleName(name);
        setAccessibleDescription(description);
        setToolTip(description);
        if (m_source != source) {
            m_source = source;
            m_pulse = 0.0;
            m_pulseTimer.stop();
            updateAlarm();
        }
    }
    Source source() const { return m_source; }

    // The device was heard over `source`. A device can answer many times a
    // second; the light swells about once.
    void beat(Source source)
    {
        constexpr int kMinBeatMs = 950;
        if (source != m_source || !m_blink || !isVisible()
            || (m_lastBeat.isValid() && m_lastBeat.elapsed() < kMinBeatMs)) {
            return;
        }
        m_lastBeat.start();
        m_pulse = 1.0;
        m_pulseTimer.start();
        update();
    }

    // Follows the "Blink Status Indicator" preference. Without it the light
    // still shows its colour.
    void setBlinkEnabled(bool on)
    {
        m_blink = on;
        if (!on) {
            m_pulse = 0.0;
            m_pulseTimer.stop();
        }
        updateAlarm();
    }

protected:
    void showEvent(QShowEvent* event) override
    {
        QWidget::showEvent(event);
        updateAlarm();
    }
    void hideEvent(QHideEvent* event) override
    {
        QWidget::hideEvent(event);
        updateAlarm();
    }
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor dot = ThemeManager::instance().color(this,
            m_source == Source::Radio     ? QStringLiteral("color.accent.warning")
            : m_source == Source::Offline ? QStringLiteral("color.accent.danger")
                                          : QStringLiteral("color.accent.success"));
        QRectF dotRect(0, 0, LinkDot::kDiameter, LinkDot::kDiameter);
        dotRect.moveCenter(QRectF(rect()).center());
        // Squared falloff: bright at the beat, then a long soft tail.
        LinkDot::paint(p, dotRect, dot, dot, m_pulse * m_pulse, width() / 2.0, m_hollow);
    }

private:
    void updateAlarm()
    {
        m_hollow = false;
        if (m_source == Source::Offline && m_blink && isVisible()) {
            m_alarmTimer.start();
        } else {
            m_alarmTimer.stop();
        }
        update();
    }

    Source m_source{Source::Offline};
    bool m_blink{true};
    bool m_hollow{false};
    qreal m_pulse{0.0};
    QTimer m_pulseTimer;
    QTimer m_alarmTimer;
    QElapsedTimer m_lastBeat;
};

} // namespace AetherSDR
