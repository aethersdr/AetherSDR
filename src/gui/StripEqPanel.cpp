#include "StripEqPanel.h"
#include "PanelTick.h"
#include "ClientEqEditorCanvas.h"
#include "ClientEqFftAnalyzer.h"
#include "ClientEqIconRow.h"
#include "ClientEqOutputFader.h"
#include "ClientEqParamRow.h"
#include "ComboStyle.h"
#include "LightCombo.h"
#include "EditorFramelessTitleBar.h"
#include "EqView.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientEq.h"

#include <QCloseEvent>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLayoutItem>
#include <QHideEvent>
#include <QLabel>
#include <QMoveEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <vector>
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {

constexpr int kDefaultWidth  = 900;
constexpr int kDefaultHeight = 520;

// Ticks after which a tap that never changes holds no audio, only the last of
// it.
constexpr int kStaleTaps = 300 / kPanelTickMs;

constexpr const char* kWindowStyle =
    "QWidget { background: {{color.background.0}}; color: {{color.text.primary}}; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 11px; }";

// Bypass button visual: unchecked = EQ active (subtle), checked = bypass
// engaged (amber, signals "this is muting your work").  Plugin convention.

// The interaction hint is prose, and at 460 px it is the widest single thing
// in this panel -- 45% of a header row whose 1021 px minimum is what stops the
// panel fitting a small window. It elides instead of forcing that width; the
// full sentence stays one hover away, and the icons it describes say the same
// thing in their own tooltips.
class ElidingLabel final : public QLabel {
public:
    // Below `least` pixels it shows nothing rather than a stub.
    explicit ElidingLabel(const QString& text, int least)
        : m_full(text)
        , m_least(least)
    {
        setToolTip(text);
        setAccessibleDescription(text);
        // Ignored, so the row may take the width back; without it a QLabel's
        // size hint is its whole text and the elision never gets a chance.
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setMinimumWidth(0);
        applyElision();
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        applyElision();
    }

private:
    void applyElision()
    {
        const QString shown = width() < m_least ? QString() :
            fontMetrics().elidedText(m_full, Qt::ElideRight, width());
        // Only when it changed: setText() inside a resize otherwise posts a
        // layout request that resizes it again.
        if (shown != text()) {
            setText(shown);
        }
    }

    QString m_full;
    int m_least;
};

} // namespace

