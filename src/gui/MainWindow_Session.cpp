// MainWindow_Session.cpp — radio-session wiring: wireDiscovery() (LAN,
// heartbeat/TCP-ping disconnect detection, SmartLink), wireRadioModel()
// (connection state, status routing, DAX TX stream IDs), wirePanLifecycle()
// (pan stream → spectrum widgets, multi-pan lifecycle). Seed of the planned
// RadioSession (#3351 / #3445): keep additions session-scoped. Each method runs
// at its original constructor position.

#include "MainWindow.h"
#ifdef AETHER_ENABLE_RADE_V2
#include "core/RadeV2Controller.h"
#endif
#include "models/CquamModel.h"
#include "models/AntennaAnalyzerModel.h"

#include "MeterApplet.h"

#include "AetherialAudioStrip.h"
#include "AppletPanel.h"
#include "ConnectedStationsDialog.h"
#include "ConnectionPanel.h"
#include "ExperimentalRadioSupport.h"
#include "FloatingRestorePolicy.h"
#include "FramelessMessageBox.h"
#include "MixerControlAvailability.h"
#include "PcMicGain.h"
#include "PhoneCwApplet.h"
#include "TxProcApplet.h"
#include "PersistentDialog.h"
#include "SpectrumOverlayMenu.h"
#include "RfGainPresentation.h"
#include "RadioTabBar.h"
#include "RfGainRestore.h"
#include "core/backends/ConnectionSharingPolicy.h"  // in-use share gate (#4448), shared with ConnectionPanel
#include "core/backends/sim/SimBackend.h"   // demo owns its audio — see wirePanStreamRxAudioSinks
#include "core/CwSidetoneGenerator.h"
#include "core/CwTrace.h"
#include "models/CwDecodeSettings.h"   // rxEnabled() gate for the RX-audio CW feed
#include "core/CwxLocalKeyer.h"
#include "core/IambicKeyer.h"
#include "core/PerfTelemetry.h"
#if defined(Q_OS_MACOS)
#include "core/UlanziDialMacOSManager.h"
#include "core/VirtualAudioBridge.h"
#elif defined(HAVE_PIPEWIRE)
#include "core/PipeWireAudioBridge.h"
#endif
// MainWindow.h only forward-declares the dial backend; the device lifecycle
// handler below needs the complete type and the UlanziDialBackend alias on
// every platform. This header does the per-platform selection itself, which
// is what it exists for.
#include "core/UlanziDialBackend.h"
#include "MainWindowHelpers.h"
#include "PanadapterApplet.h"
#include "PanFrameGuard.h"
#include "PanLayoutShrinkPolicy.h"
#include "CatControlApplet.h"
#include "models/ReceiverSlotCount.h"
#include "ClientChainApplet.h"
#include "DaxApplet.h"
#include "DaxIqApplet.h"
#include "TciApplet.h"
#include "PanadapterStack.h"
#include "PanSpanControlGate.h"
#include "PanSliceTitle.h"
#include "workspace/WorkspaceController.h"
#include "gui/MiniPanApplet.h"
#include "gui/MiniPanScope.h"
#include "models/PanadapterModel.h"
#include "SMeterWidget.h"
#include "core/ThemeManager.h"
#include "SpectrumWidget.h"
#include "TitleBar.h"
#include "UpdatesWindow.h"
#include "core/AppSettings.h"
#include "core/AutomationBridgeSettings.h"
#include "core/AutomationServer.h"

#include <QDialogButtonBox>
#include <QMediaDevices>
#include <QAudioDevice>
#include <QLabel>
#include <QIcon>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QStatusBar>
#include <QScreen>
#include <QUrl>
#include <QJsonArray>
#include <QJsonDocument>
#include "core/LogManager.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QMessageBox>
#include <QAbstractButton>
#include <QCheckBox>
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QPointer>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

void MainWindow::refreshAdaptiveThrottleChip()
{
    if (!m_titleBar) {
        return;
    }
    const bool enabled = AppSettings::instance()
        .value("AdaptiveThrottleEnabled", "False").toString() == "True";
    // Unticking the box doesn't lift a cap already in force:
    // RadioModel::applyAdaptiveFrameRate() stops adjusting, so the cap stays
    // until disconnect.  The chip stays with it, so the cap is never hidden.
    const QString capColor = m_adaptiveFpsCap > 0
        ? adaptiveFpsCapColor(m_adaptiveFpsCap) : QString();
    m_titleBar->radioTabBar()->setAdaptiveThrottle(
        enabled || m_adaptiveFpsCap > 0, m_adaptiveFpsCap,
        capColor.isEmpty() ? QColor() : QColor(capColor));
    m_titleBar->setThrottleFlashColor(capColor);
}

void MainWindow::refreshNetworkQualityIndicators()
{
    if (!m_networkLabel || !m_networkStatusBlock) {
        return;
    }
    const QString quality = m_radioModel.networkQuality();
    const QString color = networkQualityColor(quality);
    if (m_titleBar) {
        m_titleBar->radioTabBar()->setLinkQuality(
            quality == QStringLiteral("Off") ? QColor() : QColor(color), quality);
    }
    const bool dwellPending = m_adaptiveFpsCap > 0 && m_radioModel.pendingThrottleLift();
    const QString capSuffix = m_adaptiveFpsCap > 0
        ? (dwellPending
           ? QStringLiteral(" · %1 fps cap (restoring)").arg(m_adaptiveFpsCap)
           : QStringLiteral(" · %1 fps cap").arg(m_adaptiveFpsCap))
        : QString();
    m_networkLabel->setText(QString("[<span style='color:%1'>%2</span>]")
        .arg(color, quality + capSuffix));
    const QString tooltip = buildNetworkTooltip(m_radioModel, m_adaptiveFpsCap, dwellPending);
    m_networkLabel->setToolTip(tooltip);
    m_networkStatusBlock->setToolTip(tooltip);
    refreshAdaptiveThrottleChip();
}

namespace {
constexpr qint64 kXvtrWaterfallDecisionLogIntervalMs = 20000;
constexpr int kProfileLoadMinRenderableFrameBins = 128;

bool profileLoadFrameLooksRenderable(const SpectrumWidget* spectrum, int binCount)
{
    if (binCount <= 0 || !panPixelDimensionsReady(spectrum)) {
        return false;
    }

    // This is only a coarse sanity floor for profile-load release. Vertical
    // FFT scale agreement is enforced separately via radio-reported y_pixels;
    // horizontal bin counts can be reprojected by SpectrumWidget.
    return binCount >= kProfileLoadMinRenderableFrameBins;
}

void logXvtrWaterfallDecision(quint32 streamId,
                              const QString& panId,
                              double panCenterMhz,
                              double originalLowMhz,
                              double originalHighMhz,
                              const XvtrPolicy::WaterfallTileRange& mapped,
                              const XvtrPolicy::WaterfallTileMatch& match,
                              bool hasXvtrSliceAntenna,
                              const QVector<XvtrPolicy::Transverter>& xvtrs)
{
    if (!lcConnection().isDebugEnabled())
        return;

    const QString reason = mapped.shifted
        ? (match.matched ? QStringLiteral("matched_xvtr_offset")
                         : QStringLiteral("xvt_slice_antenna_fallback"))
        : QStringLiteral("no_xvtr_evidence");
    const QString key = QStringLiteral("%1:%2").arg(streamId).arg(panId);
    const QString signature = QStringLiteral("%1:%2:%3:%4")
        .arg(reason)
        .arg(mapped.shifted ? QStringLiteral("shifted") : QStringLiteral("unchanged"))
        .arg(match.matched ? match.name : QStringLiteral("(none)"))
        .arg(hasXvtrSliceAntenna ? QStringLiteral("xvt_ant") : QStringLiteral("no_xvt_ant"));

    struct LogState {
        QString signature;
        qint64 lastLoggedMs{0};
    };
    static QHash<QString, LogState> logStateByStream;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    auto& state = logStateByStream[key];
    if (state.signature == signature &&
        state.lastLoggedMs > 0 &&
        now - state.lastLoggedMs < kXvtrWaterfallDecisionLogIntervalMs) {
        return;
    }
    state.signature = signature;
    state.lastLoggedMs = now;

    qCDebug(lcConnection).noquote().nospace()
        << "WaterfallXVTR: stream=0x" << QString::number(streamId, 16)
        << " pan=" << panId
        << " reason=" << reason
        << " shifted=" << mapped.shifted
        << " pan_center_mhz=" << QString::number(panCenterMhz, 'f', 6)
        << " tile_mhz=" << QString::number(originalLowMhz, 'f', 6)
        << ".." << QString::number(originalHighMhz, 'f', 6)
        << " mapped_mhz=" << QString::number(mapped.lowMhz, 'f', 6)
        << ".." << QString::number(mapped.highMhz, 'f', 6)
        << " observed_offset_mhz=" << QString::number(match.observedOffsetMhz, 'f', 6)
        << " expected_offset_mhz=" << (match.matched
               ? QString::number(match.expectedOffsetMhz, 'f', 6)
               : QStringLiteral("n/a"))
        << " tolerance_mhz=" << QString::number(match.toleranceMhz, 'f', 6)
        << " matched_xvtr=" << (match.matched
               ? QStringLiteral("%1[idx=%2 order=%3]")
                     .arg(match.name.isEmpty() ? QStringLiteral("(unnamed)") : match.name)
                     .arg(match.index)
                     .arg(match.order)
               : QStringLiteral("(none)"))
        << " has_xvt_slice_antenna=" << hasXvtrSliceAntenna
        << " candidates=" << xvtrListSummary(xvtrs);
}

void styleRadioSwitchPrompt(CanonWindow* prompt)
{
    ThemeManager::instance().applyStyleSheet(prompt->bodyWidget(), QStringLiteral(
        "QWidget { color: {{color.canon.inkSoft}}; background: transparent; }"
        "QLabel { border: none; }"
        "QPushButton { color: {{color.canon.inkSoft}}; background: {{color.canon.control}}; border: 1px solid {{color.canon.lineHi}};"
        " border-radius: 6px; padding: 7px 14px; }"
        "QPushButton:hover { color: {{color.canon.ink}}; border-color: {{color.canon.cyan}}; }"
        "QPushButton:focus { color: {{color.canon.ink}}; border-color: {{color.canon.cyan}}; }"
        "QPushButton#radioSwitchConfirm, QPushButton#radioSwitchConfirm:hover, QPushButton#radioSwitchConfirm:focus { background: {{color.canon.cyan}}; color: {{color.canon.onAccent}}; }"));
}

QString radioTargetLabel(const QJsonObject& target, const QString& fallback = {})
{
    const QString name = target.value("name").toString(fallback);
    const QString location = target.value("location").toString();
    return location.isEmpty() ? name : location + QStringLiteral(" · ") + name;
}

bool typedTuneMayUseSlice(const SliceModel* slice, double mhz)
{
    if (slice->frequency() <= 0.0) {
        return true;
    }
    const QString sliceBand = BandSettings::bandForFrequency(slice->frequency());
    const QString targetBand = BandSettings::bandForFrequency(mhz);
    return sliceBand == targetBand || sliceBand == QLatin1String("GEN")
           || targetBand == QLatin1String("GEN");
}

} // namespace

void MainWindow::scheduleRadioTabRefresh()
{
    if (m_radioTabRefreshPending) {
        return;
    }
    m_radioTabRefreshPending = true;
    QTimer::singleShot(0, this, [this]() {
        m_radioTabRefreshPending = false;
        refreshRadioTabs();
    });
}

void MainWindow::refreshRadioTabs()
{
    if (!m_titleBar || !m_connPanel) { return; }
    const bool connected = m_radioModel.isConnected();
    const QString serial = connected ? m_radioModel.serial() : QString();
    const QJsonObject switcher = QJsonDocument::fromJson(AppSettings::instance()
        .value("RadioSwitcher", "{}").toString().toUtf8()).object();
    const QJsonArray hidden = switcher.value("hiddenRadios").toArray();
    QList<RadioTabEntry> tabs;
    QList<RadioTabEntry> picker;
    QString activeId;
    const QJsonArray targets = m_connPanel->connectionTargets();
    for (const QJsonValue& value : targets) {
        const QJsonObject target = value.toObject();
        QJsonObject path = target.value("path").toObject();
        if (connected && target.value("id") == m_activeRadioTarget.value("id")) {
            const QJsonObject actual = m_connPanel->connectionTarget(m_activeRadioTarget.value("path").toObject().value("id").toString());
            if (!actual.isEmpty()) { path = actual.value("path").toObject(); }
        }
        RadioTabEntry entry;
        entry.id = target.value("id").toString();
        entry.name = target.value("name").toString();
        entry.serial = path.value("serial").toString();
        entry.model = path.value("model").toString();
        entry.location = target.value("location").toString();
        entry.detail = entry.location;
        entry.transport = path.value("kind").toString() == QLatin1String("smartlink") ? QStringLiteral("SmartLink")
            : path.value("host").toString(QStringLiteral("LAN / USB"));
        entry.canRename = target.value("saved").toBool() && path.value("serial").toString() != SimBackend::demoSerial();
        if (path.value("serial").toString() == SimBackend::demoSerial()) {
            entry.renameReason = tr("The simulator keeps its \"not on the air\" safety label.");
        }
        entry.status = RadioTabStatus::Saved;
        QString reason;
        entry.canConnect = m_connPanel->validateConnectionTarget(target, &reason, true);
        entry.connectReason = reason;
        if (path.value("kind").toString() == QLatin1String("local")) {
            entry.status = entry.canConnect ? RadioTabStatus::Available : RadioTabStatus::Unavailable;
            for (const RadioInfo& info : m_connPanel->automationLocalRadios()) {
                if (info.serial == entry.serial && (path.value("family").toString().isEmpty() || info.family == path.value("family").toString()) && info.inUse) {
                    entry.status = RadioTabStatus::InUse;
                }
            }
        } else if (path.value("kind").toString() == QLatin1String("smartlink")
            && (!m_smartLink.isAuthenticated() || m_smartLink.accountId() != path.value("accountId").toString())) {
            entry.status = RadioTabStatus::SignInRequired;
        }
        const bool matchesActive = !m_activeRadioTarget.isEmpty()
            ? entry.id == m_activeRadioTarget.value("id").toString()
                || path.value("id") == m_activeRadioTarget.value("path").toObject().value("id")
            : !serial.isEmpty() && entry.serial == serial && path.value("family").toString() == m_radioModel.family();
        if (connected && matchesActive && activeId.isEmpty()) {
            const QString previousModel = entry.model;
            entry.model = m_radioModel.model();
            if (entry.name.isEmpty() || entry.name == previousModel) {
                entry.name = m_radioModel.nickname().isEmpty() ? entry.model : m_radioModel.nickname();
            }
            entry.status = m_radioSwitchPhase == QLatin1String("disconnecting") ? RadioTabStatus::Disconnecting : RadioTabStatus::Connected;
            activeId = entry.id;
            entry.canConnect = false;
        }
        if (!m_pendingRadioTarget.isEmpty() && (entry.id == m_pendingRadioTarget.value("id").toString()
            || path.value("id") == m_pendingRadioTarget.value("path").toObject().value("id"))) {
            entry.status = m_radioSwitchPhase == QLatin1String("attention")
                ? (path.value("kind").toString() == QLatin1String("smartlink") ? RadioTabStatus::SignInRequired : RadioTabStatus::Failed)
                : RadioTabStatus::Connecting;
            entry.canCancel = true;
            entry.canConnect = false;
        } else if (entry.id == m_failedRadioTarget.value("id").toString()) {
            entry.status = RadioTabStatus::Failed;
        }
        if (m_radioModel.transmitModel().isTransmitting() || m_radioModel.transmitModel().isMox() || m_radioModel.transmitModel().isTuning()) {
            entry.canConnect = false;
            entry.connectReason = tr("Stop transmitting before switching radios.");
        }
        entry.visibleInTabs = entry.id == activeId || entry.canCancel || (!hidden.contains(entry.id) && !hidden.contains(entry.serial));
        picker.append(entry);
        if (target.value("saved").toBool() || entry.id == activeId || entry.canCancel) { tabs.append(entry); }
    }
    if (connected && activeId.isEmpty()) {
        RadioTabEntry entry;
        entry.id = serial;
        entry.serial = serial;
        entry.name = m_radioModel.nickname().isEmpty() ? m_radioModel.model() : m_radioModel.nickname();
        entry.model = m_radioModel.model();
        entry.status = RadioTabStatus::Connected;
        entry.canConnect = false;
        tabs.prepend(entry);
        picker.prepend(entry);
        activeId = entry.id;
    }
    const QJsonArray savedOrder = switcher.value("tabOrder").toArray();
    QHash<QString, int> ranks;
    for (int index = 0; index < savedOrder.size(); ++index) { ranks.insert(savedOrder[index].toString(), index); }
    std::stable_sort(tabs.begin(), tabs.end(), [&ranks, &savedOrder](const RadioTabEntry& a, const RadioTabEntry& b) {
        return ranks.value(a.id, savedOrder.size()) < ranks.value(b.id, savedOrder.size());
    });
    if (m_aetherLabWidget) {
        RadioTabEntry lab;
        lab.kind = RadioTabEntry::Kind::Workspace;
        lab.id = QStringLiteral("aetherlab");
        lab.name = tr("AetherLab");
        lab.detail = tr("Antenna Analyzer · USB");
        tabs.append(lab);
    }
    QStringList recentIds;
    for (const auto& value : switcher.value("recentRadios").toArray()) { recentIds.append(value.toString()); }
    tabs = recentRadioShortcuts(tabs, recentIds, activeId);
    for (auto& entry : picker) {
        entry.visibleInTabs = std::any_of(tabs.cbegin(), tabs.cend(), [&entry](const auto& tab) { return tab.id == entry.id; });
    }
    m_titleBar->setRadioTabs(tabs);
    m_titleBar->setDiscoveredRadios(picker);
    m_titleBar->setActiveRadio(activeId);
    if (m_aetherLabActive) { m_titleBar->setActiveRadio(QStringLiteral("aetherlab")); }
}

void MainWindow::beginExplicitRadioChoice()
{
    m_startupConnectSuperseded = true;
    ++m_radioChoiceGeneration;
    m_pendingRadioTarget = {};
    m_afterRadioDisconnect = {};
    m_radioSwitchPhase.clear();
    if (m_radioSwitchPrompt) { m_radioSwitchPrompt->close(); }
    m_wanReconnectTimer.stop();
    m_wanReconnectAttemptInProgress = false;
    m_autoConnectSerial.clear();
    if (!m_radioModel.isConnected()) {
        m_pendingWanRadio = {};
        m_userDisconnected = true;
        m_radioModel.disconnectFromRadio();
        m_radioModel.cancelAutomaticReconnect();
        if (m_radioModel.isConnectAttemptInFlight()) {
            awaitRadioTeardown();
            m_radioModel.disconnectFromRadio();
        }
        setPanadapterConnectionAnimation(false);
    }
    scheduleRadioTabRefresh();
}

void MainWindow::awaitRadioTeardown()
{
    // The next connect waits for the aborted attempt's disconnect edge. An
    // abort that never reached Connected may not emit one, so the wait is
    // bounded rather than parking every later connect.
    m_radioDisconnectPending = true;
    const quint64 token = ++m_radioTeardownToken;
    QTimer::singleShot(5000, this, [this, token] {
        if (token != m_radioTeardownToken || !m_radioDisconnectPending) { return; }
        qCWarning(lcGui) << "radio switch: no disconnect edge from the aborted attempt after 5 s; continuing";
        m_radioDisconnectPending = false;
        if (m_afterRadioDisconnect) {
            auto next = std::move(m_afterRadioDisconnect);
            m_afterRadioDisconnect = {};
            next();
        }
        if (!m_pendingRadioTarget.isEmpty()) { continueRadioSwitch(m_radioChoiceGeneration); }
    });
}

void MainWindow::requestRadioTarget(const QJsonObject& target)
{
    const QJsonObject path = target.value("path").toObject();
    if (m_radioModel.isConnected() && target.value("id") == m_activeRadioTarget.value("id")
        && path.value("id") == m_activeRadioTarget.value("path").toObject().value("id")) { return; }
    QString reason;
    if (!m_connPanel->validateConnectionTarget(target, &reason)) {
        m_connPanel->selectConnectionTarget(target.value("id").toString());
        m_connPanel->setStatusText(reason);
        showConnectionDialog();
        return;
    }
    const auto& tx = m_radioModel.transmitModel();
    if (tx.isTransmitting() || tx.isMox() || tx.isTuning()) {
        statusBar()->showMessage(tr("Stop transmitting before switching radios."), 6000);
        return;
    }
    if (!m_radioModel.isConnected()) { performRadioSwitch(target); return; }
    auto* prompt = new CanonWindow(tr("Switch radio"), this);
    m_radioSwitchPrompt = prompt;
    prompt->setObjectName(QStringLiteral("radioSwitchConfirmation"));
    prompt->setAttribute(Qt::WA_DeleteOnClose);
    prompt->setOwnerPlaced(true);
    styleRadioSwitchPrompt(prompt);
    auto* layout = new QVBoxLayout(prompt->bodyWidget());
    layout->setContentsMargins(16, 12, 16, 16);
    layout->addWidget(makeCanonHeader(tr("Switch radio")));
    const QString from = radioTargetLabel(m_connPanel->connectionTarget(m_activeRadioTarget.value("id").toString()), m_radioModel.model());
    auto* message = new QLabel(tr("Switch from %1 to %2?").arg(from, radioTargetLabel(target)), prompt);
    message->setTextFormat(Qt::PlainText);
    message->setWordWrap(true);
    layout->addWidget(message);
    QString detail = tr("The current radio will disconnect. Its workspace tab and settings will be kept.");
    if (m_radioModel.isWan() && path.value("kind").toString() == QLatin1String("smartlink")
        && path.value("accountId").toString() != m_smartLink.accountId()) {
        detail += tr(" The saved SmartLink account can be opened after the current session ends; sign-in may be required.");
    }
    auto* description = new QLabel(detail, prompt);
    description->setWordWrap(true);
    layout->addWidget(description);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, prompt);
    buttons->button(QDialogButtonBox::Cancel)->setIcon(QIcon());
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    auto* confirm = buttons->addButton(tr("Switch"), QDialogButtonBox::AcceptRole);
    confirm->setObjectName(QStringLiteral("radioSwitchConfirm"));
    confirm->setAccessibleName(tr("Switch to %1").arg(target.value("name").toString()));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, prompt, &QDialog::reject);
    const quint64 generation = m_radioChoiceGeneration;
    connect(buttons, &QDialogButtonBox::accepted, prompt, [this, prompt, target, generation] {
        prompt->accept();
        if (generation == m_radioChoiceGeneration) { performRadioSwitch(target); }
    });
    prompt->resize(460, 250);
    QPoint anchor = m_titleBar->mapToGlobal(QPoint(20, m_titleBar->height()));
    for (RadioTab* tab : m_titleBar->radioTabBar()->findChildren<RadioTab*>()) {
        if (tab->entry().id == target.value("id").toString()) { anchor = tab->mapToGlobal(QPoint(0, tab->height())); break; }
    }
    const QRect available = screen()->availableGeometry();
    anchor.setX(qBound(available.left(), anchor.x(), available.right() - prompt->width() + 1));
    anchor.setY(qBound(available.top(), anchor.y(), available.bottom() - prompt->height() + 1));
    prompt->move(anchor);
    prompt->show();
}

void MainWindow::performRadioSwitch(const QJsonObject& target)
{
    const auto& tx = m_radioModel.transmitModel();
    if (tx.isTransmitting() || tx.isMox() || tx.isTuning()) {
        statusBar()->showMessage(tr("Stop transmitting before switching radios."), 6000);
        return;
    }
    QString reason;
    if (!m_connPanel->validateConnectionTarget(target, &reason)) {
        m_connPanel->setStatusText(reason);
        showConnectionDialog();
        return;
    }
    if (m_radioModel.isConnected()) { m_previousRadioTarget = m_activeRadioTarget; }
    m_pendingRadioTarget = target;
    m_failedRadioTarget = {};
    const quint64 generation = m_radioChoiceGeneration;
    if (m_radioModel.isConnected()) {
        m_radioSwitchPhase = QStringLiteral("disconnecting");
        m_userDisconnected = true;
        m_wanReconnectTimer.stop();
        m_radioModel.disconnectFromRadio();
        QTimer::singleShot(5000, this, [this, generation] {
            if (generation == m_radioChoiceGeneration && m_radioSwitchPhase == QLatin1String("disconnecting")) {
                failRadioSwitch(tr("The current radio has not finished disconnecting. Retry after it disconnects."));
            }
        });
    }
    if (!m_radioModel.isConnected()) {
        QTimer::singleShot(0, this, [this, generation] { continueRadioSwitch(generation); });
    }
    scheduleRadioTabRefresh();
}

