#include "StripAgcPanel.h"

#include "AetherAgcView.h"
#include "AgcKneeView.h"
#include "StageControls.h"
#include "core/AetherAgcController.h"
#include "core/AudioEngine.h"
#include "core/ThemeManager.h"
#include "models/MeterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {

constexpr int kTickMs = 250;

// A steady noise moves the S-meter by a decibel or two during a sweep; a voice
// or keying moves it by far more. Compared between its 10th and 90th
// percentiles, so that a static crash does not count.
constexpr float kLargestSpreadDb = 6.0f;

// AetherAGC's threshold, as far as the knob goes.
constexpr float kLowestDb = static_cast<float>(AetherAgcStage::kLowestDb);
constexpr float kHighestDb = static_cast<float>(AetherAgcStage::kHighestDb);

struct Speed {
    const char* mode;
    const char* text;
};
constexpr Speed kSpeeds[] = {
    {"off", QT_TRANSLATE_NOOP("AetherSDR::StripAgcPanel", "Off")},
    {"slow", QT_TRANSLATE_NOOP("AetherSDR::StripAgcPanel", "Slow")},
    {"med", QT_TRANSLATE_NOOP("AetherSDR::StripAgcPanel", "Med")},
    {"fast", QT_TRANSLATE_NOOP("AetherSDR::StripAgcPanel", "Fast")},
};

}  // namespace

