#pragma once

#include "TileGlass.h"
#include "DragValuePopup.h"
#include "MeterExtremes.h"
#include "MeterSmoother.h"

#include <QAccessible>
#include <QAccessibleWidget>
#include <QColor>
#include <QCursor>
#include <QEnterEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPoint>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionFocusRect>
#include <QWidget>
#include <QWheelEvent>
#include <QTimer>
#include <QElapsedTimer>
#include <QVector>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>

namespace AetherSDR {

// ── HGauge: reusable horizontal bar gauge ─────────────────────────────────────
//
// Draws a horizontal bar with:
//  - Dark background
//  - Filled portion (cyan below redStart, red above)
//  - Tick labels along the top
//  - Label text centred in the bar

class HGauge : public QWidget {
public:
    struct Tick { float value; QString label; };

    HGauge(float min, float max, float redStart,
           const QString& label, const QString& unit,
           const QVector<Tick>& ticks, QWidget* parent = nullptr,
           float yellowStart = std::numeric_limits<float>::quiet_NaN())
        : QWidget(parent)
        , m_min(min), m_max(max), m_redStart(redStart)
        , m_yellowStart(std::isnan(yellowStart) ? redStart : yellowStart)
        , m_label(label), m_unit(unit), m_ticks(ticks)
    {
        setFixedHeight(24);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        installAccessibleFactory();
        setFocusPolicy(Qt::TabFocus);

        m_accessibilityTimer.setSingleShot(true);
        m_accessibilityTimer.setInterval(kAccessibilityAnnouncementIntervalMs);
        connect(&m_accessibilityTimer, &QTimer::timeout, this, [this]() {
            if (!hasFocus() || !QAccessible::isActive()) {
                return;
            }
            const QString value = accessibleValueText();
            if (value == m_lastAccessibleValue) {
                return;
            }
            m_lastAccessibleValue = value;
            QAccessibleValueChangeEvent event(this, value);
            QAccessible::updateAccessibility(&event);
        });

        applyExtremesScale();
        m_smooth.setTarget(fractionFor(m_value));
        m_smooth.snapToTarget();
        m_animTimer.setTimerType(Qt::PreciseTimer);
        m_animTimer.setInterval(kMeterSmootherIntervalMs);
        connect(&m_animTimer, &QTimer::timeout, this, [this]() {
            const qint64 dt = m_animElapsed.restart();
            const bool barMoving = m_smooth.tick(dt);
            // The extremes engine keeps ticking after the bar settles: a
            // window sample can expire and slide the marker with the needle
            // already at rest.
            bool markerMoving = false;
            if (m_peakSource != PeakSource::Disabled) {
                m_nowMs += dt;
                // The PAINTED needle, not the raw target: the engine clamps
                // the marker to sit at or above the needle, so handing it the
                // unsmoothed value would drag the marker straight to the new
                // reading and there would be no glide to see.
                const double needleUnits =
                    double(m_min) + double(m_smooth.value())
                                        * (double(m_max) - double(m_min));
                markerMoving = m_extremes.tick(
                    m_nowMs, dt, needleUnits,
                    [this](double raw) {
                        return double(qBound(m_min, float(raw), m_max));
                    });
                // Publish the marker every tick, including after the window
                // has emptied: that is exactly when it is gliding back down to
                // the floor, and freezing the published value there would
                // strand the marker at the last peak forever.
                m_peakValue = static_cast<float>(m_extremes.maxPosUnits());
                m_peakEnabled =
                    m_extremes.hasData()
                    || m_peakValue > float(needleUnits) + kMarkerCollapseEps;
            }
            // m_nowMs only advances in here, so the sliding window can only
            // expire while the timer runs. tick() reports true whenever a
            // marker is mid-slew or still standing off the needle — which is
            // exactly the state in which pruning still has work to do — so its
            // return value alone is a sufficient keep-alive.
            if (!barMoving && !markerMoving)
                m_animTimer.stop();
            // Republish so gaugeFraction tracks the bar through the sweep, not
            // just at the setValue/setRange call that started it — otherwise
            // the one property that reports DRAWN state would itself go stale
            // mid-animation, which is the defect class it exists to expose.
            // No-op unless AETHER_AUTOMATION is set.
            publishAutomationState();
            update();
        });

        // Recovery watchdog for a dropped leaveEvent — see syncHoverWatchdog().
        // Runs only while the pointer is physically over the bar, so it costs
        // nothing except during a real hover, and never fires for an injected
        // one.
        m_hoverWatchdog.setInterval(kHoverWatchdogMs);
        connect(&m_hoverWatchdog, &QTimer::timeout,
                this, [this]() { onHoverWatchdogTick(); });

        publishAutomationState();
    }

    ~HGauge() override {
        // Drop the app-wide "badge on screen" claim so it can't dangle at a
        // destroyed gauge (see activeHoverGauge()).
        if (activeHoverGauge() == this)
            activeHoverGauge() = nullptr;
    }

    void setUnit(const QString& unit) {
        if (m_unit == unit) return;
        m_unit = unit;
        publishAutomationState();
        update();
        scheduleAccessibleUpdate();
    }

    const QString& label() const { return m_label; }

    void setLabel(const QString& label) {
        if (m_label == label) return;
        m_label = label;
        publishAutomationState();
        update();
    }

    // Opt into a sliding-window marker driven by the values passed to
    // setValue(). Ordinary gauges remain marker-free; only readings for which
    // an extremum is meaningful (forward power today) enable this mode.
    void setWindowPeakEnabled(bool enabled) {
        selectPeakSource(enabled ? PeakSource::Window : PeakSource::Disabled,
                         enabled);
        publishAutomationState();
        update();
    }

