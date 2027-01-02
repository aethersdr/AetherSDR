#include "StripWaveformPanel.h"
#include "PanelTick.h"

#include "EditorFramelessTitleBar.h"
#include "Theme.h"
#include "WaveformWidget.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/SettingsHelpers.h"

#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {
constexpr const char* kWindowStyle =
    "QWidget { background: {{color.background.0}}; color: {{color.text.primary}}; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 11px; }";

// One object for AetherRX's waveform: {"zoomPercent": 170}.
constexpr auto kRxSettingsKey = "AetherRxWaveform";

QJsonObject rxSettings()
{
    return QJsonDocument::fromJson(
        AppSettings::instance().value(kRxSettingsKey).toString().toUtf8()).object();
}
}

StripWaveformPanel::StripWaveformPanel(AudioEngine* engine, QWidget* parent, StageLook look)
    : QWidget(parent)
    , m_audio(engine)
    , m_look(look)
{
    const QString title = QString::fromUtf8("Aetherial Waveform \xe2\x80\x94 TX");
    setWindowTitle(title);
    AetherSDR::ThemeManager::instance().applyStyleSheet(this, kWindowStyle);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 0, 8, 0);
    root->setSpacing(6);

    auto* titleBar = new EditorFramelessTitleBar;
    titleBar->setTitleText(title);
    m_titleBar = titleBar;
    // Embedded inside the strip — no need for the min/max/close trio
    // (the strip's own chrome carries those) and the dark fill bar
    // reads as a heavy header in this row.  Drop both so the panel
    // wears just the title text on the panel's own background.
    titleBar->setControlsVisible(false);
    // Through ThemeManager: a sheet set directly is lost at the next theme change.
    ThemeManager::instance().applyStyleSheet(titleBar, QStringLiteral("background: transparent;"));

    // View-mode cycle button lives on the title-bar row.  Single press
    // advances Scope → Envelope → History → Scope.  Default starts on
    // Envelope (m_modeIdx = 1) since CE-SSB is fundamentally about
    // envelope behaviour.
    m_modeBtn = new QPushButton(this);
    m_modeBtn->setObjectName(QStringLiteral("stripWaveformModeBtn"));
    m_modeBtn->setAccessibleName(QStringLiteral("Strip waveform view mode"));
    m_modeBtn->setFixedSize(78, 18);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_modeBtn, "QPushButton {"
        "  background: {{color.background.1}}; border: 1px solid {{color.background.1}};"
        "  border-radius: 3px; color: {{color.accent.warning}};"
        "  font-size: 10px; font-weight: bold; padding: 1px 6px;"
        "}"
        "QPushButton:hover { background: {{color.background.tx}}; color: {{color.accent.warning}};"
        "                    border: 1px solid {{color.accent.warning}}; }");
    m_modeBtn->setToolTip("Cycle waveform view: Scope → Envelope → History");
    connect(m_modeBtn, &QPushButton::clicked,
            this, &StripWaveformPanel::cycleViewMode);

    // Time-window slider (1–20 s) + readout, also on the title row.
    // Adjusts how much wall-clock audio fits across the plot.
    m_windowSlider = new QSlider(Qt::Horizontal, this);
    m_windowSlider->setObjectName(QStringLiteral("stripWaveformWindowSlider"));
    m_windowSlider->setAccessibleName(QStringLiteral("Strip waveform window"));
    m_windowSlider->setRange(1, 20);
    m_windowSlider->setSingleStep(1);
    m_windowSlider->setPageStep(1);   // mouse wheel notch = ±1 sec
    m_windowSlider->setFixedWidth(120);
    m_windowSlider->setFixedHeight(14);
    applyPrimarySliderStyle(m_windowSlider, QStringLiteral("color.accent.warning"));
    m_windowSlider->setToolTip(
        tr("Waveform time window — how many seconds of audio fit across "
           "the plot.  Range 1–20 s."));
    connect(m_windowSlider, &QSlider::valueChanged,
            this, &StripWaveformPanel::applyWindowSec);

    m_windowLbl = new QLabel(this);
    m_windowLbl->setFixedWidth(28);
    m_windowLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_windowLbl, "QLabel { background: transparent; color: {{color.text.secondary}};"
        " font-size: 10px; font-weight: bold; }");

    if (look == StageLook::Light) {
        stagelight::styleChip(m_modeBtn);
        stagelight::styleSlider(m_windowSlider);
        m_windowSlider->setMinimumWidth(60);
        m_windowSlider->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }

    auto* titleRow = new QHBoxLayout;
    m_titleRow = titleRow;
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(4);
    titleRow->addWidget(titleBar, 1);
    titleRow->addWidget(m_windowSlider);
    titleRow->addWidget(m_windowLbl);
    titleRow->addWidget(m_modeBtn);
    // The scope has a fixed height, so spare room in a taller page goes
    // above the title row rather than between the row and the scope.
    root->addStretch(1);
    root->addLayout(titleRow);

    m_waveform = new WaveformWidget(WaveformWidget::Profile::Strip, this);
    // Restore the saved time window (or default to 20 s) and apply
    // it through the slider so the readout label updates in lockstep.
    const int savedSec = std::clamp(
        AppSettings::instance().value(windowSettingsKey(), "20").toInt(),
        1, 20);
    {
        QSignalBlocker b(m_windowSlider);
        m_windowSlider->setValue(savedSec);
    }
    applyWindowSec(savedSec);
    // Match the standalone WAVE applet's 25 Hz cadence. WaveformWidget is
    // QRhi-backed and shares the GUI/render thread with the panadapter; the
    // previous 90 Hz target starved waterfall rendering as this panel widened
    // (#4616).
    // The scope coalesces its own repaints — the scope tap pushes at ~125 Hz
    // and this decides how much of that reaches the screen. It was 25, so the
    // waveform ran at a fifth of the rate of the meters beside it.
    m_waveform->setRefreshRateHz(kPanelTickHz);
    // Default render path — pinned TX in the constructor so the
    // initial paint is consistent.  showForRx() flips the pin and
    // re-wires the source tap to the RX-side scope signal.
    m_waveform->setTransmitting(true);
    root->addWidget(m_waveform);

    if (look == StageLook::Light) {
        // The page's picture stands above; the scope gives way to it.
        m_waveform->setMinimumHeight(94);
    }

    applyViewMode();

    if (m_audio) {
        // TX-side tap: post-final-limiter for PC mic voice, and the
        // pre-packetization bypass waveform for digital TX paths.
        connect(m_audio, &AudioEngine::txPostChainScopeReady,
                m_waveform, [this](const QByteArray& mono, int sr) {
            if (m_side != Side::Tx || !m_waveform) return;
            // Nothing to draw into while the page is stacked behind another
            // tab, and the ring buffer would only be filled with history no
            // one saw. The scope resumes from the moment it is looked at.
            if (!m_waveform->isVisible()) return;
            m_waveform->appendScopeSamples(mono, sr, /*tx=*/true);
        });
        // RX-side tap: dedicated rxPostChainScopeReady — same 8 ms
        // throttle as the TX-side feed so the strip's RX scroll tracks
        // wall clock at short windows.  The shared scopeSamplesReady
        // signal keeps its 25 ms throttle for lower-rate consumers.
        connect(m_audio, &AudioEngine::rxPostChainScopeReady,
                m_waveform, [this](const QByteArray& mono, int sr) {
            if (m_side != Side::Rx || !m_waveform) return;
            // Nothing to draw into while the page is stacked behind another
            // tab, and the ring buffer would only be filled with history no
            // one saw. The scope resumes from the moment it is looked at.
            if (!m_waveform->isVisible()) return;
            m_waveform->appendScopeSamples(mono, sr, /*tx=*/false);
        });
    }
}

