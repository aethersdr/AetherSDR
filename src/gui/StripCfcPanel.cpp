#include "StripCfcPanel.h"

#include "CfcView.h"
#include "EditorFramelessTitleBar.h"
#include "StageControls.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientCfc.h"
#include "core/ThemeManager.h"

#include <QCloseEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QMoveEvent>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QSignalBlocker>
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
// The band selector, as Multiband's chosen band. Its own buttons take no room:
// with NoButtons a style sheet hides the figure.
constexpr const char* kBandStyle =
    "QSpinBox { background: {{color.canon.nested}}; color: {{color.canon.cyan}}; "
    "border: 1px solid {{color.canon.cyan}}; border-radius: 6px; font-size: 10px; font-weight: 600; "
    "selection-background-color: {{color.canon.cyan}}; selection-color: {{color.canon.onAccent}}; }"
    "QSpinBox::up-button, QSpinBox::down-button { width: 0; height: 0; border: none; }"
    "QSpinBox:focus { border: 2px solid {{color.canon.ink}}; }"
    "QSpinBox:disabled { color: {{color.canon.muted}}; border-color: {{color.canon.line}}; }";

constexpr int kKnobGap = 4;     // as on the Multiband page
constexpr int kGroupGap = 8;    // between the band's knobs and the others
constexpr int kUnderButtons = 9; // room for the line
constexpr int kWordedDelayWidth = 450; // from here the word fits over its knob
constexpr int kOverButtons = 14; // keeps the picture's height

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

int fftSizeAt(float position)
{
    const auto last = static_cast<int>(kFftSizes.size()) - 1;
    return kFftSizes[static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(position)), 0, last))];
}

