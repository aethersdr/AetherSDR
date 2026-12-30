#include "StripMultibandPanel.h"

#include "ClientCompKnob.h"
#include "EditorFramelessTitleBar.h"
#include "core/AudioEngine.h"
#include "core/ClientMultiband.h"
#include "core/ThemeManager.h"

#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace AetherSDR {

static_assert(ClientMultiband::kBands == 4);

namespace {

constexpr const char* kToggleStyle =
    "QPushButton {"
    "  background: {{color.background.1}}; border: 1px solid {{color.border.strong}};"
    "  border-radius: 3px; color: {{color.text.secondary}}; font-size: 11px; padding: 3px 6px;"
    "}"
    "QPushButton:hover { background: {{color.background.2}}; }"
    "QPushButton:checked { color: {{color.accent}}; border: 1px solid {{color.accent}}; }";

constexpr const char* kWindowStyle =
    "QWidget { background: {{color.background.0}}; color: {{color.text.primary}}; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 11px; }";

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
    return spin;
}

ClientCompKnob* makeKnob(const QString& label, int size, float lo, float hi, float initial,
                         const QString& suffix, int decimals)
{
    auto* k = new ClientCompKnob;
    k->setLabel(label);
    k->setCenterLabelMode(true);
    k->setFixedSize(size, size);
    k->setRange(lo, hi);
    k->setDefault(initial);
    k->setValueFromNorm([lo, hi](float n) { return lo + n * (hi - lo); });
    k->setNormFromValue([lo, hi](float v) { return (v - lo) / (hi - lo); });
    k->setLabelFormat([suffix, decimals](float v) { return QString::number(v, 'f', decimals) + suffix; });
    return k;
}

}  // namespace

QString StripMultibandPanel::purpose()
{
    return tr("Evens out four broad parts of the voice, each at its own pace");
}

ClientCompKnob* StripMultibandPanel::makeAmountKnob(int size)
{
    auto* knob = makeKnob(tr("Amount"), size, 0.0f, 100.0f, ClientMultiband::kDefaultAmountPercent,
                          QStringLiteral(" %"), 0);
    knob->setToolTip(tr("How much of every band's compression and makeup is applied"));
    return knob;
}

ClientCompKnob* StripMultibandPanel::makeOutputKnob(int size)
{
    return makeKnob(tr("Output"), size, -ClientMultiband::kMaxOutputDb, ClientMultiband::kMaxOutputDb,
                    0.0f, QStringLiteral(" dB"), 1);
}

