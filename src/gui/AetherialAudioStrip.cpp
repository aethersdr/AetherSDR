#include "AetherialAudioStrip.h"

#include <QGuiApplication>
#include <QScreen>

#include "FramelessResizer.h"
#include "AetherTxSettingsDialog.h"
#include "StagePage.h"
#include "StageTabBar.h"
#include "ClientEqApplet.h"
#include "StripCompPanel.h"
#include "StripEqPanel.h"
#include "StripPuduPanel.h"
#include "StripReverbPanel.h"
#include "StripAetherVoicePanel.h"
#include "StripCfcPanel.h"
#include "StripMultibandPanel.h"
#include "StripTubePanel.h"
#include "StripWaveformPanel.h"
#include "StripFinalOutputPanel.h"
#include "core/TxKeyingMarker.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientComp.h"
#include "core/ClientEq.h"
#include "core/ClientPudu.h"
#include "core/ClientReverb.h"
#include "core/ClientCfc.h"
#include "core/ClientMultiband.h"
#include "core/ClientTube.h"

#include <QAccessible>
#include <QButtonGroup>
#include <QByteArray>
#include <QComboBox>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHideEvent>
#include <QShowEvent>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QVBoxLayout>
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {
// The size this window opens at, every time — see setLaunchSize().
constexpr QSize kLaunchSize(720, 480);
}  // namespace

namespace {

// Stage <-> TxChainStage. Output is the meter page, not a chain stage.
AudioEngine::TxChainStage toChainStage(AetherialAudioStrip::Stage s)
{
    switch (s) {
        case AetherialAudioStrip::Eq:     return AudioEngine::TxChainStage::Eq;
        case AetherialAudioStrip::Comp:   return AudioEngine::TxChainStage::Comp;
        case AetherialAudioStrip::Tube:   return AudioEngine::TxChainStage::Tube;
        case AetherialAudioStrip::Enh:    return AudioEngine::TxChainStage::Enh;
        case AetherialAudioStrip::Reverb: return AudioEngine::TxChainStage::Reverb;
        case AetherialAudioStrip::Cfc:    return AudioEngine::TxChainStage::Cfc;
        case AetherialAudioStrip::Multiband: return AudioEngine::TxChainStage::Multiband;
        default:                          return AudioEngine::TxChainStage::None;
    }
}

AetherialAudioStrip::Stage fromChainStage(AudioEngine::TxChainStage s)
{
    switch (s) {
        case AudioEngine::TxChainStage::Gate:   return AetherialAudioStrip::StageCount;  // retired
        case AudioEngine::TxChainStage::Eq:     return AetherialAudioStrip::Eq;
        case AudioEngine::TxChainStage::DeEss:  return AetherialAudioStrip::StageCount;  // retired
        case AudioEngine::TxChainStage::Comp:   return AetherialAudioStrip::Comp;
        case AudioEngine::TxChainStage::Tube:   return AetherialAudioStrip::Tube;
        case AudioEngine::TxChainStage::Enh:    return AetherialAudioStrip::Enh;
        case AudioEngine::TxChainStage::Reverb: return AetherialAudioStrip::Reverb;
        case AudioEngine::TxChainStage::Cfc:    return AetherialAudioStrip::Cfc;
        case AudioEngine::TxChainStage::Multiband: return AetherialAudioStrip::Multiband;
        case AudioEngine::TxChainStage::None:   return AetherialAudioStrip::StageCount;
    }
    // No default: a new stage must be mapped above, or -Wswitch says so.
    return AetherialAudioStrip::StageCount;
}

} // namespace

