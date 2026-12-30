#include "StripAetherVoicePanel.h"

#include "AetherVoiceDial.h"
#include "core/AudioEngine.h"
#include "core/ThemeManager.h"
#include "core/dsp/ClarityLive.h"

#include <QAccessible>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStringList>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

constexpr const char* kPanelStyle =
    "QWidget { background: transparent; color: {{color.text.primary}}; }"
    "QLabel  { background: transparent; color: {{color.text.secondary}}; font-size: 12px; }";
constexpr const char* kWarningStyle =
    "QLabel { background: {{color.background.warning}}; color: {{color.accent.warning}}; "
    "border: 1px solid {{color.accent.warning}}; border-radius: 4px; padding: 7px; "
    "font-size: 11px; }";

constexpr const char* kButtonStyle =
    "QPushButton { background: {{color.background.1}}; color: {{color.text.primary}}; "
    "border: 1px solid {{color.accent.warning}}; border-radius: 4px; padding: 5px 14px; "
    "font-size: 12px; }"
    "QPushButton:hover { background: {{color.background.2}}; }"
    "QPushButton:focus { border: 2px solid {{color.accent}}; padding: 4px 13px; }";

QString kiloHertz(int hz)
{
    return QStringLiteral("%1 kHz").arg(QString::number(hz / 1000.0, 'g', 3));
}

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

StripAetherVoicePanel::StripAetherVoicePanel(AudioEngine* engine, QWidget* parent)
    : QWidget(parent)
    , m_audio(engine)
{
    ThemeManager::instance().applyStyleSheet(this, kPanelStyle);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 0, 8, 8);
    root->setSpacing(6);

    auto* what = new QLabel(purpose());
    what->setObjectName(QStringLiteral("aetherVoicePurpose"));
    what->setAlignment(Qt::AlignCenter);
    what->setWordWrap(true);
    root->addWidget(what);

    m_amount = new AetherVoiceDial;
    m_amount->setObjectName(QStringLiteral("aetherVoiceAmountSlider"));
    m_amount->setAccessibleName(tr("AetherVoice, natural to pile-up"));
    m_amount->setToolTip(tr("Natural keeps your voice as it is. Toward Pile-up it carries "
                            "further into noise and sounds harder on a strong signal."));
    if (m_audio) {
        m_amount->setSource({[this](ClarityLive& live) { return m_audio->clientClarityTxLive(live); },
                             [this]() { return m_audio->takeClientClarityTxEnvelopeDb(); }});
    }
    root->addWidget(m_amount, 1);

    m_guidance = new QLabel;
    m_guidance->setObjectName(QStringLiteral("aetherVoiceGuidance"));
    m_guidance->setAccessibleName(tr("What this position is for"));
    m_guidance->setAlignment(Qt::AlignCenter);
    m_guidance->setWordWrap(true);
    root->addWidget(m_guidance);

    m_warning = new QLabel;
    m_warning->setObjectName(QStringLiteral("aetherVoiceWarning"));
    m_warning->setAccessibleName(tr("AetherVoice warning"));
    m_warning->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(m_warning, kWarningStyle);
    m_warning->hide();
    root->addWidget(m_warning);

    m_processorOff = new QPushButton;
    m_processorOff->setObjectName(QStringLiteral("aetherVoiceProcessorOff"));
    m_processorOff->setAutoDefault(false);
    ThemeManager::instance().applyStyleSheet(m_processorOff, kButtonStyle);
    m_processorOff->hide();
    root->addWidget(m_processorOff, 0, Qt::AlignHCenter);
    connect(m_processorOff, &QPushButton::clicked, this, [this] {
        // It goes away with the warning; the keyboard stays on this page.
        if (focusWidget() == m_processorOff) {
            m_amount->setFocus();
        }
        emit radioProcessorOffRequested();
    });

    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("aetherVoiceStatus"));
    m_status->setAccessibleName(tr("AetherVoice status"));
    m_status->setWordWrap(true);
    m_status->setAlignment(Qt::AlignCenter);
    root->addWidget(m_status);

    syncControlsFromEngine();

    connect(m_amount, &QAbstractSlider::valueChanged, this, [this](int percent) {
        if (m_audio) {
            m_audio->setClientClarityTxPercent(percent);
        }
        refreshGuidance();
    });
    if (m_audio) {
        connect(m_audio, &AudioEngine::clientClarityStateChanged,
                this, &StripAetherVoicePanel::syncControlsFromEngine);
    }
}

void StripAetherVoicePanel::syncControlsFromEngine()
{
    if (!m_audio) {
        return;
    }
    const QSignalBlocker block(m_amount);
    m_amount->setValue(m_audio->clientClarityTxPercent());
    refreshGuidance();
    refreshStatus();
}

void StripAetherVoicePanel::setRadioVoiceStages(const QString& stages, const QString& applet,
                                                const QString& processor)
{
    m_radioProcessor = processor;
    m_radioStages = stages;
    m_radioStagesApplet = applet;
    refreshStatus();
}

QString StripAetherVoicePanel::unavailableReason() const
{
    if (!m_audio) {
        return {};
    }
    switch (m_audio->clientClarityTxData()) {
    case AudioEngine::ClarityData::Ready:
        return {};
    case AudioEngine::ClarityData::Missing:
        return tr("AetherVoice is not available: its data file is missing from this copy of "
                  "AetherSDR. Reinstall AetherSDR to get it back.");
    case AudioEngine::ClarityData::Unusable:
        break;
    }
    return tr("AetherVoice is not available: its data file is damaged or belongs to another "
              "version of AetherSDR. Reinstall AetherSDR to get it back.");
}