StripMultibandPanel::StripMultibandPanel(AudioEngine* engine, QWidget* parent)
    : QWidget(parent)
    , m_audio(engine)
{
    ThemeManager::instance().applyStyleSheet(this, kWindowStyle);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 0, 16, 14);
    root->setSpacing(8);
    auto* titleBar = new EditorFramelessTitleBar;
    titleBar->setTitleText(tr("Aetherial Multiband \xe2\x80\x94 TX"));
    root->addWidget(titleBar);

    auto* top = new QHBoxLayout;
    top->setSpacing(12);
    m_amount = makeAmountKnob(76);
    m_output = makeOutputKnob(76);
    top->addWidget(m_amount);
    top->addWidget(m_output);
    top->addStretch();
    auto* crossovers = new QGridLayout;
    crossovers->setHorizontalSpacing(8);
    const std::array<QString, 3> crossoverNames{tr("Low / Low-mid"), tr("Low-mid / High-mid"),
                                                tr("High-mid / High")};
    for (int i = 0; i < ClientMultiband::kCrossovers; ++i) {
        const auto at = static_cast<std::size_t>(i);
        m_crossovers[at] = makeSpin(ClientMultiband::kMinCrossoverHz[at],
                                    ClientMultiband::kMaxCrossoverHz[at], 10.0, 0, tr(" Hz"),
                                    tr("%1 crossover").arg(crossoverNames[at]));
        crossovers->addWidget(new QLabel(crossoverNames[at]), i, 0);
        crossovers->addWidget(m_crossovers[at], i, 1);
        connect(m_crossovers[at], &QDoubleSpinBox::valueChanged, this,
                [this, i](double) { editCrossover(i); });
    }
    top->addLayout(crossovers);
    root->addLayout(top);

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(4);
    const std::array<QString, 6> rows{tr("Threshold"), tr("Ratio"), tr("Attack"), tr("Release"),
                                      tr("Makeup"), tr("Reduction")};
    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        grid->addWidget(new QLabel(rows[static_cast<std::size_t>(r)]), r + 1, 0);
    }
    const std::array<QString, kBands> names{tr("Low"), tr("Low-mid"), tr("High-mid"), tr("High")};
    for (int b = 0; b < kBands; ++b) {
        BandControls& c = m_bands[static_cast<std::size_t>(b)];
        const QString& name = names[static_cast<std::size_t>(b)];
        const auto called = [&name](const QString& what) { return name + QLatin1Char(' ') + what; };
        c.title = new QLabel(name);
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
        c.reduction = new QLabel(QStringLiteral("0.0 dB"));
        c.reduction->setAccessibleName(called(tr("reduction")));
        c.bypass = new QPushButton(tr("Bypass"));
        c.bypass->setAccessibleName(called(tr("bypass")));
        c.bypass->setToolTip(tr("Leaves this band as it is: no compression, no makeup"));
        c.solo = new QPushButton(tr("Solo"));
        c.solo->setAccessibleName(called(tr("solo")));
        c.solo->setToolTip(tr("Hear only the soloed bands in REC and PLAY. On the air every "
                              "band goes out, and solo is never saved."));
        for (QPushButton* button : {c.bypass, c.solo}) {
            button->setCheckable(true);
            ThemeManager::instance().applyStyleSheet(button, kToggleStyle);
        }
        grid->addWidget(c.title, 0, b + 1, Qt::AlignHCenter);
        int row = 1;
        for (QDoubleSpinBox* spin : {c.threshold, c.ratio, c.attack, c.release, c.makeup}) {
            grid->addWidget(spin, row++, b + 1);
            connect(spin, &QDoubleSpinBox::valueChanged, this, [this, b](double) { editBand(b); });
        }
        grid->addWidget(c.reduction, row++, b + 1, Qt::AlignHCenter);
        auto* buttons = new QHBoxLayout;
        buttons->setSpacing(4);
        buttons->addWidget(c.bypass);
        buttons->addWidget(c.solo);
        grid->addLayout(buttons, row, b + 1);
        connect(c.bypass, &QPushButton::toggled, this, [this, b](bool) { editBand(b); });
        connect(c.solo, &QPushButton::toggled, this, [this, b](bool on) {
            if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
                mb->setSolo(b, on);
            }
            refreshSoloNote();
        });
    }
    root->addLayout(grid);
    m_soloNote = new QLabel(tr("Solo is on: record with REC and listen with PLAY. Every band still "
                               "goes out on the air."));
    m_soloNote->setWordWrap(true);
    root->addWidget(m_soloNote);
    root->addStretch();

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

    m_poll = new QTimer(this);
    m_poll->setInterval(50);
    connect(m_poll, &QTimer::timeout, this, &StripMultibandPanel::pollLive);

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
        refreshSoloNote();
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
    refreshSoloNote();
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

void StripMultibandPanel::refreshSoloNote()
{
    const auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr;
    bool any = false;
    for (int b = 0; mb && b < kBands; ++b) {
        any = any || mb->solo(b);
    }
    m_soloNote->setVisible(any);
}

void StripMultibandPanel::pollLive()
{
    const auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr;
    MultibandLive live;
    const bool running = mb && mb->isEnabled() && mb->readLive(live);
    for (int b = 0; b < kBands; ++b) {
        float gain = 0.0f;
        for (int i = 0; running && i < 10; ++i) {  // the last 50 ms
            const auto at = (live.hops + MultibandLive::kHops - 1 - static_cast<unsigned>(i))
                % MultibandLive::kHops;
            gain = std::min(gain, live.recent[at].bands[static_cast<std::size_t>(b)].gainDb);
        }
        m_bands[static_cast<std::size_t>(b)].reduction->setText(
            QString::number(-gain, 'f', 1) + tr(" dB"));
    }
}

void StripMultibandPanel::showEvent(QShowEvent* ev)
{
    QWidget::showEvent(ev);
    m_poll->start();
}

void StripMultibandPanel::hideEvent(QHideEvent* ev)
{
    QWidget::hideEvent(ev);
    m_poll->stop();
    if (auto* const mb = m_audio ? m_audio->clientMultibandTx() : nullptr) {
        mb->clearSolo();
        syncControlsFromEngine();
    }
}

}  // namespace AetherSDR
