#include "StripDiversityPanel.h"

#include "DiversityLevelsView.h"
#include "DiversityView.h"
#include "StageControls.h"
#include "core/ThemeManager.h"
#include "models/DiversityModel.h"
#include "models/SliceModel.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>
#include <numbers>

namespace AetherSDR {

namespace {
constexpr int kTickMs = 250;
constexpr float kDegrees = static_cast<float>(180.0 / std::numbers::pi);
}  // namespace

StripDiversityPanel::StripDiversityPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("stripDiversityPanel"));
    resize(500, 380);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 0, 8, 8);
    root->setSpacing(6);

    auto* toolbar = new QHBoxLayout;
    toolbar->setSpacing(4);
    m_div = new QPushButton(tr("DIV"));
    m_div->setObjectName(QStringLiteral("aetherDiversityDiv"));
    m_div->setAccessibleName(tr("Diversity"));
    m_div->setToolTip(tr("Receive this slice on both antennas."));
    m_esc = new QPushButton(tr("ESC"));
    m_esc->setObjectName(QStringLiteral("aetherDiversityEsc"));
    m_esc->setAccessibleName(tr("ESC"));
    m_auto = new QPushButton(tr("Auto ESC"));
    m_auto->setObjectName(QStringLiteral("aetherDiversityAutoEsc"));
    m_auto->setAccessibleName(tr("Auto ESC"));
    m_compare = new QPushButton(tr("Compare"));
    m_compare->setObjectName(QStringLiteral("aetherDiversityCompare"));
    m_compare->setAccessibleName(tr("Compare with one antenna"));
    m_compare->setToolTip(tr("Plays the better antenna alone. Click again for Auto ESC."));
    m_show = new QPushButton;
    m_show->setObjectName(QStringLiteral("aetherDiversityShow"));
    m_show->setAccessibleName(tr("Second antenna in the panadapter"));
    for (QPushButton* button : {m_div, m_esc, m_auto, m_compare, m_show}) {
        button->setCheckable(true);
        stagelight::styleToggle(button);
        toolbar->addWidget(button);
    }
    connect(m_div, &QPushButton::clicked, this, [this](bool on) {
        if (SliceModel* slice = m_model ? m_model->slice() : nullptr) {
            slice->setDiversity(on);
        }
        refresh();
    });
    connect(m_esc, &QPushButton::clicked, this, [this](bool on) {
        if (m_model) {
            m_model->setEscOn(on);
        }
        refresh();
    });
    connect(m_auto, &QPushButton::clicked, this, [this](bool on) {
        if (m_model) {
            m_model->setOn(on);
        }
        refresh();  // the model decides what is lit, not the click
    });
    connect(m_compare, &QPushButton::clicked, this, [this](bool on) {
        if (m_model) {
            m_model->setComparing(on);
        }
        refresh();
    });
    connect(m_show, &QPushButton::clicked, this, [this](bool on) {
        if (m_model) {
            m_model->setSecondShown(on);
        }
        refresh();
    });
    toolbar->addStretch(1);
    root->addLayout(toolbar);

    m_levels = new DiversityLevelsView;
    root->addWidget(m_levels, 1);
    m_view = new DiversityView;
    root->addWidget(m_view, 1);

    auto* foot = new QHBoxLayout;
    foot->setSpacing(12);
    m_phase = new LightKnob(tr("Phase"));
    m_phase->setObjectName(QStringLiteral("aetherDiversityPhase"));
    m_phase->setRange(0.0f, 360.0f);
    m_phase->setValueFromNorm([](float n) { return 360.0f * n; });
    m_phase->setNormFromValue([](float v) { return v / 360.0f; });
    m_phase->setPhysicalStep(1.0f);
    m_phase->setLabelFormat([](float v) { return QString::number(qRound(v) % 360) + QChar(0x00b0); });
    m_gain = new LightKnob(tr("Gain"));
    m_gain->setObjectName(QStringLiteral("aetherDiversityGain"));
    m_gain->setRange(0.0f, 2.0f);
    m_gain->setValueFromNorm([](float n) { return 2.0f * n; });
    m_gain->setNormFromValue([](float v) { return v / 2.0f; });
    m_gain->setPhysicalStep(0.01f);
    m_gain->setLabelFormat([](float v) { return QString::number(v, 'f', 2); });
    connect(m_phase, &ClientCompKnob::valueChanged, this, [this](float v) { setEsc(true, v / kDegrees); });
    connect(m_gain, &ClientCompKnob::valueChanged, this, [this](float v) { setEsc(false, v); });
    foot->addWidget(m_phase);
    foot->addWidget(m_gain);
    m_level = new QPushButton(tr("Auto Level"));
    m_level->setObjectName(QStringLiteral("aetherDiversityAutoLevel"));
    m_level->setAccessibleName(tr("Auto Level"));
    m_level->setCheckable(true);
    stagelight::styleToggle(m_level);
    connect(m_level, &QPushButton::clicked, this, [this](bool on) {
        if (m_model) {
            m_model->setAutoLevelOn(on);
        }
        refresh();
    });
    foot->addWidget(m_level);
    auto* words = new QVBoxLayout;
    words->setSpacing(2);
    m_title = new QLabel;
    m_title->setObjectName(QStringLiteral("aetherDiversityStatus"));
    m_detail = new QLabel;
    m_detail->setObjectName(QStringLiteral("aetherDiversityDetail"));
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

    // The slice, its antennas and what stands against Auto ESC tell of their
    // changes in many places.
    m_tick = new QTimer(this);
    m_tick->setInterval(kTickMs);
    connect(m_tick, &QTimer::timeout, this, &StripDiversityPanel::refresh);
    refresh();
}