    // Feed a separate raw sample into the sliding window without changing the
    // bar. TxApplet uses this because its bar receives a smoothed reading while
    // txPeakChanged carries the raw FWDPWR sample from which PEP is derived.
    void recordWindowPeakSample(float v) {
        selectPeakSource(PeakSource::Window, false);
        m_extremes.record(double(qBound(m_min, v, m_max)), m_nowMs);
        m_peakEnabled = true;
        armPeakTimer();
    }

    // Drive the peak marker from a separately measured peak (TGXL `peak`)
    // instead of this gauge's own sliding window. The marker then tracks that
    // value at SmartMTR's fast peak slew. Switching source resets the old
    // window so record() and external-peak mode can never coexist.
    void setExternalPeak(float v) {
        selectPeakSource(PeakSource::External, false);
        m_extremes.setExternalPeak(double(qBound(m_min, v, m_max)));
        m_peakEnabled = true;
        armPeakTimer();
    }

    float value() const { return m_value; }

    // Nonlinear or clipped bars use display coordinates. Expose the actual
    // reading as text without advertising the bar's range as a measurement.
    void setAccessibleReadout(const QString& reading) {
        if (m_accessibleReadout != reading) {
            m_accessibleReadout = reading;
            scheduleAccessibleUpdate();
        }
    }
    // Drawn [0,1] fill after ballistics; can differ from value() (see
    // setRange). A setReversed() gauge paints 1.0f - filledFraction().
    float filledFraction() const { return m_smooth.value(); }
    // The peak-hold marker. peakHeld() is separate from the value because
    // "no peak" and "peak at 0" are different states and the tick is absent
    // in only one of them.
    float peakValue() const { return m_peakValue; }
    bool  peakHeld()  const { return m_peakEnabled; }

    void setValue(float v) {
        if (qFuzzyCompare(m_value, v)) return;
        m_value = v;
        if (m_peakSource == PeakSource::Window && m_recordGaugeValuesForPeak) {
            m_extremes.record(double(v), m_nowMs);
        }
        m_smooth.setTarget(fractionFor(v));
        if (!m_smooth.needsAnimation() && !m_peakEnabled) {
            if (m_animTimer.isActive()) m_animTimer.stop();
            update();
        } else if (!m_animTimer.isActive()) {
            m_animElapsed.restart();
            m_animTimer.start();
        }
        publishAutomationState();
        refreshHoverPopup();
        scheduleAccessibleUpdate();
    }

    void setValueImmediate(float v) {
        if (m_animTimer.isActive()) m_animTimer.stop();
        m_value = v;
        m_smooth.setTarget(fractionFor(v));
        m_smooth.snapToTarget();
        publishAutomationState();
        update();
        refreshHoverPopup();
        scheduleAccessibleUpdate();
    }

    void setPeakValue(float v) {
        // Legacy/manual callers own the marker value directly. In particular,
        // PhoneCwApplet supplies the radio's MICPEAK immediately after
        // setValue(); a window tick must not overwrite that measurement.
        selectPeakSource(PeakSource::Disabled, false);
        if (qFuzzyCompare(m_peakValue, v)) return;
        m_peakValue = v;
        m_peakEnabled = true;
        publishAutomationState();
        update();
    }

    void clearPeak() {
        // Park: drop the window too, or the engine keeps sliding a marker
        // for a gauge the caller has just said has nothing to show.
        m_extremes.reset();
        m_peakValue = static_cast<float>(m_extremes.floorPos());
        if (!m_peakEnabled) return;
        m_peakEnabled = false;
        publishAutomationState();
        update();
    }

    void setReversed(bool rev) {
        if (m_reversed == rev) return;
        m_reversed = rev;

        // In reversed gauges, visible fill increases as the normalized target
        // decreases. Swap the current time constants so custom ballistics are
        // preserved while increasing fill still uses attack and falling fill
        // still uses release.
        MeterSmoother::Ballistics ballistics = m_smooth.ballistics();
        std::swap(ballistics.attackSeconds, ballistics.releaseSeconds);
        m_smooth.setBallistics(ballistics);
        m_extremes.setReversed(rev);
        m_extremes.reset();
        m_peakValue = static_cast<float>(m_extremes.floorPos());
        m_peakEnabled = false;
        update();
    }
    // Anchor the fill bar to the right edge instead of the left.  Unlike
    // setReversed (which also inverts the value mapping for compression-
    // style gauges), this just mirrors the fill direction — min still
    // means empty, max still means full, but the bar grows leftward from
    // the right edge.  Used for the ALC gauge so the bar tracks the scale
    // in the natural direction.
    void setFillFromRight(bool on) { m_fillFromRight = on; update(); }

    // Colour of the middle (caution) zone and its tick labels; default olive.
    void setCautionColor(const QColor& color) {
        m_cautionColor = color;
        update();
    }

    void setExtraZone(float start, const QColor& color) {
        m_extraZoneStart = start;
        m_extraZoneColor = color;
        update();
    }

    void setPeakAtEdgesEnabled(bool enabled) {
        m_peakAtEdges = enabled;
        update();
    }

    // Optional scale strokes: labeled ticks are major, empty labels are minor.
    // An invalid colour preserves the label-only scale used by other applets.
    void setTickMarkColor(const QColor& color) {
        m_tickMarkColor = color;
        update();
    }

