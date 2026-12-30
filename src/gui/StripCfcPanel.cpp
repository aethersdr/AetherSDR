#include "StripCfcPanel.h"

#include "CfcView.h"
#include "EditorFramelessTitleBar.h"
#include "StageControls.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientCfc.h"
#include "core/ThemeManager.h"

#include <QCloseEvent>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QMoveEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr const char* kWindowStyle =
    "QWidget { background: {{color.background.0}}; color: {{color.text.primary}}; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 11px; }";

constexpr const char* kLabelStyle =
    "QLabel { color: {{color.canon.inkSoft}}; font-size: 10px; background: transparent; }";
constexpr const char* kTitleStyle =
    "QLabel { color: {{color.canon.inkSoft}}; font-size: 11px; font-weight: 600; "
    "background: transparent; }";

// How often the page checks whether the stage was switched.
constexpr int kStateMs = 100;

constexpr std::array<int, 4> kFftSizes{2048, 4096, 8192, 16384};
static_assert(kFftSizes.front() == ClientCfc::kMinFftSize && kFftSizes.back() == ClientCfc::kMaxFftSize);

int fftIndex(int size)
{
    for (std::size_t i = 0; i < kFftSizes.size(); ++i) {
        if (kFftSizes[i] == size) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

QDoubleSpinBox* makeSpin(double lo, double hi, double step, int decimals, const QString& suffix,
                         const QString& name)
{
    auto* spin = new QDoubleSpinBox;
    spin->setRange(lo, hi);
    spin->setSingleStep(step);
    spin->setDecimals(decimals);
    spin->setSuffix(suffix);
    spin->setAccessibleName(name);
    spin->setKeyboardTracking(false);
    spin->setMinimumWidth(56);
    spin->setFixedHeight(22);
    spin->setAlignment(Qt::AlignCenter);
    stagelight::styleField(spin);
    return spin;
}

QLabel* makeLabel(const QString& text, const char* style)
{
    auto* label = new QLabel(text);
    ThemeManager::instance().applyStyleSheet(label, style);
    return label;
}

}  // namespace

StripCfcPanel::StripCfcPanel(AudioEngine* engine, QWidget* parent)
    : QWidget(parent)
    , m_audio(engine)
{
    const QString title = QString::fromUtf8("Aetherial CFC \xe2\x80\x94 TX");
    setWindowTitle(title);
    ThemeManager::instance().applyStyleSheet(this, kWindowStyle);
    resize(620, 360);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 0, 12, 10);
    root->setSpacing(8);

    auto* titleBar = new EditorFramelessTitleBar;
    titleBar->setTitleText(title);
    root->addWidget(titleBar);

    m_view = new CfcView;
    m_view->setAccessibleName(tr("Your voice under the CFC curves"));
    m_curve = m_view->curve();
    root->addWidget(m_view, 1);

    // The chosen band, here or in the picture.
    auto* bandRow = new QHBoxLayout;
    bandRow->setSpacing(6);
    const auto field = [bandRow](const QString& name, QWidget* control, int stretch = 0) {
        auto* column = new QVBoxLayout;
        column->setSpacing(2);
        column->addWidget(makeLabel(name, kLabelStyle));
        column->addWidget(control);
        bandRow->addLayout(column, stretch);
    };
    m_band = new QSpinBox;
    m_band->setAccessibleName(tr("Band"));
    m_band->setToolTip(tr("The band whose values stand beside this"));
    m_band->setFixedHeight(22);
    m_band->setFixedWidth(72);
    m_band->setAlignment(Qt::AlignCenter);
    m_band->setKeyboardTracking(false);
    stagelight::styleField(m_band);
    field(tr("Band"), m_band);
    m_add = new QPushButton(QStringLiteral("+"));
    m_add->setAccessibleName(tr("Add band"));
    m_add->setToolTip(tr("Adds a band between this one and the next"));
    m_remove = new QPushButton(QStringLiteral("\u2212"));
    m_remove->setAccessibleName(tr("Remove band"));
    m_remove->setToolTip(tr("Removes this band"));
    for (QPushButton* button : {m_add, m_remove}) {
        button->setFixedSize(24, 22);
        stagelight::styleChip(button);
        bandRow->addWidget(button, 0, Qt::AlignBottom);
    }
    m_hz = makeSpin(ClientCfc::kMinHz, ClientCfc::kMaxHz, 10.0, 0, tr(" Hz"), tr("Band frequency"));
    m_comp = makeSpin(0.0, ClientCfc::kMaxCompDb, 0.5, 1, tr(" dB"), tr("Band compression"));
    m_eq = makeSpin(-ClientCfc::kMaxEqDb, ClientCfc::kMaxEqDb, 0.5, 1, tr(" dB"),
                    tr("Band post-EQ"));
    field(tr("Frequency"), m_hz, 1);
    field(tr("Compression"), m_comp, 1);
    field(tr("Post-EQ"), m_eq, 1);
    root->addLayout(bandRow);

    // In the order the voice meets them.
    auto* row = new QHBoxLayout;
    row->setSpacing(6);
    const auto makeKnob = [](const QString& label, float lo, float hi) {
        auto* k = new LightKnob(label);
        k->setMinimumWidth(60);
        k->setMaximumWidth(80);
        k->setCenterLabelMode(true);
        k->setRange(lo, hi);
        k->setDefault(0.0f);
        k->setValueFromNorm([lo, hi](float n) { return lo + n * (hi - lo); });
        k->setNormFromValue([lo, hi](float v) { return (v - lo) / (hi - lo); });
        k->setLabelFormat([](float v) { return QString::number(v, 'f', 1) + " dB"; });
        return k;
    };
    m_precomp = makeKnob(tr("Pre-comp"), 0.0f, ClientCfc::kMaxPrecompDb);
    m_postGain = makeKnob(tr("Post"), -ClientCfc::kMaxPostGainDb, ClientCfc::kMaxPostGainDb);
    m_precomp->setToolTip(tr("Lowers the dashed line at every pitch alike, so that more of the voice "
                             "is held back"));
    m_postEq = new QPushButton(tr("Post-EQ"));
    m_postEq->setCheckable(true);
    m_postEq->setFixedHeight(22);
    stagelight::styleToggle(m_postEq);
    m_postEq->setMinimumWidth(64);
    m_postEq->setToolTip(tr("Apply the post-EQ curve and the Post gain after compression"));
    row->addWidget(m_precomp);
    row->addWidget(m_postEq);
    row->addWidget(m_postGain);

    auto* fftColumn = new QVBoxLayout;
    fftColumn->setSpacing(2);
    m_fft = new QSlider(Qt::Horizontal);
    m_fft->setRange(0, static_cast<int>(kFftSizes.size()) - 1);
    m_fft->setPageStep(1);
    m_fft->setTickPosition(QSlider::TicksBelow);
    m_fft->setTickInterval(1);
    m_fft->setAccessibleName(tr("CFC FFT size"));
    m_fft->setToolTip(tr("Larger FFTs resolve frequency more finely and add more delay. Transmit stays "
                         "on that much longer when you release PTT, so the last word gets out."));
    stagelight::styleSlider(m_fft);
    m_fftLabel = makeLabel(QString(), kTitleStyle);
    m_holdLabel = makeLabel(QString(), kLabelStyle);
    m_holdLabel->setWordWrap(true);
    fftColumn->addStretch();
    fftColumn->addWidget(m_fftLabel);
    fftColumn->addWidget(m_fft);
    fftColumn->addWidget(m_holdLabel);
    fftColumn->addStretch();
    row->addSpacing(8);
    row->addLayout(fftColumn, 1);
    root->addLayout(row);

    connect(m_curve, &ClientCfcCurveWidget::bandsEdited, this,
            [this](const std::vector<ClientCfc::Band>& bands) {
        if (auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr) {
            cfc->setBands(bands);
            m_audio->saveClientCfcSettings();  // and its signal shows them in the fields
        }
    });
    connect(m_curve, &ClientCfcCurveWidget::selectedBandChanged, this,
            [this](int) { showSelectedBand(); });
    connect(m_band, &QSpinBox::valueChanged, this,
            [this](int band) { m_curve->setSelectedBand(band - 1); });
    connect(m_add, &QPushButton::clicked, this, &StripCfcPanel::addBand);
    connect(m_remove, &QPushButton::clicked, this,
            [this] { m_curve->removeBand(m_curve->selectedBand()); });
    for (QDoubleSpinBox* spin : {m_hz, m_comp, m_eq}) {
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this](double) { editSelectedBand(); });
    }
    const auto wireKnob = [this](ClientCompKnob* knob, void (ClientCfc::*setter)(float)) {
        connect(knob, &ClientCompKnob::valueChanged, this, [this, setter](float v) {
            // Local object operands: see VfoWidget::buildTabContent (#6724).
            if (auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr) {
                (cfc->*setter)(v);
                m_audio->saveClientCfcSettings();
            }
            m_view->syncSettings();
        });
    };
    wireKnob(m_precomp, &ClientCfc::setPrecompDb);
    wireKnob(m_postGain, &ClientCfc::setPostGainDb);
    connect(m_postEq, &QPushButton::toggled, this, [this](bool on) {
        if (auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr) {
            cfc->setPostEqEnabled(on);
            m_audio->saveClientCfcSettings();
        }
        m_curve->setPostEqActive(on);
        m_view->syncSettings();
    });
    connect(m_fft, &QSlider::valueChanged, this, [this](int index) {
        const int size = kFftSizes[static_cast<std::size_t>(index)];
        updateFftLabel(size);
        if (auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr) {
            cfc->setFftSize(size);
            m_audio->saveClientCfcSettings();
        }
    });

    m_stateTimer = new QTimer(this);
    m_stateTimer->setInterval(kStateMs);
    connect(m_stateTimer, &QTimer::timeout, this, &StripCfcPanel::refreshPicture);

    if (m_audio) {
        m_view->setCfc(m_audio->clientCfcTx());
    }
    syncControlsFromEngine();
    if (m_audio) {
        connect(m_audio, &AudioEngine::clientCfcStateChanged, this,
                &StripCfcPanel::syncControlsFromEngine);
    }
}