void MainWindow::continueRadioSwitch(quint64 generation)
{
    if (generation != m_radioChoiceGeneration || m_pendingRadioTarget.isEmpty()
        || m_radioModel.isConnected() || m_radioDisconnectPending || m_radioSwitchPhase == QLatin1String("connecting")) { return; }
    m_radioSwitchPhase = QStringLiteral("connecting");
    m_pendingWanRadio = {};
    m_connPanel->connectTarget(m_pendingRadioTarget);
    scheduleRadioTabRefresh();
}

void MainWindow::failRadioSwitch(const QString& reason)
{
    if (m_pendingRadioTarget.isEmpty()) { return; }
    m_failedRadioTarget = m_pendingRadioTarget;
    m_pendingRadioTarget = {};
    m_radioSwitchPhase.clear();
    ++m_radioChoiceGeneration;
    m_afterRadioDisconnect = {};
    m_connPanel->cancelConnectionAttempt();
    m_userDisconnected = true;
    m_wanReconnectTimer.stop();
    m_pendingWanRadio = {};
    if (!m_radioModel.isConnected()) {
        if (m_radioModel.isConnectAttemptInFlight()) { awaitRadioTeardown(); }
        m_radioModel.disconnectFromRadio();
    }
    setPanadapterConnectionAnimation(false);
    m_connPanel->selectConnectionTarget(m_failedRadioTarget.value("id").toString());
    m_connPanel->setStatusText(reason);
    showConnectionDialog();
    if (m_radioSwitchFailurePrompt) { m_radioSwitchFailurePrompt->close(); }
    auto* prompt = new CanonWindow(tr("Connection failed"), this);
    m_radioSwitchFailurePrompt = prompt;
    prompt->setObjectName(QStringLiteral("radioSwitchFailure"));
    prompt->setAttribute(Qt::WA_DeleteOnClose);
    styleRadioSwitchPrompt(prompt);
    auto* layout = new QVBoxLayout(prompt->bodyWidget());
    layout->setContentsMargins(16, 12, 16, 16);
    layout->addWidget(makeCanonHeader(tr("Connection failed")));
    auto* message = new QLabel(reason, prompt);
    message->setTextFormat(Qt::PlainText);
    message->setWordWrap(true);
    layout->addWidget(message);
    const QJsonObject failed = m_failedRadioTarget;
    const auto addRetry = [this, prompt, layout](const QString& text, const QJsonObject& target, const QString& name) {
        auto* button = new QPushButton(text, prompt);
        button->setObjectName(name);
        layout->addWidget(button);
        connect(button, &QPushButton::clicked, prompt, [this, prompt, target] {
            prompt->accept();
            m_connPanel->requestConnectionTarget(target.value("id").toString());
        });
    };
    addRetry(tr("Retry %1").arg(failed.value("name").toString()), failed, QStringLiteral("radioSwitchRetry"));
    // The previous radio is offered once, for the switch that replaced it.
    const QJsonObject previous = std::exchange(m_previousRadioTarget, QJsonObject{});
    if (!previous.isEmpty() && previous.value("id") != failed.value("id")) {
        addRetry(tr("Reconnect to %1").arg(previous.value("name").toString()), previous,
            QStringLiteral("radioSwitchReconnectPrevious"));
    }
    prompt->setMinimumWidth(420);
    prompt->adjustSize();
    prompt->show();
    scheduleRadioTabRefresh();
}

void MainWindow::handleRadioTabAction(const QString& id, const QString& action)
{
    const QJsonObject target = m_connPanel->connectionTarget(id);
    if (action == QLatin1String("connect")) {
        m_connPanel->requestConnectionTarget(id);
    } else if (action == QLatin1String("cancel")) {
        m_connPanel->cancelConnectionAttempt();
        beginExplicitRadioChoice();
    } else if (action == QLatin1String("disconnect")) {
        if (m_radioModel.isConnected() && (m_activeRadioTarget.value("id").toString() == id
            || m_radioModel.serial() == id)) { disconnectFromRadioByUser(); }
    } else if (action == QLatin1String("rename")) {
        m_connPanel->renameConnectionTarget(id);
    } else if (action == QLatin1String("settings") || action == QLatin1String("setup")) {
        if (!target.isEmpty()) {
            const QString selected = id == m_activeRadioTarget.value("id").toString()
                ? m_activeRadioTarget.value("path").toObject().value("id").toString() : id;
            m_connPanel->selectConnectionTarget(selected, true);
        }
        else { m_connPanel->selectRadio(id); }
        showConnectionDialog();
    } else if (action == QLatin1String("remove") || action == QLatin1String("restore")) {
        if (action == QLatin1String("remove") && (id == m_titleBar->radioTabBar()->activeRadioId()
            || id == m_pendingRadioTarget.value("id").toString())) { return; }
        auto& settings = AppSettings::instance();
        QJsonObject document = QJsonDocument::fromJson(settings.value("RadioSwitcher", "{}").toString().toUtf8()).object();
        const QJsonArray hidden = document.value("hiddenRadios").toArray();
        QJsonArray updated;
        for (const QJsonValue& value : hidden) {
            if (value.toString() != id && (action != QLatin1String("restore")
                || value.toString() != target.value("path").toObject().value("serial").toString())) { updated.append(value); }
        }
        if (action == QLatin1String("remove")) {
            updated.append(id);
            // Removing the dropped radio's tab dismisses its link alarm, as a
            // deliberate disconnect would.
            if (!m_radioModel.isConnected() && id == m_activeRadioTarget.value("id").toString()) {
                if (m_heartbeatMissTimer) { m_heartbeatMissTimer->stop(); }
                m_titleBar->clearLinkAlarm();
            }
        }
        document["version"] = 1;
        document["hiddenRadios"] = updated;
        if (action == QLatin1String("restore")) {
            QJsonArray recent{id};
            for (const auto& old : document.value("recentRadios").toArray()) {
                if (recent.size() < 2 && old.toString() != id) { recent.append(old); }
            }
            document["recentRadios"] = recent;
        }
        settings.setValue("RadioSwitcher", QString::fromUtf8(QJsonDocument(document).toJson(QJsonDocument::Compact)));
        settings.save();
        scheduleRadioTabRefresh();
    }
}

void MainWindow::connectSelectedRadio(const RadioInfo& info)
{
    if (m_radioDisconnectPending) {
        const quint64 generation = m_radioChoiceGeneration;
        m_afterRadioDisconnect = [this, info, generation] {
            if (generation == m_radioChoiceGeneration) { connectSelectedRadio(info); }
        };
        return;
    }
    QList<quint32> disconnectHandles;
    if (!confirmClientSlotAvailability(info, &disconnectHandles)) {
        if (!m_pendingRadioTarget.isEmpty()) {
            // Declining the client-slot picker cancels the switch, as the tab's Cancel does.
            m_connPanel->cancelConnectionAttempt();
            beginExplicitRadioChoice();
        }
        m_connPanel->setStatusText(tr("Connection canceled"));
        setPanadapterConnectionAnimation(false);
        return;
    }
    m_radioModel.setPendingClientDisconnects(disconnectHandles);
    m_terminalConnectionError.clear();
    m_connPanel->setStatusText("Connecting…");
    m_userDisconnected = false;
    setPanadapterConnectionAnimation(true, "Connecting to radio…");
    armRadioSwitchTimeout();
    m_radioModel.connectToRadio(info);

}

void MainWindow::armRadioSwitchTimeout()
{
    if (m_pendingRadioTarget.isEmpty()) { return; }
    m_radioSwitchPhase = QStringLiteral("connecting");
    const quint64 generation = m_radioChoiceGeneration;
    QTimer::singleShot(20000, this, [this, generation] {
        if (generation == m_radioChoiceGeneration && !m_pendingRadioTarget.isEmpty()
            && m_radioSwitchPhase == QLatin1String("connecting")) { failRadioSwitch(tr("The radio did not finish connecting.")); }
    });
}

void MainWindow::wireDiscovery()
{
    // ── Wire up discovery ──────────────────────────────────────────────────
    connect(&m_discovery, &RadioDiscovery::radioDiscovered,
            m_connPanel, &ConnectionPanel::onRadioDiscovered);
    connect(m_connPanel, &ConnectionPanel::remoteEngineRestored,
            this, &MainWindow::maybeAutoConnectToDiscoveredRadio);

    // aetherd Gap B (Step 2b-2): Hermes-Lite 2 radios answer HPSDR discovery on
    // UDP/1024, which the Flex discovery above never sees. Feed them into the
    // same picker slots, tagged family="hl2" so RadioModel routes the connect
    // through the IRadioBackend seam instead of the Flex RadioConnection.
    connect(&m_radioModel, &RadioModel::backendRebuilt,
            this, &MainWindow::rewirePanStreamAfterBackendSwap);

    // RX audio from in-process demodulating backends (HL2); Flex audio uses
    // PanadapterStream. Bound to m_radioModel so it survives backend swaps.
    // The sim also emits audioFrameReady and wireBackendSeam() feeds it to the
    // engine directly, hence the backendFeedsEngineDirectly() gate (two
    // different signals, so Qt::UniqueConnection cannot dedupe).
    connect(&m_radioModel, &RadioModel::backendAudioFrameReady,
            m_audio, [this](const PcmFrame& pcm) {
        if (backendFeedsEngineDirectly()) return;   // demo feeds the engine directly
        // Playback mute. The Flex path mutes by disconnecting the stream's
        // pcmFrameReady from feedPcmFrame; against a null PanadapterStream
        // that disconnect is a silent no-op, so a seam backend would keep
        // feeding live receive UNDER the playback. Reachable in practice only
        // now that the recorder captures RX on such a radio at all. (#4537.)
        if (m_rxMutedForPlayback) return;
        m_audio->feedPcmFrame(pcm);
    });

    connect(&m_hl2Discovery, &hl2::Hl2Discovery::radioDiscovered,
            m_connPanel, &ConnectionPanel::onRadioDiscovered);
    connect(&m_hl2Discovery, &hl2::Hl2Discovery::radioUpdated,
            m_connPanel, &ConnectionPanel::onRadioUpdated);
    connect(&m_hl2Discovery, &hl2::Hl2Discovery::radioLost,
            m_connPanel, &ConnectionPanel::onRadioLost);
    // A radio that left discovery altogether gets its auto-connect attempts
    // back. Power-cycling the radio is the operator's natural way of clearing a
    // run of failures, and it should not require restarting the app.
    //
    // The in-flight serial is released here too. Every connect we start should
    // end in connected() or connectionError(), but if one ever does neither the
    // serial would latch and auto-connect would be dead for that radio until
    // restart. The radio vanishing is unambiguous, so use it to let go.
    connect(&m_hl2Discovery, &hl2::Hl2Discovery::radioLost, this,
            [this](const QString& serial) {
                m_autoConnectAttempts.remove(serial);
                if (m_autoConnectSerial == serial)
                    m_autoConnectSerial.clear();
            });
    // "Auto-reconnect to last radio" used to be wired to the Flex RadioDiscovery
    // only, so an HL2 owner watched their radio appear in the picker and then had
    // to click it by hand at every launch. The HL2 sweep feeds the same slot.
    // An HL2 that answers 0x03 (already streaming to somebody else) is skipped
    // inside the slot — Protocol 1 is single-client, so there is nothing to join.
    connect(&m_hl2Discovery, &hl2::Hl2Discovery::radioDiscovered,
            this, &MainWindow::maybeAutoConnectToDiscoveredRadio);
    // A radio first seen In_Use flips to Available when the other client drops;
    // that arrives as radioUpdated, not radioDiscovered, so listen to both or the
    // saved radio stays unconnected until it disappears and comes back.
    connect(&m_hl2Discovery, &hl2::Hl2Discovery::radioUpdated,
            this, &MainWindow::maybeAutoConnectToDiscoveredRadio);
    m_hl2Discovery.start();

    // aetherd ANAN P2 Phase 1b: ANAN-G2 radios answer openHPSDR Protocol 2
    // discovery on the same UDP/1024 port number as HL2's Protocol 1 (a
    // different wire format entirely), tagged family="anan" so RadioModel
    // routes the connect through AnanBackend. Mirrors the HL2 wiring above
    // line for line.
    connect(&m_ananDiscovery, &anan::AnanDiscovery::radioDiscovered,
            m_connPanel, &ConnectionPanel::onRadioDiscovered);
    connect(&m_ananDiscovery, &anan::AnanDiscovery::radioUpdated,
            m_connPanel, &ConnectionPanel::onRadioUpdated);
    connect(&m_ananDiscovery, &anan::AnanDiscovery::radioLost,
            m_connPanel, &ConnectionPanel::onRadioLost);
    connect(&m_ananDiscovery, &anan::AnanDiscovery::radioLost, this,
            [this](const QString& serial) {
                m_autoConnectAttempts.remove(serial);
                if (m_autoConnectSerial == serial)
                    m_autoConnectSerial.clear();
            });
    connect(&m_ananDiscovery, &anan::AnanDiscovery::radioDiscovered,
            this, &MainWindow::maybeAutoConnectToDiscoveredRadio);
    connect(&m_ananDiscovery, &anan::AnanDiscovery::radioUpdated,
            this, &MainWindow::maybeAutoConnectToDiscoveredRadio);
    m_ananDiscovery.start();

    connect(&m_rtlDiscovery, &RtlSdrDiscovery::radioDiscovered,
            m_connPanel, &ConnectionPanel::onRadioDiscovered);
    connect(&m_rtlDiscovery, &RtlSdrDiscovery::radioUpdated,
            m_connPanel, &ConnectionPanel::onRadioUpdated);
    connect(&m_rtlDiscovery, &RtlSdrDiscovery::radioLost,
            m_connPanel, &ConnectionPanel::onRadioLost);
    if (RtlSdrDiscovery::isAvailable()) {
        m_rtlDiscovery.start();
    }
    connect(&m_discovery, &RadioDiscovery::radioUpdated,
            m_connPanel, &ConnectionPanel::onRadioUpdated);
    connect(&m_discovery, &RadioDiscovery::radioUpdated,
            this, [this](const RadioInfo& info) {
        if (!m_radioModel.isConnected() || m_radioModel.serial() != info.serial)
            return;

        m_radioModel.mergeKnownGuiClients(info.guiClientHandles,
                                          info.guiClientPrograms,
                                          info.guiClientStations,
                                          info.guiClientIps,
                                          info.guiClientHosts);
    });
    connect(&m_discovery, &RadioDiscovery::radioLost,
            m_connPanel, &ConnectionPanel::onRadioLost);
    // Same reset for the Flex sweep — the slot is family-agnostic, so its
    // bookkeeping is too.
    connect(&m_discovery, &RadioDiscovery::radioLost, this,
            [this](const QString& serial) {
                m_autoConnectAttempts.remove(serial);
                if (m_autoConnectSerial == serial)
                    m_autoConnectSerial.clear();
            });
    connect(m_connPanel, &ConnectionPanel::retryDiscoveryRequested, this, [this] {
        m_connPanel->setStatusText(RtlSdrDiscovery::isAvailable()
                                       ? "Searching local network & USB devices…"
                                       : "Searching your local network…");
        if (m_titleBar) m_titleBar->setDiscovering(true);
        m_discovery.stopListening();
        m_discovery.startListening();
        if (RtlSdrDiscovery::isAvailable()) {
            m_rtlDiscovery.stop();
            m_rtlDiscovery.start();
        }
    });
    connect(m_connPanel, &ConnectionPanel::networkDiagnosticsRequested,
            this, &MainWindow::showNetworkDiagnosticsDialog);

    // ── Heartbeat indicator + disconnect detection via TCP ping ─────────
    m_heartbeatMissTimer = new QTimer(this);
    m_heartbeatMissTimer->setInterval(1500);
    connect(m_heartbeatMissTimer, &QTimer::timeout, this, [this]() {
        if (m_titleBar) m_titleBar->onHeartbeatLost();
    });

    // Ping-based heartbeat — covers local, routed, and SmartLink connections
    connect(&m_radioModel, &RadioModel::pingReceived, this, [this]() {
        if (m_titleBar) {
            m_titleBar->onHeartbeat();
            m_heartbeatMissTimer->start(); // reset miss timer
        }
    });

    m_connPanel->setTransmittingProbe([this] { return m_radioModel.transmitModel().isTransmitting(); });
    connect(m_connPanel, &ConnectionPanel::explicitConnectionRequested, this, &MainWindow::beginExplicitRadioChoice);
    connect(m_connPanel, &ConnectionPanel::connectionTargetRequested, this, &MainWindow::requestRadioTarget);
    connect(m_connPanel, &ConnectionPanel::connectionAttemptFailed, this, &MainWindow::failRadioSwitch);
    connect(m_connPanel, &ConnectionPanel::workspaceChanged, this, &MainWindow::scheduleRadioTabRefresh);
    connect(m_connPanel, &ConnectionPanel::radioAvailabilityChanged, this, &MainWindow::scheduleRadioTabRefresh);
    connect(m_connPanel, &ConnectionPanel::tabVisibilityRequested, this, [this](const QString& id, bool visible) {
        handleRadioTabAction(id, visible ? QStringLiteral("restore") : QStringLiteral("remove"));
    });
    connect(m_connPanel, &ConnectionPanel::connectionNeedsAttention, this, [this](const QString& reason) {
        if (m_pendingRadioTarget.isEmpty()) { return; }
        m_radioSwitchPhase = QStringLiteral("attention");
        const QJsonObject path = m_pendingRadioTarget.value("path").toObject();
        if (path.value("kind").toString() == QLatin1String("manual")) {
            m_connPanel->selectConnectionTarget(m_pendingRadioTarget.value("id").toString());
            m_connPanel->selectManualConnection();
        }
        m_connPanel->setStatusText(reason);
        showConnectionDialog();
        scheduleRadioTabRefresh();
    });
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (m_shuttingDown) { return; }
        // Resolve the tab after authentication has committed the actual saved path.
        const QString savedPath = m_connPanel->setConnected(connected, m_radioModel.serial());
        if (connected) {
            // A pending choice is adopted only when the radio that connected is
            // the one chosen; the previous radio's retry must never wear its tab.
            const QJsonObject pendingPath = m_pendingRadioTarget.value("path").toObject();
            const QString pendingSerial = pendingPath.value("serial").toString();
            bool pendingMatches = !m_pendingRadioTarget.isEmpty();
            if (pendingMatches && !pendingSerial.isEmpty()) {
                pendingMatches = pendingSerial == m_radioModel.serial();
            } else if (pendingMatches && pendingPath.value("kind").toString() == QLatin1String("manual")) {
                // An IP path learns its serial only after its first connect;
                // until then the address it dialed is its identity.
                const QHostAddress host(pendingPath.value("host").toString());
                pendingMatches = host.isNull() || (!m_radioModel.isWan()
                    && m_radioModel.lastRadioInfo().address.isEqual(host, QHostAddress::TolerantConversion));
            }
            QJsonObject supersededTarget;
            if (!m_pendingRadioTarget.isEmpty() && !pendingMatches) {
                supersededTarget = m_pendingRadioTarget;
            }
            if (pendingMatches) {
                const QJsonObject resolved = m_connPanel->connectionTarget(savedPath.isEmpty()
                    ? pendingPath.value("id").toString() : savedPath);
                m_activeRadioTarget = resolved.isEmpty() ? m_connPanel->connectionTarget(m_radioModel.serial()) : resolved;
                m_activeRadioTarget["operator"] = m_pendingRadioTarget.value("operator");
                m_pendingRadioTarget = {};
                m_radioSwitchPhase.clear();
                m_failedRadioTarget = {};
                m_previousRadioTarget = {};
            } else if (!savedPath.isEmpty()) {
                m_activeRadioTarget = m_connPanel->connectionTarget(savedPath);
            } else {
                const QJsonObject last = m_connPanel->connectionTarget(m_connPanel->workspaceSnapshot().value("lastConnection").toObject().value("pathId").toString());
                m_activeRadioTarget = last.value("path").toObject().value("serial").toString() == m_radioModel.serial()
                    ? last : m_connPanel->connectionTarget(m_radioModel.serial());
            }
            m_connPanel->rememberSuccessfulTarget(m_activeRadioTarget);
            auto& settings = AppSettings::instance();
            QJsonObject switcher = QJsonDocument::fromJson(settings.value("RadioSwitcher", "{}").toString().toUtf8()).object();
            const QString recentId = m_activeRadioTarget.value("id").toString(m_radioModel.serial());
            QJsonArray recent{recentId};
            for (const auto& old : switcher.value("recentRadios").toArray()) {
                if (recent.size() < 2 && old.toString() != recentId) { recent.append(old); }
            }
            switcher["version"] = 1;
            switcher["recentRadios"] = recent;
            if (m_radioModel.isWan()) { switcher["lastSmartLinkSerial"] = m_radioModel.serial(); }
            else { switcher.remove("lastSmartLinkSerial"); }
            settings.setValue("RadioSwitcher", QString::fromUtf8(QJsonDocument(switcher).toJson(QJsonDocument::Compact)));
            settings.setValue("LastConnectedRadioSerial", m_radioModel.serial());
            const RadioInfo info = m_radioModel.lastRadioInfo();
            if (info.isRouted) { settings.setValue("LastRoutedRadioIp", info.connectHost()); }
            else { settings.remove("LastRoutedRadioIp"); }
            settings.save();
            if (!supersededTarget.isEmpty()) {
                // The live session is a real connection, not a failed switch:
                // end the choice without marking it user-disconnected.
                m_pendingRadioTarget = {};
                m_previousRadioTarget = {};
                m_radioSwitchPhase.clear();
                ++m_radioChoiceGeneration;
                m_connPanel->cancelConnectionAttempt();
                statusBar()->showMessage(tr("%1 reconnected before %2 could connect.")
                    .arg(m_activeRadioTarget.value("name").toString(m_radioModel.model()),
                         supersededTarget.value("name").toString()), 8000);
            }
            hideConnectionDialog();
        } else {
            m_radioDisconnectPending = false;
            if (m_afterRadioDisconnect) {
                auto next = std::move(m_afterRadioDisconnect);
                m_afterRadioDisconnect = {};
                QTimer::singleShot(0, this, std::move(next));
            }
            if (!m_pendingRadioTarget.isEmpty() && m_radioSwitchPhase != QLatin1String("attention")) {
                const quint64 generation = m_radioChoiceGeneration;
                QTimer::singleShot(0, this, [this, generation] { continueRadioSwitch(generation); });
            }
        }
        scheduleRadioTabRefresh();
    });
    connect(&m_radioModel.transmitModel(), &TransmitModel::stateChanged, this, &MainWindow::scheduleRadioTabRefresh);

    connect(m_connPanel, &ConnectionPanel::operatorPreferencesRequested, this,
            [this](const QJsonObject& preferences) {
        const auto deviceFor = [](const QList<QAudioDevice>& devices, const QString& encoded) {
            const QByteArray id = QByteArray::fromBase64(encoded.toLatin1());
            for (const QAudioDevice& device : devices) {
                if (!id.isEmpty() && device.id() == id) { return device; }
            }
            return QAudioDevice{};
        };
        const QAudioDevice input = deviceFor(QMediaDevices::audioInputs(), preferences.value("inputDeviceId").toString());
        const QAudioDevice output = deviceFor(QMediaDevices::audioOutputs(), preferences.value("outputDeviceId").toString());
        const bool missingInput = input.isNull() && !preferences.value("inputDeviceId").toString().isEmpty();
        const bool missingOutput = output.isNull() && !preferences.value("outputDeviceId").toString().isEmpty();
        auto& settings = AppSettings::instance();
        if (missingInput) { settings.setValue("AudioInputDeviceId", QByteArray::fromBase64(preferences.value("inputDeviceId").toString().toLatin1())); }
        if (missingOutput) { settings.setValue("AudioOutputDeviceId", QByteArray::fromBase64(preferences.value("outputDeviceId").toString().toLatin1())); }
        applyAudioDeviceSelection(input, output,
            missingInput ? AudioDeviceSelection::Fallback : AudioDeviceSelection::OperatorChoice,
            missingOutput ? AudioDeviceSelection::Fallback : AudioDeviceSelection::OperatorChoice, false);
        if (missingInput || missingOutput) {
            statusBar()->showMessage(tr("Saved audio device unavailable; using the system default temporarily. Saved preferences are kept."), 10000);
        }
        const QString layout = preferences.value("layout").toString("1");
        settings.setValue("PanadapterLayout", layout);
        settings.save();
        if (m_panStack) { m_panStack->rearrangeLayout(layout); }
    });
    connect(m_connPanel, &ConnectionPanel::connectRequested, this, &MainWindow::connectSelectedRadio);

    // Start the AetherModem KISS TNC (or AGWPE server) headlessly at launch if
    // the user enabled "Start TNC on Startup" (or the AGWPE server) — constructs the (hidden, persistent) AetherModem
    // window so the TCP server runs without the window being opened. Deferred so
    // the audio engine and main window are fully up first.
    QTimer::singleShot(0, this, [this] { startKissTncOnStartupIfConfigured(); });

    // Auto-connect: when a radio is discovered, check if it matches the last one.
    // Wired to the Flex discovery here; the HL2 sweep is wired to the SAME slot
    // where Hl2Discovery is set up above, so both families honour the
    // "Auto-reconnect to last radio" setting.
    connect(&m_discovery, &RadioDiscovery::radioDiscovered,
            this, &MainWindow::maybeAutoConnectToDiscoveredRadio);

    // ── Title-bar radio tabs ───────────────────────────────────────────────
    // The strip mirrors the picker: every radio the app can see gets a tab, and
    // whichever one this client owns is the active one.  Refreshes are
    // coalesced, so the six signals below cost one rebuild per event-loop turn
    // no matter how many of them fire together.
    for (auto signal : {&RadioDiscovery::radioDiscovered,
                        &RadioDiscovery::radioUpdated}) {
        connect(&m_discovery, signal, this,
                [this](const RadioInfo&) { scheduleRadioTabRefresh(); });
    }
    connect(&m_discovery, &RadioDiscovery::radioLost, this,
            [this](const QString&) { scheduleRadioTabRefresh(); });
    for (auto signal : {&hl2::Hl2Discovery::radioDiscovered,
                        &hl2::Hl2Discovery::radioUpdated}) {
        connect(&m_hl2Discovery, signal, this,
                [this](const RadioInfo&) { scheduleRadioTabRefresh(); });
    }
    connect(&m_hl2Discovery, &hl2::Hl2Discovery::radioLost, this,
            [this](const QString&) { scheduleRadioTabRefresh(); });
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this,
            [this](bool) { scheduleRadioTabRefresh(); });
    connect(&m_radioModel, &RadioModel::infoChanged,
            this, &MainWindow::scheduleRadioTabRefresh);
    connect(&m_smartLink, &SmartLinkAccountModel::radioListReceived, this,
            [this](const QList<WanRadioInfo>& radios) {
        m_smartLinkRadios = radios;
        scheduleRadioTabRefresh();
    });
    // Signed out: the picker drops its SmartLink rows, so the strip must too,
    // or it keeps showing those radios as "available".  A server drop while
    // still signed in keeps them — that is a transient, not a sign-out.
    auto dropSmartLinkTabs = [this]() {
        if (m_smartLinkRadios.isEmpty()) return;
        m_smartLinkRadios.clear();
        scheduleRadioTabRefresh();
    };
    connect(m_connPanel, &ConnectionPanel::smartLinkSignedOut, this, dropSmartLinkTabs);
    connect(&m_smartLink, &SmartLinkAccountModel::serverDisconnected, this,
            [this, dropSmartLinkTabs]() {
        if (!m_smartLink.isAuthenticated()) dropSmartLinkTabs();
    });

    if (m_titleBar) {
        connect(m_titleBar, &TitleBar::radioTabActivated, this, [this](const QString& id) {
            if (id == QLatin1String("aetherlab")) { showAetherLab(); return; }
            returnFromAetherLab();
            if (m_radioModel.isConnected() && m_titleBar->radioTabBar()->activeRadioId() == id) { return; }
            m_connPanel->requestConnectionTarget(id);
        });
        connect(m_titleBar, &TitleBar::connectManuallyRequested, this, [this] {
            m_connPanel->showLocations();
            showConnectionDialog();
        });
        connect(m_connPanel, &ConnectionPanel::radioNicknameChanged,
                this, &MainWindow::scheduleRadioTabRefresh);
        connect(m_connPanel, &ConnectionPanel::radioRenameRequested,
                this, [this](const RadioInfo& radio, const QString& currentNickname) {
            auto* dialog = new PersistentDialog(tr("Rename radio"),
                QStringLiteral("RadioNicknameDialogGeometry"), m_connPanel);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setObjectName(QStringLiteral("radioNicknameDialog"));
            // Follows View → Frameless Window while it is open, like every
            // other PersistentDialog this window owns.
            trackPersistentDialog(dialog);
            auto* form = new QVBoxLayout(dialog->bodyWidget());
            auto* label = new QLabel(tr("Nickname for %1 (leave blank to reset):").arg(radio.model),
                                     dialog->bodyWidget());
            auto* editor = new QLineEdit(dialog->bodyWidget());
            editor->setObjectName(QStringLiteral("radioNicknameEditor"));
            editor->setAccessibleName(tr("Radio nickname"));
            editor->setText(currentNickname);
            editor->selectAll();
            label->setBuddy(editor);
            form->addWidget(label);
            form->addWidget(editor);
            auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel,
                                                 dialog->bodyWidget());
            buttons->button(QDialogButtonBox::Save)->setAccessibleName(tr("Save radio nickname"));
            buttons->button(QDialogButtonBox::Save)->setObjectName(QStringLiteral("saveRadioNickname"));
            form->addWidget(buttons);
            ThemeManager::instance().applyStyleSheet(dialog, QStringLiteral(
                "QDialog, QLabel { background: {{color.background.1}}; color: {{color.text.primary}}; }"
                "QLineEdit { background: {{color.background.0}}; color: {{color.text.primary}};"
                " border: 1px solid {{color.border.strong}}; padding: 6px; }"
                "QPushButton { background: {{color.background.2}}; color: {{color.text.primary}}; padding: 6px 14px; }"
                "QPushButton:focus, QLineEdit:focus { border: 1px solid {{color.border.accent}}; }"));
            connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
            connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
            connect(dialog, &QDialog::accepted, this, [this, radio, editor]() {
                m_connPanel->setRadioNickname(radio, editor->text());
            });
            dialog->show();
            editor->setFocus(Qt::OtherFocusReason);
        });
        connect(m_titleBar->radioTabBar(), &RadioTabBar::aetherLabRequested,
                this, &MainWindow::showAetherLab);
        connect(m_titleBar->radioTabBar(), &RadioTabBar::rescanRequested,
                m_connPanel, &ConnectionPanel::retryDiscoveryRequested);
        connect(m_titleBar->radioTabBar(), &RadioTabBar::radioActionRequested,
                this, &MainWindow::handleRadioTabAction);
        connect(m_titleBar->radioTabBar(), &RadioTabBar::radioOrderChanged, this, [this](const QStringList& ids) {
            auto& settings = AppSettings::instance();
            QJsonObject document = QJsonDocument::fromJson(settings.value("RadioSwitcher", "{}").toString().toUtf8()).object();
            QJsonArray order;
            for (const QString& id : ids) { order.append(id); }
            // Keep ranks for saved radios not in the strip; drop deleted ones.
            QSet<QString> known;
            for (const QJsonValue& target : m_connPanel->connectionTargets()) { known.insert(target.toObject().value("id").toString()); }
            for (const QJsonValue& old : document.value("tabOrder").toArray()) {
                if (!ids.contains(old.toString()) && known.contains(old.toString())) { order.append(old); }
            }
            document["version"] = 1;
            document["tabOrder"] = order;
            settings.setValue("RadioSwitcher", QString::fromUtf8(QJsonDocument(document).toJson(QJsonDocument::Compact)));
            settings.save();
            scheduleRadioTabRefresh();
        });
    }
    scheduleRadioTabRefresh();
    connect(m_connPanel, &ConnectionPanel::disconnectRequested,
            this, &MainWindow::disconnectFromRadioByUser);

    // ── SmartLink ──────────────────────────────────────────────────────────
    m_connPanel->setSmartLinkAccountModel(&m_smartLink);
    m_wanReconnectTimer.setInterval(5000);
    m_wanReconnectTimer.setSingleShot(true);
    connect(&m_wanReconnectTimer, &QTimer::timeout,
            this, &MainWindow::requestWanReconnect);
    connect(&m_smartLink, &SmartLinkAccountModel::authFailed,
            this, [this](const QString& err) {
        if (!m_wanReconnectTimer.isActive() || m_pendingWanRadio.serial.isEmpty()
                || m_radioModel.isConnected()) {
            return;
        }

        // Still signed in: the refresh never reached Auth0, as during the link
        // outage being retried. Keep the retry running.
        if (m_smartLink.isAuthenticated()) {
            m_wanReconnectAttemptInProgress = false;
            return;
        }
        endWanReconnect(err);
    });
    connect(&m_smartLink, &SmartLinkAccountModel::serverConnected,
            this, [this] {
        m_wanReconnectAttemptInProgress = false;
    });
    connect(&m_smartLink, &SmartLinkAccountModel::serverDisconnected,
            this, [this] {
        m_wanReconnectAttemptInProgress = false;
    });

    connect(m_connPanel, &ConnectionPanel::smartLinkLoginRequested,
            this, [this](const QString& email, const QString& pass) {
        m_smartLink.login(email, pass);
    });

    // WAN radio connect: ask SmartLink server for a handle, then TLS to radio
    connect(m_connPanel, &ConnectionPanel::wanConnectRequested,
            this, [this](const WanRadioInfo& info) {
        if (m_radioDisconnectPending) {
            const quint64 generation = m_radioChoiceGeneration;
            m_afterRadioDisconnect = [this, info, generation] {
                if (generation == m_radioChoiceGeneration) { armRadioSwitchTimeout(); startWanRadioConnect(info); }
            };
        } else { armRadioSwitchTimeout(); startWanRadioConnect(info); }
    });
    connect(m_connPanel, &ConnectionPanel::wanDisconnectClientsRequested,
            this, [this](const WanRadioInfo& info) {
        disconnectWanRadioClients(info);
    });
    connect(&m_smartLink, &SmartLinkAccountModel::radioListReceived,
            this, [this](const QList<WanRadioInfo>& radios) {
        if (!m_radioModel.isConnected() || !m_radioModel.isWan())
            return;

        for (const auto& info : radios) {
            if (info.serial != m_pendingWanRadio.serial)
                continue;

            m_radioModel.mergeKnownGuiClients(splitClientField(info.guiClientHandles),
                                              splitClientField(info.guiClientPrograms),
                                              splitClientField(info.guiClientStations),
                                              splitClientField(info.guiClientIps),
                                              splitClientField(info.guiClientHosts));
            break;
        }
    });

    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (!m_radioModel.isWan()) { return; }
        m_wanReconnectAttemptInProgress = false;
        if (connected) {
            m_wanReconnectTimer.stop();
            m_connPanel->setStatusText("Connected via SmartLink");
        } else { m_connPanel->setStatusText("SmartLink disconnected"); }
        m_connPanel->setConnected(connected);
    });

}