StripEqPanel::StripEqPanel(AudioEngine* engine, QWidget* parent, StageLook look)
    : QWidget(parent)
    , m_audio(engine)
{
    const bool light = look == StageLook::Light;
    setWindowTitle("Aetherial Parametric EQ");
    AetherSDR::ThemeManager::instance().applyStyleSheet(this, kWindowStyle);
    resize(kDefaultWidth, kDefaultHeight);

    auto* root = new QVBoxLayout(this);
    // Trim top + bottom margins so the title bar hugs the top edge and
    // the param-row labels sit flush at the bottom — the previous 8 px
    // bottom margin was crowding the band plan against the labels.
    root->setContentsMargins(8, 0, 8, 0);
    root->setSpacing(6);

    // Custom 20 px-tall title bar with the active path heading on the
    // left and the min / max / close trio on the right.  Press-and-drag
    // anywhere on it starts a window move.  Stored as a QWidget* in the
    // header to avoid leaking the inline class — cast at use sites.
    auto* titleBar = new EditorFramelessTitleBar;
    m_titleBar = titleBar;
    root->addWidget(titleBar);

    // Interaction hint + filter family + bypass strip.  Path heading
    // lives in the frameless title bar above instead.
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(light ? 4 : 8);
        auto* hint = new ElidingLabel(QStringLiteral(
            "Drag peak/shelf = freq + gain · "
            "drag HP/LP = freq + Q · Shift + drag for Q · "
            "click icon to cycle type"), light ? 140 : 0);
        AetherSDR::ThemeManager::instance().applyStyleSheet(hint, light
            ? "QLabel { color: {{color.canon.muted}}; font-size: 10px; }"
            : "QLabel { color: {{color.background.3}}; font-size: 10px; }");
        row->addWidget(hint, 1);

        // The Light look's names and choices, a size smaller: the row is as
        // wide as the smallest window lets it be.
        const char* const nameStyle = light
            ? "QLabel { color: {{color.canon.inkSoft}}; font-size: 10px; font-weight: 600; }"
            : "QLabel { color: {{color.text.primary}}; font-size: 11px; font-weight: bold; }";
        const auto newCombo = [light]() -> QComboBox* {
            if (light) {
                return new LightCombo(nullptr, 10);
            }
            auto* combo = new QComboBox;
            AetherSDR::applyComboStyle(combo);
            return combo;
        };

        // Reference curve overlay — paints one of several target curves
        // on the EQ canvas as a thin amber line.  Includes the AT&T 1959
        // Bell Labs presence-peak target plus digitised responses of
        // famous SSB microphones.  Persisted globally.
        auto* refLbl = new QLabel("Ref:");
        AetherSDR::ThemeManager::instance().applyStyleSheet(refLbl, nameStyle);
        row->addWidget(refLbl);
        if (light) m_toolbarNames << refLbl;

        auto* refCombo = newCombo();
        for (const QString& id : ClientEqCurveWidget::referenceCurveIds())
            refCombo->addItem(id, id);
        refCombo->setFixedHeight(24);
        refCombo->setAccessibleName(tr("Reference curve"));
        refCombo->setToolTip(
            "Overlay a reference target curve on the EQ canvas (amber).\n"
            "• AT&T 1959 — Bell Labs intelligibility target, +5 dB @ 2.5 kHz\n"
            "• Heil DX — aggressive presence boost for SSB contests\n"
            "• Astatic D-104 — classic lollipop mic, sharp peak @ 3 kHz\n"
            "• Shure 444 — broadcast-style desk mic, gentler boost\n"
            "• Heil HC-5 — modern dynamic SSB element\n"
            "Used as a visual target while you adjust EQ bands.");

        const QString savedRef = AppSettings::instance()
            .value("ClientEqReferenceCurve", "Off").toString();
        const int savedRefIdx = refCombo->findData(savedRef);
        refCombo->setCurrentIndex(savedRefIdx >= 0 ? savedRefIdx : 0);
        m_savedReferenceCurvePreset = (savedRef == "Off") ? QString() : savedRef;
        connect(refCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this, refCombo](int idx) {
            const QString id = refCombo->itemData(idx).toString();
            if (m_canvas) m_canvas->setReferenceCurvePreset(id);
            AppSettings::instance().setValue("ClientEqReferenceCurve", id);
            AppSettings::instance().save();
        });
        row->addWidget(refCombo);

        // Smoothing — fractional-octave display smoothing for the FFT
        // analyzer trace.  Doesn't affect EQ math, just the visual.
        // Persisted globally (single user preference, shared between RX
        // and TX editors).
        auto* smoothingLbl = new QLabel("Smoothing:");
        AetherSDR::ThemeManager::instance().applyStyleSheet(smoothingLbl, nameStyle);
        row->addWidget(smoothingLbl);
        if (light) m_toolbarNames << smoothingLbl;

        auto* smoothingCombo = newCombo();
        smoothingCombo->addItem("Off (1/96)", 96);
        smoothingCombo->addItem("1/24",       24);
        smoothingCombo->addItem("1/12",       12);
        smoothingCombo->addItem("1/6",         6);
        smoothingCombo->addItem("1/3",         3);
        smoothingCombo->setFixedHeight(24);
        smoothingCombo->setAccessibleName(tr("Smoothing"));
        smoothingCombo->setToolTip(
            "Fractional-octave smoothing applied to the analyzer trace.\n"
            "Lower fraction = smoother (1/3 = most, 1/96 = off).\n"
            "Affects display only — EQ math is unchanged.");

        const int savedFraction = AppSettings::instance()
            .value("ClientEqSmoothingFraction", "96").toInt();
        const int savedIdx = smoothingCombo->findData(savedFraction);
        smoothingCombo->setCurrentIndex(savedIdx >= 0 ? savedIdx : 0);
        // Cache the saved fraction on a member so it can be applied to
        // m_canvas later — the canvas isn't constructed yet at this point
        // in the toolbar setup.  Pushing to m_canvas here was a no-op
        // because m_canvas is still nullptr.
        m_savedSmoothingFraction = savedFraction;

        connect(smoothingCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this, smoothingCombo](int idx) {
            const int n = smoothingCombo->itemData(idx).toInt();
            if (m_canvas) m_canvas->setSmoothingOctaveFraction(n);
            AppSettings::instance().setValue(
                "ClientEqSmoothingFraction", QString::number(n));
            AppSettings::instance().save();
        });
        row->addWidget(smoothingCombo);

        // Peak Hold — when checked, the analyzer's per-bin peak trace
        // stops decaying so the highest level seen at each frequency
        // stays put.  Useful for spotting resonances while tuning.
        auto* peakHoldBtn = new QPushButton("Peak Hold");
        peakHoldBtn->setCheckable(true);
        peakHoldBtn->setFixedHeight(24);
        peakHoldBtn->setToolTip(
            "Freeze the analyzer peak-hold trace at its highest level.\n"
            "Toggle off to resume normal decay.");
        AetherSDR::ThemeManager::instance().applyStyleSheet(peakHoldBtn, "QPushButton {"
            "  background: {{color.background.0}}; color: {{color.text.primary}};"
            "  border: 1px solid {{color.background.1}}; border-radius: 3px;"
            // No horizontal padding. The row is tight enough on this page that
            // the layout squeezes this button below the width its own label
            // needs, and the padding was taken out of the text rather than the
            // button: "Peak Hold" rendered as "?eak Hol".
            "  padding: 2px 0px; font-size: 11px; font-weight: bold;"
            "}"
            "QPushButton:hover { background: {{color.background.1}}; }"
            "QPushButton:checked {"
            "  background: {{color.accent.warning}}; color: {{color.background.0}};"
            "  border-color: {{color.meter.gainReduction}};"
            "}"
            "QPushButton:checked:hover { background: {{color.meter.gainReduction}}; }");
        if (light) {
            stagelight::styleChip(peakHoldBtn, QStringLiteral("color.meter.gainReductionText"));
            peakHoldBtn->setMinimumWidth(66);
        }
        connect(peakHoldBtn, &QPushButton::toggled, this, [this](bool on) {
            if (m_canvas) m_canvas->setPeakHoldFrozen(on);
        });
        row->addWidget(peakHoldBtn);

        // Global filter-family selector — applies to HP/LP cascade math.
        // Shelves and peaks keep their native 2nd-order topology.
        m_familyCombo = newCombo();
        m_familyCombo->addItem("Butterworth",
            static_cast<int>(ClientEq::FilterFamily::Butterworth));
        m_familyCombo->addItem("Chebyshev",
            static_cast<int>(ClientEq::FilterFamily::Chebyshev));
        m_familyCombo->addItem("Bessel",
            static_cast<int>(ClientEq::FilterFamily::Bessel));
        m_familyCombo->addItem("Elliptic",
            static_cast<int>(ClientEq::FilterFamily::Elliptic));
        m_familyCombo->setFixedHeight(24);
        m_familyCombo->setToolTip(
            "Filter family for HP / LP cascade math.\n"
            "• Butterworth — maximally flat passband\n"
            "• Chebyshev — steeper transition, 1 dB passband ripple\n"
            "• Bessel — linear phase, gentler rolloff\n"
            "• Elliptic — steepest transition, ripple in both bands");
        connect(m_familyCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) {
            ClientEq* eq = (m_path == ClientEqApplet::Path::Rx)
                ? m_audio->clientEqRx() : m_audio->clientEqTx();
            if (!eq) return;
            eq->setFilterFamily(static_cast<ClientEq::FilterFamily>(idx));
            if (m_audio) m_audio->saveClientEqSettings();
            if (m_canvas) m_canvas->update();
        });
        row->addWidget(m_familyCombo);

        // Reset — drops every band back to ClientEq::defaultBand(i),
        // restores the default 10-band count, and resets the filter
        // family to Butterworth.  Saves immediately so the wipe
        // survives a restart.
        auto* resetBtn = new QPushButton("Reset");
        resetBtn->setFixedHeight(24);
        resetBtn->setToolTip("Reset all bands to default values");
        AetherSDR::ThemeManager::instance().applyStyleSheet(resetBtn, "QPushButton {"
            "  background: {{color.background.0}}; color: {{color.text.primary}};"
            "  border: 1px solid {{color.background.1}}; border-radius: 3px;"
            "  padding: 2px 12px; font-size: 11px; font-weight: bold;"
            "}"
            "QPushButton:hover { background: {{color.background.1}}; }"
            "QPushButton:pressed { background: {{color.background.1}}; }");
        if (light) {
            stagelight::styleChip(resetBtn);
            refCombo->setAccessibleName(tr("Reference curve"));
            smoothingCombo->setAccessibleName(tr("Spectrum smoothing"));
            m_familyCombo->setAccessibleName(tr("Low-pass and high-pass filter family"));
        }
        connect(resetBtn, &QPushButton::clicked, this, [this]() {
            ClientEq* eq = (m_path == ClientEqApplet::Path::Rx)
                ? m_audio->clientEqRx() : m_audio->clientEqTx();
            if (!eq) return;
            eq->setActiveBandCount(ClientEq::kDefaultBandCount);
            for (int i = 0; i < ClientEq::kDefaultBandCount; ++i) {
                eq->setBand(i, ClientEq::defaultBand(i));
            }
            eq->setFilterFamily(ClientEq::FilterFamily::Butterworth);
            if (m_audio) m_audio->saveClientEqSettings();

            if (m_familyCombo) {
                QSignalBlocker b(m_familyCombo);
                m_familyCombo->setCurrentIndex(0);   // Butterworth
            }
            if (m_canvas)   m_canvas->update();
            if (m_iconRow)  m_iconRow->update();
            // refresh() reloads each column's freq / gain / Q text from
            // the engine; update() alone just repaints stale labels.
            if (m_paramRow) m_paramRow->refresh();
        });
        row->addWidget(resetBtn);

        // Bypass button moved to the CHAIN widget's single-click
        // gesture.  Keyboard shortcut retired along with the button.

        root->addLayout(row);
    }

    // Main body: icon row + canvas + param row stacked vertically, with
    // the output fader in a sibling column on the right.  The fader spans
    // the full height of the EQ strip so its meter aligns with the
    // canvas's visible range.
    auto* body = new QHBoxLayout;
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(8);

    auto* eqColumn = new QVBoxLayout;
    eqColumn->setContentsMargins(0, 0, 0, 0);
    eqColumn->setSpacing(6);

    // Receive filter widths for the current mode. Between the toolbar above and
    // the filter-type icons below: it belongs with the controls rather than
    // with the graph, and the widths it offers change with the mode.
    m_filterRow = new QWidget;
    m_filterRowLayout = new QHBoxLayout(m_filterRow);
    m_filterRowLayout->setContentsMargins(0, 0, 0, 0);
    m_filterRowLayout->setSpacing(4);
    m_filterRow->setVisible(false);   // until a ladder arrives
    eqColumn->addWidget(m_filterRow);

    m_iconRow = new ClientEqIconRow;
    m_iconRow->setAudioEngine(m_audio);
    eqColumn->addWidget(m_iconRow);

    // The graph takes 85 of the column's 100 stretch rather than all of it.
    // The icon row and the param row below are fixed height, so the canvas is
    // the only thing that grows: without this it swallows every pixel the
    // window has, and 15% of a tall graph buys nothing a shorter one does not
    // already show. The other 15 goes to a spacer at the foot of the column.
    if (light) {
        m_view = new EqView;
        m_canvas = m_view->canvas();
    } else {
        m_canvas = new ClientEqEditorCanvas;
    }
    m_canvas->setObjectName(QStringLiteral("stripEqCanvas"));
    m_canvas->setAudioEngine(m_audio);
    // Apply the saved smoothing fraction now that the canvas exists.
    // The combo box already shows the right value from the toolbar build,
    // but the canvas needed to be constructed before this push could land.
    m_canvas->setSmoothingOctaveFraction(m_savedSmoothingFraction);
    m_canvas->setReferenceCurvePreset(m_savedReferenceCurvePreset);
    // Every spare pixel in the column goes to the graph: the icon row, the
    // width row and the param row are fixed height, and a spacer holding
    // height back from the one thing that can use it was only ever a way of
    // making the graph shorter.
    //
    // 4 px of air top and bottom, so the trace and the band dots are not drawn
    // hard against the icon row above or the band plan below.
    eqColumn->addSpacing(4);
    eqColumn->addWidget(light ? static_cast<QWidget*>(m_view) : m_canvas, 1);
    eqColumn->addSpacing(4);
    // Forward cutoff-line drag events as a path-tagged signal so MainWindow
    // can dispatch to TransmitModel (TX) or the active SliceModel (RX).
    connect(m_canvas, &ClientEqEditorCanvas::cutoffsDragged,
            this, [this](int audioLow, int audioHigh) {
        emit cutoffsDragRequested(m_path, audioLow, audioHigh);
    });

    m_paramRow = new ClientEqParamRow;
    eqColumn->addWidget(m_paramRow);

    body->addLayout(eqColumn, 1);

    // Output fader — level meter, gain handle and dB readout, running along
    // the foot of the panel. Horizontal and below rather than vertical and
    // beside, so the graph gets the window's whole width; the ~30 px it costs
    // in height is the cheaper axis here, and it comes out of the column's
    // slack rather than off the graph.
    m_outFader = light ? new LightEqOutputFader : new ClientEqOutputFader;
    m_outFader->setOrientation(Qt::Horizontal);
    connect(m_outFader, &ClientEqOutputFader::gainChanged,
            this, [this](float linear) {
        ClientEq* eq = (m_path == ClientEqApplet::Path::Rx)
            ? m_audio->clientEqRx() : m_audio->clientEqTx();
        if (!eq) return;
        eq->setMasterGain(linear);
        if (m_audio) m_audio->saveClientEqSettings();
    });
    root->addLayout(body, 1);
    root->addWidget(m_outFader);

    // Selection plumbing: any of the three views announcing a selection
    // change fans out to the other two, plus triggers a paint refresh.
    connect(m_canvas, &ClientEqCurveWidget::selectedBandChanged,
            this, &StripEqPanel::syncSelection);
    connect(m_iconRow, &ClientEqIconRow::bandSelected,
            this, &StripEqPanel::syncSelection);
    connect(m_paramRow, &ClientEqParamRow::bandSelected,
            this, &StripEqPanel::syncSelection);

    // Numeric entries committed via the param row's right-click menu
    // need the same persist + redraw fan-out a canvas drag triggers
    // (issue #2655).  refreshValues() already happened inside the row.
    connect(m_paramRow, &ClientEqParamRow::bandEdited,
            this, [this](int) {
        if (m_audio)    m_audio->saveClientEqSettings();
        if (m_canvas)   m_canvas->update();
        if (m_iconRow)  m_iconRow->refresh();
    });

    // Any canvas-side band mutation refreshes the text-valued widgets
    // (icon row rebuilds on type / count change; param row updates
    // numeric display live during drags).
    connect(m_canvas, &ClientEqCurveWidget::bandsChanged,
            this, [this]() {
        if (m_iconRow)  m_iconRow->refresh();
        if (m_paramRow) {
            m_paramRow->refresh();
            m_paramRow->setSelectedBand(m_canvas->selectedBand());
        }
    });

    // FFT analyzer ticks on a QTimer while the editor is visible.  Pulls
    // the most-recent post-EQ samples from AudioEngine, runs the FFT on
    // the UI thread (microseconds at 256 points), and pushes smoothed
    // bins into the canvas.  The timer is stopped in hideEvent so it
    // doesn't burn CPU while the editor is closed.
    m_fftAnalyzer = std::make_unique<ClientEqFftAnalyzer>();
    m_fftTimer = new QTimer(this);
    m_fftTimer->setInterval(kPanelTickMs);
    connect(m_fftTimer, &QTimer::timeout,
            this, light ? &StripEqPanel::tickLight : &StripEqPanel::tickFftAnalyzer);
    if (light) {
        applyLightColors();
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                this, &StripEqPanel::applyLightColors);
    }

    restoreGeometryFromSettings();
}