QString StripCfcPanel::purpose()
{
    return tr("Compresses each part of the voice's spectrum along a curve you draw");
}

StripCfcPanel::~StripCfcPanel()
{
    if (auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr) {
        cfc->setCompressionDisplayEnabled(false);
    }
}

void StripCfcPanel::showForTx()
{
    syncControlsFromEngine();
    restoreGeometryFromSettings();
    show();
    raise();
    activateWindow();
}

void StripCfcPanel::syncControlsFromEngine()
{
    auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr;
    if (!cfc) {
        return;
    }
    m_syncing = true;
    m_curve->setBands(cfc->bands());
    m_curve->setPostEqActive(cfc->postEqEnabled());
    {
        const QSignalBlocker b1(m_precomp);
        const QSignalBlocker b2(m_postGain);
        const QSignalBlocker b3(m_postEq);
        const QSignalBlocker b4(m_fft);
        m_precomp->setValue(cfc->precompDb());
        m_postGain->setValue(cfc->postGainDb());
        m_postEq->setChecked(cfc->postEqEnabled());
        m_fft->setValue(fftIndex(cfc->fftSize()));
    }
    // Adjustable either way, so it can be set before Post-EQ is turned on.
    const QString note = cfc->postEqEnabled()
        ? tr("Gain after the post-EQ")
        : tr("Gain after the post-EQ; takes effect when Post-EQ is on");
    m_postGain->setToolTip(note);
    m_postGain->setAccessibleDescription(note);
    updateFftLabel(cfc->fftSize());
    if (m_curve->selectedBand() < 0) {
        m_curve->setSelectedBand(0);
    }
    showSelectedBand();
    m_syncing = false;
    refreshPicture();
}