void MainWindow::disconnectFromRadioByUser()
{
    // Restore the operator's slice mute while the radio can still be told.
    m_cquam->deactivate();
    m_connPanel->cancelConnectionAttempt();
    beginExplicitRadioChoice();
    m_pendingWanRadio = {};
    m_userDisconnected = true;
    m_wanReconnectTimer.stop();
    m_wanReconnectAttemptInProgress = false;
    setPanadapterConnectionAnimation(false);
    auto& s = AppSettings::instance();
    s.remove("LastConnectedRadioSerial");
    s.remove("LastRoutedRadioIp");
    s.save();
    // Lift any adaptive cap while the link is up, so the radio keeps the
    // operator's rates rather than the cap for the next session.
    if (m_adaptiveThrottleActive)
        restorePreCapPanRates();
    m_radioModel.disconnectFromRadio(true);
}

void MainWindow::maybeAutoConnectToDiscoveredRadio(const RadioInfo& info)
{
    if (m_userDisconnected) { return; }
    if (m_radioModel.isConnected() || m_radioModel.isConnectAttemptInFlight() || !m_pendingRadioTarget.isEmpty()
        || !m_pendingWanRadio.serial.isEmpty()) { return; }
    if (m_startupConnectSuperseded && (m_activeRadioTarget.isEmpty()
        || info.serial != m_activeRadioTarget.value("path").toObject().value("serial").toString())) { return; }
    if (AppSettings::instance().value("AutoConnectToLastRadio", "True").toString() != "True")
        return;
    const QString lastSerial = AppSettings::instance()
        .value("LastConnectedRadioSerial").toString();
    if (lastSerial.isEmpty() || info.serial != lastSerial)
        return;

    // AN AUTO-CONNECT WE STARTED IS ALREADY IN FLIGHT FOR THIS RADIO.
    //
    // Everything below would re-enter our own handshake, and the busy gate in
    // particular would misread OUR OWN stream as a competing client: the radio
    // starts answering discovery with 0x03 the moment it is told to start, while
    // isConnected() stays false until the first EP6 packet arrives (Hl2Backend
    // sets m_connected on linkUp, not on connectRadio). That window is the whole
    // Metis handshake, so without this guard a normal connect reports "already in
    // use by another client" about itself and kills its own connecting overlay.
    if (!m_autoConnectSerial.isEmpty() && info.serial == m_autoConnectSerial)
        return;

    // Bounded retry: radioUpdated fires on every status change, and our own
    // attempt causes those (In_Use ↔ Available), so a radio that never completes
    // a handshake would retrigger forever and hide the real error. Counted per
    // serial; reset on a successful connect or radioLost (power-cycling the
    // radio clears it).
    if (m_autoConnectAttempts.value(info.serial) >= kMaxAutoConnectAttempts)
        return;

    // Fail closed on a busy single-client radio, matching the manual connect
    // gate in ConnectionPanel (#4448) — the rule is shared via
    // ConnectionSharingPolicy.h so the two gates cannot drift. Say so instead
    // of silently doing nothing — this is the startup path, and the operator
    // is staring at "Looking for your radio…".
    if (info.inUse && !AetherSDR::familySupportsSharedInUseConnect(info.family)) {
        m_connPanel->setStatusText(
            QStringLiteral("%1 is already in use by another client and can't be shared.")
                .arg(info.model));
        setPanadapterConnectionAnimation(false);
        return;
    }

    QList<quint32> disconnectHandles;
    if (!confirmClientSlotAvailability(info, &disconnectHandles)) {
        m_userDisconnected = true;
        m_connPanel->setStatusText("Connection canceled");
        setPanadapterConnectionAnimation(false);
        return;
    }
    m_radioModel.setPendingClientDisconnects(disconnectHandles);
    qDebug() << "Auto-connecting to" << info.displayName();
    m_connPanel->setStatusText("Auto-connecting…");
    setPanadapterConnectionAnimation(true, "Connecting to radio…");
    // Claim the attempt BEFORE handing off. connectToRadio() can emit
    // synchronously, so setting this afterwards would leave the window it exists
    // to close.
    m_autoConnectSerial = info.serial;
    m_radioModel.connectToRadio(info);
}

void MainWindow::noteAutoConnectFinished(bool ok)
{
    if (m_autoConnectSerial.isEmpty())
        return;   // a manual connect — this bookkeeping is not ours to touch
    const QString serial = m_autoConnectSerial;
    m_autoConnectSerial.clear();
    if (ok) {
        m_autoConnectAttempts.remove(serial);
    } else {
        ++m_autoConnectAttempts[serial];
    }
}

void MainWindow::updateExperimentalRadioSupport(bool connected, bool identityWaitExpired)
{
    const RadioCapabilities caps = m_radioModel.backendCapabilities();
    const QString family = connected ? m_radioModel.family() : QString();
    const QString model = connected ? caps.model : QString();
    // The typed board identity, not the display label (#7311).
    const std::optional<RadioCapabilities::BoardIdentity> boardIdentity =
        connected ? caps.boardIdentity : std::nullopt;
    const bool isIcom = family.compare(QLatin1String("icom"), Qt::CaseInsensitive) == 0;
    const QString identityKey = connected
        ? family.trimmed().toLower()
              + QLatin1Char('\n')
              + (isIcom ? model.trimmed().toUpper() : QString())
              + (boardIdentity
                     ? boardIdentity->board + QLatin1Char('\n')
                           + (boardIdentity->gatewareMajor
                                  ? QString::number(*boardIdentity->gatewareMajor)
                                  : QString())
                     : QString())
        : QString();
    if (!identityWaitExpired && identityKey == m_experimentalRadioSupportIdentityKey) {
        return;
    }
    m_experimentalRadioSupportIdentityKey = identityKey;
    const quint64 generation = ++m_experimentalRadioSupportGeneration;

    // The Icom transport is connected before CI-V 19 00 identifies the radio.
    // Wait for verified identity before showing a badge or notice on connect.
    // If identity is still unknown after the backend's five discovery attempts,
    // show the family warning. A wake reconnect retries identity for longer,
    // so wait until the wake ends (see the radioWakeProgress hook).
    const ExperimentalRadioIdentityHold hold = connected
        ? experimentalRadioIdentityHold(family, model,
                                        m_radioModel.radioWakeActive(),
                                        identityWaitExpired)
        : ExperimentalRadioIdentityHold::None;
    if (hold != ExperimentalRadioIdentityHold::None) {
        if (m_titleBar) {
            m_titleBar->setExperimentalRadioFamily(QString());
        }
        if (m_experimentalRadioNotice) {
            m_experimentalRadioNotice->close();
        }
        if (hold == ExperimentalRadioIdentityHold::UntilTimeout) {
            QTimer::singleShot(5500, this, [this, generation] {
                if (generation == m_experimentalRadioSupportGeneration
                    && m_radioModel.isConnected()) {
                    updateExperimentalRadioSupport(true, true);
                }
            });
        }
        return;
    }

    const auto descriptor = connected
        ? experimentalRadioDescriptor(family, model, boardIdentity)
        : std::optional<ExperimentalRadioDescriptor>{};

    if (m_titleBar) {
        m_titleBar->setExperimentalRadioFamily(
            descriptor ? descriptor->displayName : QString());
    }

    if (!descriptor) {
        if (m_experimentalRadioNotice) {
            m_experimentalRadioNotice->close();
        }
        return;
    }

    const bool showNotice = AppSettings::instance()
        .value(descriptor->noticeSettingKey, QStringLiteral("True"))
        .toString() == QLatin1String("True");
    if (!showNotice) {
        return;
    }

    const QString connectedFamily = m_radioModel.family();
    const ExperimentalRadioDescriptor noticeDescriptor = *descriptor;
    QTimer::singleShot(0, this, [this, connectedFamily, noticeDescriptor, generation]() {
        // A later re-evaluation (an identity reply in the same event-loop turn
        // as the fallback timer) supersedes this one: never open the notice
        // for a radio that has since identified as a supported model.
        if (generation != m_experimentalRadioSupportGeneration
            || !m_radioModel.isConnected()
            || m_radioModel.family() != connectedFamily) {
            return;
        }

        if (m_experimentalRadioNotice) {
            m_experimentalRadioNotice->raise();
            m_experimentalRadioNotice->activateWindow();
            return;
        }

        auto* box = new FramelessMessageBox(this);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setIcon(QMessageBox::Information);
        box->setWindowTitle(QStringLiteral("Experimental radio support"));
        box->setText(experimentalRadioNoticeText(
            noticeDescriptor.displayName, m_radioModel.backendCapabilities().canTransmit));
        box->setStandardButtons(QMessageBox::Ok);
        box->setDefaultButton(QMessageBox::Ok);
        if (QAbstractButton* continueButton = box->button(QMessageBox::Ok)) {
            continueButton->setText(QStringLiteral("Continue"));
        }

        auto* suppress = new QCheckBox(
            QStringLiteral("Don't show again for %1 radios")
                .arg(noticeDescriptor.displayName),
            box);
        suppress->setAccessibleName(
            QStringLiteral("Don't show this experimental support notice again for %1 radios")
                .arg(noticeDescriptor.displayName));
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            suppress,
            "QCheckBox { color: {{color.text.primary}}; spacing: 7px; }"
            "QCheckBox::indicator { width: 16px; height: 16px; "
            "border: 1px solid {{color.text.secondary}}; border-radius: 2px; "
            "background: {{color.background.0}}; }"
            "QCheckBox::indicator:hover { border: 2px solid {{color.accent}}; "
            "background: {{color.background.1}}; }"
            "QCheckBox::indicator:checked { border: 2px solid {{color.accent}}; "
            "background: {{color.accent}}; }"
            "QCheckBox::indicator:focus { border: 2px solid {{color.accent.bright}}; }");
        box->setCheckBox(suppress);

        m_experimentalRadioNotice = box;
        connect(box, &QDialog::finished, this,
                [this, box, suppress, noticeDescriptor](int) {
            if (suppress->isChecked()) {
                auto& settings = AppSettings::instance();
                settings.setValue(noticeDescriptor.noticeSettingKey,
                                  QStringLiteral("False"));
                settings.save();
            }
            if (m_experimentalRadioNotice == box) {
                m_experimentalRadioNotice = nullptr;
            }
        });
        // QDialog::open() forces WindowModal. On macOS that becomes a Cocoa
        // sheet with rounded corners, unlike AetherSDR's square frameless
        // dialogs. ApplicationModal + show() keeps the operator-facing modal
        // contract without spinning a nested event loop or adopting sheet
        // chrome, so radio events continue to flow behind the notice.
        box->setWindowModality(Qt::ApplicationModal);
        // Changing modality recreates the native NSWindow on macOS. Re-apply
        // the project chrome afterwards or Cocoa restores a blank traffic-light
        // title bar and rounded window corners above our custom title strip.
        box->setWindowTitle(QStringLiteral("Experimental radio support"));
        box->setFramelessMode(
            AppSettings::instance().value("FramelessWindow", "True").toString()
            == QLatin1String("True"));
        // setWindowFlags() inside setFramelessMode() clears the native title on
        // macOS, so restore it last for the custom title bar's showEvent read.
        box->setWindowTitle(QStringLiteral("Experimental radio support"));
        box->show();
        box->raise();
        box->activateWindow();
    });
}

void MainWindow::showTerminalConnectionFailure(const QString& message)
{
    m_userDisconnected = true;
    m_wanReconnectTimer.stop();
    m_wanReconnectAttemptInProgress = false;
    m_terminalConnectionError = message;
    m_pendingWanRadio = {};
    setPanadapterConnectionAnimation(false);
    if (m_reconnectDlg) {
        QDialog* dialog = std::exchange(m_reconnectDlg, nullptr);
        dialog->close();
        dialog->deleteLater();
    }
}

void MainWindow::wireRadioModel()
{
    // ── Wire up radio model ────────────────────────────────────────────────
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (!connected) {
            m_pendingDisplayWrites.flush();
            // No automatic reconnect follows, so nothing depends on the account.
            if (m_userDisconnected) {
                m_pendingWanRadio = {};
            }
        }
    });
    connect(&m_radioModel, &RadioModel::connectionStateChanged,
            this, &MainWindow::onConnectionStateChanged);

    // Capability-driven UI visibility, all of it, through one slot. RadioModel
    // fires this on every connect/disconnect edge and on any mid-session
    // revision by the backend, so applyCapabilitiesToUi() is the only place a
    // declared capability turns into a widget being shown or hidden — no
    // per-flag connect-time lambdas, and no widget with two callers racing to
    // set its visibility.
    connect(&m_radioModel, &RadioModel::capabilitiesChanged,
            this, &MainWindow::applyCapabilitiesToUi);
    connect(&m_radioModel, &RadioModel::capabilitiesChanged,
            this, [this] { refreshPanZoomControls(); });
    connect(&m_radioModel, &RadioModel::capabilitiesChanged,
            this, &MainWindow::onViewLockCapabilitiesChanged);
    connect(&m_radioModel, &RadioModel::capabilitiesChanged, m_audio,
            [this](bool connected, const RadioCapabilities& capabilities) {
        const auto policy = connected ? capabilities.receiveAudioPlayout : std::nullopt;
        m_audio->setReceiveJitterBuffer(policy ? policy->prefillMs : 0,
                                       policy ? policy->bufferCapMs : 0);
    });
    // Icom's connected edge precedes its verified CI-V model identity. Re-run
    // only when the canonical capability picture changes so the family-wide
    // experimental treatment can settle model-specifically without exposing a
    // CI-V address above the backend seam.
    connect(&m_radioModel, &RadioModel::capabilitiesChanged,
            this, [this](bool connected, const RadioCapabilities&) {
        updateExperimentalRadioSupport(connected);
    });
    // A wake reconnect holds the experimental chrome without a timer. When the
    // wake ends with the radio still connected and unidentified (cancelled),
    // re-evaluate so the ordinary bounded fallback takes over.
    connect(&m_radioModel, &RadioModel::radioWakeProgress,
            this, [this](const QString&, bool active) {
        if (active || !m_radioModel.isConnected()
            || !experimentalRadioIdentityPending(
                   m_radioModel.family(), m_radioModel.backendCapabilities().model)) {
            return;
        }
        m_experimentalRadioSupportIdentityKey.clear();
        updateExperimentalRadioSupport(true);
    });

    // Loud drop (M0, #5263): RadioModel emits commandDropped on every
    // Flex-syntax command it discards for lack of a command plane (HL2, Icom).
    // The qCWarning in RadioModel carries each occurrence; the operator gets
    // ONE status-bar notice per connect session, so a single unconverted
    // surface cannot spam the bar while still never failing silently.
    connect(&m_radioModel, &RadioModel::connectionStateChanged,
            this, [this](bool connected) {
        if (connected) {
            m_commandDroppedNoticeShown = false;
            m_sliceLifecycleNoticesShown.clear();
        }
    });
    connect(&m_radioModel, &RadioModel::commandDropped,
            this, [this](const QString&) { showUnsupportedControlNotice(); });
    // Slice Link: disconnect teardown never emits sliceRemoved (stale slices
    // are staged for reconnect reclaim), so dissolve the link explicitly.
    // Both transitions dissolve — a link never crosses a session boundary
    // (one engaged on disconnected fixture slices must not survive into a
    // live session either).
    connect(&m_radioModel, &RadioModel::connectionStateChanged,
            this, [this](bool connected) {
        dissolveAllSliceLinks(connected ? "radio connected" : "radio disconnected");
    });
    // A momentary-keying release that arrives while disconnected is discarded
    // by the per-path isConnected() gates before their flag bookkeeping runs,
    // so a key held across a disconnect strands its flag and eats the first
    // press after reconnect (#4638). Release the whole family here instead of
    // weakening those gates: the fail-safe no-ops when nothing is keyed, and
    // its un-key requests are harmless on a radio that is already gone.
    connect(&m_radioModel, &RadioModel::connectionStateChanged,
            this, [this](bool connected) {
        if (!connected)
            failSafeMomentaryKeyingToRx("radio-disconnect");
    });
    // RadioModel publishes this on connect, disconnect, and late identity.
    // A Network Radio Name must not decide whether the TX audio route starts.
    connect(&m_radioModel, &RadioModel::capabilitiesChanged,
            this, &MainWindow::applyTxAudioCapabilities);