// A chip whose sign is drawn, as large in every font.
class SignButton final : public QPushButton {
public:
    enum class Sign { Minus, Previous, Next, Plus };
    SignButton(Sign sign, QWidget* parent)
        : QPushButton(parent)
        , m_sign(sign)
    {
    }

protected:
    void paintEvent(QPaintEvent* ev) override
    {
        QPushButton::paintEvent(ev);
        const stagelight::Palette c = stagelight::paletteFor(this);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor ink = !isEnabled() ? stagelight::withAlpha(c.muted, 0.6) : underMouse() ? c.accent : c.ink;
        p.setPen(QPen(ink, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.translate(width() / 2.0, height() / 2.0);
        if (m_sign == Sign::Previous || m_sign == Sign::Next) {
            const double way = m_sign == Sign::Next ? 1.0 : -1.0;
            p.drawPolyline(QPolygonF{{-2.5 * way, -5.5}, {3.0 * way, 0.0}, {-2.5 * way, 5.5}});
            return;
        }
        p.drawLine(QPointF(-4.5, 0.0), QPointF(4.5, 0.0));
        if (m_sign == Sign::Plus) {
            p.drawLine(QPointF(0.0, -4.5), QPointF(0.0, 4.5));
        }
    }

private:
    Sign m_sign;
};

LightKnob* makeKnob(const QString& label, float lo, float hi, float reset)
{
    auto* k = new LightKnob(label);
    k->setRange(lo, hi);
    k->setDefault(reset);
    k->setLabelFormat([](float v) {
        return StripCfcPanel::tr("%1 dB").arg(static_cast<double>(v), 0, 'f', 1);
    });
    return k;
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

    // Left, the chosen band, here or in the picture, and its three knobs; right,
    // what is for the whole voice, in the order the voice meets it.
    auto* choice = new QHBoxLayout;
    choice->setSpacing(kKnobGap);
    const auto chip = [this](SignButton::Sign sign, const QString& name, const QString& tip) {
        auto* button = new SignButton(sign, this);
        button->setAccessibleName(name);
        button->setToolTip(tip);
        button->setFixedSize(20, 22);
        stagelight::styleChip(button);
        return button;
    };
    m_remove = chip(SignButton::Sign::Minus, tr("Remove band"), tr("Removes this band"));
    m_previous = chip(SignButton::Sign::Previous, tr("Previous band"), tr("Previous band"));
    m_band = new QSpinBox;
    m_band->setAccessibleName(tr("Band"));
    m_band->setToolTip(tr("The band the three knobs below set"));
    m_band->setPrefix(tr("Band "));
    m_band->setFixedHeight(22);
    m_band->setMinimumWidth(66);
    m_band->setAlignment(Qt::AlignCenter);
    m_band->setKeyboardTracking(false);
    ThemeManager::instance().applyStyleSheet(m_band, kBandStyle);
    m_next = chip(SignButton::Sign::Next, tr("Next band"), tr("Next band"));
    m_add = chip(SignButton::Sign::Plus, tr("Add band"), tr("Adds a band between this one and the next"));
    choice->addWidget(m_remove);
    choice->addWidget(m_previous);
    choice->addWidget(m_band, 1);
    choice->addWidget(m_next);
    choice->addWidget(m_add);

    m_postEq = new QPushButton(tr("Post-EQ"));
    m_postEq->setCheckable(true);
    m_postEq->setFixedHeight(22);
    stagelight::styleChip(m_postEq);
    m_postEq->setMinimumWidth(64);
    m_postEq->setToolTip(tr("Apply the post-EQ curve after compression"));
    m_delay = makeLabel(QString(), kLabelStyle);
    m_delay->setAlignment(Qt::AlignCenter);

    m_hz = makeKnob(tr("Frequency"), ClientCfc::kMinHz, ClientCfc::kMaxHz, 1000.0f);
    // Even steps in proportion, as along the picture's axis.
    m_hz->setValueFromNorm([](float n) {
        return ClientCfc::kMinHz * std::pow(ClientCfc::kMaxHz / ClientCfc::kMinHz, n);
    });
    m_hz->setNormFromValue([](float hz) {
        return std::log(std::max(hz, ClientCfc::kMinHz) / ClientCfc::kMinHz)
               / std::log(ClientCfc::kMaxHz / ClientCfc::kMinHz);
    });
    m_hz->setLabelFormat([](float hz) { return tr("%1 Hz").arg(std::lround(hz)); });
    m_hz->setAccessibleLabel(tr("Band frequency"));
    m_hz->setToolTip(tr("Where this band sits, between its neighbors"));
    m_comp = makeKnob(tr("Compression"), 0.0f, ClientCfc::kMaxCompDb, 0.0f);
    m_comp->setAccessibleLabel(tr("Band compression"));
    m_comp->setToolTip(tr("How much this band is compressed"));
    m_eq = makeKnob(tr("Post-EQ"), -ClientCfc::kMaxEqDb, ClientCfc::kMaxEqDb, 0.0f);
    m_eq->setAccessibleLabel(tr("Band post-EQ"));
    m_eq->setToolTip(tr("This band's level after compression, while Post-EQ is on"));

    m_precomp = makeKnob(tr("Pre-comp"), 0.0f, ClientCfc::kMaxPrecompDb, ClientCfc::kDefaultPrecompDb);
    m_precomp->setToolTip(tr("Lowers the dashed line at every pitch alike, so that more of the voice "
                             "is held back"));
    m_postGain = makeKnob(tr("Post"), ClientCfc::kMinPostGainDb, ClientCfc::kMaxPostGainDb,
                          ClientCfc::kDefaultPostGainDb);
    const QString postNote = tr("Gain after the compression and the post-EQ");
    m_postGain->setToolTip(postNote);
    m_postGain->setAccessibleDescription(postNote);
    // Turns through the four sizes; its value is the position.
    m_fft = makeKnob(tr("FFT"), 0.0f, static_cast<float>(kFftSizes.size() - 1),
                     static_cast<float>(fftIndex(ClientCfc::kDefaultFftSize)));
    m_fft->setPhysicalStep(1.0f);
    m_fft->setInlineEditEnabled(false);
    m_fft->setLabelFormat([](float position) { return QString::number(fftSizeAt(position)); });
    m_fft->setAccessibleLabel(tr("CFC FFT size"));

    auto* bandKnobs = new QHBoxLayout;
    bandKnobs->setSpacing(kKnobGap);
    for (LightKnob* knob : {m_hz, m_comp, m_eq}) {
        bandKnobs->addWidget(knob, 1);
    }
    // Post-EQ over the two gains it stands between, the delay over its knob.
    auto* whole = new QGridLayout;
    whole->setHorizontalSpacing(kKnobGap);
    whole->setVerticalSpacing(kUnderButtons);
    whole->addWidget(m_postEq, 0, 0, 1, 2, Qt::AlignHCenter);
    whole->addWidget(m_delay, 0, 2);
    int column = 0;
    for (LightKnob* knob : {m_precomp, m_postGain, m_fft}) {
        whole->addWidget(knob, 1, column);
        whole->setColumnStretch(column++, 1);
    }
    auto* band = new QVBoxLayout;
    band->setSpacing(kUnderButtons);
    band->addLayout(choice);
    band->addLayout(bandKnobs);
    auto* controls = new QHBoxLayout;
    controls->setSpacing(kGroupGap);
    controls->addLayout(band, 1);
    controls->addLayout(whole, 1);
    root->addSpacing(kOverButtons);
    root->addLayout(controls);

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
    connect(m_previous, &QPushButton::clicked, this, [this] { stepBand(-1); });
    connect(m_next, &QPushButton::clicked, this, [this] { stepBand(1); });
    const auto wireBand = [this](LightKnob* knob, float ClientCfc::Band::*setting) {
        connect(knob, &ClientCompKnob::valueChanged, this,
                [this, setting](float v) { editSelectedBand(setting, v); });
    };
    wireBand(m_hz, &ClientCfc::Band::hz);
    wireBand(m_comp, &ClientCfc::Band::compDb);
    wireBand(m_eq, &ClientCfc::Band::eqDb);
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
        refreshPicture();
    });
    connect(m_fft, &ClientCompKnob::valueChanged, this, &StripCfcPanel::chooseFft);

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
        m_precomp->setValue(cfc->precompDb());
        m_postGain->setValue(cfc->postGainDb());
        m_postEq->setChecked(cfc->postEqEnabled());
    }
    showFft(cfc->fftSize());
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
    const auto count = static_cast<int>(bands.size());
    {
        const QSignalBlocker blocker(m_band);
        m_band->setEnabled(valid);
        m_band->setRange(valid ? 1 : 0, count);
        m_band->setSuffix(tr(" of %1").arg(count));
        m_band->setValue(index + 1);
    }
    const bool canAdd = valid && count < ClientCfc::kMaxBands;
    const bool canRemove = valid && count > ClientCfc::kMinBands;
    // A button that goes dead hands the keyboard to the selector, not to
    // whichever button comes next.
    if ((m_add->hasFocus() && !canAdd) || (m_remove->hasFocus() && !canRemove)) {
        m_band->setFocus();
    }
    m_add->setEnabled(canAdd);
    m_remove->setEnabled(canRemove);
    for (QWidget* control : {static_cast<QWidget*>(m_previous), static_cast<QWidget*>(m_next),
                             static_cast<QWidget*>(m_hz), static_cast<QWidget*>(m_comp),
                             static_cast<QWidget*>(m_eq)}) {
        control->setEnabled(valid);
    }
    if (!valid) {
        return;
    }
    const ClientCfc::Band& b = bands[static_cast<std::size_t>(index)];
    // A double-click goes back to the starting profile while the bands are
    // still as many as in it, and to no change once they are not.
    static const std::vector<ClientCfc::Band> kStart = ClientCfc::defaultBands();
    const ClientCfc::Band reset = bands.size() == kStart.size() ? kStart[static_cast<std::size_t>(index)]
                                                                : ClientCfc::Band{b.hz, 0.0f, 0.0f};
    const auto show = [](LightKnob* knob, float value, float start) {
        const QSignalBlocker blocker(knob);
        knob->setDefault(start);
        knob->setValue(value);
    };
    show(m_hz, b.hz, reset.hz);
    show(m_comp, b.compDb, reset.compDb);
    show(m_eq, b.eqDb, reset.eqDb);
}