AetherialAudioStrip::AetherialAudioStrip(AudioEngine* engine, QWidget* parent)
    : CanonWindow(QStringLiteral("AetherTX"), parent, Kind::Workspace)
    , m_audio(engine)
{
    const QString title = QStringLiteral("AetherTX");
    theme::setContainer(this, QStringLiteral("canon/aetherTx"));
    // A workspace tool on the style guide's CanonWindow, like AetherRX: the
    // position persists under the key it used before (the saved geometry
    // carries over), and it resizes from every edge.
    setGeometryKey(QStringLiteral("AetherialStripGeometry2"));
    // One stage to a page, so the window does not have to be tall enough for
    // a nine-panel grid. Same size the receive window opens at, for the same
    // reason: it sits on the desktop rather than filling it.
    setMinimumSize(600, 400);
    // Pinned on every open, as AetherRX's is; the position is still restored.
    setLaunchSize(kLaunchSize);
    FramelessResizer::install(this);
    AetherSDR::ThemeManager::instance().applyStyleSheet(bodyWidget(), canonBodyStyleSheet());

    auto* outer = new QVBoxLayout(bodyWidget());
    outer->setContentsMargins(14, 12, 14, 14);
    outer->setSpacing(10);
    outer->addWidget(makeCanonHeader(title));

    auto* content = new QWidget(bodyWidget());
    auto* body = new QVBoxLayout(content);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(8);
    outer->addWidget(content, 1);

    m_pcAudioNotice = new QLabel(content);
    m_pcAudioNotice->setObjectName(QStringLiteral("aetherTxPcAudioNotice"));
    m_pcAudioNotice->setAccessibleName(tr("AetherTX audio path guidance"));
    m_pcAudioNotice->setWordWrap(true);
    body->addWidget(m_pcAudioNotice);
    m_pcAudioNotice->hide();

    // The TX chain one stage per page, with the shared tab column on the left
    // (same component as AetherRX). REC/PLAY and BYPASS/Settings sit at the foot
    // of the column, unmodal for mid-QSO use; only the profile library is behind
    // the gear. ClientChainApplet carries its own copies on the docked panel.
    auto* row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(8);

    m_tabs = new StageTabBar(QStringLiteral("aetherTx"), content);
    StageTabBar::Host host;
    host.isChainStage = [](int id) {
        // AetherVoice is fixed last before Final Output: it bounds the peaks
        // of everything ahead of it, so it cannot move.
        const auto stage = static_cast<Stage>(id);
        return stage != Output && stage != AetherVoice;
    };
    host.stageEnabled = [this](int id) { return stageEnabled(static_cast<Stage>(id)); };
    host.setStageEnabled = [this](int id, bool on) {
        setStageEnabled(static_cast<Stage>(id), on);
    };
    host.chainOrder = [this]() {
        QVector<int> ids;
        if (!m_audio) return ids;
        for (auto s : m_audio->txChainStages()) {
            const Stage row = fromChainStage(s);
            if (row < StageCount) ids.append(static_cast<int>(row));
        }
        return ids;
    };
    host.commitChainOrder = [this](const QVector<int>& ids) {
        if (!m_audio) return;
        QVector<AudioEngine::TxChainStage> stages;
        stages.reserve(ids.size());
        for (int id : ids) {
            const auto s = toChainStage(static_cast<Stage>(id));
            if (s != AudioEngine::TxChainStage::None) stages.append(s);
        }
        // Unlike the receive side, this order really is consumed: the voice
        // processor takes the packed chain every block.
        // Persists on its own — setTxChainStages writes ClientCompTxChainStages.
        m_audio->setTxChainStages(stages);
    };
    m_tabs->setHost(host);
    row->addWidget(m_tabs);

    // The page column: the reason strip for a stage the radio runs, then the
    // page itself.
    auto* pageCol = new QVBoxLayout;
    pageCol->setContentsMargins(0, 0, 0, 0);
    pageCol->setSpacing(6);
    m_stageOwnerNotice = new QLabel(content);
    m_stageOwnerNotice->setObjectName(QStringLiteral("aetherTxStageOwnerNotice"));
    m_stageOwnerNotice->setAccessibleName(tr("Stage owner"));
    m_stageOwnerNotice->setTextFormat(Qt::RichText);
    m_stageOwnerNotice->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(m_stageOwnerNotice,
        "QLabel { background: {{color.background.1}}; "
        "color: {{color.text.primary}}; border: 1px solid {{color.border.strong}}; "
        "border-radius: 4px; padding: 7px; font-size: 11px; }");
    m_stageOwnerNotice->hide();
    pageCol->addWidget(m_stageOwnerNotice);
    m_stack = new QStackedWidget(content);
    pageCol->addWidget(m_stack, 1);
    row->addLayout(pageCol, 1);
    body->addLayout(row, 1);

    connect(m_tabs, &StageTabBar::stageSelected,
            m_stack, &QStackedWidget::setCurrentIndex);
    connect(m_tabs, &StageTabBar::stageSelected,
            this, [this](int) { refreshStageOwnerNotice(); });
    connect(m_tabs, &StageTabBar::footerButtonClicked,
            this, &AetherialAudioStrip::showSettings);

    m_tube        = new StripTubePanel        (m_audio, this, StageLook::Light);
    m_eq          = new StripEqPanel          (m_audio, this, StageLook::Light);
    m_comp        = new StripCompPanel        (m_audio, this, StageLook::Light);
    m_pudu        = new StripPuduPanel        (m_audio, this, StageLook::Light);
    m_reverb      = new StripReverbPanel      (m_audio, this);
    m_aetherVoice = new StripAetherVoicePanel (m_audio, this);
    connect(m_aetherVoice, &StripAetherVoicePanel::radioProcessorOffRequested,
            this, &AetherialAudioStrip::radioProcessorOffRequested);
    m_waveform    = new StripWaveformPanel    (m_audio, this, StageLook::Light);
    m_multiband   = new StripMultibandPanel   (m_audio, this);
    m_cfc         = new StripCfcPanel         (m_audio, this);
    m_finalOutput = new StripFinalOutputPanel (m_audio, this);

    // In chain order, which is also the order the signal meets them.
    addStage(Tube,    QStringLiteral("Tube"),       makeStagePage(m_tube));
    addStage(Eq,      QStringLiteral("EQ"),         makeStagePage(m_eq));
    addStage(Multiband, QStringLiteral("Multiband"), makeStagePage(m_multiband));
    m_tabs->setStageHint(Multiband, StripMultibandPanel::purpose());
    addStage(Cfc,     QStringLiteral("CFC"),        makeStagePage(m_cfc));
    m_tabs->setStageHint(Cfc, StripCfcPanel::purpose());
    addStage(Comp,    QStringLiteral("Compressor"), makeStagePage(m_comp));
    addStage(Enh,     QStringLiteral("Exciter"),    makeStagePage(m_pudu));
    addStage(Reverb,  QStringLiteral("Reverb"),     makeStagePage(m_reverb));
    addStage(AetherVoice, QStringLiteral("AetherVoice"), m_aetherVoice);

    // Output and waveform share the last tab: the meter is what you read and
    // the waveform is what you read it against, so splitting them would mean
    // switching tabs to answer one question.
    {
        auto* page = new QWidget;
        auto* col = new QVBoxLayout(page);
        col->setContentsMargins(0, 0, 0, 0);
        col->setSpacing(8);
        col->addWidget(m_finalOutput, 5);
        col->addWidget(m_waveform, 2);
        addStage(Output, QStringLiteral("Final Output"), page);
    }

    // MIC and TX indicators. The old chain row carried these as coloured
    // endpoint tiles: MIC green means the PC mic is selected and DAX is off,
    // so the processing chain is genuinely in the transmit path rather than
    // being bypassed without saying so; TX lights while we are keying our own
    // slice. Both answer questions the settings in this window cannot -- a
    // perfectly configured chain that nothing is feeding looks identical.
    {
        auto* status = new QWidget;
        auto* row = new QHBoxLayout(status);
        row->setContentsMargins(0, 2, 0, 2);
        row->setSpacing(6);

        const auto addDot = [&](QLabel*& dot, QLabel*& text, const QString& label,
                                const QString& objectName, const QString& tip) {
            dot = new QLabel;
            dot->setObjectName(QStringLiteral("StatusDot"));
            dot->setFixedSize(10, 10);
            dot->setToolTip(tip);
            text = new QLabel(label);
            text->setObjectName(QStringLiteral("SectionLabel"));
            text->setToolTip(tip);
            // One accessible object for the pair: a bare dot announces
            // nothing, and the label alone does not carry the state (#4896).
            dot->setAccessibleName(label);
            dot->setObjectName(objectName);
            row->addWidget(dot);
            row->addWidget(text);
        };

        addDot(m_micDot, m_micLabel, tr("MIC"),
               QStringLiteral("aetherTxMicIndicator"),
               tr("Lit when the PC microphone is selected and DAX is off, so "
                  "this chain is actually in the transmit path."));
        row->addSpacing(10);
        addDot(m_txDot, m_txLabel, tr("TX"),
               QStringLiteral("aetherTxActiveIndicator"),
               tr("Lit while transmitting on your own slice."));
        row->addStretch(1);

        m_tabs->addFooterWidget(status);
        refreshIndicators();
    }

    // The transmit monitor pair, side by side on one row. Checkable so the
    // lit state can show, but a click only asks: MainWindow owns the monitor and calls
    // setMonitorRecording / setMonitorPlaying back with what actually
    // happened, which is when the button lights. Record red, Play green,
    // the colours the docked applet's pair already use.
    const auto pair = m_tabs->addFooterToggleRow({
        {tr("REC"), QStringLiteral("aetherTxMonitorRecord"),
         tr("Record up to 30 s of processed transmit audio (MIC must be set "
            "to PC and DAX off). Click again to stop; playback starts by "
            "itself."),
         StageTabBar::Accent::Red},
        {tr("PLAY"), QStringLiteral("aetherTxMonitorPlay"),
         tr("Play back the captured audio. Click again to cancel."),
         StageTabBar::Accent::Green},
    });
    m_monRecBtn  = pair.at(0);
    m_monPlayBtn = pair.at(1);
    // Rows of their own: three labels do not fit the column.
    m_monSendBtn = m_tabs->addFooterToggleRow({
        {tr("SEND"), QStringLiteral("aetherTxMonitorSend"), QString(), StageTabBar::Accent::Red},
    }).constFirst();
    // Transmits the recording. Stopping it needs no transmit permission.
    registerTxKeyingAction(m_monSendBtn,
        [this](const std::shared_ptr<TxController>& controller, const QString& action,
               const QString&) -> TxKeyingAction::Prepared {
            if (action != QLatin1String("click") && action != QLatin1String("toggle")) { return {}; }
            const TxCoordinator::Request request = controller
                ? controller->captureProgram(TxController::Activity::Mox).request()
                : TxCoordinator::Request{};
            return [this, request, stop = m_monSendBtn->isChecked()] {
                if (m_monSendBtn->isChecked() == stop) { emit monitorSendRequested(request); }
            };
        },
        [this](const QString&, const QString&) { return !m_monSendBtn->isChecked(); });
    m_monOnAirBtn = m_tabs->addFooterToggle(tr("ON AIR"), QStringLiteral("aetherTxMonitorOnAir"), QString());
    // The short labels fit the row; the spoken names stay whole words
    // (#4896).
    m_monRecBtn->setAccessibleName(tr("Record"));
    m_monPlayBtn->setAccessibleName(tr("Play"));
    // A checkable button flips itself on click. Put it back and let the
    // monitor's own started/stopped signals light it, so a capture the
    // monitor declined (already playing, say) never shows as running.
    const auto askOnly = [](QPushButton* b) {
        QSignalBlocker block(b);
        b->setChecked(!b->isChecked());
    };
    connect(m_monRecBtn, &QPushButton::clicked, this, [this, askOnly]() {
        askOnly(m_monRecBtn);
        emit monitorRecordClicked();
    });
    connect(m_monPlayBtn, &QPushButton::clicked, this, [this, askOnly]() {
        askOnly(m_monPlayBtn);
        emit monitorPlayClicked();
    });
    connect(m_monOnAirBtn, &QPushButton::clicked, this, [this, askOnly](bool on) {
        askOnly(m_monOnAirBtn);
        emit monitorOnAirClicked(on);
    });
    connect(m_monSendBtn, &QPushButton::clicked, this, [this, askOnly]() {
        askOnly(m_monSendBtn);
        emit monitorSendClicked();
    });
    m_monOnAirBtn->setAccessibleName(tr("On air"));
    setMonitorOnAir(false, false, false, false);
    // Nothing recorded yet, and why PLAY is greyed out has to reach the
    // accessible channel too, not just the tooltip (#4896).
    setMonitorHasRecording(false);
    setMonitorSend(false, false);

    m_bypassBtn = m_tabs->addFooterToggle(
        tr("BYPASS"), QStringLiteral("aetherTxBypass"),
        tr("Suppress every voice stage at once, so the microphone reaches the "
           "radio unprocessed. Click again to restore the stages that were on."));
    connect(m_bypassBtn, &QPushButton::toggled,
            this, &AetherialAudioStrip::onBypassToggled);
    if (m_audio) {
        // Engine-owned state: mirror it here so a click on the docked chain
        // applet's BYPASS, or a bridge command, lights this button too.
        {
            QSignalBlocker block(m_bypassBtn);
            m_bypassBtn->setChecked(m_audio->isTxBypassed());
        }
        connect(m_audio, &AudioEngine::txBypassChanged, this, [this](bool on) {
            if (!m_bypassBtn) return;
            QSignalBlocker block(m_bypassBtn);
            m_bypassBtn->setChecked(on);
        });
    }

    // The gear leads BYPASS's row.
    m_tabs->addFooterGearButton(
        tr("Settings"), QStringLiteral("aetherTxSettingsButton"),
        tr("Settings: save, load, import and export transmit chain profiles."));

    m_tabs->fitRows(StageCount);

    // Pin every panel to its TX engine instance, then show the first stage.
    if (m_eq)          m_eq->showForPath(ClientEqApplet::Path::Tx);
    if (m_comp)        m_comp->showForTx();
    if (m_tube)        m_tube->showForTx();
    if (m_pudu)        m_pudu->showForTx();
    if (m_reverb)      m_reverb->showForTx();
    if (m_multiband)   m_multiband->showForTx();
    if (m_cfc)         m_cfc->showForTx();
    if (m_finalOutput) m_finalOutput->showForTx();
    if (m_waveform)    m_waveform->showForTx();

    // One panel to a page: the tab already names it, so the plate comes off.
    for (QWidget* panel : {static_cast<QWidget*>(m_eq),
                           static_cast<QWidget*>(m_comp),
                           static_cast<QWidget*>(m_tube),
                           static_cast<QWidget*>(m_pudu),
                           static_cast<QWidget*>(m_reverb),
                           static_cast<QWidget*>(m_multiband),
                           static_cast<QWidget*>(m_cfc)}) {
        tidyEmbeddedPanel(panel);
    }
    // The Final Output page stacks two. The tab names the first; the second
    // keeps its plate.
    tidyEmbeddedPanel(m_finalOutput);
    tidyEmbeddedPanel(m_waveform, /*keepTitle=*/true);

    m_tabs->setCurrentStage(Tube);
    m_stack->setCurrentIndex(Tube);

    // The Client* stages are plain classes with no change signal, and the
    // docked chain applet writes the same flags, so the boxes are polled
    // while the window is visible rather than driven.
    m_tabs->refreshFromHost();
    m_checkTimer = new QTimer(this);
    m_checkTimer->setInterval(200);
    connect(m_checkTimer, &QTimer::timeout, this, [this]() {
        if (m_tabs) m_tabs->refreshFromHost();
    });
    if (m_audio) {
        connect(m_audio, &AudioEngine::clientClarityStateChanged, this, [this]() {
            refreshAetherVoiceRow();
        });
    }
    refreshAetherVoiceRow();

    // Wire each panel to its TX-side engine.  The panels' showForTx() /
    // showForPath() methods do this — they also call show() / raise() /
    // activateWindow() which are no-ops on embedded children.  Without
    // this, the EQ icon row + param row collapse to zero height because
    // they have no engine to enumerate bands for, and the canvas displays
    // the "(no EQ connected)" placeholder.
    m_tube->showForTx();
    m_eq->showForPath(ClientEqApplet::Path::Tx);
    m_comp->showForTx();
    m_pudu->showForTx();
    m_reverb->showForTx();
    m_multiband->showForTx();
    m_cfc->showForTx();
    m_waveform->showForTx();
    m_finalOutput->showForTx();

    // Forward the EQ panel's cutoff-drag signal to the strip's public
    // signal so MainWindow can wire it the same way it wires the
    // floating ClientEqEditor.
    connect(m_eq, &StripEqPanel::cutoffsDragRequested,
            this, &AetherialAudioStrip::cutoffsDragRequested);
}