StripAgcPanel::StripAgcPanel(AudioEngine* audio, QWidget* parent)
    : QWidget(parent)
    , m_audio(audio)
{
    setObjectName(QStringLiteral("stripAgcPanel"));
    resize(500, 380);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 0, 8, 8);
    root->setSpacing(6);

    auto* toolbar = new QHBoxLayout;
    toolbar->setSpacing(4);
    m_useRadio = new QPushButton;
    m_useRadio->setObjectName(QStringLiteral("aetherAgcUseRadio"));
    m_useAether = new QPushButton;
    m_useAether->setObjectName(QStringLiteral("aetherAgcUseAether"));
    for (QPushButton* button : {m_useRadio, m_useAether}) {
        button->setCheckable(true);
        button->hide();  // until there is a choice
        stagelight::styleToggle(button);
        connect(button, &QPushButton::clicked, this,
                [this, aether = button == m_useAether] { chooseAetherAgc(aether); });
        toolbar->addWidget(button);
    }
    m_useRadio->setAccessibleName(tr("Use the radio's AGC"));
    m_useAether->setAccessibleName(tr("Use AetherAGC"));
    toolbar->addSpacing(8);
    // Each AGC has its own keys, and only those of the one at work are shown.
    const auto addSpeed = [this, toolbar](const Speed& speed, bool aether) {
        const QString mode = QString::fromLatin1(speed.mode);
        auto* button = new QPushButton(tr(speed.text));
        button->setObjectName((aether ? QStringLiteral("aetherAgcOwnSpeed_")
                                      : QStringLiteral("aetherAgcSpeed_")) + mode);
        button->setAccessibleName((aether ? tr("AetherAGC %1") : tr("Radio AGC %1"))
                                      .arg(button->text()));
        button->setProperty("agcMode", mode);
        button->setCheckable(true);
        if (aether) {
            button->hide();
        }
        stagelight::styleToggle(button);
        connect(button, &QPushButton::clicked, this, [this, mode, aether] {
            if (aether) {
                if (m_controller) {
                    m_controller->setSpeed(mode);
                }
            } else if (m_slice) {
                stopSweep(tr("You changed the AGC speed."));
                m_slice->setAgcMode(mode);
            }
            refresh();  // the slice decides what is lit, not the click
        });
        (aether ? m_aetherSpeeds : m_speeds).push_back(button);
        toolbar->addWidget(button);
    };
    for (const Speed& speed : kSpeeds) {
        addSpeed(speed, false);
    }
    for (const Speed& speed : kSpeeds) {
        if (qstrcmp(speed.mode, "off") != 0) {  // off is the radio's
            addSpeed(speed, true);
        }
    }
    toolbar->addStretch(1);
    m_find = new QPushButton;
    m_find->setObjectName(QStringLiteral("aetherAgcFindKnee"));
    stagelight::styleToggle(m_find);
    connect(m_find, &QPushButton::clicked, this, [this] {
        if (isSweeping()) {
            stopSweep(tr("You stopped it."));
        } else {
            findKnee();
        }
    });
    toolbar->addWidget(m_find);
    m_beforeNr = new QPushButton(tr("Before NR"));
    m_beforeNr->setObjectName(QStringLiteral("aetherAgcBeforeNr"));
    m_beforeNr->setAccessibleName(tr("AetherAGC before the noise reduction"));
    m_beforeNr->setCheckable(true);
    m_beforeNr->hide();
    stagelight::styleToggle(m_beforeNr);
    connect(m_beforeNr, &QPushButton::clicked, this, [this](bool on) {
        if (m_controller) {
            m_controller->setBeforeNoiseReduction(on);
        }
        refresh();
    });
    toolbar->addWidget(m_beforeNr);
    m_auto = new QPushButton;
    nameChoices();
    m_auto->setObjectName(QStringLiteral("aetherAgcAuto"));
    m_auto->setAccessibleName(tr("Auto AGC"));
    m_auto->setCheckable(true);
    stagelight::styleToggle(m_auto);
    connect(m_auto, &QPushButton::clicked, this, [this](bool on) {
        if (m_controller) {
            m_controller->setAuto(on);
        }
        refresh();
    });
    toolbar->addWidget(m_auto);
    root->addLayout(toolbar);

    m_view = new AgcKneeView;
    m_view->setRunning(true);
    m_levels = new AetherAgcView(audio);
    m_pictures = new QStackedWidget;
    m_pictures->addWidget(m_view);
    m_pictures->addWidget(m_levels);
    root->addWidget(m_pictures, 1);

    auto* foot = new QHBoxLayout;
    foot->setSpacing(12);
    m_threshold = new LightKnob(tr("AGC-T"));
    m_threshold->setObjectName(QStringLiteral("aetherAgcThreshold"));
    m_threshold->setPhysicalStep(1.0f);
    m_threshold->setLabelFormat([](float v) { return QString::number(qRound(v)); });
    connect(m_threshold, &ClientCompKnob::valueChanged, this, [this](float value) {
        if (!m_slice) {
            return;
        }
        stopSweep(tr("You moved AGC-T."));
        m_slice->setAgcTKnobLevel(qRound(value));
        refresh();
    });
    foot->addWidget(m_threshold);
    m_aetherThreshold = new LightKnob(tr("Threshold"));
    m_aetherThreshold->setObjectName(QStringLiteral("aetherAgcOwnThreshold"));
    m_aetherThreshold->setPhysicalStep(1.0f);
    m_aetherThreshold->setLabelFormat([](float v) { return tr("%1 dB").arg(qRound(v)); });
    m_aetherThreshold->setRange(kLowestDb, kHighestDb);
    m_aetherThreshold->setDefault(-60.0f);
    m_aetherThreshold->setValueFromNorm(
        [](float n) { return kLowestDb + n * (kHighestDb - kLowestDb); });
    m_aetherThreshold->setNormFromValue(
        [](float v) { return (v - kLowestDb) / (kHighestDb - kLowestDb); });
    connect(m_aetherThreshold, &ClientCompKnob::valueChanged, this, [this](float value) {
        if (m_controller) {
            m_controller->setThresholdDb(value);  // Auto AGC lets go
        }
        refresh();
    });
    foot->addWidget(m_aetherThreshold);
    auto* words = new QVBoxLayout;
    words->setSpacing(2);
    m_title = new QLabel;
    m_title->setObjectName(QStringLiteral("aetherAgcStatus"));
    m_detail = new QLabel;
    m_detail->setObjectName(QStringLiteral("aetherAgcDetail"));
    m_detail->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(m_title, QStringLiteral(
        "QLabel { background: transparent; color: {{color.canon.ink}}; font-size: 13px; "
        "font-weight: 600; }"));
    ThemeManager::instance().applyStyleSheet(m_detail, QStringLiteral(
        "QLabel { background: transparent; color: {{color.canon.inkSoft}}; font-size: 11px; }"));
    words->addStretch(1);
    words->addWidget(m_title);
    words->addWidget(m_detail);
    words->addStretch(1);
    foot->addLayout(words, 1);
    root->addLayout(foot);

    connect(&m_calibrator, &AgcTCalibrator::pointAdded, this, [this] {
        if (isSweeping()) {
            m_view->setCurve(m_calibrator.curve());
        }
    });
    connect(&m_calibrator, &AgcTCalibrator::finished, this, &StripAgcPanel::sweepEnded);
    connect(&m_calibrator, &AgcTCalibrator::noAudio, this, [this] { finish(Outcome::NoAudio); });
    connect(&m_calibrator, &AgcTCalibrator::noKnee, this, [this] { finish(Outcome::NoKnee); });

    // Looks at what a dozen signals would tell: the mutes and gains of every
    // slice, the noise reductions of this computer and of the radio, the dial.
    m_tick = new QTimer(this);
    m_tick->setInterval(kTickMs);
    connect(m_tick, &QTimer::timeout, this, &StripAgcPanel::refresh);
    refresh();
}