StripWaveformPanel::~StripWaveformPanel() = default;

void StripWaveformPanel::showForTx()
{
    m_side = Side::Tx;
    const QString title = QString::fromUtf8("Aetherial Waveform \xe2\x80\x94 TX");
    setWindowTitle(title);
    if (m_titleBar)
        static_cast<EditorFramelessTitleBar*>(m_titleBar)->setTitleText(title);
    if (m_waveform) m_waveform->setTransmitting(true);
    // Restore the TX-side saved zoom window.
    const int savedSec = std::clamp(
        AppSettings::instance().value(windowSettingsKey(), "20").toInt(),
        1, 20);
    if (m_windowSlider) {
        QSignalBlocker b(m_windowSlider);
        m_windowSlider->setValue(savedSec);
    }
    applyWindowSec(savedSec);
    show();
    raise();
    activateWindow();
}

void StripWaveformPanel::showForRx()
{
    m_side = Side::Rx;
    const QString title = QString::fromUtf8("Aetherial Waveform \xe2\x80\x94 RX");
    setWindowTitle(title);
    if (m_titleBar)
        static_cast<EditorFramelessTitleBar*>(m_titleBar)->setTitleText(title);
    // RX side wants the widget to render its RX buffer — flip the
    // transmitting pin off so the StripWaveform falls back to RX.
    if (m_waveform) m_waveform->setTransmitting(false);
    if (m_look == StageLook::Light) {
        // AetherRX's last page has no picture above: the scope has the room.
        auto* column = static_cast<QVBoxLayout*>(layout());
        column->setStretch(0, 0);
        m_waveform->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
        column->setStretch(column->indexOf(m_waveform), 1);
        addZoom();
    }
    // Restore the RX-side saved zoom window (independent of TX).
    const int savedSec = std::clamp(
        AppSettings::instance().value(windowSettingsKey(), "20").toInt(),
        1, 20);
    if (m_windowSlider) {
        QSignalBlocker b(m_windowSlider);
        m_windowSlider->setValue(savedSec);
    }
    applyWindowSec(savedSec);
    show();
    raise();
    activateWindow();
}