StripEqPanel::~StripEqPanel() = default;

void StripEqPanel::tickFftAnalyzer()
{
    if (!m_audio || !m_canvas || !m_fftAnalyzer) return;

    std::vector<float> samples(ClientEqFftAnalyzer::kFftSize, 0.0f);
    bool ok = false;
    if (m_path == ClientEqApplet::Path::Rx) {
        ok = m_audio->copyRecentClientEqRxSamples(
                samples.data(), ClientEqFftAnalyzer::kFftSize);
    } else {
        ok = m_audio->copyRecentClientEqTxSamples(
                samples.data(), ClientEqFftAnalyzer::kFftSize);
    }
    if (!ok) return;

    m_fftAnalyzer->update(samples.data(), ClientEqFftAnalyzer::kFftSize);

    ClientEq* eq = (m_path == ClientEqApplet::Path::Rx)
        ? m_audio->clientEqRx() : m_audio->clientEqTx();
    const double fs = eq ? eq->sampleRate() : 24000.0;
    m_canvas->setFftBinsDb(m_fftAnalyzer->magnitudesDb(), fs);

    // Feed the output fader a peak level from the same samples.  Cheap —
    // one pass over the 2048-sample block while we already have it warm.
    if (m_outFader) {
        float peak = 0.0f;
        for (float s : samples) {
            peak = std::max(peak, std::fabs(s));
        }
        m_outFader->setPeakLinear(peak);
    }
}