void StripCfcPanel::editSelectedBand(float ClientCfc::Band::*setting, float value)
{
    auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr;
    const int index = m_curve->selectedBand();
    auto bands = m_curve->bands();
    const auto count = static_cast<int>(bands.size());
    if (m_syncing || !cfc || index < 0 || index >= count) {
        return;
    }
    if (setting == &ClientCfc::Band::hz) {
        // As when its point is dragged: a band cannot pass its neighbors, so
        // the knob stays with the band it turns.
        const float lo = index > 0 ? bands[static_cast<std::size_t>(index) - 1].hz + 1.0f
                                   : ClientCfc::kMinHz;
        const float hi = index + 1 < count ? bands[static_cast<std::size_t>(index) + 1].hz - 1.0f
                                           : ClientCfc::kMaxHz;
        if (lo > hi) {
            showSelectedBand();
            return;
        }
        value = std::clamp(value, lo, hi);
    }
    bands[static_cast<std::size_t>(index)].*setting = value;
    cfc->setBands(bands);
    m_audio->saveClientCfcSettings();  // and its signal shows it, in the picture too
}

void StripCfcPanel::stepBand(int by)
{
    // Round and round, so that neither arrow ever goes dead.
    const auto count = static_cast<int>(m_curve->bands().size());
    if (count > 0) {
        m_curve->setSelectedBand((m_curve->selectedBand() + by + count) % count);
    }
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
    for (LightKnob* knob : {m_hz, m_comp, m_precomp, m_postGain, m_fft}) {
        knob->setLit(on);
    }
    m_eq->setLit(on && cfc->postEqEnabled());
    update();
}