StripAgcPanel::~StripAgcPanel()
{
    // levelChanged comes from the audio thread: cut it before the members go.
    disconnect(m_level);
    disconnect(&m_calibrator, nullptr, this, nullptr);
    if (m_calibrator.isRunning()) {
        m_calibrator.stop();
    }
}

void StripAgcPanel::setRadio(RadioModel* radio)
{
    if (m_radio == radio) {
        return;
    }
    if (m_radio) {
        disconnect(m_radio, nullptr, this, nullptr);
        disconnect(&m_radio->meterModel(), nullptr, this, nullptr);
    }
    m_radio = radio;
    if (radio) {
        connect(&radio->meterModel(), &MeterModel::sLevelChanged, this, &StripAgcPanel::noteSLevel);
        // Not left to the tick: a sweep must not take one step on the air.
        connect(radio, &RadioModel::radioTransmittingChanged, this, &StripAgcPanel::refresh);
        // While the radio can still be told: puts AGC-T back.
        connect(radio, &RadioModel::aboutToDisconnect, this, [this] { stopSweep(tr("The radio disconnected.")); });
    }
    refresh();
}

void StripAgcPanel::setSlice(SliceModel* slice)
{
    if (m_slice == slice) {
        return;
    }
    stopSweep(tr("You changed the slice."));
    if (m_slice) {
        disconnect(m_slice, nullptr, this, nullptr);
    }
    m_slice = slice;
    m_calibrator.setSlice(slice);
    m_outcome = Outcome::None;
    m_found = -1;
    m_view->setKnee(-1);
    m_view->setCurve({});
    if (slice) {
        connect(slice, &SliceModel::agcModeChanged, this, [this] {
            stopSweep(tr("The AGC speed changed."));
            refresh();
        });
        connect(slice, &SliceModel::agcThresholdChanged, this, &StripAgcPanel::thresholdMoved);
        connect(slice, &SliceModel::agcOffLevelChanged, this, &StripAgcPanel::refresh);
        connect(slice, &SliceModel::agcThresholdModeChanged, this, &StripAgcPanel::refresh);
    }
    refresh();
}

void StripAgcPanel::setController(AetherAgcController* controller)
{
    if (m_controller) {
        disconnect(m_controller, nullptr, this, nullptr);
    }
    m_controller = controller;
    if (controller) {
        connect(controller, &AetherAgcController::changed, this, &StripAgcPanel::refresh);
    }
    refresh();
}