void AetherialAudioStrip::addStage(Stage stage, const QString& label, QWidget* page)
{
    // Final Output is a meter and a waveform, not a stage: no checkbox, and
    // the bar gives it no grip because it is not in the chain.
    m_tabs->addStage(static_cast<int>(stage), label,
                     /*wantsCheckbox=*/stage != Output);
    const int index = m_stack->addWidget(page);
    Q_ASSERT(index == stage);   // ids double as stack indices
    Q_UNUSED(index);
}

bool AetherialAudioStrip::stageEnabled(Stage stage) const
{
    if (!m_audio) return false;
    switch (stage) {
        case Eq:     return m_audio->clientEqTx()    && m_audio->clientEqTx()->isEnabled();
        case Comp:   return m_audio->clientCompTx()  && m_audio->clientCompTx()->isEnabled();
        case Tube:   return m_audio->clientTubeTx()  && m_audio->clientTubeTx()->isEnabled();
        case Enh:    return m_audio->clientPuduTx()  && m_audio->clientPuduTx()->isEnabled();
        case Reverb: return m_audio->clientReverbTx() && m_audio->clientReverbTx()->isEnabled();
        case AetherVoice:
            return m_audio->clientClarityTxEnabled()
                && m_audio->clientClarityTxData() == AudioEngine::ClarityData::Ready;
        case Cfc:    return m_audio->clientCfcTx()    && m_audio->clientCfcTx()->isEnabled();
        case Multiband:
            return m_audio->clientMultibandTx() && m_audio->clientMultibandTx()->isEnabled();
        default:     return false;
    }
}