#ifdef AETHER_ENABLE_RADE_V2
    if (!m_radeV2) {
        m_radeV2 = std::make_unique<RadeV2Controller>(m_radioModel);
        connect(m_radeV2.get(), &RadeV2Controller::engaged, this, &MainWindow::onRadeV2Engaged);
        connect(m_radeV2.get(), &RadeV2Controller::disengaged, this, &MainWindow::onRadeV2Disengaged);
        connect(m_radeV2.get(), &RadeV2Controller::receivingData, this,
                &MainWindow::onRadeV2ReceivingData);
        connect(m_radeV2.get(), &RadeV2Controller::microphoneTaken, this, [this](bool taken) {
            if (m_audio) {
                m_audio->setPcMicGain(pcMicGainPercent(m_radioModel.transmitModel(), taken));
            }
            // The mic slider sets whichever microphone is transmitted.
            if (m_appletPanel && m_appletPanel->phoneCwApplet()) {
                m_appletPanel->phoneCwApplet()->setRadeActive(taken);
            }
        });
        connect(m_radeV2.get(), &RadeV2Controller::unavailable, this, [this](const QString& reason) {
            statusBar()->showMessage(
                tr("RAD2 is not available: the radio did not accept it (%1). Reconnect to try "
                   "again.").arg(reason), 15000);
        });
        connect(m_radeV2.get(), &RadeV2Controller::providedElsewhere, this, [this](bool elsewhere) {
            statusBar()->showMessage(elsewhere
                ? tr("RAD2 is in use by another program on this radio. It becomes available here "
                     "when that program disconnects.")
                : tr("RAD2 is available."), 15000);
        });
        connect(m_radeV2.get(), &RadeV2Controller::overNotClocked, this, [this] {
            statusBar()->showMessage(
                tr("RAD2 stopped transmitting: the radio isn't asking for audio. Another program "
                   "on this radio may be providing RAD2. Reconnect to try again."), 15000);
        });
    }
    m_radeV2->setAudioEngine(m_audio);
    // Register on connect, not on selecting RAD2: the radio offers RAD2 in the
    // mode list only once it is registered (§7.1 R8: no slice or pan needed).
    connect(&m_radioModel, &RadioModel::connectionStateChanged,
            this, [this](bool connected) {
        if (connected)
            m_radeV2->ensureRegistered();
        else
            m_radeV2->teardown();
    });
    // A reconnect reclaims our slices without sliceAdded or a mode change.
    connect(&m_radioModel, &RadioModel::slotOccupancyChanged, this,
            [this](int sliceId) { followRadeV2Mode(m_radioModel.slice(sliceId)); });
#endif

    connect(&m_radioModel, &RadioModel::connectionError,
            this, &MainWindow::onConnectionError);
    connect(&m_radioModel, &RadioModel::disconnectStatus, this,
            [this](const QString& message) {
        statusBar()->showMessage(message, 8000);
        if (m_connPanel->isVisible()) { m_connPanel->setStatusText(message); }
    }, Qt::QueuedConnection);
    // Radio configuration advice: shown, but it does NOT touch the session.
    // Deliberately not onConnectionError — see IRadioBackend::configurationWarning.
    // Advice belongs in the panel while it is open. Mid-session warnings need
    // the visible status bar; its Connect control survives temporary messages.
    connect(&m_radioModel, &RadioModel::configurationWarning,
            this, [this](const QString& message) {
        qCWarning(lcProtocol).noquote() << "radio configuration:" << message;
        if (m_connPanel->isVisible()) {
            m_connPanel->setStatusText(message);
        } else {
            statusBar()->showMessage(message, 15000);
        }
    });
    connect(&m_radioModel, &RadioModel::guiClientRegistrationFailed,
            this, &MainWindow::showTerminalConnectionFailure);
    connect(&m_radioModel, &RadioModel::radioWakeFailed,
            this, &MainWindow::showTerminalConnectionFailure);
    connect(&m_radioModel, &RadioModel::connectionRefused,
            this, &MainWindow::showTerminalConnectionFailure);
    connect(&m_radioModel, &RadioModel::certFingerprintMismatch,
            this, &MainWindow::onWanCertFingerprintMismatch);
    connect(&m_radioModel, &RadioModel::radioWakeProgress, this,
            [this](const QString& message, bool active) {
        m_connPanel->setStatusText(message);
        m_connStatusLabel->setText(active ? tr("Connecting") : message);
        setPanadapterConnectionAnimation(active, message);

    });
    connect(&m_radioModel, &RadioModel::forcedDisconnectRequested,
            this, [this] {
        const bool wasWan = m_radioModel.isWan();
        const RadioInfo radioInfo = m_radioModel.lastRadioInfo();
        const WanRadioInfo wanInfo = m_pendingWanRadio;

        m_userDisconnected = true;
        m_connPanel->setStatusText("Disconnected by another client");
        setPanadapterConnectionAnimation(false);
        showForcedDisconnectDialog(wasWan, radioInfo, wanInfo);
    });
    connect(&m_radioModel, &RadioModel::multiFlexConflictDetected, this, [this] {
        ConnectedStationsDialog::RadioMeta meta;
        meta.model    = m_radioModel.model();
        meta.nickname = m_radioModel.nickname();
        meta.callsign = m_radioModel.callsign();

        QList<ConnectedStationsDialog::Client> sdClients;
        const quint32 ours = m_radioModel.ourClientHandle();
        for (auto it = m_radioModel.clientInfoMap().cbegin();
             it != m_radioModel.clientInfoMap().cend(); ++it) {
            if (it.key() == ours)
                continue;
            ConnectedStationsDialog::Client c;
            c.handle  = it.key();
            c.program = it->program;
            c.station = it->station;
            sdClients.append(c);
        }

        ConnectedStationsDialog* dlg = new ConnectedStationsDialog(meta, sdClients, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        connect(dlg, &QDialog::accepted, this, [this, dlg] {
            const quint32 handle = dlg->selectedHandle();
            if (handle != 0)
                m_radioModel.resolveMultiFlexConflict(handle);
            else
                m_radioModel.cancelMultiFlexConflict();
        });
        connect(dlg, &QDialog::rejected, this, [this] {
            m_userDisconnected = true;
            m_connPanel->setStatusText("Connection canceled");
            setPanadapterConnectionAnimation(false);
            m_radioModel.cancelMultiFlexConflict();
        });
        dlg->show();
    });
    connect(&m_radioModel, &RadioModel::sliceAdded,
            this, &MainWindow::onSliceAdded);
    connect(&m_radioModel, &RadioModel::defaultSliceReclaimed, this, [this](SliceModel* slice) {
        if (m_shuttingDown || m_applyingLayout || !slice
            || m_bandRecallSelection.isActive(slice->panId(), QDateTime::currentMSecsSinceEpoch())) {
            return;
        }
        const SliceModel* selected = activeSlice();
        if (selected && selected != slice) { return; }
        revealFrequencyIfNeeded(slice, slice->reportedFrequency(), TuneIntent::RevealOffscreen,
                                "default-slice-reclaimed");
    });
    connect(&m_radioModel, &RadioModel::sliceRemoved,
            this, &MainWindow::onSliceRemoved);
    // A removed TX slice hands a radio-wide span control to the fallback
    // pane (#5750). Queued: the slice may still be in the model's list while
    // sliceRemoved is being delivered.
    connect(&m_radioModel, &RadioModel::sliceRemoved, this,
            [this](int) { syncPanSpanControlPlacement(); }, Qt::QueuedConnection);
    // A reconnect reclaims our slice objects without sliceAdded; a Monitor TX
    // release that happened while they were parked completes here. (#2242)
    connect(&m_radioModel, &RadioModel::slotOccupancyChanged,
            this, [this](int) { tryCompletePendingMonitorRelease(); });
    // The same reclaim can bring back the TX slice without sliceAdded or a
    // txSliceChanged edge, so the span control's owner is re-derived (#5750).
    connect(&m_radioModel, &RadioModel::slotOccupancyChanged,
            this, [this](int) { syncPanSpanControlPlacement(); });
    // A late capability republish can change whether the span is fixed.
    connect(&m_radioModel, &RadioModel::capabilitiesChanged,
            this, [this](bool, const RadioCapabilities&) { syncPanSpanControlPlacement(); });
    // ...and CWX/DVK availability follows the TX slice for the same reason. The
    // licence statuses land before the slice statuses, so the pass they trigger
    // finds no TX slice yet and disables the indicator. A new slice's
    // txSliceChanged re-runs it; a reclaimed one carries tx=1 over and emits no
    // such edge, so this is what re-runs it after a reconnect.
    connect(&m_radioModel, &RadioModel::slotOccupancyChanged,
            this, [this](int) { updateKeyerAvailability(); });
    connect(&m_radioModel, &RadioModel::sliceConnectEnumerationStarted,
            this, [this]() {
        m_connectSliceEnumeration.arm(QDateTime::currentMSecsSinceEpoch());
    });
    connect(&m_radioModel, &RadioModel::sliceConnectEnumerationFinished,
            this, [this]() {
        m_connectSliceEnumeration.cancelArm();
    });
    // Start the reconstruction window at actual dispatch, not at UI intent:
    // requestPanBand() can defer behind a profile-load hold.
    connect(&m_radioModel, &RadioModel::panBandAboutToDispatch,
            this, &MainWindow::noteBandRecallForPan);
    connect(&m_radioModel, &RadioModel::panBandAboutToDispatch,
            this, &MainWindow::prepareKiwiSdrBandRecallForPan);
    connect(&m_radioModel, &RadioModel::panBandAboutToDispatch,
            m_cquam.get(), &CquamModel::endForBandRecall);
    // A typed tune waiting for this band write starts its wait here (#7664).
    // If no slice is removed within the grace, the radio did not rebuild it.
    connect(&m_radioModel, &RadioModel::panBandAboutToDispatch,
            this, [this](const QString& panId) {
        const quint64 generation = m_bandRecallTypedTune.dispatched(panId, typedTuneNowMs());
        if (generation == 0) {
            return;
        }
        armTypedTuneExpiry(panId, generation, m_bandRecallTypedTune.noRebuildGraceMs());
    });
    connect(&m_radioModel, &RadioModel::sliceRemoved, this, [this](int sliceId) {
        const auto rebuilding = m_bandRecallTypedTune.sliceRemoved(sliceId, typedTuneNowMs());
        if (!rebuilding) {
            return;
        }
        armTypedTuneExpiry(rebuilding->panId, rebuilding->generation,
                           m_bandRecallTypedTune.rebuildMaxMs());
    });
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (!connected) {
            m_bandRecallTypedTune.clear();
        }
    });
    connect(&m_radioModel, &RadioModel::panBandDispatchFailed,
            this, [this](const QString& panId) {
        // The band write never reached the wire, so re-arm the mute handoff
        // (restores the KiwiSDR suppression the prepare step lifted). The rebind
        // marker is owned by noteBandRecallForPan and self-expires via its own
        // generation-guarded grace timer — don't clear it here or a concurrent
        // recall's #4158/Center Lock window could be torn down early.
        finishPreparedKiwiSdrBandRecallForPan(panId);
        // The slice-selection window is the exception: it gates radio-driven
        // selection, so leaving it armed would suppress reveal and the active
        // echo for 1500 ms with no reconstruction to protect. cancelArm() undoes
        // only this recall's arm — a still-live window from an earlier
        // successful recall on the same pan is restored, not dropped.
        m_bandRecallSelection.cancelArm(panId);
        // No rebuild is coming, so the typed tune waiting for one is lost.
        if (const auto lost = m_bandRecallTypedTune.dispatchFailed(panId)) {
            reportTypedTuneLost(*lost, "the band change was not sent");
        }
    });
    // Re-bind a KiwiSDR replacement across a band-stack slice recreation (#4158).
    // A band recall DROPS then RE-CREATES the slice (same id, new band). The
    // tracker re-binds only when a rebind is pending for this id AND this pan
    // actually just did a band recall (noteBandRecall), so a plain slice-id
    // reuse can't hijack the Kiwi onto an unrelated slice. Connected AFTER
    // onSliceAdded so the recreated slice's VFO widget/overlay already exist.
    connect(&m_radioModel, &RadioModel::sliceAdded, this, [this](SliceModel* s) {
        if (!s) {
            return;
        }
        const QString profileId = m_kiwiRebind.onSliceAdded(s->sliceId(), s->panId());
        if (profileId.isEmpty()) {
            return;
        }
        // Automatic recreation re-bind: selectSlice=false so a band recall on a
        // Kiwi slice that lives on a non-active pan can't steal the active slice.
        setKiwiSdrVirtualAntennaForSliceInternal(s->sliceId(), profileId,
                                                 /*selectSlice=*/false);
    });
    // Send a typed frequency held for a band recall to the slice re-created on
    // its pan (#7664, #7760). Queued, so every sliceAdded handler has run and
    // the slice's widgets exist first. GEN on either side passes the band check.
    // The foreign-slot check is belt-and-braces: such slots never reach here.
    connect(&m_radioModel, &RadioModel::sliceAdded, this, [this](SliceModel* s) {
        if (!s || m_radioModel.isSlotForeign(s->sliceId())) {
            return;
        }
        const auto onTargetBand = [s](const BandRecallTypedTune::Tune& held) {
            return typedTuneMayUseSlice(s, held.mhz);
        };
        if (const auto tune = m_bandRecallTypedTune.sliceAdded(s->sliceId(), s->panId(),
                                                               onTargetBand)) {
            QTimer::singleShot(0, this, [this, tune = *tune]() {
                applyTypedTuneAfterBandRecall(tune);
            });
        }
    });
    connect(&m_radioModel, &RadioModel::panBandSettled, this, [this](const QString& panId) {
        const auto activeSliceFor = [this, &panId](const BandRecallTypedTune::Tune& held) {
            for (const SliceModel* s : m_radioModel.slices()) {
                if (s->isActive() && s->panId() == panId
                    && !m_radioModel.isSlotForeign(s->sliceId())
                    && typedTuneMayUseSlice(s, held.mhz)) {
                    return s->sliceId();
                }
            }
            return -1;
        };
        if (const auto tune = m_bandRecallTypedTune.bandSettled(panId, activeSliceFor)) {
            applyTypedTuneAfterBandRecall(*tune);
        }
    });
    connect(&m_radioModel, &RadioModel::memoryChanged,
            this, &MainWindow::syncMemorySpot);
    connect(&m_radioModel, &RadioModel::memoryRemoved,
            this, &MainWindow::removeMemorySpot);
    connect(&m_radioModel, &RadioModel::memoriesCleared,
            this, &MainWindow::clearMemorySpotFeed);
    connect(&m_radioModel, &RadioModel::memoryChanged,
            this, [this](int) { refreshMemoryBrowsePanel(); });
    connect(&m_radioModel, &RadioModel::memoryRemoved,
            this, [this](int) { refreshMemoryBrowsePanel(); });
    connect(&m_radioModel, &RadioModel::memoriesCleared,
            this, [this]() { refreshMemoryBrowsePanel(); });
    // Keep the MEM button target-slice badge in sync with slice topology
    // changes so the displayed letter always matches which slice a
    // save/recall will route to (#1781).  Active-slice changes are
    // handled inside setActiveSlice() itself since RadioModel has no
    // activeSliceChanged signal.
    connect(&m_radioModel, &RadioModel::sliceAdded,
            this, [this](SliceModel*) { refreshMemoryBrowsePanel(); });
    connect(&m_radioModel, &RadioModel::sliceRemoved,
            this, [this](int) { refreshMemoryBrowsePanel(); });
    connect(&m_radioModel, &RadioModel::panadapterLimitReached,
            this, [this](int limit, const QString& model) {
        statusBar()->showMessage(
            QString("%1 supports a maximum of %2 panadapters")
                .arg(model).arg(limit), 4000);
    });
    // Same shape as the commandDropped notice above: RadioModel's qCWarning
    // carries every occurrence; the operator sees each distinct refusal once
    // per connect session.
    connect(&m_radioModel, &RadioModel::sliceLifecycleFailed, this,
            [this](const QString& operation, int, const QString& reason) {
        const QString key = operation + QLatin1Char('\n') + reason;
        if (m_sliceLifecycleNoticesShown.contains(key))
            return;
        m_sliceLifecycleNoticesShown.insert(key);
        const QString what = operation == QLatin1String("remove")
            ? tr("Cannot remove slice: %1").arg(reason)
            : tr("Cannot create slice: %1").arg(reason);
        statusBar()->showMessage(what, 6000);
    });
    connect(&m_radioModel, &RadioModel::sliceCreateFailed,
            this, [this](int limit, const QString& model) {
        statusBar()->showMessage(
            QString("%1 supports a maximum of %2 slices across all connected clients")
                .arg(model).arg(limit), 4000);
    });
    connect(&m_radioModel, &RadioModel::radioMessageReceived,
            this, &MainWindow::onRadioMessage);
    connect(&m_radioModel, &RadioModel::profileLoadStarted,
            this, &MainWindow::beginProfileLoadRadioStateWriteHold);
    connect(&m_radioModel, &RadioModel::profileLoadCompleted,
            this, &MainWindow::scheduleProfileLoadRecovery);
    connect(&m_radioModel, &RadioModel::profileLoadUnconfirmed,
            this, &MainWindow::recoverUnconfirmedProfileLoad);
    connect(&m_radioModel.spotModel(), &SpotModel::spotsCleared,
            this, &MainWindow::rebuildMemorySpotFeed);

    // ── TX audio stream: set stream ID for DAX TX path ──────────────────
    // DAX TX audio is sent via PanadapterStream::sendToRadio() (the
    // registered VITA-49 socket).  We do NOT start a separate mic TX
    // stream — that would open a QAudioSource and an unregistered UDP
    // socket, wasting resources and corrupting the shared packet counter.
    // Route TX VITA-49 packets through the registered UDP socket. Flex-only and
    // stream-bound, so it goes through the shared helper the post-swap rebind
    // also calls (aetherd Gap B; #4448).
    wirePanStreamTxSink();

    connect(&m_radioModel, &RadioModel::daxTxAudioRouteChanged,
            m_audio, &AudioEngine::setDaxTxAudioRoute);
    connect(&m_radioModel, &RadioModel::txAudioStreamReady,
            this, [this](quint32 streamId) {
        // Stream allocation does not establish DAX ownership. The separate
        // radio-confirmed route signal controls the DAX packetizers.
        // TX audio on remote_audio_tx always requires Opus (radio enforces compression=OPUS)
        m_audio->setOpusTxEnabled(true);
        qDebug() << "MainWindow: DAX TX stream ID set to" << Qt::hex << streamId;
        // Start PC audio TX if mic_selection is PC
        if (m_radioModel.transmitModel().micSelection() == "PC") {
            audioStartTx(m_radioModel.radioAddress(), 4991);
        }
    });
    connect(&m_radioModel, &RadioModel::remoteTxStreamReady,
            this, [this](quint32 streamId) {
        m_audio->setRemoteTxStreamId(streamId);
        // Radio always forces Opus for remote_audio_tx (confirmed v1.4.0.0)
        m_audio->setOpusTxEnabled(true);
        // Only the PC mic path needs local audio capture. For radio-side mic
        // selections, remote_audio_tx still exists for VOX/met_in_rx, but the
        // radio owns the actual input path. Starting QAudioSource here on
        // macOS pins Bluetooth output in telephony mode.
        if (m_radioModel.transmitModel().micSelection() == "PC") {
            // Apply the client-side PC mic gain (the radio has no hardware
            // gain stage for PC input): the saved value, or this radio's own
            // MIC level on a host-modulating radio (pcMicGainPercent).
            m_audio->setPcMicGain(pcMicGainPercent(m_radioModel.transmitModel()));
            if (!m_audio->isTxStreaming()) {
                audioStartTx(m_radioModel.radioAddress(), 4991);
            }
        } else if (m_audio->isTxStreaming() && !radeV2NeedsMicCapture()) {
            audioStopTx();
        }
        qDebug() << "MainWindow: remote audio TX stream ID set to" << Qt::hex << streamId;
    });
    // Connected ahead of the capture start/stop below: the gain is in place
    // before capture starts.
    bindPcMicGain(m_radioModel.transmitModel(), this,
                  [this](int percent) {
        // A mic status update must not put RADE's gain back to unity.
        m_audio->setPcMicGain(m_audio->isRadeMode()
            ? pcMicGainPercent(m_radioModel.transmitModel(), true) : percent);
    });
    // The mode can change on any thread; deliver the current value, not the
    // emitted one, so two writers cannot arrive out of order.
    connect(m_audio, &AudioEngine::daxTxModeChanged, &m_radioModel, [this](bool) {
        m_radioModel.setHostMicrophoneHeld(m_audio->isDaxTxMode());
    });
    m_radioModel.setHostMicrophoneHeld(m_audio->isDaxTxMode());
    // Start/stop PC audio TX when mic_selection changes
    connect(&m_radioModel.transmitModel(), &TransmitModel::micStateChanged,
            this, [this, previousSelection = QString()]() mutable {
        const QString selection = m_radioModel.transmitModel().micSelection();
        const bool selectionChanged = selection != previousSelection;
        previousSelection = selection;
#ifdef Q_OS_MACOS
        const bool allowBluetoothTelephonyOutput =
            m_radioModel.transmitModel().micSelection() == "PC";
        QMetaObject::invokeMethod(m_audio, [this, allowBluetoothTelephonyOutput]() {
            m_audio->setAllowBluetoothTelephonyOutput(allowBluetoothTelephonyOutput);
        }, Qt::QueuedConnection);
#endif
        if (m_radioModel.transmitModel().micSelection() == "PC") {
            // Only start if a TX stream is already assigned (avoid streamId=0).
            // Voice TX (USB/LSB/AM/FM) flows over remote_audio_tx, NOT dax_tx —
            // gating solely on txStreamId() (the dax_tx id) meant that when no
            // DAX bridge was running, switching mic_selection to PC for plain
            // SSB never started mic capture, so onTxAudioReady never fired and
            // there was no modulating audio. Accept either stream.
            if (!m_audio->isTxStreaming()
                && txCaptureStartOnMicSelection(m_radioModel.isConnected(),
                                                m_radioModel.backendCapabilities(),
                                                selectionChanged,
                                                m_audio->hasAnyTxStream())) {
                audioStartTx(m_radioModel.radioAddress(), 4991);
            }
        } else if (!radeV2NeedsMicCapture()) {
            audioStopTx();
        }
        // PooDoo Audio readiness indicator — turn the chain widget's
        // MIC endpoint green when the TX input is actually flowing
        // through the client DSP chain: mic source = PC AND radio
        // DAX TX is off.  Any other combination routes audio around
        // our DSP, so the green cue would mislead.  The TX pulse
        // is gated on the same readiness so it only fires when
        // PooDoo is actually doing something during transmit.
        if (m_appletPanel && m_appletPanel->clientChainApplet()) {
            const auto& tx = m_radioModel.transmitModel();
            const bool ready = txMicChainReady();
            m_appletPanel->clientChainApplet()->setMicInputReady(ready);
            m_appletPanel->clientChainApplet()->setTxActive(
                ready && tx.isTransmitting());
            if (m_aetherialStrip) {
                m_aetherialStrip->setMicInputReady(ready);
                m_aetherialStrip->setTxActive(ready && tx.isTransmitting());
            }
            updateTxAudioPathNotice();

            // If the user pulls the plug on readiness mid-recording
            // (mic source away from PC, or DAX back on), stop the
            // recording — auto-play kicks in via recordingStopped.
            if (!ready && m_finalMonitor && m_finalMonitor->isRecording()) {
                m_finalMonitor->stopRecording();
            }
        }
    });