void StripCfcPanel::showSelectedBand()
{
    const auto& bands = m_curve->bands();
    const int index = m_curve->selectedBand();
    const bool valid = index >= 0 && index < static_cast<int>(bands.size());
    const QSignalBlocker b1(m_hz);
    const QSignalBlocker b2(m_comp);
    const QSignalBlocker b3(m_eq);
    const QSignalBlocker b4(m_band);
    const auto count = static_cast<int>(bands.size());
    m_band->setEnabled(valid);
    m_band->setRange(valid ? 1 : 0, count);
    m_band->setSuffix(tr(" of %1").arg(count));
    m_band->setValue(index + 1);
    m_add->setEnabled(valid && count < ClientCfc::kMaxBands);
    m_remove->setEnabled(valid && count > ClientCfc::kMinBands);
    m_hz->setEnabled(valid);
    m_comp->setEnabled(valid);
    m_eq->setEnabled(valid);
    if (!valid) {
        return;
    }
    const ClientCfc::Band& b = bands[static_cast<std::size_t>(index)];
    m_hz->setValue(b.hz);
    m_comp->setValue(b.compDb);
    m_eq->setValue(b.eqDb);
}

void StripCfcPanel::editSelectedBand()
{
    auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr;
    const int index = m_curve->selectedBand();
    auto bands = m_curve->bands();
    if (m_syncing || !cfc || index < 0 || index >= static_cast<int>(bands.size())) {
        return;
    }
    ClientCfc::Band& b = bands[static_cast<std::size_t>(index)];
    b.hz = static_cast<float>(m_hz->value());
    b.compDb = static_cast<float>(m_comp->value());
    b.eqDb = static_cast<float>(m_eq->value());
    cfc->setBands(bands);
    m_audio->saveClientCfcSettings();
}