// The picture reads the EQ itself; what is left is the output meter, from the
// same tap as ever, and the switch.
void StripEqPanel::tickLight()
{
    const bool rx = m_path == ClientEqApplet::Path::Rx;
    ClientEq* eq = !m_audio ? nullptr : rx ? m_audio->clientEqRx() : m_audio->clientEqTx();
    if (!eq || !m_view) {
        return;
    }
    m_view->setRunning(eq->isEnabled());
    m_view->syncSettings();

    std::vector<float> samples(ClientEqFftAnalyzer::kFftSize, 0.0f);
    if (!(rx ? m_audio->copyRecentClientEqRxSamples(samples.data(), ClientEqFftAnalyzer::kFftSize)
             : m_audio->copyRecentClientEqTxSamples(samples.data(), ClientEqFftAnalyzer::kFftSize))) {
        return;
    }
    m_sameTaps = samples == m_lastTap ? m_sameTaps + 1 : 0;
    m_lastTap = std::move(samples);
    if (m_sameTaps == 0) {
        m_view->offerVoice(m_lastTap, rx ? m_audio->clientEqRxTapRate() : eq->sampleRate());
    }
    float peak = 0.0f;
    if (m_sameTaps < kStaleTaps) {
        for (const float s : m_lastTap) {
            peak = std::max(peak, std::fabs(s));
        }
    }
    m_outFader->setPeakLinear(peak);
}

