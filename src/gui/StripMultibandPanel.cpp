#include "StripMultibandPanel.h"

#include "CrossoverStrip.h"
#include "EditorFramelessTitleBar.h"
#include "MultibandView.h"
#include "PanelTick.h"
#include "StageControls.h"
#include "core/AudioEngine.h"
#include "core/ClientMultiband.h"
#include "core/ThemeManager.h"

#include <QButtonGroup>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

static_assert(ClientMultiband::kBands == 4);

namespace {

constexpr const char* kWindowStyle =
    "QWidget { background: {{color.background.0}}; color: {{color.text.primary}}; }"
    "QStackedWidget, QStackedWidget > QWidget { background: transparent; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 11px; }";

// How often the page checks whether the stage was switched.
constexpr int kStateMs = 100;

void setUpKnob(ClientCompKnob& k, const QString& label, float lo, float hi, float initial,
               const QString& suffix, int decimals)
{
    k.setLabel(label);
    k.setCenterLabelMode(true);
    k.setRange(lo, hi);
    k.setDefault(initial);
    k.setValueFromNorm([lo, hi](float n) { return lo + n * (hi - lo); });
    k.setNormFromValue([lo, hi](float v) { return (v - lo) / (hi - lo); });
    k.setLabelFormat([suffix, decimals](float v) { return QString::number(v, 'f', decimals) + suffix; });
}

// Even steps in proportion, as on the Compressor's Ratio, Attack and Release.
void setProportional(ClientCompKnob& k, float lo, float hi)
{
    k.setValueFromNorm([lo, hi](float n) { return lo * std::pow(hi / lo, n); });
    k.setNormFromValue([lo, hi](float v) { return std::log(std::max(v, lo) / lo) / std::log(hi / lo); });
}

constexpr int kGap = 6;      // between the parts of the page, as on the Compressor's
// How the picture and the air around the band buttons share the height.
constexpr int kPictureShare = 92;
constexpr int kOverButtonsShare = 5;
constexpr int kUnderButtonsShare = 3;
// The Compressor page has its limiter's switch and ceiling at the top. The
// picture starts there on this page; the meter keeps its place.
constexpr int kMeterDrop = 22 + kGap;
constexpr int kKnobGap = 4;  // and between its knobs

float& valueOf(ClientMultiband::Band& band, int knob)
{
    switch (knob) {
    case 0:  return band.thresholdDb;
    case 1:  return band.ratio;
    case 2:  return band.attackMs;
    case 3:  return band.releaseMs;
    default: return band.makeupDb;
    }
}

}  // namespace

QString StripMultibandPanel::purpose()
{
    return tr("Evens out four broad parts of the voice, each at its own pace");
}

static void setUpAmountKnob(ClientCompKnob& knob)
{
    setUpKnob(knob, StripMultibandPanel::tr("Amount"), 0.0f, 100.0f,
              ClientMultiband::kDefaultAmountPercent, QStringLiteral(" %"), 0);
    knob.setToolTip(StripMultibandPanel::tr(
        "How much of every band's compression and makeup is applied"));
}

static void setUpOutputKnob(ClientCompKnob& knob)
{
    setUpKnob(knob, StripMultibandPanel::tr("Output"), -ClientMultiband::kMaxOutputDb,
              ClientMultiband::kMaxOutputDb, 0.0f, QStringLiteral(" dB"), 1);
}

ClientCompKnob* StripMultibandPanel::makeAmountKnob(int size)
{
    auto* knob = new ClientCompKnob;
    setUpAmountKnob(*knob);
    knob->setFixedSize(size, size);
    return knob;
}

ClientCompKnob* StripMultibandPanel::makeOutputKnob(int size)
{
    auto* knob = new ClientCompKnob;
    setUpOutputKnob(*knob);
    knob->setFixedSize(size, size);
    return knob;
}