void AetherialAudioStrip::setStageEnabled(Stage stage, bool on)
{
    if (!m_audio) return;
    switch (stage) {
        case Eq:
            if (auto* e = m_audio->clientEqTx()) {
                e->setEnabled(on); m_audio->saveClientEqSettings();
            }
            break;
        case Comp:
            if (auto* c = m_audio->clientCompTx()) {
                c->setEnabled(on); m_audio->saveClientCompSettings();
            }
            break;
        case Tube:
            if (auto* t = m_audio->clientTubeTx()) {
                t->setEnabled(on); m_audio->saveClientTubeSettings();
            }
            break;
        case Enh:
            if (auto* p = m_audio->clientPuduTx()) {
                p->setEnabled(on); m_audio->saveClientPuduSettings();
            }
            break;
        case Reverb:
            if (auto* r = m_audio->clientReverbTx()) {
                r->setEnabled(on); m_audio->saveClientReverbSettings();
            }
            break;
        case AetherVoice:
            m_audio->setClientClarityTxEnabled(on);
            break;
        case Cfc:
            if (auto* c = m_audio->clientCfcTx()) {
                c->setEnabled(on);
                m_audio->saveClientCfcSettings();
            }
            break;
        case Multiband:
            if (auto* m = m_audio->clientMultibandTx()) {
                m->setEnabled(on);
                m_audio->saveClientMultibandSettings();
            }
            break;
        default:
            break;
    }
    emit stageEnabledChanged(toChainStage(stage), on);
}

