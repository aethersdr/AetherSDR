#include "StripTubePanel.h"
#include "PanelTick.h"
#include "ClientCompKnob.h"
#include "ClientLevelMeter.h"
#include "ClientTubeCurveWidget.h"
#include "EditorFramelessTitleBar.h"
#include "Theme.h"
#include "TubeView.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientTube.h"

#include <QButtonGroup>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QMoveEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QTimer>
#include <QSlider>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr int kDefaultWidth  = 720;
constexpr int kDefaultHeight = 360;

constexpr const char* kWindowStyle =
    "QWidget { background: {{color.background.0}}; color: {{color.text.primary}}; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 11px; }";

const QString kModelStyle = QStringLiteral(
    "QPushButton {"
    "  background: {{color.background.1}}; border: 1px solid {{color.border.strong}}; border-radius: 3px;"
    "  color: {{color.text.secondary}}; font-size: 11px; font-weight: bold;"
    "  padding: 3px 10px; min-width: 26px;"
    "}"
    "QPushButton:hover { background: {{color.background.2}}; }"
    "QPushButton:checked {"
    "  background: {{color.background.tx}}; color: {{color.meter.gainReduction}}; border: 1px solid {{color.meter.gainReduction}};"
    "}");

} // namespace

StripTubePanel::StripTubePanel(AudioEngine* engine, QWidget* parent, StageLook look)
    : QWidget(parent)
    , m_audio(engine)
    , m_look(look)
{
    const bool light = m_look == StageLook::Light;
    setWindowTitle("Aetherial Dynamic Tube Pre-Amp");
    AetherSDR::ThemeManager::instance().applyStyleSheet(this, kWindowStyle);
    resize(kDefaultWidth, kDefaultHeight);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 0, 8, 8);
    root->setSpacing(6);

    auto* titleBar = new EditorFramelessTitleBar;
    m_titleBar = titleBar;
    root->addWidget(titleBar);

    // Bypass moved to the CHAIN widget's single-click gesture.
    // Exclusive model group — buttons are created below in the Tone/Bias
    // row, but the group owner lives here so the change signal can be
    // wired in one place regardless of button placement.
    m_modelGroup = new QButtonGroup(this);
    m_modelGroup->setExclusive(true);
    connect(m_modelGroup, &QButtonGroup::idToggled, this,
            [this](int id, bool checked) {
        if (checked) applyModel(id);
    });

    // The page reads the way the gate and compressor editors' do: a toolbar
    // of switches along the top, the display filling everything under it, and
    // every knob in one row at the foot. The old shape — a knob column down
    // each side of the curve, with Tone, Bias and a vertical A/B/C stack
    // crammed into a strip beneath it — pinched the curve from both sides and
    // still had no room left for the knob labels.
    auto* toolbar = new QHBoxLayout;
    toolbar->setSpacing(8);

    // RN2 — the mic denoiser. It runs ahead of every chain stage, so the tube
    // (the preamp, at the head of AetherTX's chain) colors denoised audio. It
    // replaced the TX gate, whose page it used to sit on. TX only: showForTx()
    // reveals it; RX has its own RN2 toggle elsewhere. (#2813)
    m_rn2Btn = new QPushButton(QStringLiteral("RN2"));
    m_rn2Btn->setObjectName(QStringLiteral("aetherTxRn2"));
    m_rn2Btn->setAccessibleName(tr("Microphone noise reduction"));
    m_rn2Btn->setCheckable(true);
    m_rn2Btn->setFixedHeight(22);
    m_rn2Btn->setVisible(false);
    m_rn2Btn->setToolTip(tr(
        "RNNoise neural denoiser on the mic input. Runs first, before the tube "
        "and every other stage, so noise is removed before anything can "
        "amplify it. Voice modes only: digital modes (RADE, DAX, RTTY, FT8, "
        "FDV, CW) bypass it. Saved per AetherTX profile, and switched off by "
        "BYPASS with every other voice stage."));
    m_rn2Btn->setAccessibleDescription(m_rn2Btn->toolTip());
    const auto styleSwitch = [light](QPushButton* btn) {
        if (light) {
            stagelight::styleToggle(btn);
        } else {
            AetherSDR::ThemeManager::instance().applyStyleSheet(btn, kModelStyle);
        }
    };
    styleSwitch(m_rn2Btn);
    connect(m_rn2Btn, &QPushButton::toggled, this, [this](bool on) {
        // The engine is the single source of truth; it emits
        // rn2TxEnabledChanged for any other observer.
        if (m_audio && m_side == Side::Tx) m_audio->setRn2TxEnabled(on);
    });
    toolbar->addWidget(m_rn2Btn);
    if (m_audio) {
        // Follow the engine at once: a refused enable (RNNoise unavailable),
        // a profile load or the gate migration must not wait for the poll,
        // which only runs while this page is on screen.
        connect(m_audio, &AudioEngine::rn2TxEnabledChanged, this, [this](bool on) {
            if (m_side == Side::Tx && m_rn2Btn->isChecked() != on) {
                const QSignalBlocker block(m_rn2Btn);
                m_rn2Btn->setChecked(on);
            }
        });
    }

    toolbar->addWidget(new QLabel("Model:"));
    {
        const auto addModelBtn = [&](const QString& label, int idx) {
            auto* btn = new QPushButton(label);
            btn->setObjectName(QStringLiteral("tubeModel") + label);
            btn->setCheckable(true);
            styleSwitch(btn);
            btn->setFixedHeight(22);
            m_modelGroup->addButton(btn, idx);
            toolbar->addWidget(btn);
            return btn;
        };
        m_modelA = addModelBtn("A", 0);
        m_modelB = addModelBtn("B", 1);
        m_modelC = addModelBtn("C", 2);
    }

    toolbar->addStretch(light ? 0 : 1);

    // Dry/Wet is the mix, not a shaping control: it reads as a slider at the
    // right-hand end of the toolbar, where the gate puts Peek and the
    // compressor its ceiling. The reading sits beside it because a slider
    // cannot say "100 %".
    toolbar->addWidget(new QLabel("Dry/Wet:"));

    m_dryWet = new QSlider(Qt::Horizontal);
    m_dryWet->setObjectName(QStringLiteral("tubeDryWetSlider"));
    m_dryWet->setAccessibleName(QStringLiteral("Tube dry/wet mix"));
    m_dryWet->setRange(0, 100);
    m_dryWet->setPageStep(10);
    // Twice the gate's Peek width: Peek has five stops, this has a hundred,
    // so it earns the travel.
    if (light) {
        m_dryWet->setMinimumWidth(60);
        m_dryWet->setMaximumWidth(240);
    } else {
        m_dryWet->setFixedWidth(240);
    }
    m_dryWet->setToolTip(
        "Dry/Wet: how much of the saturated signal is blended back over "
        "the clean one. 100 % is fully saturated.");
    if (light) {
        stagelight::styleSlider(m_dryWet);
    } else {
        applyPrimarySliderStyle(m_dryWet);
    }
    toolbar->addWidget(m_dryWet, light ? 1 : 0);

    m_dryWetValue = new QLabel;
    m_dryWetValue->setFixedWidth(42);
    m_dryWetValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    toolbar->addWidget(m_dryWetValue);

    // Seed before wiring: setValue() during construction would otherwise
    // write the default straight back into the engine and persist it.
    m_dryWet->setValue(100);
    m_dryWetValue->setText(QStringLiteral("100 %"));

    connect(m_dryWet, &QSlider::valueChanged, this, [this](int pct) {
        if (m_dryWetValue)
            m_dryWetValue->setText(QString::number(pct) + " %");
        applyDryWet(float(pct) / 100.0f);
    });

    // ── Body: curve | output meter ──────────────────────────────────
    auto* body = new QHBoxLayout;
    body->setSpacing(12);

    if (light) {
        m_view = new TubeView;
        m_view->setAccessibleName(tr("Tube picture"));
        body->addWidget(m_view, 1);
    } else {
        m_curve = new ClientTubeCurveWidget;
        m_curve->setCompactMode(false);
        m_curve->setMinimumHeight(180);
        body->addWidget(m_curve, 1);
    }

    // Output level meter — far-right column, mirrors the EQ editor. It keeps
    // its default Expanding policy and fills the full column on both sides.
    m_outMeter = light ? new LightLevelMeter : new ClientLevelMeter;
    {
        auto* meterCol = new QVBoxLayout;
        meterCol->setContentsMargins(0, 0, 0, 0);
        meterCol->setSpacing(4);
        meterCol->addWidget(m_outMeter, 1);
        body->addLayout(meterCol);
    }

    // ── Foot: every knob in one row ─────────────────────────────────
    auto* knobs = new QHBoxLayout;
    knobs->setSpacing(light ? 4 : 8);

    const auto makeKnob = [&](const QString& label) {
        if (m_look == StageLook::Light) {
            auto* light = new LightKnob(label);
            m_lightKnobs.push_back(light);
            knobs->addWidget(light, 1);
            return static_cast<ClientCompKnob*>(light);
        }
        auto* k = new ClientCompKnob;
        k->setCenterLabelMode(true);
        k->setLabel(label);
        k->setFixedSize(76, 76);
        knobs->addWidget(k, 0, Qt::AlignHCenter);
        return k;
    };

    m_drive = makeKnob("Drive");
    m_drive->setRange(0.0f, 24.0f);
    m_drive->setDefault(0.0f);
    m_drive->setValueFromNorm([](float n) { return n * 24.0f; });
    m_drive->setNormFromValue([](float v) { return v / 24.0f; });
    m_drive->setLabelFormat([](float v) {
        return QString::number(v, 'f', 2) + " dB";
    });
    connect(m_drive, &ClientCompKnob::valueChanged,
            this, &StripTubePanel::applyDrive);

    m_tone = makeKnob("Tone");
    m_tone->setRange(-1.0f, 1.0f);
    m_tone->setDefault(0.0f);
    m_tone->setValueFromNorm([](float n) { return -1.0f + n * 2.0f; });
    m_tone->setNormFromValue([](float v) { return (v + 1.0f) / 2.0f; });
    m_tone->setLabelFormat([](float v) {
        return QString::number(v, 'f', 2);
    });
    connect(m_tone, &ClientCompKnob::valueChanged,
            this, &StripTubePanel::applyTone);

    m_bias = makeKnob("Bias");
    m_bias->setRange(0.0f, 1.0f);
    m_bias->setDefault(0.0f);
    m_bias->setValueFromNorm([](float n) { return n; });
    m_bias->setNormFromValue([](float v) { return v; });
    m_bias->setLabelFormat([](float v) {
        return QString::number(static_cast<int>(v * 100.0f + 0.5f)) + " %";
    });
    connect(m_bias, &ClientCompKnob::valueChanged,
            this, &StripTubePanel::applyBias);

    m_envelope = makeKnob("Envelope");
    m_envelope->setRange(-1.0f, 1.0f);
    m_envelope->setDefault(0.0f);
    m_envelope->setValueFromNorm([](float n) { return -1.0f + n * 2.0f; });
    m_envelope->setNormFromValue([](float v) { return (v + 1.0f) / 2.0f; });
    m_envelope->setLabelFormat([](float v) {
        const int pct = static_cast<int>(v * 100.0f + (v >= 0 ? 0.5f : -0.5f));
        return QString::number(pct) + " %";
    });
    connect(m_envelope, &ClientCompKnob::valueChanged,
            this, &StripTubePanel::applyEnvelope);


    m_release = makeKnob("Release");
    m_release->setRange(10.0f, 500.0f);
    m_release->setDefault(35.0f);
    m_release->setValueFromNorm([](float n) {
        return 10.0f * std::pow(50.0f, n);
    });
    m_release->setNormFromValue([](float v) {
        return std::log(std::max(10.0f, v) / 10.0f) / std::log(50.0f);
    });
    m_release->setLabelFormat([](float v) {
        // One decimal, not two: "35.00 ms" is wider than the knob and lost
        // its leading digit to the clip. Same rule the gate's release uses.
        return QString::number(v, 'f', v < 100.0f ? 1 : 0) + " ms";
    });
    connect(m_release, &ClientCompKnob::valueChanged,
            this, &StripTubePanel::applyRelease);

    m_output = makeKnob("Output");
    m_output->setRange(-24.0f, 12.0f);
    m_output->setDefault(0.0f);
    m_output->setValueFromNorm([](float n) { return -24.0f + n * 36.0f; });
    m_output->setNormFromValue([](float v) { return (v + 24.0f) / 36.0f; });
    m_output->setLabelFormat([](float v) {
        return QString::number(v, 'f', 2) + " dB";
    });
    connect(m_output, &ClientCompKnob::valueChanged,
            this, &StripTubePanel::applyOutput);

    root->addLayout(toolbar);
    root->addLayout(body, 1);
    root->addLayout(knobs);

    bindPicture();

    syncControlsFromEngine();

    m_syncTimer = new QTimer(this);
    m_syncTimer->setInterval(kPanelTickMs);
    connect(m_syncTimer, &QTimer::timeout,
            this, &StripTubePanel::syncControlsFromEngine);
}

