#include "StripReadabilityPanel.h"

#include "Theme.h"
#include "core/AudioEngine.h"
#include "core/ThemeManager.h"

#include <QAccessible>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QSlider>
#include <QStringList>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

constexpr const char* kPanelStyle =
    "QWidget { background: {{color.background.0}}; color: {{color.text.primary}}; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 12px; }";
constexpr const char* kValueStyle =
    "QLabel { color: {{color.text.primary}}; font-size: 14px; font-weight: bold; }";
constexpr const char* kWarningStyle =
    "QLabel { background: {{color.background.warning}}; color: {{color.accent.warning}}; "
    "border: 1px solid {{color.accent.warning}}; border-radius: 4px; padding: 7px; "
    "font-size: 11px; }";

// Text that changes has to reach a screen reader as a change.
void setLiveText(QLabel* label, const QString& text)
{
    if (label->text() == text) {
        return;
    }
    label->setText(text);
    label->setAccessibleDescription(text);
    QAccessibleEvent event(label, QAccessible::DescriptionChanged);
    QAccessible::updateAccessibility(&event);
}

}  // namespace

StripReadabilityPanel::StripReadabilityPanel(AudioEngine* engine, QWidget* parent)
    : QWidget(parent)
    , m_audio(engine)
{
    ThemeManager::instance().applyStyleSheet(this, kPanelStyle);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 8, 16, 14);
    root->setSpacing(12);

    auto* intro = new QLabel(tr("Makes your voice easier to copy through noise, at the same "
                                "peak power. For SSB."));
    intro->setWordWrap(true);
    root->addWidget(intro);
    root->addStretch(1);

    auto* row = new QHBoxLayout;
    row->setSpacing(10);
    row->addWidget(new QLabel(tr("Natural")));
    m_amount = new QSlider(Qt::Horizontal);
    m_amount->setObjectName(QStringLiteral("readabilityAmountSlider"));
    m_amount->setAccessibleName(tr("Readability, natural to pile-up"));
    m_amount->setAccessibleDescription(
        tr("0 to 100 percent. Up to 50 costs nothing on a clear signal; 100 is for weak signals."));
    m_amount->setRange(0, 100);
    m_amount->setPageStep(10);
    m_amount->setTickPosition(QSlider::TicksBelow);
    m_amount->setTickInterval(25);
    m_amount->setToolTip(tr("Natural keeps your voice as it is. Toward Pile-up it carries "
                            "further into noise and sounds harder on a strong signal."));
    applyPrimarySliderStyle(m_amount);
    row->addWidget(m_amount, 1);
    row->addWidget(new QLabel(tr("Pile-up")));
    m_amountValue = new QLabel;
    m_amountValue->setMinimumWidth(56);
    m_amountValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    ThemeManager::instance().applyStyleSheet(m_amountValue, kValueStyle);
    row->addWidget(m_amountValue);
    root->addLayout(row);

    m_guidance = new QLabel;
    m_guidance->setObjectName(QStringLiteral("readabilityGuidance"));
    m_guidance->setAccessibleName(tr("What this position is for"));
    m_guidance->setAlignment(Qt::AlignCenter);
    m_guidance->setWordWrap(true);
    root->addWidget(m_guidance);
    root->addStretch(1);

    m_warning = new QLabel;
    m_warning->setObjectName(QStringLiteral("readabilityWarning"));
    m_warning->setAccessibleName(tr("Readability warning"));
    m_warning->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(m_warning, kWarningStyle);
    m_warning->hide();
    root->addWidget(m_warning);

    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("readabilityStatus"));
    m_status->setAccessibleName(tr("Readability status"));
    m_status->setWordWrap(true);
    root->addWidget(m_status);

    syncControlsFromEngine();

    connect(m_amount, &QSlider::valueChanged, this, [this](int percent) {
        if (m_audio) {
            m_audio->setClientClarityTxPercent(percent);
        }
        refreshGuidance();
    });
    if (m_audio) {
        connect(m_audio, &AudioEngine::clientClarityStateChanged,
                this, &StripReadabilityPanel::syncControlsFromEngine);
    }
}