bool StripAgcPanel::showsAetherAgc() const
{
    return m_controller && m_controller->isOn();
}

void StripAgcPanel::chooseAetherAgc(bool aether)
{
    if (m_controller) {
        stopSweep(tr("You changed the AGC."));  // puts AGC-T back first
        m_controller->setOn(aether);
    }
    refresh();
}

QString StripAgcPanel::reasonNotToSweep() const
{
    if (showsAetherAgc()) {
        return tr("AetherAGC is on.");
    }
    if (!m_slice) {
        return tr("No slice.");
    }
    if (m_slice->externalReceiveReplacementActive()) {
        return tr("This slice plays another receiver.");
    }
    if (m_radio) {
        if (!m_radio->isConnected()) {
            return tr("Connect to a radio first.");
        }
        const RadioCapabilities caps = m_radio->backendCapabilities();
        if (!caps.hasAgcThreshold
            || (caps.receiveDspControl && !caps.receiveDspControl->supports(
                    ReceiveDspControl::Feature::Agc, m_slice->mode()))) {
            return tr("This radio has no AGC-T here.");
        }
        if (m_radio->isRadioTransmitting()) {
            return tr("Not while transmitting.");
        }
    }
    if (m_slice->agcMode() == QLatin1String("off")) {
        return tr("Pick Slow, Med or Fast first: without AGC there is no knee.");
    }
    if (m_slice->automaticAgcThresholdActiveOrPending()) {
        return tr("The radio's own Auto AGC-T is on. Move AGC-T to take over.");
    }
    if (!m_slice->agcCalibrationAllowed()) {
        return tr("Waiting for the radio.");
    }
    if (m_audio && (m_audio->nr2Enabled() || m_audio->rn2Enabled() || m_audio->nr4Enabled()
                    || m_audio->dfnrEnabled() || m_audio->mnrEnabled() || m_audio->nvAfxEnabled()
                    || m_audio->nnrEnabled())) {
        return tr("Turn off AetherNR first: it hides the noise.");
    }
    if (m_slice->nrOn() || m_slice->nrlOn() || m_slice->nrsOn() || m_slice->rnnOn()
        || m_slice->nrfOn()) {
        return tr("Turn off the radio's noise reduction first: it hides the noise.");
    }
    if (m_slice->squelchOn()) {
        return tr("Turn off squelch first: it hides the noise.");
    }
    if (m_slice->audioMute() || m_slice->audioGain() <= 0.0f) {
        return tr("Turn up this slice first: the sweep listens to it.");
    }
    if (m_radio && std::ranges::any_of(m_radio->slices(), [this](const SliceModel* other) {
            return other && other != m_slice && !other->audioMute() && other->audioGain() > 0.0f;
        })) {
        return tr("Mute the other slices first: the sweep hears them too.");
    }
    return {};
}

// ── The sweep ───────────────────────────────────────────────────────────

void StripAgcPanel::findKnee()
{
    if (isSweeping() || !reasonNotToSweep().isEmpty()) {
        refresh();
        return;
    }
    m_calibrator.setSlice(m_slice);  // a reconnect keeps the object, not the session
    m_calibrator.resetLevel();
    m_before = m_slice->agcThreshold();
    m_mhz = m_slice->frequency();
    m_heardWith = heardWith();
    if (m_controller) {
        m_controller->clearNote();
    }
    m_found = -1;
    m_sLevels.clear();
    m_outcome = Outcome::None;
    m_view->setKnee(-1);
    m_view->setCurve({});
    if (m_audio) {
        m_level = connect(m_audio, &AudioEngine::levelChanged, this,
                          [this](float rms) { m_calibrator.onAudioLevel(rms); });
    }
    m_tick->start();
    m_calibrator.startAutoSweep();
    refresh();
}

// What changes the level of the noise besides AGC-T.
QVariantList StripAgcPanel::heardWith() const
{
    return {m_slice->audioGain(), m_slice->mode(), m_slice->filterLow(), m_slice->filterHigh(),
            m_slice->rfGain(), m_slice->rxAntenna()};
}