StripMultibandPanel::StripMultibandPanel(AudioEngine* engine, QWidget* parent)
    : QWidget(parent)
    , m_audio(engine)
{
    ThemeManager::instance().applyStyleSheet(this, kWindowStyle);
    // The Compressor page's frame, so that the two lie on each other.
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 0, 8, 8);
    root->setSpacing(kGap);
    auto* titleBar = new EditorFramelessTitleBar;
    titleBar->setTitleText(tr("Aetherial Multiband \xe2\x80\x94 TX"));
    root->addWidget(titleBar);

    auto* body = new QHBoxLayout;
    body->setSpacing(8);
    auto* left = new QVBoxLayout;
    left->setSpacing(0);
    m_view = new MultibandView;
    m_view->setAccessibleName(tr("The four parts of your voice"));
    m_crossovers = new CrossoverStrip;
    left->addWidget(m_view, kPictureShare);
    left->addWidget(m_crossovers);
    left->addSpacing(kGap);
    left->addStretch(kOverButtonsShare);

    auto* right = new QVBoxLayout;
    right->setContentsMargins(0, kMeterDrop, 0, 0);
    m_output = new LightCompMeter(ClientCompMeter::Mode::Level);
    m_output->setLabel(QStringLiteral("Out"));
    m_output->setTickSide(ClientCompMeter::TickSide::Right);
    m_output->setShowValueLabel(true);
    m_output->setMakeupControlEnabled(true);
    m_output->setMakeupRange(-ClientMultiband::kMaxOutputDb, ClientMultiband::kMaxOutputDb);
    m_output->setAccessibleName(tr("Output"));
    m_output->setAccessibleDescription(
        tr("Level after the four bands are put back together, -12 to +12 dB, on the output meter. "
           "Up and down arrows adjust by 0.5 dB, Page Up and Page Down by 3 dB, Home returns to "
           "0 dB."));
    m_output->setToolTip(
        tr("Out level, and the output gain (the handle).\n"
           "Drag or wheel to set it, double-click for 0 dB.\n"
           "Left ticks are the gain; right ticks are the output level."));
    m_output->setFixedWidth(72);
    right->addWidget(m_output, 1);

    // One band's settings at a time, chosen here or in the picture.
    auto* choice = new QHBoxLayout;
    choice->setSpacing(4);
    m_choice = new QButtonGroup(this);
    m_switches = new QStackedWidget;
    auto* knobs = new QHBoxLayout;
    knobs->setSpacing(kKnobGap);
    m_amount = new LightKnob(QString());
    setUpAmountKnob(*m_amount);
    for (int b = 0; b < kBands; ++b) {
        BandControls& c = m_bands[static_cast<std::size_t>(b)];
        const QString name = MultibandView::bandName(b);
        const auto called = [&name](const QString& what) { return name + QLatin1Char(' ') + what; };
        auto* pick = new QPushButton(name);
        pick->setCheckable(true);
        pick->setAccessibleName(called(tr("band settings")));
        pick->setToolTip(tr("Shows this band's settings"));
        pick->setFixedHeight(22);
        stagelight::styleChip(pick);
        m_choice->addButton(pick, b);
        choice->addWidget(pick, 1);

        using Mb = ClientMultiband;
        ClientMultiband::Band start = Mb::defaultBand(b);
        struct Setting {
            QString label;
            QString called;
            float lo;
            float hi;
            QString suffix;
            int decimals;
            bool proportional;
        };
        const std::array<Setting, kBandKnobs> settings{{
            {tr("Threshold"), tr("threshold"), Mb::kMinThresholdDb, Mb::kMaxThresholdDb, tr(" dB"), 1, false},
            {tr("Ratio"), tr("ratio"), Mb::kMinRatio, Mb::kMaxRatio, tr(" :1"), 2, true},
            {tr("Attack"), tr("attack"), Mb::kMinAttackMs, Mb::kMaxAttackMs, tr(" ms"), 0, true},
            {tr("Release"), tr("release"), Mb::kMinReleaseMs, Mb::kMaxReleaseMs, tr(" ms"), 0, true},
            {tr("Makeup"), tr("makeup"), -Mb::kMaxMakeupDb, Mb::kMaxMakeupDb, tr(" dB"), 1, false},
        }};
        for (int k = 0; k < kBandKnobs; ++k) {
            const Setting& s = settings[static_cast<std::size_t>(k)];
            auto* knob = new LightKnob(QString());
            setUpKnob(*knob, s.label, s.lo, s.hi, valueOf(start, k), s.suffix, s.decimals);
            if (s.proportional) {
                setProportional(*knob, s.lo, s.hi);
            }
            knob->setAccessibleLabel(called(s.called));
            knob->setToolTip(tr("%1 of the %2 band").arg(s.label, name));
            knob->setVisible(b == 0);
            knobs->addWidget(knob, 1);
            c.knobs[static_cast<std::size_t>(k)] = knob;
            connect(knob, &ClientCompKnob::valueChanged, this,
                    [this, b, k](float v) { editBand(b, k, v); });
        }
        // The number over the band in the picture, for automation.
        c.reduction = new QLabel(this);
        c.reduction->setAccessibleName(called(tr("reduction")));
        c.reduction->hide();

        c.bypass = new QPushButton(tr("Bypass"));
        c.bypass->setAccessibleName(called(tr("bypass")));
        c.bypass->setToolTip(tr("Leaves this band as it is: no compression, no makeup"));
        c.solo = new QPushButton(tr("Solo"));
        c.solo->setAccessibleName(called(tr("solo")));
        c.solo->setToolTip(tr("Hear only the soloed bands in REC and PLAY. On the air every "
                              "band goes out, and solo is never saved."));
        auto* switches = new QWidget;
        auto* buttons = new QHBoxLayout(switches);
        buttons->setContentsMargins(4, 0, 0, 0);
        buttons->setSpacing(4);
        for (QPushButton* button : {c.bypass, c.solo}) {
            button->setCheckable(true);
            button->setFixedHeight(22);
            stagelight::styleChip(button);
            buttons->addWidget(button, 1);
        }
        m_switches->addWidget(switches);
        connect(c.bypass, &QPushButton::toggled, this, [this, b](bool on) {
            if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
                ClientMultiband::Band band = mb->band(b);
                band.bypass = on;
                mb->setBand(b, band);
                m_audio->saveClientMultibandSettings();
            }
        });
        connect(c.solo, &QPushButton::toggled, this, [this, b](bool on) {
            if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
                mb->setSolo(b, on);
            }
            m_view->syncSettings();
        });
    }
    knobs->addWidget(m_amount, 1);  // all bands', so after the bracketed five
    choice->addWidget(m_switches, 2);
    m_switches->setFixedHeight(22);
    left->addLayout(choice);
    left->addStretch(kUnderButtonsShare);
    body->addLayout(left, 1);
    body->addLayout(right);
    root->addLayout(body, 1);
    root->addLayout(knobs);

    connect(m_choice, &QButtonGroup::idToggled, this, [this](int band, bool on) {
        if (on) {
            selectBand(band);
        }
    });
    m_choice->button(0)->setChecked(true);

    connect(m_view, &MultibandView::bandPicked, this,
            [this](int band) { m_choice->button(band)->setChecked(true); });
    connect(m_view, &MultibandView::linesMoved, this, [this] {
        std::array<double, ClientMultiband::kCrossovers> x{};
        for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
            x[static_cast<std::size_t>(i)] = m_view->crossoverX(i);
        }
        m_crossovers->setLines(x);
    });
    for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
        connect(m_crossovers->field(i), &QDoubleSpinBox::valueChanged, this,
                [this, i](double) { editCrossover(i); });
    }
    // Through the fields, so that both show the same and save alike.
    connect(m_view, &MultibandView::crossoverDragged, this,
            [this](int i, double hz) { m_crossovers->field(i)->setValue(hz); });
    connect(m_view, &MultibandView::thresholdDragged, this,
            [this](int b, double db) { editBand(b, 0, static_cast<float>(db)); });

    const auto showNumbers = [this] {
        for (int b = 0; b < kBands; ++b) {
            m_bands[static_cast<std::size_t>(b)].reduction->setText(
                tr("%1 dB").arg(static_cast<double>(m_view->heldNumberDb(b)), 0, 'f', 1));
        }
    };
    connect(m_view, &MultibandView::numbersChanged, this, showNumbers);
    showNumbers();

    connect(m_amount, &ClientCompKnob::valueChanged, this, [this](float v) {
        if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
            mb->setAmountPercent(v);
            m_audio->saveClientMultibandSettings();
        }
    });
    connect(m_output, &ClientCompMeter::makeupChanged, this, [this](float v) {
        if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
            mb->setOutputDb(v);
            m_audio->saveClientMultibandSettings();
        }
    });

    m_stateTimer = new QTimer(this);
    m_stateTimer->setInterval(kStateMs);
    connect(m_stateTimer, &QTimer::timeout, this, &StripMultibandPanel::refreshPicture);
    m_meterTimer = new QTimer(this);
    m_meterTimer->setInterval(kPanelTickMs);
    connect(m_meterTimer, &QTimer::timeout, this, &StripMultibandPanel::tickMeter);

    if (m_audio) {
        m_view->setMultiband(m_audio->clientMultibandTx());
    }
    syncControlsFromEngine();
    if (m_audio) {
        connect(m_audio, &AudioEngine::clientMultibandStateChanged, this,
                &StripMultibandPanel::syncControlsFromEngine);
    }
}