    // Scale the gauge's internal metrics — the tick strip above the bar and
    // both font sizes — so a gauge given more height grows its lettering
    // instead of just a taller bar. Opt-in, defaulting to 1.0, which
    // reproduces the original fixed metrics exactly: every other applet's
    // gauges are unaffected.
    void setMetricScale(qreal scale) {
        const qreal clamped = qBound(0.5, scale, 4.0);
        if (qFuzzyCompare(m_metricScale, clamped)) return;
        m_metricScale = clamped;
        update();
    }

    void setTickLabelCollisionAvoidanceEnabled(bool enabled) {
        if (m_avoidTickLabelCollisions == enabled) {
            return;
        }
        m_avoidTickLabelCollisions = enabled;
        update();
    }

    void setBallistics(const MeterSmoother::Ballistics& b) {
        m_smooth.setBallistics(b);
    }

    void setRange(float min, float max, float redStart,
                  const QVector<Tick>& ticks, float yellowStart = std::numeric_limits<float>::quiet_NaN()) {
        m_min = min; m_max = max; m_redStart = redStart;
        applyExtremesScale();
        m_yellowStart = std::isnan(yellowStart) ? redStart : yellowStart;
        m_ticks = ticks;
        // Snap the fill to the CURRENT value on the new axis: setValue() skips
        // unchanged values, so a steady carrier across an amp auto-range (ACOM,
        // SPE LOW/MID/HIGH) would keep the old fraction. Not animated, since
        // the signal did not change. Assumes m_value is already in the new
        // units; a unit change (°C/°F) must also call setValueImmediate.
        m_smooth.setTarget(fractionFor(m_value));
        m_smooth.snapToTarget();
        // Belt-and-braces: the smoother is at target, so the animation
        // callback would stop the timer on its own next tick. Stopping here
        // just saves that tick and its repaint — no case depends on it.
        if (m_animTimer.isActive()) m_animTimer.stop();
        publishAutomationState();
        update();
    }

    // Move only the yellow/red zone starts on an unchanged axis. Unlike
    // setRange() this leaves the smoother alone, so a caller that tracks the
    // zones to a live reading (RF-KIT's SWR zones follow forward power) does
    // not snap the bar several times a second.
    void setZones(float redStart, float yellowStart) {
        if (redStart == m_redStart && yellowStart == m_yellowStart) return;
        m_redStart = redStart;
        m_yellowStart = yellowStart;
        publishAutomationState();
        update();
    }

    // Opt-in hover popup showing the numeric value, reusing the DragValuePopup
    // badge; lingers briefly after leave (#3936). Only one badge app-wide:
    // showHoverPopup() closes the previous gauge's badge, since each gauge owns
    // its own popup (a shared static QWidget would outlive QApplication).
    using HoverValueFormatter = std::function<QString(float)>;

    // How long a badge can outlive a dropped physical leaveEvent before the
    // watchdog notices the pointer is gone (see syncHoverWatchdog). Worst case
    // on screen is this plus kHoverLingerMs. Public because the regression test
    // has to wait it out, and a second copy of the number would drift.
    static constexpr int kHoverWatchdogMs = 250;

    void setHoverValueFormatter(HoverValueFormatter formatter) {
        m_hoverFormatter = std::move(formatter);
    }

    void setHoverValuePopupEnabled(bool enabled) {
        m_hoverPopupEnabled = enabled;
        setMouseTracking(enabled);
        if (!enabled) {
            m_hovered = false;
            m_hoverWatchdog.stop();
            hideHoverPopupNow();
        }
    }

protected:
    static constexpr qreal kUnavailableOpacity = 0.4;

    void focusInEvent(QFocusEvent* event) override {
        QWidget::focusInEvent(event);
        update();
    }

    void focusOutEvent(QFocusEvent* event) override {
        m_accessibilityTimer.stop();
        m_lastAccessibleValue.clear();
        QWidget::focusOutEvent(event);
        update();
    }

    void changeEvent(QEvent* ev) override {
        QWidget::changeEvent(ev);
        if (ev->type() == QEvent::EnabledChange
            || ev->type() == QEvent::PaletteChange
            || ev->type() == QEvent::StyleChange) {
            update();
        }
    }

    void enterEvent(QEnterEvent* ev) override {
        QWidget::enterEvent(ev);
        m_hovered = true;
        m_lastHoverGlobal = ev->globalPosition().toPoint();
        syncHoverWatchdog();
        showHoverPopup(m_lastHoverGlobal);
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        QWidget::mouseMoveEvent(ev);
        m_lastHoverGlobal = ev->globalPosition().toPoint();
        // A no-button move that lands inside the bar means the pointer is over
        // it, whether or not the enterEvent arrived — so a dropped enter can't
        // suppress the readout for as long as the pointer sits there. The rect
        // test keeps this true even if a future subclass grabs the mouse (a
        // grab delivers moves from outside the widget too).
        if (ev->buttons() == Qt::NoButton
            && rect().contains(ev->position().toPoint()))
            m_hovered = true;
        syncHoverWatchdog();
        if (m_hovered)
            showHoverPopup(m_lastHoverGlobal);
    }

    void leaveEvent(QEvent* ev) override {
        QWidget::leaveEvent(ev);
        m_hovered = false;
        m_hoverWatchdog.stop();
        beginHoverLinger();
    }