void StripEqPanel::applyLightColors()
{
    const EqRowColors colors = EqView::rowColors(stagelight::paletteFor(this));
    m_iconRow->setColors(colors);
    m_paramRow->setColors(colors);
}

void StripEqPanel::syncBypassFromEq()
{
    // No in-editor bypass control — bypass lives on the CHAIN widget.
    // Left as a no-op so existing callers compile; the canvas still
    // recolours itself via its own enabled check.
}

void StripEqPanel::syncSelection(int idx)
{
    if (m_iconRow)  m_iconRow->setSelectedBand(idx);
    if (m_canvas)   m_canvas->setSelectedBand(idx);
    if (m_paramRow) m_paramRow->setSelectedBand(idx);
    // Param row values also move under drags / type cycles, so refresh
    // display text whenever anything gets selected.
    if (m_paramRow) m_paramRow->refreshValues();
}

void StripEqPanel::showForPath(ClientEqApplet::Path path)
{
    m_path = path;
    if (!m_audio || !m_canvas) return;

    // The single strip canvas changes between RX and TX paths. Give the
    // active path a stable bridge selector so `get eqstats` can distinguish
    // the 25 Hz live canvas from a detached editor canvas.
    m_canvas->setObjectName(path == ClientEqApplet::Path::Rx
        ? QStringLiteral("stripRxEqCanvas") : QStringLiteral("stripTxEqCanvas"));

    ClientEq* eq = (path == ClientEqApplet::Path::Rx)
        ? m_audio->clientEqRx() : m_audio->clientEqTx();
    if (m_view) {
        m_view->setEq(eq);
        m_view->setReceiving(path == ClientEqApplet::Path::Rx);
        m_view->setRunning(eq && eq->isEnabled());
    } else {
        m_canvas->setEq(eq);
    }
    if (m_iconRow)  m_iconRow->setEq(eq);
    if (m_paramRow) m_paramRow->setEq(eq);
    // Receive runs the EQ's master gain at unity and shows the strip as a meter
    // only: on that side the band gains are where the level is set, and a
    // second gain stage sharing the meter's axis was one control too many. The
    // transmit side keeps the fader.
    const bool rx = (path == ClientEqApplet::Path::Rx);
    if (m_outFader) m_outFader->setGainControlEnabled(!rx);
    rebuildFilterRow();
    if (eq && rx && std::abs(eq->masterGain() - 1.0f) > 1e-4f) {
        // Unity from here on, including for anyone upgrading with a gain
        // already stored: nothing in the UI could return it to 1.0 afterwards.
        eq->setMasterGain(1.0f);
        if (m_audio) m_audio->saveClientEqSettings();
    }
    if (m_outFader && eq) m_outFader->setGainLinear(eq->masterGain());
    if (m_familyCombo && eq) {
        QSignalBlocker b(m_familyCombo);
        m_familyCombo->setCurrentIndex(static_cast<int>(eq->filterFamily()));
    }
    syncBypassFromEq();
    // Clear selection on path swap — the previously-selected index
    // almost certainly doesn't correspond to the other path's bands.
    syncSelection(-1);
    const QString title = path == ClientEqApplet::Path::Rx
        ? QStringLiteral("Aetherial Parametric EQ — RX")
        : QStringLiteral("Aetherial Parametric EQ — TX");
    // m_titleBar is always an EditorFramelessTitleBar* — kept as
    // QWidget* in the header so the inline class stays cpp-only.
    if (m_titleBar)
        static_cast<EditorFramelessTitleBar*>(m_titleBar)->setTitleText(title);
    setWindowTitle(title);

    // Re-apply the cached cutoffs for whichever path we're switching to,
    // so RX/TX swaps restore the correct dashed guides without waiting
    // for the next slice/filter event.
    if (m_canvas) {
        if (path == ClientEqApplet::Path::Rx)
            m_canvas->setFilterCutoffs(m_rxFilterLowCutHz, m_rxFilterHighCutHz);
        else
            m_canvas->setFilterCutoffs(m_txFilterLowCutHz, m_txFilterHighCutHz);
    }

    if (!isVisible()) {
        show();
    }
    raise();
    activateWindow();
}