QString StripAetherVoicePanel::purpose()
{
    return tr("Makes your voice easier to copy through noise, at the same peak power.");
}

QString StripAetherVoicePanel::tileText() const
{
    if (!m_audio) {
        return {};
    }
    if (m_audio->clientClarityTxEnabled() && !m_audio->clientClarityTxRuns()) {
        return tr("Standing by");
    }
    return (m_audio->clientClarityTxEnabled() ? tr("On · %1 %") : tr("Off · %1 %"))
        .arg(m_audio->clientClarityTxPercent());
}

QString StripAetherVoicePanel::guidanceFor(int percent)
{
    if (percent <= 50) {
        return tr("Rag-chews and good paths: stays close to your natural voice.");
    }
    if (percent <= 75) {
        return tr("Everyday DX: most of the weak-signal gain, close to natural on clear signals.");
    }
    return tr("Pile-ups and weak signals only: sounds hard on a clear signal.");
}

void StripAetherVoicePanel::refreshGuidance()
{
    setLiveText(m_guidance, guidanceFor(m_amount->value()));
}

void StripAetherVoicePanel::refreshStatus()
{
    if (!m_audio) {
        return;
    }
    const QString unavailable = unavailableReason();
    const AudioEngine::AudioBand sent = m_audio->clientClarityTxBand();
    const AudioEngine::AudioBand filter = m_audio->txAudioPassband();
    m_amount->setEnabled(unavailable.isEmpty());
    m_amount->setBand(sent.lowHz, sent.highHz);
    m_amount->setRunning(m_audio->clientClarityTxRuns());
    // A disabled control says why on the accessible channel.
    m_amount->setAccessibleDescription(!unavailable.isEmpty() ? unavailable
        : tr("0 to 100 percent. Up to 50 stays close to your natural voice; 100 is for "
             "weak signals."));

    QStringList warnings;
    QString status;
    const bool on = m_audio->clientClarityTxEnabled();
    if (!unavailable.isEmpty()) {
        warnings << unavailable;
    } else if (!m_audio->clientClarityTxCoversPassband()) {
        // On or off: an operator with a wide filter hears of the limit first.
        const QString limit = tr("AetherVoice limits transmit audio to %1, and your transmit "
                                 "filter goes to %2.")
                                  .arg(kiloHertz(sent.highHz), kiloHertz(filter.highHz));
        if (on) {
            warnings << limit + QLatin1Char(' ')
                + tr("It is standing by, so your audio keeps its full width. To use it, bring "
                     "the filter's high cut down to %1.").arg(kiloHertz(sent.highHz));
        } else {
            status = limit;
        }
    } else if (!on) {
        status = tr("Off. Tick AetherVoice in the stage list to switch it on.");
    } else if (!m_audio->txVoiceMode()) {
        status = tr("Standing by: the transmit slice is not in a voice mode, so AetherVoice "
                    "leaves the audio alone.");
    } else {
        status = tr("Limits transmit audio to %1–%2 Hz and adds %3 ms of delay.")
                     .arg(sent.lowHz).arg(sent.highHz)
                     .arg(qRound(m_audio->clientClarityTxDelayMs()));
        if (filter.highHz > sent.highHz + 100) {
            status += QLatin1Char(' ')
                + tr("Your transmit filter goes to %1.").arg(kiloHertz(filter.highHz));
        }
    }
    const bool offerOff = m_audio->clientClarityTxRuns() && !m_radioProcessor.isEmpty();
    if (offerOff) {
        m_processorOff->setText(tr("Turn %1 off").arg(m_radioProcessor));
        m_processorOff->setAccessibleDescription(
            tr("Switches off the radio's own speech processor. The %1 applet switches it on again.")
                .arg(m_radioStagesApplet));
        m_processorOff->setToolTip(m_processorOff->accessibleDescription());
    }
    m_processorOff->setVisible(offerOff);
    if (m_audio->clientClarityTxRuns()) {
        if (!m_radioStages.isEmpty()) {
            warnings << (offerOff
                ? tr("%1 is on in the radio. It processes your voice again after AetherVoice.")
                      .arg(m_radioStages)
                : tr("On in the radio: %1. It processes your voice again after AetherVoice. "
                     "Switch it off in the %2 applet.").arg(m_radioStages, m_radioStagesApplet));
        }
        if (filter.highHz > filter.lowHz
            && (filter.lowHz > sent.lowHz || filter.highHz < sent.highHz)) {
            warnings << tr("The radio's transmit filter is %1–%2 Hz, narrower than the %3–%4 Hz "
                           "AetherVoice sends. A narrower filter brings back peaks that "
                           "AetherVoice removed, so widen it.")
                            .arg(filter.lowHz).arg(filter.highHz)
                            .arg(sent.lowHz).arg(sent.highHz);
        }
    }
    setLiveText(m_status, status);
    m_status->setVisible(!status.isEmpty());
    setLiveText(m_warning, warnings.join(QLatin1Char('\n')));
    m_warning->setVisible(!warnings.isEmpty());
}

}  // namespace AetherSDR