    void hideEvent(QHideEvent* ev) override {
        QWidget::hideEvent(ev);
        // Qt does not guarantee a leaveEvent when the gauge is hidden or
        // reparented while the pointer is still over it (tab switch, applet
        // float/dock, window minimize). The popup is a top-level Qt::ToolTip
        // window, so without this it could linger orphaned on screen — close
        // it immediately and clear the hover state so it can't reappear stale
        // when the gauge is shown again.
        m_hovered = false;
        m_hoverWatchdog.stop();
        hideHoverPopupNow();
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        // A disabled gauge (radio lacks the reading) is drawn dimmed, not hidden.
        if (!isEnabled()) {
            p.setOpacity(kUnavailableOpacity);
        }

        const int w = width();
        const int h = height();
        const int barY = qRound(12 * m_metricScale);
        const int barH = h - barY - 2;
        const int barX = 0;
        const int barW = w;

        // Background
        const bool glass = AetherSDR::tileglass::drawWell(p, this, QRectF(barX, barY, barW, barH), 3.0);
        if (!glass) {
            p.fillRect(barX, barY, barW, barH, QColor(0x0a, 0x0a, 0x18));
            p.setPen(QColor(0x20, 0x30, 0x40));
            p.drawRect(barX, barY, barW - 1, barH - 1);
        }
        const auto bar = [glass, barY, barH](const QColor& color) {
            return glass ? AetherSDR::tileglass::barBrush(color, QRectF(0, barY, 1, barH)) : QBrush(color);
        };

        // Filled portion (animated)
        int fillW = static_cast<int>(m_smooth.value() * barW);

        if (m_reversed) {
            // Reversed: bar fills from right to left, single color.
            // frac=1 (max) means empty, frac=0 (min) means full bar.
            int revFillW = barW - fillW;
            if (revFillW > 0)
                p.fillRect(barX + fillW + 1, barY + 1, revFillW - 2, barH - 2, bar(QColor(0xff, 0x44, 0x44)));
        } else if (m_fillFromRight) {
            // Mirrored fill — same min=empty/max=full mapping as the
            // normal mode, but the bar grows from the right edge inward.
            // Single color (red); zone-based tinting doesn't translate
            // cleanly to this orientation.
            if (fillW > 0)
                p.fillRect(barX + barW - fillW + 1, barY + 1, fillW - 2, barH - 2,
                           bar(QColor(0xcc, 0x33, 0x33)));
        } else {
            // Normal: three zones cyan → yellow → red
            int yellowX = static_cast<int>(((m_yellowStart - m_min) / (m_max - m_min)) * barW);
            int redX = static_cast<int>(((m_redStart - m_min) / (m_max - m_min)) * barW);

            if (fillW > 0) {
                // Green portion (below yellow zone)
                int greenW = qMin(fillW, yellowX);
                if (greenW > 0)
                    p.fillRect(barX + 1, barY + 1, greenW, barH - 2, bar(QColor(0x1a, 0x90, 0x30)));

                // Dirty yellow portion (between yellow and red zones)
                if (fillW > yellowX && yellowX < redX) {
                    int yw = qMin(fillW, redX) - yellowX;
                    if (yw > 0)
                        p.fillRect(barX + yellowX + 1, barY + 1, yw, barH - 2, bar(m_cautionColor));
                }

                if (m_extraZoneColor.isValid()) {
                    int extraX = static_cast<int>(((m_extraZoneStart - m_min) / (m_max - m_min)) * barW);
                    int extraW = qMin(fillW, redX) - extraX;
                    if (extraW > 0) {
                        p.fillRect(barX + extraX + 1, barY + 1, extraW, barH - 2, bar(m_extraZoneColor));
                    }
                }

                // Red portion (above red zone)
                if (fillW > redX) {
                    int rw = fillW - redX;
                    p.fillRect(barX + redX + 1, barY + 1, rw, barH - 2, bar(QColor(0xcc, 0x33, 0x33)));
                }
            }
        }

        // Peak-hold marker (thin white vertical line)
        if (m_peakEnabled) {
            float peakFrac = qBound(0.0f, (m_peakValue - m_min) / (m_max - m_min), 1.0f);
            int peakX = barX + static_cast<int>(peakFrac * barW);
            // Two pixels, not one: a single hairline is easy to lose against
            // the bar's own gradient, especially while it is decaying.
            // Reversed mode reads the peak as the lowest value (most
            // compression) but draws the same marker.
            if (m_peakAtEdges && m_peakValue > m_min) {
                peakX = qBound(barX + 1, peakX, barX + barW - 2);
            }
            if (peakX > barX && peakX < barX + barW - 1) {
                p.setPen(QPen(AetherSDR::tileglass::glyph(this, QColor(0xff, 0xff, 0xff)), kPeakMarkerW));
                p.drawLine(peakX, barY + 1, peakX, barY + barH - 2);
            }
        }

        // Tick labels along the top
        QFont tickFont = font();
        tickFont.setPixelSize(qMax(6, qRound(9 * m_metricScale)));
        p.setFont(tickFont);
        const QFontMetrics fm(tickFont);
        auto labelLeft = [&](const Tick& tick) {
            const int tx = barX + static_cast<int>((tick.value - m_min) / (m_max - m_min) * barW);
            const int tw = fm.horizontalAdvance(tick.label);
            return qBound(2, tx - tw / 2, w - tw - 4);
        };
        int lastLabel = m_ticks.size() - 1;
        while (lastLabel >= 0 && m_ticks[lastLabel].label.isEmpty()) {
            --lastLabel;
        }
        const int lastLeft = lastLabel >= 0 ? labelLeft(m_ticks[lastLabel]) : w;
        int previousRight = -2;
        const QColor normalTickColor =
            palette().color(QPalette::Active, QPalette::WindowText);
        for (int i = 0; i < m_ticks.size(); ++i) {
            const auto& tick = m_ticks[i];
            float tf = (tick.value - m_min) / (m_max - m_min);
            int tx = barX + static_cast<int>(tf * barW);
            QColor tickColor = (tick.value >= m_redStart) ? AetherSDR::tileglass::signal(this, QColor(0xcc, 0x33, 0x33), 4.5)
                             : (tick.value >= m_yellowStart) ? AetherSDR::tileglass::signal(this, m_cautionColor, 4.5)
                             : normalTickColor;
            p.setPen(tickColor);
            const int tw = fm.horizontalAdvance(tick.label);
            const int lx = labelLeft(tick);
            // Reserve the final label first, then fit intermediate labels from left to right.
            if (!tick.label.isEmpty()
                    && (!m_avoidTickLabelCollisions || i == lastLabel
                        || (lx >= previousRight + 2 && lx + tw + 2 <= lastLeft))) {
                p.drawText(lx, qRound(10 * m_metricScale), tick.label);
                previousRight = lx + tw;
            }
            if (m_tickMarkColor.isValid()) {
                const int length = qMax(2, qRound((tick.label.isEmpty() ? 3 : 7) * m_metricScale));
                const int x = qBound(barX + 1, tx, barX + barW - 2);
                p.setPen(m_tickMarkColor);
                p.drawLine(x, barY + 1, x, qMin(barY + length, barY + barH - 2));
            }
        }

        // Label in center of bar
        QFont lblFont = font();
        lblFont.setPixelSize(qMax(6, qRound(10 * m_metricScale)));
        lblFont.setBold(true);
        p.setFont(lblFont);
        p.setPen(AetherSDR::tileglass::glyph(this, QColor(0xff, 0xff, 0xff)));
        const QFontMetrics lfm(lblFont);
        int labelW = lfm.horizontalAdvance(m_label);
        p.drawText((w - labelW) / 2, barY + barH / 2 + lfm.ascent() / 2 - 1, m_label);

        if (hasFocus()) {
            QStyleOptionFocusRect option;
            option.initFrom(this);
            option.rect = rect().adjusted(1, 1, -1, -1);
            style()->drawPrimitive(QStyle::PE_FrameFocusRect, &option, &p, this);
        }
    }

private:
    friend class HGaugeAccessible;
    static void installAccessibleFactory();