void StripAgcPanel::stopSweep(const QString& why)
{
    if (!isSweeping()) {
        return;
    }
    m_stoppedBy = why;
    m_calibrator.stop();  // puts AGC-T back, then sweepEnded()
}

void StripAgcPanel::sweepEnded()
{
    if (!m_stoppedBy.isEmpty() || !m_calibrator.hasRecommendation()) {
        finish(Outcome::Stopped);  // noAudio and noKnee, if it was one, follow
        return;
    }
    if (sLevelSpreadDb() > kLargestSpreadDb) {
        m_calibrator.stop();  // ended, so this only puts AGC-T back
        finish(Outcome::Signal);
        return;
    }
    m_found = m_calibrator.recommendedValue();
    finish(Outcome::Found);
}

void StripAgcPanel::finish(Outcome outcome)
{
    disconnect(m_level);
    m_outcome = outcome;
    m_stoppedDetail = std::exchange(m_stoppedBy, QString());
    m_view->setKnee(outcome == Outcome::Found ? m_found : -1);
    refresh();
}

void StripAgcPanel::noteSLevel(int sliceId, float dbm)
{
    if (isSweeping() && m_slice && sliceId == m_slice->sliceId() && std::isfinite(dbm)) {
        m_sLevels.push_back(dbm);
    }
}

float StripAgcPanel::sLevelSpreadDb() const
{
    if (m_sLevels.size() < 10) {
        return 0.0f;  // no S-meter to go by
    }
    std::vector<float> sorted = m_sLevels;
    std::ranges::sort(sorted);
    return sorted[sorted.size() * 9 / 10] - sorted[sorted.size() / 10];
}

void StripAgcPanel::thresholdMoved(int value)
{
    // The sweep's own steps come back here, on some radios a step or two late.
    const int step = m_calibrator.sweepValue();
    const bool ours = value == step
        || (value > step && value - step <= 2 * AgcTCalibrator::kSweepStep
            && value % AgcTCalibrator::kSweepStep == 0);
    if (isSweeping() && !ours) {
        // Moved from elsewhere. That value stands, not the one before the sweep.
        stopSweep(tr("AGC-T was moved."));
        if (m_slice) {
            m_slice->setAgcThreshold(value);
        }
    }
    refresh();
}

// ── What the page shows ─────────────────────────────────────────────────

void StripAgcPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    m_tick->start();
    refresh();
}

void StripAgcPanel::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    nameChoices();
}

// The toolbar's seven buttons do not fit the smallest window with full names.
void StripAgcPanel::nameChoices()
{
    const bool narrow = width() < 440;
    m_useRadio->setText(narrow ? tr("Radio") : tr("Radio AGC"));
    m_useAether->setText(narrow ? tr("Aether") : tr("AetherAGC"));
    m_auto->setText(narrow ? tr("Auto") : tr("Auto AGC"));
}