void StripDiversityPanel::setModel(DiversityModel* model)
{
    if (m_model) {
        disconnect(m_model, nullptr, this, nullptr);
    }
    m_model = model;
    if (model) {
        connect(model, &DiversityModel::changed, this, &StripDiversityPanel::refresh);
        connect(model, &DiversityModel::sampled, this, &StripDiversityPanel::showSamples);
        connect(model, &DiversityModel::leveled, this, &StripDiversityPanel::showLevels);
    }
    refresh();
}

void StripDiversityPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    m_tick->start();
    showLevels();  // it took none while hidden
    refresh();
}

void StripDiversityPanel::hideEvent(QHideEvent* event)
{
    m_tick->stop();
    QWidget::hideEvent(event);
}

void StripDiversityPanel::setEsc(bool phase, float value)
{
    // By hand: Auto ESC notices and lets go.
    if (SliceModel* slice = m_model ? m_model->slice() : nullptr) {
        phase ? slice->setEscPhaseShift(value) : slice->setEscGain(value);
    }
    refresh();
}

void StripDiversityPanel::showSamples()
{
    if (isVisible() && m_model) {
        m_view->setSamples(m_model->history(), m_model->latest());
    }
}

void StripDiversityPanel::showLevels()
{
    if (!isVisible() || !m_model) { return; }
    std::vector<DiversityLevelsView::Level> levels;
    levels.reserve(m_model->levels().size());
    for (const DiversityModel::Level& level : m_model->levels()) {
        levels.push_back({level.atMs, level.firstDbm, level.secondDbm});
    }
    m_levels->setLevels(std::move(levels), DiversityModel::kLevelsMs);
}

std::pair<QString, QString> StripDiversityPanel::levelWords() const
{
    const std::optional<DiversityLevelsView::Balance>& balance = m_levels->balance();
    if (!balance) { return {tr("Waiting"), tr("No S-meter readings of both antennas yet.")}; }
    const double lead = balance->leadDb();
    const QString first = m_model->antenna(false);
    const QString second = m_model->antenna(true);
    const QString title = std::abs(lead) < DiversityLevelsView::kEqualDb
        ? tr("Both antennas are equally strong")
        : tr("%1 is stronger by %2 dB").arg(lead > 0.0 ? first : second).arg(std::lround(std::abs(lead)));
    const long percent[2]{std::lround(100.0 * balance->firstShare), std::lround(100.0 * balance->secondShare)};
    const bool firstMore = percent[0] > percent[1];
    return {title, balance->seconds < 5.0 ? tr("Each antenna plays for itself.")
                       : percent[0] == percent[1]
                       ? tr("Neither was the stronger one more often in the last %1 seconds.")
                             .arg(std::lround(balance->seconds))
                       : tr("%1 was the stronger one %2 % of the last %3 seconds.")
                             .arg(firstMore ? first : second).arg(percent[firstMore ? 0 : 1])
                             .arg(std::lround(balance->seconds))};
}