    QString accessibleValueText() const {
        if (!isEnabled() || !std::isfinite(m_value)) {
            return tr("Unavailable");
        }
        if (!m_accessibleReadout.isEmpty()) {
            return m_accessibleReadout;
        }
        return hoverValueText(m_unit.isEmpty() ? 2 : 1);
    }

    void scheduleAccessibleUpdate() {
        if (hasFocus() && QAccessible::isActive() && !m_accessibilityTimer.isActive()) {
            m_accessibilityTimer.start();
        }
    }

    enum class PeakSource {
        Disabled,
        Window,
        External,
    };

    void selectPeakSource(PeakSource source, bool recordGaugeValues) {
        const bool recordValues = source == PeakSource::Window && recordGaugeValues;
        if (m_peakSource == source
            && m_recordGaugeValuesForPeak == recordValues) {
            return;
        }
        m_extremes.reset();
        m_peakSource = source;
        m_recordGaugeValuesForPeak = recordValues;
        m_peakValue = static_cast<float>(m_extremes.floorPos());
        m_peakEnabled = false;
    }

    void armPeakTimer() {
        if (!m_animTimer.isActive()) {
            m_animElapsed.restart();
            m_animTimer.start();
        }
    }

    // SmartMTR slews its markers at a constant 60 UNITS/s over a 220-UNIT bar
    // -- a marker crosses the full scale in ~3.7 s, deliberately lazy against
    // the bar's attack. Expressed as a fraction of span so every gauge range
    // takes the same ~3.7 s, which is what makes them feel alike.
    void applyExtremesScale() {
        MeterExtremes::Tuning t;
        t.windowSeconds   = SmartMtrExtremes::kWindowMediumSec;
        t.scaleMin        = m_min;
        t.scaleMax        = m_max;
        const double span = double(m_max) - double(m_min);
        t.slewUnitsPerSec = span > 0.0 ? span / kMarkerCrossSeconds : 1.0;
        m_extremes.setTuning(t);
    }
    // Below this (in gauge units) the marker has effectively collapsed onto
    // the needle and stops being drawn as a separate peak.
    static constexpr float kMarkerCollapseEps = 0.001f;
    static constexpr double kMarkerCrossSeconds =
        (SmartMtrUnits::kScaleMax - SmartMtrUnits::kScaleMin)
        / SmartMtrExtremes::kSlewUnitsPerSec;
    // Map a physical value onto the normalised [0,1] axis fraction the
    // smoother and paintEvent work in. Every site that moves the fill must
    // agree on this — the constructor, setValue, setValueImmediate and
    // setRange. setRange's re-map exists because for a long time it was the
    // one site that didn't, so keep the arithmetic in exactly one place.
    float fractionFor(float v) const {
        return qBound(0.0f, (v - m_min) / (m_max - m_min), 1.0f);
    }