#ifdef Q_OS_MACOS
    const bool allowBluetoothTelephonyOutput =
        m_radioModel.transmitModel().micSelection() == "PC";
    QMetaObject::invokeMethod(m_audio, [this, allowBluetoothTelephonyOutput]() {
        m_audio->setAllowBluetoothTelephonyOutput(allowBluetoothTelephonyOutput);
    }, Qt::QueuedConnection);
#endif
    // PC mic gain from the slider (in RADE mode the radio's mic input is
    // unused), saved as the global PcMicGain. Not on a host-modulating backend:
    // there the slider goes through TransmitModel::setMicLevel, the radio keeps
    // it per radio, and bindPcMicGain applies it (PcMicGain.h). Uses
    // hostModulatesTxAudio() (`hostModulates && canTransmit`), the canonical
    // form (QsoRecordStartPolicy.h).
    connect(m_appletPanel->phoneCwApplet(), &PhoneCwApplet::micLevelChanged,
            this, [this](int level) {
        if (hostModulatesTxAudio())
            return;
        if (m_radioModel.transmitModel().micSelection() == "PC" || m_audio->isRadeMode()) {
            m_audio->setPcMicGain(level);
            auto& s = AppSettings::instance();
            s.setValue("PcMicGain", level);
            s.save();
        }
    });

    // Local CW sidetone — wire UI controls to the AudioEngine generator.
    // Initial state is loaded into the generator from AppSettings on first
    // connect; UI signals push subsequent changes live (atomic in DSP).
    {
        auto* pca = m_appletPanel->phoneCwApplet();
        // The single Sidetone toggle drives both engines at once.
        connect(pca, &PhoneCwApplet::sidetoneEnabledChanged,
                this, [this](bool on) {
            if (m_audio && m_audio->cwSidetone())
                m_audio->cwSidetone()->setEnabled(on);
        });
        connect(pca, &PhoneCwApplet::sidetoneVolumeChanged,
                this, [this](int pct) {
            if (m_audio && m_audio->cwSidetone())
                m_audio->cwSidetone()->setVolume(pct / 100.0f);
        });
        // Mirror the radio's iambic state into our local keyer — when the
        // operator toggles the existing "Iambic" button, we run the local
        // state machine for sub-5 ms sidetone latency.  The radio still
        // produces the on-air signal; we just drive the sidetone gate
        // ahead of the round trip.
        auto syncLocalKeyerToRadio = [this]() {
            if (!m_iambicKeyer) return;
            auto& tx = m_radioModel.transmitModel();
            const bool wantOn = tx.cwIambic();
            m_iambicKeyer->setMode(tx.cwIambicMode() == 0
                                       ? IambicKeyer::Mode::IambicA
                                       : IambicKeyer::Mode::IambicB);
            m_iambicKeyer->setWpm(tx.cwSpeed());
            m_iambicKeyer->setSwapPaddles(tx.cwSwapPaddles());
            if (wantOn && !m_iambicKeyer->isRunning()) {
                m_iambicKeyer->start();
            } else if (!wantOn && m_iambicKeyer->isRunning()) {
                m_iambicKeyer->stop();
            }
        };
        connect(&m_radioModel.transmitModel(), &TransmitModel::phoneStateChanged,
                this, syncLocalKeyerToRadio);

        // Mirror the radio's CW state into the local sidetone generator —
        // sidetone enable, volume (mon_gain_cw), and pitch all follow the
        // radio.  The radio is authoritative; we just stay in lockstep.
        auto syncLocalSidetoneToRadio = [this]() {
            if (!m_audio || !m_audio->cwSidetone()) return;
            auto& tx = m_radioModel.transmitModel();
            auto* gen = m_audio->cwSidetone();
            gen->setEnabled(tx.cwSidetone());
            gen->setVolume(tx.monGainCw() / 100.0f);
            gen->setPitchHz(static_cast<float>(tx.cwPitch()));
            gen->setPan(tx.monPanCw() / 100.0f);
        };
        connect(&m_radioModel.transmitModel(), &TransmitModel::phoneStateChanged,
                this, syncLocalSidetoneToRadio);
        syncLocalSidetoneToRadio();

        // CWX local keyer: plays the CWX text/macros as local sidetone at the
        // configured WPM (feedback only, drift tolerated). Elements are timed on
        // its own worker thread against steady_clock, not QTimer, so GUI-loop
        // load cannot gap them (#3623).
        m_cwxLocalKeyer = std::make_unique<CwxLocalKeyer>();
        m_cwxLocalKeyer->setOnKeyDownChange([this](bool down,
                                                   std::chrono::steady_clock::time_point when) {
            // Lock-free atomic gate; safe to call directly from the keyer
            // thread, matching the iambic keyer's gate path below.  `when`
            // is the element's absolute grid instant (#4890/#4977), so a
            // machine-formed CWX macro renders the rhythm it was scheduled
            // with rather than the worker's wake rhythm.
            if (m_audio)
                m_audio->setCwKeyDown(down, when);   // keys audible + recorder sidetone
        });
        connect(&m_radioModel.cwxModel(), &CwxModel::transmissionRequested,
                this, [this](const QString& text, int wpm) {
            // The over-hang must outlast THIS over's slowest inter-word gap,
            // and CWX keys at its own per-segment speed, independent of the
            // TransmitModel::cwSpeed mirror that sizes the hang — a 15 WPM
            // segment against a 30 WPM mirror would age the latch inside every
            // word gap and split the over per word (#4281). Every segment of a
            // message announces here at send time, so min-tracking them sizes
            // the hang from the message's slowest speed; the pump clears the
            // override when the over ends.
            if (m_audio) {
                m_audio->noteCwOverSpeed(wpm);
            }
            if (m_cwxLocalKeyer) m_cwxLocalKeyer->start(text, wpm);
        });
        connect(&m_radioModel.cwxModel(), &CwxModel::transmissionCancelled,
                this, [this]() {
            if (m_cwxLocalKeyer) m_cwxLocalKeyer->stop();
        });
        // Leaving practice cuts any practice sidetone still playing. This is
        // local only: it must not abort the radio's CWX queue.
        connect(&m_radioModel.cwxModel(), &CwxModel::practiceSidetoneCancelled,
                this, [this]() {
            if (m_cwxLocalKeyer) m_cwxLocalKeyer->stop();
        });
        connect(&m_radioModel.cwxModel(), &CwxModel::practiceModeChanged,
                this, [this](bool on) {
            if (!on && m_cwxLocalKeyer) m_cwxLocalKeyer->stop();
        });

        // Local iambic keyer — when iambic mode is on, this state machine drives
        // the local sidetone gate and produces the completed element edges.
        // Flex forwards those edges over NetCW; a host-modulating backend such
        // as HL2 turns them into shaped IQ. Keeping the timing here avoids
        // radio-round-trip jitter in both the sidetone and the RF pattern.
        m_iambicKeyer = std::make_unique<IambicKeyer>();
        m_iambicKeyer->setOnKeyDownChange([this](bool down,
                                                 std::chrono::steady_clock::time_point when) {
            // Drive the local sidetone gate (lock-free atomic on the audio
            // thread) and the radio's per-element key edge in parallel.
            // The backend sees key-down/key-up matching our element timing.
            // `when` is the edge's scheduled grid instant (#4890): the
            // sidetone renders to it, and the trace logs it as schedMs so
            // scheduled rhythm and thread-wake latency (t − schedMs) are
            // separately observable in one line.
            if (m_audio)
                m_audio->setCwKeyDown(down, when);   // keys audible + recorder sidetone
            const quint64 traceId = m_lastCwPaddleTraceId.load(std::memory_order_relaxed);
            const quint64 sourceMs = m_lastCwPaddleSourceMs.load(std::memory_order_relaxed);
            if (lcCw().isDebugEnabled()) {
                const quint64 now = cwTraceNowMs();
                qCDebug(lcCw).noquote().nospace()
                    << "CW iambic key-edge trace=" << traceId
                    << " t=" << now << "ms"
                    << " sinceSourceMs=" << (sourceMs ? static_cast<qint64>(now - sourceMs) : -1)
                    << " down=" << down
                    << " schedMs=" << cwTraceMsAt(when);
            }
        });
        m_iambicKeyer->setOnRoutedKeyDownChange([this](bool down,
                std::chrono::steady_clock::time_point when, std::chrono::steady_clock::time_point releaseAt,
                const TxCoordinator::Request& input) {
            m_radioModel.queueProducerCwKeyEdge(input, down, QStringLiteral("cw:iambic-keyer"),
                m_lastCwPaddleTraceId.load(std::memory_order_relaxed),
                m_lastCwPaddleSourceMs.load(std::memory_order_relaxed), when,
                /*hostTextGates=*/false, {}, releaseAt);
        });
        m_iambicKeyer->setOnPaddleEvent([this](bool dit, bool dah) {
            // The radio's break-in setting decides whether key edges produce
            // RF. With break_in=1 (QSK), `cw key 1` from setOnKeyDownChange
            // triggers TX and break_in_delay holds the relay between
            // elements. With break_in=0, the operator engages PTT manually
            // (Space PTT, MOX, hardware PTT) before keying. Either way, the
            // iambic keyer should not auto-PTT — doing so would override
            // break-in OFF and force-drop the QSK hang on release.
            const bool active = dit || dah;
            const quint64 traceId = m_lastCwPaddleTraceId.load(std::memory_order_relaxed);
            const quint64 sourceMs = m_lastCwPaddleSourceMs.load(std::memory_order_relaxed);
            if (lcCw().isDebugEnabled()) {
                const quint64 now = cwTraceNowMs();
                qCDebug(lcCw).noquote().nospace()
                    << "CW iambic paddle-event trace=" << traceId
                    << " t=" << now << "ms"
                    << " sinceSourceMs=" << (sourceMs ? static_cast<qint64>(now - sourceMs) : -1)
                    << " dit=" << dit
                    << " dah=" << dah
                    << " active=" << active;
            }
        });
        // Initial sync after callbacks are installed. Without this, the
        // default/radio-reported iambic-on state may never emit a change.
        syncLocalKeyerToRadio();
    }

    // TX/RX transition → audio source switching
    connect(&m_radioModel.transmitModel(), &TransmitModel::pttReleaseCancelled,
            this, [this] {
        // Cancellation must not wait for a held tail, even when optimistic MOX was
        // already false and neither of the state-edge handlers below fires.
        if (m_audio) {
            m_audio->setTransmitting(false);
        }
    });
    connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            this, [this](bool tx) {
        // Keep TX audio source strictly aligned with the local MOX edge for all
        // modes (SSB + DAX). Waiting for interlock introduces audible lag.
        if (m_audio) {
            m_audio->setTransmitting(tx);
        }
#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
        if (m_daxBridge)
            m_daxBridge->setTransmitting(tx);
#endif
#ifdef HAVE_SERIALPORT
        QMetaObject::invokeMethod(m_serialPort, [this, tx] { m_serialPort->setTransmitting(tx); });
#endif
    });

    connect(&m_radioModel.transmitModel(), &TransmitModel::txOffDelayMicMuteChanged,
            this, [this](bool muted) {
        if (m_audio) {
            m_audio->setTxMicHeld(muted);
        }
    });

    // Interlock fallback gate:
    // we only consume TX-off here, as a safety net if local edge updates
    // are missed while interlock transitions.
    connect(&m_radioModel, &RadioModel::txAudioGateChanged,
            this, [this](bool tx) {
        if (!tx) {
            if (m_audio) {
                m_audio->setTransmitting(false);
            }
#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
            if (m_daxBridge)
                m_daxBridge->setTransmitting(false);
#endif
        }
    });

    // Raw radio TX state: fired for every interlock state=TRANSMITTING regardless
    // of TX ownership. Used for DAX passthrough (#752) and the TX status bar
    // indicator — moxChanged is ownership-gated so it misses external PTT and
    // Multi-Flex TX from other clients.
    connect(&m_radioModel, &RadioModel::radioTransmittingChanged,
            this, [this](bool tx) {
        if (m_audio) {
            // Ownership rides along: the interlock parse stores its
            // tx_client_handle attribution before emitting this signal, so the
            // pair is one consistent snapshot — the CW over machinery tracks
            // OUR transmission, not any client's (#4281).
            m_audio->setRadioTransmitting(tx, m_radioModel.txOwnedByUs());
        }
        // Waterfall freeze/unfreeze: gate on the actual interlock TRANSMITTING
        // state, not the MOX edge. moxChanged fires the instant the user releases
        // PTT, but the radio keeps streaming TX-contaminated tiles/FFT for the
        // UNKEY_REQUESTED window — those rows then take 10–23s to scroll off
        // the visible waterfall (#1927). Driving from radioTransmittingChanged
        // also fixes Multi-Flex: the freeze now triggers when any client TXes,
        // not just when this client owns MOX.
        for (auto* pan : m_radioModel.panadapters()) {
            if (auto* sw = m_panStack ? m_panStack->spectrum(pan->panId()) : nullptr)
                sw->setTransmitting(tx);
        }
        if (!m_panStack && m_panApplet)
            m_panApplet->spectrumWidget()->setTransmitting(tx);
        // S-Meter: use raw interlock state so Level/Compression modes work
        // during VOX/hardware CW without the effectiveTx power threshold (#877)
        m_appletPanel->setMeterTransmitting(tx);
        // PA drain current is meaningful only while the radio is physically
        // transmitting. Do not drive it from the optimistic MOX fan-out: an
        // operator unkey precedes the authoritative interlock edge, and direct
        // amplifier state also shares that generic meter fan-out.
        m_appletPanel->meterApplet()->setTransmitting(tx);
        if (!tx) {
            m_appletPanel->phoneCwApplet()->updateCompression(0.0f);
            m_appletPanel->phoneCwApplet()->resetAlc();
            // Same reason as resetAlc: the last gain the ALC applied describes
            // a transmission that has ended, and left on the face it reads as
            // the gain being applied now.
            m_appletPanel->phoneCwApplet()->resetAlcGain();
            m_appletPanel->txProcApplet()->resetTxStageMeters();
        }
        // The radio's stages change only between overs: TX proc refuses a
        // change while transmitting, and says so.
        m_appletPanel->txProcApplet()->setTransmitting(tx);
        if (tx) {
            AetherSDR::ThemeManager::instance().applyStyleSheet(m_txIndicator, "QLabel { color: white; background: {{color.accent.danger}}; font-weight: bold; "
                "font-size: 21px; border-radius: 4px; padding: 0px 1px; }");
        } else {
            m_txIndicator->setStyleSheet(
                "QLabel { color: rgba(255,255,255,128); font-weight: bold; "
                "font-size: 21px; }");
        }
    });

    // Sync show-TX-in-waterfall setting to all spectrum widgets
    auto syncShowTxWf = [this]() {
        bool show = m_radioModel.transmitModel().showTxInWaterfall();
        for (auto* pan : m_radioModel.panadapters()) {
            if (auto* sw = m_panStack ? m_panStack->spectrum(pan->panId()) : nullptr)
                sw->setShowTxInWaterfall(show);
        }
        if (!m_panStack && m_panApplet)
            m_panApplet->spectrumWidget()->setShowTxInWaterfall(show);
    };
    connect(&m_radioModel.transmitModel(), &TransmitModel::stateChanged,
            this, syncShowTxWf);

}