StripMultibandPanel::~StripMultibandPanel()
{
    // Its last word, as it hides, would come to a panel that is half gone.
    disconnect(m_view, nullptr, this, nullptr);
}

void StripMultibandPanel::showForTx()
{
    syncControlsFromEngine();
    show();
}

void StripMultibandPanel::syncControlsFromEngine()
{
    auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr;
    if (!mb) {
        return;
    }
    const auto set = [](auto* control, double value) {
        const QSignalBlocker blocker(control);
        control->setValue(value);
    };
    set(m_amount, mb->amountPercent());
    m_output->setMakeupDb(mb->outputDb());
    for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
        // Setting what it holds would take away what is being typed.
        CrossoverField* field = m_crossovers->field(i);
        const double hz = std::round(static_cast<double>(mb->crossoverHz(i)));
        if (field->value() != hz) {
            set(field, hz);
        }
    }
    for (int b = 0; b < kBands; ++b) {
        const BandControls& c = m_bands[static_cast<std::size_t>(b)];
        ClientMultiband::Band band = mb->band(b);
        for (int k = 0; k < kBandKnobs; ++k) {
            set(c.knobs[static_cast<std::size_t>(k)], valueOf(band, k));
        }
        const QSignalBlocker b1(c.bypass);
        const QSignalBlocker b2(c.solo);
        c.bypass->setChecked(band.bypass);
        c.solo->setChecked(mb->solo(b));
    }
    refreshPicture();
}