    // ── Automation-bridge introspection ───────────────────────────────────
    // HGauge is custom-painted and has no Q_OBJECT, so its label/value/scale
    // are invisible to the automation bridge's dumpTree. Mirror the state into
    // dynamic properties whenever it changes; the bridge reads them generically
    // via the meta-object (the same decoupled pattern SpectrumWidget uses for
    // noiseFloorDbm), so the °C/°F toggle and live overlay values become
    // numerically assertable without pixel-reading. Gated on AETHER_AUTOMATION
    // so production paints carry zero extra cost. (#3886 test support)
    void publishAutomationState() {
        static const bool kAutomation = qEnvironmentVariableIsSet("AETHER_AUTOMATION");
        if (!kAutomation) return;
        setProperty("gaugeLabel", m_label);
        setProperty("gaugeUnit", m_unit);
        setProperty("gaugeValue", m_value);
        // The DERIVED state — see filledFraction(). Every property above and
        // below reads correct while the bar paints something else, so without
        // this a bridge assertion reports a healthy gauge at the exact moment
        // it is misreading by hundreds of watts. (#3845)
        setProperty("gaugeFraction", m_smooth.value());
        setProperty("gaugeMin", m_min);
        setProperty("gaugeMax", m_max);
        setProperty("gaugeRedStart", m_redStart);
        setProperty("gaugeYellowStart", m_yellowStart);
        QStringList tickLabels;
        tickLabels.reserve(m_ticks.size());
        for (const auto& t : m_ticks)
            tickLabels << t.label;
        setProperty("gaugeTicks", tickLabels.join(QLatin1Char(',')));
        // The peak-hold marker. Published because it is the one part of a
        // power meter a driver cannot infer: gaugeValue is the instant, and
        // on a speech envelope the instant is mostly silence -- the tick is
        // what the operator actually reads a PEP off. Enabled is separate
        // from the value because "no peak held" and "peak held at 0" are
        // different states and the tick is absent in only one of them.
        setProperty("gaugePeak", m_peakValue);
        setProperty("gaugePeakEnabled", m_peakEnabled);
    }

    QString hoverValueText(int precision = 1) const {
        if (m_hoverFormatter)
            return m_hoverFormatter(m_value);
        QString text = QString::number(m_value, 'f', precision);
        if (!m_unit.isEmpty())
            text += QLatin1Char(' ') + m_unit;
        return text;
    }

    // The one gauge whose badge is currently claimed to be on screen, app-wide.
    // A raw non-owning pointer rather than a shared popup widget: DragValuePopup
    // is a top-level QWidget, and a function-local static one would be destroyed
    // after QApplication. Cleared by hideHoverPopupNow() and by ~HGauge.
    static HGauge*& activeHoverGauge() {
        static HGauge* gauge = nullptr;
        return gauge;
    }

    // Close this gauge's badge immediately and release the app-wide claim.
    // Reached cross-instance from another gauge's showHoverPopup() (same class,
    // so the private access holds) as well as from this gauge's own teardown
    // paths.
    void hideHoverPopupNow() {
        if (m_hoverPopup)
            m_hoverPopup->hideNow();
        if (activeHoverGauge() == this)
            activeHoverGauge() = nullptr;
    }

    void beginHoverLinger() {
        if (m_hoverPopup)
            m_hoverPopup->linger(kHoverLingerMs);
        // The claim is deliberately NOT released here. The badge is still on
        // screen for kHoverLingerMs, so it must stay findable — that is exactly
        // the window in which the next gauge needs to close it.
    }

    // Re-drive the badge from a value change: while hovered, the readout has to
    // track the meter. Recovery from a dropped leaveEvent is NOT done here —
    // see syncHoverWatchdog().
    void refreshHoverPopup() {
        if (m_hovered)
            showHoverPopup(m_lastHoverGlobal);
    }

    // Is the physical pointer over this bar right now? Independent of the
    // enter/leave stream, which is exactly what makes it useful as a recovery
    // check — and exactly what makes it wrong as a gate on the hover itself
    // (see syncHoverWatchdog).
    bool pointerPhysicallyInside() const {
        return isVisible() && rect().contains(mapFromGlobal(QCursor::pos()));
    }

    // Arm the recovery watchdog only while the physical cursor is over the bar.
    // Qt may drop leaveEvent, and a stuck m_hovered keeps cancelling the hide
    // timer; a timer (not setValue(), which skips unchanged readings) recovers.
    // Gating on the real cursor keeps bridge `hover <target>` working: it
    // injects events without moving the cursor, so the badge holds until
    // `hover <target> leave`.
    void syncHoverWatchdog() {
        // Already armed and still hovered: the next tick re-validates within
        // kHoverWatchdogMs, so asking again in between learns nothing. Worth
        // short-circuiting because pointerPhysicallyInside() goes through
        // QCursor::pos(), which on XCB is a synchronous round-trip to the
        // display server — and mouseMoveEvent lands here on every single move
        // while the pointer is over the bar.
        if (m_hovered && m_hoverWatchdog.isActive())
            return;
        if (m_hovered && pointerPhysicallyInside()) {
            m_hoverWatchdog.start();
        } else if (!m_hovered) {
            m_hoverWatchdog.stop();
        }
        // m_hovered && !inside: an injected hover — deliberately left alone.
    }

    void onHoverWatchdogTick() {
        if (pointerPhysicallyInside())
            return;   // still there; keep watching
        m_hoverWatchdog.stop();
        m_hovered = false;
        beginHoverLinger();
    }