void StripWaveformPanel::addZoom()
{
    if (m_zoomSlider) { return; }
    m_titleBar->hide();

    const auto label = [this](const QString& text) {
        auto* l = new QLabel(text, this);
        ThemeManager::instance().applyStyleSheet(l, QStringLiteral(
            "QLabel { background: transparent; color: {{color.text.secondary}}; font-size: 10px; }"));
        return l;
    };
    // Range and steps as in the Waveform applet.
    m_zoomSlider = new QSlider(Qt::Horizontal, this);
    m_zoomSlider->setObjectName(QStringLiteral("stripWaveformZoomSlider"));
    m_zoomSlider->setAccessibleName(tr("Waveform zoom"));
    m_zoomSlider->setToolTip(tr("How tall the waveform is drawn. The sound doesn't change."));
    m_zoomSlider->setRange(100, 600);
    m_zoomSlider->setSingleStep(10);
    m_zoomSlider->setPageStep(50);
    m_zoomSlider->setFixedHeight(14);
    stagelight::styleSlider(m_zoomSlider);
    auto* value = new QLabel(this);
    value->setFixedWidth(32);
    value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    ThemeManager::instance().applyStyleSheet(value, QStringLiteral(
        "QLabel { background: transparent; color: {{color.text.secondary}};"
        " font-size: 10px; font-weight: bold; }"));

    for (QSlider* slider : {m_zoomSlider, m_windowSlider}) {
        slider->setMinimumWidth(60);
        slider->setMaximumWidth(QWIDGETSIZE_MAX);
        slider->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    int at = m_titleRow->indexOf(m_windowSlider);
    m_titleRow->insertWidget(at++, label(tr("Zoom")));
    m_titleRow->insertWidget(at++, m_zoomSlider, 1);
    m_titleRow->insertWidget(at++, value);
    m_titleRow->insertSpacing(at++, 10);
    m_titleRow->insertWidget(at++, label(tr("Window")));
    m_titleRow->setStretch(at, 1);
    setTabOrder(m_zoomSlider, m_windowSlider);

    const auto apply = [this, value](int percent) {
        m_waveform->setAmplitudeZoom(percent / 100.0f);
        const QString text = QStringLiteral("%1x").arg(percent / 100.0, 0, 'f', 1);
        value->setText(text);
        m_zoomSlider->setAccessibleDescription(text);  // the slider itself says 170
    };
    m_zoomSlider->setValue(rxSettings().value(QStringLiteral("zoomPercent")).toInt(170));
    apply(m_zoomSlider->value());
    connectSliderSetting(m_zoomSlider, apply, [](int percent) {
        QJsonObject settings = rxSettings();
        settings.insert(QStringLiteral("zoomPercent"), percent);
        auto& store = AppSettings::instance();
        store.setValue(kRxSettingsKey,
                       QString::fromUtf8(QJsonDocument(settings).toJson(QJsonDocument::Compact)));
        store.save();
    });
}

void StripWaveformPanel::syncControlsFromEngine()
{
    // No engine-driven controls yet — kept for API symmetry with the
    // other strip panels so the AetherialAudioStrip can iterate every
    // panel uniformly when applying a preset.
}

void StripWaveformPanel::cycleViewMode()
{
    m_modeIdx = (m_modeIdx + 1) % 3;
    applyViewMode();
}

void StripWaveformPanel::applyWindowSec(int sec)
{
    sec = std::clamp(sec, 1, 20);
    if (m_waveform) m_waveform->setZoomWindowMs(sec * 1000);
    if (m_windowLbl) m_windowLbl->setText(QString("%1 s").arg(sec));
    AppSettings::instance().setValue(windowSettingsKey(), QString::number(sec));
}

QString StripWaveformPanel::windowSettingsKey() const
{
    // Independent persistence per side so TX zoom and RX zoom don't
    // overwrite each other when the user toggles the strip mode.
    return m_side == Side::Rx
        ? QStringLiteral("AetherialStripWaveformRxWindowSec")
        : QStringLiteral("AetherialStripWaveformWindowSec");
}

void StripWaveformPanel::applyViewMode()
{
    if (!m_waveform) return;
    WaveformWidget::ViewMode mode = WaveformWidget::ViewMode::Envelope;
    QString label = "ENVELOPE";
    switch (m_modeIdx) {
        case 0: mode = WaveformWidget::ViewMode::Graph;    label = "SCOPE";    break;
        case 1: mode = WaveformWidget::ViewMode::Envelope; label = "ENVELOPE"; break;
        case 2: mode = WaveformWidget::ViewMode::Bars;     label = "HISTORY";  break;
    }
    m_waveform->setViewMode(mode);
    if (m_modeBtn) m_modeBtn->setText(label);
}

} // namespace AetherSDR