void MainWindow::wirePanLifecycle()
{
    // ── Panadapter stream → spectrum widget ───────────────────────────────
    // Route FFT/waterfall data to the correct SpectrumWidget by stream ID
    auto profileLoadFrameReady = [this](const QString& panId,
                                        SpectrumWidget* sw,
                                        int binCount) {
        if (!profileLoadRadioStateWritesHeld()
            && !profileLoadPanDisplaySettling(panId)) {
            return true;
        }

        if (m_pendingProfileLoadPanDimensions.contains(panId)) {
            if (!profileLoadRadioStateWritesHeld()) {
                flushPendingProfileLoadPanDimensions();
            }
            return false;
        }

        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (auto expectedIt = m_profileLoadPendingFftYpixels.find(panId);
            expectedIt != m_profileLoadPendingFftYpixels.end()) {
            auto deadlineIt = m_profileLoadPanDimensionsSettlingUntilMs.find(panId);
            if (deadlineIt == m_profileLoadPanDimensionsSettlingUntilMs.end()
                || nowMs < deadlineIt.value()) {
                return false;
            }
            if (!profileLoadPanDimensionsMatchExpected(panId, sw)) {
                retryProfileLoadPanDimensions(panId, sw);
                return false;
            }
            releaseProfileLoadPanDisplayHold(panId, sw);
        } else if (auto it = m_profileLoadPanDimensionsSettlingUntilMs.find(panId);
            it != m_profileLoadPanDimensionsSettlingUntilMs.end()) {
            if (nowMs < it.value()) {
                return false;
            }
            releaseProfileLoadPanDisplayHold(panId, sw);
        }

        return profileLoadFrameLooksRenderable(sw, binCount);
    };

    const auto capturePanFrame = [this](quint32 streamId, bool waterfall) {
        PanadapterModel* source = nullptr;
        for (auto* pan : m_radioModel.panadapters()) {
            if ((waterfall ? pan->wfStreamId() : pan->panStreamId()) == streamId) {
                source = pan;
                break;
            }
        }
        return PanFrameGuard(m_radioModel.confirmsReceiveControls(), source);
    };

    // aetherd Gap B (Step 1): bind the render path to the backend-neutral feed, not
    // the Flex-only PanadapterStream. Signature-identical → handler bodies unchanged;
    // for a Flex session the feed forwards PanadapterStream 1:1 (byte-for-byte).
    connect(&m_radioModel, &RadioModel::panFeedSpectrumReady,
            this, [this, profileLoadFrameReady, capturePanFrame](quint32 streamId,
                                                const QVector<float>& bins,
                                                qint64 emittedNs,
                                                const SpectrumDecodeScale& decodeScale) {
        if (m_shuttingDown || !m_panStack) {
            return;
        }
        if (emittedNs > 0) {
            PerfTelemetry::instance().recordFrameAge(
                PerfTelemetry::FrameKind::Panadapter,
                static_cast<double>(PerfTelemetry::nowNs() - emittedNs) / 1000000.0);
        }
        const PanFrameGuard frameGuard = capturePanFrame(streamId, false);
        // A held frame reaches the widget after its pan may have moved, so
        // `get tracedebug <pan> bins` refuses it (#6720). Every backend's
        // spectrum (HL2 too) arrives here as the Flex source.
        const bool heldForPresentation =
            receivePresentationDelayMs(ReceivePresentationSource::Flex,
                                       ReceivePresentationSurface::Spectrum,
                                       QString::number(streamId)) > 0;
        deferReceivePresentation(
            ReceivePresentationSource::Flex,
            ReceivePresentationSurface::Spectrum,
            [this, profileLoadFrameReady, streamId, bins, decodeScale, frameGuard,
             heldForPresentation]() {
                if (m_shuttingDown || !m_panStack || !frameGuard.isCurrent()) {
                    return;
                }
                for (auto* pan : m_radioModel.panadapters()) {
                    if (pan->panStreamId() == streamId) {
                        if (auto* sw = m_panStack->spectrum(pan->panId())) {
                            if (!profileLoadFrameReady(pan->panId(), sw,
                                                       bins.size())) {
                                return;
                            }
                            sw->updateSpectrum(bins, decodeScale, heldForPresentation);
                            finishPanadapterConnectionAnimation();
                        }
                        return;
                    }
                }
                // Fallback: active spectrum only before any radio-owned pan has
                // been claimed. During profile loads/removals, queued frames
                // from streams that were just removed can arrive after their
                // model is gone; drawing them into the current active pane
                // produces a brief bogus trace.
                if (m_radioModel.panadapters().isEmpty()
                    && !profileLoadRadioStateWritesHeld()) {
                    if (auto* sw = spectrum()) {
                        sw->updateSpectrum(bins, decodeScale, heldForPresentation);
                        finishPanadapterConnectionAnimation();
                    }
                } else {
                    qCDebug(lcProtocol)
                        << "MainWindow: dropped unmatched FFT stream"
                        << QStringLiteral("0x%1").arg(streamId, 0, 16);
                }
            },
            QString::number(streamId));
    });
    // ── S History Markers — tap into FFT frames for voice signal detection ──
    connect(&m_radioModel, &RadioModel::panFeedSpectrumReady,
            this, &MainWindow::onSpectrumReadyForSHistory);

    // ── Adaptive RX filter — drive the fit engine off the same FFT frames (RFC #3878)
    connect(&m_radioModel, &RadioModel::panFeedSpectrumReady,
            this, &MainWindow::onSpectrumReadyForAdaptiveFilter);

    // ── Mini-pan — a VIEW of the pan the active slice already lives on ───────
    // No dedicated pan, no slice: the applet re-slices this frame down to its
    // +/-5 or +/-10 kHz window. Gated on the applet being visible so a hidden
    // tile costs nothing per frame.
    connect(&m_radioModel, &RadioModel::panFeedSpectrumReady, this,
            [this](quint32 streamId, const QVector<float>& bins, qint64) {
        // Same guard the other consumers of this signal open with:
        // preparePanadapterUiForShutdown() only disconnects the raw
        // PanadapterStream, so RadioModel-re-emitted frames still arrive after
        // the widgets have been prepared for teardown.
        if (m_shuttingDown || !m_panStack) return;
        if (!m_miniPanFeedWanted || !miniPanApplet()) return;
        auto* s = activeSlice();
        if (!s) return;
        // The slice's OWN pan, not the active pan -- with several pans open the
        // followed slice may not live on the one the main stack has focused,
        // and re-slicing the wrong pan would show a window at the right offset
        // in the wrong part of the band.
        auto* pan = m_radioModel.panadapter(s->panId());
        if (!pan || pan->panStreamId() != streamId) return;
        feedMiniPanFromPanFrame(pan, bins);
    });

    // ── Mini-pan applet intents ──────────────────────────────────────────────
    // The applet's visibility is the feature's on/off switch: shown by the tray
    // button (the only entry point that exists in Minimal Mode), by a float, or
    // by a layout apply; hidden by the tray button or the container's close.
    // Nothing radio-side is created or freed -- it only starts and stops
    // consuming frames the main pan is already sending.
    if (auto* mini = miniPanApplet()) {
        connect(mini, &MiniPanApplet::feedWanted, this, [this](bool wanted) {
            if (wanted == m_miniPanFeedWanted) return;
            m_miniPanFeedWanted = wanted;
            if (wanted) refreshMiniPanFollow();   // bind readout/passband to the VFO
            else        teardownMiniPanFeed();    // unbind + blank the trace
        });
        // Span change is purely a display decision now -- the next frame is
        // re-sliced to the new window. Repaint the labels immediately rather
        // than waiting for it.
        connect(mini, &MiniPanApplet::spanChanged, this,
                [this](double) { refreshMiniPanFollow(); });

        // The show edge may ALREADY have been spent. A mini-pan restored as
        // FLOATING is shown by ContainerManager::restoreState() during
        // buildUI(), which runs before this wiring: measured on an offscreen
        // restore, showEvent fired with receivers=0 and this connect ran 17 ms
        // later with the applet already visible — so no further showEvent was
        // ever coming, and the float sat on a blank trace for the whole
        // session. That is the feature's headline use case. Seed from the
        // current state rather than waiting for an edge that has passed.
        if (mini->isVisible() && !m_miniPanFeedWanted) {
            m_miniPanFeedWanted = true;
            refreshMiniPanFollow();
        }
    }

    connect(&m_radioModel, &RadioModel::panFeedWaterfallRowReady,
            this, [this, profileLoadFrameReady, capturePanFrame](quint32 streamId,
                                                const QVector<float>& bins,
                                                double low,
                                                double high,
                                                quint32 tc,
                                                qint64 emittedNs,
                                                bool coherentSpectrumCoverage) {
        if (m_shuttingDown || !m_panStack) {
            return;
        }
        if (emittedNs > 0) {
            PerfTelemetry::instance().recordFrameAge(
                PerfTelemetry::FrameKind::Waterfall,
                static_cast<double>(PerfTelemetry::nowNs() - emittedNs) / 1000000.0);
        }
        const PanFrameGuard frameGuard = capturePanFrame(streamId, true);
        deferReceivePresentation(
            ReceivePresentationSource::Flex,
            ReceivePresentationSurface::Waterfall,
            [this, profileLoadFrameReady, streamId, bins, low, high, tc, frameGuard,
             coherentSpectrumCoverage]() {
                if (m_shuttingDown || !m_panStack || !frameGuard.isCurrent()) {
                    return;
                }
                for (auto* pan : m_radioModel.panadapters()) {
                    if (pan->wfStreamId() == streamId) {
                        double rowLow = low;
                        double rowHigh = high;
                        const double panCenter = pan->centerMhz();
                        // Coherent coverage already names its actual RF frame;
                        // only legacy tiles may need IF-to-RF interpretation.
                        if (!coherentSpectrumCoverage
                            && XvtrPolicy::isWaterfallTileOutsidePan(rowLow, rowHigh,
                                                                  panCenter)) {
                            // Only reinterpret non-overlapping tile ranges for
                            // real XVTR IF/RF translation. Ordinary HF pans can
                            // briefly see stale tile centers while dragging;
                            // shifting those corrupts rows.
                            const auto xvtrs =
                                xvtrPolicyBandsFrom(m_radioModel.xvtrList());
                            const auto match =
                                XvtrPolicy::matchWaterfallTileTransverterOffset(
                                    rowLow, rowHigh, panCenter, xvtrs);
                            bool hasXvtrSliceAntenna = false;
                            if (!match.matched) {
                                for (auto* slice : m_radioModel.slices()) {
                                    if (!slice || slice->panId() != pan->panId()) {
                                        continue;
                                    }
                                    if (slice->rxAntenna().startsWith(
                                            QStringLiteral("XVT"),
                                            Qt::CaseInsensitive)) {
                                        hasXvtrSliceAntenna = true;
                                        break;
                                    }
                                }
                            }
                            const auto mapped = XvtrPolicy::mapWaterfallTileRange(
                                rowLow, rowHigh, panCenter, xvtrs,
                                hasXvtrSliceAntenna);
                            logXvtrWaterfallDecision(
                                streamId, pan->panId(), panCenter, rowLow, rowHigh,
                                mapped, match, hasXvtrSliceAntenna, xvtrs);
                            rowLow = mapped.lowMhz;
                            rowHigh = mapped.highMhz;
                        }
                        if (auto* sw = m_panStack->spectrum(pan->panId())) {
                            if (!profileLoadFrameReady(pan->panId(), sw,
                                                       bins.size())) {
                                return;
                            }
                            sw->updateWaterfallRow(bins, rowLow, rowHigh, tc, coherentSpectrumCoverage);
                            finishPanadapterConnectionAnimation();
                        }
                        return;
                    }
                }
                if (m_radioModel.panadapters().isEmpty()
                    && !profileLoadRadioStateWritesHeld()) {
                    if (auto* sw = spectrum()) {
                        sw->updateWaterfallRow(bins, low, high, tc, coherentSpectrumCoverage);
                        finishPanadapterConnectionAnimation();
                    }
                } else {
                    qCDebug(lcProtocol)
                        << "MainWindow: dropped unmatched waterfall stream"
                        << QStringLiteral("0x%1").arg(streamId, 0, 16);
                }
            },
            QString::number(streamId));
    });
    connect(&m_radioModel, &RadioModel::panFeedWaterfallAutoBlackLevel,
            this, [this](quint32 streamId, quint32 autoBlack) {
        if (m_shuttingDown || !m_panStack) {
            return;
        }
        for (auto* pan : m_radioModel.panadapters()) {
            if (pan->wfStreamId() == streamId) {
                if (auto* sw = m_panStack->spectrum(pan->panId())) {
                    if (sw->wfAutoBlack() && sw->effectiveWfAutoBlackRadioSide()) {
                        // Feed the radio's per-tile auto-black level straight to
                        // the renderer only when the user selected radio-side
                        // auto-black (radio-authoritative low/black point).
                        sw->setRadioAutoBlackLevel(autoBlack);
                    }
                }
                return;
            }
        }
    });
    // Legacy panadapterInfoChanged — only used for initial client-rendered
    // display settings and local RF-gain restore. Profile-owned FFT
    // processing, waterfall timing and WNB arrive through PanadapterModel status.
    // Per-pan frequency/level tracking is done via PanadapterModel signals in panadapterAdded.
    connect(&m_radioModel, &RadioModel::panadapterInfoChanged,
            this, [this]() {
        if (!m_displaySettingsPushed) {
            auto* sw = spectrum();
            if (!sw) return;  // pan not yet available
            m_displaySettingsPushed = true;
            m_radioModel.setWaterfallColorGain(sw->wfColorGain());
            m_radioModel.setWaterfallBlackLevel(sw->wfBlackLevel());
            m_radioModel.setWaterfallAutoBlack(sw->wfAutoBlack());
            m_radioModel.setWaterfallAutoBlackSource(
                sw->effectiveWfAutoBlackRadioSide());
            // Restore saved RF gain. WNB is radio-owned; wirePanadapter()
            // mirrors its live pan status without replaying a client copy (#5111).
            auto& s = AppSettings::instance();
            // RF gain: push only a value the operator saved; otherwise leave the
            // radio's gain and mirror it into the widgets. A default is not
            // neutral everywhere (HL2 boots at 20 dB LNA, so "0" deafens it), and
            // seeding from the pan model does not help: this can run before the
            // backend publishes its gain.
            const QString rfGainKey = rfGainSettingsKey(sw);
            const bool haveSavedRfGain = s.contains(rfGainKey);
            const bool clientOwnsRfGain =
                m_radioModel.backendCapabilities().clientSettingsDomains.testFlag(
                    RadioCapabilities::ClientSettingsDomain::RfGain);
            PanadapterModel* activePan = m_radioModel.activePanadapter();
            const int rfGain = restoreLegacyRfGain(
                m_radioModel.backendCapabilities().family, clientOwnsRfGain,
                haveSavedRfGain ? std::optional<int>(s.value(rfGainKey).toInt())
                               : std::nullopt,
                activePan ? activePan->rfGain() : 0,
                [this](int gain) { m_radioModel.setPanRfGain(gain); });
            sw->setRfGain(rfGain);
            sw->overlayMenu()->setRfGain(rfGain);
            QString bgPath = s.value(sw->settingsKey("BackgroundImage")).toString();
            if (!bgPath.isEmpty() && bgPath != "none")
                sw->setBackgroundImage(bgPath);
            int bgOpacity = s.value(sw->settingsKey("BackgroundOpacity"), "80").toInt();
            sw->setBackgroundOpacity(bgOpacity);
            QColor bgFill(s.value(sw->settingsKey("BackgroundFillColor"),
                                  "#0a0a14").toString());
            if (bgFill.isValid())
                sw->setBackgroundFillColor(bgFill);
            // Restore the spectrum render mode per pan. Source-specific trace
            // positions/depths are loaded by SpectrumWidget from
            // DisplaySourceTraceSettings; do not reapply legacy flat keys here.
            sw->setSpectrumRenderMode(
                s.value(sw->settingsKey("DisplaySpectrumRenderMode"), "0").toInt());
            // Principle V: one owned object, re-applied as a unit. The legacy
            // flat gain key only seeds it when nothing has been written yet.
            sw->loadDisplay3DSettings(
                s.value(sw->settingsKey("Display3DGain"), "70").toInt());
        }
    });
    // NOTE: panadapterLevelChanged → spectrum()::setDbmRange has been removed.
    // Level updates are routed per-pan via PanadapterModel::levelChanged in
    // wirePanadapter() so that PanadapterModel's change-guard prevents stale
    // echo-backs from overwriting in-flight user changes.
    // ── Multi-panadapter lifecycle ──────────────────────────────────────────
    connect(&m_radioModel, &RadioModel::panadapterAdded,
            this, [this](PanadapterModel* pan) {
        if (m_shuttingDown || !m_panStack || !pan) {
            return;
        }
        // During layout application, applyLayout/createPansSequentially handles
        // applet creation and wiring — don't duplicate here.
        if (m_applyingLayout) return;

        // Skip if this pan already has an applet
        if (m_panStack->panadapter(pan->panId())) {
            if (auto* sw = m_panStack->spectrum(pan->panId())) {
                auto* menu = sw->overlayMenu();
                menu->setPanId(pan->panId());
                menu->setRadioModel(&m_radioModel);
                menu->setRadioCapabilities(m_radioModel.capabilities());
                menu->setDeclaredBands(
                    m_radioModel.declaredBands(),
                    m_radioModel.backendCapabilities().declaredBandRanges);
                applyTuningRangeToOverlayMenu(menu);
                applyNotchCapabilities(sw);
                applyRadioSideDspToPanDisplay(sw);
                connect(pan, &PanadapterModel::infoChanged,
                        sw, &SpectrumWidget::observeFrequencyRange);
                // Re-push authoritative geometry when a gesture that was
                // suppressing it releases. Without this a backend that emits
                // geometry only on change (HL2's NCO) loses the update for good
                // and the view stays parked at the old centre while the slice,
                // pan model and waterfall have all moved.
                connect(sw, &SpectrumWidget::panGeometryResyncNeeded,
                        this, [this, panId = pan->panId()]() {
                    resyncPanGeometryToView(panId);
                });
                connect(pan, &PanadapterModel::infoChanged,
                        this, [this, panId = pan->panId()](double, double) {
                    if (!profileLoadRadioStateWritesHeld()) {
                        recenterCenterLockForPan(panId);
                    }
                });
                connect(pan, &PanadapterModel::levelChanged,
                        sw, [sw](float minDbm, float maxDbm) {
                    if (sw->isDraggingDbmScale()) {
                        return;
                    }
                    sw->setDbmRange(minDbm, maxDbm);
                });
                connect(pan, &PanadapterModel::wideChanged,
                        sw, &SpectrumWidget::setWideActive);
                sw->setWideActive(pan->wideActive());
                connect(pan, &PanadapterModel::wnbStateChanged,
                        sw, &SpectrumWidget::syncWnbState,
                        Qt::UniqueConnection);
                connect(pan, &PanadapterModel::wnbStateChanged,
                        sw->overlayMenu(), &SpectrumOverlayMenu::syncWnbState,
                        Qt::UniqueConnection);
                sw->syncWnbState(pan->wnbActive(), pan->wnbLevel(),
                                 pan->wnbUpdating());
                sw->overlayMenu()->syncWnbState(pan->wnbActive(),
                                                pan->wnbLevel(),
                                                pan->wnbUpdating());
                // Prime the spectrum widget with the pan's current dBm range on
                // reconnect so the noise-floor auto-adjust starts from the correct
                // position. (#3034)
                // A radio that stores no range hands back a model at its
                // built-in -130..-40 here; the remembered one goes in first.
                restoreClientOwnedDbmRange(pan, sw->panIndex());
                sw->setDbmRange(pan->minDbm(), pan->maxDbm());
            }
            for (SliceModel* slice : m_radioModel.slices()) {
                if (slice && slice->panId() == pan->panId()) {
                    reattachSliceVisualsToPanadapter(slice);
                }
            }
            return;
        }

        PanadapterApplet* applet = nullptr;

        // If applyLayout already created this applet, just wire signals
        if (m_panStack->panadapter(pan->panId())) {
            applet = m_panStack->panadapter(pan->panId());
        }
        // Reuse the "default" placeholder for the first real pan
        else if (m_panStack->panadapter(PanSliceTitle::kPlaceholderPanId)) {
            applet = m_panStack->panadapter(PanSliceTitle::kPlaceholderPanId);
            applet->setPanId(pan->panId());
            m_panStack->rekey(PanSliceTitle::kPlaceholderPanId, pan->panId());
        } else {
            applet = m_panStack->addPanadapter(pan->panId());
        }
        setActivePanApplet(applet);
        wirePanadapter(applet);
        if (m_panadapterConnectionAnimationVisible) {
            applet->spectrumWidget()->setConnectionAnimationVisible(
                true, m_panadapterConnectionAnimationLabel);
        }
        connect(pan, &PanadapterModel::infoChanged,
                applet->spectrumWidget(), &SpectrumWidget::observeFrequencyRange);
        connect(applet->spectrumWidget(), &SpectrumWidget::panGeometryResyncNeeded,
                this, [this, panId = pan->panId()]() {
            resyncPanGeometryToView(panId);
        });
        connect(pan, &PanadapterModel::infoChanged,
                this, [this, panId = pan->panId()](double, double) {
            if (!profileLoadRadioStateWritesHeld()) {
                recenterCenterLockForPan(panId);
            }
        });
        // NOTE: levelChanged → setDbmRange is wired in wirePanadapter() above;
        // don't connect it here again or setDbmRange fires twice per level change.
        connect(pan, &PanadapterModel::rfGainInfoChanged,
                applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::setRfGainRange);
        connect(pan, &PanadapterModel::rfGainInfoChanged,
                this, [applet](int, int high, int, const QString& unitSuffix) {
            const int neutral = normalizedRfGainUnitSuffix(unitSuffix)
                                    == QLatin1String("%") ? high : 0;
            applet->spectrumWidget()->setRfGainPresentation(unitSuffix, neutral);
        });
        connect(pan, &PanadapterModel::rfGainChanged,
                this, [applet](int gain) {
            applet->spectrumWidget()->setRfGain(gain);
            applet->spectrumWidget()->overlayMenu()->setRfGain(gain);
        });
        // Discrete front-end stages. Model -> menu for the description and the
        // current position; menu -> model for the operator's request. The menu
        // never sets its own state from a click — see the cycle lambda there.
        connect(pan, &PanadapterModel::preampLabelsChanged,
                applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::setPreampLabels);
        connect(pan, &PanadapterModel::preampStepChanged,
                applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::setPreampStep);
        const auto syncPreampIndicator = [pan, applet]() {
            applet->spectrumWidget()->setPreampIndicator(
                formatPreampIndicator(pan->preampLabels(), pan->preampStep()));
        };
        connect(pan, &PanadapterModel::preampLabelsChanged,
                this, [syncPreampIndicator](const QStringList&) {
            syncPreampIndicator();
        });
        connect(pan, &PanadapterModel::preampStepChanged,
                this, [syncPreampIndicator](int) {
            syncPreampIndicator();
        });
        connect(pan, &PanadapterModel::attenuatorLabelsChanged,
                applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::setAttenuatorLabels);
        connect(pan, &PanadapterModel::attenuatorStepChanged,
                applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::setAttenuatorStep);
        connect(applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::preampStepChanged,
                this, [this, panId = pan->panId()](int step) {
            m_radioModel.setPanPreampFor(panId, step);
        });
        connect(applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::attenuatorStepChanged,
                this, [this, panId = pan->panId()](int step) {
            m_radioModel.setPanAttenuatorFor(panId, step);
        });
        // The radio's scope mode: same model -> menu / menu -> model shape.
        connect(pan, &PanadapterModel::scopeModeLabelsChanged,
                applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::setScopeModeLabels);
        connect(pan, &PanadapterModel::scopeModeIndexChanged,
                applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::setScopeModeIndex);
        // Lock view follows whether this pan holds, and its dimmed reason
        // depends on whether scope modes are offered.
        connect(pan, &PanadapterModel::viewHoldsChanged,
                this, [this, panId = pan->panId()] { syncViewLockAvailability(panId); });
        connect(pan, &PanadapterModel::scopeModeLabelsChanged,
                this, [this, panId = pan->panId()] { syncViewLockAvailability(panId); });
        connect(pan, &PanadapterModel::zoomPlacementChanged,
                this, [this] { refreshPanZoomControls(); });
        connect(pan, &PanadapterModel::bandwidthLimitsChanged,
                this, [this] { refreshPanZoomControls(); });
        // Geometry moves on every sweep; only the first confirmed centre can
        // change B/S availability.
        connect(pan, &PanadapterModel::infoChanged,
                this, [this, pan, known = pan->centerKnown()]() mutable {
            if (pan->centerKnown() != known) {
                known = pan->centerKnown();
                refreshPanZoomControls();
            }
        });
        connect(applet->spectrumWidget()->overlayMenu(),
                &SpectrumOverlayMenu::scopeModeChanged,
                this, [this, panId = pan->panId()](int index) {
            m_radioModel.setPanScopeModeFor(panId, index);
        });
        // Seed from whatever the model already holds: this wiring can run after
        // the backend has published, and a control built empty would stay empty
        // until the operator moved something on the radio.
        applet->spectrumWidget()->overlayMenu()->setRfGainRange(
            pan->rfGainLow(), pan->rfGainHigh(), pan->rfGainStep(),
            pan->rfGainUnitSuffix());
        const int rfGainNeutral = normalizedRfGainUnitSuffix(pan->rfGainUnitSuffix())
                                      == QLatin1String("%")
                                    ? pan->rfGainHigh() : 0;
        applet->spectrumWidget()->setRfGainPresentation(
            pan->rfGainUnitSuffix(), rfGainNeutral);
        // rfGainChanged only fires on a change, and a Flex pan's first status
        // (rfgain= included) lands before this wiring exists (#7816).
        applet->spectrumWidget()->setRfGain(pan->rfGain());
        applet->spectrumWidget()->overlayMenu()->setRfGain(pan->rfGain());
        applet->spectrumWidget()->overlayMenu()->setPreampLabels(pan->preampLabels());
        applet->spectrumWidget()->overlayMenu()->setPreampStep(pan->preampStep());
        syncPreampIndicator();
        applet->spectrumWidget()->overlayMenu()->setAttenuatorLabels(pan->attenuatorLabels());
        applet->spectrumWidget()->overlayMenu()->setAttenuatorStep(pan->attenuatorStep());
        applet->spectrumWidget()->overlayMenu()->setRadioFamily(m_radioModel.family());
        applet->spectrumWidget()->overlayMenu()->setScopeModeLabels(pan->scopeModeLabels());
        applet->spectrumWidget()->overlayMenu()->setScopeModeIndex(pan->scopeModeIndex());
        // A Flex pan is published after its first status is applied, so its
        // geometry is already in the model and infoChanged has been and gone.
        if (pan->centerKnown()) {
            applet->spectrumWidget()->observeFrequencyRange(pan->centerMhz(), pan->bandwidthMhz());
            refreshPanZoomControls();
        }

        // Push display dimensions to the radio so it sends full-size FFT bins.
        // Without this, the radio uses xpixels=50 ypixels=20 (default) and
        // FFT data is essentially empty/unusable. Use widget width and the
        // actual FFT pane height for 1:1 bin-to-pixel mapping.
        auto* sw = applet->spectrumWidget();
        requestPanDimensionsForRadio(pan->panId(), sw, true);

        qDebug() << "MainWindow: added panadapter applet for" << pan->panId();
        for (SliceModel* slice : m_radioModel.slices()) {
            if (slice && slice->panId() == pan->panId()) {
                reattachSliceVisualsToPanadapter(slice);
            }
        }

        // Debounced layout restore: after all pans are added on connect,
        // rearrange to the saved layout (e.g. 2h instead of default vertical).
        if (!m_layoutRestoreTimer) {
            m_layoutRestoreTimer = new QTimer(this);
            m_layoutRestoreTimer->setSingleShot(true);
            m_layoutRestoreTimer->setInterval(1000);
            connect(m_layoutRestoreTimer, &QTimer::timeout, this, [this]() {
                if (m_shuttingDown || !m_panStack) {
                    return;
                }
                // The radio restores pans from the GUIClientID session.
                // Accept whatever the radio gives and arrange based on count.
                const int panCount = m_panStack->count();
                if (!m_suppressStartupPanLayoutRearrange && panCount > 1) {
                    // Pick a layout based on the number of pans the radio restored
                    const QString saved = AppSettings::instance()
                        .value("PanadapterLayout", "1").toString();
                    const QString layoutId = panCountForLayoutId(saved) == panCount
                        ? saved
                        : PanLayoutShrinkPolicy::defaultLayoutForCount(panCount);
                    const QString floatingPanIds = AppSettings::instance()
                        .value(kFloatingPanIdsKey, "").toString();
                    m_panStack->rearrangeLayout(layoutId);
                    AppSettings::instance().setValue(kFloatingPanIdsKey, floatingPanIds);

                    // Defensive re-push xpixels for all pans after layout settles.
                    // Covers race where radio hadn't finished pan init when first push arrived.
                    QTimer::singleShot(500, this, [this]() {
                        if (m_shuttingDown || !m_panStack) {
                            return;
                        }
                        for (auto* applet : m_panStack->allApplets()) {
                            auto* sw = applet->spectrumWidget();
                            auto* pan = m_radioModel.panadapter(applet->panId());
                            if (!sw || !pan) continue;
                            requestPanDimensionsForRadio(pan->panId(), sw);
                        }
                    });
                }

                // Restore floating pans from the previous session (any pan
                // count), except while the workspace canvas is on (RFC #4887):
                // the canvas owns placement and replayed floats become
                // uncontrollable always-on-top windows. Manual pop-out is
                // unaffected, and the saved key is kept for canvas-off sessions.
                if (!(m_workspaceController && m_workspaceController->isEnabled())) {
                    m_panStack->restoreFloatingState();
                }
            });
        }
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (m_layoutRestoreUntilMs == kPanLayoutRestoreWaitingForFirstPan) {
            m_layoutRestoreUntilMs = nowMs + kPanLayoutRestoreWindowMs;
        }
        if (nowMs <= m_layoutRestoreUntilMs) {
            m_layoutRestoreTimer->start();
        }
    });
    // A reclaimed (previous-session) pan keeps its applet and all the
    // model→widget wiring from its original panadapterAdded, so the full add
    // path must not run again (it would duplicate connections). But the
    // disconnect path tears down the four radio-owned display-status handlers,
    // so those need re-wiring here.
    connect(&m_radioModel, &RadioModel::panadapterReclaimed,
            this, [this](PanadapterModel* pan) {
        if (m_shuttingDown || !m_panStack || !pan) {
            return;
        }
        auto* applet = m_panStack->panadapter(pan->panId());
        if (!applet) {
            return;
        }
        wirePanDisplayStatus(applet, pan);
        for (SliceModel* slice : m_radioModel.slices()) {
            if (slice && slice->panId() == pan->panId()) {
                reattachSliceVisualsToPanadapter(slice);
            }
        }
        // A reclaimed pan skips wirePanadapter, so apply a lock toggled while
        // disconnected (or this radio's saved one) here.
        syncViewLockAvailability(pan->panId());
        restoreViewLockForPan(pan->panId());
    });
    // Re-push xpixels/ypixels when the radio requests it (profile change, reconnect, etc.)
    connect(&m_radioModel, &RadioModel::panDimensionsNeeded,
            this, [this](const QString& panId) {
        if (m_shuttingDown || !m_panStack) {
            return;
        }
        auto* applet = m_panStack->panadapter(panId);
        if (!applet) return;
        auto* sw = applet->spectrumWidget();
        auto* pan = m_radioModel.panadapter(panId);
        if (!sw || !pan) return;
        requestPanDimensionsForRadio(panId, sw);
    });
    connect(&m_radioModel, &RadioModel::panadapterFftScaleChanged,
            this, [this](const QString& panId, int yPixels) {
        if (m_shuttingDown || !m_panStack) {
            return;
        }
        markProfileLoadPanDimensionsReady(panId, yPixels);
        if (auto* sw = m_panStack->spectrum(panId)) {
            sw->prepareForFftPixelScaleChange();
            sw->setEncoderYPixels(yPixels);
        }
    });

#ifdef Q_OS_MACOS
    auto repushPanDimensions = [this]() {
        QTimer::singleShot(200, this, [this]() {
            if (m_shuttingDown || !m_panStack) {
                return;
            }
            for (auto* applet : m_panStack->allApplets()) {
                auto* sw = applet->spectrumWidget();
                auto* pan = m_radioModel.panadapter(applet->panId());
                if (!sw || !pan) {
                    continue;
                }
                if (!panPixelDimensionsReady(sw)) {
                    continue;
                }
                requestPanDimensionsForRadio(pan->panId(), sw);
            }
        });
    };
    connect(m_panStack, &PanadapterStack::panFloated,
            this, [repushPanDimensions](const QString&) { repushPanDimensions(); });
    connect(m_panStack, &PanadapterStack::panDocked,
            this, [repushPanDimensions](const QString&) { repushPanDimensions(); });
#endif

    // The previous session died floating a panadapter, so this one came up
    // docked rather than replaying the crash (#4617). Say so — otherwise the
    // pop-out silently fails to return and looks like a second bug.
    connect(m_panStack, &PanadapterStack::floatingRestoreAbandoned,
            this, [this](int abandonedPanCount) {
        // %n carries the count purely for plural agreement — phrased without a
        // verb that has to agree, so the untranslated English reads correctly
        // at 1 as well as at 2+.
        statusBar()->showMessage(
            tr("%n panadapter(s) restored docked — AetherSDR last closed "
               "unexpectedly while popping out. Pop out again to retry.",
               nullptr, abandonedPanCount),
            15000);
    });

    connect(&m_radioModel, &RadioModel::panadapterRemoved,
            this, [this](const QString& panId) {
        clearKiwiSdrPanDisplaySourceOverride(panId);
        clearCenterLockForPan(panId);
        if (m_shuttingDown || !m_panStack) {
            return;
        }
        const QVector<QMetaObject::Connection> statusConnections =
            m_panDisplayStatusConnections.take(panId);
        for (const QMetaObject::Connection& connection : statusConnections) {
            QObject::disconnect(connection);
        }

        // Disconnect all signals from the dying applet's widgets to prevent
        // dangling pointer crashes in wirePanadapter lambdas (#242)
        if (auto* applet = m_panStack->panadapter(panId)) {
            if (auto* sw = applet->spectrumWidget()) {
                sw->disconnect(this);
                if (auto* menu = sw->overlayMenu())
                    menu->disconnect(this);
            }
        }
        m_panStack->removePanadapter(panId);
        m_sHistoryData.remove(panId);
        m_sHistoryPanState.remove(panId);
        m_spectrogramBuffers.remove(panId);
        qDebug() << "MainWindow: removed panadapter applet for" << panId;

        // Rearrange remaining pans to a sensible layout. Do not persist this
        // fallback: a temporary resource-shortage session must not overwrite
        // the user's saved multi-pan layout. This is local splitter cleanup,
        // not a radio-state write, so it must still run during profile loads
        // to avoid leaving empty nested splitter cells behind.
        int remaining = m_panStack->count();
        if (remaining > 1) {
            m_panStack->rearrangeLayout(PanLayoutShrinkPolicy::defaultLayoutForCount(remaining));
        }
    });

}