void StripDiversityPanel::refresh()
{
    using Activity = DiversityModel::Activity;
    SliceModel* slice = m_model ? m_model->slice() : nullptr;
    const bool pair = slice && slice->isDiversityParent();
    const bool esc = pair && slice->escEnabled();
    const bool on = m_model && m_model->isOn();
    // Auto ESC turns the radio's ESC off to play the second antenna alone.
    const bool combining = esc || on;
    const bool leveling = m_model && m_model->isAutoLevelOn();
    const QString against = m_model ? m_model->reasonAgainst() : tr("Connect a radio first.");
    {
        const QSignalBlocker div(m_div);
        const QSignalBlocker escOn(m_esc);
        const QSignalBlocker automatic(m_auto);
        const QSignalBlocker compare(m_compare);
        const QSignalBlocker show(m_show);
        const QSignalBlocker level(m_level);
        const QSignalBlocker phase(m_phase);
        const QSignalBlocker gain(m_gain);
        m_div->setChecked(pair);
        m_esc->setChecked(combining);
        m_auto->setChecked(on);
        m_show->setChecked(on && m_model->isSecondShown());
        m_compare->setChecked(on && m_model->isComparing());
        m_level->setChecked(leveling);
        if (slice) {
            m_phase->setValue(slice->escPhaseShift() * kDegrees);
            m_gain->setValue(slice->escGain());
        }
    }
    const QString againstPair = m_model ? m_model->reasonAgainstPairing() : tr("Connect a radio first.");
    // A dimmed control says why.
    const auto offer = [](QWidget* control, const QString& why, const QString& what) {
        control->setEnabled(why.isEmpty());
        control->setToolTip(why.isEmpty() ? what : why);
        control->setAccessibleDescription(why);
    };
    offer(m_div, againstPair, tr("Receive this slice on both antennas."));
    offer(m_esc, pair ? QString() : againstPair.isEmpty() ? tr("Turn on DIV first.") : againstPair,
          on ? tr("Ends Auto ESC and goes back to one antenna in each ear.")
              : esc ? tr("Back to one antenna in each ear.") : tr("Combine both antennas into one signal."));
    m_auto->setEnabled(on || against.isEmpty());
    offer(m_compare, !on ? tr("Turn on Auto ESC first.")
              : m_model->isComparing() || m_model->canCompare() ? QString() : tr("Nothing measured here yet."),
          tr("Plays the better antenna alone. Click again for Auto ESC."));
    m_auto->setToolTip(against.isEmpty()
        ? tr("Finds the best phase and gain and keeps them there. Each time you retune it measures "
             "for about 3 seconds, and you can hear that.")
        : against);
    m_auto->setAccessibleDescription(against);
    for (LightKnob* knob : {m_phase, m_gain}) {
        offer(knob, pair ? QString() : againstPair.isEmpty() ? tr("Turn on DIV first.") : againstPair, {});
        knob->setLit(esc);
        knob->setVisible(combining);
    }
    const QString againstLevel = m_model ? m_model->reasonAgainstAutoLevel() : tr("Connect a radio first.");
    // While it waits it can still be turned off.
    offer(m_level, leveling ? QString() : againstLevel,
          leveling && !againstLevel.isEmpty() ? tr("Auto Level waits. %1").arg(againstLevel)
              : tr("Makes both ears equally loud in the PC audio. The slices' volumes stay as they are."));
    m_view->setVisible(combining);
    m_levels->setVisible(!combining);
    const QString first = m_model ? m_model->antenna(false) : QString();
    const QString second = m_model ? m_model->antenna(true) : QString();
    m_view->setAntennas(first, second);
    const QString show = tr("Show %1").arg(second.isEmpty() ? tr("second antenna") : second);
    if (m_show->text() != show) {
        m_show->setText(show);
        m_show->setAccessibleName(tr("%1 in the panadapter").arg(show));
    }
    offer(m_show, !on ? tr("Turn on Auto ESC first.")
              : m_model->canShowSecond() ? QString() : tr("The second antenna isn't ready yet."),
          tr("The panadapter shows this antenna. What you hear doesn't change."));
    m_view->setSetting(slice ? slice->escPhaseShift() : 0.0, slice ? slice->escGain() : 0.0, esc);

    const QString alone = on && m_model->isSecondAlone() ? second
        : slice && slice->escGain() <= 0.0f ? first : QString();
    QString title;
    QString detail;
    switch (m_model ? m_model->activity() : Activity::Off) {
    case Activity::Off:
        title = esc ? tr("You have the controls") : tr("Off");
        detail = !against.isEmpty() ? against : !m_model->lastNote().isEmpty() ? m_model->lastNote()
            : esc ? tr("Click Auto ESC to hand them over.") : tr("Click Auto ESC to combine both antennas.");
        break;
    case Activity::Starting:
        title = tr("Starting");
        detail = tr("Getting the signals of both antennas.");
        break;
    case Activity::Settling:
        title = tr("Waiting");
        detail = m_model->isRecalled() ? tr("Starts with what worked here last time.")
                                       : tr("Measures once the frequency stays.");
        break;
    case Activity::Measuring:
        title = tr("Measuring");
        detail = tr("About 3 seconds. You can hear it.");
        break;
    case Activity::Steering:
        title = alone.isEmpty() ? tr("Following") : tr("%1 alone").arg(alone);
        detail = alone.isEmpty() ? tr("Both antennas combined.") : tr("Combining them would not be better.");
        break;
    case Activity::NoSignal:
        title = tr("%1 alone").arg(alone.isEmpty() ? first : alone);
        detail = tr("The antennas hear too little in common. Tries again from time to time.");
        break;
    case Activity::Held:
        title = tr("Paused");
        detail = m_model->isReceiverLent() ? tr("TX Linearity is listening to its input.")
            : m_model->isProfileLoading() ? tr("Goes on when the profile is loaded.")
                                             : tr("Goes on when you stop transmitting.");
        break;
    case Activity::TooFar:
        title = tr("Too far off center");
        detail = tr("Move the slice closer to the middle of the panadapter.");
        break;
    }
    if (on && m_model->isComparing() && m_model->canCompare()) {
        const EscAutopilot::Picture& picture = m_model->latest()->picture;
        const double gained = picture.chosenDb - picture.heardDb;
        title = tr("%1 alone, to compare").arg(alone.isEmpty() ? first : alone);
        detail = std::abs(gained) < 0.5 ? tr("Auto ESC would be about the same.")
            : gained > 0.0 ? tr("Auto ESC would be about %1 dB better.").arg(gained, 0, 'f', 1)
                           : tr("Auto ESC would be about %1 dB worse.").arg(-gained, 0, 'f', 1);
    }
    if (pair && !combining) {
        const auto ear = [](const SliceModel* heard) {
            return !heard ? QString() : heard->audioMute() ? tr("muted") : heard->audioPan() < 50 ? tr("left ear")
                : heard->audioPan() > 50 ? tr("right ear") : tr("both ears");
        };
        m_levels->setSides({first, ear(slice)}, {second, ear(m_model->linkedSlice())});
        if (!m_levels->balance()) { showLevels(); }
        std::tie(title, detail) = levelWords();
        m_levels->setMessage(detail);
        const std::optional<double> up[2]{m_model->autoLevelDb(false), m_model->autoLevelDb(true)};
        if (up[0] && up[1]) {
            const auto signedDb = [](double db) {
                const long tenths = std::lround(10.0 * db);
                return (tenths < 0 ? QString(QChar(0x2212)) : tenths > 0 ? QStringLiteral("+") : QString())
                    + QString::number(0.1 * std::abs(tenths), 'f', 1);
            };
            detail = tr("Auto Level: %1 %2 dB, %3 %4 dB.").arg(first, signedDb(*up[0]), second, signedDb(*up[1]));
        } else if (leveling) {
            detail = tr("Auto Level waits. %1").arg(againstLevel);
        } else if (!m_model->autoLevelNote().isEmpty()) {
            detail = m_model->autoLevelNote();
        }
    } else if (!combining) {
        m_levels->setLevels({}, DiversityModel::kLevelsMs);
        m_levels->setMessage(againstPair.isEmpty() ? tr("Turn on DIV to hear both antennas.") : againstPair);
    }
    if (m_title->text() != title) { m_title->setText(title); }
    if (m_detail->text() != detail) { m_detail->setText(detail); }
    m_view->setMessage(on ? title : tr("No measurement"));
    showSamples();
}

}  // namespace AetherSDR
