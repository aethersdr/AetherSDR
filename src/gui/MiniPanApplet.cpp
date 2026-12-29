#include "gui/MiniPanApplet.h"

#include "gui/MiniPanScope.h"
#include "core/MiniPanSettings.h"

#include <QVBoxLayout>
#include <QShowEvent>
#include <QHideEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QActionGroup>

#include <algorithm>

namespace AetherSDR {

MiniPanApplet::MiniPanApplet(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("miniPanApplet");   // addressable for automation/tests
    setAccessibleName(tr("Mini-pan"));
    setAccessibleDescription(
        tr("Narrow-span scope centred on the active VFO's receive passband. "
           "Right-click to choose ±3, ±5 or ±10 kHz."));

    // The scope fills the tile. The frequency readout is drawn INSIDE it, on
    // the same row as the ±span labels — it used to be a QLabel above the
    // scope, and that row was dead space above an already-short trace.
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(0);

    m_scope = new MiniPanScope(this);
    m_scope->setObjectName("miniPanScope");
    m_scope->setDbmRange(-130.0f, -40.0f);
    layout->addWidget(m_scope, 1);

    // MiniPanSettings owns the validation, so a hand-edited value can only ever
    // be one of the spans the menu offers.
    m_spanKHz = MiniPanSettings::spanKHz();
    m_scope->setSpanKHz(m_spanKHz);

    m_displaySaved = MiniPanSettings::hasDisplay();
    m_display = MiniPanSettings::display();
    applyDisplay();
    m_frameClock.start();
}

void MiniPanApplet::applyDisplay()
{
    m_trace.setSettings(m_display);
    m_scope->setTraceAppearance(m_display.lineColor, m_display.fillColor,
                                m_display.fillPercent / 100.0f, m_display.lineWidth);
    m_scope->setHeatMap(m_display.heatMap);
    m_scope->setShowGrid(m_display.grid);
    m_scope->setPeakColor(m_display.peakColor);
    if (!m_display.peakHold) {
        m_scope->clearPeaks();   // now, not on the next frame
    }
}

void MiniPanApplet::setDisplaySettings(const MiniPanSettings::Display& d)
{
    if (d == m_display && m_displaySaved) {
        return;
    }
    m_display = d;
    m_displaySaved = true;
    MiniPanSettings::setDisplay(d);
    applyDisplay();
    emit displaySettingsChanged();
}

void MiniPanApplet::adoptAppearance(const MiniPanSettings::Display& source)
{
    if (m_displaySaved) {
        return;
    }
    MiniPanSettings::Display d = m_display;
    d.heatMap = source.heatMap;
    d.grid = source.grid;
    d.lineWidth = source.lineWidth;
    d.lineColor = source.lineColor;
    d.fillPercent = source.fillPercent;
    d.fillColor = source.fillColor;
    setDisplaySettings(d);
}

void MiniPanApplet::feedFrame(const MiniPanTrace::Frame& frame, double viewCenterMhz)
{
    const auto view = m_trace.process(frame, viewCenterMhz, spanMhz(), m_scope->width(),
                                      m_frameClock.nsecsElapsed() / 1.0e9);
    if (!view) {
        return;
    }
    m_scope->setDbmRange(view->minDbm, view->maxDbm);
    m_scope->updateSpectrum(view->bins, view->peaks);
}

void MiniPanApplet::clearTrace()
{
    m_trace.reset();
    m_scope->updateSpectrum({});
}

void MiniPanApplet::chooseSpanKHz(double kHz)
{
    applySpanKHz(kHz, /*persistAndEmit=*/true);
}

QSize MiniPanApplet::sizeHint() const
{
    // 260 is the applet panel's fixed width — also the width it has in Minimal
    // Mode. The trace is resampled to the scope's width, so the useful detail
    // is set by the MAIN pan's bin width, not by this number.
    return {260, 150};
}

void MiniPanApplet::setVfoMhz(double mhz)
{
    m_vfoMhz = mhz;
    if (m_scope) m_scope->setVfoMhz(mhz);
}

void MiniPanApplet::setSpanKHz(double kHz)
{
    applySpanKHz(kHz, /*persistAndEmit=*/false);
}

void MiniPanApplet::setPassbandHz(int lowHz, int highHz)
{
    if (m_scope) m_scope->setPassbandHz(lowHz, highHz);
}

void MiniPanApplet::applySpanKHz(double kHz, bool persistAndEmit)
{
    m_spanKHz = kHz;
    if (m_scope) m_scope->setSpanKHz(kHz);
    if (persistAndEmit) {
        MiniPanSettings::setSpanKHz(kHz);
        emit spanChanged(kHz);   // the next frame re-slices to the new window
    }
}

void MiniPanApplet::contextMenuEvent(QContextMenuEvent* e)
{
    // Span only; the title bar's gear opens every setting. Float / dock / always-on-top / close all live on the standard
    // ContainerTitleBar this applet is wrapped in — duplicating them here would
    // be a second, drifting copy of framework behaviour.
    QMenu menu(this);
    auto* spanGroup = new QActionGroup(&menu);
    spanGroup->setExclusive(true);
    const auto addSpan = [&](const QString& text, double kHz) {
        QAction* a = menu.addAction(text);
        a->setCheckable(true);
        a->setChecked(qFuzzyCompare(m_spanKHz, kHz));
        a->setActionGroup(spanGroup);
        connect(a, &QAction::triggered, this, [this, kHz]() {
            chooseSpanKHz(kHz);
        });
    };
    addSpan(tr("±3 kHz"),  MiniPanSettings::kSpanCloseKHz);    // 6 kHz span
    addSpan(tr("±5 kHz"),  MiniPanSettings::kSpanNarrowKHz);   // 10 kHz span
    addSpan(tr("±10 kHz"), MiniPanSettings::kSpanWideKHz);      // 20 kHz span
    menu.exec(e->globalPos());
}

// ── Feed lifecycle ────────────────────────────────────────────────────────────
// show/hide is the one hook that catches every way this applet can come and go:
// the tray toggle, the container's close button, a float, a dock, and the
// panel-wide layout apply. MainWindow starts consuming pan frames on true and
// stops on false — nothing radio-side is created or destroyed either way.

void MiniPanApplet::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    emit feedWanted(true);
}

void MiniPanApplet::hideEvent(QHideEvent* e)
{
    QWidget::hideEvent(e);
    emit feedWanted(false);
}

} // namespace AetherSDR