StripTubePanel::~StripTubePanel() = default;

ClientTube* StripTubePanel::tube() const
{
    if (!m_audio) return nullptr;
    return m_side == Side::Rx ? m_audio->clientTubeRx()
                              : m_audio->clientTubeTx();
}

void StripTubePanel::bindPicture()
{
    if (!tube()) return;
    if (m_curve) m_curve->setTube(tube());
    if (m_view) {
        m_view->setTube(tube());
        m_view->setReceiving(m_side == Side::Rx);
    }
}

void StripTubePanel::refreshPicture()
{
    if (m_curve) m_curve->update();
    if (!m_view || !tube()) return;
    m_view->setRunning(tube()->isEnabled());
    m_view->syncSettings();
    for (LightKnob* knob : m_lightKnobs) knob->setLit(tube()->isEnabled());
}

bool StripTubePanel::isLive()
{
    // The meters keep their last reading when the stage stops being called:
    // bypassed, or no microphone. The Classic look has always shown it.
    if (m_look == StageLook::Classic) return true;
    const quint32 updates = tube()->liveUpdates();
    m_quietTicks = updates != m_lastUpdates ? 0 : m_quietTicks + 1;
    m_lastUpdates = updates;
    return m_quietTicks * kPanelTickMs < 200;
}

void StripTubePanel::saveTubeSettings() const
{
    if (!m_audio) return;
    if (m_side == Side::Rx) m_audio->saveClientTubeRxSettings();
    else                    m_audio->saveClientTubeSettings();
}