    void showHoverPopup(const QPoint& globalAnchor) {
        if (!m_hoverPopupEnabled)
            return;
        // Hand the badge over: close whichever gauge is currently showing one
        // before raising ours, so a traverse across adjacent meters can never
        // leave the previous gauge's badge lingering alongside this one.
        HGauge*& active = activeHoverGauge();
        if (active && active != this)
            active->hideHoverPopupNow();
        active = this;
        if (!m_hoverPopup)
            m_hoverPopup = new AetherSDR::DragValuePopup(this);
        // setValue() fires at ballistics-animation rate while hovered, but the
        // badge text and anchor are usually identical frame-to-frame. showValue()
        // re-runs adjustSize()/resize()/move()/raise() every call, so skip it
        // when nothing changed and the popup is already up. (isVisible() gates
        // the re-enter case, where the cache may still match but the popup was
        // hidden by leaveEvent/hideEvent and must be shown again.)
        const QString text = hoverValueText();
        if (m_hoverPopup->isVisible()
            && text == m_lastPopupText
            && globalAnchor == m_lastPopupAnchor)
            return;
        m_lastPopupText = text;
        m_lastPopupAnchor = globalAnchor;
        m_hoverPopup->showValue(globalAnchor, text);
    }

    float m_min, m_max, m_redStart, m_yellowStart;
    float m_value{0.0f};
    static constexpr int kPeakMarkerW = 2;   // pixels
    // Peak marker, SmartMTR's engine (project canon): a sliding window over
    // recent samples with a constant-velocity glide, rather than a latched
    // peak on a hold-then-decay timer. The window expiring is what retires
    // the marker, so there is no hold phase to tune.
    MeterExtremes m_extremes;
    PeakSource m_peakSource{PeakSource::Disabled};
    bool   m_recordGaugeValuesForPeak{false};
    qint64 m_nowMs{0};          // monotonic tick clock for the window
    float m_peakValue{0.0f};
    bool  m_peakEnabled{false};
    bool  m_peakAtEdges{false};
    bool  m_reversed{false};
    bool  m_fillFromRight{false};
    bool  m_avoidTickLabelCollisions{false};
    qreal m_metricScale{1.0};      // 1.0 = the original fixed metrics
    QString m_label, m_unit;
    QVector<Tick> m_ticks;
    QColor m_tickMarkColor;
    QColor m_cautionColor{0x99, 0x88, 0x00};
    float m_extraZoneStart{0.0f};
    QColor m_extraZoneColor;

    // Hover value readout state (see setHoverValuePopupEnabled).
    //
    // The badge fades on the same schedule as every other DragValuePopup in the
    // app. #3936 shipped a bespoke 1000 ms here, but PR #2944 had already tested
    // that dimension and settled on 450 ms — 250 ms read as too fleeting, 750 ms
    // as sluggish. At 1000 ms a leave-and-move-on left the readout sitting over
    // the next control long after the pointer had gone.
    static constexpr int kHoverLingerMs = AetherSDR::DragValuePopup::kDefaultLingerMs;

    HoverValueFormatter m_hoverFormatter;
    AetherSDR::DragValuePopup* m_hoverPopup{nullptr};
    bool m_hoverPopupEnabled{false};
    bool m_hovered{false};
    QTimer m_hoverWatchdog;
    QPoint m_lastHoverGlobal;
    QString m_lastPopupText;    // last badge text/anchor pushed to the popup —
    QPoint m_lastPopupAnchor;   // used to skip redundant per-frame re-layouts

    // Shared meter ballistics — see MeterSmoother.h.
    MeterSmoother m_smooth;
    QTimer        m_animTimer;
    QElapsedTimer m_animElapsed;

    static constexpr int kAccessibilityAnnouncementIntervalMs = 100;
    QTimer m_accessibilityTimer;
    QString m_accessibleReadout;
    QString m_lastAccessibleValue;
};

class HGaugeAccessible : public QAccessibleWidget, public QAccessibleValueInterface {
public:
    explicit HGaugeAccessible(HGauge* gauge)
        : QAccessibleWidget(gauge, QAccessible::Indicator) {}

    QString text(QAccessible::Text type) const override {
        if (type == QAccessible::Value) {
            return gauge()->accessibleValueText();
        }
        const QString text = QAccessibleWidget::text(type);
        if (type == QAccessible::Name && text.isEmpty()) {
            return gauge()->label();
        }
        return text;
    }

    QAccessible::State state() const override {
        QAccessible::State state = QAccessibleWidget::state();
        state.readOnly = true;
        return state;
    }

    void* interface_cast(QAccessible::InterfaceType type) override {
        if (type == QAccessible::ValueInterface) {
            if (!gauge()->m_accessibleReadout.isEmpty()) {
                return nullptr;
            }
            return static_cast<QAccessibleValueInterface*>(this);
        }
        return QAccessibleWidget::interface_cast(type);
    }