void StripEqPanel::setTxFilterCutoffs(int lowHz, int highHz)
{
    m_txFilterLowCutHz = lowHz;
    m_txFilterHighCutHz = highHz;
    if (m_canvas && m_path == ClientEqApplet::Path::Tx)
        m_canvas->setFilterCutoffs(lowHz, highHz);
}

void StripEqPanel::setRxFilterCutoffs(int audioLowHz, int audioHighHz)
{
    m_rxFilterLowCutHz = audioLowHz;
    m_rxFilterHighCutHz = audioHighHz;
    if (m_canvas && m_path == ClientEqApplet::Path::Rx)
        m_canvas->setFilterCutoffs(audioLowHz, audioHighHz);
}

void StripEqPanel::setRxFilterPresets(const QVector<int>& widthsHz,
                                      int currentWidthHz)
{
    if (m_filterWidths == widthsHz && m_currentFilterWidth == currentWidthHz) {
        return;
    }
    m_filterWidths = widthsHz;
    m_currentFilterWidth = currentWidthHz;
    rebuildFilterRow();
}

void StripEqPanel::rebuildFilterRow()
{
    if (!m_filterRow || !m_filterRowLayout) return;

    // Transmit has its own filter controls on the radio side; this row is the
    // receive filter, so it only appears on the receive path.
    const bool show = (m_path == ClientEqApplet::Path::Rx)
                   && !m_filterWidths.isEmpty();
    m_filterRow->setVisible(show);
    if (!show) return;

    while (QLayoutItem* item = m_filterRowLayout->takeAt(0)) {
        delete item->widget();
        delete item;
    }

    for (int widthHz : m_filterWidths) {
        // 1.8k, 2.4k, 20k -- the labels the ladder is known by. Below a
        // kilohertz the figure is plain Hz, which is how CW and RTTY widths
        // are spoken.
        const QString label = widthHz >= 1000
            ? QStringLiteral("%1k").arg(widthHz / 1000.0, 0, 'g', 2)
            : QString::number(widthHz);

        auto* b = new QPushButton(label, m_filterRow);
        // The running width has to read as chosen. The panel's own sheet has no
        // :checked rule for a plain button, so without this the active preset
        // looks exactly like the seven that are not.
        AetherSDR::ThemeManager::instance().applyStyleSheet(b,
            "QPushButton { background: {{color.background.1}}; color: {{color.text.secondary}};"
            "  border: 1px solid {{color.border.strong}}; border-radius: 3px;"
            "  font-size: 11px; font-weight: bold; padding: 2px 4px; }"
            "QPushButton:hover { color: {{color.text.primary}}; border-color: {{color.accent}}; }"
            "QPushButton:checked { background: {{color.background.tx}};"
            "  color: {{color.accent.warning}}; border: 1px solid {{color.accent.warning}}; }");
        if (m_view) stagelight::styleChip(b);
        b->setObjectName(QStringLiteral("eqRxFilter%1").arg(widthHz));
        b->setAccessibleName(
            QStringLiteral("Receive filter %1 Hz").arg(widthHz));
        b->setCheckable(true);
        b->setChecked(widthHz == m_currentFilterWidth);
        b->setFixedHeight(24);
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(b, &QPushButton::clicked, this, [this, widthHz]() {
            emit rxFilterWidthRequested(widthHz);
        });
        m_filterRowLayout->addWidget(b);
    }
}