void StripTubePanel::showForTx()
{
    m_side = Side::Tx;
    m_rn2Btn->setVisible(true);
    bindPicture();
    const QString title = QString::fromUtf8(
        "Aetherial Dynamic Tube Pre-Amp \xe2\x80\x94 TX");
    if (m_titleBar)
        static_cast<EditorFramelessTitleBar*>(m_titleBar)->setTitleText(title);
    setWindowTitle(title);
    syncControlsFromEngine();
    restoreGeometryFromSettings();
    show();
    raise();
    activateWindow();
    // Deliberately does not start the poll: showEvent does that, and only
    // when the widget is actually on screen. Starting it here ran it from
    // construction for a panel that was never shown — and a widget that has
    // never been shown never gets a hideEvent to stop it again (see
    // PanelTick.h).
}

void StripTubePanel::showForRx()
{
    m_side = Side::Rx;
    m_rn2Btn->setVisible(false);
    bindPicture();
    const QString title = QString::fromUtf8(
        "Aetherial Dynamic Tube Pre-Amp \xe2\x80\x94 RX");
    if (m_titleBar)
        static_cast<EditorFramelessTitleBar*>(m_titleBar)->setTitleText(title);
    setWindowTitle(title);
    syncControlsFromEngine();
    restoreGeometryFromSettings();
    show();
    raise();
    activateWindow();
    // Deliberately does not start the poll: showEvent does that, and only
    // when the widget is actually on screen. Starting it here ran it from
    // construction for a panel that was never shown — and a widget that has
    // never been shown never gets a hideEvent to stop it again (see
    // PanelTick.h).
}