void StripAgcPanel::refresh()
{
    const QString reason = reasonNotToSweep();
    if (isSweeping()) {
        if (!reason.isEmpty()) {
            stopSweep(reason);
            return;  // it ended in a refresh()
        }
        if (std::abs(m_slice->frequency() - m_mhz) > 1.0e-7) {
            stopSweep(tr("You retuned."));
            return;
        }
        if (heardWith() != m_heardWith) {
            stopSweep(tr("The volume, mode, filter or antenna changed."));
            return;
        }
    } else if (!isVisible()) {
        m_tick->stop();
    }
    const bool sweeping = isSweeping();

    const bool aether = showsAetherAgc();
    const QString against = m_controller ? m_controller->reasonAgainst() : QString();
    m_useRadio->setVisible(m_controller);
    m_useAether->setVisible(m_controller);
    m_useRadio->setChecked(!aether);
    m_useAether->setChecked(aether);
    m_useAether->setEnabled(aether || against.isEmpty());
    const QString radioHint = tr("The radio levels the audio.");
    const QString aetherHint = aether || against.isEmpty()
        ? tr("AetherSDR levels PC Audio, and the radio's AGC goes off.") : against;
    m_useRadio->setToolTip(radioHint);
    m_useRadio->setAccessibleDescription(radioHint);
    m_useAether->setToolTip(aetherHint);
    m_useAether->setAccessibleDescription(aetherHint);
    m_find->setVisible(!aether);
    m_auto->setVisible(aether);
    m_beforeNr->setVisible(aether);
    m_threshold->setVisible(!aether);
    m_aetherThreshold->setVisible(aether);
    m_pictures->setCurrentWidget(aether ? static_cast<QWidget*>(m_levels) : m_view);
    m_levels->setRunning(aether);
    for (QPushButton* button : m_speeds) {
        button->setVisible(!aether);
    }
    for (QPushButton* button : m_aetherSpeeds) {
        button->setVisible(aether);
    }
    if (aether) {
        refreshAetherAgc();
        return;
    }

    const QString mode = m_slice ? m_slice->receiveAgcMode() : QString();
    const bool connected = m_radio && m_radio->isConnected();
    const RadioCapabilities caps = connected ? m_radio->backendCapabilities() : RadioCapabilities{};
    const bool external = m_slice && m_slice->externalReceiveReplacementActive();
    const bool hasAgc = m_slice && (external || !caps.receiveDspControl
        || caps.receiveDspControl->supports(ReceiveDspControl::Feature::Agc, m_slice->mode()));
    for (QPushButton* button : m_speeds) {
        const QString own = button->property("agcMode").toString();
        const bool offered = hasAgc && (external || caps.agcModes.contains(own));
        button->setChecked(own == mode);
        button->setEnabled(offered);
        const QString hint = offered ? tr("The radio's AGC speed.")
                                     : tr("Not available on this radio in this mode.");
        button->setToolTip(hint);
        button->setAccessibleDescription(hint);
    }

    const bool hasThreshold = hasAgc && (external || !connected || caps.hasAgcThreshold);
    const bool off = m_slice && m_slice->agcTKnobUsesOffLevel();
    const int level = m_slice ? m_slice->agcTKnobLevel() : 0;
    m_threshold->setEnabled(hasThreshold);
    m_threshold->setLit(hasThreshold);
    const QString turns = !hasThreshold ? tr("Not available on this radio in this mode.")
        : off ? tr("AGC is off: the fixed gain.")
              : tr("How far the radio's AGC may turn weak signals up.");
    m_threshold->setToolTip(turns);
    m_threshold->setAccessibleDescription(turns);
    {
        const QSignalBlocker blocker(m_threshold);
        const float low = m_slice ? m_slice->agcTKnobMinimum() : 0.0f;
        const float high = m_slice ? m_slice->agcTKnobMaximum() : 100.0f;
        m_threshold->setRange(low, high);
        m_threshold->setValueFromNorm([=](float n) { return low + n * (high - low); });
        m_threshold->setNormFromValue([=](float v) { return (v - low) / (high - low); });
        // A double-click: the radio's own start values.
        m_threshold->setDefault(external ? static_cast<float>(level) : off ? 10.0f : 65.0f);
        m_threshold->setValue(static_cast<float>(level));
    }

    m_find->setText(sweeping ? tr("Stop") : tr("Find knee"));
    m_find->setAccessibleName(sweeping ? tr("Stop the sweep") : tr("Find knee"));
    m_find->setEnabled(sweeping || reason.isEmpty());
    const QString does = reason.isEmpty()
        ? tr("Sweeps AGC-T for about 7 seconds and sets it to the knee.") : reason;
    m_find->setToolTip(does);
    m_find->setAccessibleDescription(does);

    m_view->setSweeping(sweeping);
    m_view->setCurrent(!external && !off && hasThreshold ? level : -1, tr("AGC-T, set in the radio"));
    showStatus(reason);
}