void AetherialAudioStrip::showSettings()
{
    // Modal, like the receive window's: a profile load rewrites the whole
    // chain, and letting that happen mid-drag on a stage page would be a
    // good way to lose track of what changed.
    AetherTxSettingsDialog dlg(m_audio, this);
    connect(&dlg, &AetherTxSettingsDialog::profileApplied, this, [this]() {
        refreshAllPanelsFromEngine();
        if (m_tabs) m_tabs->refreshFromHost();
    });
    dlg.exec();
}

void AetherialAudioStrip::closeSettingsIfOpen()
{
    if (AetherTxSettingsDialog* dlg = findChild<AetherTxSettingsDialog*>()) {
        dlg->reject();
    }
}

AetherialAudioStrip::~AetherialAudioStrip() = default;

void AetherialAudioStrip::setAudioPathNotice(const QString& text, bool warning)
{
    if (!m_pcAudioNotice) return;
    m_pcAudioNotice->setText(text);
    m_pcAudioNotice->setAccessibleDescription(text);
    ThemeManager::instance().applyStyleSheet(m_pcAudioNotice, warning
        ? "QLabel { background: {{color.background.warning}}; "
          "color: {{color.accent.warning}}; border: 1px solid {{color.accent.warning}}; "
          "border-radius: 4px; padding: 7px; font-size: 11px; }"
        : "QLabel { background: {{color.background.1}}; "
          "color: {{color.text.primary}}; border: 1px solid {{color.border.strong}}; "
          "border-radius: 4px; padding: 7px; font-size: 11px; }");
    m_pcAudioNotice->setVisible(!text.isEmpty());
}