void StripTubePanel::syncControlsFromEngine()
{
    if (!m_audio || !tube()) return;
    ClientTube* t = tube();
    m_restoring = true;

    if (m_side == Side::Tx && m_rn2Btn->isChecked() != m_audio->rn2TxEnabled()) {
        const QSignalBlocker block(m_rn2Btn);
        m_rn2Btn->setChecked(m_audio->rn2TxEnabled());
    }

    {
        const int idx = static_cast<int>(t->model());
        QPushButton* btn = (idx == 1) ? m_modelB
                          : (idx == 2) ? m_modelC
                          : m_modelA;
        QSignalBlocker b(m_modelGroup);
        btn->setChecked(true);
    }
    { QSignalBlocker b(m_drive);    m_drive->setValue(t->driveDb()); }
    { QSignalBlocker b(m_bias);     m_bias->setValue(t->biasAmount()); }
    { QSignalBlocker b(m_tone);     m_tone->setValue(t->tone()); }
    { QSignalBlocker b(m_output);   m_output->setValue(t->outputGainDb()); }
    setDryWetMix(t->dryWet());
    { QSignalBlocker b(m_envelope); m_envelope->setValue(t->envelopeAmount()); }
    { QSignalBlocker b(m_release);  m_release->setValue(t->releaseMs()); }

    if (m_outMeter) m_outMeter->setPeakDb(isLive() ? t->outputPeakDb() : -120.0f);
    refreshPicture();

    m_restoring = false;
}