void StripReadabilityPanel::syncControlsFromEngine()
{
    if (!m_audio) {
        return;
    }
    const QSignalBlocker block(m_amount);
    m_amount->setValue(m_audio->clientClarityTxPercent());
    refreshGuidance();
    refreshStatus();
}

void StripReadabilityPanel::setTxFilterCutoffs(int lowHz, int highHz)
{
    m_filterLowHz = lowHz;
    m_filterHighHz = highHz;
    refreshStatus();
}

void StripReadabilityPanel::setRadioVoiceStages(const QString& stages, const QString& applet)
{
    m_radioStages = stages;
    m_radioStagesApplet = applet;
    refreshStatus();
}

QString StripReadabilityPanel::unavailableReason() const
{
    if (!m_audio) {
        return {};
    }
    switch (m_audio->clientClarityTxData()) {
    case AudioEngine::ClarityData::Ready:
        return {};
    case AudioEngine::ClarityData::Missing:
        return tr("Readability is not available: its data file is missing from this copy of "
                  "AetherSDR. Reinstall AetherSDR to get it back.");
    case AudioEngine::ClarityData::Unusable:
        break;
    }
    return tr("Readability is not available: its data file is damaged or belongs to another "
              "version of AetherSDR. Reinstall AetherSDR to get it back.");
}

QString StripReadabilityPanel::guidanceFor(int percent)
{
    if (percent <= 50) {
        return tr("Rag-chews and good paths: no words lost on a clear signal.");
    }
    if (percent <= 75) {
        return tr("Everyday DX: most of the gain on weak signals. A clear signal loses 1 or 2 "
                  "words in 100.");
    }
    return tr("Pile-ups and weak signals only: sounds hard on a clear signal.");
}

void StripReadabilityPanel::refreshGuidance()
{
    m_amountValue->setText(tr("%1 %").arg(m_amount->value()));
    setLiveText(m_guidance, guidanceFor(m_amount->value()));
}

void StripReadabilityPanel::refreshStatus()
{
    if (!m_audio) {
        return;
    }
    const QString unavailable = unavailableReason();
    m_amount->setEnabled(unavailable.isEmpty());
    // A disabled control says why on the accessible channel.
    if (!unavailable.isEmpty()) {
        m_amount->setAccessibleDescription(unavailable);
    }

    QStringList warnings;
    QString status;
    const bool on = m_audio->clientClarityTxEnabled();
    if (!unavailable.isEmpty()) {
        warnings << unavailable;
    } else if (!on) {
        status = tr("Off. Tick Readability in the stage list to switch it on.");
    } else if (!m_audio->txVoiceMode()) {
        status = tr("Standing by: the transmit slice is not in a voice mode, so Readability "
                    "leaves the audio alone.");
    } else {
        status = tr("On. Sends %1–%2 Hz and adds %3 ms of delay.")
                     .arg(AudioEngine::kClientClarityLowHz)
                     .arg(AudioEngine::kClientClarityHighHz)
                     .arg(qRound(m_audio->clientClarityTxDelayMs()));
    }
    if (unavailable.isEmpty() && on) {
        if (!m_radioStages.isEmpty()) {
            warnings << tr("On in the radio: %1. It processes your voice again after "
                           "Readability. Switch it off in the %2 applet.")
                            .arg(m_radioStages, m_radioStagesApplet);
        }
        if (m_filterHighHz > m_filterLowHz
            && (m_filterLowHz > AudioEngine::kClientClarityLowHz
                || m_filterHighHz < AudioEngine::kClientClarityHighHz)) {
            warnings << tr("The radio's transmit filter is %1–%2 Hz, narrower than the %3–%4 Hz "
                           "Readability sends. A narrower filter brings back peaks that "
                           "Readability removed, so widen it.")
                            .arg(m_filterLowHz)
                            .arg(m_filterHighHz)
                            .arg(AudioEngine::kClientClarityLowHz)
                            .arg(AudioEngine::kClientClarityHighHz);
        }
    }
    setLiveText(m_status, status);
    m_status->setVisible(!status.isEmpty());
    setLiveText(m_warning, warnings.join(QLatin1Char('\n')));
    m_warning->setVisible(!warnings.isEmpty());
}

}  // namespace AetherSDR