void MainWindow::applyCatPortCount()
{
    auto& s = AppSettings::instance();
    const bool masterOn = s.value("CatEnabled", "False").toString() == "True";

    for (int i = 0; i < kCatPorts; ++i) {
        if (!catPort(i)) {
            continue;
        }

        const QString prefix = QString("CatPort_%1_").arg(i);
        const bool portEnabled = s.value(prefix + "Enabled", "False").toString() == "True";
        const QString d = s.value(prefix + "Dialect", "Rigctld").toString();
        const CatDialect dialect = dialectFromKey(d);
        const QString defaultPort = dialect == CatDialect::OTRSP
            ? QString::number(CatPort::kOtrspDefaultPort) : QString();
        const QString savedPort = s.value(prefix + "Port", "").toString();
        const int portNum = (savedPort.isEmpty() ? defaultPort : savedPort).toInt();
        // CAT ports are independent control channels, not one port per receiver.
        const bool shouldRun = masterOn && portEnabled && portNum >= 1024 && portNum <= 65535;

        if (shouldRun && !catPort(i)->isRunning()) {
            catPort(i)->setDialect(dialect);
            catPort(i)->setVfoA(s.value(prefix + "VfoA", "0").toInt());
            catPort(i)->setVfoB(s.value(prefix + "VfoB", "-1").toInt());
            catPort(i)->start(static_cast<quint16>(portNum));
        } else if (!shouldRun
                   && (catPort(i)->isRunning() || !catPort(i)->errorString().isEmpty())) {
            catPort(i)->stop();
        }
    }

    auto* applet = m_appletPanel ? m_appletPanel->catControlApplet() : nullptr;
    if (applet) {
        applet->setCatEnabled(masterOn);
        applet->setMaxSlices(ReceiverSlotCount::catLetters(&m_radioModel));
    }
}

void MainWindow::wireCatPorts()
{
    // ── Unified CAT ports (kCatPorts slots, configured from settings) ───────────
    // Migrate old dual-server settings to the new per-port schema on first run.
    migrateCatSettings();
    for (int i = 0; i < kCatPorts; ++i) {
        // Owned by the session — no QObject parent (parent-based deletion
        // would run after member destruction and recreate #2385).
        m_session->setCatPort(i, new CatPort(&m_radioModel, nullptr));
        // Per-user symlink path (GHSA-qxhr-cwrc-pvrm — matches RigctlPty fix).
        catPort(i)->setSymlinkPath(CatPort::defaultSymlinkPath(i));
        // Load persisted dialect and VFO config; port and enabled are read
        // in applyCatPortCount() just before starting.
        const QString prefix = QString("CatPort_%1_").arg(i);
        auto& s = AppSettings::instance();
        QString d = s.value(prefix + "Dialect", "Rigctld").toString();
        CatDialect dial = dialectFromKey(d);
        catPort(i)->setDialect(dial);
        catPort(i)->setVfoA(s.value(prefix + "VfoA", "0").toInt());
        catPort(i)->setVfoB(s.value(prefix + "VfoB", "-1").toInt());
    }

    // Wire the applet to the port objects
    m_appletPanel->catControlApplet()->setPorts(m_session->catPortsArray(), kCatPorts);
    m_appletPanel->catControlApplet()->setMaxSlices(catPortTargetCount());

    // Wire master enable toggle from the docked applet
    connect(m_appletPanel->catControlApplet(), &CatControlApplet::enableChanged,
            this, [this](bool) { applyCatPortCount(); });

    // Per-port config changes in the floating table → re-apply port states
    connect(m_appletPanel->catControlApplet(), &CatControlApplet::configChanged,
            this, [this]() { applyCatPortCount(); });

    // Auto-start based on saved master enable
    applyCatPortCount();
    m_appletPanel->daxApplet()->setRadioModel(&m_radioModel);
    m_appletPanel->daxIqApplet()->setRadioModel(&m_radioModel);
    // DAX RX row count follows the radio's slice capacity (#4854 review),
    // mirroring the AetherClock DAX-chooser wiring in setupAetherClock().
    if (auto* daxApplet = m_appletPanel->daxApplet()) {
        daxApplet->setMaxDaxChannels(m_radioModel.maxSlices());
        connect(&m_radioModel, &RadioModel::infoChanged, daxApplet,
                [this, daxApplet] { daxApplet->setMaxDaxChannels(m_radioModel.maxSlices()); });
        connect(&m_radioModel, &RadioModel::connectionStateChanged, daxApplet,
                [this, daxApplet](bool) { daxApplet->setMaxDaxChannels(m_radioModel.maxSlices()); });
    }
#ifdef HAVE_WEBSOCKETS
    // Owned by the session — no QObject parent (see RadioSession docs, #2385).
    // The controller stays on this thread; its worker reaches AudioEngine
    // through a context-bound queued connection carrying the TX permit.
    auto* tci = new TciServer(&m_radioModel, nullptr);
    tci->setAudioEngine(m_audio);
    connect(m_titleBar, &TitleBar::pcAudioToggled, tci, &TciServer::updateLineOutCapture);
    m_session->setTciServer(tci);
    m_appletPanel->tciApplet()->setRadioModel(&m_radioModel);
    m_appletPanel->tciApplet()->setTciServer(tciServer());
    // `rx_ctun_ex` (Thetis CTUN) drives center lock, the inverse switch. A TCI
    // client is not the operator: it changes the live lock only, never the
    // saved preference, so it does not outlive the session.
    tci->setCenterLockHandlers(
        [this](int sliceId, bool locked) { setSessionCenterLockForSlice(sliceId, locked); },
        [this](int sliceId) { return centerLockActiveForSlice(m_radioModel.slice(sliceId)); });
    // TCI reports a split on trx 0 when it shares a pan with the TX slice, or
    // SPLIT opened the TX slice's pan for it (#7669, #8213). Any same-pan RX
    // counts, not only the badge's partner: that one follows the active slice,
    // and clicking a slice must not change what TCI reports.
    tci->setGuiSplitPairQuery([this](int rxSliceId, int txSliceId) {
        SliceModel* rx = m_radioModel.slice(rxSliceId);
        SliceModel* tx = m_radioModel.slice(txSliceId);
        if (!rx || !tx || rx == tx || rx->isTxSlice() || !tx->isTxSlice()
            || (rx->diversity() && rx->isDiversityChild())) {
            return false;
        }
        if (!rx->panId().isEmpty() && rx->panId() == tx->panId()) {
            return true;
        }
        SliceModel* pairRx = nullptr;
        SliceModel* pairTx = nullptr;
        return splitPairForSlice(rxSliceId, pairRx, pairTx) && pairRx == rx && pairTx == tx;
    });
    // TCI RX row count follows the radio's slice capacity too (#4854 review).
    if (auto* tciApplet = m_appletPanel->tciApplet()) {
        tciApplet->setMaxDaxChannels(m_radioModel.maxSlices());
        connect(&m_radioModel, &RadioModel::infoChanged, tciApplet,
                [this, tciApplet] { tciApplet->setMaxDaxChannels(m_radioModel.maxSlices()); });
        connect(&m_radioModel, &RadioModel::connectionStateChanged, tciApplet,
                [this, tciApplet](bool) { tciApplet->setMaxDaxChannels(m_radioModel.maxSlices()); });
    }

    // TCI applet sliders → TciServer gain setters
    connect(m_appletPanel->tciApplet(), &TciApplet::tciRxGainChanged,
            tciServer(), &TciServer::setRxChannelGain);
    connect(m_appletPanel->tciApplet(), &TciApplet::tciTxGainChanged,
            tciServer(), &TciServer::setTxGain);
    connect(m_appletPanel->tciApplet(), &TciApplet::tciTxOverflowModeChanged,
            tciServer(), &TciServer::setOverflowMode);

    // TciServer level signals → TCI applet meters
    connect(tciServer(), &TciServer::rxLevel,
            m_appletPanel->tciApplet(), &TciApplet::setTciRxLevel);
    connect(tciServer(), &TciServer::txLevel,
            m_appletPanel->tciApplet(), &TciApplet::setTciTxLevel);

    // TCI `volume:N;` master-volume SET → mirror on the title bar slider
    // and route through the same applyMasterVolume() slot the slider uses
    // (audio path + persistence + broadcast back to other TCI clients).
    // See issue #1764 — no master-volume TCI hook existed before.
    connect(tciServer(), &TciServer::masterVolumeRequested,
            this, [this](int pct) {
        if (m_titleBar) m_titleBar->setMasterVolume(pct);
        applyMasterVolume(pct);
    });

    // A TCI RX-antenna set releases a KiwiSDR virtual antenna first, as the
    // RX applet, VFO and overlay menus do (flexRxAntennaSelected). Direct:
    // the clear must run before the set. Only when something is held: a peer
    // may send many sets, and the clear logs and resyncs the UI every time.
    connect(tciServer(), &TciServer::rxAntennaSetByTci,
            this, &MainWindow::clearKiwiSdrVirtualAntennaIfHeld, Qt::DirectConnection);

    // TCI CW text refused for another client's TCI PTT (#8081). TCI has no
    // reply for it, so the operator sees it here, once per run of refusals.
    connect(tciServer(), &TciServer::cwTextRefusedForTciPtt,
            this, [this](const QString& refused, const QString& holder) {
        statusBar()->showMessage(
            tr("TCI CW text from %1 was not sent: %2 holds TCI PTT.").arg(refused, holder), 6000);
    });
    connect(tciServer(), &TciServer::clientAudioRefusedForMode,
            this, [this](const QString& client, const QString& mode) {
        statusBar()->showMessage(
            tr("%1 didn't transmit: %2 sends your PC microphone, not a program's audio."
               " Use another mode, such as DIGU, for that program.").arg(client, mode), 10000);
    });

    // Wire slice state changes -> TCI broadcasts. TCI receivers are contiguous
    // indexes within our owned slice list; Flex slice ids can be non-zero when
    // another client owns lower-numbered slices.
    auto wireTciSlice = [this](SliceModel* s) {
        if (!tciServer() || !s)
            return;
        const int trx = m_radioModel.slices().indexOf(s);
        tciServer()->wireSlice(trx >= 0 ? trx : s->sliceId(), s);
    };
    connect(&m_radioModel, &RadioModel::sliceAdded, this, [wireTciSlice](SliceModel* s) {
        wireTciSlice(s);
    });
    // Wire existing slices (radio may already be connected with slices)
    for (auto* s : m_radioModel.slices())
        wireTciSlice(s);
    tciServer()->wireSpotModel();

    // Wire RX audio from PanadapterStream → TCI server for audio streaming.
    // TCI audio feeds exclusively from DAX (not pcmFrameReady) so that
    // audio_mute doesn't kill TCI audio (#1331). Stream-bound, so it goes through
    // the shared helper the post-swap rebind also calls (#4448).
    wirePanStreamTciSinks();

    // TciServer owns the typed RadioModel per-slice subscription. It resolves
    // live stable slice identities without a GUI relay or speaker-mix feed.

    // TCI client count changes no longer auto-create/remove the audio stream.
    // Control-only TCI clients (StreamDeck) don't need audio, and auto-creating
    // the stream overrode the user's explicit PC Audio toggle. TCI audio does
    // not need PC Audio either: on Flex it uses DAX channels acquired by
    // TciServer::ensureDaxForTci(), and on a host-modulating backend it arrives
    // over the seam via backendSliceAudioFrameReady — neither path consults
    // PcAudioEnabled, which gates only remote_audio_rx. (#1071, #1331)
#endif

}

// The RX-audio sinks fed by PanadapterStream::pcmFrameReady, listed once so
// buildUI() and rewirePanStreamAfterBackendSwap() bind the same set (the
// stream is rebuilt on a family swap, and a missed sink is silence).
// Not IRadioBackend::ownsRxAudio(), which differs for HL2:
//   ownsRxAudio()                "audio arrives over the seam": HL2 true, sim true, Flex false
//   backendFeedsEngineDirectly() "no relay needed":            HL2 false, sim true, Flex false
// HL2 audio reaches the engine via RadioModel::backendAudioFrameReady, so
// substituting ownsRxAudio() would silence the HL2.
bool MainWindow::backendFeedsEngineDirectly()
{
    // The demo (RFC #4288 Route A) is the one backend that BOTH vends a
    // PanadapterStream and emits its own seam audio: SimBackend::onAudioTick →
    // audioFrameReady carries the real demodulated demo audio, while the stream
    // still carries the old shim's synthetic scene. Wiring both into
    // feedAudioData() sums two independent streams at the sink — audible as
    // wobble plus distortion, and recognisably "the waterfall you can hear".
    // Backends with no PanadapterStream at all (HL2) never reach these sites.
    return dynamic_cast<SimBackend*>(m_radioModel.backend()) != nullptr;
}

void MainWindow::wirePanStreamRxAudioSinks()
{
    auto* ps = m_radioModel.panStream();
    if (!ps)
        return;   // RX-only/in-process backend (HL2/KiwiSDR): no VITA-49 stream

    // The demo (RFC #4288 Route A) is the one backend that BOTH vends a
    // PanadapterStream and emits its own seam audio: SimBackend::onAudioTick →
    // audioFrameReady carries the real demodulated demo audio, while the stream
    // still carries the old shim's synthetic scene. Wiring both into
    // feedAudioData() sums two independent streams at the sink — audible as
    // wobble plus distortion, and recognisably "the waterfall you can hear".
    // The backend's own audio wins; the stream's other RX taps below stay wired.
    // Primary RX audio → QAudioSink (skipped when the backend owns its audio).
    if (!backendFeedsEngineDirectly()) {
        connect(ps, &PanadapterStream::pcmFrameReady,
                m_audio, &AudioEngine::feedPcmFrame,
                Qt::UniqueConnection);
    }

    // The QSO recorder and CW/RTTY decoder feeds ride
    // RadioModel::rxDemodAudioReady (wireRxDemodAudioSinks()), not this stream,
    // so they work without a PanadapterStream and survive family swaps.
}

// The RX-audio taps that listen ALONGSIDE the speaker: the QSO recorder and the
// CW/RTTY decoders. Wired once, to RadioModel's normalized bus, and never
// rebound — RadioModel outlives the backend swaps that destroy a
// PanadapterStream, and it publishes whichever producer is real for the
// connected family.
//
// The gates stay live (read per block) rather than driving connect/disconnect,
// so toggling CW decode or starting RTTY never has to touch wiring — the
// property this had before and worth keeping.
void MainWindow::wireRxDemodAudioSinks()
{
    if (m_qsoRecorder) {
        connect(&m_radioModel, &RadioModel::rxDemodAudioReady,
                m_qsoRecorder, &QsoRecorder::feedRxFrame);
    }

    // A5: both RX backends consume the selected pre-monitor source. The facade
    // dispatches native PCM to DeepFist and converted mono24 to GGMorse.
    m_cwAudio = std::make_unique<DecoderAudioModel>(
        m_radioModel, DecoderAudioModel::Consumer::Cw);
    connect(m_cwAudio.get(), &DecoderAudioModel::routeStatusChanged,
            this, &MainWindow::refreshCwInputStatus);
    connect(m_cwAudio.get(), &DecoderAudioModel::nativePcmReady,
            &m_cwDecoder, &CwRxModel::feed);
    connect(m_cwAudio.get(), &DecoderAudioModel::pcmReady,
            &m_cwDecoder, &CwRxModel::feedFixed24);
    connect(m_cwAudio.get(), &DecoderAudioModel::sourceReset,
            &m_cwDecoder, &CwRxModel::reset);
    connect(m_cwAudio.get(), &DecoderAudioModel::sourceReset,
            &m_cwCallsignSpotter, &CwCallsignSpotter::clear);
    connect(m_cwAudio.get(), &DecoderAudioModel::sourceReset,
            this, &MainWindow::clearLiveCwContact);

    // Tuning indicator (#1494): its own route, so it reads with decoding off.
    m_tuningIndicator = std::make_unique<TuningIndicatorModel>(m_radioModel);
    connect(m_tuningIndicator.get(), &TuningIndicatorModel::readingChanged,
            this, &MainWindow::applyTuningIndicator);

    // RFC #5468 A5: selected receiver/DAX tap, before speaker gain/mute/mix.
    m_rttyAudio = std::make_unique<DecoderAudioModel>(
        m_radioModel, DecoderAudioModel::Consumer::Rtty);
    connect(m_rttyAudio.get(), &DecoderAudioModel::routeStatusChanged,
            this, &MainWindow::refreshRttyInputStatus);
    connect(m_rttyAudio.get(), &DecoderAudioModel::pcmReady,
            &m_rttyDecoder, &RttyRxModel::feedPcmBlock);
    connect(m_rttyAudio.get(), &DecoderAudioModel::sourceReset,
            &m_rttyDecoder, &RttyRxModel::resetInput);
}

// TX VITA-49 packets → the registered PanadapterStream socket. Flex-only (the
// socket lives on the stream); a non-Flex/RX-only backend has none. Shared by
// wireRadioModel() and the post-swap rebind.
void MainWindow::wireTxAudioAuthority()
{
    // The continuous Flex microphone contract supports VOX/met_in_rx. Host-
    // routed PCM has no such RX transport contract: stamp it at PTT admission.
    const TxCoordinator::Producer producer = m_radioModel.registerTxProducer(m_audio);
    connect(&m_radioModel, &RadioModel::localTransmitEngaged, this, [this, producer] {
        const TxCoordinator::Context context = m_radioModel.captureTxMedia(producer);
        QMetaObject::invokeMethod(m_audio, [audio = m_audio, context] {
            audio->setHostMicrophoneContext(context);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::wirePanStreamTxSink()
{
    auto* ps = m_radioModel.panStream();
    if (!ps || !m_audio)
        return;
    connect(m_audio, &AudioEngine::txPacketReady, ps,
            [ps](const QByteArray& packet, const TxCoordinator::Context& context,
                 const DaxTxAudioPermit& ownership) {
        const TxCoordinator::Dispatch dispatch = context.beginDispatch(TxCoordinator::monotonicMs());
        if (dispatch && ownership.permits()) {
            ps->sendToRadio(packet);
        }
    });
}

// TCI audio/IQ/waterfall feeds from PanadapterStream. Shared by the TCI wiring
// and the post-swap rebind. Self-guards on HAVE_WEBSOCKETS so callers need not.
void MainWindow::wirePanStreamTciSinks()
{
#ifdef HAVE_WEBSOCKETS
    if (!tciServer())
        return;
    // Spectrum rows come from the neutral pan feed, so every family with a
    // panadapter feeds TCI, Flex through its typed receive path. RadioModel
    // outlives a backend swap, which reruns this.
    connect(&m_radioModel, &RadioModel::panFeedWaterfallRowReady,
            tciServer(), &TciServer::onWaterfallRowReady, Qt::UniqueConnection);
    auto* ps = m_radioModel.panStream();
    if (!ps)
        return;
    disconnect(m_tciPcmConnection);
    m_tciPcmConnection = connect(ps, &PanadapterStream::daxPcmReady,
            tciServer(), tciServer()->daxPcmSink(), Qt::DirectConnection);
    connect(ps, &PanadapterStream::iqDataReady,
            tciServer(), &TciServer::onIqDataReady);
    // F6 (#4448): keeps TCI's channel→TRX routing cache truthful; previously
    // subscribed inside TciServer, which left it disconnected after a family swap.
    connect(ps, &PanadapterStream::daxStreamUnregistered,
            tciServer(), &TciServer::onDaxStreamUnregistered);
#endif
}

// DAX-IQ raw-packet feed from PanadapterStream. Shared by wireDaxIq() and the
// post-swap rebind.
void MainWindow::wirePanStreamDaxIqSink()
{
    auto* ps = m_radioModel.panStream();
    if (!ps || !(m_appletPanel && m_appletPanel->daxIqApplet()))
        return;
    connect(ps, &PanadapterStream::iqDataReady,
            &m_radioModel.daxIqModel(), &DaxIqModel::feedRawIqPacket);
}

void MainWindow::rewirePanStreamAfterBackendSwap()
{
    // RadioModel replaced the backend because the operator picked a radio of a
    // different family, and the backend owns the PanadapterStream. Qt already
    // removed every connection bound to the destroyed stream, so re-make exactly
    // those — and only those, through the same helpers the buildUI-time sites use,
    // so a stream-bound sink can never be present at one site and missing here.
    if (!m_radioModel.panStream())
        return;   // non-Flex backend: nothing owns these paths

    wirePanStreamRxAudioSinks();
    wirePanStreamTxSink();
    wirePanStreamTciSinks();
    wirePanStreamDaxIqSink();

    qCDebug(lcProtocol) << "MainWindow: re-bound PanadapterStream signals after backend swap";
}

void MainWindow::wireDaxIq()
{
    // DAX IQ wiring, once at construction on all platforms. Independent of the
    // DAX audio bridge (needs only PanadapterStream and the applet), so IQ
    // works without DAX audio and stopDax() cannot half-tear it down. The only
    // place IQ-side wiring happens; startDax() wires only the audio bridge.
    if (m_appletPanel && m_appletPanel->daxIqApplet() && m_radioModel.panStream()) {
        // Our IQ streams register with DaxIqModel and the stream router in
        // RadioModel::applyIqStreamDelta().
        m_radioModel.enableDaxIqRegistry();

        // Stream-bound: through the shared helper the post-swap rebind also calls
        // (#4448). The daxIqModel/applet connects below survive a swap and stay.
        wirePanStreamDaxIqSink();
        connect(&m_radioModel.daxIqModel(), &DaxIqModel::iqLevelReady,
                m_appletPanel->daxIqApplet(), &DaxIqApplet::setDaxIqLevel);
        connect(m_appletPanel->daxIqApplet(), &DaxIqApplet::iqEnableRequested,
                &m_radioModel.daxIqModel(), &DaxIqModel::createStream);
        connect(m_appletPanel->daxIqApplet(), &DaxIqApplet::iqDisableRequested,
                &m_radioModel.daxIqModel(), &DaxIqModel::removeStream);
        connect(m_appletPanel->daxIqApplet(), &DaxIqApplet::iqRateChanged,
                &m_radioModel.daxIqModel(), &DaxIqModel::setSampleRate);
    }

#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
    // DAX enable button in DaxApplet → start/stop DAX bridge
    connect(m_appletPanel->daxApplet(), &DaxApplet::daxToggled,
            this, [this](bool on) {
        if (on) {
            if (!startDax() && m_appletPanel && m_appletPanel->daxApplet())
                m_appletPanel->daxApplet()->setDaxEnabled(false);
        } else {
            stopDax();
        }
    });
#endif

}

// ── Agent automation bridge (#3646) lifecycle ────────────────────────────────
// Kept out of the MainWindow.cpp monolith. The bridge is the endpoint MCP
// clients connect to; MainWindow owns the server instance for its lifetime.

QJsonObject MainWindow::automationTargetTune(double mhz)
{
    SliceModel* slice = activeSlice();
    if (!slice) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("no slice to tune")}};
    }
    if (slice->isLocked()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("refused: slice %1 is VFO-locked").arg(slice->letter())}};
    }
    if (m_swrSweep.running) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("refused: SWR sweep is running")}};
    }

    applyTuneRequest(slice, mhz, TuneIntent::CommandedTargetCenter,
                     "automation-target-tune");
    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("targetTune"), mhz},
                       {QStringLiteral("sliceId"), slice->sliceId()},
                       {QStringLiteral("letter"), slice->letter()}};
}

QJsonObject MainWindow::automationActivateMemory(int memoryIndex,
                                                 const QString& preferredPanId)
{
    if (!m_radioModel.memories().contains(memoryIndex)) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("no memory with index %1").arg(memoryIndex)}};
    }
    if (!activateMemorySpot(memoryIndex, preferredPanId)) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("memory %1 could not be activated")
                                .arg(memoryIndex)}};
    }
    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("memory"), QStringLiteral("activate")},
                       {QStringLiteral("index"), memoryIndex},
                       {QStringLiteral("panId"), preferredPanId}};
}