void StripAgcPanel::refreshAetherAgc()
{
    const QString hint = tr("How fast AetherAGC turns the volume up again.");
    for (QPushButton* button : m_aetherSpeeds) {
        button->setChecked(button->property("agcMode").toString() == m_controller->speed());
        button->setToolTip(hint);
        button->setAccessibleDescription(hint);
    }
    const QString method = m_controller->noiseReduction();
    m_beforeNr->setEnabled(!method.isEmpty());
    m_beforeNr->setChecked(m_controller->isBeforeNoiseReduction());
    const QString where = method.isEmpty() ? tr("Turn on a noise reduction on AetherNR first.")
        : tr("Levels the audio before %1 instead of after it. Remembered for each method.").arg(method);
    m_beforeNr->setToolTip(where);
    m_beforeNr->setAccessibleDescription(where);
    const bool automatic = m_controller->isAuto();
    m_auto->setChecked(automatic);
    const QString does = tr("Keeps the threshold just over the noise. Moving the threshold "
                            "switches it off.");
    m_auto->setToolTip(does);
    m_auto->setAccessibleDescription(does);
    const QString turns = tr("Signals over this level come out equally loud.");
    m_aetherThreshold->setToolTip(turns);
    m_aetherThreshold->setAccessibleDescription(turns);
    {
        const QSignalBlocker blocker(m_aetherThreshold);
        m_aetherThreshold->setValue(static_cast<float>(m_controller->thresholdDb()));
    }
    m_title->setText(automatic ? tr("AetherAGC, threshold automatic") : tr("AetherAGC"));
    m_detail->setText(tr("The radio's AGC is off, so its speaker and headphones are not leveled."));
}

void StripAgcPanel::showStatus(const QString& reason)
{
    QString title;
    QString detail = reason;
    const auto otherwise = [&](const QString& text) {
        if (detail.isEmpty()) {
            detail = text;
        }
    };
    if (isSweeping()) {
        title = tr("Sweeping AGC-T");
        detail = tr("About 7 s. The volume goes up and down.");
    } else {
        const QString back = tr("AGC-T is back at %1.").arg(m_before);
        switch (m_outcome) {
        case Outcome::None:
            title = tr("Find knee sets AGC-T");
            otherwise(tr("Tune to a quiet frequency first. Takes about 7 s."));
            break;
        case Outcome::Found:
            if (m_slice && m_slice->agcThreshold() == m_found) {
                title = tr("Knee found, AGC-T set to %1").arg(m_found);
                otherwise(tr("It was %1. Measured on %2 MHz; sweep again after a band change.")
                              .arg(m_before).arg(m_mhz, 0, 'f', 3));
            } else {
                title = tr("The knee was at %1").arg(m_found);
                otherwise(tr("Measured on %1 MHz. AGC-T was moved since.").arg(m_mhz, 0, 'f', 3));
            }
            break;
        case Outcome::NoKnee:
            title = tr("No knee found");
            detail = back + QLatin1Char(' ') + tr("The noise hardly changed.");
            break;
        case Outcome::Signal:
            title = tr("A signal came up");
            detail = back + QLatin1Char(' ') + tr("Try a quiet frequency.");
            break;
        case Outcome::NoAudio:
            title = tr("No audio to measure");
            detail = back + QLatin1Char(' ') + tr("Turn on PC Audio.");
            break;
        case Outcome::Stopped:
            title = tr("Sweep stopped");
            otherwise(m_stoppedDetail);
            break;
        }
    }
    if (m_controller && !m_controller->lastNote().isEmpty() && !isSweeping()) {
        title = tr("AetherAGC went off");
        detail = m_controller->lastNote();
        if (m_slice && m_slice->agcMode() != QLatin1String("off")) {
            detail += QLatin1Char(' ') + tr("The radio's AGC is back.");
        }
    }
    m_title->setText(title);
    m_detail->setText(detail);
}

}  // namespace AetherSDR