void AetherialAudioStrip::setStageInUseByRadio(Stage stage, const QString& reason)
{
    if (stage < 0 || stage >= StageCount || m_radioReasons[stage] == reason) return;
    m_radioReasons[stage] = reason;
    if (m_tabs) {
        m_tabs->setStageNote(static_cast<int>(stage),
                             reason.isEmpty() ? QString() : tr("In use by the radio"),
                             reason,
                             reason.isEmpty()
                                 ? QString()
                                 : tr("Switching this on hands the function to AetherTX "
                                      "from the next over"));
    }
    if (stage == AetherVoice) refreshAetherVoiceRow();
    refreshStageOwnerNotice();
}

void AetherialAudioStrip::refreshAetherVoiceRow()
{
    if (!m_tabs || !m_aetherVoice) return;
    // Not available outranks "In use by the radio" on this row.
    const QString reason = m_aetherVoice->unavailableReason();
    m_tabs->setStageAvailable(AetherVoice, reason.isEmpty());
    if (!reason.isEmpty()) {
        m_tabs->setStageNote(AetherVoice, tr("Not available"), reason, reason);
    } else if (m_radioReasons[AetherVoice].isEmpty()) {
        const QString waits = m_aetherVoice->standingByReason();
        m_tabs->setStageNote(AetherVoice, waits.isEmpty() ? QString() : tr("Standing by"), waits, {});
    }
    m_tabs->setStageHint(AetherVoice, m_aetherVoice->rowHint());
    m_tabs->refreshFromHost();
}

QString AetherialAudioStrip::stageOwnerNotice() const
{
    return m_stageOwnerNotice && !m_stageOwnerNotice->isHidden()
        ? m_stageOwnerNotice->accessibleDescription() : QString();
}