bool MainWindow::startAutomationBridge(const QString& sockName)
{
    if (m_automation) {
        return true;  // already listening or waiting for the same async token read
    }

    // AETHER_AUTOMATION_SOCKET (or the caller's sockName) pins an explicit
    // endpoint; otherwise the default is PID-suffixed so two instances don't
    // steal each other's socket. Drivers find the right one via the discovery
    // file the server drops in the temp dir.
    QString name = sockName;
    if (name.isEmpty())
        name = qEnvironmentVariableIsSet("AETHER_AUTOMATION_SOCKET")
                   ? qEnvironmentVariable("AETHER_AUTOMATION_SOCKET")
                   : QStringLiteral("aethersdr-automation-%1")
                         .arg(QCoreApplication::applicationPid());

    // Provably null here: the early return above covers every live server,
    // listening or still waiting for its token.
    m_automation = std::make_unique<AutomationServer>();
    connect(m_automation.get(), &AutomationServer::agentActivityChanged,
            this, &MainWindow::agentActivityChanged);

    // dumpTree reports the status-bar message (#4864) by reading a generic
    // dynamic property — core/ must not know the QStatusBar type
    // (engine-boundary EB2).  The gui side owns the widget, and the mirror
    // lives HERE, with the rest of the bridge wiring it serves (review m13:
    // it was previously wired inside the workspace-canvas mount, which has
    // no structural link to it).  Idempotent across re-wires: the property
    // write is safe to connect once per server start.
    if (!m_statusMessageMirrorWired) {
        m_statusMessageMirrorWired = true;
        connect(statusBar(), &QStatusBar::messageChanged, this,
                [this](const QString& m) {
                    statusBar()->setProperty("currentMessage", m);
                });
        statusBar()->setProperty("currentMessage",
                                 statusBar()->currentMessage());
    }

    m_automation->setRadioModel(&radioModel());  // for the get() verb
    m_automation->setAudioEngine(audioEngine());
    m_automation->setQsoRecorder(qsoRecorder());  // for the record() verb
    m_automation->setClockModel(m_clockModel);  // for the `get clock` verb
    m_automation->setConnectionDialogHost(this);
    m_automation->setConnectionAutomation(
        findChild<AetherSDR::ConnectionPanel*>(QStringLiteral("connectionPanel")));
    m_automation->setSliceReceiveSourceHandler(
        [this](const QString& arg) { return automationSetSliceReceiveSource(arg); });
    m_automation->setModemAutomationHandler(
        [this](const QString& verb, const QString& action, const QString& value,
               const std::shared_ptr<TxController>& controller, const TxController::Input& input) {
            return automationModemCommand(verb, action, value, controller, input);
        });
    m_automation->setShortcutAutomationHandler(
        [this](const QString& id, bool allowTx, bool txCeilingArmed,
               const std::shared_ptr<TxController>& controller) {
            return fireShortcutAction(id, allowTx, txCeilingArmed, controller);
        });
    m_automation->setKeyEventAutomationHandler(
        [this](const QString& spec, bool press, bool allowTx, bool txCeilingArmed,
               const std::shared_ptr<TxController>& controller) {
            return injectKeyEventForAutomation(spec, press, allowTx, txCeilingArmed, controller);
        });
    m_automation->setSliceCenterLockHandler(
        [this](int sliceId, bool enabled) { return automationSetCenterLock(sliceId, enabled); });
    m_automation->setSliceLinkHandler(
        [this](int aId, int bId, bool on) { return automationSetSliceLink(aId, bId, on); });
    m_automation->setSliceLinkPeerQuery(
        [this](int sliceId) { return sliceLinkPeerOf(sliceId); });
    m_automation->setTuneHandler(
        [this](double mhz, int sliceId) { return automationTune(mhz, sliceId); });
    m_automation->setTargetTuneHandler(
        [this](double mhz) { return automationTargetTune(mhz); });
    m_automation->setMemoryActivateHandler(
        [this](int memoryIndex, const QString& preferredPanId) {
            return automationActivateMemory(memoryIndex, preferredPanId);
        });
    m_automation->setReceiveSyncSnapshotHandler(
        [this]() { return automationReceiveSyncSnapshot(); });
    m_automation->setNetReminderHandler([this](const QString& action, const QJsonObject& params) {
        return handleNetReminder(action, params);
    });
    m_automation->setKiwiSdrSnapshotHandler(
        [this]() { return automationKiwiSdrSnapshot(); });
    m_automation->setTxTimerSnapshotHandler(
        [this]() { return automationTxTimerSnapshot(); });
    m_automation->setSerialSnapshotHandler(
        [this]() { return automationSerialSnapshot(); });
    m_automation->setTitleBarSnapshotHandler(
        [this]() { return automationTitleBarSnapshot(); });
    m_automation->setTitleBarActionHandler(
        [this](const QString& action, const QString& target, QString* error,
               std::function<void()>* activate) {
            return automationTitleBarAction(action, target, error, activate);
        });
    m_automation->setAppletPanelSnapshotHandler(
        [this]() { return automationAppletPanelSnapshot(); });
    m_automation->setAppletPanelActionHandler(
        [this](const QString& action, const QString& value, QString* error,
               std::function<void()>* activate) {
            return automationAppletPanelAction(action, value, error, activate);
        });
    m_automation->setTciRouteSnapshotHandler([this]() {
        if (!tciServer()) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("TCI server unavailable")},
            };
        }
        return tciServer()->routingSnapshot();
    });
#ifdef HAVE_WEBSOCKETS
    m_automation->setTciMonitorProvider([this] {
        return tciServer() ? tciServer()->textMonitor() : std::shared_ptr<TciTextTrace>{};
    });
#endif
    m_automation->setLabHandler([this](const QString& action, const QString& value) {
        return antennaAnalyzerModel()->automation(action, value);
    });
    m_automation->setDeviceDiagnosticsHandler([this](const QString& diagnostic) {
        if (diagnostic != QLatin1String("ulanzi")
            && diagnostic != QLatin1String("ulanzi-start")
            && diagnostic != QLatin1String("ulanzi-stop")) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("unknown device diagnostic")},
            };
        }
        if (!m_dialBackend) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Ulanzi backend unavailable")},
            };
        }

        // AutoConnection executes inline on macOS (IOKit's main run loop),
        // and queues to ExtControllers on Linux/Windows. Refuse before posting
        // if that thread has stopped; invokeMethod alone accepts undeliverable
        // queued calls to a QObject that still belongs to a finished thread.
        const bool lifecycle = diagnostic != QLatin1String("ulanzi");
        QThread* backendThread = m_dialBackend->thread();
        bool queued = false;
        if (lifecycle) {
#if !defined(Q_OS_LINUX) && !defined(Q_OS_MACOS) && !(defined(Q_OS_WIN) && defined(HAVE_HIDAPI))
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("supported"), false},
                {QStringLiteral("error"), QStringLiteral("Ulanzi backend unavailable in this build")},
            };
#endif
            if (!backendThread || !backendThread->isRunning()) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("queued"), false},
                    {QStringLiteral("error"), QStringLiteral("Ulanzi backend thread is not running")},
                };
            }
            queued = backendThread != QThread::currentThread();
            const bool accepted = diagnostic == QLatin1String("ulanzi-start")
                ? QMetaObject::invokeMethod(m_dialBackend, &UlanziDialBackend::start,
                                            Qt::AutoConnection)
                : QMetaObject::invokeMethod(m_dialBackend, &UlanziDialBackend::stop,
                                            Qt::AutoConnection);
            if (!accepted) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("queued"), false},
                    {QStringLiteral("error"), QStringLiteral("Ulanzi lifecycle dispatch failed")},
                };
            }
        }

        const auto dialEnabled = [this] { return ulanziDialEnabled(); };

        // queued means accepted for delivery, not completed. A later thread
        // shutdown can still prevent delivery; do not report device state from
        // before an asynchronous lifecycle request as its outcome.
#ifdef Q_OS_MACOS
        QJsonObject snapshot = m_dialBackend->diagnostics();
        snapshot[QStringLiteral("operation")] = diagnostic;
        snapshot[QStringLiteral("enabled")] = dialEnabled();
        snapshot[QStringLiteral("queued")] = queued;
        return snapshot;
#else
        // No diagnostics() on the Linux/Windows backends, so a bare `devices
        // ulanzi` query is a refusal (ok:false, supported:false). A lifecycle
        // call was dispatched, so it reports ok:true without `supported`,
        // which scripts would misread as failure.
        if (diagnostic == QLatin1String("ulanzi")) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("diagnostic"), QStringLiteral("ulanzi")},
                {QStringLiteral("supported"), false},
                {QStringLiteral("error"),
                 QStringLiteral("Ulanzi HID diagnostics are currently macOS-only; "
                                "ulanzi-start and ulanzi-stop are supported here")},
            };
        }
        QJsonObject result;
        result[QStringLiteral("ok")] = true;
        result[QStringLiteral("diagnostic")] = QStringLiteral("ulanzi");
        result[QStringLiteral("operation")] = diagnostic;
        // Reporting isConnected() here would describe the state BEFORE the
        // queued request and read as a failed command, so it is left out.
        result[QStringLiteral("queued")] = queued;
        result[QStringLiteral("enabled")] = dialEnabled();
        return result;
#endif
    });

    // The access token lives in the OS secret store (QtKeychain), which reads
    // ASYNCHRONOUSLY. Defer start()/listen() into the token callback rather
    // than opening a brief tokenless window on the socket. A QPointer guards
    // against the bridge being stopped/replaced before the read lands.
    QPointer<AutomationServer> guard(m_automation.get());
    const QString startName = name;
    AutomationBridgeSettings::loadToken(this, [this, guard, startName](const QString& tok) {
        if (!guard || m_automation.get() != guard) {
            return;  // toggled off or restarted before the token arrived
        }
        // A token pushed while this read was pending (Rotate, or the dialog's
        // auto-mint on enable) is newer than whatever the keychain returns —
        // keep it, or a stale/empty read would bind the bridge with the
        // wrong token while the Network tab shows the new one. A fresh server
        // holds no token, so "empty" means nothing was pushed.
        if (guard->authToken().isEmpty()) {
            guard->setAuthToken(tok);
        }
        if (tok.isEmpty()) {
            qWarning().noquote()
                << "Automation bridge starting UNAUTHENTICATED — any same-user "
                   "process can drive the radio. Set an access token in Radio "
                   "Setup → Network, or the AETHER_MCP_TOKEN environment variable.";
        }
        if (!guard->start(startName)) {
            qWarning() << "Automation bridge failed to start (socket in use?)";
            m_automation.reset();
            // Nothing is listening, so the persisted opt-in must not survive —
            // otherwise every launch silently re-attempts the doomed start and
            // the operator is never told (#4181). The env-var force-enable is
            // not an opt-in we own; recordStartOutcome() leaves it alone then.
            const bool forced = AutomationBridgeSettings::envForced();
            AutomationBridgeSettings::recordStartOutcome(false, forced);
            // On the launch path no Radio Setup dialog exists, so the result
            // signal below can have no receiver. The status bar is the one
            // surface always present to say why the toggle is off next time
            // the operator looks; the server already logged errorString().
            if (!forced) {
                statusBar()->showMessage(
                    QStringLiteral("Agent automation bridge could not bind its "
                                   "socket (see the log) — the Radio Setup toggle "
                                   "is now off."),
                    15000);
            }
            emit automationBridgeStartResult(false);
            return;
        }
        // TX-automation gate — set AFTER start(), which reads
        // AETHER_AUTOMATION_ALLOW_TX into m_txAllowed and would otherwise
        // clobber a pre-start value. The HL2 decides its own gate from the same
        // launch answer, at construction; a live toggle of the persisted opt-in
        // moves only this gate. Accepted TX actions arm the watchdog.
        guard->setTxAllowed(AutomationBridgeSettings::launchTxAllowed());
        // Observe-only gate (#4188) — apply the persisted operator opt-in after
        // start() so the bridge comes up read-only if the box is checked. An env
        // override lets headless/CI pin the bridge observe-only regardless.
        guard->setReadOnly(
            qEnvironmentVariableIsSet("AETHER_AUTOMATION_READONLY")
            || AutomationBridgeSettings::readOnly());
        // Persist at the owner that observed the successful bind. The modeless
        // Radio Setup dialog may have closed while the token read was pending.
        // An environment-forced start must not change the operator's opt-in.
        AutomationBridgeSettings::recordStartOutcome(
            true, AutomationBridgeSettings::envForced());
        emit automationBridgeStartResult(true);
    });
    // Normally the bridge is NOT listening yet — the socket binds inside the
    // callback above, and callers wanting the outcome must watch
    // automationBridgeStartResult. On the synchronous token paths (AETHER_MCP_TOKEN,
    // legacy token, no keychain) the callback has already run, so a failed bind
    // has already reset m_automation: report that rather than a stale "initiated".
    return m_automation != nullptr;
}

void MainWindow::stopAutomationBridge()
{
    if (m_automation) {
        m_automation->stop();
        m_automation.reset();
    }
}

void MainWindow::setAutomationBridgeToken(const QString& token)
{
    // Persist to the OS secret store (survives restart; read by
    // startAutomationBridge). No plaintext copy in the settings file.
    AutomationBridgeSettings::saveToken(token);
    // Push live so a rotate takes effect immediately on the running bridge —
    // any client still using the old token is locked out on its next request.
    if (m_automation)
        m_automation->setAuthToken(token);
}

void MainWindow::setAutomationTxAllowed(bool allowed)
{
    if (allowed && qEnvironmentVariableIsSet("AETHER_AUTOMATION_NO_TX")) {
        qWarning().noquote()
            << "Ignoring TX-automation enable while AETHER_AUTOMATION_NO_TX pins it off";
        return;
    }
    // Persist the operator opt-in (nested config) so it survives restart.
    AutomationBridgeSettings::setTxAllowed(allowed);
    // Push live so toggling takes effect on a running bridge immediately —
    // disabling force-unkeys the radio; enabling arms the TX watchdog.
    if (m_automation)
        m_automation->setTxAllowed(allowed);
}

void MainWindow::setAutomationReadOnly(bool readOnly)
{
    // Persist the operator opt-in (nested config) so it survives restart.
    AutomationBridgeSettings::setReadOnly(readOnly);
    // Push live so toggling observe-only takes effect on a running bridge
    // immediately — no restart needed to arm or lift the gate.
    if (m_automation)
        m_automation->setReadOnly(readOnly);
}

void MainWindow::applyTxAudioCapabilities(bool connected, const RadioCapabilities& caps)
{
    const bool pcAudioRequired = caps.takesTxAudioOverSeam
        && caps.canTransmit && caps.hostModulates;
    auto& settings = AppSettings::instance();
    const bool savedPcAudio = settings.value("PcAudioEnabled", "True").toString() == "True";
    const bool pcAudioEnabled = pcAudioRequired || savedPcAudio;
    if (m_titleBar) {
        m_titleBar->setPcAudioLocked(connected && pcAudioRequired);
    }
    if (connected && pcAudioRequired && !savedPcAudio) {
        settings.setValue("PcAudioEnabled", "True");
        settings.save();
        if (m_appletPanel && m_appletPanel->clientChainApplet()) {
            m_appletPanel->clientChainApplet()->setRxPcAudioEnabled(true);
        }
        syncTitleBarOutput();
    }
    updateTxAudioPathNotice();
    // Evaluate stream state on the audio thread, after any preceding update.
    // Repeated capabilities must not enqueue duplicate capture starts.
    AudioEngine* audio = m_audio;
    const QHostAddress address = m_radioModel.radioAddress();
    if (!m_microphoneTxProducer.valid()) {
        m_microphoneTxProducer = m_radioModel.registerTxProducer(audio, true);
    }
    const TxCoordinator::Context microphone = connected
        ? m_radioModel.captureTxMedia(m_microphoneTxProducer) : TxCoordinator::Context{};
    QMetaObject::invokeMethod(audio, [audio, connected, caps, pcAudioEnabled, address, microphone] {
        audio->setMicrophoneContext(microphone);
        audio->applyBackendAudioCapabilities(connected, caps, pcAudioEnabled, address);
    });
    if (connected) {
        // Observation only: never restore a client setting into DATA OFF MOD.
        m_radioModel.notePcAudioEnabled(pcAudioEnabled);
    }
    // A radio with no command plane has no headphone output: dim the title
    // bar's headphone pair with its reason (MixerControlAvailability.h).
    // Availability only -- neither edge writes the slider or the mute.
    if (m_titleBar) {
        m_titleBar->setHeadphoneAvailable(
            headphoneControlsAvailable(connected, m_radioModel.hasCommandPlane()));
    }
}

// One notice per connect session, latch reset on the connect edge (#5263).
// Capability gates refuse before sendCmd, so commandDropped never fires; gates
// call this so a refusal reads like a drop. The latch is shared with the
// commandDropped path: a gate refusal consumes the notice for a later real
// drop in the same session too.
void MainWindow::showUnsupportedControlNotice(const QString& message)
{
    if (m_commandDroppedNoticeShown)
        return;
    m_commandDroppedNoticeShown = true;
    const QString notice = message.isEmpty()
        ? tr("This radio doesn't support that control — nothing was sent to "
             "the radio. Further unsupported controls are logged.")
        : message;
    statusBar()->showMessage(notice, 8000);
}


// ONE SPAN CONTROL WHEN THERE IS ONE SPAN (#5750).
//
// Re-derived from scratch on every call rather than patched per event: the
// answer depends on the connected radio's declaration, the set of panes, and
// which slice transmits, and each of those changes on a different signal
// (connect/disconnect, panAdded/panRemoved/panRekeyed, txSliceChanged,
// panIdChanged, sliceRemoved). One idempotent function that every one of them
// calls cannot drift the way per-event deltas can.
//
// Disconnected reads as NOT radio-wide, so a disconnect restores every pane's
// pair live with no tooltip (permissive fallback when a capability gate lets go).
//
// Not ControlAvailabilityRegistry: its predicate sees (connected, caps) and
// re-applies on capabilitiesChanged only, while which pane stays live also
// moves with the TX slice and the pane set, with no capability change. The
// dim-with-a-reason shape is the one the registry applies, done here.
void MainWindow::syncPanSpanControlPlacement()
{
    if (!m_panStack) {
        return;
    }
    const RadioCapabilities caps = m_radioModel.backendCapabilities();
    const bool radioWide = m_radioModel.isConnected()
        && caps.panSpanModel.has_value()
        && caps.panSpanModel->radioWide;
    const bool displayDeclared = caps.panDisplayControl.has_value();
    const bool spanDeclared = displayDeclared && caps.panDisplayControl->declaresSpan();
    const SliceModel* tx = m_radioModel.txSlice();
    const QString txPanId = tx ? tx->panId() : QString();
    // Docked panes in the order the layout shows them, then floating or
    // canvas-lent ones: the fallback owner is a pane in this window whenever
    // one exists. panIds() alone is pan-id order, not screen order.
    const QStringList panIds = panIdsInSpanFallbackOrder(
        m_panStack->dockedPanIdsInLayoutOrder(), m_panStack->panIds());
    for (const QString& panId : panIds) {
        SpectrumWidget* sw = m_panStack->spectrum(panId);
        if (!sw) {
            continue;
        }
        sw->setSpanControlPlacement(
            spanControlLiveOnPan(radioWide, panIds, txPanId, panId), radioWide,
            spanFixedOnPan(m_radioModel.isConnected(), displayDeclared, spanDeclared,
                           kiwiSdrPanDisplaysKiwi(panId)));
    }
}

bool MainWindow::panSpanFixedByBackend() const
{
    const auto display = m_radioModel.backendCapabilities().panDisplayControl;
    return spanFixedOnPan(m_radioModel.isConnected(), display.has_value(),
                          display && display->declaresSpan(), false);
}

// Color the version row by how current the firmware is, and make it a link to
// the release notes when it is not.
//
// Runs from refreshRadioIdentityLabels(), the single owner of this stack, so
// it repaints on exactly the edges the text does: connect, the late-arriving
// infoChanged, a capabilities update, and disconnect. It reads the LABEL's
// text rather than the model's, which is what makes disconnect correct for
// free: the label is cleared first, an empty string parses to nothing, and the
// verdict falls back to Unknown instead of stranding the last radio's color
// on a blank row.
//
// Bold is applied through the stylesheet rather than QFont so the width
// recalculation that follows sees the wider text; setting it after
// updateStatusBarMinimumWidth() would clip the row on a narrow window.
//
// The verdict comes entirely from the backend's declared FirmwareUpdateSource,
// with no test of which family it is (see FirmwareCurrency.h). A radio whose
// backend declares no source, and any station whose backend could not find out
// what is published, keep the plain secondary color of the model row above.
void MainWindow::applyFirmwareCurrencyToVersionLabel()
{
    using AetherSDR::FirmwareCurrency::Status;

    // Two things have to be true before a verdict exists: the backend must have
    // declared that its firmware versions are published somewhere, and it must
    // have found out what the newest one is. Either missing leaves Unknown.
    const auto& source = m_radioModel.backendCapabilities().firmwareUpdateSource;
    m_radioFirmwareCurrency =
        source.has_value()
            ? AetherSDR::FirmwareCurrency::evaluate(source->publishedReleases,
                                                    m_radioVersionLabel->text())
            : Status::Unknown;

    QString color = QStringLiteral("{{color.text.secondary}}");
    bool bold = false;
    switch (m_radioFirmwareCurrency) {
    case Status::Current:
        color = QStringLiteral("{{color.accent.success}}");
        break;
    case Status::Outdated:
        color = QStringLiteral("{{color.accent.warning}}");
        bold = true;
        break;
    case Status::Unknown:
        // Deliberately identical to the model row directly above it: no verdict
        // must look like no opinion, not like a third verdict of its own.
        break;
    }

    applyStatusBarCompactLabelStyle(m_radioVersionLabel, color, bold);
    const QString verdict = AetherSDR::FirmwareCurrency::tooltip(m_radioFirmwareCurrency);
    m_radioVersionLabel->setToolTip(verdict);
    // The verdict must not live only in color and a hover: a screen reader
    // would otherwise hear "4.2.18.41174" and nothing about it being behind
    // (#4896). Same string as the tooltip, on the accessible channel.
    m_radioVersionLabel->setAccessibleDescription(verdict);
    // Reachable by keyboard only while it actually does something. StatusIndicator
    // gives the row TabFocus when attached; a row that kept it in every state
    // would add a dead tab stop to the status bar.
    m_radioVersionLabel->setFocusPolicy(m_radioFirmwareCurrency == Status::Outdated
                                            ? Qt::TabFocus
                                            : Qt::NoFocus);
    m_radioVersionLabel->setCursor(m_radioFirmwareCurrency == Status::Outdated
                                       ? Qt::PointingHandCursor
                                       : Qt::ArrowCursor);
}

// The version row's action (click, Return/Enter, or the accessible Press):
// open the Updates window at the radio's firmware, but ONLY while it shows an
// out-of-date version, which is the state the tooltip invites a click in.
// Otherwise it does nothing.
void MainWindow::openFirmwareUpdate()
{
    if (m_radioFirmwareCurrency != AetherSDR::FirmwareCurrency::Status::Outdated)
        return;
    showUpdatesWindow(false);
    if (m_updatesWindow)
        m_updatesWindow->showFirmware();
}

void MainWindow::createPansSequentially(const QString& layoutId, int total,
    std::shared_ptr<QStringList> panIds, int created)
{
    const quint64 generation = m_panLayoutRequestGeneration;
    const AetherSDR::RadioControlSession session = m_radioModel.controlSession();
    const auto current = [this, generation, session] {
        return !m_shuttingDown && m_panStack && generation == m_panLayoutRequestGeneration
            && m_radioModel.controlSessionCurrent(session);
    };
    if (!current()) { return; }
    if (created >= total) {
        QTimer::singleShot(800, this, [this, current, layoutId] {
            if (!current()) { return; }
            for (PanadapterApplet* applet : m_panStack->allApplets()) {
                if (AetherSDR::PanadapterModel* pan = m_radioModel.panadapter(applet->panId())) {
                    applet->spectrumWidget()->setDbmRange(pan->minDbm(), pan->maxDbm());
                    applet->spectrumWidget()->observeFrequencyRange(pan->centerMhz(), pan->bandwidthMhz());
                }
            }
            if (!m_workspaceController || !m_workspaceController->isEnabled()) {
                m_panStack->rearrangeLayout(layoutId);
            }
            startCanvasPanLayoutSettle(layoutId, panCountForLayoutId(layoutId));
            m_panApplet = m_panStack->activeApplet();
        });
        return;
    }
    const AetherSDR::ReceiveDispatch dispatched = m_radioModel.requestPanCreation(this,
        [this, current, panIds, layoutId, total, created]
        (const AetherSDR::RadioControlReply& reply, AetherSDR::PanadapterModel* pan) {
            if (!current()) { return; }
            if (reply.kind != AetherSDR::RadioControlReply::Kind::Accepted || !pan) {
                if (reply.kind != AetherSDR::RadioControlReply::Kind::Cancelled) {
                    showPanadapterSliceCapacityMessage();
                }
                return;
            }
            panIds->append(pan->panId());
            QTimer::singleShot(200, this, [this, current, panIds, layoutId, total, created] {
                if (current()) { createPansSequentially(layoutId, total, panIds, created + 1); }
            });
        }, false);
    if (dispatched == AetherSDR::ReceiveDispatch::Unsupported && current()) {
        showPanadapterSliceCapacityMessage();
    }
}

} // namespace AetherSDR