void StripMultibandPanel::editBand(int band, int knob, float value)
{
    auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr;
    if (!mb) {
        return;
    }
    ClientMultiband::Band settings = mb->band(band);
    valueOf(settings, knob) = value;
    mb->setBand(band, settings);
    m_audio->saveClientMultibandSettings();
}

void StripMultibandPanel::editCrossover(int index)
{
    auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr;
    if (!mb) {
        return;
    }
    mb->setCrossoverHz(index,
                       static_cast<float>(m_crossovers->field(index)->value()));
    // The save's signal shows the value that the neighbors allowed.
    m_audio->saveClientMultibandSettings();
}

void StripMultibandPanel::selectBand(int band)
{
    // The same knob of the other band keeps the keyboard.
    int focused = -1;
    for (const BandControls& c : m_bands) {
        for (int k = 0; k < kBandKnobs; ++k) {
            LightKnob* knob = c.knobs[static_cast<std::size_t>(k)];
            if (knob->isVisible() && knob->hasFocus()) {
                focused = k;
            }
        }
    }
    setUpdatesEnabled(false);
    for (int b = 0; b < kBands; ++b) {
        for (LightKnob* knob : m_bands[static_cast<std::size_t>(b)].knobs) {
            if (b != band) {
                knob->hide();
            }
        }
    }
    for (LightKnob* knob : m_bands[static_cast<std::size_t>(band)].knobs) {
        knob->show();
    }
    setUpdatesEnabled(true);
    if (focused >= 0) {
        m_bands[static_cast<std::size_t>(band)].knobs[static_cast<std::size_t>(focused)]->setFocus();
    }
    m_switches->setCurrentIndex(band);
    m_view->setSelectedBand(band);
    update();
}

void StripMultibandPanel::paintEvent(QPaintEvent* ev)
{
    QWidget::paintEvent(ev);
    // From the chosen band down to the five knobs that are its own.
    const int band = m_view->selectedBand();
    const auto& knobs = m_bands[static_cast<std::size_t>(band)].knobs;
    const QWidget* chip = m_choice->button(band);
    const stagelight::Palette c = stagelight::paletteFor(this);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(stagelight::withAlpha(m_view->isRunning() ? c.accent : c.muted, 0.8), 1.2));
    const double top = chip->mapTo(this, QPoint(0, chip->height())).y() + 0.5;
    const double y = knobs.front()->y() - 2.5;
    const double x = chip->mapTo(this, chip->rect().center()).x() + 0.5;
    const double from = knobs.front()->x() + 4.0;
    const double to = knobs.back()->geometry().right() - 4.0;
    p.drawLine(QPointF(x, top), QPointF(x, y));
    p.drawLine(QPointF(from, y), QPointF(to, y));
    p.drawLine(QPointF(from, y), QPointF(from, y + 3.0));
    p.drawLine(QPointF(to, y), QPointF(to, y + 3.0));
}

void StripMultibandPanel::tickMeter()
{
    m_output->setValueDb(m_view->outputDb());
}

void StripMultibandPanel::refreshPicture()
{
    const auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr;
    if (!mb) {
        return;
    }
    const bool on = mb->isEnabled();
    m_view->setRunning(on);
    m_view->syncSettings();
    m_amount->setLit(on);
    for (const BandControls& c : m_bands) {
        for (LightKnob* knob : c.knobs) {
            knob->setLit(on);
        }
    }
    update();
}

void StripMultibandPanel::showEvent(QShowEvent* ev)
{
    QWidget::showEvent(ev);
    refreshPicture();
    m_stateTimer->start();
    m_meterTimer->start();
}

void StripMultibandPanel::hideEvent(QHideEvent* ev)
{
    QWidget::hideEvent(ev);
    m_stateTimer->stop();
    m_meterTimer->stop();
    if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
        mb->clearSolo();
        syncControlsFromEngine();
    }
}

}  // namespace AetherSDR