void StripEqPanel::refreshFromEngine()
{
    ClientEq* eq = (m_path == ClientEqApplet::Path::Rx)
        ? (m_audio ? m_audio->clientEqRx() : nullptr)
        : (m_audio ? m_audio->clientEqTx() : nullptr);
    if (m_iconRow)  m_iconRow->refresh();
    if (m_canvas)   m_canvas->update();
    if (m_view && eq) {
        m_view->setRunning(eq->isEnabled());
        m_view->syncSettings();
    }
    if (m_paramRow) m_paramRow->refresh();
    if (eq && m_familyCombo) {
        QSignalBlocker b(m_familyCombo);
        m_familyCombo->setCurrentIndex(static_cast<int>(eq->filterFamily()));
    }
    syncBypassFromEq();
}

void StripEqPanel::closeEvent(QCloseEvent* ev)
{
    saveGeometryToSettings();
    QWidget::closeEvent(ev);
}

void StripEqPanel::showEvent(QShowEvent* ev)
{
    QWidget::showEvent(ev);
    if (m_fftAnalyzer) m_fftAnalyzer->reset();
    if (m_view) {
        applyLightColors();
        tickLight();
    }
    if (m_fftTimer && !m_fftTimer->isActive()) m_fftTimer->start();
}

void StripEqPanel::hideEvent(QHideEvent* ev)
{
    QWidget::hideEvent(ev);
    if (m_fftTimer) m_fftTimer->stop();
    // Clear the canvas's last FFT snapshot so it doesn't paint stale
    // energy next time the window opens.
    if (m_canvas) m_canvas->setFftBinsDb({}, 24000.0);
}