void AetherialAudioStrip::refreshStageOwnerNotice()
{
    if (!m_stageOwnerNotice || !m_tabs) return;
    const int current = m_tabs->currentStage();
    const QString reason =
        current >= 0 && current < StageCount ? m_radioReasons[current] : QString();
    if (m_stageOwnerNotice->accessibleDescription() != reason) {
        m_stageOwnerNotice->setText(reason.isEmpty() ? QString()
            : QStringLiteral("<b>%1</b> %2").arg(tr("In use by the radio."), reason.toHtmlEscaped()));
        m_stageOwnerNotice->setAccessibleDescription(reason);
        QAccessibleEvent event(m_stageOwnerNotice, QAccessible::DescriptionChanged);
        QAccessible::updateAccessibility(&event);
    }
    m_stageOwnerNotice->setVisible(!reason.isEmpty());
}

void AetherialAudioStrip::setTxFilterCutoffs(int lowHz, int highHz)
{
    if (m_eq) m_eq->setTxFilterCutoffs(lowHz, highHz);
}

void AetherialAudioStrip::setRadioVoiceStages(const QString& stages, const QString& applet,
                                              const QString& processor)
{
    if (m_aetherVoice) m_aetherVoice->setRadioVoiceStages(stages, applet, processor);
}

void AetherialAudioStrip::setMonitorRecording(bool on)
{
    // Driven by MainWindow, which owns the monitor: the button lights when a
    // capture is actually running, not when it was asked for. Blocked so the
    // readback cannot look like a second click.
    if (!m_monRecBtn) return;
    QSignalBlocker block(m_monRecBtn);
    m_monRecBtn->setChecked(on);
}

void AetherialAudioStrip::setMonitorPlaying(bool on)
{
    if (!m_monPlayBtn) return;
    QSignalBlocker block(m_monPlayBtn);
    m_monPlayBtn->setChecked(on);
}

void AetherialAudioStrip::setMonitorHasRecording(bool has)
{
    if (!m_monPlayBtn) return;
    m_monPlayBtn->setEnabled(has);
    // A screen-reader user meets a disabled button with no explanation
    // otherwise (#4896).
    m_monPlayBtn->setAccessibleDescription(
        has ? tr("Play back the captured audio. Click again to cancel.")
            : tr("Unavailable until something has been recorded. "
                 "Use REC first."));
}

void AetherialAudioStrip::setMonitorSend(bool can, bool sending)
{
    if (!m_monSendBtn) return;
    const QSignalBlocker block(m_monSendBtn);
    m_monSendBtn->setChecked(sending);
    m_monSendBtn->setText(sending ? tr("STOP") : tr("SEND"));
    m_monSendBtn->setAccessibleName(sending ? tr("Stop sending") : tr("Send"));
    const QString what = sending
        ? tr("Stop transmitting the recording. Esc does the same.")
        : can ? tr("Transmits: puts the recording on the air once, as AetherTX processed it.")
              : m_monRecBtn->isChecked() ? tr("Unavailable while recording.")
              : tr("Unavailable until something has been recorded. Use REC first.");
    m_monSendBtn->setToolTip(what);
    m_monSendBtn->setEnabled(can || sending);
    m_monSendBtn->setAccessibleDescription(what);
    m_monRecBtn->setEnabled(!sending);
    if (sending) {
        m_monPlayBtn->setEnabled(false);
        for (QPushButton* waits : {m_monRecBtn, m_monPlayBtn}) {
            waits->setAccessibleDescription(tr("Unavailable while a recording is transmitted."));
        }
    }
}

void AetherialAudioStrip::setMonitorOnAir(bool available, bool on, bool waiting, bool ready,
                                          const QString& input)
{
    if (!m_monOnAirBtn) return;
    const QSignalBlocker block(m_monOnAirBtn);
    m_monOnAirBtn->setChecked(on);
    m_monOnAirBtn->setEnabled(available);
    m_monOnAirBtn->setText(available && on && !input.isEmpty() ? tr("ON AIR  %1").arg(input) : tr("ON AIR"));
    const QString what = available
        ? !input.isEmpty() ? tr("Record and play what the radio puts out, heard on %1.").arg(input)
        : tr("Record and play what the radio puts out, heard on the sampler input.")
        : tr("This radio cannot hear its own transmitter.");
    m_monOnAirBtn->setToolTip(what);
    m_monOnAirBtn->setAccessibleDescription(what);

    m_monRecBtn->setText(!waiting ? tr("REC") : ready ? tr("KEY UP") : tr("WAIT"));
    const QString rec = waiting
        ? (ready ? tr("Transmit to start the recording. Click to cancel.")
                 : tr("Setting up the sampler input. Click to cancel."))
        : on ? tr("Record your next transmission, up to 30 s. It starts when you "
                  "transmit and plays when you stop. REC does not key the radio.")
             : tr("Record up to 30 s of processed transmit audio (MIC must be set "
                  "to PC and DAX off). Click again to stop; playback starts by "
                  "itself.");
    m_monRecBtn->setToolTip(rec);
    if (m_monRecBtn->accessibleDescription() != rec) {
        m_monRecBtn->setAccessibleDescription(rec);
        QAccessibleEvent event(m_monRecBtn, QAccessible::DescriptionChanged);
        QAccessible::updateAccessibility(&event);
    }
}