void StripCfcPanel::chooseFft(float position)
{
    const int size = fftSizeAt(position);
    auto* const cfc = m_audio ? m_audio->clientCfcTx() : nullptr;
    if (cfc && cfc->fftSize() != size) {
        cfc->setFftSize(size);
        m_audio->saveClientCfcSettings();
    }
    showFft(size);  // a drag stops between two sizes; the knob does not
}

void StripCfcPanel::showFft(int fftSize)
{
    {
        const QSignalBlocker blocker(m_fft);
        m_fft->setValue(static_cast<float>(fftIndex(fftSize)));
    }
    showDelay();
    const QString note =
        tr("Larger FFTs resolve frequency more finely and add more delay. Transmit stays on %1 ms "
           "longer when you release PTT, so the last word gets out.")
            .arg(AudioEngine::voiceTailMsFor(fftSize));
    m_fft->setToolTip(note);
    m_fft->setAccessibleDescription(note);
    m_delay->setToolTip(note);
}

void StripCfcPanel::showDelay()
{
    const long ms = std::lround(fftSizeAt(m_fft->value()) * 1000.0 / 48000.0);
    m_delay->setText((width() < kWordedDelayWidth ? tr("+%1 ms") : tr("Delay %1 ms")).arg(ms));
}

void StripCfcPanel::paintEvent(QPaintEvent* ev)
{
    QWidget::paintEvent(ev);
    // From the band selector down to the three knobs that are its band's.
    const stagelight::Palette c = stagelight::paletteFor(this);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(stagelight::withAlpha(m_view->isRunning() ? c.accent : c.muted, 0.8), 1.2));
    const double top = m_band->geometry().bottom() + 1.5;
    const double y = m_hz->y() - 2.5;
    const double x = m_band->geometry().center().x() + 0.5;
    const double from = m_hz->x() + 4.0;
    const double to = m_eq->geometry().right() - 4.0;
    p.drawLine(QPointF(x, top), QPointF(x, y));
    p.drawLine(QPointF(from, y), QPointF(to, y));
    p.drawLine(QPointF(from, y), QPointF(from, y + 3.0));
    p.drawLine(QPointF(to, y), QPointF(to, y + 3.0));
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
    showDelay();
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