void StripCfcPanel::addBand()
{
    // Halfway along the axis to the next band; from the last one, to the one
    // before it.
    const auto& bands = m_curve->bands();
    const int index = m_curve->selectedBand();
    if (index < 0 || bands.size() < 2) {
        return;
    }
    const std::size_t left = std::min(static_cast<std::size_t>(index), bands.size() - 2);
    m_curve->addBand(std::sqrt(static_cast<double>(bands[left].hz)
                               * static_cast<double>(bands[left + 1].hz)));
}

void StripCfcPanel::refreshPicture()
{
    const auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr;
    if (!cfc) {
        return;
    }
    const bool on = cfc->isEnabled();
    m_view->setRunning(on);
    m_view->syncSettings();
    refreshHold();
    m_precomp->setLit(on);
    m_postGain->setLit(on && cfc->postEqEnabled());
}

void StripCfcPanel::updateFftLabel(int fftSize)
{
    const double ms = fftSize * 1000.0 / 48000.0;
    m_fftLabel->setText(tr("FFT %1 \xc2\xb7 adds %2 ms").arg(fftSize).arg(std::lround(ms)));
    refreshHold();
}

void StripCfcPanel::refreshHold()
{
    const auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr;
    const int ms = AudioEngine::voiceTailMsFor(kFftSizes[static_cast<std::size_t>(m_fft->value())]);
    m_holdLabel->setText((cfc && cfc->isEnabled() ? tr("Transmit stays on %1 ms longer")
                                                  : tr("When on, transmit stays on %1 ms longer"))
                             .arg(ms));
}

void StripCfcPanel::saveGeometryToSettings()
{
    AppSettings::instance().setValue("StripCfcPanelGeometry", saveGeometry().toBase64());
}

void StripCfcPanel::restoreGeometryFromSettings()
{
    const QByteArray geom = QByteArray::fromBase64(
        AppSettings::instance().value("StripCfcPanelGeometry", "").toByteArray());
    if (!geom.isEmpty()) {
        m_restoring = true;
        restoreGeometry(geom);
        m_restoring = false;
    }
}

void StripCfcPanel::closeEvent(QCloseEvent* ev)
{
    saveGeometryToSettings();
    QWidget::closeEvent(ev);
}

void StripCfcPanel::moveEvent(QMoveEvent* ev)
{
    QWidget::moveEvent(ev);
    if (!m_restoring) {
        saveGeometryToSettings();
    }
}

void StripCfcPanel::resizeEvent(QResizeEvent* ev)
{
    QWidget::resizeEvent(ev);
    if (!m_restoring) {
        saveGeometryToSettings();
    }
}

void StripCfcPanel::showEvent(QShowEvent* ev)
{
    QWidget::showEvent(ev);
    if (auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr) {
        cfc->setCompressionDisplayEnabled(true);
    }
    refreshPicture();
    m_stateTimer->start();
}

void StripCfcPanel::hideEvent(QHideEvent* ev)
{
    QWidget::hideEvent(ev);
    m_stateTimer->stop();
    if (auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr) {
        cfc->setCompressionDisplayEnabled(false);
    }
}

}  // namespace AetherSDR