void AetherialAudioStrip::setMicInputReady(bool ready)
{
    if (m_micReady == ready) return;
    m_micReady = ready;
    refreshIndicators();
}

void AetherialAudioStrip::setTxActive(bool active)
{
    if (m_txActive == active) return;
    m_txActive = active;
    refreshIndicators();
}

void AetherialAudioStrip::refreshChainPaint()
{
    // Engine state is the source of truth; this just pulls the column's
    // checkboxes and order back from it after something else moved them.
    if (m_tabs) m_tabs->refreshFromHost();
}

void AetherialAudioStrip::refreshIndicators()
{
    const auto paint = [](QLabel* dot, QLabel* text, bool on, const QString& colour) {
        if (!dot || !text) return;
        ThemeManager::instance().applyStyleSheet(dot, QStringLiteral(
            "QLabel { background: %1; border-radius: 5px; border: 1px solid %2; }")
            .arg(on ? colour : QStringLiteral("{{color.background.1}}"),
                 on ? colour : QStringLiteral("{{color.border.strong}}")));
        text->setEnabled(on);
        // The state has to reach the accessible channel, not just the
        // colour -- the whole point of the dot is that it is a state (#4896).
        dot->setAccessibleDescription(
            on ? QObject::tr("active") : QObject::tr("inactive"));
    };
    paint(m_micDot, m_micLabel, m_micReady,
          QStringLiteral("{{color.accent.success}}"));
    paint(m_txDot,  m_txLabel,  m_txActive,
          QStringLiteral("{{color.accent.danger}}"));
}

void AetherialAudioStrip::showEvent(QShowEvent* ev)
{
    CanonWindow::showEvent(ev);
    if (m_tabs) m_tabs->refreshFromHost();
    if (m_checkTimer) m_checkTimer->start();
    auto& s = AppSettings::instance();
    s.setValue("AetherialStripVisible", "True");
    s.save();
}

void AetherialAudioStrip::hideEvent(QHideEvent* ev)
{
    if (m_checkTimer) m_checkTimer->stop();
    auto& s = AppSettings::instance();
    s.setValue("AetherialStripVisible", "False");
    s.save();
    CanonWindow::hideEvent(ev);
    emit stripHidden();
}

// ──────────────────────────────────────────────────────────────────
// Master bypass
// ──────────────────────────────────────────────────────────────────

void AetherialAudioStrip::onBypassToggled(bool checked)
{
    if (!m_audio) return;
    // Engine owns the bypass snapshots — both this window and the docked
    // Chain applet route through setTxBypassed and observe txBypassChanged
    // to stay in lock-step, so the click lands here and the button follows
    // the engine back. RX bypass belongs to AetherRX.
    m_audio->setTxBypassed(checked);
}

void AetherialAudioStrip::refreshAllPanelsFromEngine()
{
    // Preset loader writes new values straight into the engine; nudge
    // every panel so its widgets pick them up (knobs, param-row text,
    // canvas curves, family combo).  Without this, only the live
    // visualisations that re-read engine state on paint update — text
    // labels stay stale.
    if (m_eq)     m_eq->refreshFromEngine();
    if (m_tube)   m_tube->syncControlsFromEngine();
    if (m_comp)   m_comp->syncControlsFromEngine();
    if (m_pudu)   m_pudu->syncControlsFromEngine();
    if (m_reverb) m_reverb->syncControlsFromEngine();
    if (m_aetherVoice) m_aetherVoice->syncControlsFromEngine();
    if (m_cfc)    m_cfc->syncControlsFromEngine();
    if (m_multiband) m_multiband->syncControlsFromEngine();
    if (m_waveform)    m_waveform->syncControlsFromEngine();
    if (m_finalOutput) m_finalOutput->syncControlsFromEngine();
    if (m_tabs)   m_tabs->refreshFromHost();
}






} // namespace AetherSDR