void StripEqPanel::moveEvent(QMoveEvent* ev)
{
    QWidget::moveEvent(ev);
    if (!m_restoring && isVisible()) saveGeometryToSettings();
}

void StripEqPanel::resizeEvent(QResizeEvent* ev)
{
    QWidget::resizeEvent(ev);
    constexpr int kNamesFit = 440;
    for (QWidget* name : m_toolbarNames) name->setVisible(width() >= kNamesFit);
    if (!m_restoring && isVisible()) saveGeometryToSettings();
}

void StripEqPanel::saveGeometryToSettings()
{
    auto& s = AppSettings::instance();
    const QRect g = geometry();
    s.setValue("StripEqPanel_X", QString::number(g.x()));
    s.setValue("StripEqPanel_Y", QString::number(g.y()));
    s.setValue("StripEqPanel_W", QString::number(g.width()));
    s.setValue("StripEqPanel_H", QString::number(g.height()));
    s.save();
}

void StripEqPanel::restoreGeometryFromSettings()
{
    m_restoring = true;
    auto& s = AppSettings::instance();
    const int w = s.value("StripEqPanel_W",
                          QString::number(kDefaultWidth)).toString().toInt();
    const int h = s.value("StripEqPanel_H",
                          QString::number(kDefaultHeight)).toString().toInt();
    resize(std::max(w, 600), std::max(h, 320));

    // Only honour saved position if it's non-default — otherwise let the
    // window manager pick a reasonable spawn spot.
    const QString xs = s.value("StripEqPanel_X", "").toString();
    const QString ys = s.value("StripEqPanel_Y", "").toString();
    if (!xs.isEmpty() && !ys.isEmpty()) {
        move(xs.toInt(), ys.toInt());
    }
    m_restoring = false;
}

} // namespace AetherSDR