    QVariant currentValue() const override { return gauge()->value(); }
    QVariant minimumValue() const override { return gauge()->m_min; }
    QVariant maximumValue() const override { return gauge()->m_max; }
    QVariant minimumStepSize() const override { return 0.0; }
    void setCurrentValue(const QVariant&) override {}

private:
    const HGauge* gauge() const { return static_cast<const HGauge*>(widget()); }
};

inline void HGauge::installAccessibleFactory() {
    static const auto factory = [](const QString& key, QObject* object) -> QAccessibleInterface* {
        // HGauge inherits QWidget's meta-object. The runtime type identifies the meter.
        if (key == QLatin1String("QWidget")) {
            if (auto* gauge = dynamic_cast<HGauge*>(object)) {
                return new HGaugeAccessible(gauge);
            }
        }
        return nullptr;
    };
    static const bool installed = [] {
        QAccessible::installFactory(factory);
        return true;
    }();
    Q_UNUSED(installed);
}

// ── RelayBar: horizontal bar for relay position (0–255) ───────────────────────
// Supports mousewheel scrolling for manual relay adjustment (#469).

class RelayBar : public QWidget {
    Q_OBJECT

public:
    RelayBar(const QString& label, QWidget* parent = nullptr)
        : QWidget(parent), m_label(label)
    {
        setFixedHeight(18);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFocusPolicy(Qt::TabFocus);
        setToolTip(tr("Scroll or use Up/Down keys to adjust relay position"));

        // Direct hardware state pushes (e.g. TGXL relay updates during an
        // ATU sweep) arrive unthrottled from the device — debounce the
        // accessibility announcement so a rapid sweep doesn't turn into an
        // updateAccessibility() storm. Same pattern as SMeterWidget/VfoWidget
        // (see docs/a11y.md "Throttle high-rate updaters").
        m_accessibilityTimer.setSingleShot(true);
        m_accessibilityTimer.setInterval(kAccessibilityAnnouncementIntervalMs);
        connect(&m_accessibilityTimer, &QTimer::timeout, this, [this]() {
            if (!hasFocus() || !QAccessible::isActive()) return;
            if (m_value == m_lastAccessibleValue) return;
            m_lastAccessibleValue = m_value;
            QAccessibleValueChangeEvent event(this, QVariant(m_value));
            QAccessible::updateAccessibility(&event);
        });
    }

    void setValue(int v) {
        if (m_value == v) return;
        m_value = v;
        update();
        if (hasFocus() && QAccessible::isActive() && !m_accessibilityTimer.isActive()) {
            m_accessibilityTimer.start();
        }
    }

    void setScrollEnabled(bool on) {
        m_scrollEnabled = on;
        setCursor(on ? Qt::SizeVerCursor : Qt::ArrowCursor);
    }

signals:
    void relayAdjusted(int direction);  // +1 scroll up, -1 scroll down

protected:
    void focusOutEvent(QFocusEvent* e) override {
        // setValue() is driven by hardware state pushes regardless of focus,
        // and both the schedule and publish gates require focus — so relay
        // positions can move unannounced while the bar is not focused. Forget
        // the last published value so a position that wandered away and back
        // is not mistaken for "unchanged" and swallowed by the dedup.
        m_accessibilityTimer.stop();
        m_lastAccessibleValue = std::numeric_limits<int>::min();
        QWidget::focusOutEvent(e);
    }

    void keyPressEvent(QKeyEvent* e) override {
        if (!m_scrollEnabled) { QWidget::keyPressEvent(e); return; }
        if (e->key() == Qt::Key_Up || e->key() == Qt::Key_Plus || e->key() == Qt::Key_Right) {
            emit relayAdjusted(+1);
            e->accept();
        } else if (e->key() == Qt::Key_Down || e->key() == Qt::Key_Minus || e->key() == Qt::Key_Left) {
            emit relayAdjusted(-1);
            e->accept();
        } else {
            QWidget::keyPressEvent(e);
        }
    }

    void wheelEvent(QWheelEvent* e) override {
        if (!m_scrollEnabled) {
            QWidget::wheelEvent(e);
            return;
        }
        // Clamp to ±1: KDE/Cinnamon send 960 per notch (#504)
        m_angleAccum += e->angleDelta().y();
        constexpr int step = 120;
        int emitted = 0;
        while (m_angleAccum >= step && emitted == 0)  { m_angleAccum -= step; emit relayAdjusted(+1); ++emitted; }
        while (m_angleAccum <= -step && emitted == 0) { m_angleAccum += step; emit relayAdjusted(-1); ++emitted; }
        if (emitted) m_angleAccum = 0;  // discard leftover inflation
        e->accept();
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);

        const int w = width();
        const int h = height();
        const int labelW = 24;
        const int valueW = 28;
        const int barX = labelW;
        const int barW = w - labelW - valueW - 4;
        const int barY = 3;
        const int barH = h - 6;

        // Label
        QFont f = font();
        f.setPixelSize(10);
        f.setBold(true);
        p.setFont(f);
        p.setPen(AetherSDR::tileglass::glyph(this, QColor(0xc8, 0xd8, 0xe8)));
        p.drawText(0, barY + barH / 2 + QFontMetrics(f).ascent() / 2, m_label);

        // Bar background
        if (!AetherSDR::tileglass::drawWell(p, this, QRectF(barX, barY, barW, barH), 3.0)) {
            p.fillRect(barX, barY, barW, barH, QColor(0x0a, 0x0a, 0x18));
            p.setPen(QColor(0x20, 0x30, 0x40));
            p.drawRect(barX, barY, barW - 1, barH - 1);
        }

        // Filled portion
        float frac = qBound(0.0f, m_value / 255.0f, 1.0f);
        int fillW = static_cast<int>(frac * (barW - 2));
        if (fillW > 0)
            p.fillRect(barX + 1, barY + 1, fillW, barH - 2,
                       AetherSDR::tileglass::color(this, "accent", QColor(0x00, 0xb4, 0xd8)));

        // Value text
        p.setPen(AetherSDR::tileglass::glyph(this, QColor(0xc8, 0xd8, 0xe8)));
        const QString valText = QString::number(m_value);
        const QFontMetrics fm(f);
        p.drawText(w - valueW, barY + barH / 2 + fm.ascent() / 2, valText);
    }

private:
    static constexpr int kAccessibilityAnnouncementIntervalMs = 100;

    QString m_label;
    int m_value{0};
    bool m_scrollEnabled{false};
    int m_angleAccum{0};
    QTimer m_accessibilityTimer;
    int m_lastAccessibleValue{std::numeric_limits<int>::min()};
};

} // namespace AetherSDR
