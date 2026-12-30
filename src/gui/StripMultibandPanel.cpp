#include "StripMultibandPanel.h"

#include "EditorFramelessTitleBar.h"
#include "MultibandView.h"
#include "StageControls.h"
#include "core/AudioEngine.h"
#include "core/ClientMultiband.h"
#include "core/ThemeManager.h"

#include <QButtonGroup>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace AetherSDR {

static_assert(ClientMultiband::kBands == 4);

namespace {

constexpr const char* kWindowStyle =
    "QWidget { background: {{color.background.0}}; color: {{color.text.primary}}; }"
    "QStackedWidget, QStackedWidget > QWidget { background: transparent; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 11px; }";

constexpr const char* kLabelStyle =
    "QLabel { color: {{color.canon.inkSoft}}; font-size: 10px; background: transparent; }";
constexpr const char* kTitleStyle =
    "QLabel { color: {{color.canon.inkSoft}}; font-size: 11px; font-weight: 600; "
    "background: transparent; }";

constexpr const char* kReductionStyle =
    "QLabel { color: {{color.meter.gainReductionText}}; font-size: 11px; font-weight: 600; "
    "background: transparent; }";

// How often the page checks whether the stage was switched.
constexpr int kStateMs = 100;

QLabel* makeLabel(const QString& text, const char* style)
{
    auto* label = new QLabel(text);
    ThemeManager::instance().applyStyleSheet(label, style);
    return label;
}

QDoubleSpinBox* makeSpin(double lo, double hi, double step, int decimals, const QString& suffix,
                         const QString& name)
{
    auto* spin = new QDoubleSpinBox;
    spin->setDecimals(decimals);
    spin->setRange(lo, hi);
    spin->setSingleStep(step);
    spin->setSuffix(suffix);
    spin->setAccessibleName(name);
    spin->setKeyboardTracking(false);
    spin->setMinimumWidth(56);
    spin->setFixedHeight(22);
    spin->setAlignment(Qt::AlignCenter);
    stagelight::styleField(spin);
    return spin;
}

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
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 0, 12, 10);
    root->setSpacing(8);
    auto* titleBar = new EditorFramelessTitleBar;
    titleBar->setTitleText(tr("Aetherial Multiband \xe2\x80\x94 TX"));
    root->addWidget(titleBar);

    // The crossovers, Amount, Output: in the order the voice meets them.
    auto* top = new QHBoxLayout;
    top->setSpacing(8);
    auto* crossovers = new QGridLayout;
    crossovers->setHorizontalSpacing(6);
    crossovers->setVerticalSpacing(3);
    crossovers->addWidget(makeLabel(tr("Crossovers"), kTitleStyle), 0, 0, 1, 2);
    for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
        const auto at = static_cast<std::size_t>(i);
        const QString name =
            tr("%1 / %2").arg(MultibandView::bandName(i), MultibandView::bandName(i + 1));
        m_crossovers[at] = makeSpin(ClientMultiband::kMinCrossoverHz[at],
                                    ClientMultiband::kMaxCrossoverHz[at], 10.0, 0, tr(" Hz"),
                                    tr("%1 crossover").arg(name));
        m_crossovers[at]->setFixedWidth(68);
        crossovers->addWidget(makeLabel(name, kLabelStyle), i + 1, 0);
        crossovers->addWidget(m_crossovers[at], i + 1, 1);
        connect(m_crossovers[at], &QDoubleSpinBox::valueChanged, this,
                [this, i](double) { editCrossover(i); });
    }
    auto* left = new QVBoxLayout;
    left->addStretch();
    left->addLayout(crossovers);
    left->addStretch();
    m_amount = new LightKnob(QString());
    setUpAmountKnob(*m_amount);
    m_amount->setMain();
    m_output = new LightKnob(QString());
    setUpOutputKnob(*m_output);
    m_output->setFixedWidth(80);
    auto* right = new QHBoxLayout;
    right->addStretch();
    right->addWidget(m_output);
    right->addStretch();
    top->addLayout(left);
    top->addWidget(m_amount, 1);
    top->addLayout(right);
    root->addLayout(top, 5);

    m_view = new MultibandView;
    m_view->setAccessibleName(tr("The four parts of your voice"));
    root->addWidget(m_view, 8);

    // One band's settings at a time, chosen here or in the picture.
    auto* choice = new QHBoxLayout;
    choice->setSpacing(4);
    m_choice = new QButtonGroup(this);
    m_switches = new QStackedWidget;
    m_details = new QStackedWidget;
    for (int b = 0; b < kBands; ++b) {
        BandControls& c = m_bands[static_cast<std::size_t>(b)];
        const QString name = MultibandView::bandName(b);
        const auto called = [&name](const QString& what) { return name + QLatin1Char(' ') + what; };
        auto* pick = new QPushButton(name);
        pick->setCheckable(true);
        pick->setAccessibleName(called(tr("band settings")));
        pick->setToolTip(tr("Shows this band's settings"));
        pick->setFixedHeight(22);
        stagelight::styleToggle(pick);
        m_choice->addButton(pick, b);
        choice->addWidget(pick);

        c.threshold = makeSpin(ClientMultiband::kMinThresholdDb, ClientMultiband::kMaxThresholdDb, 1.0,
                               1, tr(" dB"), called(tr("threshold")));
        c.ratio = makeSpin(ClientMultiband::kMinRatio, ClientMultiband::kMaxRatio, 0.1, 1, tr(":1"),
                           called(tr("ratio")));
        c.attack = makeSpin(ClientMultiband::kMinAttackMs, ClientMultiband::kMaxAttackMs, 1.0, 0,
                            tr(" ms"), called(tr("attack")));
        c.release = makeSpin(ClientMultiband::kMinReleaseMs, ClientMultiband::kMaxReleaseMs, 10.0, 0,
                             tr(" ms"), called(tr("release")));
        c.makeup = makeSpin(-ClientMultiband::kMaxMakeupDb, ClientMultiband::kMaxMakeupDb, 0.5, 1,
                            tr(" dB"), called(tr("makeup")));
        auto* page = new QWidget;
        auto* grid = new QGridLayout(page);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(5);
        grid->setVerticalSpacing(2);
        int column = 0;
        // As wide as its longest value asks for in the smallest window.
        const auto add = [&](QDoubleSpinBox* spin, const QString& what, int width) {
            spin->setMinimumWidth(width);
            grid->addWidget(makeLabel(what, kLabelStyle), 0, column);
            grid->addWidget(spin, 1, column);
            grid->setColumnStretch(column++, width);
            connect(spin, &QDoubleSpinBox::valueChanged, this, [this, b](double) { editBand(b); });
        };
        add(c.threshold, tr("Threshold"), 64);
        add(c.ratio, tr("Ratio"), 50);
        add(c.attack, tr("Attack"), 54);
        add(c.release, tr("Release"), 60);
        add(c.makeup, tr("Makeup"), 60);
        // What the picture shows of this band, as a number to read out.
        c.reduction = makeLabel(QString(), kReductionStyle);
        c.reduction->setAccessibleName(called(tr("reduction")));
        c.reduction->setMinimumWidth(36);
        c.reduction->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto* held = makeLabel(tr("Held"), kLabelStyle);
        held->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(held, 0, column);
        grid->addWidget(c.reduction, 1, column);
        m_details->addWidget(page);

        c.bypass = new QPushButton(tr("Bypass"));
        c.bypass->setAccessibleName(called(tr("bypass")));
        c.bypass->setToolTip(tr("Leaves this band as it is: no compression, no makeup"));
        c.solo = new QPushButton(tr("Solo"));
        c.solo->setAccessibleName(called(tr("solo")));
        c.solo->setToolTip(tr("Hear only the soloed bands in REC and PLAY. On the air every "
                              "band goes out, and solo is never saved."));
        auto* switches = new QWidget;
        auto* buttons = new QHBoxLayout(switches);
        buttons->setContentsMargins(0, 0, 0, 0);
        buttons->setSpacing(4);
        buttons->addStretch();
        for (QPushButton* button : {c.bypass, c.solo}) {
            button->setCheckable(true);
            button->setFixedHeight(22);
            stagelight::styleToggle(button);
            buttons->addWidget(button);
        }
        m_switches->addWidget(switches);
        connect(c.bypass, &QPushButton::toggled, this, [this, b](bool) { editBand(b); });
        connect(c.solo, &QPushButton::toggled, this, [this, b](bool on) {
            if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
                mb->setSolo(b, on);
            }
            m_view->syncSettings();
        });
    }
    choice->addWidget(m_switches, 1);
    m_switches->setFixedHeight(22);
    m_details->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    root->addLayout(choice);
    root->addWidget(m_details);
    connect(m_choice, &QButtonGroup::idToggled, this, [this](int band, bool on) {
        if (on) {
            selectBand(band);
        }
    });
    m_choice->button(0)->setChecked(true);

    // Through the fields, so that both show the same and save alike.
    connect(m_view, &MultibandView::bandPicked, this,
            [this](int band) { m_choice->button(band)->setChecked(true); });
    connect(m_view, &MultibandView::crossoverDragged, this, [this](int i, double hz) {
        m_crossovers[static_cast<std::size_t>(i)]->setValue(hz);
    });
    connect(m_view, &MultibandView::thresholdDragged, this, [this](int b, double db) {
        m_bands[static_cast<std::size_t>(b)].threshold->setValue(db);
    });

    const auto showNumbers = [this] {
        for (int b = 0; b < kBands; ++b) {
            m_bands[static_cast<std::size_t>(b)].reduction->setText(
                tr("%1 dB").arg(static_cast<double>(m_view->heldNumberDb(b)), 0, 'f', 1));
        }
    };
    connect(m_view, &MultibandView::numbersChanged, this, showNumbers);
    showNumbers();

    const auto wireKnob = [this](ClientCompKnob* knob, void (ClientMultiband::*setter)(float)) {
        connect(knob, &ClientCompKnob::valueChanged, this, [this, setter](float v) {
            if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
                (mb->*setter)(v);
                m_audio->saveClientMultibandSettings();
            }
        });
    };
    wireKnob(m_amount, &ClientMultiband::setAmountPercent);
    wireKnob(m_output, &ClientMultiband::setOutputDb);

    m_stateTimer = new QTimer(this);
    m_stateTimer->setInterval(kStateMs);
    connect(m_stateTimer, &QTimer::timeout, this, &StripMultibandPanel::refreshPicture);

    if (m_audio) {
        m_view->setMultiband(m_audio->clientMultibandTx());
    }
    syncControlsFromEngine();
    if (m_audio) {
        connect(m_audio, &AudioEngine::clientMultibandStateChanged, this,
                &StripMultibandPanel::syncControlsFromEngine);
    }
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
    set(m_output, mb->outputDb());
    for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
        set(m_crossovers[static_cast<std::size_t>(i)], mb->crossoverHz(i));
    }
    for (int b = 0; b < kBands; ++b) {
        const BandControls& c = m_bands[static_cast<std::size_t>(b)];
        const ClientMultiband::Band band = mb->band(b);
        set(c.threshold, band.thresholdDb);
        set(c.ratio, band.ratio);
        set(c.attack, band.attackMs);
        set(c.release, band.releaseMs);
        set(c.makeup, band.makeupDb);
        const QSignalBlocker b1(c.bypass);
        const QSignalBlocker b2(c.solo);
        c.bypass->setChecked(band.bypass);
        c.solo->setChecked(mb->solo(b));
    }
    refreshPicture();
}