void StripTubePanel::setDryWetMix(float mix)
{
    if (!m_dryWet) return;
    const int pct = std::clamp(static_cast<int>(std::lround(mix * 100.0f)), 0, 100);
    if (m_dryWet->value() == pct) return;
    QSignalBlocker b(m_dryWet);
    m_dryWet->setValue(pct);
    // A blocked setValue() skips the lambda that owns the reading.
    if (m_dryWetValue) m_dryWetValue->setText(QString::number(pct) + " %");
}

void StripTubePanel::applyModel(int idx)
{
    if (m_restoring || !m_audio) return;
    tube()->setModel(
        idx == 1 ? ClientTube::Model::B :
        idx == 2 ? ClientTube::Model::C :
                   ClientTube::Model::A);
    saveTubeSettings();
    refreshPicture();
}

void StripTubePanel::applyDrive(float db)
{
    if (m_restoring || !m_audio) return;
    tube()->setDriveDb(db);
    saveTubeSettings();
    refreshPicture();
}

void StripTubePanel::applyBias(float v)
{
    if (m_restoring || !m_audio) return;
    tube()->setBiasAmount(v);
    saveTubeSettings();
    refreshPicture();
}

void StripTubePanel::applyTone(float v)
{
    if (m_restoring || !m_audio) return;
    tube()->setTone(v);
    saveTubeSettings();
}

void StripTubePanel::applyOutput(float db)
{
    if (m_restoring || !m_audio) return;
    tube()->setOutputGainDb(db);
    saveTubeSettings();
}

void StripTubePanel::applyDryWet(float v)
{
    if (m_restoring || !m_audio) return;
    tube()->setDryWet(v);
    saveTubeSettings();
}

void StripTubePanel::applyEnvelope(float v)
{
    if (m_restoring || !m_audio) return;
    tube()->setEnvelopeAmount(v);
    saveTubeSettings();
}


void StripTubePanel::applyRelease(float ms)
{
    if (m_restoring || !m_audio) return;
    tube()->setReleaseMs(ms);
    saveTubeSettings();
}

void StripTubePanel::saveGeometryToSettings()
{
    if (m_restoring) return;
    AppSettings::instance().setValue(
        "StripTubePanelGeometry",
        QString::fromLatin1(saveGeometry().toBase64()));
}

void StripTubePanel::restoreGeometryFromSettings()
{
    m_restoring = true;
    const QString b64 = AppSettings::instance()
        .value("StripTubePanelGeometry", "").toString();
    if (!b64.isEmpty()) {
        restoreGeometry(QByteArray::fromBase64(b64.toLatin1()));
    }
    m_restoring = false;
}

void StripTubePanel::closeEvent(QCloseEvent* ev)
{ saveGeometryToSettings(); QWidget::closeEvent(ev); }
void StripTubePanel::moveEvent(QMoveEvent* ev)
{ saveGeometryToSettings(); QWidget::moveEvent(ev); }
void StripTubePanel::resizeEvent(QResizeEvent* ev)
{ saveGeometryToSettings(); QWidget::resizeEvent(ev); }
void StripTubePanel::showEvent(QShowEvent* ev)
{
    QWidget::showEvent(ev);
    if (m_syncTimer) m_syncTimer->start();
}

void StripTubePanel::hideEvent(QHideEvent* ev)
{
    saveGeometryToSettings();
    // Stacked behind another tab, or the window closed: stop polling.
    if (m_syncTimer) m_syncTimer->stop();
    QWidget::hideEvent(ev);
}

} // namespace AetherSDR