void StripMultibandPanel::editBand(int band)
{
    auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr;
    if (!mb) {
        return;
    }
    const BandControls& c = m_bands[static_cast<std::size_t>(band)];
    mb->setBand(band, {static_cast<float>(c.threshold->value()), static_cast<float>(c.ratio->value()),
                       static_cast<float>(c.attack->value()), static_cast<float>(c.release->value()),
                       static_cast<float>(c.makeup->value()), c.bypass->isChecked()});
    m_audio->saveClientMultibandSettings();
}

void StripMultibandPanel::editCrossover(int index)
{
    auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr;
    if (!mb) {
        return;
    }
    mb->setCrossoverHz(index,
                       static_cast<float>(m_crossovers[static_cast<std::size_t>(index)]->value()));
    // The save's signal shows the value that the neighbors allowed.
    m_audio->saveClientMultibandSettings();
}

void StripMultibandPanel::selectBand(int band)
{
    m_details->setCurrentIndex(band);
    m_switches->setCurrentIndex(band);
    m_view->setSelectedBand(band);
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
    m_output->setLit(on);
}

void StripMultibandPanel::showEvent(QShowEvent* ev)
{
    QWidget::showEvent(ev);
    refreshPicture();
    m_stateTimer->start();
}

void StripMultibandPanel::hideEvent(QHideEvent* ev)
{
    QWidget::hideEvent(ev);
    m_stateTimer->stop();
    if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
        mb->clearSolo();
        syncControlsFromEngine();
    }
}

}  // namespace AetherSDR
