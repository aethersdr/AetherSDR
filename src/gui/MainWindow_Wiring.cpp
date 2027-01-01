#include <QFile>
#include <QPushButton>
#include <QLayout>
#include <QMessageBox>
#include <QFileInfo>
#include <QDir>
// MainWindow_Wiring.cpp — wiring for dynamically created radio-facing objects:
// wirePanadapter() (~70 connects per pan), wireVfoWidget(),
// wireAetherDspWidget(), onSliceAdded()/onSliceRemoved(), and
// panFollowVfo()/revealFrequencyIfNeeded().

#include "MainWindow.h"
#ifdef AETHER_ENABLE_RADE_V2
#include "core/RadeV2Controller.h"
#endif
#include "models/CquamModel.h"
#include "core/ThemeManager.h"
#include "ControlAvailabilityRegistry.h"
#include "HGauge.h"
#include "Kpa500IndicatorState.h"
#include "StatusIndicator.h"
#include "StatusBarMessageOverlay.h"
#include "models/CwDecodeSettings.h"
#include "models/ModeVocabulary.h"
#include "PeripheralAuthStore.h"
#include "core/backends/AutoRfGainControl.h"
#include "core/ClientDisplaySettings.h"
#include "core/DbmRangePlausibility.h"
#include "core/backends/NoiseFloorAutoAdjustGate.h"
#include "core/backends/SquelchLevelScale.h"
#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QStatusBar>

#include "AetherDspWidget.h"
#include "VoiceModeGate.h"   // isCwMode() — one CW-mode list, not thirteen
#include "BandRecallSliceSelectionPolicy.h"
#include "models/BandPlanManager.h"
#include "DisplayStatusGate.h"       // #4261 adaptive-throttle echo gate
#include "Ax25HfPacketDecodeDialog.h"
#include "AccessoryPanelWidgets.h"   // kRelayMeterFreshnessMs
#include "AppletPanel.h"
#include "DbmRangeTransition.h"
#include "PanDbmRangeGuard.h"
#include "MainWindowHelpers.h"
#include "OwnedSingleShotTimer.h"
#include "PanCloseCenterLock.h"
#include "PanRecenterPolicy.h"
#include "PanViewLockPolicy.h"
#include "SplitEntryPolicy.h"
#include "ViewLockSettings.h"
#include "WaterfallScrollback.h"
#include "PanadapterApplet.h"
#include "ReceiveCaptureAction.h"
#include "PanadapterMessageOverlay.h"
#include "PanadapterStack.h"
#include "RadioMessagePresenter.h"
#include "RadioSetupDialog.h"
#include "GpsLocationDialog.h"
#include "SatelliteApplet.h"
#include "core/aprs/AprsPacket.h"
#include "RxApplet.h"
#include "ModeFilterPresets.h"
#include "DisplaySquelchRouting.h"
#include "WfmApplet.h"
#include "PureSignalApplet.h"
#include "TxProcApplet.h"
#include "BandApplet.h"
#include "AmpApplet.h"
#include "containers/ContainerTitleBar.h"
#include "TitleBar.h"
#include "PowerGeniusSetupDialog.h"
#include "AcomApplet.h"
#include "SpeApplet.h"
#include "VkampApplet.h"
#include "PassiveAmpApplet.h"
#include "PassiveAmpMeterRouting.h"
#include "Kpa1500Applet.h"
#include "RfkitApplet.h"
#include "OmPowerApplet.h"
#include "core/OmPowerCatProtocol.h"
#ifdef HAVE_SERIALPORT
#include <QSerialPort>
#endif
#include "LpMeterApplet.h"
#include "LpMeterSettingsDialog.h"
#include "Lp500MeterApplet.h"
#include "Kpa500Applet.h"
#include "Kat500Applet.h"
#include "Kxpa100Applet.h"
#include "models/Kxpa100RadioAssociation.h"
#include "AtuPreTuneDialog.h"
#include "models/Kat500TxController.h"
#include "models/TgxlTxController.h"
#include "core/TxKeyingMarker.h"
#include <QPushButton>
#include "HealthApplet.h"
#include "ImageFileDialog.h"
#include "MeterApplet.h"
#include "ProfileSwitcherApplet.h"
#include "SMeterWidget.h"
#include "TunerApplet.h"
#include "TunerGeniusSetupDialog.h"
#include "TxApplet.h"
#include "core/PeripheralSettings.h"
#include "models/MicrohamTrioRadioLink.h"
#include "core/SpeConnection.h"
#include "core/SpeLegacyProtocol.h"
#include "core/SpeProtocol.h"
#include "core/PeripheralEndpointFallback.h"
#include "core/KiwiSdrManager.h"
#include "core/KiwiSdrProtocol.h"
#include "SliceLabel.h"
#include "PanSliceTitle.h"
#include "SpectrumOverlayMenu.h"
#include "SpectrumWidget.h"
#include "core/AdaptiveFilterEngine.h"
#include "VfoWidget.h"
#include "TuningIndicatorBar.h"
#include "core/BandStackSettings.h"
#include "core/AppSettings.h"
#include "core/NnrSettings.h"
#include "core/SpotCommandPolicy.h"
#include "core/WaterfallRate.h"
#include "core/SpotModeResolver.h"
#include "core/LogManager.h"
#include "core/ThemeManager.h"
#include "models/ProfileLoadPolicy.h"
#include "models/RadioModel.h"
#include "models/SliceLinkPolicy.h"
#include "models/SliceModel.h"
#include "models/Nr2SettingsModel.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QPointer>
#include <QSet>

#include <optional>
#include <QStringList>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <cmath>
#include <utility>

namespace AetherSDR {

void MainWindow::wireStatusBarMessages()
{
    m_radioMessagePresenter = new RadioMessagePresenter(this);
    auto* messageOverlay = new StatusBarMessageOverlay(statusBar(), m_panStack);
    connect(this, &MainWindow::agentActivityChanged,
            messageOverlay, &StatusBarMessageOverlay::setAgentActivity);
    ThemeManager::instance().applyStyleSheet(
        messageOverlay,
        QStringLiteral("QLabel#statusBarMessageOverlay { color: {{color.text.secondary}};"
                       " qproperty-activityDotColor: {{color.canon.cyan}}; background: {{color.background.1}}; font-size: 12px;"
                       " border: 1px solid {{color.background.2}}; border-radius: 4px; }"));
    connect(&m_radioModel.transmitModel(), &TransmitModel::atuTuneFailed,
            messageOverlay, [messageOverlay](ATUStatus, const QString& detail) {
                messageOverlay->showFaultMessage(
                    MainWindow::tr("ATU Tune Failed - %1").arg(detail), 5000);
            });
    // The transmit time-out's warning (RFC #7021): the model raises the
    // panadapter notice; this is its short audible cue on this computer.
    connect(&m_radioModel, &RadioModel::txTimeoutWarning, this, [](int) {
        QApplication::beep();
    });
}


namespace {

// Pan-Follows-VFO edge margins, as a fraction of the visible span. Because
// frequency now maps linearly across contentWidth() (#3482), these are a
// constant fraction of the panadapter *width* in pixels at every zoom — trigger
// is the gap between the VFO flag's outer edge and the pan edge at which the pan
// starts to scroll; settle is where the flag lands after it does. settle >
// trigger by ~1.5% supplies the hysteresis that stops a held arrow-key tune from
// re-firing every step. Tightened from 0.05/0.06 so the signal can tune much
// closer to the edge before the pan shifts (#3482 follow-up); the flag flips
// inward at the content edge so it never clips the tape at this margin.
constexpr double kIncrementalTriggerEdgeMarginFrac = 0.02;
constexpr double kIncrementalSettleEdgeMarginFrac = 0.035;
constexpr double kRevealComfortEdgeMarginFrac = 0.18;
constexpr double kSpectrumClickEdgeMarginFrac = 0.05;

constexpr double kMemoryRevealTargetToleranceMhz = 0.000001;
constexpr int kPanDimensionDecoderFallbackMs = 650;
constexpr int kKiwiGestureViewUpdateMs = 100;
constexpr qint64 kProfileLoadDimensionSettleMs = kPanDimensionDecoderFallbackMs + 100;
constexpr qint64 kCenterLockTuneEchoHoldMs = 550;
constexpr auto kCenterLockSettingsKey = "CenterLock";
constexpr int kCenterLockSettingsVersion = 1;

int currentAutoSqlMarginDb()
{
    return std::clamp(
        AppSettings::instance().value("AutoSqlMarginDb", "10").toInt(), 5, 20);
}

int kiwiSdrSquelchMarginDbForSliceLevel(const SliceModel* slice, int level)
{
    if (slice && slice->externalReceiveAutoSquelchOn()) {
        return currentAutoSqlMarginDb();
    }
    return KiwiSdrProtocol::squelchSliderLevelToMarginDb(level);
}

bool memoryRevealTargetMatches(double actualMhz, double targetMhz)
{
    return targetMhz <= 0.0
        || std::abs(actualMhz - targetMhz) <= kMemoryRevealTargetToleranceMhz;
}

SliceModel* kiwiAssignedSliceForPan(const RadioModel& radioModel,
                                    const KiwiSdrManager* manager,
                                    const QString& panId)
{
    if (!manager || panId.isEmpty()) {
        return nullptr;
    }

    QVector<SliceModel*> candidates;
    for (SliceModel* slice : radioModel.slices()) {
        if (!slice || slice->panId() != panId
            || !radioModel.sliceMayBelongToUs(slice->sliceId())
            || manager->assignedProfileForSlice(slice->sliceId()).isEmpty()) {
            continue;
        }
        if (slice->isDiversityParent()) {
            return slice;
        }
        candidates.append(slice);
    }
    if (candidates.isEmpty()) {
        return nullptr;
    }
    for (SliceModel* slice : candidates) {
        if (!slice->diversity()) {
            return slice;
        }
    }
    return candidates.first();
}

// Pan-follow tuning internals — moved with their only callers from
// MainWindow.cpp's anonymous namespace (#3351 Phase 1d).
constexpr int kPanFollowAnimationDurationMs = 110;

double quantizeIncrementalFollowDelta(double overshootMhz, double stepMhz)
{
    if (overshootMhz <= 0.0)
        return 0.0;
    if (stepMhz <= 0.0)
        return overshootMhz;
    return std::ceil((overshootMhz - 1e-12) / stepMhz) * stepMhz;
}

} // namespace

void MainWindow::showGpsLocationDialog()
{
    if (!m_gpsLocationDialog) {
        auto* dlg = new GpsLocationDialog(&m_radioModel, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        m_gpsLocationDialog = dlg;
    }
    m_gpsLocationDialog->show();
    m_gpsLocationDialog->raise();
    m_gpsLocationDialog->activateWindow();
}

// The SAT applet works from the radio's own position while it has a fix,
// and from the position typed into it otherwise (RFC #8282). Runs once at
// construction.
void MainWindow::wireSatellitePosition()
{
    const auto update = [this] {
        if (!m_appletPanel || !m_appletPanel->satelliteApplet()) {
            return;
        }
        double lat = 0.0;
        double lon = 0.0;
        const bool fix = m_radioModel.isConnected()
            && m_radioModel.backendCapabilities().hasGpsLocation
            && m_radioModel.gpsPositionValid()
            && aprs::parseGpsCoordinate(m_radioModel.gpsLat(), lat)
            && aprs::parseGpsCoordinate(m_radioModel.gpsLon(), lon);
        m_appletPanel->satelliteApplet()->setRadioPosition(fix, lat, lon);
    };
    connect(&m_radioModel, &RadioModel::gpsStatusChanged, this, update);
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, update);
}

void MainWindow::noteBandRecallForPan(const QString& panId)
{
    if (panId.isEmpty()) {
        return;
    }

    // A FLEX band recall persists each slice's current audio_mute into the
    // outgoing band slot (SliceModel.h). A Monitor TX hold's temporary mute is
    // not the operator's, so unwind it before the command goes out. (#2242)
    endSplitMonitorForPan(panId);

    // Flex band persistence destroys and rebuilds this pan's slices. Snapshot
    // the locked receiver and our pre-recall topology before sending the band
    // command. Restoration is deferred until the full grace window elapses so
    // slice status arrival order can never choose the receiver.
    m_kiwiRebind.noteBandRecall(panId);
    // Open the radio-driven-selection window on the same edge. It is armed
    // here and rolled back by panBandDispatchFailed, so unlike the markers
    // around it, it never opens for a band write that never reached the wire.
    m_bandRecallSelection.arm(panId, QDateTime::currentMSecsSinceEpoch());
    // Stamp this recall so the grace timer below only clears the Kiwi marker if
    // it is still the latest recall for this pan. Without it, an overlapping
    // recall (band button + memory spot / tune, now all routed here) would have
    // the first timer clear the marker mid-rebuild of the second — the Kiwi
    // half would lose the generation-safety the Center Lock half already has.
    const quint64 bandRecallGeneration = ++m_bandRecallGeneration;
    m_bandRecallGenerationByPan.insert(panId, bandRecallGeneration);
    const int lockedSliceId = centerLockSliceForPan(panId);
    SliceModel* lockedSlice = m_radioModel.slice(lockedSliceId);
    if (lockedSlice
        && (lockedSlice->panId() != panId
            || !m_radioModel.sliceMayBelongToUs(lockedSliceId))) {
        lockedSlice = nullptr;
    }

    int ownedSliceCount = 0;
    for (SliceModel* slice : m_radioModel.slices()) {
        if (slice && slice->panId() == panId
            && m_radioModel.sliceMayBelongToUs(slice->sliceId())) {
            ++ownedSliceCount;
        }
    }

    // The recalled slice's removal clears the live lock (and its session-only
    // mark) before the grace timer runs, so carry the mark across the rebuild.
    const bool centerLockSessionOnly = m_centerLockSessionOnlyPans.contains(panId);
    const quint64 centerLockGeneration = m_centerLockRebind.noteBandRecall(
        panId,
        lockedSlice ? lockedSlice->sliceId() : -1,
        lockedSlice ? lockedSlice->letter() : QString(),
        ownedSliceCount);
    QTimer::singleShot(kBandRecallRecreateGraceMs, this,
                       [this, panId, centerLockGeneration, bandRecallGeneration,
                        centerLockSessionOnly]() {
        // Only the latest recall for this pan clears the Kiwi band-recall
        // marker; a superseding recall now owns the window, so an older timer
        // must not clear it out from under the in-flight rebuild.
        if (m_bandRecallGenerationByPan.value(panId) == bandRecallGeneration) {
            m_kiwiRebind.clearBandRecall(panId);
            m_bandRecallGenerationByPan.remove(panId);
        }
        if (centerLockGeneration == 0) {
            return;
        }

        QVector<CenterLockRebindTracker::SliceIdentity> sliceIdentities;
        for (SliceModel* slice : m_radioModel.slices()) {
            if (!slice) {
                continue;
            }
            sliceIdentities.append({
                slice->panId(),
                slice->sliceId(),
                slice->letter(),
                m_radioModel.sliceMayBelongToUs(slice->sliceId()),
            });
        }

        const CenterLockRebindTracker::Resolution resolution =
            m_centerLockRebind.resolveAfterGrace(
                panId, centerLockGeneration, sliceIdentities);
        if (resolution.kind
            == CenterLockRebindTracker::Resolution::Kind::NoAction) {
            return;
        }

        if (resolution.kind
            == CenterLockRebindTracker::Resolution::Kind::Restore) {
            SliceModel* replacement = m_radioModel.slice(resolution.sliceId);
            if (replacement && replacement->panId() == panId
                && m_radioModel.sliceMayBelongToUs(replacement->sliceId())) {
                // persist=true self-persists and cancels any pending recall (a
                // no-op here — resolveAfterGrace already consumed it). A lock a
                // TCI client set is restored live only and stays session-only.
                setCenterLockForPan(panId, replacement->sliceId(), true,
                                    !centerLockSessionOnly);
                if (centerLockActiveForSlice(replacement)) {
                    if (centerLockSessionOnly) {
                        m_centerLockSessionOnlyPans.insert(panId);
                    }
                    return;
                }
            }
            // Identified a slice but couldn't re-lock it: fall through and
            // report it as missing (not ambiguous — the tracker WAS sure).
        }

        clearCenterLockForPan(panId, !centerLockSessionOnly);
        showCenterLockReleaseNotification(
            panId,
            resolution.kind
                    == CenterLockRebindTracker::Resolution::Kind::ReleaseAmbiguous
                ? tr("The band change restored a different slice layout, so "
                     "the locked slice could not be identified safely.")
                : tr("The band change did not restore the locked slice."));
    });
}

void MainWindow::selectSliceFromRadioState(
    SliceModel* slice,
    RadioSliceSelectionSource source)
{
    if (!slice) {
        return;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool bandRecallInFlight =
        m_bandRecallSelection.isActive(slice->panId(), nowMs);
    const RadioSliceSelectionDecision decision =
        radioSliceSelectionDecision(bandRecallInFlight, source);

    if (bandRecallInFlight) {
        // A transient activation IS the radio still rebuilding this pan: hold
        // the window open past it (bounded), so a rebuild slower than the base
        // grace period can't land its last old-band activation just outside.
        m_bandRecallSelection.refresh(slice->panId(), nowMs);
        qCDebug(lcProtocol).noquote()
            << "MainWindow: band recall suppressing slice reveal"
            << "pan=" << slice->panId()
            << "slice=" << slice->sliceId()
            << "source=" << radioSliceSelectionSourceName(source);
    }

    const bool wasUpdatingFromModel = m_updatingFromModel;
    m_updatingFromModel =
        wasUpdatingFromModel || decision.suppressActiveCommand;
    setActiveSliceInternal(slice->sliceId(), decision.revealOffscreen);
    m_updatingFromModel = wasUpdatingFromModel;
}

void MainWindow::showCenterLockReleaseNotification(const QString& panId,
                                                    const QString& detail)
{
    if (!m_panStack) {
        return;
    }
    SpectrumWidget* sw = m_panStack->spectrum(panId);
    if (!sw) {
        return;
    }

    PanadapterOverlayMessage message;
    message.id = QStringLiteral("center-lock.band-recall-release");
    message.title = tr("Center Lock released");
    message.detail = detail;
    message.timeoutMs = 5000;
    message.dismissible = true;
    message.tone = PanadapterOverlayMessageTone::Warning;
    sw->upsertOverlayMessage(std::move(message));
}

int MainWindow::centerLockSliceForPan(const QString& panId) const
{
    return m_centerLockSliceByPan.value(panId, -1);
}

bool MainWindow::centerLockActiveForSlice(const SliceModel* slice) const
{
    return slice
        && !slice->panId().isEmpty()
        && centerLockSliceForPan(slice->panId()) == slice->sliceId();
}

QString MainWindow::centerLockRadioKey() const
{
    // Persistence identity (#3854 review): radio serial ALONE is shared by
    // every client instance on this machine (a real MultiFlex configuration),
    // so one instance's saved lock intent would engage in another instance —
    // slice letters are per-client — and either instance's unlock would
    // clobber the other's saved intent (the save rewrites the whole blob).
    // Scope the key by this client's station identity (StationName setting,
    // hostname fallback — the same identity we register with `client
    // station`). The blob treats keys as opaque, so no format migration.
    const QString serial = m_radioModel.serial().trimmed();
    if (serial.isEmpty()) {
        return QString();
    }
    return serial + QLatin1Char('/') + m_radioModel.ourStationName().trimmed();
}

void MainWindow::loadCenterLockSettings()
{
    m_centerLockSliceLetterByRadioPanIndex.clear();

    const QString raw = AppSettings::instance()
        .value(kCenterLockSettingsKey, QString()).toString().trimmed();
    if (raw.isEmpty()) {
        return;
    }

    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(raw.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        qCWarning(lcGui).noquote()
            << "MainWindow: ignoring invalid CenterLock settings:"
            << error.errorString();
        return;
    }

    const QJsonObject root = document.object();
    if (root.value(QStringLiteral("version")).toInt() != kCenterLockSettingsVersion) {
        qCWarning(lcGui) << "MainWindow: ignoring unsupported CenterLock settings version";
        return;
    }

    const QJsonObject radios = root.value(QStringLiteral("radios")).toObject();
    for (auto radioIt = radios.constBegin(); radioIt != radios.constEnd(); ++radioIt) {
        const QString serial = radioIt.key().trimmed();
        if (serial.isEmpty() || !radioIt.value().isObject()) {
            continue;
        }

        QHash<int, QString> targets;
        const QJsonObject panSlots = radioIt.value().toObject();
        for (auto slotIt = panSlots.constBegin(); slotIt != panSlots.constEnd(); ++slotIt) {
            bool indexOk = false;
            const int panIndex = slotIt.key().toInt(&indexOk);
            const QString sliceLetter = slotIt.value().toString().trimmed().toUpper();
            if (indexOk && panIndex >= 0 && !sliceLetter.isEmpty()) {
                targets.insert(panIndex, sliceLetter);
            }
        }
        if (!targets.isEmpty()) {
            m_centerLockSliceLetterByRadioPanIndex.insert(serial, targets);
        }
    }
}

void MainWindow::saveCenterLockSettings() const
{
    QJsonObject radios;
    QStringList serials = m_centerLockSliceLetterByRadioPanIndex.keys();
    std::sort(serials.begin(), serials.end());
    for (const QString& serial : serials) {
        const QHash<int, QString>& targets =
            m_centerLockSliceLetterByRadioPanIndex.value(serial);
        QList<int> panIndices = targets.keys();
        std::sort(panIndices.begin(), panIndices.end());

        QJsonObject panSlots;
        for (int panIndex : panIndices) {
            const QString sliceLetter = targets.value(panIndex).trimmed().toUpper();
            if (!sliceLetter.isEmpty()) {
                panSlots.insert(QString::number(panIndex), sliceLetter);
            }
        }
        if (!panSlots.isEmpty()) {
            radios.insert(serial, panSlots);
        }
    }

    auto& settings = AppSettings::instance();
    if (radios.isEmpty()) {
        settings.remove(kCenterLockSettingsKey);
    } else {
        QJsonObject root;
        root.insert(QStringLiteral("version"), kCenterLockSettingsVersion);
        root.insert(QStringLiteral("radios"), radios);
        settings.setValue(
            kCenterLockSettingsKey,
            QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
    }
    settings.save();
}

void MainWindow::persistCenterLockForSlice(const SliceModel* slice)
{
    if (!slice || slice->panId().isEmpty() || !m_panStack
        || m_centerLockSessionOnlyPans.contains(slice->panId())) {
        return;
    }

    const QString radioKey = centerLockRadioKey();
    SpectrumWidget* sw = m_panStack->spectrum(slice->panId());
    const QString sliceLetter = slice->letter().trimmed().toUpper();
    if (radioKey.isEmpty() || !sw || sliceLetter.isEmpty()) {
        return;
    }

    m_centerLockSliceLetterByRadioPanIndex[radioKey].insert(sw->panIndex(), sliceLetter);
    saveCenterLockSettings();
}

void MainWindow::restoreCenterLockForPan(const QString& panId)
{
    if (panId.isEmpty() || !m_panStack) {
        return;
    }

    // A band recall owns restoration until its bounded rebuild window ends.
    // Falling through to the ordinary persisted-letter path on each add would
    // let slice arrival order transfer Center Lock to the wrong receiver.
    if (m_centerLockRebind.hasPending(panId)) {
        return;
    }

    const QString radioKey = centerLockRadioKey();
    SpectrumWidget* sw = m_panStack->spectrum(panId);
    if (radioKey.isEmpty() || !sw) {
        return;
    }

    const QString targetLetter = m_centerLockSliceLetterByRadioPanIndex
        .value(radioKey).value(sw->panIndex()).trimmed();
    if (targetLetter.isEmpty()) {
        clearCenterLockForPan(panId);
        return;
    }

    for (SliceModel* slice : m_radioModel.slices()) {
        if (!slice || slice->panId() != panId
            || !m_radioModel.sliceMayBelongToUs(slice->sliceId())
            || slice->letter().compare(targetLetter, Qt::CaseInsensitive) != 0) {
            continue;
        }
        setCenterLockForPan(panId, slice->sliceId(), true, false);
        return;
    }

    clearCenterLockForPan(panId);
}

void MainWindow::setCenterLockForSlice(SliceModel* slice, bool on)
{
    if (!slice || slice->panId().isEmpty()) {
        return;
    }

    setCenterLockForPan(slice->panId(), slice->sliceId(), on);
}

void MainWindow::setCenterLockForPan(const QString& panId, int sliceId, bool on,
                                     bool persist)
{
    if (panId.isEmpty()) {
        return;
    }

    bool canceledPendingRecall = false;
    if (persist) {
        // A persisted setter call is explicit operator intent. It supersedes
        // any automatic restoration still waiting on a band recall, and a
        // TCI client's session-only lock on this pan.
        canceledPendingRecall = m_centerLockRebind.cancel(panId);
        m_centerLockSessionOnlyPans.remove(panId);
    }

    if (!on) {
        // The live binding is deliberately absent between the recalled slice's
        // removal and its replacement. An explicit off during that window must
        // still clear the saved intent, or a later add/restart can re-lock it.
        if (canceledPendingRecall || sliceId < 0
            || centerLockSliceForPan(panId) == sliceId) {
            clearCenterLockForPan(panId, persist);
        }
        return;
    }

    SliceModel* slice = m_radioModel.slice(sliceId);
    if (!slice || slice->panId() != panId) {
        return;
    }

    // Center Lock moves the view with the slice; a locked view cannot.
    setViewLockForPan(panId, false, persist);

    m_centerLockSliceByPan.insert(panId, sliceId);
    m_centerLockSessionOnlyPans.remove(panId);
    if (persist) {
        persistCenterLockForSlice(slice);
    }

    syncCenterLockUi(panId);
    recenterCenterLockForPan(panId);
}

void MainWindow::clearCenterLockForPan(const QString& panId, bool clearPersistedIntent)
{
    if (panId.isEmpty()) {
        return;
    }

    if (clearPersistedIntent) {
        m_centerLockRebind.cancel(panId);
    }

    // A TCI client's session-only lock never owned the saved intent, so
    // clearing it (slice close, migration, removal) leaves that intent alone.
    const bool sessionOnly = m_centerLockSessionOnlyPans.remove(panId);
    if (clearPersistedIntent && !sessionOnly && m_panStack) {
        const QString radioKey = centerLockRadioKey();
        if (SpectrumWidget* sw = m_panStack->spectrum(panId);
            !radioKey.isEmpty() && sw) {
            auto radioIt = m_centerLockSliceLetterByRadioPanIndex.find(radioKey);
            if (radioIt != m_centerLockSliceLetterByRadioPanIndex.end()) {
                radioIt->remove(sw->panIndex());
                if (radioIt->isEmpty()) {
                    m_centerLockSliceLetterByRadioPanIndex.erase(radioIt);
                }
                saveCenterLockSettings();
            }
        }
    }

    m_centerLockSliceByPan.remove(panId);
    syncCenterLockUi(panId);
}

bool MainWindow::closePanForgettingCenterLock(const QString& panId)
{
    const QString id = panId;   // the caller's string can die with the pan's widget
    const SpectrumWidget* sw = m_panStack ? m_panStack->spectrum(id) : nullptr;
    const PanCloseCenterLock::Slot slot{centerLockRadioKey(), sw ? sw->panIndex() : -1,
                                        m_centerLockSessionOnlyPans.contains(id)};
    bool savedChanged = false;
    const bool accepted = PanCloseCenterLock::closeThenForget(
        slot, m_centerLockSliceLetterByRadioPanIndex,
        [this, &id] { return m_radioModel.removePanadapter(id); },
        [this, &id] {
            m_centerLockRebind.cancel(id);
            clearCenterLockForPan(id);
        },
        savedChanged);
    if (savedChanged) {
        saveCenterLockSettings();
    }
    if (accepted) {
        forgetViewLockForClosedPan(id, slot.panIndex);
    }
    return accepted;
}

void MainWindow::clearCenterLockForSlice(int sliceId, bool clearPersistedIntent)
{
    QStringList pansToClear;
    for (auto it = m_centerLockSliceByPan.cbegin();
         it != m_centerLockSliceByPan.cend(); ++it) {
        if (it.value() == sliceId) {
            pansToClear.append(it.key());
        }
    }
    for (const QString& panId : pansToClear) {
        clearCenterLockForPan(panId, clearPersistedIntent);
    }
}

void MainWindow::setSessionCenterLockForSlice(int sliceId, bool on)
{
    SliceModel* slice = m_radioModel.slice(sliceId);
    if (!slice || slice->panId().isEmpty()) {
        return;
    }
    const QString panId = slice->panId();
    // Locking the slice that already holds the lock changes nothing, so it
    // must not demote an operator's lock to session-only.
    const bool alreadyLocked = centerLockActiveForSlice(slice);
    setCenterLockForPan(panId, sliceId, on, /*persist=*/false);
    if (on && !alreadyLocked && centerLockActiveForSlice(slice)) {
        m_centerLockSessionOnlyPans.insert(panId);
    }
}

void MainWindow::syncCenterLockUi(const QString& panId)
{
    if (panId.isEmpty() || !m_panStack) {
        return;
    }

    if (SpectrumWidget* sw = m_panStack->spectrum(panId)) {
        sw->setCenterLockSliceId(centerLockSliceForPan(panId));
    }
}

bool MainWindow::panViewLocked(const QString& panId) const
{
    if (panId.isEmpty() || !m_panStack) {
        return false;
    }
    const SpectrumWidget* sw = m_panStack->spectrum(panId);
    return sw && sw->viewLocked();
}

bool MainWindow::lockedViewShows(const QString& panId, double mhz) const
{
    if (panId.isEmpty() || !m_panStack) {
        return false;
    }
    const SpectrumWidget* sw = m_panStack->spectrum(panId);
    return sw && sw->viewLocked() && sw->frequencyInView(mhz);
}

bool MainWindow::refuseViewLockedRangeChange(const QString& panId)
{
    if (!panViewLocked(panId)) {
        return false;
    }
    statusBar()->showMessage(tr("Lock view is on: unlock the view to pan or zoom."), 4000);
    return true;
}

bool MainWindow::viewLockAllowsRecenter(const SliceModel* slice, double mhz,
                                        TuneIntent intent) const
{
    // ExplicitPan is an operator range change: those are refused where they
    // start (refuseViewLockedRangeChange and the widget's gestures), not here.
    const SpectrumWidget* sw = slice && m_panStack ? m_panStack->spectrum(slice->panId())
                                                   : nullptr;
    if (!sw || intent == TuneIntent::ExplicitPan) {
        return true;
    }
    const auto kind = (intent == TuneIntent::IncrementalTune)
        ? PanViewLockPolicy::TuneKind::Incremental
        : PanViewLockPolicy::TuneKind::ExplicitJump;
    return PanViewLockPolicy::viewMayMove(sw->viewLocked(), kind, sw->frequencyInView(mhz));
}

void MainWindow::loadViewLockSettings()
{
    QString error;
    m_viewLockedPanIndicesByRadio = ViewLockSettings::parse(
        AppSettings::instance().value(ViewLockSettings::kSettingsKey, QString()).toString(),
        &error);
    if (!error.isEmpty()) {
        qCWarning(lcGui).noquote()
            << "MainWindow: ignoring invalid ViewLock settings:" << error;
    }
}

void MainWindow::saveViewLockSettings() const
{
    const QString raw = ViewLockSettings::serialize(m_viewLockedPanIndicesByRadio);
    auto& settings = AppSettings::instance();
    if (raw.isEmpty()) {
        settings.remove(ViewLockSettings::kSettingsKey);
    } else {
        settings.setValue(ViewLockSettings::kSettingsKey, raw);
    }
    settings.save();
}

void MainWindow::setViewLockForPan(const QString& panId, bool locked, bool persist)
{
    if (panId.isEmpty() || !m_panStack) {
        return;
    }
    SpectrumWidget* sw = m_panStack->spectrum(panId);
    if (!sw) {
        return;
    }

    if (locked && viewLockHoldFraction(panId) <= 0.0) {
        // Refused, not unlocked: the saved intent is for a radio that can hold.
        sw->setViewLocked(false);
        return;
    }

    // Disconnected, the last radio's key still resolves, but its saved state
    // is not what the operator is looking at: nothing of it is touched.
    const bool saves = persist && m_radioModel.isConnected();
    // The view cannot both hold still and follow a slice. An operator lock
    // also drops a saved Center Lock, a pending band-recall rebind and a TCI
    // session mark, or one would re-engage later and release the view lock.
    if (locked && (persist || centerLockSliceForPan(panId) >= 0)) {
        if (saves) {
            m_centerLockSessionOnlyPans.remove(panId);
        }
        clearCenterLockForPan(panId, saves);
    }
    sw->setViewLocked(locked);

    if (!persist) {
        return;
    }
    if (!saves) {
        // Either way the choice waits for the next radio, which saves it.
        m_pendingViewLockByPanIndex.insert(sw->panIndex(), locked);
        return;
    }
    storeViewLockIntent(sw->panIndex(), locked);
}

void MainWindow::storeViewLockIntent(int panIndex, bool locked)
{
    const QString radioKey = centerLockRadioKey();
    if (radioKey.isEmpty()) {
        return;
    }
    m_pendingViewLockByPanIndex.remove(panIndex);
    if (ViewLockSettings::setLocked(m_viewLockedPanIndicesByRadio, radioKey, panIndex, locked)) {
        saveViewLockSettings();
    }
}

void MainWindow::forgetViewLockForClosedPan(const QString& panId, int panIndex)
{
    // A Flex pan's widget outlives the accepted close until the radio's
    // status arrives; a native close (HL2, ANAN) has already destroyed it.
    if (SpectrumWidget* sw = m_panStack ? m_panStack->spectrum(panId) : nullptr) {
        sw->setViewLocked(false);
    }
    storeViewLockIntent(panIndex, false);
}

double MainWindow::viewLockHoldFraction(const QString& panId) const
{
    // Permissive on disconnect: with no radio there is nothing to be honest
    // about.
    if (!m_radioModel.isConnected()) {
        return 1.0;
    }
    const auto hold = m_radioModel.backendCapabilities().panViewHold;
    const PanadapterModel* pan = m_radioModel.panadapter(panId);
    if (!hold || (pan && !pan->viewHolds())) {
        return 0.0;
    }
    return std::clamp(hold->holdableSpanFraction, 0.0, 1.0);
}

void MainWindow::syncViewLockAvailability(const QString& panId)
{
    SpectrumWidget* sw = m_panStack ? m_panStack->spectrum(panId) : nullptr;
    if (!sw) {
        return;
    }
    const bool wasAvailable = sw->viewLockAvailable();
    const double holdFraction = viewLockHoldFraction(panId);
    const bool supported = holdFraction > 0.0;
    // A pan that offers scope modes can get its hold back by changing mode, so
    // its reason says so; any other radio never holds.
    const PanadapterModel* pan = m_radioModel.panadapter(panId);
    const bool modeDependent = pan && pan->scopeModeLabels().size() > 1;
    sw->setViewHoldFraction(supported ? holdFraction : 1.0);
    sw->setViewLockAvailable(
        supported,
        modeDependent
            ? tr("Lock view is unavailable in this scope mode: the panadapter "
                 "follows the tuned frequency. Choose another Scope mode in the "
                 "Display panel.")
            : tr("Lock view is unavailable on this radio: its panadapter can "
                 "move with the slice."));
    if (!supported && sw->viewLocked()) {
        // Live state only: the saved intent stays, for another radio or for
        // this one once it can hold again.
        setViewLockForPan(panId, false, /*persist=*/false);
    } else if (supported && !wasAvailable) {
        restoreViewLockForPan(panId);
    }
}

void MainWindow::onViewLockCapabilitiesChanged(bool connected)
{
    if (connected) {
        m_viewLockPendingSawConnection = true;
    } else if (m_viewLockPendingSawConnection) {
        m_viewLockPendingSawConnection = false;
        m_pendingViewLockByPanIndex.clear();
    }
    if (!m_panStack) {
        return;
    }
    for (auto* applet : m_panStack->allApplets()) {
        if (applet) {
            syncViewLockAvailability(applet->panId());
        }
    }
}

void MainWindow::restoreViewLockForPan(const QString& panId)
{
    if (panId.isEmpty() || !m_panStack) {
        return;
    }
    const QString radioKey = centerLockRadioKey();
    SpectrumWidget* sw = m_panStack->spectrum(panId);
    if (!m_radioModel.isConnected() || radioKey.isEmpty() || !sw) {
        return;
    }
    // A choice made before connecting wins over the saved state and is saved
    // under this radio: an unlock at once, a lock once the radio can hold (an
    // Icom, after its first sweep).
    const auto pending = m_pendingViewLockByPanIndex.constFind(sw->panIndex());
    if (pending != m_pendingViewLockByPanIndex.cend()
        && (!pending.value() || viewLockHoldFraction(panId) > 0.0)) {
        setViewLockForPan(panId, pending.value(), /*persist=*/true);
        return;
    }
    setViewLockForPan(
        panId,
        m_viewLockedPanIndicesByRadio.value(radioKey).contains(sw->panIndex()),
        /*persist=*/false);
}

bool MainWindow::snapCenterLockForSlice(SliceModel* slice, double mhz, bool sendCommand)
{
    if (!centerLockActiveForSlice(slice) || m_sliceDragInProgress) {
        return false;
    }

    const QString panId = slice->panId();
    const bool kiwiDisplayActive = kiwiSdrPanDisplaysKiwi(panId);

    if (m_wfmSliceId >= 0) {
        SliceModel* wfmSlice = m_radioModel.slice(m_wfmSliceId);
        if (wfmSlice && wfmSlice->panId() == panId) {
            return false;
        }
    }

    PanadapterModel* pan = m_radioModel.panadapter(panId);
    if (!pan) {
        return false;
    }

    SpectrumWidget* sw = m_panStack ? m_panStack->spectrum(panId) : nullptr;
    // Pan-BACKGROUND drag standdown (#3854 review): m_sliceDragInProgress only
    // covers slice/VFO drags. During a background drag the drag path owns the
    // center; snapping here would send a counter-command per radio echo and
    // ping-pong the pan against the gesture. The release echo re-asserts the
    // lock via the next recenter.
    if (sw && sw->panDragActive()) {
        return false;
    }
    // Effective (pending-else-model) geometry: during the profile-load hold
    // the model deliberately lags a deferred request, and comparing against it
    // would re-issue the same write on every echo (#4142).
    const double effPanBandwidthMhz = m_radioModel.effectivePanBandwidthMhz(panId);
    const double bandwidthMhz = kiwiDisplayActive && sw && sw->bandwidthMhz() > 0.0
        ? sw->bandwidthMhz()
        : (effPanBandwidthMhz > 0.0
            ? effPanBandwidthMhz
            : (sw ? sw->bandwidthMhz() : 0.0));
    const double targetCenterMhz =
        bandwidthMhz > 0.0 ? std::max(mhz, bandwidthMhz / 2.0) : mhz;
    bool changed = false;

    const bool modelNeedsCenter =
        !qFuzzyCompare(m_radioModel.effectivePanCenterMhz(panId), targetCenterMhz);
    bool centerDeferred = false;

    if (!kiwiDisplayActive && modelNeedsCenter) {
        if (sendCommand) {
            // #4142 — defer, never drop. requestPanCenter() advances the local
            // model only when the command actually reaches the wire, and queues
            // it for replay when a profile load is holding radio-state writes.
            centerDeferred = !requestSlicePanCenter(m_radioModel, slice->sliceId(), targetCenterMhz);
        } else {
            // Local-only snap: the caller explicitly wants no radio write, so
            // there is no wire command for the model to diverge from.
            pan->setCenterBandwidth(targetCenterMhz, -1.0);  // aetherd RFC 2.3
        }
        changed = !centerDeferred;
    }

    // Never move the visible span while the radio stays put. A view that claims
    // a center the radio never took is precisely what projects honest tiles into
    // a lying frame and bakes black rows into waterfall history (#4142).
    if (!centerDeferred && sw && bandwidthMhz > 0.0
        && (!qFuzzyCompare(sw->centerMhz(), targetCenterMhz)
            || !qFuzzyCompare(sw->bandwidthMhz(), bandwidthMhz))) {
        sw->setFrequencyRangeImmediate(targetCenterMhz, bandwidthMhz);
        changed = true;
    }

    return changed;
}

// Re-push the pan model's geometry into its spectrum view. SpectrumWidget
// drops inbound geometry during a local gesture; Flex re-echoes status
// continuously, but HL2 publishes its centre once per tune, so a dropped
// update would leave the view offset permanently. The widget reports the
// suppression and we re-push the model (the authority: Flex advances it only
// once a command hits the wire, #4142).
void MainWindow::resyncPanGeometryToView(const QString& panId)
{
    if (m_shuttingDown || !m_panStack)
        return;
    // Not while the pan displays a KiwiSDR: there the WIDGET is the authority
    // and the model is frozen at kiwi-assignment geometry by design
    // (PanRecenterPolicy) — re-pushing it would snap the operator's
    // widget-local zoom back to the assignment span, the #4424 bug through a
    // new door. Same reasoning as retryDeferredKiwiLeaveReconcile: the leave-
    // kiwi reconcile is what re-marries model and view afterwards.
    if (kiwiSdrPanDisplaysKiwi(panId))
        return;
    auto* pan = m_radioModel.panadapter(panId);
    auto* sw = m_panStack->spectrum(panId);
    if (!pan || !sw)
        return;
    if (m_radioModel.confirmsReceiveControls()) {
        sw->observeFrequencyRange(pan->centerMhz(), pan->bandwidthMhz());
        return;
    }
    // Effective (pending-else-model) geometry: a deferred write in flight —
    // e.g. the leave-kiwi reconcile parked behind a profile-load hold (#4142)
    // — supersedes the model value; re-pushing the superseded span here would
    // undo it. With nothing pending these read the model unchanged.
    const double centerMhz = m_radioModel.effectivePanCenterMhz(panId);
    const double bandwidthMhz = m_radioModel.effectivePanBandwidthMhz(panId);
    if (centerMhz <= 0.0 || bandwidthMhz <= 0.0)
        return;
    if (qFuzzyCompare(sw->centerMhz(), centerMhz)
        && qFuzzyCompare(sw->bandwidthMhz(), bandwidthMhz)) {
        return;   // already in agreement — nothing was actually lost
    }
    qCDebug(lcProtocol).noquote()
        << "MainWindow: re-syncing suppressed pan geometry to view"
        << QStringLiteral("pan=%1").arg(panId)
        << QStringLiteral("view=%1").arg(sw->centerMhz(), 0, 'f', 6)
        << QStringLiteral("model=%1").arg(centerMhz, 0, 'f', 6);
    sw->setFrequencyRangeImmediate(centerMhz, bandwidthMhz);
}

void MainWindow::snapCenterLocksForTuningSlice(SliceModel* slice, double mhz,
                                                bool sendCommand)
{
    if (!slice) {
        return;
    }

    const QList<int> lockedSliceIds = m_centerLockSliceByPan.values();
    for (int lockedSliceId : lockedSliceIds) {
        SliceModel* lockedSlice = m_radioModel.slice(lockedSliceId);
        if (!lockedSlice) {
            continue;
        }
        if (lockedSlice == slice || isSameDiversityReceivePair(lockedSlice, slice)) {
            snapCenterLockForSlice(lockedSlice, mhz, sendCommand);
        }
    }
}

void MainWindow::holdCenterLockTuneTarget(SliceModel* slice, double mhz)
{
    if (!slice || mhz <= 0.0) {
        return;
    }

    bool lockApplies = false;
    for (int lockedSliceId : m_centerLockSliceByPan.values()) {
        SliceModel* lockedSlice = m_radioModel.slice(lockedSliceId);
        if (lockedSlice
            && (lockedSlice == slice || isSameDiversityReceivePair(lockedSlice, slice))) {
            lockApplies = true;
            break;
        }
    }
    if (!lockApplies) {
        return;
    }

    const int sliceId = slice->sliceId();
    const qint64 untilMs = QDateTime::currentMSecsSinceEpoch()
        + kCenterLockTuneEchoHoldMs;
    m_centerLockTuneHoldBySlice.insert(sliceId, {mhz, untilMs});

    QTimer::singleShot(kCenterLockTuneEchoHoldMs + 50, this,
                       [this, sliceId, mhz]() {
        auto hold = m_centerLockTuneHoldBySlice.find(sliceId);
        if (hold == m_centerLockTuneHoldBySlice.end()
            || !qFuzzyCompare(hold->targetMhz, mhz)
            || QDateTime::currentMSecsSinceEpoch() < hold->untilMs) {
            return;
        }
        m_centerLockTuneHoldBySlice.erase(hold);
        if (SliceModel* slice = m_radioModel.slice(sliceId)) {
            pushSliceFrequencyToOverlays(slice, slice->frequency());
        }
    });
}

double MainWindow::centerLockDisplayFrequency(const SliceModel* slice, double mhz) const
{
    if (!slice) {
        return mhz;
    }

    bool lockApplies = false;
    for (int lockedSliceId : m_centerLockSliceByPan.values()) {
        const SliceModel* lockedSlice = m_radioModel.slice(lockedSliceId);
        if (lockedSlice
            && (lockedSlice == slice || isSameDiversityReceivePair(lockedSlice, slice))) {
            lockApplies = true;
            break;
        }
    }
    if (!lockApplies) {
        return mhz;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    qint64 newestUntilMs = 0;
    double displayMhz = mhz;
    for (auto hold = m_centerLockTuneHoldBySlice.cbegin();
         hold != m_centerLockTuneHoldBySlice.cend(); ++hold) {
        if (hold->untilMs <= nowMs) {
            continue;
        }
        const SliceModel* heldSlice = m_radioModel.slice(hold.key());
        if (!heldSlice
            || (heldSlice != slice && !isSameDiversityReceivePair(heldSlice, slice))) {
            continue;
        }
        if (hold->untilMs > newestUntilMs) {
            newestUntilMs = hold->untilMs;
            displayMhz = hold->targetMhz;
        }
    }
    return displayMhz;
}

void MainWindow::recenterCenterLockForPan(const QString& panId)
{
    if (m_sliceDragInProgress) {
        return;
    }

    const int sliceId = centerLockSliceForPan(panId);
    if (sliceId < 0) {
        return;
    }

    SliceModel* slice = m_radioModel.slice(sliceId);
    if (!slice || slice->panId() != panId) {
        clearCenterLockForPan(panId);
        return;
    }

    const double displayMhz = centerLockDisplayFrequency(slice, slice->frequency());
    snapCenterLockForSlice(slice, displayMhz, true);
}

void MainWindow::recenterCenterLocks()
{
    const QStringList panIds = m_centerLockSliceByPan.keys();
    for (const QString& panId : panIds) {
        recenterCenterLockForPan(panId);
    }
}

// ── Slice Link — cross-panadapter bidirectional VFO link ────────────────────
// Independent pairs of owned slices kept on frequency: each member's
// frequencyChanged is classified by the pure policy
// (models/SliceLinkPolicy.h) and, when it is a genuine move, replayed onto
// that pair's peer through applyTuneRequest, inheriting the lock/SWR guards,
// reveal/pan-follow, and Kiwi virtual tracking.

MainWindow::SliceLinkState* MainWindow::sliceLinkFor(int sliceId)
{
    for (SliceLinkState& link : m_sliceLinks) {
        if (link.aId == sliceId || link.bId == sliceId) {
            return &link;
        }
    }
    return nullptr;
}

const MainWindow::SliceLinkState* MainWindow::sliceLinkFor(int sliceId) const
{
    for (const SliceLinkState& link : m_sliceLinks) {
        if (link.aId == sliceId || link.bId == sliceId) {
            return &link;
        }
    }
    return nullptr;
}

int MainWindow::sliceLinkPeerOf(int sliceId) const
{
    const SliceLinkState* link = sliceLinkFor(sliceId);
    if (!link) {
        return -1;
    }
    return (sliceId == link->aId) ? link->bId : link->aId;
}

void MainWindow::engageSliceLink(int aId, int bId)
{
    SliceModel* a = m_radioModel.slice(aId);
    SliceModel* b = m_radioModel.slice(bId);
    const bool eligible = a && b
        && SliceLinkPolicy::canLink(aId, bId,
                                    m_radioModel.sliceMayBelongToUs(aId),
                                    m_radioModel.sliceMayBelongToUs(bId),
                                    a->diversity(), b->diversity());
    if (!eligible) {
        qDebug() << "MainWindow: slice link refused" << aId << bId;
        return;
    }
    if (sliceLinkPeerOf(aId) == bId) {
        return;
    }
    if (sliceLinkFor(aId) || sliceLinkFor(bId)) {
        // A slice belongs to at most one pair. Re-linking must be explicit:
        // the operator unlinks the old pair first, so nothing is overwritten.
        qDebug() << "MainWindow: slice link refused; member already linked"
                 << aId << bId;
        return;
    }

    SliceLinkState link;
    link.aId = aId;
    link.bId = bId;
    link.a = a;
    link.b = b;
    link.settleGeneration = ++m_sliceLinkGeneration;
    for (SliceModel* s : {a, b}) {
        link.connections
            << connect(s, &SliceModel::frequencyChanged, this,
                       [this, s](double mhz) {
                           onSliceLinkFrequencyChanged(s, mhz);
                       })
            << connect(s, &SliceModel::frequencyCommandIssued, this,
                       [this, s](double mhz) {
                           onSliceLinkFrequencyCommandIssued(s, mhz);
                       })
            << connect(s, &SliceModel::lockedChanged, this,
                       [this, s](bool locked) {
                           onSliceLinkLockedChanged(s, locked);
                       });
    }
    m_sliceLinks.append(std::move(link));
    // Engaging is not a tune request: no initial converge — the first genuine
    // move on either member syncs the pair (radio state stays authoritative).
    qDebug() << "MainWindow: slice link engaged" << a->letter() << b->letter();
    refreshSliceLinkUi();
}

void MainWindow::dissolveSliceLink(int aId, int bId, const char* reason)
{
    for (int i = 0; i < m_sliceLinks.size(); ++i) {
        const SliceLinkState& link = m_sliceLinks.at(i);
        const bool matches = (link.aId == aId && link.bId == bId)
            || (link.aId == bId && link.bId == aId);
        if (!matches) {
            continue;
        }
        for (const QMetaObject::Connection& c : link.connections) {
            QObject::disconnect(c);
        }
        m_sliceLinks.removeAt(i);
        ++m_sliceLinkGeneration;
        qDebug() << "MainWindow: slice link dissolved" << aId << bId
                 << "—" << reason;
        refreshSliceLinkUi();
        return;
    }
}

void MainWindow::dissolveAllSliceLinks(const char* reason)
{
    if (m_sliceLinks.isEmpty()) {
        return;
    }
    for (const SliceLinkState& link : std::as_const(m_sliceLinks)) {
        for (const QMetaObject::Connection& c : link.connections) {
            QObject::disconnect(c);
        }
    }
    m_sliceLinks.clear();
    ++m_sliceLinkGeneration;
    qDebug() << "MainWindow: all slice links dissolved —" << reason;
    refreshSliceLinkUi();
}

void MainWindow::onSliceLinkFrequencyChanged(SliceModel* s, double mhz)
{
    if (m_applyingSliceLink) {
        // The synchronous optimistic emit inside our own applyTuneRequest call.
        return;
    }
    if (!s) {
        return;
    }
    const int id = s->sliceId();
    SliceLinkState* link = sliceLinkFor(id);
    if (!link) {
        return;
    }
    const int aId = link->aId;
    const int bId = link->bId;
    if (!link->a || !link->b) {
        dissolveSliceLink(aId, bId, "member destroyed");
        return;
    }
    // Continuous Multi-Flex guard: never keep driving a pair we no longer own.
    if (!m_radioModel.sliceMayBelongToUs(aId)
        || !m_radioModel.sliceMayBelongToUs(bId)) {
        dissolveSliceLink(aId, bId, "member ownership lost");
        return;
    }
    SliceModel* peer = (id == aId) ? link->b.data() : link->a.data();
    const bool changedIsA = (id == aId);
    SliceLinkPolicy::PendingWrites& changedRing =
        changedIsA ? link->pendingA : link->pendingB;
    SliceLinkPolicy::PendingWrites& peerRing =
        changedIsA ? link->pendingB : link->pendingA;

    SliceLinkPolicy::Input in;
    in.changedHz = llround(mhz * 1e6);
    in.nowMs = QDateTime::currentMSecsSinceEpoch();
    in.peerLocked = peer->isLocked();
    in.swrSweepRunning = m_swrSweep.running;

    const SliceLinkPolicy::Decision d = SliceLinkPolicy::classify(in, changedRing);
    if (d.consumeThrough >= 0) {
        changedRing.consumeThrough(d.consumeThrough);
    }
    if (d.becomeOrigin) {
        link->originId = id;
    }

    switch (d.action) {
    case SliceLinkPolicy::Action::Propagate: {
        if (link->suspendedByLock) {
            link->suspendedByLock = false;
            refreshSliceLinkUi();
        }
        const qint64 peerHz = llround(peer->frequency() * 1e6);
        if (peerHz == in.changedHz) {
            // Already converged (e.g. a settle re-assert) — no write, no echo.
            return;
        }
        peerRing.record(in.changedHz, in.nowMs);
        const TuneIntent intent =
            SliceLinkPolicy::isIncrementalDelta(peerHz, in.changedHz)
                ? TuneIntent::IncrementalTune
                : TuneIntent::AbsoluteJump;
        m_applyingSliceLink = true;
        applyTuneRequest(peer, mhz, intent, "slice-link");
        m_applyingSliceLink = false;
        scheduleSliceLinkSettleCheck(id);
        break;
    }
    case SliceLinkPolicy::Action::SuspendLocked:
        if (!link->suspendedByLock) {
            link->suspendedByLock = true;
            refreshSliceLinkUi();
        }
        break;
    case SliceLinkPolicy::Action::IgnoreEcho:
        // The residual misclassification hole (a genuine move landing on a
        // still-pending value) is closed by the settle check re-asserting
        // the last genuine mover once the pair goes quiet.
        scheduleSliceLinkSettleCheck(id);
        break;
    case SliceLinkPolicy::Action::IgnoreSweep:
        break;
    }
}

void MainWindow::onSliceLinkFrequencyCommandIssued(SliceModel* s, double mhz)
{
    // frequencyChanged is emitted before this command-provenance signal, so a
    // genuine local move has already propagated to the peer. Arm the origin's
    // ring now to absorb its later radio confirmation (including stale values
    // from a fast spin) without replaying them backwards onto the peer.
    if (m_applyingSliceLink || !s) {
        return;
    }
    const int id = s->sliceId();
    SliceLinkState* link = sliceLinkFor(id);
    if (!link) {
        return;
    }
    SliceLinkPolicy::PendingWrites* ring = nullptr;
    if (id == link->aId) {
        ring = &link->pendingA;
    } else if (id == link->bId) {
        ring = &link->pendingB;
    }
    if (ring) {
        ring->record(llround(mhz * 1e6), QDateTime::currentMSecsSinceEpoch());
    }
}

void MainWindow::onSliceLinkLockedChanged(SliceModel* s, bool locked)
{
    // lockedChanged is emitted unconditionally on status refreshes, so this
    // must be idempotent: act only on an unlock while suspended.
    if (locked || !s) {
        return;
    }
    SliceLinkState* link = sliceLinkFor(s->sliceId());
    if (!link || !link->suspendedByLock) {
        return;
    }
    const int aId = link->aId;
    const int bId = link->bId;
    if (!link->a || !link->b) {
        dissolveSliceLink(aId, bId, "member destroyed");
        return;
    }
    SliceModel* origin = (link->originId == aId) ? link->a.data()
                                                 : link->b.data();
    SliceModel* peer = (origin == link->a.data()) ? link->b.data()
                                                  : link->a.data();
    if (!origin || !peer || peer->isLocked()) {
        return;
    }
    link->suspendedByLock = false;
    refreshSliceLinkUi();
    // Re-converge via the settle check rather than tuning the peer in the
    // same breath as the unlock: the radio applies its own unlock with some
    // latency, and a tune sent immediately after `slice unlock` is refused
    // radio-side (observed on a FLEX-8600) — the refusal echo would then
    // propagate the peer's stale frequency backwards over the origin.
    // kSettleMs later the unlock has landed and the normal diverged-pair
    // re-assert converges the peer to the origin.
    scheduleSliceLinkSettleCheck(s->sliceId());
}

void MainWindow::scheduleSliceLinkSettleCheck(int sliceId)
{
    SliceLinkState* link = sliceLinkFor(sliceId);
    if (!link) {
        return;
    }
    // Trailing convergence net: kSettleMs after the most recent link event
    // (each event bumps the generation, so only the last scheduled check
    // acts), re-assert the last genuine mover if the pair is still diverged.
    const int aId = link->aId;
    const int bId = link->bId;
    const quint64 generation = ++m_sliceLinkGeneration;
    link->settleGeneration = generation;
    QTimer::singleShot(static_cast<int>(SliceLinkPolicy::kSettleMs), this,
                       [this, aId, bId, generation]() {
        SliceLinkState* current = sliceLinkFor(aId);
        if (!current || current->bId != bId
            || current->settleGeneration != generation
            || current->suspendedByLock) {
            return;
        }
        SliceModel* origin = (current->originId == current->aId)
                                 ? current->a.data()
                                 : current->b.data();
        SliceModel* peer = (current->originId == current->aId)
                               ? current->b.data()
                               : current->a.data();
        if (!origin || !peer || current->originId < 0) {
            return;
        }
        if (llround(origin->frequency() * 1e6)
            == llround(peer->frequency() * 1e6)) {
            return;
        }
        onSliceLinkFrequencyChanged(origin, origin->frequency());
    });
}

void MainWindow::refreshSliceLinkUi()
{
    // Push every pair + the eligible-peer roster to every pan's spectrum:
    // links are cross-pan, so a pan's context menu needs peers its own
    // overlays cannot see.
    QVector<SpectrumWidget::SliceLinkCandidate> candidates;
    QVector<SpectrumWidget::SliceLinkPair> pairs;
    const QList<SliceModel*> slices = m_radioModel.slices();
    for (SliceModel* s : slices) {
        if (!s || !m_radioModel.sliceMayBelongToUs(s->sliceId())
            || s->diversity()) {
            continue;
        }
        candidates.append({s->sliceId(),
                           SliceLabel::unicodeForm(s->sliceId(), s->letter())});
    }
    for (const SliceLinkState& link : std::as_const(m_sliceLinks)) {
        pairs.append({link.aId, link.bId, link.suspendedByLock});
    }
    if (!m_panStack) {
        return;
    }
    const auto applets = m_panStack->allApplets();
    for (PanadapterApplet* applet : applets) {
        if (applet && applet->spectrumWidget()) {
            SpectrumWidget* sw = applet->spectrumWidget();
            sw->setSliceLinkCandidates(candidates);
            sw->setSliceLinkPairs(pairs);
        }
    }
}

QJsonObject MainWindow::automationSetSliceLink(int aId, int bId, bool on)
{
    if (!on) {
        if (sliceLinkPeerOf(aId) == bId) {
            dissolveSliceLink(aId, bId, "bridge request");
        }
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("linked"), false}};
    }
    engageSliceLink(aId, bId);
    if (sliceLinkPeerOf(aId) != bId) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("refused: slices %1 and %2 are not linkable "
                            "(unknown, foreign, diversity, identical, or "
                            "already linked to another slice)")
                 .arg(aId)
                 .arg(bId)}};
    }
    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("linked"), true},
                       {QStringLiteral("a"), aId},
                       {QStringLiteral("b"), bId}};
}

void MainWindow::syncActiveSliceSquelchLineToSpectrums()
{
    SliceModel* s = activeSlice();
    if (!s) {
        auto clearSpectrum = [](SpectrumWidget* sw) {
            if (!sw) {
                return;
            }
            sw->clearKiwiSdrSquelchLine();
            sw->setSquelchLine(false, 0);
        };
        if (!m_panStack) {
            clearSpectrum(spectrum());
            return;
        }
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            if (!applet) {
                continue;
            }
            clearSpectrum(m_panStack->spectrum(applet->panId()));
        }
        return;
    }

    auto applyToSpectrum = [&](const QString& panId, SpectrumWidget* sw) {
        if (!sw) { return; }
        if (SliceModel* kiwiSlice =
                kiwiAssignedSliceForPan(m_radioModel, m_kiwiSdrManager, panId)) {
            sw->setKiwiSdrSquelchLine(kiwiSlice->receiveSquelchOn(),
                kiwiSdrSquelchMarginDbForSliceLevel(kiwiSlice, kiwiSlice->receiveSquelchLevel()),
                kiwiSlice->externalReceiveAutoSquelchOn());
            sw->setSquelchLine(false, 0);
            return;
        }
        sw->clearKiwiSdrSquelchLine();
        SliceModel* owner = squelchSliceForPan(panId);
        const bool eligible = DisplaySquelchRouting::scaleForSlice(owner,
            m_radioModel).has_value();
        sw->setSquelchLine(owner && eligible && owner->squelchOn()
            && !owner->squelchAwaitingModeReport()
            && kiwiSdrProfileForPan(panId).isEmpty() && !sw->kiwiSdrWaterfallActive(),
            owner ? owner->squelchLevel() : 0);
    };

    if (!m_panStack) {
        applyToSpectrum(s->panId(), spectrumForSlice(s));
        return;
    }

    for (PanadapterApplet* applet : m_panStack->allApplets()) {
        if (!applet) {
            continue;
        }
        applyToSpectrum(applet->panId(), m_panStack->spectrum(applet->panId()));
    }
}

SliceModel* MainWindow::squelchSliceForPan(const QString& panId) const
{
    const PanadapterApplet* applet = m_panStack ? m_panStack->panadapter(panId) : nullptr;
    return DisplaySquelchRouting::displaySlice(m_radioModel.slices(), panId,
        activeSlice(), applet ? applet->titleSliceId() : -1);
}

std::optional<SquelchLevelScale> MainWindow::activeSliceSquelchScale() const
{
    return DisplaySquelchRouting::scaleForSlice(activeSlice(),
        m_radioModel);
}

void MainWindow::syncSquelchScaleToUi()
{
    const std::optional<SquelchLevelScale> scale = activeSliceSquelchScale();
    if (m_panStack) {
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            if (!applet) { continue; }
            SpectrumWidget* sw = m_panStack->spectrum(applet->panId());
            if (!sw) { continue; }
            SliceModel* owner = squelchSliceForPan(applet->panId());
            auto panScale = DisplaySquelchRouting::scaleForSlice(owner,
                m_radioModel);
            // A background Auto receiver on this pan still needs its estimator.
            for (SliceModel* slice : m_radioModel.slices()) {
                if (DisplaySquelchRouting::tracks(slice, applet->panId(),
                        m_radioModel)) {
                    panScale = DisplaySquelchRouting::scaleForSlice(slice,
                        m_radioModel);
                    break;
                }
            }
            sw->setSquelchScale(panScale);
        }
    } else if (SpectrumWidget* sw = spectrum()) {
        sw->setSquelchScale(scale);
    }
    RxApplet* rx = m_appletPanel ? m_appletPanel->rxApplet() : nullptr;
    if (!rx) {
        return;
    }
    // Permissive while disconnected or before a slice is active, like every
    // capability gate: there is no mode yet to judge the scale against.
    QString reason;
    const SliceModel* s = activeSlice();
    const auto published = m_radioModel.backendCapabilities().squelchLevelScale;
    const bool engineAuto = published && published->automaticInEngine && s
        && published->appliesTo(s->mode());
    if (m_radioModel.isConnected() && s && !engineAuto && !autoSquelchAvailable(scale)) {
        const auto& published = m_radioModel.backendCapabilities().squelchLevelScale;
        if (!ModeFilters::squelchAvailableInMode(s->mode(),
                published ? &*published : nullptr,
                m_radioModel.backendCapabilities().hasModeIndependentSquelch,
                s->externalReceiveReplacementActive())) {
            reason = tr("squelch is unavailable in %1.").arg(s->mode());
        } else if (!published) {
            reason = tr("this radio does not publish where its squelch level "
                        "sits on the panadapter scale.");
        } else if (!published->appliesTo(s->mode())) {
            reason = tr("this radio's squelch in %1 has no panadapter level.")
                         .arg(s->mode());
        } else {
            reason = tr("this radio's squelch detector does not read the "
                        "panadapter's noise floor, so a margin above it cannot "
                        "be held.");
        }
    }
    rx->setAutoSqlAvailability(reason.isEmpty(), reason, rx->isAttachedToSlice(s));
}

bool MainWindow::autoSquelchShouldRunOnSpectrum(
    const QString& panId, const SpectrumWidget* spectrum) const
{
    if (const SliceModel* kiwiSlice =
            kiwiAssignedSliceForPan(m_radioModel, m_kiwiSdrManager, panId)) {
        return kiwiSlice->externalReceiveAutoSquelchOn();
    }

    if (!kiwiSdrProfileForPan(panId).isEmpty()
        || (spectrum && spectrum->kiwiSdrWaterfallActive())) { return false; }
    for (SliceModel* slice : m_radioModel.slices()) {
        if (DisplaySquelchRouting::tracks(slice, panId,
                m_radioModel)) {
            return true;
        }
    }
    return false;
}

void MainWindow::syncActiveSliceAutoSquelchToSpectrums()
{
    auto applyToSpectrum = [this](const QString& panId, SpectrumWidget* sw) {
        if (!sw) {
            return;
        }
        const SliceModel* owner = squelchSliceForPan(panId);
        sw->setAutoSquelchEnable(autoSquelchShouldRunOnSpectrum(panId, sw),
            owner && (owner->displayAutoSquelch() || owner->externalReceiveAutoSquelchOn()));
    };

    if (!m_panStack) {
        if (SliceModel* s = activeSlice()) {
            applyToSpectrum(s->panId(), spectrumForSlice(s));
        } else {
            applyToSpectrum(QString(), spectrum());
        }
        return;
    }

    for (PanadapterApplet* applet : m_panStack->allApplets()) {
        if (!applet) {
            continue;
        }
        applyToSpectrum(applet->panId(), m_panStack->spectrum(applet->panId()));
    }
}

void MainWindow::wireAetherDspWidget(AetherDspWidget* w)
{
    if (!w || !m_audio) return;

    connect(w, &AetherDspWidget::dspMethodUserToggled,
            this, [this](const QString&, bool) {
        m_aetherDspModePolicy.noteUserOverride();
    });

    // NR2
    connect(w, &AetherDspWidget::nr2GainMaxChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr2GainMax(v); });
    });
    connect(w, &AetherDspWidget::nr2GainFloorChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr2GainFloor(v); });
    });
    connect(w, &AetherDspWidget::nr2GainSmoothChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr2GainSmooth(v); });
    });
    connect(w, &AetherDspWidget::nr2QsppChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr2Qspp(v); });
    });
    connect(w, &AetherDspWidget::nr2GainMethodChanged, this, [this](int m) {
        QMetaObject::invokeMethod(m_audio, [this, m]() { m_audio->setNr2GainMethod(m); });
    });
    connect(w, &AetherDspWidget::nr2NpeMethodChanged, this, [this](int m) {
        QMetaObject::invokeMethod(m_audio, [this, m]() { m_audio->setNr2NpeMethod(m); });
    });
    connect(w, &AetherDspWidget::nr2Post2SettingsChanged, this, [this]() {
        // Every post-processing control writes to Nr2SettingsModel first, so
        // the engine re-reads the group rather than being handed one value.
        QMetaObject::invokeMethod(m_audio, [this]() { m_audio->applyNr2Post2Settings(); });
    });
    connect(w, &AetherDspWidget::nr2AeFilterChanged, this, [this](bool on) {
        QMetaObject::invokeMethod(m_audio, [this, on]() { m_audio->setNr2AeFilter(on); });
    });
    // NR4
    connect(w, &AetherDspWidget::nr4ReductionChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr4ReductionAmount(v); });
    });
    connect(w, &AetherDspWidget::nr4SmoothingChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr4SmoothingFactor(v); });
    });
    connect(w, &AetherDspWidget::nr4WhiteningChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr4WhiteningFactor(v); });
    });
    connect(w, &AetherDspWidget::nr4AdaptiveNoiseChanged, this, [this](bool on) {
        QMetaObject::invokeMethod(m_audio, [this, on]() { m_audio->setNr4AdaptiveNoise(on); });
    });
    connect(w, &AetherDspWidget::nr4NoiseMethodChanged, this, [this](int m) {
        QMetaObject::invokeMethod(m_audio, [this, m]() { m_audio->setNr4NoiseEstimationMethod(m); });
    });
    connect(w, &AetherDspWidget::nr4MaskingDepthChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr4MaskingDepth(v); });
    });
    connect(w, &AetherDspWidget::nr4SuppressionChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr4SuppressionStrength(v); });
    });
    // DFNR
    // RN2
    connect(w, &AetherDspWidget::rn2DryMixChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setRn2DryMix(v); });
    });
    connect(w, &AetherDspWidget::dfnrAttenLimitChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setDfnrAttenLimit(v); });
    });
    connect(w, &AetherDspWidget::dfnrPostFilterBetaChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setDfnrPostFilterBeta(v); });
    });
    // MNR
    connect(w, &AetherDspWidget::mnrStrengthChanged, this, [this](float v) {
        QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setMnrStrength(v); });
    });
    // NR2 enable: route through enableNr2WithWisdom so FFTW plans are
    // ready before AudioEngine constructs SpectralNR — direct enable on
    // the audio thread can leave plans incompatible with the runtime
    // FFTW version and crash the next feedAudioData. (#2275 / NR4→NR2)
    connect(w, &AetherDspWidget::nr2EnableWithWisdomRequested,
            this, &MainWindow::enableNr2WithWisdom);
}


void MainWindow::wireVfoTelemetry(VfoWidget* vfo, SliceModel* s)
{
    if (!vfo || !s) {
        return;
    }

    auto* relativeTimer = new QTimer(vfo);
    relativeTimer->setInterval(100);
    connect(relativeTimer, &QTimer::timeout, vfo, [this, vfo, id = s->sliceId()] {
        const auto& meters = m_radioModel.meterModel();
        const MeterDef* def = meters.meterDef(meters.findMeter("SLC", "LEVEL", id));
        if ((def && def->unit == "dBFS") || vfo->relativeSignalLevel()) {
            vfo->setRelativeSignalLevel(meters.relativeLevelForSlice(id), def ? def->unavailableReason : QString());
        }
    });
    relativeTimer->start();
    // Feed S-meter per-slice — only this VFO's slice level
    const int sid = s->sliceId();
    const QPointer<VfoWidget> vfoPtr(vfo);
    connect(&m_radioModel.meterModel(), &MeterModel::sLevelChanged,
            vfo, [this, vfoPtr, sid](int sliceIndex, float dbm) {
        if (sliceIndex == sid
            && (!m_kiwiSdrManager
                || m_kiwiSdrManager->assignedProfileForSlice(sid).isEmpty())) {
            deferReceivePresentation(
                ReceivePresentationSource::Flex,
                ReceivePresentationSurface::Meter,
                [this, vfoPtr, sid, dbm]() {
                    if (!vfoPtr
                        || (m_kiwiSdrManager
                            && !m_kiwiSdrManager
                                    ->assignedProfileForSlice(sid).isEmpty())) {
                        return;
                    }
                    vfoPtr->setSignalLevel(dbm);
                },
                QString::number(sid));
        }
    });
    // Feed ESC meter per-slice — signal strength after ESC processing
    connect(&m_radioModel.meterModel(), &MeterModel::escLevelChanged,
            vfo, [this, vfoPtr, sid](int sliceIndex, float dbm) {
        if (sliceIndex == sid) {
            deferReceivePresentation(
                ReceivePresentationSource::Flex,
                ReceivePresentationSurface::Meter,
                [vfoPtr, dbm]() {
                    if (vfoPtr) {
                        vfoPtr->setEscLevel(dbm);
                    }
                },
                QString::number(sid));
        }
    });
    // Feed the SmartMTR TX scales: mic level + compression (dBFS / dB) from
    // micMetersChanged, and forward power + SWR from txMetersChanged. The VFO
    // shows the operator-selected meter only on its own TX slice while
    // transmitting. No amp-operate gate (unlike the analog S-Meter below): the
    // meter reports the truth of whatever the operator selected.
    // The mic value is the same "transmit level" the S-meter's Level face
    // shows (MeterModel::transmitLevelFaceValue): MICPEAK on a radio that
    // publishes no MIC meter (HL2), where MIC would sit on its floor.
    connect(&m_radioModel.meterModel(), &MeterModel::micMetersChanged,
            vfo, [this, vfo](float micLevel, float, float micPeak, float compPeak) {
        vfo->setMicLevel(
            m_radioModel.meterModel().transmitLevelFaceValue(micLevel, micPeak), micPeak);
        vfo->setTxCompression(compPeak);
    });
    connect(&m_radioModel.meterModel(), &MeterModel::txMetersChanged,
            vfo, [vfo](float fwd, float swr, bool swrValid) {
        vfo->setTxPower(fwd);
        // Absent SWR keeps the widget's idle value rather than a stale ratio.
        vfo->setTxSwr(swrValid ? swr : 0.0f);
    });
    auto updateVfoTxGate = [this, vfo]() {
        const auto& tx = m_radioModel.transmitModel();
        vfo->setTransmitting(tx.isTransmitting() || tx.isTuning()
                             || m_radioModel.isRadioTransmitting());
    };
    connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            vfo, [updateVfoTxGate](bool) { updateVfoTxGate(); });
    connect(&m_radioModel.transmitModel(), &TransmitModel::tuneChanged,
            vfo, [updateVfoTxGate](bool) { updateVfoTxGate(); });
    connect(&m_radioModel, &RadioModel::radioTransmittingChanged,
            vfo, [updateVfoTxGate](bool) { updateVfoTxGate(); });
    updateVfoTxGate();
    connect(&m_radioModel, &RadioModel::antListChanged,
            vfo, &VfoWidget::setAntennaList);
}


void MainWindow::refreshPanSliceTitle(PanadapterApplet* applet)
{
    if (!applet) {
        return;
    }
    QList<PanSliceTitle::SliceOnPan> slices;
    for (auto* sl : m_radioModel.slices()) {
        slices.append({sl->sliceId(), sl->panId()});
    }
    const int id = PanSliceTitle::pick(applet->panId(), m_activeSliceId,
                                       applet->titleSliceId(), slices);
    SliceModel* sl = id >= 0 ? m_radioModel.slice(id) : nullptr;
    if (sl) {
        applet->setSliceId(id, sl->letter());
    } else {
        applet->clearSliceTitle();
    }
}

bool MainWindow::reattachSliceVisualsToPanadapter(SliceModel* s)
{
    // (No m_applyingLayout guard: that flag is never set anywhere — a dead
    // remnant of the old delete/recreate layout path. The sibling guards in
    // onSliceAdded/onSliceRemoved are equally inert; flagged for cleanup.)
    if (!s) {
        return false;
    }

    SpectrumWidget* target = nullptr;
    if (m_panStack && !s->panId().isEmpty()) {
        target = m_panStack->spectrum(s->panId());
    } else {
        target = spectrum();
    }
    if (!target) {
        return false;
    }

    const int sliceId = s->sliceId();
    VfoWidget* targetVfo = target->vfoWidget(sliceId);

    if (m_panStack) {
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            if (!applet) {
                continue;
            }
            SpectrumWidget* sw = applet->spectrumWidget();
            if (!sw || sw == target) {
                continue;
            }
            sw->removeSliceOverlay(sliceId);
            if (!sw->vfoWidget(sliceId)) {
                continue;
            }
            if (!targetVfo) {
                targetVfo = sw->takeVfoWidget(sliceId);
                if (targetVfo) {
                    target->adoptVfoWidget(sliceId, targetVfo);
                }
            } else {
                sw->removeVfoWidget(sliceId);
            }
        }
    }

    if (!targetVfo) {
        targetVfo = target->addVfoWidget(sliceId);
        if (targetVfo) {
            targetVfo->setCwAutotuneLicensed(m_radioModel.cwAutotuneLicensed());
            targetVfo->setHasExtendedDsp(m_radioModel.hasExtendedDspFilters());
            targetVfo->setHasRadioSideDsp(m_radioModel.hasRadioSideDsp());
            targetVfo->setHasLmsNoiseFilters(m_radioModel.hasLmsNoiseFilters());
            targetVfo->setHasManualNotch(m_radioModel.hasManualNotch());
            targetVfo->setHasHostNoiseBlanker(m_radioModel.hasHostNoiseBlanker());
            targetVfo->setRadioFilterControl(m_radioModel.radioFilterControl(s->sliceId()));
            targetVfo->setRadioFilterWidths(m_radioModel.radioFilterWidthsHz());
            wireVfoWidget(targetVfo, s);
            targetVfo->setDiversityAllowed(m_radioModel.isDiversityAllowed());
            wireVfoTelemetry(targetVfo, s);
#ifdef HAVE_RADE_V2
            // Parity with onSliceAdded: a deferred-attach slice can already
            // be in FDVU/FDVL when its pan finally lands (#4037 review).
            if (s->mode().startsWith("FDV")) {
                activateFdvDisplay(sliceId);
            }
#endif
#ifdef AETHER_ENABLE_RADE_V2
            if (m_radeV2 && m_radeV2->sliceId() == sliceId) { showRadeV2OnVfo(targetVfo); }
#endif
        }
    }

    if (targetVfo && sliceId == m_activeSliceId) {
        target->setActiveVfoWidget(sliceId);
    }
    if (m_panStack && !s->panId().isEmpty()) {
        if (PanadapterApplet* applet = m_panStack->panadapter(s->panId())) {
            applet->setSliceId(sliceId, s->letter());
        }
    }

    pushSliceOverlay(s);
    target->setSliceOverlayLetter(sliceId, s->letter());
    if (s->isTxSlice()) {
        if (m_panStack) {
            for (PanadapterApplet* applet : m_panStack->allApplets()) {
                if (applet && applet->spectrumWidget()) {
                    applet->spectrumWidget()->setHasTxSlice(
                        applet->spectrumWidget() == target);
                }
            }
        } else if (m_panApplet && m_panApplet->spectrumWidget()) {
            m_panApplet->spectrumWidget()->setHasTxSlice(true);
        }
        syncTxWaterfallSliceToSpectrums();
    }
    return true;
}


void MainWindow::refreshTunerPortFrequency()
{
    m_passiveAmpModel.setTxFrequencyMhz(
        Kxpa100RadioAssociation::effectiveTxFrequencyKhz(&m_radioModel) / 1000.0);
    if (m_appletPanel && m_appletPanel->kxpa100Applet()) {
        m_appletPanel->kxpa100Applet()->setRadioContext(
            m_radioModel.isConnected() ? m_radioModel.nickname() : QString(),
            Kxpa100RadioAssociation::effectiveTxFrequencyKhz(&m_radioModel),
            (m_kxpa100Association && m_kxpa100Association->associated()));
    }
    // Match the active plan's segments to the KPA's fixed band selectors.
    // These broad search windows classify bands; the plan owns their edges.
    SliceModel* kpaTx = m_radioModel.isConnected() && m_radioModel.backendCanTransmit()
        ? m_radioModel.txSlice() : nullptr;
    int kpaBand = -1;
    QString kpaSource;
    // Repeater duplex left set outside FM still moves the TX frequency (#7702).
    const bool duplexAllModes = kpaTx
        && m_radioModel.backendCapabilities().vfoWideRepeaterDuplex.has_value();
    if (kpaTx && m_bandPlanMgr) {
        const double mhz = kpaTx->frequency()
            + kpaTx->effectiveTxOffsetMhz(duplexAllModes)
            + (kpaTx->xitOn() ? kpaTx->xitFreq() / 1.0e6 : 0.0);
        static constexpr double windows[][2] = {
            {1.5, 2.5}, {3.0, 4.5}, {5.0, 5.6}, {6.5, 7.5}, {9.8, 10.4},
            {13.5, 14.8}, {17.5, 18.5}, {20.5, 21.8}, {24.5, 25.3}, {27.5, 30.0}, {49.0, 55.0}
        };
        for (int band = 0; band <= 10; ++band) {
            const auto regions = m_bandPlanMgr->contiguousRegionsForBand(windows[band][0], windows[band][1]);
            for (const auto& region : regions) {
                if (mhz >= region.lowMhz && mhz <= region.highMhz) { kpaBand = band; break; }
            }
            if (kpaBand >= 0) { break; }
        }
        kpaSource = QStringLiteral("%1 · %2 MHz").arg(kpaTx->letter()).arg(mhz, 0, 'f', 6);
    }
    const bool transmitting = m_radioModel.transmitModel().isTransmitting();
    std::optional<int> kpa1500Khz;
    if (kpaTx) {
        const double mhz = kpaTx->frequency()
            + kpaTx->effectiveTxOffsetMhz(duplexAllModes)
            + (kpaTx->xitOn() ? kpaTx->xitFreq() / 1.0e6 : 0.0);
        m_kat500Model.setEffectiveTxFrequencyHz(qRound64(mhz * 1.0e6));
        kpa1500Khz = static_cast<int>(qRound64(mhz * 1.0e3));
    }
    // The KPA1500 follows whichever slice holds the TX flag (split, XIT and
    // FM offset included); band changes are held while transmitting.
    const bool radioTransmitting = m_radioModel.isRadioTransmitting();
    m_kpa1500Conn.setTxFrequency(kpa1500Khz, transmitting, radioTransmitting);
    m_kpa500Conn.setTxContext(kpaBand, kpaSource, transmitting, radioTransmitting);
    if (m_appletPanel && m_appletPanel->kpa500Applet()) {
        m_appletPanel->kpa500Applet()->setRadioTransmitting(transmitting || radioTransmitting);
    }

    if (!m_appletPanel || !m_appletPanel->tunerApplet()) return;
    // No radio, or no slice keyed for transmit, means there is no frequency
    // on the port — which the strip renders as N/A. Reporting the last one
    // seen would be worse than reporting nothing.
    SliceModel* tx = m_radioModel.isConnected() ? m_radioModel.txSlice() : nullptr;
    m_appletPanel->tunerApplet()->setPortAFrequencyMhz(tx ? tx->frequency() : 0.0);
    // The same slice's antenna decides which port each applet outlines, so it
    // is refreshed on every path that can change the transmit slice. The
    // amplifier resolves it through its own antenna → output map rather than
    // by a direct name comparison; both start from this one antenna.
    const QString txAnt = tx ? tx->txAntenna() : QString();
    m_appletPanel->tunerApplet()->setTxAntenna(txAnt);
    if (m_appletPanel->ampApplet()) m_appletPanel->ampApplet()->setTxAntenna(txAnt);
}

void MainWindow::onSliceAdded(SliceModel* s)
{
    // During layout transition, spectrums are being destroyed/recreated — skip
    if (m_applyingLayout) return;

    qDebug() << "MainWindow: slice added" << s->sliceId();
    const bool firstSlice = (m_activeSliceId < 0);

    // A slice arriving on a pan with a live band-recall window is the radio
    // still rebuilding that pan. Extend the window (bounded) before anything
    // below consults it, so a rebuild slower than the base grace period stays
    // covered end to end instead of only for its first 1500 ms.
    m_bandRecallSelection.refresh(s->panId(), QDateTime::currentMSecsSinceEpoch());

    // First slice — wire everything up
    if (firstSlice) {
        // Bootstrap only: select for the UI but do NOT write active=1 during
        // connect enumeration. The first ENUMERATED slice is not necessarily the
        // radio's active one (which may not exist client-side yet); the adoption
        // check later in onSliceAdded() converges on the radio's s->isActive().
        // Mid-session creation into an empty list goes through TopologyFallback.
        const auto nowMs = QDateTime::currentMSecsSinceEpoch();
        if (m_connectSliceEnumeration.expiredUnused(nowMs)) {
            qCWarning(lcProtocol) << "MainWindow: connect slice enumeration window expired unused; falling back to TopologyFallback";
        } else if (m_connectSliceEnumeration.cancelled()) {
            qCDebug(lcProtocol) << "MainWindow: first slice arrived after connect slice enumeration closed";
        }
        const RadioSliceSelectionSource source =
            firstSliceSelectionSource(m_connectSliceEnumeration.isActive(nowMs));
        selectSliceFromRadioState(s, source);

        // Detect initial band from radio's frequency
        if (m_bandSettings.currentBand().isEmpty())
            m_bandSettings.setCurrentBand(BandSettings::bandForFrequency(s->frequency()));

        // Re-create audio stream if it was invalidated by a profile load.
        // Only create if PC Audio is enabled — if the user is listening
        // through the radio's hardware outputs, don't switch to PC. (#336)
        if (m_needAudioStream) {
            m_needAudioStream = false;
            if (AppSettings::instance().value("PcAudioEnabled", "True").toString() == "True")
                m_radioModel.createRxAudioStream();
        }

        // Restore client-side DSP (NR2/RN2) from last session.
        // Deferred so the VFO widget exists for button sync.
        QTimer::singleShot(500, this, [this]() {
            auto& settings = AppSettings::instance();
            if (Nr2SettingsModel::instance().config().enabled)
                enableNr2WithWisdom();
            else if (settings.value("ClientRn2Enabled", "False").toString() == "True")
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setRn2Enabled(true); });
            else if (settings.value("ClientNr4Enabled", "False").toString() == "True")
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setNr4Enabled(true); });
            else if (settings.value("ClientDfnrEnabled", "False").toString() == "True")
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setDfnrEnabled(true); });
            else if (settings.value("ClientMnrEnabled", "False").toString() == "True")
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setMnrEnabled(true); });
            else if (NnrSettings::enabled())
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setNnrEnabled(true); });
            // BNR not auto-restored — requires manual enable each session

            refreshCwDecodeState();
            refreshRttyDecodeState();
        });
    }

    // Restore per-slice DAX channel from last session (#1221), deferred until
    // the radio's initial slice status arrives, and skipped during profile
    // recall (profile slices keep their DAX). Only inside the post-connect
    // window (#4558): keys are list-position based, and a mid-session recreate
    // at the tail would read another slice's key. See DaxRestorePolicy.h.
    {
        const int sliceIdx = m_radioModel.slices().indexOf(s);
        const QString key = sliceIdx >= 0
            ? DaxRestorePolicy::keyForIndex(sliceIdx) : QString();
        const int savedDax = key.isEmpty()
            ? 0 : AppSettings::instance().value(key, "0").toInt();
        // Resolve the key before branching so the skip path can say whether a
        // restore was actually suppressed. Logging every mid-session add would
        // report "skipping" for the overwhelmingly common case of no key at
        // all, which is noise in exactly the captures this logging exists for.
        const bool radioHasDax = m_radioModel.backendCapabilities().hasDaxStreams;
        if (m_radioModel.daxChannelReserved(savedDax)) {
            // A program on the radio (the WSPR receiver) holds that channel;
            // putting it on our slice would take it from theirs (#7139).
            qCDebug(lcDax) << "MainWindow: skipping last-session DAX restore"
                           << key << "=" << savedDax << "for slice" << s->sliceId()
                           << ": a reserved slot holds that channel";
        } else if (m_daxRestore.shouldRestore(savedDax, radioHasDax)) {
            // QPointer guards against a dangling slice: a raw SliceModel*
            // stays non-null after the slice is destroyed, so the `s &&`
            // check below is only meaningful if the capture auto-nulls.
            // Removing the slice within this 300 ms window (rapid
            // add/remove) would otherwise dereference freed memory. (#3646)
            QPointer<SliceModel> sp(s);
            QTimer::singleShot(300, this, [this, sp, savedDax, key]() {
                if (sp && !profileLoadRadioStateWritesHeld()
                    && !m_radioModel.daxChannelReserved(savedDax)) {
                    // The send path below (SliceModel::controlRequested) has no
                    // logging of its own; without this line the restore is
                    // invisible in any capture (#4558).
                    qCDebug(lcDax) << "MainWindow: restoring last-session DAX"
                                   << key << "=" << savedDax
                                   << "to slice" << sp->sliceId();
                    sp->setDaxChannel(savedDax);
                }
            });
        } else if (savedDax > 0 && !radioHasDax) {
            qCDebug(lcDax) << "MainWindow: skipping last-session DAX restore"
                           << key << "=" << savedDax
                           << "on a radio without DAX channels, slice"
                           << s->sliceId();
        } else if (savedDax > 0) {
            qCDebug(lcDax) << "MainWindow: skipping last-session DAX restore"
                           << key << "=" << savedDax
                           << "for mid-session slice add, id" << s->sliceId()
                           << "(#4558)";
        }
    }

    // Re-claim TX assignment after profile load or slice recreation (#145).
    // The radio sets tx=1 on the slice but tx_client_handle may be 0x00000000
    // if the slice was destroyed and recreated (e.g. by profile global load).
    // During profile recall, RadioModel's profile-load hold suppresses this
    // slice write so it cannot fight the radio's restored profile state.
    if (s->isTxSlice()) {
        s->setTxSlice(true);
    }

    // Keep the radio-side TX DAX flag aligned when the TX slice or mode changes.
    // SmartSDR DAX2 on Windows owns both the dax_tx stream and the radio's
    // `transmit dax` flag, so Windows is a no-op here — AetherSDR must not
    // toggle that flag on slice-mode transitions (e.g. band-stack restore)
    // because doing so parks DAX2's TX Stream in Busy. (#2315)
    auto updateDaxTxMode = [this]() {
        if (!m_radioModel.backendCapabilities().canTransmit) { return; }
        bool isDigital = false;
        for (auto* sl : m_radioModel.slices()) {
            if (sl->isTxSlice()) {
                isDigital = isDaxTxMode(sl->mode());
                break;
            }
        }
        // Digital modes need dax=1 for TX audio only where AetherSDR owns the
        // dax_tx feed (macOS / PipeWire); elsewhere leave the radio's flag so
        // digital TX stays on the mic input (#2273). Not on Windows: SmartSDR
        // DAX2 owns `transmit dax`, and a `transmit set dax=0` from a mode change
        // parks its TX stream in Busy (#2315).
#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
        m_audio->setDaxTxMode(isDigital);
        // `transmit dax` and DAX TX streams belong to Flex's command plane.
        // Icom and the other typed-seam backends carry their audio through the
        // backend itself; pushing the Flex flag on connect or on a TX-mode
        // change is both inert and an operator-facing unsupported-control
        // warning. setDaxTxMode() above still switches the local TX feed, so
        // TransmitModel's daxOn() does not follow digital modes on these
        // backends.
        if (m_radioModel.hasCommandPlane() && !profileLoadRadioStateWritesHeld()) {
            m_radioModel.transmitModel().setDax(isDigital);
            if (isDigital) {
                m_radioModel.ensureDaxTxStream(DaxTxRequestReason::HostedDaxBridge);
            }
        }
#else
        Q_UNUSED(isDigital);
#endif
    };
    connect(s, &SliceModel::modeChanged, this, updateDaxTxMode);
    connect(s, &SliceModel::txSliceChanged, this, updateDaxTxMode);

    // Status-bar toast on the first blocked tune of a sustained sequence.
    // Driven by SliceModel's lockedFeedbackActiveChanged (false→true edge),
    // which gives natural dedup — a stuck MIDI knob or held keyboard arrow
    // generates one toast, not one per event. The on-screen LOCKED overlay
    // on the VFO/RX freq label handles the per-event visual feedback. (#2984)
    connect(s, &SliceModel::lockedFeedbackActiveChanged, this, [this](bool active) {
        if (active)
            statusBar()->showMessage(tr("Slice is locked — unlock to tune."), 3000);
    });
    updateDaxTxMode();  // set initial state from current TX slice mode

    // Push overlay for this slice to the spectrum widget
    pushSliceOverlay(s);
    connect(s, &SliceModel::inCaptureChanged, this, [this, s](bool) {
        pushSliceOverlay(s);
        updateAetherDspModePolicy();
    });

    // Set the panadapter applet's slice label (e.g. "Slice B") based on
    // which pan this slice belongs to
    if (m_panStack && !s->panId().isEmpty()) {
        if (auto* applet = m_panStack->panadapter(s->panId()))
            applet->setSliceId(s->sliceId(), s->letter());
    }

    // Set initial hasTxSlice for waterfall freeze logic
    if (s->isTxSlice()) {
        if (auto* sw = spectrumForSlice(s))
            sw->setHasTxSlice(true);
    }

    // Sync show-TX-in-waterfall on first slice
    if (auto* sw = spectrumForSlice(s))
        sw->setShowTxInWaterfall(
            m_radioModel.transmitModel().showTxInWaterfall());
    syncTxWaterfallSliceToSpectrums();

    // Per-client letter (#2606) — keep spectrum overlay synced so the
    // slice marker / passband colour follows the badge in RadioIndexed
    // display mode.  Also push the current letter once now in case it
    // was already set at slice creation.
    if (auto* sw = spectrumForSlice(s))
        sw->setSliceOverlayLetter(s->sliceId(), s->letter());
    connect(s, &SliceModel::letterChanged, this,
            [this, s](const QString& letter) {
        if (auto* sw = spectrumForSlice(s))
            sw->setSliceOverlayLetter(s->sliceId(), letter);
        // Also fires when the slice-letter display mode is toggled.
        if (m_panStack) {
            for (auto* applet : m_panStack->allApplets()) {
                if (applet && applet->titleSliceId() == s->sliceId())
                    applet->setSliceId(s->sliceId(), letter);
            }
        }
        if (centerLockActiveForSlice(s)) {
            persistCenterLockForSlice(s);
        } else {
            restoreCenterLockForPan(s->panId());
        }
    });
    restoreCenterLockForPan(s->panId());

    // Match radio status echoes to local tune commands so desktop tuning does
    // not look like an external CAT-driven QSY.
    connect(s, &SliceModel::frequencyCommandIssued, this,
            [this, s](double mhz) {
        m_pendingSliceFrequencyEchoes.record(
            s->sliceId(), mhz, QDateTime::currentMSecsSinceEpoch());
    });
    connect(s, &SliceModel::frequencyStatusReported, this,
            [this, s](double mhz) {
        const bool sliceA = s->letter() == QLatin1String("A");
        const bool splitRxSlice = s->sliceId() == m_splitRxSliceId;
        if (m_pendingSliceFrequencyEchoes.consume(
                s->sliceId(), mhz, QDateTime::currentMSecsSinceEpoch())) {
            if (m_splitActive && sliceA && splitRxSlice) {
                m_splitRxFrequencyMhz = mhz;
            }
            return;
        }
        // Slice A is the CAT FA/ZZFA target. Radio status carries no client
        // identity, so an unmatched update from any client is indistinguishable.
        if (!sliceA || !splitRxSlice) {
            return;
        }
        if (AetherSDR::shouldCloseSplitOnQsyObservation(
                m_splitQsySettings, m_splitActive, true, mhz,
                m_splitRxFrequencyMhz)) {
            qCDebug(lcDevices) << "Disabling split after RX QSY from"
                               << m_splitRxFrequencyMhz << "to" << mhz;
            disableSplit();
        }
    });

    // Connect slice state changes → spectrum overlay updates
    connect(s, &SliceModel::frequencyChanged, this, [this, s](double mhz) {
        // Don't snap overlay back to stale radio-confirmed freq during active
        // encoder tuning — the optimistic VFO position is already ahead (#1524)
        bool activeTuning = false;
#ifdef HAVE_SERIALPORT
        activeTuning = activeTuning || m_flexCoalesceTimer.isActive();
#endif
#ifdef HAVE_MIDI
        activeTuning = activeTuning || m_midiTuneIdleTimer.isActive();
#endif
        // HID encoder frequency tuning routes through applyFlexControlWheelAction,
        // so m_flexCoalesceTimer above already covers it.
        const bool memoryRevealPending = (m_pendingMemoryRevealSliceId == s->sliceId());
        SliceModel* active = m_radioModel.slice(m_activeSliceId);
        const bool activeDiversityPartner = isSameDiversityReceivePair(active, s);
        SliceModel* dragTarget = m_radioModel.slice(m_sliceDragTargetSliceId);
        const bool dragDiversityPartner = isSameDiversityReceivePair(dragTarget, s);
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        const bool dragEchoHoldActive =
            m_sliceDragInProgress
            || (m_sliceDragEchoHoldUntilMs > 0 && nowMs < m_sliceDragEchoHoldUntilMs);
        const bool dragTargetSlice =
            m_sliceDragTargetSliceId >= 0
            && (s->sliceId() == m_sliceDragTargetSliceId || dragDiversityPartner);
        const bool confirmedControls = m_radioModel.confirmsReceiveControls();
        if (!confirmedControls && dragEchoHoldActive && dragTargetSlice
            && m_sliceDragTargetMhz > 0.0 && !memoryRevealPending) {
            const int sliceId = s->sliceId();
            QTimer::singleShot(0, this, [this, sliceId]() {
                const double displayMhz = m_sliceDragTargetMhz;
                if (displayMhz <= 0.0) {
                    return;
                }
                if (!m_sliceDragInProgress
                    && QDateTime::currentMSecsSinceEpoch() >= m_sliceDragEchoHoldUntilMs) {
                    return;
                }
                SliceModel* slice = m_radioModel.slice(sliceId);
                if (!slice) {
                    return;
                }
                pushSliceFrequencyToOverlays(slice, displayMhz);
            });
            return;
        }
        if (!confirmedControls && activeTuning
            && (s->sliceId() == m_activeSliceId || activeDiversityPartner)
            && !memoryRevealPending) {
            return;
        }

        m_updatingFromModel = true;
        pushSliceFrequencyToOverlays(s, mhz);
        m_updatingFromModel = false;
        if (s->isTxSlice())
            syncTxWaterfallSliceToSpectrums();

        if (memoryRevealPending) {
            const double targetMhz = m_pendingMemoryRevealTargetMhz;
            if (memoryRevealTargetMatches(mhz, targetMhz)) {
                m_pendingMemoryRevealSliceId = -1;
                m_pendingMemoryRevealTargetMhz = 0.0;
                const double revealMhz = targetMhz > 0.0 ? targetMhz : mhz;
                const TuneCenteringResult result =
                    revealFrequencyIfNeeded(s, revealMhz,
                                            TuneIntent::CommandedTargetCenter,
                                            "memory-apply");
                logTunePolicyDecision("memory-apply", TuneIntent::CommandedTargetCenter,
                                      mhz, revealMhz, result);
            } else {
                qCDebug(lcProtocol).noquote().nospace()
                    << "MainWindow: deferring memory reveal for intermediate echo slice="
                    << s->sliceId()
                    << " echo_mhz=" << QString::number(mhz, 'f', 6)
                    << " target_mhz=" << QString::number(targetMhz, 'f', 6);
            }
        }

        if (s->isTxSlice() || s->sliceId() == m_swrSweep.sliceId) {
            clearSwrSweepForBandChange(s->sliceId(), s->panId(),
                                       BandSettings::bandForFrequency(mhz));
        }

        // Feed frequency to Antenna Genius for band→antenna recall
        if (s->sliceId() == m_activeSliceId)
            m_antennaGenius.setRadioFrequency(mhz);

#ifdef HAVE_HIDAPI
        if (s->sliceId() == m_activeSliceId)
            updateTMate2Display();
#endif
    });

    // Feed current frequency immediately (AG may connect later and reprocess).
    if (s->sliceId() == m_activeSliceId && s->frequency() > 0.0)
        m_antennaGenius.setRadioFrequency(s->frequency());

    connect(s, &SliceModel::filterChanged, this, [this, s](int lo, int hi) {
        // The TX mask is separate state on every spectrum, so it follows every
        // filter change; only the dragged overlay waits out a drag (#764).
        if (s->isTxSlice())
            syncTxWaterfallSliceToSpectrums();
        auto* sw = spectrumForSlice(s);
        if (!sw) return;
        // Skip this slice's overlay while its filter edge is being dragged — the
        // radio's echo would overwrite the drag position, causing snap-to-zero (#764)
        if (sw->isDraggingFilterOf(s->sliceId())) return;
        sw->setSliceOverlay(s->sliceId(), s->frequency(),
            lo, hi, s->isTxSlice(), s->sliceId() == m_activeSliceId,
            s->mode(), s->rttyMark(), s->rttyShift(),
            s->ritOn(), s->ritFreq(), s->xitOn(), s->xitFreq(),
            s->diversity(), s->isDiversityParent(),
            s->isDiversityChild(), s->diversityIndex(), s->rttyMarkRelative());
    });
    // Each pan renders its own slice's accepted threshold, including updates
    // to background Auto receivers.
    const auto syncSquelchLine = [this, s] {
        if (s != squelchSliceForPan(s->panId())) { return; }
        if (SpectrumWidget* sw = spectrumForSlice(s)) {
            const bool eligible = DisplaySquelchRouting::scaleForSlice(s, m_radioModel).has_value();
            sw->setSquelchLine(s->squelchOn() && eligible && !s->squelchAwaitingModeReport()
                && kiwiSdrProfileForPan(s->panId()).isEmpty() && !sw->kiwiSdrWaterfallActive(),
                s->squelchLevel());
        }
    };
    connect(s, &SliceModel::squelchChanged, this, syncSquelchLine);
    // A periodic same-mode poll must never restart a manual line's hide timer.
    connect(s, &SliceModel::squelchModeReportSettled, this, syncSquelchLine);
    // The squelch scale is per mode (an HL2 FM gate has no dB place).
    connect(s, &SliceModel::modeChanged, this, [this, s](const QString&) {
        if (!DisplaySquelchRouting::scaleForSlice(s,
                m_radioModel)) {
            if (s->displayAutoSquelch()) {
                s->setRestoreManualSquelchAfterMode(true);
            }
            const auto published = m_radioModel.backendCapabilities().squelchLevelScale;
            if (s != activeSlice() && published
                && published->controlUnavailableModes.contains(s->mode())
                && !isCwMode(s->mode())
                && (s->squelchOn() || s->displayAutoSquelch())) {
                s->suspendSquelchForDataMode();
            }
            s->setDisplayAutoSquelch(false);
        } else if (s != activeSlice() && !s->externalReceiveReplacementActive()
            && s->restoreManualSquelchAfterMode()) {
            s->restoreManualSquelchAfterModeChange();
        }
        syncSquelchScaleToUi();
        syncActiveSliceAutoSquelchToSpectrums();
        syncActiveSliceSquelchLineToSpectrums();
    });
    connect(s, &SliceModel::externalReceiveSquelchChanged,
            this, [this, s](bool on, int level) {
        const bool kiwiAssigned = m_kiwiSdrManager
            && !m_kiwiSdrManager->assignedProfileForSlice(s->sliceId()).isEmpty();
        if (!kiwiAssigned) {
            return;
        }
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
        if (SpectrumWidget* sw = spectrumForSlice(s)) {
            sw->setKiwiSdrSquelchLine(
                on, kiwiSdrSquelchMarginDbForSliceLevel(s, level),
                s->externalReceiveAutoSquelchOn());
        }
        if (s == activeSlice()) {
            syncActiveSliceSquelchLineToSpectrums();
        }
    });
    connect(s, &SliceModel::displayAutoSquelchChanged, this, [this] {
        syncSquelchScaleToUi();
        syncActiveSliceAutoSquelchToSpectrums();
        syncActiveSliceSquelchLineToSpectrums();
    });
    syncSquelchScaleToUi();
    syncActiveSliceAutoSquelchToSpectrums();
    syncActiveSliceSquelchLineToSpectrums();

    connect(s, &SliceModel::txSliceChanged, this, [this, s](bool tx) {
        // Update hasTxSlice on all spectrums for waterfall freeze logic
        if (tx) {
            for (auto* pan : m_radioModel.panadapters()) {
                if (auto* sw = m_panStack ? m_panStack->spectrum(pan->panId()) : nullptr)
                    sw->setHasTxSlice(sw == spectrumForSlice(s));
            }
            if (!m_panStack && m_panApplet)
                m_panApplet->spectrumWidget()->setHasTxSlice(true);
        }
        if (auto* sw = spectrumForSlice(s))
            sw->setSliceOverlay(s->sliceId(), s->frequency(),
                s->filterLow(), s->filterHigh(), tx,
                s->sliceId() == m_activeSliceId,
                s->mode(), s->rttyMark(), s->rttyShift(),
                s->ritOn(), s->ritFreq(), s->xitOn(), s->xitFreq(),
                s->diversity(), s->isDiversityParent(),
                s->isDiversityChild(), s->diversityIndex(), s->rttyMarkRelative());
        syncTxWaterfallSliceToSpectrums();
        updateSplitState();
        // A radio-wide span control follows the TX slice's pane (#5750).
        syncPanSpanControlPlacement();

        // TX flag just moved — keyer availability follows the TX slice (#4173).
        updateKeyerAvailability();

        // Active follows TX slice (#1351) — switch the displayed/active slice
        // when an external program (e.g. WSJT-X) moves the TX flag
        if (tx && s->sliceId() != m_activeSliceId
            && AppSettings::instance().value("ActiveFollowsTxSlice", "False").toString() == "True") {
            setActiveSlice(s->sliceId());
        }
    });

    // When the radio notifies us that this slice became active, switch to it.
    // During a band-stack rebuild this is synchronization-only: FLEX can
    // transiently activate the surviving old-band slice, and revealing it
    // would send a stale pan-center command that undoes the selected band.
    connect(s, &SliceModel::activeChanged, this, [this, s](bool active) {
        if (!active) return;
        // Drop only our own optimistic edge, which setActiveSliceInternal
        // brands as it emits. Comparing against m_activeSliceId instead would
        // also drop a radio-originated re-activation of the already-selected
        // slice — another client toggling active away and back, or a profile
        // load replaying status — and that must still resync the UI and
        // reveal the slice, as it did before this guard existed.
        if (s->sliceId() == m_optimisticActiveEdgeSliceId) return;
        selectSliceFromRadioState(
            s, RadioSliceSelectionSource::ActiveStatus);
    });

    // Update filter limits when the active slice's mode changes
    connect(s, &SliceModel::modeChanged, this, [this, s](const QString& mode) {
        if (s->sliceId() == m_activeSliceId)
            updateFilterLimitsForMode(mode);

        // Update spectrum overlay with new mode (for RTTY mark/space lines)
        pushSliceOverlay(s);
        if (s->isTxSlice())
            syncTxWaterfallSliceToSpectrums();

        // Show/hide CW decode panel and start/stop decoder.  Centralised
        // through refreshCwDecodeState() so the RX/TX toggle pair and
        // MOX state share one decision tree (#2417).
        if (s->sliceId() == m_activeSliceId) {
            refreshCwDecodeState();
            refreshRttyDecodeState();

        }
        // The radio supplies one already-mixed RX stream, so the most
        // restrictive audible slice controls the global client DSP state.
        updateAetherDspModePolicy();

        // CWX/DVK and their F1-F12 follow the TX slice (#4173); the ASR
        // indicator follows the active slice (#4825), so re-evaluate when either
        // changes mode. Compare via activeSlice(), the same call the gate makes
        // (it falls back to the first isActive() slice).
        if (s->isTxSlice() || activeSlice() == s)
            updateKeyerAvailability();
        // The FreeDV display and RAD2 share the VFO's status row, so whichever
        // the slice leaves clears it before the one it enters writes to it.
#ifdef HAVE_RADE_V2
        if (!mode.startsWith("FDV") && m_fdvDisplaySliceId == s->sliceId()) {
            deactivateFdvDisplay();
        }
#endif
#ifdef AETHER_ENABLE_RADE_V2
        followRadeV2Mode(s);
#endif
#ifdef HAVE_RADE_V2
        if (mode.startsWith("FDV")) {
            activateFdvDisplay(s->sliceId());
        }
#endif
    });

    // Update RTTY mark/space lines on spectrum when mark/shift changes;
    // the active slice's new mark and shift also go to the decoder and its combos.
    connect(s, &SliceModel::rttyMarkChanged, this, [this, s](int) {
        pushSliceOverlay(s);
        if (s->sliceId() == m_activeSliceId) refreshRttyDecodeState();
    });
    const auto refreshRttyPassband = [this, s] {
        pushSliceOverlay(s);
        if (s->sliceId() == m_activeSliceId) {
            refreshRttyDecodeState();
            pushRxFilterCutoffsToEq();
        }
    };
    connect(s, &SliceModel::rttyShiftChanged, this, refreshRttyPassband);
    connect(s, &SliceModel::rttyPassbandChanged, this, [s, refreshRttyPassband] {
        if (isRttyMode(s->mode())) { refreshRttyPassband(); }
    });

    connect(s, &SliceModel::ritChanged, this, [this, s](bool, int) { pushSliceOverlay(s); });
    connect(s, &SliceModel::xitChanged, this, [this, s](bool, int) {
        pushSliceOverlay(s);
        if (s->isTxSlice())
            syncTxWaterfallSliceToSpectrums();
    });

    // Handle slice migration between panadapters
    connect(s, &SliceModel::panIdChanged, this, [this, s](const QString&) {
        // Migration clears the active lock AND the old pan-slot's persisted
        // intent — the letter now lives on another pan; leaving the intent
        // would re-lock a future slice that inherits the letter (#3854
        // review). The remove/re-add body this branch originally carried is
        // superseded by #4037's reattachSliceVisualsToPanadapter.
        clearCenterLockForSlice(s->sliceId(), /*clearPersistedIntent=*/true);
        reattachSliceVisualsToPanadapter(s);
        // The pan the slice left must stop naming it.
        if (m_panStack) {
            for (auto* applet : m_panStack->allApplets()) {
                if (applet && applet->panId() != s->panId()
                    && applet->titleSliceId() == s->sliceId())
                    refreshPanSliceTitle(applet);
            }
        }
        // A migrated receiver starts from the new pan's floor, never an EWMA
        // inherited from the pan it left.
        for (SpectrumWidget* sw : findChildren<SpectrumWidget*>()) {
            sw->setAutoSquelchEnable(false);
        }
        syncSquelchScaleToUi();
        syncActiveSliceAutoSquelchToSpectrums();
        syncActiveSliceSquelchLineToSpectrums();
        // The TX slice moving pane moves a radio-wide span control (#5750).
        syncPanSpanControlPlacement();
        updateKiwiSdrVirtualTrackingForSlice(s);
        refreshKiwiSdrWaterfallAvailability();
        syncKiwiSdrPanadapterUiStates();
        syncKiwiSdrDiversityEscControls();
    });

    // Create a VfoWidget for this slice on the correct panadapter. When the
    // pan hasn't arrived yet (out-of-order reconnect), skip ONLY the widget
    // creation — reattachSliceVisualsToPanadapter() creates and wires it when
    // the pan lands. The slice-scoped wiring below must still run: it is all
    // pan-independent (every connect resolves the VFO dynamically at fire
    // time), and skipping it left the late-attached slice 90% wired — no
    // applet tab button, no split refresh on external TX-role changes, no
    // band-stack dwell (#4037 review).
    if (auto* swForVfo = spectrumForSlice(s)) {
        auto* vfo = swForVfo->addVfoWidget(s->sliceId());

        // Set the CW Autotune license before wireVfoWidget so rebuildFilterButtons
        // sees the correct value when setSlice() triggers the first build (#1356)
        vfo->setCwAutotuneLicensed(m_radioModel.cwAutotuneLicensed());

        // Set extended DSP flag before wireVfoWidget so the mode-change lambda
        // in setSlice() gates NRL/NRS/RNN/NRF visibility correctly (#2177)
        vfo->setHasExtendedDsp(m_radioModel.hasExtendedDspFilters());
        vfo->setHasRadioSideDsp(m_radioModel.hasRadioSideDsp());
        vfo->setHasLmsNoiseFilters(m_radioModel.hasLmsNoiseFilters());
        vfo->setHasManualNotch(m_radioModel.hasManualNotch());
        vfo->setHasHostNoiseBlanker(m_radioModel.hasHostNoiseBlanker());
        vfo->setRadioFilterControl(m_radioModel.radioFilterControl(s->sliceId()));
        vfo->setRadioFilterWidths(m_radioModel.radioFilterWidthsHz());

        wireVfoWidget(vfo, s);

        // NR2/RN2 are now wired permanently in wireVfoWidget — no
        // special handling needed here for active slice timing.

        // Show DIV button on dual-SCU radios (ModelCapabilities table, Principle I)
        vfo->setDiversityAllowed(m_radioModel.isDiversityAllowed());

        wireVfoTelemetry(vfo, s);
    }

#ifdef HAVE_RADE_V2
    // Reconnect scenario: slice may already be in FDVU/FDVL when AetherSDR
    // connects. Pan-independent — runs even when the VFO is deferred.
    if (s->mode().startsWith("FDV"))
        activateFdvDisplay(s->sliceId());
#endif
#ifdef AETHER_ENABLE_RADE_V2
    // The last session's mode is restored with the slice, so RAD2 arrives as it is.
    followRadeV2Mode(s);
#endif

    // The radio decides which slice holds TX, and a requested split shows only
    // while its TX slice does (#3726).
    connect(s, &SliceModel::txSliceChanged, this, [this](bool) { updateSplitState(); });

    // Slice Link bookkeeping: the eligible-peer roster follows diversity and
    // letter changes; a member entering diversity dissolves the link (the
    // radio couples diversity pairs itself — G4).
    connect(s, &SliceModel::diversityChanged, this, [this, s](bool on) {
        const int peerId = sliceLinkPeerOf(s->sliceId());
        if (on && peerId >= 0) {
            dissolveSliceLink(s->sliceId(), peerId,
                              "member entered diversity");
        }
        refreshSliceLinkUi();
    });
    connect(s, &SliceModel::letterChanged, this,
            [this](const QString&) { refreshSliceLinkUi(); });

    // Port A's readout follows the transmit slice, whichever slice that is
    // and wherever it is tuned. Both edges matter: a retune moves the
    // frequency, and the TX flag moving between slices changes which one to
    // read. Bound here so a slice that band recall re-created is re-bound too.
    connect(s, &SliceModel::frequencyChanged, this,
            [this](double) { refreshTunerPortFrequency(); });
    connect(s, &SliceModel::txSliceChanged, this,
            [this](bool) { refreshTunerPortFrequency(); });
    // Switching the transmit antenna moves which tuner port carries RF, with
    // no change of slice or frequency to notice it by.
    connect(s, &SliceModel::txAntennaChanged, this,
            [this](const QString&) { refreshTunerPortFrequency(); });
    connect(s, &SliceModel::xitChanged, this, [this](bool, int) { refreshTunerPortFrequency(); });
    connect(s, &SliceModel::txOffsetFreqChanged, this, [this](double) { refreshTunerPortFrequency(); });
    connect(s, &SliceModel::repeaterOffsetDirChanged, this,
            [this](const QString&) { refreshTunerPortFrequency(); });
    connect(s, &SliceModel::modeChanged, this, [this](const QString&) { refreshTunerPortFrequency(); });
    refreshTunerPortFrequency();

    // Reset band-stack auto-save dwell timer on every active-slice tune
    connect(s, &SliceModel::frequencyChanged, this, [this, s]() {
        if (s->sliceId() != m_activeSliceId) return;
        if (!m_bsAutoSaveTimer) return;
        if (profileLoadRadioStateWritesHeld()) return;
        const int dwellSec = BandStackSettings::instance().autoSaveDwellSeconds();
        if (dwellSec <= 0) return;
        m_bsAutoSaveTimer->start(dwellSec * 1000);
    });

    // Refresh slice tab buttons (#1278)
    if (s->isActive() && s->sliceId() != m_activeSliceId) {
        m_updatingFromModel = true;
        setActiveSliceInternal(s->sliceId(), false);
        m_updatingFromModel = false;
    }

    m_appletPanel->updateSliceButtons(m_radioModel.slices(), m_activeSliceId);
    refreshKiwiSdrSlices();
    refreshKiwiSdrWaterfallAvailability();
    syncKiwiSdrDiversityEscControls();

    // A slice can arrive already flagged as the TX slice (e.g. external split
    // created the TX slice out-of-band). Re-derive the split-pair from the model
    // so the panadapter pairs it without a GUI action. (#3726)
    updateSplitState();

    refreshSliceLinkUi();
    updateAetherDspModePolicy();

    // A slice can arrive ALREADY flagged TX: RadioModel applies its fields
    // before emitting sliceAdded, so the txSliceChanged lambda above never
    // sees the false->true edge. Re-derive once now, or on connect the live
    // span control stays on the fallback pane instead of the TX pane (#5750).
    syncPanSpanControlPlacement();
}

void MainWindow::requestSliceClose(int sliceId)
{
    // The ✕ button and the "Close Slice" menu are always offered, so the one
    // refusal an operator will actually meet is named rather than silent.
    // Everything else RadioModel::removeSlice() refuses is reported by the
    // model itself (sliceLifecycleFailed / commandDropped), once per session.
    if (m_radioModel.slices().size() <= 1) {
        statusBar()->showMessage(tr("Cannot close the last slice"), 4000);
        return;
    }
    // Capture before the request: a backend that confirms synchronously has
    // already retired the SliceModel by the time removeSlice() returns.
    const SliceModel* slice = m_radioModel.slice(sliceId);
    const bool lockOnSlice = centerLockActiveForSlice(slice);
    const QString panId = slice ? slice->panId() : QString();
    // A refused or pending request leaves the current receiver — and its
    // center lock — intact.
    if (!m_radioModel.removeSlice(sliceId))
        return;
    // Accepted: drop the operator's lock intent now, exactly as the pre-seam
    // close did before sending the wire command. Leaving it to onSliceRemoved
    // would preserve the persisted letter inside a band-recall grace window,
    // and a dormant intent re-locks whichever slice Flex next recycles into
    // that letter (#3854 review).
    if (lockOnSlice)
        clearCenterLockForPan(panId, /*clearPersistedIntent=*/true);
}

void MainWindow::onSliceRemoved(int id)
{
    if (m_applyingLayout) return;

    qDebug() << "MainWindow: slice removed" << id;

    // The removed slice may have been the transmit one, leaving port A with
    // no frequency to show.
    refreshTunerPortFrequency();

    // #4558: any LIVE removal ends the last-session DAX restore window — from
    // here on, slice adds are mid-session (band-stack recreates included) and
    // must keep their live radio state. The post-reconnect stale-slice prune
    // emits sliceRemoved too but is not live (slice(id) is non-null, same
    // discriminator as the Center Lock guard below) and must not end it.
    // The discriminator is one-directional and its failures are all safe —
    // DaxRestorePolicy::onSliceRemoved() has the enumeration and the argument.
    if (m_daxRestore.onSliceRemoved(/*liveRemoval=*/!m_radioModel.slice(id))) {
        qCDebug(lcDax) << "MainWindow: last-session DAX restore window closed"
                          " (live slice removal, id" << id << ")";
    }

    // Center Lock: a live removal clears the persisted letter intent (Flex
    // reuses letters lowest-free, so stale intent would re-lock an unrelated
    // slice), except during a band-stack recall, whose per-pan marker keeps
    // intent until the topology resolves. A non-null slice(id) means the
    // post-reconnect stale prune (live removals emit after leaving the model),
    // which belongs to the new slice: skip. Disconnect emits no sliceRemoved,
    // so intent survives reconnect.
    if (!m_radioModel.slice(id)) {
        bool preservePersistedIntent = false;
        for (auto it = m_centerLockSliceByPan.cbegin();
             it != m_centerLockSliceByPan.cend(); ++it) {
            if (it.value() == id && m_centerLockRebind.onSliceRemoved(it.key(), id)) {
                preservePersistedIntent = true;
                break;
            }
        }
        clearCenterLockForSlice(id, /*clearPersistedIntent=*/!preservePersistedIntent);
    }
    m_centerLockTuneHoldBySlice.remove(id);

    // Slice Link: dissolve when a member is genuinely going away, using the
    // same live-vs-prune reasoning as the Center Lock block above but keyed
    // on object identity — on the post-reconnect stale prune the id already
    // names a live new-session slice, so only dissolve when that live slice
    // is NOT the object the link holds (i.e. the prune targets our member).
    if (SliceLinkState* link = sliceLinkFor(id)) {
        const int aId = link->aId;
        const int bId = link->bId;
        SliceModel* live = m_radioModel.slice(id);
        SliceModel* member = (id == aId) ? link->a.data() : link->b.data();
        if (!live || live != member) {
            dissolveSliceLink(aId, bId, "member slice removed");
        }
    }
    refreshSliceLinkUi();

    // A band-stack recall drops and recreates the slice (same id), so defer a
    // KiwiSDR replacement's teardown across remove → re-add and let
    // onSliceAdded re-bind it (#4158; policy in KiwiRebindTracker). `live`
    // (slice(id) null) separates a real removal from the reconnect stale prune;
    // only live Kiwi removals defer, the prune cleans up immediately.
    const bool liveRemoval = !m_radioModel.slice(id);
    // Same reconstruction evidence as onSliceAdded, but a live removal cannot
    // name its pan — the slice has already left the model (see the comment on
    // the overlay cleanup below). Refresh every live window; see
    // BandRecallSelectionGuard::refreshAll for why that is the safe read.
    if (liveRemoval) {
        m_bandRecallSelection.refreshAll(QDateTime::currentMSecsSinceEpoch());
    }
    const QString kiwiRebindProfile = (liveRemoval && m_kiwiSdrManager)
        ? m_kiwiSdrManager->assignedProfileForSlice(id) : QString();
    const auto rebindAction =
        m_kiwiRebind.onSliceRemoved(id, liveRemoval, kiwiRebindProfile);
    if (rebindAction.kind == KiwiRebindTracker::RemoveAction::Defer) {
        // Leave the assignment and Kiwi connection intact during the window so
        // a re-bind is seamless. The pre-Kiwi mute may already have been
        // consumed by the band-recall preparation; the recreated slice then
        // snapshots its recalled band's own mute. If no recreation re-binds
        // it, the generation-safe expiry finalizes the teardown.
        const quint64 generation = rebindAction.generation;
        QTimer::singleShot(kBandRecallRecreateGraceMs, this, [this, id, generation]() {
            if (!m_kiwiRebind.onGraceExpired(id, generation)) {
                return;
            }
            m_kiwiSdrBandRecallPreparations.remove(id);
            m_kiwiSdrVirtualPreviousMute.remove(id);
            if (m_kiwiSdrManager) {
                m_kiwiSdrManager->clearSliceAssignment(id);
            }
            syncKiwiSdrPanadapterUiStates();
        });
    } else {
        m_kiwiSdrBandRecallPreparations.remove(id);
        m_kiwiSdrVirtualPreviousMute.remove(id);
        if (m_kiwiSdrManager) {
            m_kiwiSdrManager->clearSliceAssignment(id);
        }
    }
    syncKiwiSdrPanadapterUiStates();

    // Drop the adaptive-filter engine's per-slice smoothing/baseline state.
    // processFrame() only self-clears state for slices it still sees; a deleted
    // slice is never seen again, so without this a recreated slice reusing the
    // same id inherits the closed slice's baseline/fit (RFC #3878).
    if (m_adaptiveFilterEngine)
        m_adaptiveFilterEngine->resetSlice(id);

    if (id == m_cquam->sliceId()) {
        m_cquam->deactivate();
    }

#ifdef AETHER_ENABLE_RADE_V2
    // The RAD2 slice was closed out from under us.
    if (m_radeV2 && id == m_radeV2->sliceId())
        m_radeV2->deactivate();
#endif
#ifdef HAVE_RADE_V2
    // If the FreeDV display slice was closed, deactivate the FDV display
    if (id == m_fdvDisplaySliceId)
        deactivateFdvDisplay();
#endif

    // A Monitor TX hold on a slice that no longer exists ends now: the id can be
    // reused by the next slice, and a later release must not restore a mute
    // onto a slice the hold never touched. (#2242)
    // Deferred: the radio's status burst for the remaining slice is already
    // queued and would overwrite a synchronous restore (see recordSplitAudioMirror).
    endSplitMonitorForSlice(id, /*deferWrites=*/true);

    // If the split TX slice was closed, disable split
    if (m_splitActive && (id == m_splitTxSliceId || id == m_splitRxSliceId)) {
        // TX slice removed out-of-band (2nd client / front panel / rigctld),
        // not via the in-app SPLIT toggle. Reclaim TX onto the former RX slice
        // explicitly (mirror disableSplit). activeSlice() is wrong here:
        // onSliceAdded() auto-focuses the new TX slice, so the active slice is
        // the one just removed (already gone from the model -> nullptr, TX is
        // never reclaimed) or, if a third slice was focused, the WRONG slice,
        // which would be keyed via the radio command "slice set N tx=1".
        const int rxId = m_splitRxSliceId;   // capture before reset
        const QPointer<SliceModel> originalRx = m_splitRxIdentity;
        const bool txRemoved = id == m_splitTxSliceId;
        // Same learn-and-restore as disableSplit(). The TX slice model is
        // already gone here, so everything recorded comes from the mirror —
        // the reason it is kept live for the whole split. The restore is
        // deferred past the radio's queued status burst. (#2242)
        recordSplitAudioMirror(/*deferRestore=*/true);
        m_pendingSliceFrequencyEchoes.clear();
        m_splitActive = false;
        ++m_splitCreateRevision;
        m_radioModel.cancelSliceCreation(std::exchange(m_splitCreateTicket, 0));
        m_radioModel.removeCreatedSlice(std::exchange(m_splitCreatedSlice, {}));
        m_splitRxIdentity.clear();
        m_splitRxSliceId = -1;
        m_splitTxSliceId = -1;
        m_splitRxFrequencyMhz = 0.0;
        if (auto* sw = spectrum()) sw->setSplitPair(-1, -1);
        if (SliceModel* rx = m_radioModel.slice(rxId); txRemoved && rx && rx == originalRx) {
            if (!m_radioModel.txSlice()) { rx->setTxSlice(true); }
        }
        // The pan split opened for TX (#7669). When the TX side closed, that pan
        // is the one going now: only forget it. When the RX side closed, close
        // it, but a turn later: the backend emits sliceRemoved before
        // panRemoved, so the closing pan still counts here, and the model's
        // last-pan refusal would not see that this one is the last.
        const QPointer<PanadapterModel> createdPan = std::exchange(m_splitCreatedPan, {});
        if (!txRemoved && createdPan) {
            // A split begun in between leaves the pan to the operator.
            QTimer::singleShot(0, this, [this, createdPan] {
                if (!m_splitActive) { closeSplitPan(createdPan); }
            });
        }
        updateSplitState();
    }

    // Remove overlay from all panadapter spectrums (slice model is already gone,
    // so we can't look up which pan it was on)
    if (m_panStack) {
        for (auto* pan : m_radioModel.panadapters()) {
            if (auto* sw = m_panStack->spectrum(pan->panId())) {
                sw->removeSliceOverlay(id);
                sw->removeVfoWidget(id);
            }
        }
    }
    // Clean slice overlay and VFO widget from all spectrums
    for (auto* a : m_panStack->allApplets()) {
        a->spectrumWidget()->removeSliceOverlay(id);
        a->spectrumWidget()->removeVfoWidget(id);
    }

    if (m_panStack) {
        for (auto* applet : m_panStack->allApplets())
            refreshPanSliceTitle(applet);
    }

    // Reset panadapter state so display settings re-sync after profile load
    m_radioModel.resetPanState();
    m_needAudioStream = true;

    // If the removed slice was active, switch to the first remaining slice
    if (id == m_activeSliceId) {
        m_appletPanel->setSlice(nullptr);
        if (auto* sw = spectrum()) sw->overlayMenu()->setSlice(nullptr);

        const auto& slices = m_radioModel.slices();
        if (!slices.isEmpty()) {
            selectSliceFromRadioState(
                slices.first(),
                RadioSliceSelectionSource::TopologyFallback);
        } else {
            m_activeSliceId = -1;
            if (m_ax25HfPacketDecodeDialog)
                m_ax25HfPacketDecodeDialog->setAttachedSlice(nullptr);
            refreshMiniPanFollow();   // no active slice → blank the mini-pan readout/passband
            // No slice left: refresh the indicator row
            // (setActiveSliceInternal() does it on the re-select branch). Refresh
            // only, never teardown: single-slice band recalls pass through here
            // (#4158), and the gate leaves an open Copy Assist panel alone.
            updateKeyerAvailability();
        }
    }

    // Refresh slice tab buttons (#1278)
    m_appletPanel->updateSliceButtons(m_radioModel.slices(), m_activeSliceId);
    refreshKiwiSdrSlices();
    refreshKiwiSdrWaterfallAvailability();
    syncKiwiSdrDiversityEscControls();

    // Removing one half of a split pair (e.g. external controller deletes the TX
    // slice) must re-derive the panadapter split-pair from the model. (#3726)
    updateSplitState();
    updateAetherDspModePolicy();
    syncSquelchScaleToUi();
    syncActiveSliceAutoSquelchToSpectrums();
    syncActiveSliceSquelchLineToSpectrums();
}

void MainWindow::beginProfileLoadRadioStateWriteHold(const QString& profileType,
                                                     const QString& profileName)
{
    if (!profileLoadMayRebuildRadioTopology(profileType)) {
        qCDebug(lcProtocol).noquote()
            << "MainWindow: profile load does not require topology write hold"
            << QStringLiteral("type=%1").arg(profileType)
            << QStringLiteral("name=%1").arg(profileName);
        return;
    }

    const qint64 untilMs = QDateTime::currentMSecsSinceEpoch() + kProfileLoadStateWriteHoldMs;
    m_profileLoadRadioStateWriteHoldUntilMs =
        std::max(m_profileLoadRadioStateWriteHoldUntilMs, untilMs);
    m_suppressStartupPanLayoutRearrange = false;
    m_layoutRestoreUntilMs = kPanLayoutRestoreWaitingForFirstPan;
    if (m_layoutRestoreTimer) {
        m_layoutRestoreTimer->stop();
    }
    if (m_bsAutoSaveTimer) {
        m_bsAutoSaveTimer->stop();
    }
    m_pendingProfileLoadPanDimensions.clear();
    m_profileLoadPendingFftYpixels.clear();
    m_profileLoadPanDimensionsSettlingUntilMs.clear();
    holdNoiseFloorAutoAdjustForProfileLoad(untilMs);
    if (m_panStack) {
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            if (applet && applet->spectrumWidget()) {
                applet->spectrumWidget()->clearDisplay();
            }
        }
    }
    setPanadapterConnectionAnimation(true, "Loading profile...");

    qCInfo(lcProtocol).noquote()
        << "MainWindow: holding profile-owned radio state writes"
        << QStringLiteral("type=%1").arg(profileType)
        << QStringLiteral("name=%1").arg(profileName);
}

bool MainWindow::profileLoadRadioStateWritesHeld() const
{
    return QDateTime::currentMSecsSinceEpoch() < m_profileLoadRadioStateWriteHoldUntilMs;
}

bool MainWindow::profileLoadPanDisplaySettling(const QString& panId) const
{
    return m_pendingProfileLoadPanDimensions.contains(panId)
        || m_profileLoadPendingFftYpixels.contains(panId)
        || m_profileLoadPanDimensionsSettlingUntilMs.contains(panId);
}

void MainWindow::holdNoiseFloorAutoAdjustForProfileLoad(qint64 untilMs)
{
    // Do not let auto noise-floor reposition the client-side dBm scale while a
    // profile is rebuilding pans. The radio owns profile dBm ranges; auto floor
    // can reacquire only after those ranges and deferred xpixels/ypixels settle.
    if (!m_panStack) {
        return;
    }

    for (PanadapterApplet* applet : m_panStack->allApplets()) {
        if (!applet || !applet->spectrumWidget()) {
            continue;
        }
        applet->spectrumWidget()->suspendNoiseFloorAutoAdjustUntil(untilMs);
    }
}

void MainWindow::reacquireNoiseFloorLocksAfterProfileLoad()
{
    if (m_shuttingDown || !m_radioModel.isConnected() || !m_panStack) {
        return;
    }

    for (PanadapterApplet* applet : m_panStack->allApplets()) {
        if (!applet || !applet->spectrumWidget()) {
            continue;
        }

        SpectrumWidget* sw = applet->spectrumWidget();
        if (auto* pan = m_radioModel.panadapter(applet->panId())) {
            m_radioModel.setReceiveRange(pan, pan->minDbm(), pan->maxDbm());
            if (!sw->noiseFloorAutoAdjustEnabled()) {
                sw->setDbmRange(pan->minDbm(), pan->maxDbm());
            }
        }
        if (sw->noiseFloorAutoAdjustEnabled()) {
            sw->resumeNoiseFloorAutoAdjust();
        } else {
            sw->reacquireNoiseFloorLock();
        }
    }
}

void MainWindow::releaseProfileLoadPanDisplayHold(const QString& panId, SpectrumWidget* sw)
{
    if (panId.isEmpty()) {
        return;
    }

    m_pendingProfileLoadPanDimensions.remove(panId);
    m_profileLoadPendingFftYpixels.remove(panId);
    m_profileLoadPanDimensionsSettlingUntilMs.remove(panId);
    if (sw) {
        sw->resumeNoiseFloorAutoAdjust();
    }
}

void MainWindow::markProfileLoadPanDimensionsReady(const QString& panId, int yPixels)
{
    auto expectedIt = m_profileLoadPendingFftYpixels.find(panId);
    if (expectedIt == m_profileLoadPendingFftYpixels.end()
        || expectedIt.value() != yPixels) {
        return;
    }

    releaseProfileLoadPanDisplayHold(
        panId,
        m_panStack ? m_panStack->spectrum(panId) : nullptr);
}

bool MainWindow::profileLoadPanDimensionsMatchExpected(const QString& panId,
                                                       SpectrumWidget* sw) const
{
    auto expectedIt = m_profileLoadPendingFftYpixels.find(panId);
    if (expectedIt == m_profileLoadPendingFftYpixels.end()) {
        return true;
    }

    return sw
        && panPixelDimensionsReady(sw)
        && panYpixelsFor(sw) == expectedIt.value();
}

void MainWindow::retryProfileLoadPanDimensions(const QString& panId, SpectrumWidget* sw)
{
    if (panId.isEmpty() || !sw) {
        return;
    }

    m_profileLoadPendingFftYpixels.remove(panId);
    m_profileLoadPanDimensionsSettlingUntilMs.remove(panId);

    if (!panPixelDimensionsReady(sw)) {
        m_pendingProfileLoadPanDimensions.insert(panId);
        return;
    }

    m_profileLoadPendingFftYpixels.insert(panId, panYpixelsFor(sw));
    m_profileLoadPanDimensionsSettlingUntilMs.insert(
        panId,
        QDateTime::currentMSecsSinceEpoch() + kProfileLoadDimensionSettleMs);
    sendPanDimensionsToRadio(panId, sw, false);
}

void MainWindow::sendPanDimensionsToRadio(const QString& panId,
                                          SpectrumWidget* sw,
                                          bool updateLocalDecoderImmediately)
{
    // Raw sender for radio FFT dimensions. Normal lifecycle/resize paths must
    // call requestPanDimensionsForRadio() instead so profile loads can defer
    // these writes; sending xpixels/ypixels while the radio is rebuilding a
    // profile can make the radio autosave a partial GUIClient slice layout.
    if (panId.isEmpty() || !sw || !panPixelDimensionsReady(sw)) {
        return;
    }

    const QPointer<PanadapterModel> pan(m_radioModel.panadapter(panId));
    if (!pan) { return; }

    const int xpix = panXpixelsFor(sw);
    const int ypix = panYpixelsFor(sw);
    const RadioControlSession dimensionSession = m_radioModel.controlSession();
    const quint64 ownershipRevision = pan->ownershipRevision();
    // The backend declares radio pixels, local analyzer points, or fixed
    // geometry. Fixed geometry still needs the renderer rescale below.
    m_radioModel.requestPanDimensions(pan, xpix, ypix, panLocalSpectrumPointsFor(sw));
    if (!pan || m_radioModel.panadapter(panId) != pan
        || !m_radioModel.controlSessionCurrent(dimensionSession)
        || pan->ownershipRevision() != ownershipRevision) { return; }

    // Arm the DSS settle gate now, before the radio echo switches the local
    // decoder. The stream keeps decoding with the old y_pixels until the echo,
    // so rows arriving in the request→echo window can be decoded against a stale
    // scale; since retained 3D history is now preserved across a resize (rather
    // than cleared on echo), those mis-scaled rows would otherwise survive in
    // scrollback. Dropping them here costs only a few valid rows and matches the
    // pre-preservation intent that pre-echo rows must not persist. Only for a
    // genuine transition off an established scale — a width-only resize or first
    // dimension push (fftYPixels()==0) has no prior history to protect.
    if (pan->fftYPixels() > 0 && pan->fftYPixels() != ypix) {
        sw->beginFftPixelScaleSettle();
    }

    if (profileLoadRadioStateWritesHeld()) {
        m_profileLoadPendingFftYpixels.insert(panId, ypix);
        m_profileLoadPanDimensionsSettlingUntilMs.insert(
            panId,
            QDateTime::currentMSecsSinceEpoch() + kProfileLoadDimensionSettleMs);
    }

    const quint32 streamId = pan->panStreamId();
    if (streamId) {
        QPointer<SpectrumWidget> swGuard(sw);
        auto updateLocalDecoder = [this, panId, pan, swGuard, streamId, ypix, dimensionSession, ownershipRevision]() {
            if (m_shuttingDown || !swGuard) {
                return;
            }
            auto* currentPan = m_radioModel.panadapter(panId);
            if (!currentPan || currentPan != pan || currentPan->panStreamId() != streamId
                || !m_radioModel.controlSessionCurrent(dimensionSession)
                || currentPan->ownershipRevision() != ownershipRevision) {
                return;
            }
            if (!panPixelDimensionsReady(swGuard.data())
                || panYpixelsFor(swGuard.data()) != ypix) {
                return;
            }
            // A radio status echo updates both the model and stream decoder.
            // Do not run the delayed fallback afterward: besides being
            // redundant, it would restart the DSS scale-settle window for a
            // width-only resize whose y_pixels never changed.
            if (currentPan->fftYPixels() == ypix) {
                return;
            }
            // The local widget also rescales on backends without a pixel decoder.
            m_radioModel.setReceiveHeight(currentPan, ypix);
            swGuard->prepareForFftPixelScaleChange();
            swGuard->setEncoderYPixels(ypix);
        };

        if (updateLocalDecoderImmediately) {
            updateLocalDecoder();
        } else {
            // Radio status echo is the normal sync point. The delayed fallback
            // preserves resize recovery if the echo is missed, without decoding
            // queued old-height FFT frames with the new height.
            QTimer::singleShot(kPanDimensionDecoderFallbackMs,
                               this,
                               updateLocalDecoder);
        }
    }
}

void MainWindow::requestPanDimensionsForRadio(const QString& panId,
                                              SpectrumWidget* sw,
                                              bool updateLocalDecoderImmediately)
{
    if (panId.isEmpty() || !sw || !panPixelDimensionsReady(sw)) {
        return;
    }

    // Pixel dimensions are client-owned display metadata, but sending them
    // while the radio is tearing down/rebuilding a profile can dirty the
    // GUIClient restore snapshot with an intermediate topology. That was the
    // root cause of profile-loaded sessions later restarting with missing
    // slices. Keep all pan size pushes on this path so they are deferred and
    // coalesced until the profile load has been accepted and settled.
    if (profileLoadRadioStateWritesHeld()) {
        m_pendingProfileLoadPanDimensions.insert(panId);
        qCDebug(lcProtocol).noquote()
            << "MainWindow: deferring pan dimensions during profile load"
            << QStringLiteral("pan=%1").arg(panId);
        return;
    }

    sendPanDimensionsToRadio(panId, sw, updateLocalDecoderImmediately);
}

void MainWindow::flushPendingProfileLoadPanDimensions()
{
    if (m_shuttingDown || !m_radioModel.isConnected()
            || m_pendingProfileLoadPanDimensions.isEmpty() || !m_panStack) {
        return;
    }

    const QSet<QString> pending = m_pendingProfileLoadPanDimensions;
    m_pendingProfileLoadPanDimensions.clear();

    int sent = 0;
    for (PanadapterApplet* applet : m_panStack->allApplets()) {
        if (!applet || !pending.contains(applet->panId())) {
            continue;
        }

        sendPanDimensionsToRadio(applet->panId(), applet->spectrumWidget(), false);
        ++sent;
    }

    if (sent > 0) {
        qCDebug(lcProtocol).noquote()
            << "MainWindow: flushed deferred profile-load pan dimensions"
            << QStringLiteral("count=%1").arg(sent);
    }
}

void MainWindow::scheduleProfileLoadRecovery(const QString& profileType,
                                             const QString& profileName)
{
    if (!profileLoadMayRebuildRadioTopology(profileType)) {
        qCInfo(lcProtocol).noquote()
            << "MainWindow: scheduling lightweight profile-load recovery"
            << QStringLiteral("type=%1").arg(profileType)
            << QStringLiteral("name=%1").arg(profileName);
        QTimer::singleShot(350, this, [this, profileType, profileName]() {
            runProfileLoadRecoveryPass(profileType, profileName, false, false);
        });
        return;
    }

    const qint64 untilMs = QDateTime::currentMSecsSinceEpoch() + kProfileLoadStateWriteHoldMs;
    m_profileLoadRadioStateWriteHoldUntilMs =
        std::max(m_profileLoadRadioStateWriteHoldUntilMs, untilMs);
    holdNoiseFloorAutoAdjustForProfileLoad(m_profileLoadRadioStateWriteHoldUntilMs);

    qCInfo(lcProtocol).noquote()
        << "MainWindow: scheduling profile-load recovery"
        << QStringLiteral("type=%1").arg(profileType)
        << QStringLiteral("name=%1").arg(profileName);

    QTimer::singleShot(350, this, [this, profileType, profileName]() {
        runProfileLoadRecoveryPass(profileType, profileName, false, true);
    });
    QTimer::singleShot(1200, this, [this, profileType, profileName]() {
        runProfileLoadRecoveryPass(profileType, profileName, true, false);
    });
    QTimer::singleShot(2500, this, [this, profileType, profileName]() {
        runProfileLoadRecoveryPass(profileType, profileName, false, false);
    });
    QTimer::singleShot(1500, this, [this]() {
        flushPendingProfileLoadPanDimensions();
    });
    QTimer::singleShot(3500, this, [this]() {
        flushPendingProfileLoadPanDimensions();
    });
    QTimer::singleShot(kProfileLoadDeferredPanFlushDelayMs, this, [this]() {
        flushPendingProfileLoadPanDimensions();
        // Deferred pan WRITES are replayed by RadioModel, not here: this pass waits for the profile-load ACK,
        // which a large topology can stall past a force-disconnect. Ordering
        // vs dimensions does not matter, since each VITA-49 tile carries its
        // own FrameLowFreq/BinBandwidth (#4142).
    });
    QTimer::singleShot(kProfileLoadPostHoldRecoveryDelayMs, this,
                       &MainWindow::finishProfileLoadRecovery);
}

void MainWindow::recoverUnconfirmedProfileLoad(const QString& profileType,
                                               const QString& profileName,
                                               bool sameSession)
{
    if (m_shuttingDown || !m_radioModel.isConnected()) {
        return;
    }
    if (sameSession) {
        runProfileLoadRecoveryPass(profileType, profileName, true, false);
    }
    flushPendingProfileLoadPanDimensions();
    finishProfileLoadRecovery();
}

void MainWindow::finishProfileLoadRecovery()
{
    m_profileLoadPendingFftYpixels.clear();
    m_profileLoadPanDimensionsSettlingUntilMs.clear();
    reacquireNoiseFloorLocksAfterProfileLoad();
#ifdef HAVE_WEBSOCKETS
    if (tciServer()) {
        tciServer()->rearmDaxForProfileLoad();
    }
#endif
}

void MainWindow::runProfileLoadRecoveryPass(const QString& profileType,
                                            const QString& profileName,
                                            bool rearmDaxIq,
                                            bool resetDaxRxStreams)
{
    Q_UNUSED(profileType);
    Q_UNUSED(profileName);

    if (m_shuttingDown || !m_radioModel.isConnected()) {
        return;
    }

    // Keep this pass to client-owned sessions. A profile load can rewrite
    // radio-owned pan/slice topology; pushing display pan state here can dirty
    // the radio's GUIClient restore snapshot while it is settling.

    SliceModel* referenceSlice = m_radioModel.slice(m_activeSliceId);
    if (!referenceSlice && !m_radioModel.slices().isEmpty()) {
        referenceSlice = m_radioModel.slices().first();
    }
    if (referenceSlice && referenceSlice->frequency() > 0.0) {
        const QString bandName = BandSettings::bandForFrequency(referenceSlice->frequency());
        if (!bandName.isEmpty()) {
            m_bandSettings.setCurrentBand(bandName);
        }
        if (referenceSlice->sliceId() == m_activeSliceId) {
            m_antennaGenius.setRadioFrequency(referenceSlice->frequency());
        }
    }

    if (AppSettings::instance().value("PcAudioEnabled", "True").toString() == "True") {
        audioStartRx();
    }

#ifdef HAVE_WEBSOCKETS
    if (resetDaxRxStreams && tciServer() && !profileLoadRadioStateWritesHeld()) {
        tciServer()->rearmDaxForProfileLoad();
    }
#endif

#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
    if (m_daxBridge && m_radioModel.backendCapabilities().hasDaxStreams) {
        bool txSliceIsDigital = false;

        // Post-profile-load reconcile (#3305): reseed the slice→channel shadow
        // and (re)acquire whatever the restored slices carry. The manager
        // dedupes against live streams, and streams the radio destroyed during
        // the load are re-created automatically by its removed-status recreate
        // path — no manual stream remove/create here anymore. Channels held by
        // TCI or RADE are simply co-held; nothing is stomped.
        for (auto* slice : m_radioModel.slices()) {
            if (!slice) {
                continue;
            }
            if (!m_radioModel.sliceMayBelongToUs(slice->sliceId())) {
                continue;
            }

            if (slice->isTxSlice()) {
                txSliceIsDigital = isDaxTxMode(slice->mode());
            }

            const int channel = slice->daxChannel();
            m_daxSliceLastCh[slice->sliceId()] = channel;
            if (channel < 1 || channel > 8) {
                continue;
            }
            m_radioModel.acquireDaxChannel(channel, DaxConsumer::Bridge);
        }

        m_audio->setDaxTxMode(txSliceIsDigital);
        if (txSliceIsDigital && m_radioModel.transmitModel().daxOn()) {
            m_radioModel.ensureDaxTxStream(DaxTxRequestReason::HostedDaxBridge);
        }
    }
#endif

    if (rearmDaxIq) {
        auto& settings = AppSettings::instance();
        for (int channel = 1; channel <= 4; ++channel) {
            if (settings.value(QStringLiteral("DaxIqEnabled%1").arg(channel), "False").toString() != "True") {
                continue;
            }
            DaxIqModel& iq = m_radioModel.daxIqModel();
            const int savedRate = settings.value(QStringLiteral("DaxIqRate%1").arg(channel), "48000").toInt();
            const int rate = iq.sampleRateForPreference(savedRate);
            if (rate == 0) {
                continue;
            }
            // A saved preference cannot displace a current IQ owner.
            if (iq.stream(channel).exists || iq.createPending(channel)) { continue; }
            iq.setSampleRate(channel, rate);
            iq.createStream(channel);
        }
    }
}

// May the client store and restore the waterfall rate for this radio? Only
// where the engine paces the rows and the backend declares the client the
// owner (RadioCapabilities::clientPersistsPanWaterfallRate). Read by the save
// and by the restore, so the two cannot disagree.
bool MainWindow::clientPersistsWaterfallRate() const
{
    return m_radioModel.shapesDisplayRatesLocally()
        && m_radioModel.backendCapabilities().clientPersistsPanWaterfallRate();
}

void MainWindow::scheduleClientWaterfallRateSave(int panIndex, int rate)
{
    const RadioSettingsScope scope = m_radioModel.settingsScope();
    const bool clientOwns = clientPersistsWaterfallRate();
    if (!clientOwns || !scope.hasRadioIdentity() || panIndex < 0) {
        return;
    }
    // Include scope in the key so a radio switch cannot overwrite a pending edit.
    const QString key = ClientDisplaySettings::pendingWriteKey(scope, panIndex, "waterfallRate");
    m_pendingDisplayWrites.schedule(key, [scope, panIndex, clientOwns, rate] {
        ClientDisplaySettings::saveWaterfallRate(scope, panIndex, clientOwns, rate);
    });
}

void MainWindow::reloadLinkPanDisplayRates()
{
    m_linkPanDisplayRates =
        ClientDisplaySettings::linkPanDisplayRates(m_radioModel.settingsScope());
    if (!m_panStack) {
        return;
    }
    for (auto* applet : m_panStack->allApplets()) {
        auto* sw = applet ? applet->spectrumWidget() : nullptr;
        if (sw && sw->overlayMenu()) {
            sw->overlayMenu()->syncLinkPanDisplayRates(m_linkPanDisplayRates);
        }
    }
}

// The operator's toggle. Saved per radio and shown in every pan's panel; it
// sends nothing to the radio and changes no rate.
void MainWindow::setLinkPanDisplayRates(bool on)
{
    const RadioSettingsScope scope = m_radioModel.settingsScope();
    const bool saved = ClientDisplaySettings::saveLinkPanDisplayRates(scope, on);
    // Turning the link on when the store refuses it (a corrupt or newer
    // document, or a failed write): show and use what the store holds, so the
    // toggle cannot read on for a session and then silently revert at the next
    // connection. Turning it off always holds for the session, so the operator
    // can always unlink.
    if (on && !saved && scope.hasRadioIdentity()) {
        reloadLinkPanDisplayRates();
        return;
    }
    m_linkPanDisplayRates = on;
    if (!m_panStack) {
        return;
    }
    for (auto* applet : m_panStack->allApplets()) {
        auto* sw = applet ? applet->spectrumWidget() : nullptr;
        if (sw && sw->overlayMenu()) {
            sw->overlayMenu()->syncLinkPanDisplayRates(on);
        }
    }
}

// The pans an operator's FFT FPS or waterfall-rate move applies to: the source
// alone, or with the link on, every open pan with the source first.
QList<PanadapterApplet*> MainWindow::displayRateTargets(PanadapterApplet* source) const
{
    QList<PanadapterApplet*> targets{source};
    if (!m_linkPanDisplayRates || !m_panStack) {
        return targets;
    }
    for (auto* applet : m_panStack->allApplets()) {
        if (applet && applet != source) {
            targets.append(applet);
        }
    }
    return targets;
}

// May the client store and restore FFT FPS for this radio? Only where the
// engine paces the frames and the backend declares the client the owner
// (RadioCapabilities::clientPersistsPanFrameRate). Read by the save and by the
// restore, so the two cannot disagree.
bool MainWindow::clientPersistsFftFps() const
{
    return m_radioModel.shapesDisplayRatesLocally()
        && m_radioModel.backendCapabilities().clientPersistsPanFrameRate();
}

void MainWindow::scheduleClientFftFpsSave(int panIndex, int fps)
{
    const RadioSettingsScope scope = m_radioModel.settingsScope();
    if (!clientPersistsFftFps() || !scope.hasRadioIdentity() || panIndex < 0) {
        return;
    }
    m_pendingDisplayWrites.schedule(
        ClientDisplaySettings::pendingWriteKey(scope, panIndex, "fftFps"),
        [scope, panIndex, fps] {
            ClientDisplaySettings::saveFftFps(scope, panIndex, true, fps);
        });
}

// Per-pan spot marker visibility. Always client-owned — no backend ever
// publishes or controls this preference (#5711).
void MainWindow::scheduleClientSpotMarkersOnPanSave(int panIndex, bool on)
{
    const RadioSettingsScope scope = m_radioModel.settingsScope();
    if (!scope.hasRadioIdentity() || panIndex < 0) {
        return;
    }
    m_pendingDisplayWrites.schedule(
        ClientDisplaySettings::pendingWriteKey(scope, panIndex, "spotMarkers"),
        [scope, panIndex, on] {
            ClientDisplaySettings::saveSpotMarkersOnPan(scope, panIndex, on);
        });
}

// May the client store and restore this pan's dBm range? Only where the
// backend declares it (RadioCapabilities::clientPersistsDbmRange). Read by the
// adopt-and-save and by the restore, so the two cannot disagree.
bool MainWindow::clientOwnsPanDbmRange() const
{
    return m_radioModel.isConnected()
        && m_radioModel.backendCapabilities().clientPersistsDbmRange();
}

// The operator moved the dBm scale on a radio that stores and publishes no
// range: the pan model takes it, as a Flex echo would, so re-seeding sites hand
// it back, and it is remembered for the next start.
void MainWindow::adoptClientOwnedDbmRange(const QString& panId, int panIndex,
                                          float minDbm, float maxDbm)
{
    if (!clientOwnsPanDbmRange() || !dbmRangeLooksPlausible(minDbm, maxDbm)) {
        return;
    }
    if (auto* pan = m_radioModel.panadapter(panId)) {
        pan->setRange(minDbm, maxDbm);
    }
    const RadioSettingsScope scope = m_radioModel.settingsScope();
    if (!scope.hasRadioIdentity() || panIndex < 0) {
        return;
    }
    m_pendingDisplayWrites.schedule(
        ClientDisplaySettings::pendingWriteKey(scope, panIndex, "dbmRange"),
        [scope, panIndex, minDbm, maxDbm] {
            ClientDisplaySettings::saveDbmRange(scope, panIndex, true,
                                                minDbm, maxDbm);
        });
}

// Puts the remembered range into the pan MODEL before a widget is primed from
// it, so that prime and every other site that re-seeds from the model agree.
// No-op on a radio that owns or publishes its range.
void MainWindow::restoreClientOwnedDbmRange(PanadapterModel* pan, int panIndex)
{
    if (!pan || !clientOwnsPanDbmRange()) {
        return;
    }
    // A pending edit is newer than the stored row.
    m_pendingDisplayWrites.flush();
    if (const auto savedRange = ClientDisplaySettings::dbmRange(
            m_radioModel.settingsScope(), panIndex, true)) {
        pan->setRange(savedRange->minDbm, savedRange->maxDbm);
    }
}

void MainWindow::scheduleClientFftAverageSave(int panIndex, int average, bool weighted)
{
    const auto averaging = m_radioModel.backendCapabilities().backendPanAveraging;
    const RadioSettingsScope scope = m_radioModel.settingsScope();
    if (!m_radioModel.shapesDisplayRatesLocally() || !averaging
        || !averaging->clientPersistsAveraging || scope.radioId().isEmpty() || panIndex < 0) {
        return;
    }
    // Distinct from waterfall cadence; edits to either feature must survive
    // coalescing. Capture scope now so a later radio switch cannot redirect it.
    const QString key = QStringLiteral("fft:") + QString::number(scope.family().size())
        + QLatin1Char(':') + scope.family() + QString::number(scope.radioId().size())
        + QLatin1Char(':') + scope.radioId() + QLatin1Char(':') + QString::number(panIndex);
    m_pendingDisplayWrites.schedule(key, [scope, panIndex, average, weighted] {
        ClientDisplaySettings::saveFftAverage(scope, panIndex, true, {average, weighted});
    });
}

void MainWindow::wirePanDisplayStatus(PanadapterApplet* applet,
                                      PanadapterModel* pan)
{
    m_pendingDisplayWrites.flush();
    if (!applet || !pan) {
        return;
    }
    SpectrumWidget* sw = applet->spectrumWidget();
    if (!sw) {
        return;
    }

    const QString panId = applet->panId();
    QVector<QMetaObject::Connection> oldConnections =
        m_panDisplayStatusConnections.take(panId);
    for (const QMetaObject::Connection& connection : oldConnections) {
        QObject::disconnect(connection);
    }

    QVector<QMetaObject::Connection> connections;
    connections.reserve(4);
    connections.append(connect(
        pan, &PanadapterModel::averageReported,
        sw, [sw](int average) {
            if (average >= 0) {
                sw->setFftAverage(average);
            }
        }));
    connections.append(connect(
        pan, &PanadapterModel::weightedAverageReported,
        sw, [sw, pan](bool weighted) {
            // Guard on "known" like the other three fields, so an unreported
            // value doesn't paint a definitive unchecked box (#4261).
            if (pan->weightedAverageKnown()) {
                sw->setFftWeightedAvg(weighted);
            }
        }));
    connections.append(connect(
        pan, &PanadapterModel::fpsReported,
        sw, [this, sw](int fps) {
            // The adaptive cap is transient client transport state: suppress only
            // the cap's own echo so the pre-cap radio value stays the restore
            // target, but let a genuine radio/profile update through even while
            // throttled (#4261 — otherwise it's lost when the throttle lifts).
            // Every cap this episode sent counts as our echo, not just the
            // current one (#6791).
            if (applyThrottledDisplayReport(m_adaptiveThrottleActive,
                                            m_adaptiveFpsCapsSent, fps)) {
                sw->setFftFps(fps);
            }
        }));
    connections.append(connect(
        pan, &PanadapterModel::waterfallLineDurationReported,
        sw, [this, sw](int lineDurationMs) {
            if (applyThrottledDisplayReport(m_adaptiveThrottleActive,
                                            m_adaptiveWfRatesSent,
                                            lineDurationMs)) {
                sw->setWfLineDuration(lineDurationMs);
            }
        }));
    m_panDisplayStatusConnections.insert(panId, connections);

    // When the engine shapes the frame rate, seed the shaper from the widget's
    // current sliders (the radio reports no display state), before the reads
    // below. Tell the widget which rate-to-cadence law applies
    // (core/WaterfallRate.h; they differ >10x mid-slider), unconditionally so a
    // switch back to Flex resets it.
    sw->setWfRateShapedLocally(m_radioModel.shapesDisplayRatesLocally());
    const auto averaging = m_radioModel.backendCapabilities().backendPanAveraging;
    if (SpectrumOverlayMenu* menu = sw->overlayMenu()) {
        menu->setFftAverageDescriptions(averaging ? averaging->averageDescription : QString{},
                                       averaging ? averaging->weightedDescription : QString{});
    }
    if (m_radioModel.shapesDisplayRatesLocally()) {
        if (averaging && averaging->clientPersistsAveraging) {
            if (pan->average() >= 0) {
                // A live model wins over disk on applet/layout rebuild.
                sw->setFftAverage(pan->average());
                sw->setFftWeightedAvg(pan->weightedAverage());
            } else if (const auto saved = ClientDisplaySettings::fftAverage(
                           m_radioModel.settingsScope(), sw->panIndex(), true)) {
                sw->setFftAverage(saved->average);
                sw->setFftWeightedAvg(saved->weighted);
            }
        }
        // The waterfall rate where the client is its declared owner.
        if (clientPersistsWaterfallRate()) {
            if (const auto savedRate = ClientDisplaySettings::waterfallRate(
                    m_radioModel.settingsScope(), sw->panIndex(), true)) {
                sw->setWfLineDuration(*savedRate);
            }
        }
        // FFT FPS where the client is its declared owner. Restored into the
        // widget BEFORE the request below, which seeds the shaper and the pan
        // model from it.
        if (clientPersistsFftFps()) {
            if (const auto savedFps = ClientDisplaySettings::fftFps(
                    m_radioModel.settingsScope(), sw->panIndex(), true)) {
                sw->setFftFps(*savedFps);
            }
        }
        m_radioModel.requestPanDisplayRates(panId, sw->fftFps(),
                                            sw->wfLineDuration());
        // Same for the averaging controls: without these the backend runs at
        // its built-in averaging until the operator touches a slider, whatever
        // the saved setting says.
        m_radioModel.requestPanAverage(panId, sw->fftAverage());
        m_radioModel.requestLocalPanWeightedAverage(panId, sw->fftWeightedAvg());
    }

    // Per-pan spot marker visibility. Outside the shapesDisplayRatesLocally()
    // block — this preference is backend-agnostic and should restore on any
    // radio, not only those that shape display rates. value_or(true) makes the
    // restore total: a pan with no stored row (new install, reclaimed slot)
    // gets the default "on" rather than inheriting a previous radio's "off".
    // loadSpotMarkersOnPan() seeds the member directly without emitting
    // spotMarkersOnPanChanged, so no redundant write is scheduled. (#5711)
    sw->loadSpotMarkersOnPan(
        ClientDisplaySettings::spotMarkersOnPan(
            m_radioModel.settingsScope(), sw->panIndex()).value_or(true));

    // Reclaimed pans already hold their latest status and do not necessarily
    // emit a new report after reconnect. Seed the view immediately.
    if (pan->average() >= 0) {
        sw->setFftAverage(pan->average());
    }
    if (pan->weightedAverageKnown()) {
        sw->setFftWeightedAvg(pan->weightedAverage());
    }
    if (applyThrottledDisplayReport(m_adaptiveThrottleActive,
                                    m_adaptiveFpsCapsSent, pan->fps())) {
        sw->setFftFps(pan->fps());
    }
    if (applyThrottledDisplayReport(m_adaptiveThrottleActive,
                                    m_adaptiveWfRatesSent,
                                    pan->waterfallLineDuration())) {
        sw->setWfLineDuration(pan->waterfallLineDuration());
    }
}

// Display panel → "Clone to all Pans": copy every Display-panel value onto every
// other open pan, by kind: (1) client appearance via SpectrumWidget setters,
// which persist under the target's settingsKey(); (2) background image path and
// opacity, whose setters do not persist, so persisted here; (3) radio-
// authoritative values (FFT avg/FPS/weighted, line duration, color gain, black
// level), sent as the live sliders' commands and never persisted. Kiwi targets
// skip gain/black/rate, which mean dBm range there.
MainWindow::DisplayClone MainWindow::cloneDisplaySettingsToAllPans(PanadapterApplet* source)
{
    if (!source || !m_panStack) {
        return {};
    }
    SpectrumWidget* src = source->spectrumWidget();
    if (!src) {
        return {};
    }

    auto& settings = AppSettings::instance();
    // Whether the SOURCE pan is showing Kiwi decides what its waterfall
    // level/rate accessors actually mean — see the waterfall block below.
    const bool srcIsKiwi = kiwiSdrPanDisplaysKiwi(source->panId());
    DisplayClone result;

    for (PanadapterApplet* target : m_panStack->allApplets()) {
        if (!target || target == source) {
            continue;
        }
        SpectrumWidget* dst = target->spectrumWidget();
        if (!dst || dst == src) {
            continue;
        }
        const QString targetPanId = target->panId();
        const bool targetIsKiwi = kiwiSdrPanDisplaysKiwi(targetPanId);
        // The radio-side values wait for the target's band change to settle
        // (applyHeldPanDisplayWrites); the rest of the clone applies now.
        const bool hold = m_radioModel.holdsPanDisplayWrites(targetPanId);

        // ── PANADAPTER ────────────────────────────────────────────────────
        dst->setFftHeatMap(src->fftHeatMap());
        dst->setShowGrid(src->showGrid());
        dst->setFftLineWidth(src->fftLineWidth());
        dst->setFftSmoothing(src->fftSmoothing());
        dst->setFftDecombHz(src->fftDecombHz());
        dst->setFftLineColor(src->fftLineColor());
        dst->setFftFillAlpha(src->fftFillAlpha());
        dst->setFftFillColor(src->fftFillColor());
        // noiseFloorPosition (and dssFloorDepth below) are stored per display
        // source, so these setters write the target's CURRENTLY DISPLAYED
        // source and read the source pan's. That is deliberate: the operator
        // is cloning the look they can see, not a Flex slot and a Kiwi slot.
        // The target's other-source value is left alone rather than
        // overwritten with a position that was never chosen for it.
        dst->setNoiseFloorPosition(src->noiseFloorPosition());
        dst->setNoiseFloorEnable(src->noiseFloorEnabled());

        // ── WATERFALL (client-side) ───────────────────────────────────────
        // The blanker is Flex/Kiwi-agnostic — it filters rows after they land,
        // whatever produced them — so it clones unconditionally. Everything
        // else on this group (auto-black trio, gain, black level, rate) is
        // cloned in the waterfall block further down, which is gated: all five
        // of those live per-control handlers bail on a Kiwi-displaying pan.
        dst->setWfBlankerEnabled(src->wfBlankerEnabled());
        dst->setWfBlankerThreshold(src->wfBlankerThreshold());
        dst->setWfBlankerMode(src->wfBlankerMode());
        dst->setWfScrollbackMinutes(src->wfScrollbackMinutes());
        dst->setWfScrollbackEnabled(src->wfScrollbackEnabled());

        // ── BACKGROUND ────────────────────────────────────────────────────
        // "none" is the persisted spelling for background-off; an empty path is
        // its in-memory form. Keep the two in step or a restart resurrects the
        // default logo on a pan the operator turned off.
        const QString bgPath = src->backgroundImagePath();
        dst->setBackgroundImage(bgPath);
        settings.setValue(dst->settingsKey("BackgroundImage"),
                          bgPath.isEmpty() ? QStringLiteral("none") : bgPath);
        dst->setBackgroundOpacity(src->backgroundOpacity());
        settings.setValue(dst->settingsKey("BackgroundOpacity"),
                          QString::number(src->backgroundOpacity()));
        dst->setBackgroundFillColor(src->backgroundFillColor());

        // ── APPEARANCE ────────────────────────────────────────────────────
        dst->setFreqGridSpacing(src->freqGridSpacing());
        dst->setFreqScaleFontPt(src->freqScaleFontPt());
        dst->setWfColorScheme(src->wfColorScheme());

        // ── 3D VIEW ───────────────────────────────────────────────────────
        dst->setSpectrumRenderMode(src->spectrumRenderMode());
        dst->setDssFloorDepth(src->dssFloorDepth());
        dst->setDssGain(src->dssGain());
        dst->setDssRowSpan(src->dssRowSpan());
        dst->setDssTilt(src->dssTilt());
        dst->setDssHistory(src->dssHistory());

        // ── Radio-authoritative values ────────────────────────────────────
        // A pan applet exists before the radio hands back its id (setPanId()
        // runs after creation), so a clone racing pan creation would put
        // `display pan set  average=0` — double space, no id — on the wire.
        // requestPanAverage()/requestPanDisplayRates() reject an empty id;
        // weighted-average still needs this guard on its raw command path.
        if (hold) {
            m_radioModel.holdPanDisplayWrite(targetPanId, PanDisplayField::Average, src->fftAverage());
            m_radioModel.holdPanDisplayWrite(targetPanId, PanDisplayField::WeightedAverage,
                                             src->fftWeightedAvg() ? 1 : 0);
            m_radioModel.holdPanDisplayWrite(targetPanId, PanDisplayField::FrameRate, src->fftFps());
        } else {
            if (!targetPanId.isEmpty()) {
                if (m_radioModel.requestPanAverage(targetPanId, src->fftAverage())) {
                    scheduleClientFftAverageSave(dst->panIndex(), src->fftAverage(), src->fftWeightedAvg());
                }
                if (!m_radioModel.requestLocalPanWeightedAverage(targetPanId,
                                                                 src->fftWeightedAvg())) {
                    m_radioModel.requestPanDisplay(m_radioModel.panadapter(targetPanId),
                        {PanDisplayField::WeightedAverage, src->fftWeightedAvg()});
                }
            }
            dst->setFftAverage(src->fftAverage());
            dst->setFftWeightedAvg(src->fftWeightedAvg());
            // The widget is the restore target while the throttle holds the cap.
            dst->setFftFps(src->fftFps());
            scheduleClientFftFpsSave(dst->panIndex(), src->fftFps());
            if (!m_adaptiveThrottleActive) {
                m_radioModel.requestPanDisplayRates(targetPanId, src->fftFps(),
                                                    /*wfMs=*/0);
            }
        }

        // ── Waterfall level/rate controls ─────────────────────────────────
        // Skipped whenever EITHER end is displaying Kiwi. Target-side is the
        // guard the five live handlers use. Source-side matters just as much:
        // on a Kiwi-displaying pan these sliders drive the profile's dBm
        // min/max through KiwiSdrManager, so wfColorGain()/wfBlackLevel()/
        // wfLineDuration() still hold whatever stale Flex values the widget
        // last had. Cloning those would push a setting the operator never made
        // anywhere onto every Flex pan — and send `display panafall set` for it.
        if (!srcIsKiwi && !targetIsKiwi) {
            dst->setWfAutoBlack(src->wfAutoBlack());
            dst->setWfAutoBlackOffset(src->wfAutoBlackOffset());
            // The operator's stored INTENT, not the capability-masked value —
            // see SpectrumWidget::wfAutoBlackRadioSide(). Cloning the masked
            // value would quietly downgrade every other pan to SW on a radio
            // without HW.
            dst->setWfAutoBlackRadioSide(src->wfAutoBlackRadioSide());
            // No m_radioModel.setWaterfallAutoBlack()/setWaterfallAutoBlackSource()
            // here, unlike the live handlers: those two are radio-GLOBAL, and
            // the source pan's own toggle already set them to these values.
            // Re-sending them once per target would be the same write N times.
            const int wfRate = std::clamp(src->wfLineDuration(),
                                          AetherSDR::WaterfallRate::kMin,
                                          AetherSDR::WaterfallRate::kMax);
            if (hold) {
                m_radioModel.holdPanDisplayWrite(targetPanId, PanDisplayField::WaterfallColorGain,
                                                 src->wfColorGain());
                m_radioModel.holdPanDisplayWrite(targetPanId, PanDisplayField::WaterfallBlackLevel,
                                                 src->wfBlackLevel());
                m_radioModel.holdPanDisplayWrite(targetPanId, PanDisplayField::WaterfallRate, wfRate);
            } else {
                dst->setWfColorGain(src->wfColorGain());
                dst->setWfBlackLevel(src->wfBlackLevel());
                m_radioModel.setWaterfallColorGainFor(targetPanId, src->wfColorGain(),
                                                     dst->wfAutoBlack());
                m_radioModel.setWaterfallBlackLevelFor(targetPanId, src->wfBlackLevel());
                dst->setWfLineDuration(wfRate);
                scheduleClientWaterfallRateSave(dst->panIndex(), wfRate);
                if (!m_adaptiveThrottleActive) {
                    m_radioModel.requestPanDisplayRates(targetPanId, /*fps=*/0,
                                                        wfRate);
                }
            }
        }

        // Refresh the target's Display panel. For a Kiwi target run both steps
        // in this order: syncKiwiSdrPanadapterUiState() alone only refreshes the
        // WF ceiling/floor/rate on a pan displaying Kiwi. The Flex sync first is
        // safe: syncDisplaySettings() blocks signals and the Kiwi dBm span is
        // re-read from the profile.
        syncDisplayPanel(dst);
        if (targetIsKiwi) {
            // Re-enter Kiwi control mode over the Flex sync above: restores the
            // dBm labels and the profile's span on WF Ceiling / WF Floor.
            syncKiwiSdrPanadapterUiState(targetPanId);
        }
        // Kiwi-agnostic controls: syncKiwiSdrPanadapterUiState() does not carry
        // these, so they run for every target.
        if (SpectrumOverlayMenu* dstMenu = dst->overlayMenu()) {
            dstMenu->syncExtraDisplaySettings(
                dst->wfBlankerEnabled(), dst->wfBlankerThreshold(),
                dst->backgroundOpacity(), dst->freqGridSpacing(),
                dst->backgroundFillColor(), dst->freqScaleFontPt(),
                dst->fftSmoothing(), dst->fftDecombHz());
            dstMenu->syncWaterfallScrollback(dst->wfScrollbackEnabled(),
                                             dst->wfScrollbackMinutes());
        }
        ++result.cloned;
        result.held += hold ? 1 : 0;
    }

    if (result.cloned > 0) {
        // The two radio-global auto-black flags, sent once after the loop: on a
        // fresh start the source restores them from AppSettings without the
        // change signals, so the radio may still hold defaults. Uses the
        // radio-side intent (wfAutoBlackRadioSide()), as the per-target clone does.
        if (!srcIsKiwi) {
            m_radioModel.setWaterfallAutoBlack(src->wfAutoBlack());
            m_radioModel.setWaterfallAutoBlackSource(src->wfAutoBlackRadioSide());
        }
        settings.save();
    }
    return result;
}

void MainWindow::syncDisplayPanel(SpectrumWidget* sw)
{
    if (SpectrumOverlayMenu* menu = sw->overlayMenu()) {
        menu->syncDisplaySettings(
            sw->fftAverage(), sw->fftFps(),
            static_cast<int>(sw->fftFillAlpha() * 100.0f),
            sw->fftWeightedAvg(), sw->fftFillColor(), sw->wfColorGain(),
            sw->wfBlackLevel(), sw->wfAutoBlack(),
            sw->wfAutoBlackOffset(), sw->wfLineDuration(),
            sw->noiseFloorPosition(), sw->noiseFloorEnabled(),
            sw->fftHeatMap(), sw->wfColorScheme(), sw->showGrid(),
            sw->fftLineWidth(), sw->wfAutoBlackRadioSide(),
            sw->spectrumRenderMode(), sw->dssFloorDepth(),
            sw->dssGain(), sw->fftLineColor(), sw->dssRowSpan(),
            sw->dssTilt(), sw->dssHistory());
    }
}

// What Link Rates and Clone held for this pan during its band change, sent to
// the new band as the operator's request by the live controls' rules as they
// stand now: the model has dropped every field the operator edited on this pan
// since, a profile load in progress is newer than all of it, and a pan that
// shows a Kiwi waterfall keeps its own waterfall controls.
void MainWindow::applyHeldPanDisplayWrites(const QString& panId)
{
    const QHash<PanDisplayField, int> held = m_radioModel.takeHeldPanDisplayWrites(panId);
    if (held.isEmpty() || profileLoadRadioStateWritesHeld()) {
        return;
    }
    PanadapterApplet* applet = m_panStack ? m_panStack->panadapter(panId) : nullptr;
    SpectrumWidget* sw = applet ? applet->spectrumWidget() : nullptr;
    if (!sw) {
        return;
    }
    const bool kiwi = kiwiSdrPanDisplaysKiwi(panId);
    const auto value = [&held, kiwi](PanDisplayField field) -> std::optional<int> {
        const bool waterfall = field == PanDisplayField::WaterfallRate
            || field == PanDisplayField::WaterfallColorGain || field == PanDisplayField::WaterfallBlackLevel;
        if ((waterfall && kiwi) || !held.contains(field)) {
            return std::nullopt;
        }
        return held.value(field);
    };
    const std::optional<int> fps = value(PanDisplayField::FrameRate);
    const std::optional<int> wfRate = value(PanDisplayField::WaterfallRate);
    if (fps) {
        sw->setFftFps(*fps);
        scheduleClientFftFpsSave(sw->panIndex(), *fps);
    }
    if (wfRate) {
        sw->setWfLineDuration(*wfRate);
        scheduleClientWaterfallRateSave(sw->panIndex(), *wfRate);
    }
    // While throttled the widget is the restore target and the cap stays on.
    if ((fps || wfRate) && !m_adaptiveThrottleActive) {
        m_radioModel.requestPanDisplayRates(panId, fps.value_or(0), wfRate.value_or(0));
    }
    if (const std::optional<int> average = value(PanDisplayField::Average)) {
        sw->setFftAverage(*average);
        if (m_radioModel.requestPanAverage(panId, *average)) {
            scheduleClientFftAverageSave(sw->panIndex(), *average, sw->fftWeightedAvg());
        }
    }
    if (const std::optional<int> weighted = value(PanDisplayField::WeightedAverage)) {
        sw->setFftWeightedAvg(*weighted != 0);
        if (!m_radioModel.requestLocalPanWeightedAverage(panId, *weighted != 0)) {
            m_radioModel.requestPanDisplay(m_radioModel.panadapter(panId),
                {PanDisplayField::WeightedAverage, *weighted != 0});
        }
    }
    const std::optional<int> gain = value(PanDisplayField::WaterfallColorGain);
    const std::optional<int> black = value(PanDisplayField::WaterfallBlackLevel);
    if (gain) {
        sw->setWfColorGain(*gain);
        m_radioModel.setWaterfallColorGainFor(panId, *gain, sw->wfAutoBlack());
    }
    if (black) {
        sw->setWfBlackLevel(*black);
        m_radioModel.setWaterfallBlackLevelFor(panId, *black);
    }
    // Gain and black level do not refresh the panel themselves.
    if (gain || black) {
        syncDisplayPanel(sw);
    }
}

void MainWindow::selectBand(const QString& panId, const QString& bandName, double freqMhz,
                            const QString& mode, const QString& stackKeyHint)
{
    qDebug() << "MainWindow: switching to band" << bandName
             << "freq:" << freqMhz << "mode:" << mode;

    // Flex: band changes are radio-authoritative. Send exactly one
    // `display pan set <panId> band=<key>` and let the radio restore freq, mode,
    // filters, pan center/zoom and antenna; never fall back to freqMhz/mode
    // (#1876, #1852). Keys: native "20m" → "20"; XVTR → `X<index>` (0-based xvtr
    // status-object number, #2342), even for a user XVTR named like a native
    // band; WWV / GEN → 33 / 34; built-in 4m / 2m → "4" / "2" when the model has
    // them. No mapping → refuse and leave state untouched.
    // Radios without a band stack (HL2): the app is authoritative, so tune to
    // the button's freqMhz/mode directly.
    const RadioCapabilities caps = m_radioModel.backendCapabilities();
    if (!caps.radioBandStack) {
        // Refuse rather than tune outside a reported receiver range (no range
        // reported = no check). evaluateBandTune() is shared with the typed-tune
        // gate (#5041) so decision and message match; the typed path only range-
        // checks above 54 MHz. Flex/XVTR arguments are empty defaults here.
        const auto admissibility =
            XvtrPolicy::evaluateBandTune(false, bandName, freqMhz,
                                         caps.tuningMinHz, caps.tuningMaxHz,
                                         {}, {});
        if (!admissibility.supported) {
            qCWarning(lcProtocol).noquote()
                << "MainWindow: band button refused:" << admissibility.reason;
            statusBar()->showMessage(
                bandTuneRefusalText(admissibility, bandName), 5000);
            return;
        }

        SliceModel* s = activeSlice();
        if (!s) {
            statusBar()->showMessage(tr("No active slice to tune"), 4000);
            return;
        }
        clearSwrSweepForBandChange(s->sliceId(), panId, bandName);
        m_bandSettings.setCurrentBand(bandName);
        // MODE FIRST, then frequency. The backend adopts a mode-appropriate
        // passband on a mode CHANGE (Hl2Backend::setSliceMode), and the
        // frequency move is what re-selects the companion filter board — so
        // this order leaves both the passband and the band filter settled
        // for the band being arrived at, not the one being left.
        if (!mode.isEmpty())
            s->setMode(mode);
        s->setFrequency(freqMhz);
        // Centre the window on the new band. Without this the panadapter
        // keeps the old band's NCO until the tune happens to fall outside
        // the usable passband, so a band change could leave the trace
        // centered a whole band away from the slice that just moved. A locked
        // view already showing the target tunes in place instead.
        if (!lockedViewShows(panId, freqMhz)) {
            m_radioModel.requestPanCenter(panId, freqMhz);
        }
        qCDebug(lcProtocol).noquote().nospace()
            << "MainWindow: band switch (no radio band stack) band=" << bandName
            << " pan=" << panId
            << " freq_mhz=" << QString::number(freqMhz, 'f', 6)
            << " mode=" << mode;
        return;
    }

    const auto xvtrs = xvtrPolicyBandsFrom(m_radioModel.xvtrList());
    QString stackKey = stackKeyHint;
    QString unsupportedBandReason;
    if (stackKey.isEmpty()) {
        const auto stackKeyResult =
            XvtrPolicy::resolveBandStackKey(bandName, xvtrs, m_radioModel.capabilities());
        stackKey = stackKeyResult.key;
        unsupportedBandReason = stackKeyResult.unsupportedReason;
    }

    if (stackKey.isEmpty()
        && m_radioModel.declaredBands().contains(bandName, Qt::CaseInsensitive)) {
        // Radio-declared band (RadioModel::declaredBands): pass the name
        // through as the band-stack key (e.g. band=440 on an IC-9700 gateway).
        // resolveBandStackKey() runs first, so native slots, same-named user
        // XVTRs (#4191) and a valid user XVTR whose RF lies in the band win; a
        // declaring bridge must honour both bare Flex keys and its declared
        // tokens. CaseInsensitive so "23CM" from CAT/memory recall matches.
        stackKey = bandName;
    }

    if (stackKey.isEmpty()) {
        qCWarning(lcProtocol).noquote().nospace()
            << "MainWindow: refusing unsupported band change band=" << bandName
            << " reason=" << unsupportedBandReason
            << " available_xvtrs=" << xvtrListSummary(xvtrs);
        statusBar()->showMessage(unsupportedBandReason, 5000);
        return;
    } else {
        qCDebug(lcProtocol).noquote().nospace()
            << "MainWindow: band switch band=" << bandName
            << " pan=" << panId
            << " key=" << stackKey
            << " freq_hint_mhz=" << QString::number(freqMhz, 'f', 6)
            << " mode_hint=" << mode
            << " xvtr=" << xvtrForBandSummary(stackKey, xvtrs);
        // A band stack restore is radio-authoritative and may carry a dBm
        // range different from a just-released scale drag. Abandon that
        // client request before the band command so the restored range
        // cannot be rejected as a stale echo and wedge FFT decoding.
        emit bandStackRestoreStarting(panId);
        clearSwrSweepForBandChange(-1, panId, bandName);
        m_bandSettings.setCurrentBand(bandName);
        // #4142: during the profile-load hold a bare sendCommand() band=
        // write is silently destroyed. requestPanBand defers it instead;
        // panBandAboutToDispatch starts every slice/Center Lock/Kiwi recall
        // guard immediately before the command actually reaches the wire.
        // A band choice is newer than a typed tune still waiting on this pan
        // (#7664): without this, this write's rebuild would release it.
        m_bandRecallTypedTune.cancelPan(panId);
        m_radioModel.requestPanBand(panId, stackKey);
        QTimer::singleShot(300, this, [this, panId]() {
            reassertUnmutedSliceAudioForPan(panId);
        });
    }
}

void MainWindow::wirePanadapter(PanadapterApplet* applet)
{
    auto* sw = applet->spectrumWidget();
    auto* menu = sw->overlayMenu();
    const quint64 rangeWiringEpoch = sw->advanceDbmRangeWireEpoch();
    if (!sw->capturePlacementAction()) {
        sw->setCapturePlacementAction(new ReceiveCaptureAction(m_radioModel,
            [applet] { return applet->panId(); }, sw));
    }
    if (profileLoadRadioStateWritesHeld()) {
        // Profile recall briefly rebuilds pan topology and pixel dimensions.
        // Keep auto noise-floor from sliding the client-side dBm scale during
        // that window; the radio's profile-owned min_dbm/max_dbm status must
        // seed the display first, then auto floor can reacquire afterward.
        sw->suspendNoiseFloorAutoAdjustUntil(m_profileLoadRadioStateWriteHoldUntilMs);
    }

    auto pendingDbm = std::make_shared<DbmRangeTransition::Handshake>();
    auto encoderDbmRange =
        std::make_shared<DbmRangeTransition::Range>();
    auto encoderRecoveryPending = std::make_shared<bool>(false);
    // Whether this session may command the pan's range right now (#3977).
    // Read live: ownership can move to another client mid-session.
    auto sessionCommandsPan = [this, applet]() {
        auto* pan = m_radioModel.panadapter(applet->panId());
        return pan && m_radioModel.isConnected()
            && pan->ownedByClient(m_radioModel.ourClientHandle());
    };
    sw->setDbmRangeCommandEligibility(sessionCommandsPan);
    if (auto* pan = m_radioModel.panadapter(applet->panId())) {
        *encoderDbmRange = {pan->minDbm(), pan->maxDbm()};
        sw->setEncoderDbmRange(pan->minDbm(), pan->maxDbm());
        sw->setEncoderYPixels(pan->fftYPixels());
    }
    auto setStreamDbmRange =
        [this, applet, sw, encoderDbmRange]
        (float minDbm, float maxDbm, bool waitForEcho = false) {
        *encoderDbmRange = {minDbm, maxDbm};
        SpectrumDecodeScale decodeScale;
        if (auto* pan = m_radioModel.panadapter(applet->panId())) {
            sw->setEncoderYPixels(pan->fftYPixels());
            decodeScale = m_radioModel.setReceiveRange(pan, minDbm, maxDbm, waitForEcho);
        }
        sw->setEncoderDbmRange(minDbm, maxDbm, decodeScale.generation);
    };
    auto applyAuthoritativeDbmRange =
        [this, applet, sw, setStreamDbmRange, encoderRecoveryPending]
                                      (const DbmRangeTransition::Range& range) {
        sw->cancelPendingDbmRangeChange();
        if (auto* pan = m_radioModel.panadapter(applet->panId())) {
            m_radioModel.cancelReceiveRange(pan);
        }
        setStreamDbmRange(range.minDbm, range.maxDbm);
        if (*encoderRecoveryPending) {
            *encoderRecoveryPending = false;
            sw->reacquireNoiseFloorLock();
            return;
        }
        sw->setDbmRange(range.minDbm, range.maxDbm);
        sw->prepareForFftScaleChange();
        sw->reacquireNoiseFloorLock();
    };
    auto reconcileDbmRangeFromModel = [this, applet, pendingDbm,
                                       applyAuthoritativeDbmRange]() {
        if (auto* pan = m_radioModel.panadapter(applet->panId())) {
            const DbmRangeTransition::HandshakeDecision decision =
                pendingDbm->cancelForRadioAuthority(pan->minDbm(), pan->maxDbm());
            if (decision.action == DbmRangeTransition::HandshakeAction::ReconcileRadioRange) {
                applyAuthoritativeDbmRange(decision.range);
            }
        }
    };
    auto retireDbmRangeWithoutEcho =
        [this, applet, sw, encoderRecoveryPending]() {
        // Some Flex firmware accepts a display range command without echoing
        // min_dbm/max_dbm. In that case the decoder is already using the range
        // the radio adopted, so only retire the stale-echo guard; reverting to
        // PanadapterModel here would restore the pre-command range and corrupt
        // every subsequent FFT bin until another status happened to arrive.
        sw->cancelPendingDbmRangeChange();
        if (auto* pan = m_radioModel.panadapter(applet->panId())) {
            m_radioModel.cancelReceiveRange(pan);
        }
        if (*encoderRecoveryPending) {
            *encoderRecoveryPending = false;
            sw->reacquireNoiseFloorLock();
        }
    };
    auto finishDbmRangeHandshake = [pendingDbm, applyAuthoritativeDbmRange,
                                    retireDbmRangeWithoutEcho](quint64 generation) {
        const DbmRangeTransition::HandshakeDecision decision =
            pendingDbm->finish(generation);
        if (decision.action == DbmRangeTransition::HandshakeAction::ReconcileRadioRange) {
            applyAuthoritativeDbmRange(decision.range);
        } else if (decision.action
                   == DbmRangeTransition::HandshakeAction::RetireWithoutEcho) {
            retireDbmRangeWithoutEcho();
        }
    };
    auto armDbmRangeHandshake = [this, applet, sw, pendingDbm, finishDbmRangeHandshake,
                                 encoderRecoveryPending, rangeWiringEpoch]
                                (float minDbm, float maxDbm) {
        const quint64 generation = pendingDbm->arm(
            minDbm, maxDbm, QDateTime::currentMSecsSinceEpoch());
        const QString id = applet->panId();
        DbmRangeTransition::watchPanRange(sw, m_radioModel, m_radioModel.panadapter(id),
            pendingDbm, generation, kDbmRangeHandshakeTimeoutMs,
            [sw, applet = QPointer<PanadapterApplet>(applet), rangeWiringEpoch, id] {
                return sw->dbmRangeWireEpoch() == rangeWiringEpoch && applet && applet->panId() == id;
            },
            [sw, encoderRecoveryPending] {
                *encoderRecoveryPending = false;
                sw->cancelPendingDbmRangeChange();
            }, finishDbmRangeHandshake);
        return generation;
    };
    auto sendDbmRangeCommand =
        [this, applet, sw, pendingDbm, encoderDbmRange, encoderRecoveryPending,
         armDbmRangeHandshake, setStreamDbmRange, applyAuthoritativeDbmRange, rangeWiringEpoch,
         sessionCommandsPan]
        (float minDbm, float maxDbm, bool encoderOnly = false) {
        // Commit decoder/handshake state only after validation and dispatch.
        if (!m_radioModel.backendCapabilities().radioOwnsDbmScale) {
            return false;
        }
        if (!dbmRangeLooksPlausible(minDbm, maxDbm)) {
            qCWarning(lcProtocol).noquote()
                << "MainWindow: rejecting implausible dBm range"
                << QStringLiteral("pan=%1").arg(applet->panId())
                << QStringLiteral("min=%1").arg(minDbm, 0, 'f', 2)
                << QStringLiteral("max=%1").arg(maxDbm, 0, 'f', 2);
            return false;
        }
        QPointer<PanadapterModel> pan = m_radioModel.panadapter(applet->panId());
        if (!pan || !sessionCommandsPan()) {
            return false;
        }
        // A rejection falls back to the range the radio last confirmed, never
        // to an earlier request still in flight.
        const DbmRangeTransition::Range previousRange{pan->minDbm(), pan->maxDbm()};
        const auto generation = std::make_shared<quint64>(0);
        const QPointer<SpectrumWidget> guard(sw);
        return DbmRangeTransition::dispatchValidatedRange({minDbm, maxDbm}, [&]() {
            return m_radioModel.requestPanDisplay(pan,
                {PanDisplayField::LevelRange, PanLevelRange{minDbm, maxDbm}},
            [this, guard, pan, pendingDbm, generation, previousRange,
             applyAuthoritativeDbmRange, setStreamDbmRange, encoderRecoveryPending,
             rangeWiringEpoch, sessionCommandsPan](const RadioControlReply& reply) {
                const bool accepted = reply.kind == RadioControlReply::Kind::Accepted;
                if (!guard || !pan
                    || guard->dbmRangeWireEpoch() != rangeWiringEpoch
                    || pan != m_radioModel.panadapter(pan->panId())
                    || !sessionCommandsPan()) {
                    return;
                }
                const DbmRangeTransition::HandshakeDecision decision =
                    pendingDbm->completeReply(*generation, accepted, previousRange);
                if (decision.action == DbmRangeTransition::HandshakeAction::Ignore) {
                    return;
                }
                // Accepted reply-only writes converge the same canonical model
                // as status. Any later radio status remains authoritative.
                if (!pan->setRange(decision.range.minDbm, decision.range.maxDbm)) {
                    if (accepted) {
                        // A reply confirms command acceptance, not which aperture
                        // the next queued FFT used. Keep its frame guard alive.
                        setStreamDbmRange(decision.range.minDbm, decision.range.maxDbm);
                        guard->setDbmRange(decision.range.minDbm, decision.range.maxDbm);
                        if (*encoderRecoveryPending) {
                            *encoderRecoveryPending = false;
                            guard->reacquireNoiseFloorLock();
                        }
                    } else {
                        applyAuthoritativeDbmRange(decision.range);
                    }
                }
            }) != ReceiveDispatch::Unsupported;
        }, [&]() {
            *generation = armDbmRangeHandshake(minDbm, maxDbm);
            *encoderRecoveryPending = encoderOnly;
            if (encoderOnly) {
                sw->cancelPendingDbmRangeChange();
            }
            setStreamDbmRange(minDbm, maxDbm, true);
        });
    };

    // Guard: wirePanadapter() is called once at startup (for m_panApplet) and
    // again from panadapterAdded for the same widget.  Without these disconnects
    // every sw/menu/applet → this signal would be connected twice, causing each
    // user gesture to fire two identical radio commands (e.g. duplicate
    // "display pan set … min_dbm= max_dbm=").  Clearing prior connections here
    // replaces the scattered per-signal disconnect guards below.
    sw->disconnect(this);
    menu->disconnect(this);
    applet->disconnect(this);
    // These connections belong to the pane's wiring, not decoder routing:
    // routeRttyDecoderOutput() may already have selected this same applet,
    // and its unchanged-target fast path cannot restore a connection removed
    // by the bulk disconnect above. Every close must persist dismissal (#5353),
    // every Mark and Shift choice must reach the slice (#7094, #6968), every
    // decoder choice and decoder setting must reach the decoder, and Stop and
    // Abort must reach the transmitter.
    connect(applet, &PanadapterApplet::rttyPanelCloseRequested,
            this, &MainWindow::onRttyPanelCloseRequested);
    connect(applet, &PanadapterApplet::rttyMarkHzChanged,
            this, &MainWindow::onRttyDecoderMarkChosen);
    connect(applet, &PanadapterApplet::rttyShiftHzChanged,
            this, &MainWindow::onRttyDecoderShiftChosen);
    connect(applet, &PanadapterApplet::rttyEngineChanged,
            this, &MainWindow::selectRttyRxBackend);
    connect(applet, &PanadapterApplet::rttyOptionsChanged,
            this, &MainWindow::onRttyOptionsChanged);
    connect(applet, &PanadapterApplet::rttyModelActionRequested,
            this, &MainWindow::rttyRxModelAction);
    connect(applet, &PanadapterApplet::rttyTxStartRequested, this, &MainWindow::onRttyTxStartRequested);
    connect(applet, &PanadapterApplet::rttyTxStopRequested, this, &MainWindow::onRttyTxStopRequested);
    connect(applet, &PanadapterApplet::rttyTxAbortRequested, this, &MainWindow::onRttyTxAbortRequested);
    connect(applet, &PanadapterApplet::rttyTxTyped, this, &MainWindow::onRttyTxTyped);
    connect(applet, &PanadapterApplet::rttyTxBackspace, this, &MainWindow::onRttyTxBackspace);
    connect(applet, &PanadapterApplet::rttyTxTextReplaced, this, &MainWindow::onRttyTxTextReplaced);
    connect(applet, &PanadapterApplet::rttyTxConfigChanged, this, &MainWindow::onRttyTxConfigChanged);
    // A callsign picked in the CW text becomes the DX call for CWX macros.
    connect(applet, &PanadapterApplet::cwCallsignPicked, this,
            [this](const QString& call) { m_radioModel.cwxModel().setDxCall(call); });
    QObject::disconnect(this, &MainWindow::bandStackRestoreStarting, sw, nullptr);
    connect(this, &MainWindow::bandStackRestoreStarting,
            sw, [applet, pendingDbm, reconcileDbmRangeFromModel]
                (const QString& panId) {
        if (applet->panId() == panId && pendingDbm->active()) {
            reconcileDbmRangeFromModel();
        }
    });
    if (m_appletPanel && m_appletPanel->rxApplet()) {
        QObject::disconnect(m_appletPanel->rxApplet(), nullptr, sw, nullptr);
    }
    sw->setFpsMeterSyncStatsProvider([this]() {
        return receivePresentationOverlayStatsText();
    });

    auto updateKiwiWaterfallView = [this, applet, sw](double centerMhz,
                                                      double bandwidthMhz) {
        if (m_kiwiSdrManager && applet && sw) {
            const QString displayProfileId =
                kiwiSdrProfileForPan(applet->panId());
            for (SliceModel* slice : m_radioModel.slices()) {
                if (!slice || slice->panId() != applet->panId()
                    || !m_radioModel.sliceMayBelongToUs(slice->sliceId())) {
                    continue;
                }
                const QString profileId =
                    m_kiwiSdrManager->assignedProfileForSlice(slice->sliceId());
                if (profileId.isEmpty()) {
                    continue;
                }
                m_kiwiSdrManager->updateWaterfallView(
                    slice->sliceId(), applet->panId(), centerMhz,
                    bandwidthMhz, sw->wfLineDuration());
                const bool profileCanDriveWaterfall =
                    KiwiSdrClient::stateAllowsReceiverControl(
                        m_kiwiSdrManager->state(profileId))
                    && m_kiwiSdrManager->waterfallAvailable(profileId);
                if (profileId == displayProfileId
                    && kiwiSdrPanDisplaysKiwi(applet->panId())
                    && profileCanDriveWaterfall) {
                    sw->setKiwiSdrWaterfallAvailable(
                        m_kiwiSdrManager->waterfallAvailable(profileId));
                    sw->setKiwiSdrWaterfallProfile(profileId);
                    sw->setKiwiSdrWaterfallActive(true);
                    syncKiwiSdrAppletWaterfallState();
                }
            }
        }
    };

    auto kiwiGestureLastViewUpdate = std::make_shared<QElapsedTimer>();
    const auto updateKiwiWaterfallViewForGesture =
        [updateKiwiWaterfallView,
         kiwiGestureLastViewUpdate](double centerMhz, double bandwidthMhz) {
            const bool updateDue =
                !kiwiGestureLastViewUpdate->isValid()
                || kiwiGestureLastViewUpdate->elapsed()
                       >= kKiwiGestureViewUpdateMs;
            if (!updateDue) {
                return;
            }
            updateKiwiWaterfallView(centerMhz, bandwidthMhz);
            kiwiGestureLastViewUpdate->restart();
        };

    const auto updateKiwiWaterfallViewUnlessDeferred =
        [updateKiwiWaterfallView, updateKiwiWaterfallViewForGesture, sw,
         kiwiGestureLastViewUpdate](double centerMhz, double bandwidthMhz) {
            if (sw && sw->waterfallViewUpdateDeferred()) {
                return;
            }
            if (sw && sw->frequencyRangeGestureActive()) {
                updateKiwiWaterfallViewForGesture(centerMhz, bandwidthMhz);
                return;
            }
            updateKiwiWaterfallView(centerMhz, bandwidthMhz);
            kiwiGestureLastViewUpdate->invalidate();
        };

    connect(sw, &SpectrumWidget::frequencyRangeChanged,
            this, updateKiwiWaterfallViewUnlessDeferred);
    connect(sw, &SpectrumWidget::frequencyRangeChangeRequested,
            this, updateKiwiWaterfallViewUnlessDeferred);
    connect(sw, &SpectrumWidget::centerChangeRequested,
            this, [updateKiwiWaterfallView, updateKiwiWaterfallViewForGesture,
                   sw, kiwiGestureLastViewUpdate](double centerMhz) {
                if (!sw) {
                    return;
                }
                if (sw->frequencyRangeGestureActive()) {
                    return;
                }
                if (sw->panDragActive()) {
                    updateKiwiWaterfallViewForGesture(centerMhz,
                                                      sw->bandwidthMhz());
                    return;
                }
                updateKiwiWaterfallView(centerMhz, sw->bandwidthMhz());
                kiwiGestureLastViewUpdate->invalidate();
            });
    connect(sw, &SpectrumWidget::panDragSettled,
            this, [this, updateKiwiWaterfallView,
                   kiwiGestureLastViewUpdate](double centerMhz,
                                              double bandwidthMhz) {
                updateKiwiWaterfallView(centerMhz, bandwidthMhz);
                kiwiGestureLastViewUpdate->invalidate();
                retryAllDeferredKiwiLeaveReconcile();
            });
    connect(sw, &SpectrumWidget::frequencyRangeSettled,
            this, [this, updateKiwiWaterfallView,
                   kiwiGestureLastViewUpdate](double centerMhz,
                                              double bandwidthMhz) {
                updateKiwiWaterfallView(centerMhz, bandwidthMhz);
                kiwiGestureLastViewUpdate->invalidate();
                retryAllDeferredKiwiLeaveReconcile();
            });
    connect(sw, &SpectrumWidget::kiwiSdrDisplaySourceRequested,
            this, [this, applet](bool kiwi) {
        setKiwiSdrPanDisplaySource(applet->panId(), kiwi);
    });

    // Wire band plan manager to this spectrum widget
    sw->setBandPlanManager(m_bandPlanMgr);

    // Panadapter zoom limits. A backend that knows its real span range reports
    // it (per-pan, addressed); the FlexLib model table is the fallback for one
    // that doesn't — which is every Flex radio, so that path is unchanged.
    //
    // The fallback is not harmless when it's wrong: it falls through to 5.4 MHz
    // for any model string it doesn't recognise, so an HL2 delivering 384 kHz
    // could be zoomed fourteen times past its own data and the spectrum that was
    // never sampled rendered as black bars.
    applyPanBandwidthLimitsToWidget(
        applet->panId(), sw,
        m_radioModel.panMinBandwidthMhz(applet->panId()),
        m_radioModel.panMaxBandwidthMhz(applet->panId()));
    QObject::disconnect(&m_radioModel, &RadioModel::panBandwidthLimitsChanged,
                        sw, nullptr);
    connect(&m_radioModel, &RadioModel::panBandwidthLimitsChanged,
            sw, [this, applet, sw](const QString& panId, double minMhz, double maxMhz) {
        // Applets exist before any backend connects, so a connect-time report has
        // to re-clamp the widgets already on screen.
        if (panId != applet->panId()) {
            return;
        }
        // Don't undo the KiwiSDR widening. When this pan is displaying a Kiwi, the
        // data on screen is the Kiwi's, so syncKiwiSdrPanadapterUiState() widens
        // the ceiling to whichever of the two reaches further. Applying the local
        // backend's report raw would cap a displayed Kiwi at the HL2's 384 kHz on
        // connect — the local radio's limit clamping a zoom the Kiwi can fill.
        // (#4470)
        applyPanBandwidthLimitsToWidget(panId, sw, minMhz, maxMhz);
        refreshPanZoomControls();
    });

    // Set panId on the overlay menu so +RX routes to the correct pan
    menu->setPanId(applet->panId());
    menu->setMemories(m_radioModel.memories(), m_radioModel.memoriesWritable());
    menu->setRadioModel(&m_radioModel);
    menu->setKiwiSdrManager(m_kiwiSdrManager);
    menu->setRadioCapabilities(m_radioModel.capabilities());
    menu->setDeclaredBands(m_radioModel.declaredBands(),
                           m_radioModel.backendCapabilities().declaredBandRanges);
    applyTuningRangeToOverlayMenu(menu);
    applyNotchCapabilities(sw);
    applyRadioSideDspToPanDisplay(sw);

    // Antenna list → this overlay menu (per-pan, mirrors VfoWidget pattern) (#1260)
    connect(&m_radioModel, &RadioModel::antListChanged,
            menu, &SpectrumOverlayMenu::setAntennaList,
            Qt::UniqueConnection);
    menu->setAntennaList(m_radioModel.antennaList());

    // Apply smart spot filter state to this (possibly new) panadapter
    sw->setSmartSpotFilter(m_smartSpotFilterEnabled, m_smartSpotFilterEnabledMs);
    sw->setSmartSpotFilterOpacity(
        AppSettings::instance().value("SmartSpotFilterOpacity", 80).toInt());
    sw->setSmartSpotFilterDelayS(
        AppSettings::instance().value("SmartSpotFilterDelayS", 30).toInt());
    sw->setSmartSpotFilterMatchHz(
        AppSettings::instance().value("SmartSpotFilterMatchHz", 1000).toInt());

    // Apply current prop forecast state to this (possibly new) panadapter
    if (m_propForecast) {
        sw->setPropForecastVisible(m_propForecast->isEnabled());
        if (m_propForecast->isEnabled()) {
            PropForecast fc = m_propForecast->lastForecast();
            sw->setPropForecast(fc.kIndex, fc.aIndex, fc.sfi);
        }
    }

    // Click on K/A/SFI overlay → open prop dashboard
    connect(sw, &SpectrumWidget::propForecastClicked,
            this, &MainWindow::showPropDashboard);

    if (auto* pan = m_radioModel.panadapter(applet->panId())) {
        connect(pan, &PanadapterModel::wideChanged,
                sw, &SpectrumWidget::setWideActive,
                Qt::UniqueConnection);
        sw->setWideActive(pan->wideActive());
        connect(pan, &PanadapterModel::wnbStateChanged,
                sw, &SpectrumWidget::syncWnbState,
                Qt::UniqueConnection);
        connect(pan, &PanadapterModel::wnbStateChanged,
                menu, &SpectrumOverlayMenu::syncWnbState,
                Qt::UniqueConnection);
        sw->syncWnbState(pan->wnbActive(), pan->wnbLevel(), pan->wnbUpdating());
        menu->syncWnbState(pan->wnbActive(), pan->wnbLevel(), pan->wnbUpdating());

        // Route confirmed level changes (min_dbm / max_dbm) from the radio to
        // this pan's spectrum widget.  Using the per-pan PanadapterModel signal
        // (guarded by change detection) rather than the RadioModel-level
        // panadapterLevelChanged signal ensures that:
        //   a) stale echo-backs (same value) don't overwrite the user's in-flight
        //      local change while waiting for the radio to confirm the command, and
        //   b) in multi-pan setups, a level update on pan B doesn't incorrectly
        //      update pan A's dBm scale.
        QObject::disconnect(pan, &PanadapterModel::levelChanged, sw, nullptr);
        connect(pan, &PanadapterModel::levelChanged,
                sw, [sw, pendingDbm, setStreamDbmRange,
                     applyAuthoritativeDbmRange,
                     encoderRecoveryPending](float minDbm, float maxDbm) {
            const DbmRangeTransition::HandshakeDecision decision =
                pendingDbm->observeRadioRange(
                    minDbm, maxDbm, QDateTime::currentMSecsSinceEpoch(),
                    kDbmRangeHandshakeTimeoutMs);
            if (decision.action
                == DbmRangeTransition::HandshakeAction::HoldRequestedRange) {
                setStreamDbmRange(
                    decision.range.minDbm, decision.range.maxDbm, true);
                return;
            }
            if (decision.action
                == DbmRangeTransition::HandshakeAction::ReconcileRadioRange) {
                applyAuthoritativeDbmRange(decision.range);
                return;
            }
            setStreamDbmRange(minDbm, maxDbm);
            if (*encoderRecoveryPending) {
                *encoderRecoveryPending = false;
                sw->reacquireNoiseFloorLock();
                return;
            }
            if (sw->isDraggingDbmScale()) {
                return;
            }
            sw->setDbmRange(minDbm, maxDbm);
        });

        // Prime the spectrum widget with the pan's current dBm range immediately
        // so the noise-floor auto-adjust starts from the correct position.
        // Without this, the widget defaults to refLevel=-50 / dynamicRange=100
        // while the radio model already knows the saved range (e.g. -130 to -40).
        // On reconnect the auto-adjust would animate from the wrong baseline and
        // fire dbmRangeChangeRequested with bogus values — which then locks out the
        // correct radio-reported range via the pendingDbm guard. (#3034)
        // A radio that stores and publishes no range leaves the model at its
        // built-in -130..-40; the remembered range goes in first.
        restoreClientOwnedDbmRange(pan, sw->panIndex());
        sw->setDbmRange(pan->minDbm(), pan->maxDbm());

        // Also set here, not only from applyCapabilitiesToUi: a pane added
        // AFTER connect (Add Panadapter, a layout change) never sees that
        // signal, and would arm its auto-floor against a radio that cannot
        // echo a range — one runaway pane is enough to churn the session.
        sw->setRadioOwnsDbmScale(!m_radioModel.isConnected()
                                 || m_radioModel.backendCapabilities().radioOwnsDbmScale);
        // The other half of the auto-floor gate, for the same reason: a pane
        // added after connect must learn that this radio's bins are absolute,
        // or it arms nothing on an HL2/ANAN/RTL-SDR that the pane created
        // before connect is happily running.
        sw->setPanBinsAbsolute(m_radioModel.isConnected()
                               && m_radioModel.backendCapabilities().panBinsAbsolute());
        sw->setSquelchScale(activeSliceSquelchScale());

        wirePanDisplayStatus(applet, pan);
    }
    syncTxWaterfallSliceToSpectrums();

    // ── Debounced resize → re-push xpixels/ypixels to the radio (#1511) ───
    // When the layout changes (e.g. adding a second pan, splitting, resizing),
    // the FFT pane dimensions change but the radio keeps encoding FFT bins to the
    // old yPixels scale.  This causes a ~5 dB noise-floor offset until restart.
    // A 300ms debounce avoids flooding the radio during animated resizes.
    {
        const OwnedSingleShotTimer resizeTimer = ensureOwnedSingleShotTimer(
            sw, QStringLiteral("panDimensionDebounceTimer"), 300);
        if (resizeTimer.newlyCreated) {
            connect(sw, &SpectrumWidget::dimensionsChanged,
                    resizeTimer.timer,
                    [timer = resizeTimer.timer](int, int) { timer->start(); });
            connect(resizeTimer.timer, &QTimer::timeout,
                    this, [this, applet, sw]() {
                auto* pan = m_radioModel.panadapter(applet->panId());
                if (!pan || !sw) {
                    return;
                }
                if (!panPixelDimensionsReady(sw)) {
                    return;
                }
                requestPanDimensionsForRadio(pan->panId(), sw);
            });
        }
    }

    // ── Tuning step size → this pan's spectrum widget ─────────────────────
    // The global connection only covers AppSettings + radio command.
    // Each pan must also receive stepSizeChanged so scroll-to-tune
    // uses the correct step regardless of which pan is active.
    connect(m_appletPanel->rxApplet(), &RxApplet::stepSizeChanged,
            sw, &SpectrumWidget::setStepSize);

    // ── Pan activation: clicking on this pan makes it active ─────────────
    connect(applet, &PanadapterApplet::activated,
            m_panStack, &PanadapterStack::setActivePan,
            Qt::UniqueConnection);

    // ── Close pan: X button on title bar closes this pan ────────────────
    connect(applet, &PanadapterApplet::closeRequested,
            this, [this](const QString& panId) {
        // Don't close the last pan
        if (m_panStack->count() <= 1) return;
        // removePanadapter sends "display pan remove" + "display panafall
        // remove", so a panafall-created pan also frees its waterfall (#3843).
        closePanForgettingCenterLock(panId);
    });

    // ── User drag actions from spectrum → radio (per-pan) ──────────────────
    connect(sw, &SpectrumWidget::frequencyRangeChangeRequested,
            this, [this, applet](double center, double bandwidth) {
        applyPanRangeRequest(applet->panId(), center, bandwidth, "explicit-pan-range");
    });
    connect(sw, &SpectrumWidget::bandwidthChangeRequested,
            this, [this, applet](double bw) {
        if (kiwiSdrPanDisplaysKiwi(applet->panId()) || panSpanFixedByBackend()) {
            return;
        }
        // #4142: a bandwidth drag is user intent — during the profile-load
        // hold a bare sendCommand() is silently destroyed; defer it instead.
        m_radioModel.requestPanBandwidth(applet->panId(), bw);
    });
    connect(sw, &SpectrumWidget::centerChangeRequested,
            this, [this, applet](double center) {
        if (kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        // Clamp against EFFECTIVE bandwidth (a deferred zoom's pending value,
        // else the model): during the hold the model deliberately lags the
        // user's deferred request. Dispatch re-clamps against live geometry
        // regardless — this caller clamp is UX-only.
        const double effBw =
            m_radioModel.effectivePanBandwidthMhz(applet->panId());
        if (effBw > 0.0) {
            center = std::max(center, effBw / 2.0);
        }
        // requestPanCenter() keeps the model aligned even if the radio sends no
        // display status back (TCI dds follows it) and defers during profile
        // load (#4142). Intent Drag: on a VFO-slaved scope that is a retune;
        // other centre-only callers use the default Range.
        m_radioModel.requestPanCenter(applet->panId(), center, -1.0,
                                      IRadioBackend::PanCenterIntent::Drag);
    });
    // Band/Segment Zoom toggle off the pan's radio-authoritative model state
    // (togglePanZoomModeForPan) — shared with the keyboard/MIDI shortcuts
    // (MainWindow_Shortcuts.cpp) and the RC28/FlexControl paths
    // (MainWindow_Controllers.cpp), and per-pan by construction. These are the
    // "B"/"S" BUTTONS in the waterfall corner -- the only emitters of these two
    // signals, and the only band/segment-zoom surface the capability gate used
    // to reach. An earlier wording here called them a right-click menu; there
    // is no such path, and reading it as one is how the other six surfaces went
    // uncounted. They target THIS applet's pan, not the active slice's. (#4057)
    connect(sw, &SpectrumWidget::bandZoomRequested,
            this, [this, applet]() {
        togglePanZoomModeForPan(applet->panId(), /*segmentZoom=*/false);
    });
    connect(sw, &SpectrumWidget::segmentZoomRequested,
            this, [this, applet]() {
        togglePanZoomModeForPan(applet->panId(), /*segmentZoom=*/true);
    });
    connect(sw, &SpectrumWidget::filterChangeRequested,
            this, [this](int lo, int hi) {
        if (auto* s = activeSlice()) s->setFilterWidth(lo, hi);
    });

    connect(sw, &SpectrumWidget::dbmRangeChangeRequested,
            this, [this, applet, sw, setStreamDbmRange, sendDbmRangeCommand]
                  (float minDbm, float maxDbm) {
        if (sw->kiwiSdrWaterfallActive()) {
            sw->setDbmRange(minDbm, maxDbm);
            sw->prepareForFftScaleChange();
            sw->reacquireNoiseFloorLock();
            return;
        }

        const bool profileLoadHeld = profileLoadRadioStateWritesHeld();
        const bool autoFloorChange = sw->pendingAutoNoiseFloorDbmRange();

        // A backend whose auto-floor cannot converge would ratchet the reference
        // level down ~24 dB/s forever, so re-seed the widget from the pan's real
        // range and drop the request. Same predicate as
        // SpectrumWidget::applyNoiseFloorAutoAdjust (noiseFloorAutoAdjustAllowed:
        // echo OR absolute bins), unlike the "can a range be SENT" gates. Kept as
        // a backstop for panes created before connect. Never forces
        // setNoiseFloorEnable(false), the operator's toggle.
        const RadioCapabilities& dbmCaps = m_radioModel.backendCapabilities();
        if (autoFloorChange
            && !noiseFloorAutoAdjustAllowed(dbmCaps.radioOwnsDbmScale,
                                            dbmCaps.panBinsAbsolute())) {
            if (auto* pan = m_radioModel.panadapter(applet->panId())) {
                sw->setDbmRange(pan->minDbm(), pan->maxDbm());
            }
            return;
        }
        if (profileLoadPanDisplaySettling(applet->panId()) && autoFloorChange) {
            if (auto* pan = m_radioModel.panadapter(applet->panId())) {
                if (pan->panStreamId() && dbmCaps.radioOwnsDbmScale && !dbmCaps.panBinsAbsolute()) {
                    setStreamDbmRange(pan->minDbm(), pan->maxDbm());
                }
                sw->setDbmRange(pan->minDbm(), pan->maxDbm());
            }
            sw->reacquireNoiseFloorLock();
            return;
        }

        const bool localOnly = profileLoadHeld || autoFloorChange;
        if (localOnly) {
            // Local-only dBm changes must not update the decoder. The
            // stream decodes radio FFT pixel values using the radio's actual
            // min_dbm/max_dbm; changing that decoder without sending the same
            // range to the radio creates a feedback loop where the estimated
            // noise floor and display scale chase each other indefinitely.
            sw->setDbmRange(minDbm, maxDbm);
            return;
        }

        // #3977: refuse the WHOLE operation — local decoder commit included —
        // when this session no longer owns the pan. Gating only the outbound
        // command (RadioModel::sendCommand backstop) would leave the local
        // FFT decoder committed to a range the radio never adopted, with no
        // levelChanged echo to ever resync it.
        if (auto* pan = m_radioModel.panadapter(applet->panId());
            pan && !pan->ownedByClient(m_radioModel.ourClientHandle())) {
            return;
        }

        // A dropped dispatch is expected where the client owns the range (HL2:
        // no command plane); the adopt below is a no-op on a radio-owned range.
        sendDbmRangeCommand(minDbm, maxDbm);
        // After the handshake is armed: when the range moves, the model's
        // levelChanged reads as the echo of this request and completes it. A
        // request for the range the model already holds emits nothing, and the
        // handshake runs to kDbmRangeHandshakeTimeoutMs.
        // The 3D floor resync after a zoom is the widget's own move: sent as
        // any request, never adopted or stored as the operator's range.
        if (!sw->emittingDssZoomFloorDbmRange()) {
            adoptClientOwnedDbmRange(applet->panId(), sw->panIndex(), minDbm, maxDbm);
        }
    });
    connect(sw, &SpectrumWidget::radioDbmHeadroomRecoveryRequested,
            this, [this, applet, sw, encoderDbmRange,
                   sendDbmRangeCommand](float lowerHeadroomDb, float upperHeadroomDb) {
        if (sw->kiwiSdrWaterfallActive()
            || profileLoadRadioStateWritesHeld()) {
            return;
        }
        // Headroom recovery asks the RADIO to move its scale — the clue is in
        // the name of the signal that gets us here. A backend whose scale is
        // fixed has nothing to ask and nothing that will answer, so the request
        // is dropped, the handshake never completes, and the auto-floor retries
        // it forever: this is the second source of the 24 dB/s dBm ratchet, and
        // it survives gating the dbmRangeChangeRequested path alone (measured
        // on an IC-9700 — the sendCommand lines stop, the rejections do not).
        if (!m_radioModel.backendCapabilities().radioOwnsDbmScale) {
            return;
        }
        if (auto* pan = m_radioModel.panadapter(applet->panId());
            pan && !pan->ownedByClient(m_radioModel.ourClientHandle())) {
            return;
        }

        DbmRangeTransition::Range recoveryRange =
            DbmRangeTransition::clippedFloorRecoveryRange(
                encoderDbmRange->minDbm,
                encoderDbmRange->maxDbm,
                lowerHeadroomDb);
        recoveryRange = DbmRangeTransition::clippedPeakRecoveryRange(
            recoveryRange.minDbm, recoveryRange.maxDbm, upperHeadroomDb);
        if (!DbmRangeTransition::materiallyDifferent(*encoderDbmRange, recoveryRange)) {
            return;
        }
        sendDbmRangeCommand(recoveryRange.minDbm, recoveryRange.maxDbm, true);
    });
    connect(sw, &SpectrumWidget::dbmRangeDragFinished,
            this, [this, applet, sw, setStreamDbmRange,
                   sendDbmRangeCommand](float minDbm, float maxDbm) {
        if (sw->kiwiSdrWaterfallActive()) {
            sw->setDbmRange(minDbm, maxDbm);
            sw->prepareForFftScaleChange();
            sw->reacquireNoiseFloorLock();
            return;
        }

        // #3977: same whole-operation refusal as dbmRangeChangeRequested.
        if (auto* pan = m_radioModel.panadapter(applet->panId());
            pan && !pan->ownedByClient(m_radioModel.ourClientHandle())) {
            return;
        }

        // A hand drag is a deliberate operator action, so it still moves the
        // LOCAL scale on a fixed-scale backend — but there is no radio-side
        // range to command and no echo to wait for, so skip the handshake and
        // the command. Arming the handshake here would leave m_pendingDbmRange
        // set until it times out, which is what blocks the next legitimate
        // range update (SpectrumWidget::setDbmRange's early return).
        if (!m_radioModel.backendCapabilities().radioOwnsDbmScale) {
            sw->setDbmRange(minDbm, maxDbm);
            setStreamDbmRange(minDbm, maxDbm, true);
            adoptClientOwnedDbmRange(applet->panId(), sw->panIndex(),
                                     minDbm, maxDbm);
            return;
        }

        sendDbmRangeCommand(minDbm, maxDbm);
        adoptClientOwnedDbmRange(applet->panId(), sw->panIndex(), minDbm, maxDbm);
    });

    // ── TNF signals ──────────────────────────────────────────────────────
    // QPointer guards against dangling sw when a pan is removed (#381)
    QPointer<SpectrumWidget> swGuard(sw);
    auto* tnf = &m_radioModel.tnfModel();
    auto rebuildTnfMarkers = [this, swGuard]() {
        if (!swGuard) return;
        auto* t = &m_radioModel.tnfModel();
        QVector<SpectrumWidget::TnfMarker> markers;
        for (const auto& e : t->tnfs())
            markers.append({e.id, e.freqMhz, e.widthHz, e.depthDb, e.permanent});
        swGuard->setTnfMarkers(markers);
    };
    QObject::disconnect(tnf, &TnfModel::tnfChanged, sw, nullptr);
    QObject::disconnect(tnf, &TnfModel::tnfRemoved, sw, nullptr);
    QObject::disconnect(tnf, &TnfModel::notchChangeRequested, sw, nullptr);
    connect(tnf, &TnfModel::notchChangeRequested, sw, [tnf, rebuildTnfMarkers] {
        if (tnf->confirmsControls()) { rebuildTnfMarkers(); }
    });
    connect(tnf, &TnfModel::tnfChanged,  sw, rebuildTnfMarkers);
    connect(tnf, &TnfModel::tnfRemoved,  sw, rebuildTnfMarkers);
    connect(tnf, &TnfModel::globalEnabledChanged,
            sw, &SpectrumWidget::setTnfGlobalEnabled,
            Qt::UniqueConnection);
    QObject::disconnect(m_tnfIndicatorConnection);
    m_tnfIndicatorConnection = connect(
        tnf, &TnfModel::globalEnabledChanged,
        this, [this](bool on) {
            m_tnfIndicator->setStyleSheet(on
                ? "QLabel { color: #00b4d8; font-weight: bold; font-size: 24px; }"
                : "QLabel { color: #404858; font-weight: bold; font-size: 24px; }");
            StatusIndicator::setCheckedFor(m_tnfIndicator, on);
        });

    // FDX indicator style update
    QObject::disconnect(m_fdxIndicatorConnection);
    m_fdxIndicatorConnection = connect(
        &m_radioModel, &RadioModel::infoChanged, this, [this]() {
            const bool fdx = m_radioModel.fullDuplexEnabled();
            m_fdxIndicator->setStyleSheet(fdx
                ? "QLabel { color: #00b4d8; font-weight: bold; font-size: 24px; }"
                : "QLabel { color: #404858; font-weight: bold; font-size: 24px; }");
            StatusIndicator::setCheckedFor(m_fdxIndicator, fdx);
        });
    connect(sw, &SpectrumWidget::tnfCreateRequested,   tnf, &TnfModel::createTnf,
            Qt::UniqueConnection);
    connect(sw, &SpectrumWidget::tnfMoveRequested,     tnf, &TnfModel::setTnfFreq,
            Qt::UniqueConnection);
    connect(sw, &SpectrumWidget::tnfRemoveRequested,   tnf, &TnfModel::requestRemoveTnf,
            Qt::UniqueConnection);
    connect(sw, &SpectrumWidget::tnfWidthRequested,    tnf, &TnfModel::setTnfWidth,
            Qt::UniqueConnection);
    connect(sw, &SpectrumWidget::tnfDepthRequested,    tnf, &TnfModel::setTnfDepth,
            Qt::UniqueConnection);
    connect(sw, &SpectrumWidget::tnfPermanentRequested, tnf, &TnfModel::setTnfPermanent,
            Qt::UniqueConnection);

    // ── Spot markers ─────────────────────────────────────────────────────
    auto* spots = &m_radioModel.spotModel();
    auto rebuildSpots = [this, swGuard]() {
        if (!swGuard) return;  // widget destroyed (layout change)
        auto* s = &m_radioModel.spotModel();
        const bool showMemories =
            AppSettings::instance().value("IsMemorySpotsEnabled", "False").toString() == "True";
        const QHash<int, int> duplicates = s->duplicateSpots();
        QVector<SpectrumWidget::SpotMarker> markers;
        for (const auto& spot : s->spots()) {
            if (spot.source == "Memory" && !showMemories)
                continue;
            if (duplicates.contains(spot.index)) {
                continue;
            }
            qint64 tsMs = 0;
            if (spot.source != "Memory") {
                tsMs = (spot.timestamp.isValid() && spot.timestamp.toMSecsSinceEpoch() > 0)
                    ? spot.timestamp.toMSecsSinceEpoch()
                    : spot.addedMs;
            }
            QColor dxccCol;
            if (m_dxccProvider.isEnabled() && spot.source != "Memory")
                dxccCol = m_dxccProvider.colorForSpot(spot.callsign, spot.rxFreqMhz, spot.mode);
            markers.append({spot.index, spot.callsign, spot.rxFreqMhz, spot.color, spot.mode,
                            dxccCol, spot.source, spot.spotterCallsign, spot.comment, tsMs,
                            spot.backgroundColor});
        }
        swGuard->setSpotMarkers(markers);
    };
    // Coalesce spot-model change bursts into a single rebuild per repaint
    // cadence (#2481). Each rebuildSpots() iterates every spot, runs a DXCC
    // colour lookup per spot, and diffs the whole marker vector. Firing it
    // once per incoming spot — and once per panadapter — turns two
    // simultaneous high-rate cluster feeds (e.g. two LogHX3 Spot Machines via
    // SpotCollector) into an O(spots x spots/sec x pans) main-thread storm
    // that stutters the waterfall. A short single-shot timer collapses a burst
    // of N spot signals into one rebuild. Parented to sw so it dies with the
    // pan; QPointer in rebuildSpots already guards against a dangling widget.
    const OwnedSingleShotTimer spotRebuildTimer = ensureOwnedSingleShotTimer(
        sw, QStringLiteral("spotRebuildTimer"), 50);  // ~20 Hz, below FFT repaint cadence
    if (spotRebuildTimer.newlyCreated) {
        connect(spotRebuildTimer.timer, &QTimer::timeout, sw, rebuildSpots);
        QPointer<QTimer> rebuildTimerGuard(spotRebuildTimer.timer);
        auto scheduleRebuildSpots = [rebuildTimerGuard]() {
            if (rebuildTimerGuard) {
                startSingleShotTimerIfIdle(rebuildTimerGuard.data());
            }
        };
        // Use the per-widget timer as the connection context so removing the
        // pan also removes these model subscriptions.  MainWindow outlives
        // every pan, so using `this` would retain one inert QPointer callback
        // for every pan that had ever existed.
        connect(spots, &SpotModel::spotAdded,
                spotRebuildTimer.timer, scheduleRebuildSpots);
        connect(spots, &SpotModel::spotUpdated,
                spotRebuildTimer.timer, scheduleRebuildSpots);
        connect(spots, &SpotModel::spotRemoved,
                spotRebuildTimer.timer, scheduleRebuildSpots);
        connect(spots, &SpotModel::spotsCleared,
                spotRebuildTimer.timer, scheduleRebuildSpots);
        connect(spots, &SpotModel::spotsRefreshed,
                spotRebuildTimer.timer, scheduleRebuildSpots);
    }
    {
        auto& s = AppSettings::instance();
        sw->setShowSpots(s.value("IsSpotsEnabled", "True").toString() == "True");
        sw->setSpotFontSize(s.value("SpotFontSize", "16").toInt());
        sw->setSpotMaxLevels(s.value("SpotsMaxLevel", "3").toInt());
        sw->setSpotStartPct(s.value("SpotsStartingHeightPercentage", "50").toInt());
        sw->setSpotOverrideColors(s.value("IsSpotsOverrideColorsEnabled", "False").toString() == "True");
        sw->setSpotOverrideBg(s.value("IsSpotsOverrideBackgroundColorsEnabled", "True").toString() == "True");
        sw->setSpotColor(QColor(s.value("SpotsOverrideColor", "#FFFF00").toString()));
        sw->setSpotBgColor(QColor(s.value("SpotsOverrideBgColor", "#000000").toString()));
        sw->setSpotBgOpacity(s.value("SpotsBackgroundOpacity", 48).toInt());
        sw->setSpotShowLines(s.value("IsSpotsLinesEnabled", "True").toString() == "True");
    }

    // ── WSJT-X Rx/Tx frequency overlay (#4526) ──────────────────────────────
    // A pan created after WSJT-X is already reporting Status (e.g. a new
    // panadapter opened mid-session) gets today's marker state immediately,
    // rather than waiting for the next Status message before it appears.
    rebuildWsjtxMarkers();

    // ── S History Markers ─────────────────────────────────────────────────
    sw->setShowSHistory(m_sHistoryEnabled);
    sw->setShowSHistoryQrm(m_sHistoryQrmEnabled);
    sw->setSHistorySnapToStep(
        AppSettings::instance().value("SHistorySnapToStep", "False").toString() == "True");
    if (m_sHistoryEnabled || m_sHistoryQrmEnabled) {
        // Seed a 10-second warmup so QRM classification can establish a
        // baseline before any markers appear on the newly-wired pan.
        auto& ps = m_sHistoryPanState[applet->panId()];
        if (ps.suppressUntilMs == 0) {
            ps.suppressUntilMs = QDateTime::currentMSecsSinceEpoch() + 10000;
        }
        if (m_sHistoryData.contains(applet->panId()))
            rebuildSHistoryForPan(applet->panId());
    }

    // ── Per-pan display controls (client-side) ───────────────────────────
    connect(menu, &SpectrumOverlayMenu::fftFillAlphaChanged,
            sw, &SpectrumWidget::setFftFillAlpha,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::fftFillColorChanged,
            sw, &SpectrumWidget::setFftFillColor,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::fftLineColorChanged,
            sw, &SpectrumWidget::setFftLineColor,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::fftHeatMapChanged,
            sw, &SpectrumWidget::setFftHeatMap,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::showGridChanged,
            sw, &SpectrumWidget::setShowGrid,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::freqGridSpacingChanged,
            sw, &SpectrumWidget::setFreqGridSpacing,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::freqScaleFontPtChanged,
            sw, &SpectrumWidget::setFreqScaleFontPt,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::fftLineWidthChanged,
            sw, &SpectrumWidget::setFftLineWidth,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::fftSmoothingChanged,
            sw, &SpectrumWidget::setFftSmoothing,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::fftDecombHzChanged,
            sw, &SpectrumWidget::setFftDecombHz,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::noiseFloorPositionChanged,
            sw, &SpectrumWidget::setNoiseFloorPosition,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::noiseFloorEnableChanged,
            sw, &SpectrumWidget::setNoiseFloorEnable,
            Qt::UniqueConnection);
    connect(sw, &SpectrumWidget::noiseFloorPositionResolved,
            menu, &SpectrumOverlayMenu::syncNoiseFloorPosition,
            Qt::UniqueConnection);

    // ── Auto-squelch wiring ───────────────────────────────────────────────
    // RxApplet signals → per-pan spectrum widget
    connect(m_appletPanel->rxApplet(), &RxApplet::sqlAutoChanged,
            sw, [this](bool) { syncActiveSliceAutoSquelchToSpectrums(); });
    connect(m_appletPanel->rxApplet(), &RxApplet::squelchStateChanged,
            sw, [this](bool, int) {
        if (const SliceModel* slice = activeSlice(); slice && slice->externalReceiveReplacementActive()) {
            syncActiveSliceSquelchLineToSpectrums();
        }
    });
    // External receive uses a relative margin; absolute detectors route the
    // measured floor below through each slice's own scale and margin.
    connect(sw, &SpectrumWidget::autoSquelchLevelSuggested,
            this, [this, applet, sw](int) {
        const QString panId = applet ? applet->panId() : QString();
        if (!autoSquelchShouldRunOnSpectrum(panId, sw)) {
            return;
        }
        if (SliceModel* kiwiSlice =
                kiwiAssignedSliceForPan(m_radioModel, m_kiwiSdrManager, panId)) {
            const int margin = currentAutoSqlMarginDb();
            kiwiSlice->setSquelch(true, margin);
            sw->setKiwiSdrSquelchLine(true, margin, true);
            return;
        }

    });
    connect(sw, &SpectrumWidget::autoSquelchNoiseFloorChanged,
            this, [this, applet](float floor) {
        if (!applet || !kiwiSdrProfileForPan(applet->panId()).isEmpty()) { return; }
        DisplaySquelchRouting::applyFloor(m_radioModel.slices(), applet->panId(),
            m_radioModel, floor);
    });
    // Auto-squelch margin: now driven by the RX Applet's SQL slider when
    // SQL mode is Auto (instead of a separate slider in the Display
    // overlay).  The slider repurposes itself in Auto mode to set the
    // dB margin above the measured noise floor; manual mode is unchanged.
    connect(m_appletPanel->rxApplet(), &RxApplet::autoSqlMarginDbChanged,
            sw, &SpectrumWidget::setAutoSqlMarginDb);
    // Initialize from AppSettings for this pan's spectrum widget.
    {
        auto& s = AppSettings::instance();
        int margin = std::clamp(s.value("AutoSqlMarginDb", "10").toInt(), 5, 20);
        sw->setAutoSqlMarginDb(margin);
    }
    {
        const QString panId = applet ? applet->panId() : QString();
        sw->setAutoSquelchEnable(
            autoSquelchShouldRunOnSpectrum(panId, sw));
    }

    // Pop out / dock panadapter
    connect(sw, &SpectrumWidget::popOutRequested, this, [this, applet](bool popOut) {
        if (popOut) {
            m_panStack->floatPanadapter(applet->panId());
        } else {
            m_panStack->dockPanadapter(applet->panId());
        }
    });
    connect(applet, &PanadapterApplet::popOutClicked, this, [this, applet]() {
        m_panStack->floatPanadapter(applet->panId());
    });

    // ── DAX IQ pan routing from overlay menu ───────────────────────────
    // The overlay controls which pan feeds which IQ channel (routing only).
    // Stream create/destroy and rate are managed by the DIGI applet.
    connect(menu, &SpectrumOverlayMenu::daxIqChannelChanged,
            this, [this, applet](int channel) {
        auto* pan = m_radioModel.panadapter(applet->panId());
        if (!pan) return;
        m_radioModel.requestPanIqBinding(pan, channel);
    });

    // WFM software-demod toggle from the DAX panel. Acts on the menu's slice;
    // WFM is mode-independent (raw IQ from this pan's DAX stream). Mirrors the
    // VFO-flag toggle's deactivate guard: only the WFM slice may deactivate,
    // and not during the activation cooldown. (#3853)
    connect(menu, &SpectrumOverlayMenu::wfmToggleRequested,
            this, [this](bool on, int sliceId) {
        if (on) activateWFM(sliceId);
        else if (sliceId == m_wfmSliceId && !m_wfmCooldown) deactivateWFM();
    });

    // Sync DAX IQ combo from radio status + restore saved assignment (#1221)
    {
        auto* pan = m_radioModel.panadapter(applet->panId());
        if (pan) {
            connect(pan, &PanadapterModel::daxiqChannelChanged,
                    menu, &SpectrumOverlayMenu::syncDaxIqChannel,
                    Qt::UniqueConnection);
            menu->syncDaxIqChannel(pan->daxiqChannel());

            // DAX IQ channel restore deferred — the radio persists
            // daxiq_channel on the pan, so it arrives via status echo.
            // Overlay combo syncs automatically via daxiqChannelChanged.
        }
    }

    // ── Per-pan display controls → radio commands ────────────────────────
    // Each pan's overlay sends commands with its own panId/wfId, not the
    // global active pan. This ensures display settings work independently.
    connect(menu, &SpectrumOverlayMenu::fftAverageChanged,
            this, [this, applet, sw](int v) {
        // As for the rates below: this pan's own edit replaces a held value.
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::Average);
        sw->setFftAverage(v);
        if (m_radioModel.requestPanAverage(applet->panId(), v)) {
            scheduleClientFftAverageSave(sw->panIndex(), v, sw->fftWeightedAvg());
        }
    });
    connect(menu, &SpectrumOverlayMenu::fftFpsChanged,
            this, [this, applet](int v) {
        // This pan, or every open pan while the link is on (#6799). The other
        // pans' sliders update with their signals blocked, so each operator
        // move is one request per pan and never fans out again.
        for (auto* target : displayRateTargets(applet)) {
            auto* tsw = target->spectrumWidget();
            if (!tsw) {
                continue;
            }
            // A linked pan changing band takes the move when the change
            // settles; this pan's own move replaces anything held for it.
            if (target == applet) {
                m_radioModel.supersedeHeldPanDisplayWrite(target->panId(), PanDisplayField::FrameRate);
            } else if (m_radioModel.holdPanDisplayWrite(target->panId(), PanDisplayField::FrameRate, v)) {
                continue;
            }
            tsw->setFftFps(v);  // always update restore target for when throttle lifts
            // The operator's value, saved before the throttle test: the adaptive
            // cap is transient and must not decide what is remembered.
            scheduleClientFftFpsSave(tsw->panIndex(), v);
            if (m_adaptiveThrottleActive) {
                continue;
            }
            // Through the model, not a raw sendCommand: on a backend that streams
            // raw spectra this is the engine's own shaping target, and the Flex wire
            // text it used to send reached nothing there — the slider moved the
            // widget's render cap while frames kept arriving at the IQ sample rate.
            m_radioModel.requestPanDisplayRates(target->panId(), v, /*wfMs=*/0);
        }
    });
    connect(menu, &SpectrumOverlayMenu::linkPanDisplayRatesChanged,
            this, &MainWindow::setLinkPanDisplayRates, Qt::UniqueConnection);
    menu->syncLinkPanDisplayRates(m_linkPanDisplayRates);
    connect(menu, &SpectrumOverlayMenu::fftWeightedAverageChanged,
            this, [this, applet, sw](bool on) {
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::WeightedAverage);
        sw->setFftWeightedAvg(on);
        if (!m_radioModel.requestLocalPanWeightedAverage(applet->panId(), on)) {
            m_radioModel.requestPanDisplay(m_radioModel.panadapter(applet->panId()),
                {PanDisplayField::WeightedAverage, on});
        } else {
            scheduleClientFftAverageSave(sw->panIndex(), sw->fftAverage(), on);
        }
    });
    connect(menu, &SpectrumOverlayMenu::wfColorSchemeChanged,
            sw, &SpectrumWidget::setWfColorScheme,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::spectrumRenderModeChanged,
            sw, &SpectrumWidget::setSpectrumRenderMode,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::dssFloorDepthChanged,
            sw, &SpectrumWidget::setDssFloorDepth,
            Qt::UniqueConnection);
    connect(sw, &SpectrumWidget::dssFloorDepthResolved,
            menu, &SpectrumOverlayMenu::syncDssFloorDepth,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::dssGainChanged,
            sw, &SpectrumWidget::setDssGain,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::dssRowSpanChanged,
            sw, &SpectrumWidget::setDssRowSpan,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::dssTiltChanged,
            sw, &SpectrumWidget::setDssTilt,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::dssHistoryChanged,
            sw, &SpectrumWidget::setDssHistory,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::wfColorGainChanged,
            this, [this, applet, sw](int v) {
        if (kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::WaterfallColorGain);
        sw->setWfColorGain(v);
        m_radioModel.setWaterfallColorGainFor(applet->panId(), v, sw->wfAutoBlack());
    });
    connect(menu, &SpectrumOverlayMenu::wfBlackLevelChanged,
            this, [this, applet, sw](int v) {
        if (kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::WaterfallBlackLevel);
        sw->setWfBlackLevel(v);
        m_radioModel.setWaterfallBlackLevelFor(applet->panId(), v);
    });
    connect(menu, &SpectrumOverlayMenu::wfAutoBlackChanged,
            this, [this, applet, sw](bool on) {
        if (kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        sw->setWfAutoBlack(on);
        // Keep the radio's auto_black flag in sync at runtime; it only reaches
        // 1 when auto-black is on AND the radio-side source is selected.
        m_radioModel.setWaterfallAutoBlack(on);
    });
    connect(menu, &SpectrumOverlayMenu::wfAutoBlackOffsetChanged,
            this, [this, applet, sw](int offset) {
        if (kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        sw->setWfAutoBlackOffset(offset);
    });
    connect(menu, &SpectrumOverlayMenu::wfAutoBlackSourceChanged,
            this, [this, applet, sw](bool radioSide) {
        if (kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        sw->setWfAutoBlackRadioSide(radioSide);
        // Radio-side → tell the radio to compute its per-tile auto-black level;
        // client-side → stop it (auto_black=0) and use our own estimate.
        m_radioModel.setWaterfallAutoBlackSource(radioSide);
    });
    // `rate` is the 1..100 control value, low slow / high fast — NOT the
    // milliseconds its Flex wire name (`line_duration`) suggests. See
    // core/WaterfallRate.h; reading it as ms is what inverted the slider on the
    // Hermes-Lite 2 (#4606).
    const auto applyWaterfallLineDuration = [this, applet, sw](int rate) {
        const int clampedRate = std::clamp(rate,
                                           AetherSDR::WaterfallRate::kMin,
                                           AetherSDR::WaterfallRate::kMax);
        const QString profileId = kiwiSdrProfileForPan(applet->panId());
        if (!profileId.isEmpty() && kiwiSdrPanDisplaysKiwi(applet->panId())) {
            const KiwiSdrAntennaProfile profile =
                m_kiwiSdrManager ? m_kiwiSdrManager->profile(profileId)
                                 : KiwiSdrAntennaProfile{};
            if (m_kiwiSdrManager && profile.waterfallRate == 0) {
                for (SliceModel* slice : m_radioModel.slices()) {
                    if (!slice || slice->panId() != applet->panId()
                        || m_kiwiSdrManager->assignedProfileForSlice(slice->sliceId())
                            != profileId) {
                        continue;
                    }
                    m_kiwiSdrManager->updateWaterfallView(
                        slice->sliceId(), applet->panId(), sw->centerMhz(),
                        sw->bandwidthMhz(), clampedRate);
                    break;
                }
            }
            return;
        }
        // This pan, or every open pan while the link is on (#6799); the slider
        // and the time-scale drag are both the operator's move. A pan showing a
        // Kiwi waterfall is skipped: its rate drives the Kiwi profile, not the
        // radio.
        for (auto* target : displayRateTargets(applet)) {
            auto* tsw = target->spectrumWidget();
            if (!tsw || (target != applet && kiwiSdrPanDisplaysKiwi(target->panId()))) {
                continue;
            }
            if (target == applet) {
                m_radioModel.supersedeHeldPanDisplayWrite(target->panId(), PanDisplayField::WaterfallRate);
            } else if (m_radioModel.holdPanDisplayWrite(target->panId(), PanDisplayField::WaterfallRate,
                                                        clampedRate)) {
                continue;
            }
            tsw->setWfLineDuration(clampedRate);
            scheduleClientWaterfallRateSave(tsw->panIndex(), clampedRate);
            // While the adaptive throttle caps the pans, the widget value is the
            // restore target and the cap stays on the wire, as for FFT FPS.
            if (m_adaptiveThrottleActive) {
                continue;
            }
            // Same reason as the FPS slider above: on a raw-spectrum backend this
            // is the engine's waterfall shaping target, not a radio setting.
            m_radioModel.requestPanDisplayRates(target->panId(), /*fps=*/0, clampedRate);
        }
    };
    connect(menu, &SpectrumOverlayMenu::wfLineDurationChanged,
            this, applyWaterfallLineDuration);
    connect(sw, &SpectrumWidget::waterfallLineDurationChangeRequested,
            this, applyWaterfallLineDuration);
    connect(menu, &SpectrumOverlayMenu::kiwiWaterfallMaxChanged,
            this, [this, applet, sw](int maxDbm) {
        if (!m_kiwiSdrManager) {
            return;
        }
        const QString profileId = kiwiSdrProfileForPan(applet->panId());
        if (profileId.isEmpty() || !kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        const KiwiSdrAntennaProfile profile =
            m_kiwiSdrManager->profile(profileId);
        const KiwiSdrWaterfallDisplayRange displayRange =
            m_kiwiSdrManager->waterfallDisplayRange(profileId);
        const int currentMin = displayRange.valid
            ? static_cast<int>(std::lround(displayRange.minDbm))
            : profile.waterfallMinDbm;
        const int clampedMax = std::max(maxDbm, currentMin + 1);
        m_kiwiSdrManager->setProfileWaterfallDisplayRange(
            profileId, currentMin, clampedMax,
            false, profile.waterfallRate);
        sw->setKiwiSdrWaterfallDisplayRange(currentMin,
                                            clampedMax,
                                            false);
        syncKiwiSdrPanadapterUiState(applet->panId());
    });
    connect(menu, &SpectrumOverlayMenu::kiwiWaterfallMinChanged,
            this, [this, applet, sw](int minDbm) {
        if (!m_kiwiSdrManager) {
            return;
        }
        const QString profileId = kiwiSdrProfileForPan(applet->panId());
        if (profileId.isEmpty() || !kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        const KiwiSdrAntennaProfile profile =
            m_kiwiSdrManager->profile(profileId);
        const KiwiSdrWaterfallDisplayRange displayRange =
            m_kiwiSdrManager->waterfallDisplayRange(profileId);
        const int currentMax = displayRange.valid
            ? static_cast<int>(std::lround(displayRange.maxDbm))
            : profile.waterfallMaxDbm;
        const int clampedMin = std::min(minDbm, currentMax - 1);
        m_kiwiSdrManager->setProfileWaterfallDisplayRange(
            profileId, clampedMin, currentMax,
            false, profile.waterfallRate);
        sw->setKiwiSdrWaterfallDisplayRange(clampedMin,
                                            currentMax,
                                            false);
        syncKiwiSdrPanadapterUiState(applet->panId());
    });
    connect(menu, &SpectrumOverlayMenu::kiwiWaterfallAutoRequested,
            this, [this, applet]() {
        if (!m_kiwiSdrManager) {
            return;
        }
        const QString profileId = kiwiSdrProfileForPan(applet->panId());
        if (profileId.isEmpty()
            || !kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        const KiwiSdrAntennaProfile profile =
            m_kiwiSdrManager->profile(profileId);
        m_kiwiSdrManager->setProfileWaterfallDisplayRange(
            profileId, profile.waterfallMinDbm, profile.waterfallMaxDbm,
            true, profile.waterfallRate);
        m_kiwiSdrManager->requestProfileWaterfallAutoScale(profileId);
        syncKiwiSdrPanadapterUiState(applet->panId());
    });
    connect(menu, &SpectrumOverlayMenu::kiwiWaterfallRateChanged,
            this, [this, applet](int rate) {
        if (!m_kiwiSdrManager) {
            return;
        }
        const QString profileId = kiwiSdrProfileForPan(applet->panId());
        if (profileId.isEmpty() || !kiwiSdrPanDisplaysKiwi(applet->panId())) {
            return;
        }
        const KiwiSdrAntennaProfile profile =
            m_kiwiSdrManager->profile(profileId);
        m_kiwiSdrManager->setProfileWaterfallDisplayRange(
            profileId, profile.waterfallMinDbm, profile.waterfallMaxDbm,
            profile.waterfallAutoScale, rate);
        syncKiwiSdrPanadapterUiState(applet->panId());
    });
    // NB Waterfall Blanker (#277)
    connect(menu, &SpectrumOverlayMenu::wfBlankerEnabledChanged,
            sw, &SpectrumWidget::setWfBlankerEnabled,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::wfBlankerThresholdChanged,
            sw, &SpectrumWidget::setWfBlankerThreshold,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::wfScrollbackEnabledChanged,
            sw, &SpectrumWidget::setWfScrollbackEnabled,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::wfScrollbackMinutesChanged,
            sw, &SpectrumWidget::setWfScrollbackMinutes,
            Qt::UniqueConnection);
    connect(menu, &SpectrumOverlayMenu::backgroundImageRequested,
            sw, [sw] {
        const QPointer<SpectrumWidget> spectrum(sw);
        const QString path = getBackgroundImagePath(sw->window(), "Choose Background Image");
        if (!spectrum || path.isEmpty()) {
            return;
        }
        sw->setBackgroundImage(path);
        auto& s = AppSettings::instance();
        s.setValue(sw->settingsKey("BackgroundImage"), path);
        s.save();
    });
    connect(menu, &SpectrumOverlayMenu::backgroundImageCleared,
            this, [sw] {
        const QString defaultBg = QString::fromLatin1(SpectrumWidget::kDefaultBackground);
        sw->setBackgroundImage(defaultBg);
        auto& s = AppSettings::instance();
        s.setValue(sw->settingsKey("BackgroundImage"), defaultBg);
        s.save();
    });
    connect(menu, &SpectrumOverlayMenu::silkWaveBackgroundRequested,
            this, [sw] {
        // An operator's pick, so it stays through theme changes.
        const QString path = QStringLiteral(":/bg-silk-wave.jpg");
        sw->setBackgroundImage(path);
        auto& s = AppSettings::instance();
        s.setValue(sw->settingsKey("BackgroundImage"), path);
        s.save();
    });
    // Right-click "Clear": turn the background off entirely (no image, just the
    // fill colour) and persist as "none" so it stays off across restarts.
    connect(menu, &SpectrumOverlayMenu::backgroundImageDisabled,
            this, [sw] {
        sw->setBackgroundImage(QString());
        auto& s = AppSettings::instance();
        s.setValue(sw->settingsKey("BackgroundImage"), "none");
        s.save();
    });
    connect(menu, &SpectrumOverlayMenu::backgroundOpacityChanged,
            this, [sw](int pct) {
        sw->setBackgroundOpacity(pct);
        auto& s = AppSettings::instance();
        s.setValue(sw->settingsKey("BackgroundOpacity"), QString::number(pct));
        s.save();
    });
    connect(menu, &SpectrumOverlayMenu::backgroundFillColorChanged,
            this, [sw, menu](const QColor& c) {
        sw->setBackgroundFillColor(c);
        // Update the swatch button so it reflects the chosen colour without
        // waiting for the next syncExtraDisplaySettings round.
        menu->syncExtraDisplaySettings(sw->wfBlankerEnabled(),
            sw->wfBlankerThreshold(), sw->backgroundOpacity(),
            sw->freqGridSpacing(), c, sw->freqScaleFontPt(), sw->fftSmoothing(),
            sw->fftDecombHz());
    });
    connect(menu, &SpectrumOverlayMenu::displaySettingsReset,
            this, [this, applet, sw, menu] {
        // Apply all SpectrumWidget defaults
        sw->setFftAverage(0);
        sw->setFftFps(25);
        sw->setFftFillAlpha(0.70f);
        sw->setFftFillColor(QColor(0x00, 0xe5, 0xff));
        sw->setFftLineColor(QColor(0x00, 0xe5, 0xff));
        sw->setFftLineWidth(1.0f);
        sw->setFftSmoothing(0);
        sw->setFftDecombHz(0);
        sw->setFftWeightedAvg(false);
        sw->setFftHeatMap(true);
        sw->setWfColorScheme(0);
        sw->setWfColorGain(50);
        sw->setWfBlackLevel(15);
        sw->setWfAutoBlack(true);
        sw->setWfAutoBlackOffset(50);
        sw->setWfAutoBlackRadioSide(false);
        sw->setWfLineDuration(100);
        scheduleClientWaterfallRateSave(sw->panIndex(), 100);
        scheduleClientFftFpsSave(sw->panIndex(), 25);
        // The reset replaces every value held for this pan, sent or not.
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::FrameRate);
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::WaterfallRate);
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::Average);
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::WeightedAverage);
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::WaterfallColorGain);
        m_radioModel.supersedeHeldPanDisplayWrite(applet->panId(), PanDisplayField::WaterfallBlackLevel);
        sw->setWfBlankerEnabled(false);
        sw->setWfBlankerThreshold(1.15f);
        sw->setWfBlankerMode(0);
        sw->setWfScrollbackMinutes(WaterfallScrollback::kDefaultMinutes);
        sw->setWfScrollbackEnabled(true);
        sw->setShowCursorFreq(false);
        // The panel below is synced with showGrid=true, so the widget must be
        // told too: setShowGrid() updates the live grid and persists the key.
        sw->setShowGrid(true);
        const QString defaultBg = QString::fromLatin1(SpectrumWidget::kDefaultBackground);
        sw->setBackgroundImage(defaultBg);
        sw->setBackgroundOpacity(80);
        sw->setBackgroundFillColor(QColor(0x0a, 0x0a, 0x14));
        sw->setNoiseFloorEnable(false);
        sw->setNoiseFloorPosition(75);
        sw->setFreqGridSpacing(0);  // Auto (#1390)
        sw->setFreqScaleFontPt(8);  // default scale text size (#3501)

        // Radio commands for radio-authoritative display settings.
        // fps and line_duration are suppressed while adaptive throttle is active
        // so the reset doesn't fight the congestion-aware cap. The SpectrumWidget
        // values above (sw->setFftFps / sw->setWfLineDuration) are already updated,
        // so they become the new restore targets when the throttle lifts.
        if (m_radioModel.requestPanAverage(applet->panId(), 0)) {
            scheduleClientFftAverageSave(sw->panIndex(), 0, false);
        }
        if (!m_radioModel.requestLocalPanWeightedAverage(applet->panId(), false)) {
            m_radioModel.requestPanDisplay(m_radioModel.panadapter(applet->panId()),
                {PanDisplayField::WeightedAverage, false});
        }
        // fps + line_duration go through the dispatcher rather than as Flex wire
        // text: on a backend that shapes its own display rate the reset updated
        // the widget only, leaving the backend cap and the pan's stored line
        // duration on the OLD values — so "reset display defaults" visibly did
        // not reset the rate. (#4470)
        if (!m_adaptiveThrottleActive)
            m_radioModel.requestPanDisplayRates(applet->panId(), 25, 100);
        m_radioModel.setWaterfallColorGainFor(applet->panId(), 50, sw->wfAutoBlack());
        m_radioModel.setWaterfallBlackLevelFor(applet->panId(), 15);

        // Persist all defaults to AppSettings
        auto& s = AppSettings::instance();
        s.setValue(sw->settingsKey("DisplayFftFillAlpha"),        "0.70");
        s.setValue(sw->settingsKey("DisplayFftFillColor"),        "#00e5ff");
        s.setValue(sw->settingsKey("DisplayFftLineColor"),        "#00e5ff");
        s.setValue(sw->settingsKey("DisplayFftLineWidth"),        "1.0");
        s.setValue(sw->settingsKey("DisplayFftHeatMap"),          "True");
        s.setValue(sw->settingsKey("DisplayWfColorScheme"),       "0");
        s.setValue(sw->settingsKey("DisplayWfColorGain"),         "50");
        s.setValue(sw->settingsKey("DisplayWfBlackLevel"),        "15");
        s.setValue(sw->settingsKey("DisplayWfAutoBlack"),         "True");
        s.setValue(sw->settingsKey("DisplayWfAutoBlackRadioSide"), "False");
        s.setValue(sw->settingsKey("WaterfallBlankingEnabled"),   "False");
        s.setValue(sw->settingsKey("WaterfallBlankingThreshold"), "1.15");
        s.setValue(sw->settingsKey("WaterfallBlankingMode"),      "0");
        s.setValue(sw->settingsKey("CursorFreqLabel"),            "False");
        s.setValue(sw->settingsKey("BackgroundImage"),            defaultBg);
        s.setValue(sw->settingsKey("BackgroundOpacity"),          "80");
        s.setValue(sw->settingsKey("BackgroundFillColor"),        "#0a0a14");
        s.setValue(sw->settingsKey("DisplayFreqGridSpacing"),     "0");
        s.setValue(sw->settingsKey("DisplayNoiseFloorEnable"),    "False");
        s.setValue(sw->settingsKey("DisplayNoiseFloorPosition"),  "75");
        s.setValue(sw->settingsKey("DisplaySourceTraceSettings"),
                   QStringLiteral(
                       "{\"flex\":{\"dssFloorDepth\":6,\"noiseFloorPosition\":75},"
                       "\"kiwi\":{\"dssFloorDepth\":6,\"noiseFloorPosition\":75},"
                       "\"version\":1}"));
        s.setValue(sw->settingsKey("DisplaySpectrumRenderMode"),  "0");
        s.setValue(sw->settingsKey("Display3DFloorDepth"),        "6");
        s.save();

        // Apply the render-mode + 3D-floor reset to the widget too (the keys
        // above only update settings, not the live SpectrumWidget).
        sw->setSpectrumRenderMode(0);
        sw->setDssFloorDepth(6);
        // Writes the whole 3D object once, and unconditionally — the setters
        // early-return when a value already matches, which would otherwise
        // leave a stale object behind on a partial reset.
        sw->resetDisplay3DSettings();

        // Sync all Display panel UI controls (incl. the 2D/3D combo + 3D Floor).
        // The line width argument is in pixels and must equal the 1.0f applied
        // to the widget above, or the slider and label read a width the trace
        // is not drawn at.
        menu->syncDisplaySettings(0, 25, 70, false, QColor(0x00, 0xe5, 0xff),
                                  50, 15, true, 50, 100, 75, false, true, 0,
                                  true, 1.0f, false, 0, 6, 70,
                                  QColor(0x00, 0xe5, 0xff), 100);
        menu->syncExtraDisplaySettings(false, 1.15f, 80, 0,
                                       QColor(0x0a, 0x0a, 0x14), 8, 0, 0);
        menu->syncWaterfallScrollback(sw->wfScrollbackEnabled(),
                                      sw->wfScrollbackMinutes());
    });
    connect(menu, &SpectrumOverlayMenu::displaySettingsCloneRequested,
            this, [this, applet, sw] {
        const DisplayClone clone = cloneDisplaySettingsToAllPans(applet);

        // Feedback on the source pan: the operator is looking at THIS panel, and
        // with a single pan open (or every other pan floated off-screen) a silent
        // button is indistinguishable from a broken one.
        PanadapterOverlayMessage message;
        message.id = QStringLiteral("display.clone-to-all-pans");
        message.timeoutMs = 4000;
        message.dismissible = true;
        if (clone.cloned > 0) {
            message.title = tr("Display settings cloned");
            message.detail = tr("Applied to %n other panadapter(s).", nullptr, clone.cloned);
            if (clone.held > 0) {
                message.detail += QLatin1Char(' ')
                    + tr("Radio display values wait on %n panadapter(s) until the band change "
                         "finishes.", nullptr, clone.held);
            }
            message.tone = PanadapterOverlayMessageTone::Info;
        } else {
            message.title = tr("Nothing to clone");
            message.detail = tr("This is the only open panadapter.");
            message.tone = PanadapterOverlayMessageTone::Warning;
        }
        sw->upsertOverlayMessage(std::move(message));
    });

    auto resolveClickedPanId = [this, sw]() -> QString {
        for (auto* panApplet : m_panStack->allApplets()) {
            if (panApplet->spectrumWidget() == sw)
                return panApplet->panId();
        }
        return {};
    };

    auto resolveSpectrumTuneTarget = [this, resolveClickedPanId]() -> SliceModel* {
        const QString panId = resolveClickedPanId();

        // Pan not in stack — legacy fallback to the active slice.
        if (panId.isEmpty())
            return activeSlice();

        if (auto* current = activeSlice(); current && current->panId() == panId)
            return current;

        for (auto* candidate : m_radioModel.slices()) {
            if (candidate->panId() == panId)
                return candidate;
        }

        // Empty pan (user closed the last slice with ✕ — the pan stays open
        // by design). Do NOT fall back to activeSlice(): that slice lives on
        // a *different* pan and would get dragged onto this band. Let the
        // caller decide (click → spawn slice; scroll → no-op). Fixes #3086.
        return nullptr;
    };

    // ── Click-to-tune ────────────────────────────────────────────────────
    // Same-pan and cross-pan tune requests both resolve a target slice first,
    // then run through the shared absolute/incremental tuning policy.
    connect(sw, &SpectrumWidget::frequencyClicked,
            this, [this, resolveSpectrumTuneTarget, resolveClickedPanId](double mhz) {
        if (auto* target = resolveSpectrumTuneTarget()) {
            queueActiveSliceForSpectrumTarget(target->sliceId());
            applyTuneRequest(target, mhz, TuneIntent::AbsoluteJump, "spectrum-click");
            return;
        }
        // Empty pan → spawn a new slice on it at the clicked frequency,
        // matching SmartSDR. addSliceOnPan honors the radio's max-slices
        // limit via sliceCreateFailed. Fixes #3086.
        const QString panId = resolveClickedPanId();
        if (m_bandRecallSelection.allowsClickToCreate(panId, QDateTime::currentMSecsSinceEpoch())) {
            m_radioModel.addSliceOnPan(panId, mhz);
        }
    });
    connect(sw, &SpectrumWidget::kiwiSpotClicked,
            this, [this, resolveSpectrumTuneTarget, resolveClickedPanId](double mhz, const QString& mode, int loHz, int hiHz) {
        SliceModel* target = resolveSpectrumTuneTarget();
        if (!target) {
            // Empty pan → spawn a slice on it at the spot frequency, matching
            // the frequencyClicked path. Do NOT fall back to activeSlice():
            // that slice lives on a different pan (#3086). slice create is
            // async, so the mode/filter below cannot target the new slice.
            const QString panId = resolveClickedPanId();
            if (m_bandRecallSelection.allowsClickToCreate(panId, QDateTime::currentMSecsSinceEpoch())) {
                m_radioModel.addSliceOnPan(panId, mhz);
            }
            return;
        }
        queueActiveSliceForSpectrumTarget(target->sliceId());
        applyTuneRequest(target, mhz, TuneIntent::AbsoluteJump, "kiwi-spot-click");

        const bool autoSwitchMode =
            AppSettings::instance().value("SpotAutoSwitchMode", "True").toString() == "True";
        if (autoSwitchMode) {
            const QString mappedMode = BandPlanManager::normalizeSpotMode(mode);
            if (!mappedMode.isEmpty()) {
                target->setMode(mappedMode);
            }
        }

        if (loHz != 0 || hiHz != 0) {
            target->setFilterWidth(loHz, hiHz);
        }
    });
    connect(sw, &SpectrumWidget::incrementalTuneRequested,
            this, [this, resolveSpectrumTuneTarget](double mhz) {
        if (auto* target = resolveSpectrumTuneTarget()) {
            queueActiveSliceForSpectrumTarget(target->sliceId());
            applyTuneRequest(target, mhz, TuneIntent::IncrementalTune, "spectrum-incremental");
        }
        // Empty pan + wheel scroll → no-op. A stray scroll gesture shouldn't
        // conjure a slice; click is the explicit "create here" affordance.
    });

    // ── WSJT-X overlay mid-session listener start (#4526) ────────────────────
    // The auto-start block in onConnectionStateChanged only runs at radio-
    // connect time. If the operator enables the overlay after connecting,
    // nothing would start the listener until the next reconnect. This signal
    // fires from setShowWsjtxFreq(true) so we can close that gap.
    connect(sw, &SpectrumWidget::wsjtxListenerNeeded,
            this, [this] {
        if (!m_radioModel.isConnected() || m_wsjtxClient->isListening())
            return;
        auto& s = AppSettings::instance();
        const QString addr = s.value("WsjtxAddress", "224.0.0.1").toString();
        const quint16 port = static_cast<quint16>(s.value("WsjtxPort", 2237).toInt());
        QMetaObject::invokeMethod(m_wsjtxClient, [=, this] {
            m_wsjtxClient->startListening(addr, port);
        });
    });

    // ── Per-pan spot marker visibility persistence (#5711) ───────────────────
    connect(sw, &SpectrumWidget::spotMarkersOnPanChanged,
            this, [this, sw](bool on) {
        scheduleClientSpotMarkersOnPanSave(sw->panIndex(), on);
    });

    // ── Edge auto-pan step during slice drag (user-reported) ─────────────────
    // Pan the view AND tune the slice in one shot, deliberately bypassing the
    // pan-follow/reveal path: the SpectrumWidget already computed the explicit
    // center, so re-running reveal here would fight the velocity controller.
    // The slice tune uses setFrequency (autopan=0), so the radio doesn't
    // recenter either.
    connect(sw, &SpectrumWidget::edgePanTuneRequested,
            this, [this, resolveSpectrumTuneTarget](double centerMhz, double sliceFreqMhz) {
        auto* target = resolveSpectrumTuneTarget();
        if (!target) {
            return;
        }
        // Honour the same lock / SWR-sweep guards as applyTuneRequest: bypassing
        // it (to avoid pan-follow) must not also drop the lock affordance or
        // retune mid-sweep. A blocked tune pans nothing either, matching the
        // pre-existing locked-slice drag behaviour.
        if (tuneBlockedByGuards(target)) {
            return;
        }
        if (auto* pan = m_radioModel.panadapter(target->panId())) {
            // A kiwi-display pan has no radio-side span to catch up: its radio
            // geometry is frozen (#3825/#4081) and the widget already advanced
            // its own view for this drag tick. Writing the center through
            // anyway would pair it with the model's frozen bandwidth and snap
            // the zoom back to the kiwi-assignment span — see PanRecenterPolicy.
            const PanRecenterPolicy::Write panWrite =
                PanRecenterPolicy::recenterWrite(
                    kiwiSdrPanDisplaysKiwi(pan->panId()),
                    /*widgetOwnsViewDuringGesture=*/true);
            // A locked view never edge-pans; the widget already stops at the
            // edge, this keeps a stale center from reaching the radio.
            if (panWrite == PanRecenterPolicy::Write::RadioAndModel
                && !panViewLocked(pan->panId())) {
                // Effective (pending-else-model) geometry, so a deferred write
                // in flight dedupes instead of re-issuing per drag tick (#4142).
                centerMhz = std::max(
                    centerMhz,
                    m_radioModel.effectivePanBandwidthMhz(pan->panId()) / 2.0);
                // In-window drag moves pass the unchanged center purely to tune
                // without reveal — only emit the pan command when it moves.
                if (!qFuzzyCompare(centerMhz,
                                   m_radioModel.effectivePanCenterMhz(pan->panId()))) {
                    // Deferred rather than dropped during a profile load
                    // (#4142). The SpectrumWidget owns its own view during an
                    // edge-pan drag, so the gesture still tracks the cursor;
                    // the radio catches up when the deferred center flushes.
                    //
                    // DRAG: the gesture this whole block exists for. On a
                    // slaved-scope backend it is the one centre write that is
                    // MEANT to move the radio — see
                    // RadioModel::requestPanCenter().
                    m_radioModel.requestPanCenter(
                        pan->panId(), centerMhz, -1.0,
                        IRadioBackend::PanCenterIntent::Drag);
                }
            }
        }
        queueActiveSliceForSpectrumTarget(target->sliceId());
        m_sliceDragTargetSliceId = target->sliceId();
        m_sliceDragTargetMhz = sliceFreqMhz;
        m_sliceDragEchoHoldUntilMs = 0;
        pushSliceFrequencyToOverlays(target, sliceFreqMhz);
        target->setFrequency(sliceFreqMhz);
    });
    // Center Lock stands down for the whole duration of a slice drag so it
    // doesn't fight the drag (in-window tune or edge auto-pan) with per-tick
    // recenters; on release it recenters once so the locked pan re-asserts.
    connect(sw, &SpectrumWidget::sliceDragCancelled, this, [this]() {
        m_sliceDragInProgress = false;
        m_sliceDragTargetSliceId = -1;
        m_sliceDragTargetMhz = 0.0;
        m_sliceDragEchoHoldUntilMs = 0;
    });
    connect(sw, &SpectrumWidget::sliceDragActiveChanged, this, [this](bool active) {
        m_sliceDragInProgress = active;
        if (active) {
            m_sliceDragTargetSliceId = -1;
            m_sliceDragTargetMhz = 0.0;
            m_sliceDragEchoHoldUntilMs = 0;
            // A drag supersedes any in-flight wheel/MIDI tune: a live tune
            // hold would override the drag's overlay pushes with the stale
            // wheel target and recenter to it on release (#3854 review).
            m_centerLockTuneHoldBySlice.clear();
            return;
        }
        if (!active) {
            if (m_sliceDragTargetSliceId >= 0 && m_sliceDragTargetMhz > 0.0) {
                if (SliceModel* target = m_radioModel.slice(m_sliceDragTargetSliceId)) {
                    pushSliceFrequencyToOverlays(target, m_sliceDragTargetMhz);
                    target->setFrequency(m_sliceDragTargetMhz);
                }
                m_sliceDragEchoHoldUntilMs = QDateTime::currentMSecsSinceEpoch() + 350;
            }
            recenterCenterLocks();
            // A leave-kiwi reconcile that deferred behind this drag can run now.
            retryAllDeferredKiwiLeaveReconcile();
        }
    });

    connect(sw, &SpectrumWidget::centerLockRequested,
            this, [this, applet](int sliceId, bool locked) {
        if (!applet)
            return;

        const QString panId = applet->panId();
        if (panId.isEmpty())
            return;

        if (!locked) {
            setCenterLockForPan(panId, sliceId, false);
            return;
        }

        SliceModel* slice = m_radioModel.slice(sliceId);
        if (!slice || slice->panId() != panId)
            return;

        setCenterLockForPan(panId, sliceId, true);
    });
    connect(sw, &SpectrumWidget::sliceLinkRequested,
            this, [this](int aSliceId, int bSliceId, bool on) {
        if (on) {
            engageSliceLink(aSliceId, bSliceId);
        } else if (sliceLinkPeerOf(aSliceId) == bSliceId) {
            dissolveSliceLink(aSliceId, bSliceId, "menu request");
        }
    });
    connect(sw, &SpectrumWidget::viewLockToggled,
            this, [this, applet](bool locked) {
        if (applet) {
            setViewLockForPan(applet->panId(), locked);
        }
    });
    restoreCenterLockForPan(applet->panId());
    sw->setCenterLockSliceId(centerLockSliceForPan(applet->panId()));
    restoreViewLockForPan(applet->panId());
    refreshSliceLinkUi();

    // ── Spot trigger — notify the radio/TCI clients when a spot label is clicked (#341)
    connect(sw, &SpectrumWidget::spotTriggered, this, [this, applet](int spotIndex) {
        const auto& spots = m_radioModel.spotModel().spots();
        auto it = spots.find(spotIndex);
        if (it == spots.end()) return;

        if (it->source == "Memory") {
            int memoryIndex = memoryIndexFromSpotId(spotIndex);
            if (memoryIndex >= 0)
                activateMemorySpot(memoryIndex, applet->panId());
            return;
        }

        auto* s = preferredMemorySlice(applet->panId());
        const bool tciSpot = it->source.compare(QStringLiteral("TCI"), Qt::CaseInsensitive) == 0;
        // Asymmetric gating on purpose (#3145, #3152). TCI: suppress whenever a
        // local tune would be blocked (no slice, locked, SWR sweep) so Log4OM
        // matches local state. Radio: `spot trigger` lets firmware apply its own
        // lock/SWR/passive checks; only passive-local spots are suppressed.
        if (tciSpot) {
            if (tciServer() && s && !s->isLocked() && !m_swrSweep.running)
                tciServer()->notifySpotClicked(spotIndex, s);
        } else if (!isPassiveLocalSpotId(spotIndex)) {
            SpotRequest request;
            request.action = SpotAction::Trigger;
            request.index = spotIndex;
            m_radioModel.requestSpot(request, m_radioModel.panadapter(applet->panId()));
        }

        // Auto-switch mode from spot metadata (#424). Default flipped to True
        // in #1846 since spots now ship with trigger_action=none — the radio
        // no longer changes mode on click, so auto-mode is the only path.
        if (AppSettings::instance().value("SpotAutoSwitchMode", "True").toString() != "True")
            return;
        if (!s) return;

        // FreeDV spots imply RADE: select RAD2 rather than landing on a plain
        // digital mode. Where RAD2 is not offered, fall through to the regular
        // mode-set. (#1846)
#ifdef AETHER_ENABLE_RADE_V2
        if (it->source == "FreeDV" && selectRad2(s)) {
            return;
        }
#endif
        const QString radioMode = SpotModeResolver::resolveSpotRadioMode(
            it->mode, it->comment, it->rxFreqMhz);
        if (!radioMode.isEmpty() && radioMode != s->mode())
            s->setMode(radioMode);
    });

    // ── Manual spot add/remove (#36)
    connect(sw, &SpectrumWidget::spotAddRequested, this,
            [this](double freqMhz, const QString& callsign, const QString& comment,
                   int lifetimeSec, bool forwardToCluster) {
        auto& as = AppSettings::instance();
        // Seed dedup so a cluster echo of our own DX command (when
        // forwardToCluster is on) is suppressed by isDuplicateSpot. (#2658)
        m_spotDedup[callsign] = { freqMhz, QDateTime::currentMSecsSinceEpoch() };
        QString freq = QString::number(freqMhz, 'f', 6);
        QString myCall = as.value("DxClusterCallsign").toString();
        if (myCall.isEmpty()) myCall = "AetherSDR";
        QString spotColor = as.value("ManualSpotColor", "#00FF00").toString();
        if (spotColor.length() == 7) spotColor = "#FF" + spotColor.mid(1);
        if (SpotCommandPolicy::shouldSendSpotAddCommands(
                m_radioModel.backendCapabilities().alwaysUseClientSideSpots)) {
            m_radioModel.requestSpot({SpotAction::Add, callsign, QStringLiteral("Manual"),
                                      myCall, comment, spotColor, freqMhz, lifetimeSec});
        } else {
            QMap<QString, QString> kvs;
            kvs["callsign"] = QString(callsign).replace(' ', QChar(0x7f));
            kvs["rx_freq"] = freq;
            kvs["tx_freq"] = freq;
            kvs["source"] = "Manual";
            kvs["spotter_callsign"] = myCall;
            kvs["lifetime_seconds"] = QString::number(lifetimeSec);
            kvs["timestamp"] = QString::number(QDateTime::currentSecsSinceEpoch());
            if (!comment.isEmpty())
                kvs["comment"] = QString(comment).replace(' ', QChar(0x7f));
            kvs["color"] = spotColor;

            const int spotId = m_nextPassiveSpotId--;
            m_radioModel.spotModel().applySpotStatus(spotId, kvs);
            if (lifetimeSec > 0) {
                m_passiveSpotExpiryMs.insert(
                    spotId,
                    QDateTime::currentMSecsSinceEpoch() + qint64(lifetimeSec) * 1000);
            }
        }

        // Forward to DX cluster if requested. Every failure mode here used to
        // be silent, so the operator saw the local "Manual" spot appear but had
        // no way to tell whether the forward reached the cluster — the report
        // behind #2857. Give explicit status-bar feedback on each outcome.
        if (forwardToCluster) {
            if (!m_dxCluster || !m_dxCluster->isConnected()) {
                // Most common cause in the field: only the RBN tab (read-only)
                // is connected, or the DX Cluster tab dropped. Say so instead
                // of no-op'ing.
                statusBar()->showMessage(
                    "DX Cluster not connected — spot not forwarded", 5000);
            } else {
                // DX Spider silently drops a `DX <freq> <call>` line with an
                // empty remark, which looks identical to "the forward did
                // nothing". Substitute a non-empty default so the spot is
                // accepted; the operator's own comment passes through unchanged.
                const QString remark = comment.isEmpty()
                    ? QStringLiteral("Spotted via AetherSDR") : comment;
                QString dxCmd = QString("DX %1 %2 %3")
                    .arg(freqMhz * 1000.0, 0, 'f', 1)
                    .arg(callsign)
                    .arg(remark);
                QMetaObject::invokeMethod(m_dxCluster, [this, dxCmd] {
                    m_dxCluster->sendCommand(dxCmd);
                });
                statusBar()->showMessage(
                    QString("Spot forwarded to DX Cluster: %1").arg(callsign), 5000);
            }
        }
    });
    connect(sw, &SpectrumWidget::spotRemoveRequested, this, [this, sw](int spotIndex) {
        const QList<int> duplicates = m_radioModel.spotModel().duplicateSpots().keys(spotIndex);
        for (int duplicate : duplicates) {
            emit sw->spotRemoveRequested(duplicate);
        }
        // Only a radio-owned spot reaches the wire. Passive-local and
        // TCI-injected spots are client-side and are dropped from the model
        // here; TCI IDs are positive (TciProtocol::cmdSpot, from 10000 up),
        // so the route reads the spot's source, not the sign of its ID (#6037).
        const auto& spots = m_radioModel.spotModel().spots();
        const auto it = spots.constFind(spotIndex);
        const QString source = it != spots.cend() ? it->source : QString();
        switch (SpotLabelPolicy::removeRoute(spotIndex, source)) {
        case SpotLabelPolicy::RemoveRoute::LocalModel:
            m_passiveSpotExpiryMs.remove(spotIndex);
            m_radioModel.spotModel().removeSpot(spotIndex);
            return;
        case SpotLabelPolicy::RemoveRoute::RadioCommand: {
            SpotRequest request;
            request.action = SpotAction::Remove;
            request.index = spotIndex;
            m_radioModel.requestSpot(request);
            return;
        }
        case SpotLabelPolicy::RemoveRoute::Ignore:
            // Unreachable today: menuFor() gives memory labels no Remove
            // Spot. Logged so a fourth ID class does not fail silently.
            qCWarning(lcGui) << "Remove Spot: no removal route for spot"
                             << spotIndex << "source" << source << "- ignored";
            return;
        }
    });

    // ── +RX / +TNF buttons ───────────────────────────────────────────────
    connect(menu, &SpectrumOverlayMenu::addRxClicked,
            this, [this](const QString& panId) {
        int limit = m_radioModel.maxSlices();
        if (m_radioModel.slices().size() < limit) {
            m_radioModel.addSliceOnPan(panId);
        } else {
            statusBar()->showMessage(
                QString("%1 supports a maximum of %2 slices")
                    .arg(m_radioModel.model()).arg(limit), 4000);
        }
    });
    connect(menu, &SpectrumOverlayMenu::addTnfClicked,
            this, [this]() {
        auto* s = activeSlice();
        if (!s) return;
        double tnfFreq = s->frequency()
            + (s->filterLow() + s->filterHigh()) / 2.0 / 1.0e6;
        m_radioModel.tnfModel().createTnf(tnfFreq);
    });
    connect(menu, &SpectrumOverlayMenu::memoryActivated,
            this, [this](int memoryIndex, const QString& panId) {
        activateMemorySpot(memoryIndex, panId);
    });
    connect(menu, &SpectrumOverlayMenu::quickAddMemoryRequested,
            this, [this](const QString& panId) {
        showQuickAddMemoryDialog(panId);
    });
    connect(menu, &SpectrumOverlayMenu::kiwiRxAntennaSelected,
            this, &MainWindow::setKiwiSdrVirtualAntennaForSlice);
    connect(menu, &SpectrumOverlayMenu::flexRxAntennaSelected,
            this, &MainWindow::clearKiwiSdrVirtualAntennaForSlice);
    connect(menu, &SpectrumOverlayMenu::antennaChoiceRefused,
            this, &MainWindow::announceAntennaChoiceRefused);

    // ── Slice marker clicks ──────────────────────────────────────────────
    connect(sw, &SpectrumWidget::sliceClicked,
            this, &MainWindow::setActiveSlice);
    connect(sw, &SpectrumWidget::offScreenSliceCenterRequested,
            this, [this](int sliceId) {
        SliceModel* slice = m_radioModel.slice(sliceId);
        if (!slice) {
            return;
        }
        const QString panId = slice->panId();
        const int lockedSliceId = centerLockSliceForPan(panId);
        const double targetMhz = slice->frequency();
        setActiveSliceInternal(sliceId, false);
        if (lockedSliceId < 0) {
            centerActiveSliceInPanadapter(true, targetMhz);
        } else if (lockedSliceId == sliceId) {
            recenterCenterLockForPan(panId);
        }
    });
    connect(sw, &SpectrumWidget::sliceTxRequested,
            this, [this](int sliceId) {
        if (auto* s = m_radioModel.slice(sliceId))
            s->setTxSlice(true);
    });
    connect(sw, &SpectrumWidget::sliceCloseRequested,
            this, [this](int sliceId) {
        requestSliceClose(sliceId);
    });
    connect(sw, &SpectrumWidget::sliceCreateRequested,
            this, [this, applet](double freqMhz) {
        const int limit = m_radioModel.maxSlices();
        if (m_radioModel.slices().size() < limit) {
            m_radioModel.addSliceOnPan(applet->panId(), freqMhz);
        } else {
            statusBar()->showMessage(
                QString("%1 supports a maximum of %2 slices")
                    .arg(m_radioModel.model()).arg(limit), 4000);
        }
    });
    connect(sw, &SpectrumWidget::sliceTuneRequested,
            this, [this](int sliceId, double freqMhz) {
        if (auto* s = m_radioModel.slice(sliceId))
            applyTuneRequest(s, freqMhz, TuneIntent::AbsoluteJump, "slice-move-here");
    });

    // ── Band selection ───────────────────────────────────────────────────
    connect(menu, &SpectrumOverlayMenu::bandSelected,
            this, [this, applet]
                  (const QString& bandName, double freqMhz, const QString& mode,
                   const QString& stackKeyHint) {
        selectBand(applet->panId(), bandName, freqMhz, mode, stackKeyHint);
    });

    // XVTR button → open Radio Setup XVTR tab (#571)
    connect(menu, &SpectrumOverlayMenu::xvtrSetupRequested,
            this, [this]() {
        openRadioSetupPage(QStringLiteral("XVTR"));
    });

    // ── WNB / RF Gain ────────────────────────────────────────────────────
    connect(menu, &SpectrumOverlayMenu::wnbToggled,
            this, [this, applet](bool on) {
        m_radioModel.requestPanDisplay(m_radioModel.panadapter(applet->panId()), {PanDisplayField::Wnb, on});
        // The radio echoes WNB state, level, and normalization progress.
        // Let PanadapterModel drive the spectrum indicator and related menus.
        // No client copy is saved: the radio persists WNB itself (#5111).
    });
    connect(menu, &SpectrumOverlayMenu::wnbLevelChanged,
            this, [this, applet](int level) {
        m_radioModel.requestPanDisplay(m_radioModel.panadapter(applet->panId()), {PanDisplayField::WnbLevel, level});
    });
    connect(menu, &SpectrumOverlayMenu::rfGainChanged,
            this, [this, sw, applet](int gain) {
        // Through the model, not raw wire text. RadioModel::setPanRfGain routes
        // a non-Flex backend's gain through the seam (the HL2 keeps it in an
        // AD9866 register, not in a "display pan set" command), and emitting the
        // Flex string here bypassed that entirely — the slider moved, the value
        // persisted, and nothing reached the radio.
        m_radioModel.setPanRfGainFor(applet->panId(), gain);
        sw->setRfGain(gain);
        auto& s = AppSettings::instance();
        s.setValue(rfGainSettingsKey(sw), QString::number(gain));
        s.save();
    });

    // Auto RF gain goes through the model (only the backend can arm its loop)
    // and is NOT persisted here: the backend keeps it in its own operating
    // state (never a flat AppSettings key).
    connect(menu, &SpectrumOverlayMenu::autoRfGainChanged,
            this, [this, sw](bool on) {
        auto* autoGain = m_radioModel.autoRfGain();
        if (autoGain) {
            // The backend settles the request -- armed, or refused with a
            // reason -- and says so through RadioModel::autoRfGainArmSettled.
            // onAutoRfGainArmSettled turns that into the checkbox state, the
            // card and the accessible description, and it is the one place all
            // three routes to an arm meet: this click, the backend's own
            // connect-time restore, and a bridge verb (#5817).
            autoGain->setArmed(on);
        }
        // READ BACK WHAT ACTUALLY HAPPENED, regardless. The backend may DECLINE
        // to arm -- the HL2 refuses from a gain baseline above its arming
        // ceiling -- and a checkbox that stayed ticked over a control that is
        // not running would be the #5395 defect: a UI reporting one state while the
        // radio is in another. The settled signal normally lands first, inside
        // setArmed(); this is the guard for a backend that settled silently.
        if (auto* m = sw->overlayMenu()) {
            m->setAutoRfGainEnabled(autoGain && autoGain->isArmed());
        }
    });
    // THE READOUT HALF. RFC #5535 approved the loop above on the condition that
    // both the clipping and the loop's OWN ACTION are visible, so this is not
    // optional decoration: without it the control is not the one that was
    // approved. Pushed on change from the model rather than polled, and seeded
    // immediately below so a panadapter opened after the radio has already
    // spoken does not sit blank.
    connect(&m_radioModel, &RadioModel::frontEndOverloadChanged,
            menu, [sw](const AetherSDR::FrontEndOverload& state) {
        if (auto* m = sw->overlayMenu()) {
            m->setFrontEndOverload(state);
        }
    });
    menu->setFrontEndOverload(m_radioModel.frontEndOverload());

    connect(menu, &SpectrumOverlayMenu::loopAToggled,
            this, [this, applet](bool on) {
        m_radioModel.requestPanDisplay(m_radioModel.panadapter(applet->panId()), {PanDisplayField::LoopA, on});
    });
    connect(menu, &SpectrumOverlayMenu::loopBToggled,
            this, [this, applet](bool on) {
        m_radioModel.requestPanDisplay(m_radioModel.panadapter(applet->panId()), {PanDisplayField::LoopB, on});
    });
    connect(menu, &SpectrumOverlayMenu::swrSweepStartRequested,
            this, [this](int sliceId, int powerWatts,
                         double lowMhz, double highMhz) {
        startSwrSweep(sliceId, powerWatts, lowMhz, highMhz);
    });
    connect(menu, &SpectrumOverlayMenu::swrSweepClearRequested,
            this, &MainWindow::clearSwrSweepPlot);
    connect(menu, &SpectrumOverlayMenu::swrSweepSaveCsvRequested,
            this, &MainWindow::saveSwrSweepCsv);

    // Client-side DSP toggles (NR2 / RN2 / NR4 / MNR / BNR / DFNR) now
    // live exclusively in the AetherDSP applet; the spectrum overlay menu
    // no longer surfaces them.
    refreshKiwiSdrWaterfallAvailability();
}

// An auto-RF-gain arm request settled, from any route (click, the HL2's stored
// preference at link-up, bridge `pan autorfgain on`) (#5817, #5395). Armed state
// and refusal description go on every pan's checkbox (radio-wide control);
// setAutoRfGainEnabled(true) clears a description. The card and announcement go
// once, on the active pan. Not a dialog (#4227) nor the status bar (temporary
// messages hide the permanent widgets, #4649). The card has its own id so it
// never evicts or is evicted by "interlock.active".
void MainWindow::onAutoRfGainArmSettled(bool armed)
{
    if (!m_panStack) {
        return;
    }
    auto* autoGain = m_radioModel.autoRfGain();
    const QString why = (!armed && autoGain) ? autoGain->lastArmRefusalReason()
                                             : QString();
    const QStringList panIds = m_panStack->panIds();
    for (const QString& panId : panIds) {
        SpectrumWidget* sw = m_panStack->spectrum(panId);
        auto* m = sw ? sw->overlayMenu() : nullptr;
        if (!m) {
            continue;
        }
        m->setAutoRfGainEnabled(armed);
        if (!why.isEmpty()) {
            m->setAutoRfGainRefusalDescription(why);
        }
    }
    if (why.isEmpty()) {
        return;
    }
    SpectrumWidget* where = m_panStack->activeSpectrum();
    if (!where && !panIds.isEmpty()) {
        where = m_panStack->spectrum(panIds.first());
    }
    if (!where) {
        return;
    }
    where->showNoticeCard(why, QStringLiteral("autorfgain.refused"), 10000);
    if (auto* m = where->overlayMenu()) {
        m->announceAutoRfGainRefusal(why);
    }
}

MainWindow::TuneCenteringResult MainWindow::revealFrequencyIfNeeded(
    SliceModel* slice, double mhz, TuneIntent intent, const char* source,
    double leftFlagEdgeOffsetMhz, double rightFlagEdgeOffsetMhz)
{
    TuneCenteringResult result;
    if (!slice)
        return result;

    auto* pan = m_radioModel.panadapter(slice->panId());
    if (!pan)
        return result;

    // Prefer the visible spectrum state when available so reveal/follow stays
    // aligned with recent manual pan/zoom gestures even if the model echo lags.
    // Its target, not the mid-glide center: fast wheel steps land inside the
    // follow animation, and each must move the pan by whole steps from where
    // the last one was headed (#7529).
    auto* sw = spectrumForSlice(slice);
    result.oldCenterMhz = sw ? sw->panCenterTargetMhz() : pan->centerMhz();
    result.newCenterMhz = result.oldCenterMhz;
    result.bandwidthMhz = sw ? sw->bandwidthMhz() : pan->bandwidthMhz();

    const double bandwidthMhz = result.bandwidthMhz;
    const double halfBw = bandwidthMhz / 2.0;
    if (halfBw <= 0.0)
        return result;

    if (centerLockSliceForPan(pan->panId()) >= 0) {
        return result;
    }

    if (!viewLockAllowsRecenter(slice, mhz, intent)) {
        return result;
    }

    if (intent == TuneIntent::CommandedTargetCenter) {
        result.newCenterMhz = mhz;
        if (qFuzzyCompare(result.oldCenterMhz, result.newCenterMhz))
            return result;

        result.followRevealTriggered = true;
        result.hardCenterUsed = true;
        const double centerDelta = std::abs(result.newCenterMhz - result.oldCenterMhz);
        result.animationDurationMs = (centerDelta <= halfBw * 0.25)
            ? kPanFollowAnimationDurationMs
            : 0;

        applyTuneCenteringWrite(pan, sw, result.newCenterMhz);
        return result;
    }

    const bool incremental = (intent == TuneIntent::IncrementalTune);
    if (incremental && !panFollowEnabled())
        return result;

    const bool isSpectrumClick = source && qstrcmp(source, "spectrum-click") == 0;
    // Spectrum clicks settle with a tight margin (the user picked the spot);
    // off-screen-indicator reveals and other non-incremental tunes share the
    // wider comfort margin so the slice lands clearly inside the visible band
    // rather than on the edge.  RevealOffscreen previously used 0.0 — partially
    // clipped and indistinguishable from "still off-screen".  (#2941, regression of #2371.)
    const double comfortMargin = isSpectrumClick
        ? kSpectrumClickEdgeMarginFrac
        : kRevealComfortEdgeMarginFrac;
    const double triggerEdgeMarginFrac =
        incremental ? kIncrementalTriggerEdgeMarginFrac : comfortMargin;
    const double settleEdgeMarginFrac =
        incremental ? kIncrementalSettleEdgeMarginFrac : comfortMargin;
    const double triggerDistanceFromCenter = halfBw - bandwidthMhz * triggerEdgeMarginFrac;
    const double settleDistanceFromCenter = halfBw - bandwidthMhz * settleEdgeMarginFrac;
    const double center = result.oldCenterMhz;
    const int stepHz = incremental
        ? (slice->stepHz() > 0 ? slice->stepHz() : (sw ? sw->stepSize() : 0))
        : 0;
    const double stepMhz = stepHz > 0 ? stepHz / 1e6 : 0.0;

    auto incrementalFollowCenter = [&](double triggerBoundaryCenter,
                                       double settleCenterTarget) {
        const double direction = (triggerBoundaryCenter >= center) ? 1.0 : -1.0;
        const double overshootMhz = std::abs(triggerBoundaryCenter - center);
        const double quantizedDeltaMhz = quantizeIncrementalFollowDelta(overshootMhz, stepMhz);
        const double cappedDeltaMhz =
            std::min(quantizedDeltaMhz, std::abs(settleCenterTarget - center));
        return center + direction * cappedDeltaMhz;
    };

    // The IncrementalTune trigger compares the *outer edge of the VFO flag*
    // (mhz ± flag-width-in-MHz) against the pan boundary, so the flag panel
    // never clips the pan edge.  Non-flag callers pass 0.0 for both offsets
    // and effectiveLeftMhz / effectiveRightMhz collapse back to mhz —
    // preserving the original slice-frequency comparison.  Clamp the offsets
    // so neither effective edge crosses the *other* trigger boundary at very
    // narrow panadapters (avoids the trigger oscillating around the slice).
    // (#2761)
    const double safeOffsetCap = std::max(0.0, triggerDistanceFromCenter * 0.95);
    const double clampedRightOffset = std::min(rightFlagEdgeOffsetMhz, safeOffsetCap);
    const double clampedLeftOffset  = std::min(leftFlagEdgeOffsetMhz,  safeOffsetCap);
    const double effectiveLeftMhz   = incremental ? mhz - clampedLeftOffset  : mhz;
    const double effectiveRightMhz  = incremental ? mhz + clampedRightOffset : mhz;

    if (effectiveRightMhz > center + triggerDistanceFromCenter) {
        const double settleCenterTarget = effectiveRightMhz - settleDistanceFromCenter;
        if (incremental && stepMhz > 0.0) {
            const double triggerBoundaryCenter = effectiveRightMhz - triggerDistanceFromCenter;
            result.newCenterMhz =
                incrementalFollowCenter(triggerBoundaryCenter, settleCenterTarget);
        } else {
            result.newCenterMhz = settleCenterTarget;
        }
    } else if (effectiveLeftMhz < center - triggerDistanceFromCenter) {
        const double settleCenterTarget = effectiveLeftMhz + settleDistanceFromCenter;
        if (incremental && stepMhz > 0.0) {
            const double triggerBoundaryCenter = effectiveLeftMhz + triggerDistanceFromCenter;
            result.newCenterMhz =
                incrementalFollowCenter(triggerBoundaryCenter, settleCenterTarget);
        } else {
            result.newCenterMhz = settleCenterTarget;
        }
    } else {
        return result;
    }

    if (qFuzzyCompare(result.oldCenterMhz, result.newCenterMhz))
        return result;

    result.followRevealTriggered = true;
    const double centerDelta = std::abs(result.newCenterMhz - result.oldCenterMhz);
    result.animationDurationMs = (centerDelta <= halfBw * 0.25)
        ? kPanFollowAnimationDurationMs
        : 0;

    // Apply the center so the owning spectrum repaints immediately;
    // SpectrumWidget decides whether that becomes a short retargetable animation
    // or an immediate snap based on shift size.
    applyTuneCenteringWrite(pan, sw, result.newCenterMhz);
    return result;
}

// Shared write step for revealFrequencyIfNeeded's recenter decisions. A
// flex-display pan writes through the radio and model — #4142: defer, never
// drop; during a profile load the wire write is suppressed and requestPanCenter()
// advances the model only when the command actually goes out, replaying it once
// the hold lifts, so the pan keeps showing truthful spectrum for its real span.
// A kiwi-display pan's radio geometry is frozen (#3825/#4081): a center-only
// write-through would re-broadcast the model's frozen bandwidth over the
// widget's live zoom and snap the view back to the kiwi-assignment span, so the
// recenter is applied to the widget alone — see PanRecenterPolicy.
void MainWindow::applyTuneCenteringWrite(PanadapterModel* pan,
                                         SpectrumWidget* sw,
                                         double newCenterMhz)
{
    if (!pan)
        return;

    switch (PanRecenterPolicy::recenterWrite(
                kiwiSdrPanDisplaysKiwi(pan->panId()),
                /*widgetOwnsViewDuringGesture=*/false)) {
    case PanRecenterPolicy::Write::RadioAndModel:
        m_radioModel.requestPanCenter(pan->panId(), newCenterMhz);
        break;
    case PanRecenterPolicy::Write::WidgetLocal:
        if (sw) {
            const double bwMhz = PanRecenterPolicy::recenterBandwidthMhz(
                /*kiwiDisplayActive=*/true, sw->bandwidthMhz(),
                pan->bandwidthMhz());
            // Low edge stays >= 0 Hz, matching every other center writer
            // (snapCenterLockForSlice's kiwi branch, the gesture paths, and
            // dispatchPanCenterBandwidth on the flex side).
            sw->setFrequencyRange(std::max(newCenterMhz, bwMhz / 2.0), bwMhz);
        }
        break;
    case PanRecenterPolicy::Write::None:
        break;
    }
}

MainWindow::TuneCenteringResult MainWindow::panFollowVfo(
    SliceModel* s, double mhz, const char* source)
{
    // Incremental tuning: a trigger margin plus a slightly wider settle margin,
    // so the slice glides back into view without dead-centering. With a visible
    // VFO flag the trigger uses the flag's outer edge (#2761): split pairs extend
    // both sides, others the side flag placement predicts. Unflagged/compact
    // slices keep zero offsets.
    double leftFlagOffsetMhz  = 0.0;
    double rightFlagOffsetMhz = 0.0;
    if (auto* sw = spectrumForSlice(s)) {
        if (auto* vfo = sw->vfoWidget(s->sliceId())) {
            const double bw = sw->bandwidthMhz();
            // Frequency maps across the content canvas (width minus the right
            // dBm / time strip), so convert the flag's pixel width to MHz with
            // the same denominator mhzToX uses — otherwise the flag-edge trigger
            // drifts from the rendered flag position by the strip ratio (#3482).
            const int specW = sw->contentWidth();
            if (bw > 0.0 && specW > 0 && !vfo->isCollapsed()) {
                const double mhzPerPixel = bw / static_cast<double>(specW);
                const double flagWidthMhz =
                    static_cast<double>(vfo->width()) * mhzPerPixel;
                if (sw->sliceHasSplitPartner(s->sliceId())) {
                    // Split pair: LockLeft + LockRight, flags on both sides.
                    leftFlagOffsetMhz  = flagWidthMhz;
                    rightFlagOffsetMhz = flagWidthMhz;
                } else if (sw->vfoFlagOnLeftForSlice(
                               s->sliceId(), mhz, vfo->width(), vfo->onLeft())) {
                    leftFlagOffsetMhz  = flagWidthMhz;
                } else {
                    rightFlagOffsetMhz = flagWidthMhz;
                }
            }
        }
    }

    return revealFrequencyIfNeeded(s, mhz, TuneIntent::IncrementalTune, source,
                                   leftFlagOffsetMhz, rightFlagOffsetMhz);
}

void MainWindow::wireVfoWidget(VfoWidget* w, SliceModel* s)
{
    const int sliceId = s->sliceId();

    // Bidirectional SQL sync — the VfoWidget mirrors the RxApplet's 3-way
    // SQL state (Off / Manual / Auto), the manual-level cache, and the
    // Auto dB margin.  RxApplet is the source of truth; VfoWidget pipes
    // its own button + slider events through RxApplet so persistence,
    // algorithm enable/disable, and the manual cache stay in one place.
    if (m_appletPanel && m_appletPanel->rxApplet())
        w->setRxApplet(m_appletPanel->rxApplet());
    w->setKiwiSdrManager(m_kiwiSdrManager);

    // Note: w->setSlice(s) is called at the end of this method (line ~1895)

    // Per-slice signals — these are specific to the slice this widget represents
    connect(w, &VfoWidget::kiwiRxAntennaSelected,
            this, &MainWindow::setKiwiSdrVirtualAntennaForSlice);
    connect(w, &VfoWidget::flexRxAntennaSelected,
            this, &MainWindow::clearKiwiSdrVirtualAntennaForSlice);
    connect(w, &VfoWidget::antennaChoiceRefused,
            this, &MainWindow::announceAntennaChoiceRefused);
    connect(s, &SliceModel::frequencyChanged, this, [this, s](double) {
        updateKiwiSdrVirtualTrackingForSlice(s);
    });
    connect(s, &SliceModel::modeChanged, this, [this, s](const QString&) {
        updateKiwiSdrVirtualTrackingForSlice(s);
        // Carries the slice's CW state to its Kiwi source's NNR. Settings
        // only: a mode change must not re-enable or re-create a source that
        // KiwiSdrManager disabled or removed (see refreshKiwiSdrVirtualAudioControls).
        updateKiwiSdrVirtualAudioControlsForSlice(s, /*includeEnable=*/false);
    });
    connect(s, &SliceModel::filterChanged, this, [this, s](int, int) {
        updateKiwiSdrVirtualTrackingForSlice(s);
    });
    connect(s, &SliceModel::panIdChanged, this, [this, s](const QString&) {
        updateKiwiSdrVirtualTrackingForSlice(s);
    });
    // Re-send the tracked-slice command on CW pitch change so an active KiwiSDR
    // CW session's BFO stays in sync (#4423); cwPitchChanged, not
    // phoneStateChanged, to avoid unrelated status churn. Context is `s` so the
    // connection dies with the slice; `this` is guarded by a QPointer.
    QPointer<MainWindow> self(this);
    connect(&m_radioModel.transmitModel(), &TransmitModel::cwPitchChanged,
            s, [self, s](int) {
        if (self) {
            self->updateKiwiSdrVirtualTrackingForSlice(s);
        }
    });
    connect(s, &SliceModel::audioGainChanged, this, [this, s](float) {
        updateKiwiSdrVirtualAudioControlsForSlice(s);
        updateAetherDspModePolicy();
    });
    connect(s, &SliceModel::audioMuteChanged, this, [this, s](bool) {
        updateKiwiSdrVirtualAudioControlsForSlice(s);
        syncFlexRxPanToAudioEngine();
        updateAetherDspModePolicy();
    });
    // A KiwiSDR source taking over or releasing the slice's audio moves it
    // into or out of the radio's mixed stream.
    connect(s, &SliceModel::externalReceiveReplacementChanged, this, [this](bool) {
        updateAetherDspModePolicy();
    });
    connect(s, &SliceModel::audioPanChanged, this, [this, s](int) {
        updateKiwiSdrVirtualAudioControlsForSlice(s);
    });
    connect(s, &SliceModel::agcModeChanged, this, [this, s](const QString&) {
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
    });
    connect(s, &SliceModel::agcThresholdChanged, this, [this, s](int) {
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
    });
    connect(s, &SliceModel::agcOffLevelChanged, this, [this, s](int) {
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
    });
    connect(s, &SliceModel::externalReceiveAgcModeChanged,
            this, [this, s](const QString&) {
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
    });
    connect(s, &SliceModel::externalReceiveAgcThresholdChanged,
            this, [this, s](int) {
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
    });
    connect(s, &SliceModel::externalReceiveAgcOffLevelChanged,
            this, [this, s](int) {
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
    });
    connect(s, &SliceModel::squelchChanged, this, [this, s](bool, int) {
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
    });
    connect(s, &SliceModel::externalReceiveSquelchChanged,
            this, [this, s](bool, int) {
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
    });
    connect(s, &SliceModel::externalReceiveAutoSquelchChanged,
            this, [this, s](bool) {
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
        syncActiveSliceAutoSquelchToSpectrums();
        syncActiveSliceSquelchLineToSpectrums();
    });
    connect(m_appletPanel->rxApplet(), &RxApplet::autoSqlMarginDbChanged,
            s, [this, sliceId](int) {
        if (sliceId == m_activeSliceId) {
            updateKiwiSdrVirtualReceiverControlsForSlice(
                m_radioModel.slice(sliceId));
        }
    });
    connect(s, &SliceModel::diversityChanged, this, [this, s](bool) {
        pushSliceOverlay(s);
        syncKiwiSdrDiversityEscControls();
    });
    connect(w, &VfoWidget::closeSliceRequested, this, [this, sliceId]() {
        requestSliceClose(sliceId);
    });
    connect(w, &VfoWidget::stepTuneRequested, this, [this, sliceId](double mhz) {
        if (auto* sl = m_radioModel.slice(sliceId))
            applyTuneRequest(sl, mhz, TuneIntent::IncrementalTune, "vfo-wheel");
    });
    connect(w, &VfoWidget::directEntryCommitted, this, [this, sliceId](double mhz, const QString& source) {
        if (auto* sl = m_radioModel.slice(sliceId)) {
            const QByteArray sourceUtf8 = source.toUtf8();
            applyTuneRequest(sl, mhz, TuneIntent::CommandedTargetCenter, sourceUtf8.constData());
        }
    });
    connect(w, &VfoWidget::lockToggled, this, [this, sliceId](bool locked) {
        if (auto* sl = m_radioModel.slice(sliceId))
            sl->setLocked(locked);
    });
    connect(w, &VfoWidget::afGainChanged, this, [this, sliceId](int v) {
        if (auto* sl = m_radioModel.slice(sliceId))
            sl->setAudioGain(v);
    });
    // Record/playback — route to radio or client-side QsoRecorder (#1297)
    connect(w, &VfoWidget::recordToggled, this, [this, w, sliceId](bool on) {
        const bool clientSide = m_qsoRecorder->recordsOnClientNow();
        if (clientSide) {
            if (on)
                m_qsoRecorder->startRecording();
            else
                m_qsoRecorder->stopRecording();
            // Follow what the recorder ACTUALLY did, not what was asked (#4629).
            // startRecording() can refuse (PC Audio off, unwritable directory),
            // and driving the pulse from `on` latched the button red over a
            // recording that never began.
            w->setRecordOn(m_qsoRecorder->isRecording());
        } else {
            if (auto* sl = m_radioModel.slice(sliceId))
                sl->setRecordOn(on);
        }
    });
    // A capture can start from AetherRX's REC (or the bridge) as well as
    // from this flag, and the one recorder serves them all, so the flag
    // follows the recorder's own start rather than only its own click.
    connect(m_qsoRecorder, &QsoRecorder::recordingStarted, w, [w](const QString&) {
        w->setRecordOn(true);
    });
    // A stopped recording may have failed to write/finalize; only enable
    // playback when the recorder has a successfully finalized file.
    connect(m_qsoRecorder, &QsoRecorder::recordingStopped, w, [this, w]() {
        w->setRecordOn(false);
        w->setPlayEnabled(m_qsoRecorder->hasLastRecording());
    });
    connect(m_qsoRecorder, &QsoRecorder::recordingError, w, [this, w]() {
        // Initial-header failures never emit recordingStopped.
        w->setRecordOn(m_qsoRecorder->isRecording());
        w->setPlayEnabled(m_qsoRecorder->hasLastRecording());
        w->setPlayOn(m_qsoRecorder->isPlaying());
    });
    // Client-side playback
    connect(w, &VfoWidget::playToggled, this, [this, sliceId](bool on) {
        const bool clientSide = m_qsoRecorder->recordsOnClientNow();
        if (clientSide) {
            if (on)
                m_qsoRecorder->startPlayback();
            else
                m_qsoRecorder->stopPlayback();
        } else {
            if (auto* sl = m_radioModel.slice(sliceId))
                sl->setPlayOn(on);
        }
    });
    connect(m_qsoRecorder, &QsoRecorder::playbackStarted, w, [this, w]() {
        w->setPlayOn(m_qsoRecorder->isPlaying());
    });
    connect(m_qsoRecorder, &QsoRecorder::playbackStopped, w, [this, w]() {
        w->setPlayOn(m_qsoRecorder->isPlaying());
    });
    connect(s, &SliceModel::recordOnChanged, w, &VfoWidget::setRecordOn);
    connect(s, &SliceModel::playOnChanged, w, &VfoWidget::setPlayOn);
    connect(s, &SliceModel::playEnabledChanged, w, &VfoWidget::setPlayEnabled);
    // The AetherRX window's REC / PLAY follow the active slice's radio-side
    // state through the same three signals; the sync reads which is active.
    connect(s, &SliceModel::recordOnChanged, this, &MainWindow::syncAetherRxRecordButtons);
    connect(s, &SliceModel::playOnChanged, this, &MainWindow::syncAetherRxRecordButtons);
    connect(s, &SliceModel::playEnabledChanged, this, &MainWindow::syncAetherRxRecordButtons);
    const QPointer<SliceModel> cwSource(s);
    // Same-radio reconnect can reclaim this slice and its VFO widget. Each
    // new request binds its session in the model and validates this identity.
    connect(w, &VfoWidget::autotuneRequested, this, [this, cwSource](bool intermittent) {
        if (cwSource) {
            m_radioModel.requestCwAutoTune(cwSource,
                intermittent ? CwAutoTuneAction::Start : CwAutoTuneAction::Stop);
        }
    });
    connect(w, &VfoWidget::autotuneOnceRequested, this, [this, cwSource]() {
        if (cwSource) {
            m_radioModel.requestCwAutoTune(cwSource, CwAutoTuneAction::Once);
        }
    });
    connect(w, &VfoWidget::zeroBeatRequested, this, [this, sliceId]() {
#ifdef HAVE_CW_RX_BACKENDS
        if (CwDecodeSettings::neuralSelected()) { return; }
#endif
        // #2516: act on the slice that owns the clicked VfoWidget, NOT the
        // active slice — otherwise pressing Zero Beat on slice A while slice
        // B is active would tune B.
        SliceModel* slice = m_radioModel.slice(sliceId);
        if (!slice) return;
        // The shared CW decoder is fed by the active slice's audio and its
        // estimatedPitch() re-routes per active slice (see routeCwDecoderOutput()).
        // The detected pitch is therefore only meaningful for the active slice,
        // so refuse to apply it to a non-active slice rather than tuning on a
        // pitch that belongs to a different slice's audio.
        SliceModel* active = activeSlice();
        if (!active || active->sliceId() != sliceId) return;
        float detected = m_cwDecoder.estimatedPitch();
        if (detected <= 0.0f) return;
        int configured = m_radioModel.transmitModel().cwPitch();
        // The beat note sits above the carrier on CWU but below it on CWL,
        // so the correction is mirrored — adding unconditionally doubles a
        // CWL operator's error instead of removing it (#5213).  Same sign
        // convention as the Kiwi CW BFO (KiwiSdrProtocol.cpp).  Flex radios
        // express CWL as mode "CW" plus the transmit flag; Icom/HL2/sim
        // express it as slice mode "CWL" and never set the flag — honor both.
        const int sign = cwReceiveSidebandSign(slice->mode(), m_radioModel.hasCommandPlane(),
            m_radioModel.transmitModel().cwlEnabled());
        double offsetMhz = sign * (detected - configured) / 1.0e6;
        applyTuneRequest(slice, slice->frequency() + offsetMhz,
                         TuneIntent::IncrementalTune, "zero-beat");
    });
    connect(w, &VfoWidget::addSpotRequested, this, [this](double freqMhz) {
        if (auto* sw = spectrum()) sw->showAddSpotDialog(freqMhz);
    });

    // Clicking an inactive VfoWidget activates that slice
    connect(w, &VfoWidget::sliceActivationRequested, this, [this](int id) {
        if (id != m_activeSliceId)
            setActiveSlice(id);
    });

    // SWAP — swap RX and TX frequencies (keep TX/RX assignments)
    connect(w, &VfoWidget::swapRequested, this, [this, sliceId]() {
        SliceModel* rx = nullptr;
        SliceModel* tx = nullptr;
        if (!splitPairForSlice(sliceId, rx, tx)) return;
        const double rxFreq = rx->frequency();
        const double txFreq = tx->frequency();
        applyTuneRequest(rx, txFreq, TuneIntent::IncrementalTune,
                         "split-swap-rx");
        // Only radio observations advance the QSY reference; a queued status
        // can still report the pre-SWAP frequency while these tunes are pending.
        applyTuneRequest(tx, rxFreq, TuneIntent::IncrementalTune, "split-swap-tx");
    });

    // Right-click the SPLIT/SWAP badge — offsets, Monitor TX mode, and the
    // remembered audio arrangement (#2242, #311).
    connect(w, &VfoWidget::splitBadgeMenuRequested, this,
            [this, sliceId](const QPoint& globalPos) {
        showSplitBadgeMenu(sliceId, globalPos);
    });

    // Split toggle — per-widget, slice-aware (#328)
    connect(w, &VfoWidget::splitToggled, this, [this, sliceId]() {
        toggleSplit(sliceId, /*fromBadge=*/true);
    });

    // Client-side DSP toggles (NR2 / NR4 / MNR / BNR / DFNR / RN2) used
    // to live on the VFO DSP grid; they were removed from there in
    // favour of the spectrum overlay menu and the AetherDSP applet, so
    // the per-VFO connect block that handled them is gone.

    connect(w, &VfoWidget::cquamToggled, this, [this](bool on, int sliceId) {
        m_cquam->setForSlice(sliceId, on);
    });

    // WFM is toggled from the spectrum overlay DAX menu (wired in the per-pan
    // setup beside daxIqChannelChanged), not the flag — no connect here. (#3853)

    // AetherDSP button on the per-slice DSP tab — toggles the modeless
    // m_rxDialog (press to open, press again to close) so it matches its
    // sibling AetherTX button instead of being a one-way launcher (#3877).
    // The Settings menu action and the RX chain double-click keep pure open
    // semantics by calling ensureAetherRxDialog() directly.
    connect(w, &VfoWidget::aetherDspRequested, this, [this] {
        toggleAetherRxDialog();
    });

    // Accent the ADSP launcher whenever any client-side NR module is active, so
    // the reporter's gap — "enable NR4 and nothing on the main surface shows it"
    // — is closed without opening the applet (#3800). The client modules are
    // global AudioEngine state, so every slice's ADSP button tracks the same OR
    // of the seven *Enabled() flags. Bound to w so it drops when the slice closes.
    if (m_audio) {
        auto syncAetherDsp = [this, w] {
            if (!m_audio) return;
            const bool active = m_audio->nr2Enabled() || m_audio->nr4Enabled()
                             || m_audio->mnrEnabled()
                             || m_audio->dfnrEnabled() || m_audio->rn2Enabled()
                             || m_audio->nvAfxEnabled() || m_audio->nnrEnabled();
            w->setAetherDspActive(active);
        };
        connect(m_audio, &AudioEngine::nr2EnabledChanged,  w, [syncAetherDsp](bool){ syncAetherDsp(); });
        connect(m_audio, &AudioEngine::nr4EnabledChanged,  w, [syncAetherDsp](bool){ syncAetherDsp(); });
        connect(m_audio, &AudioEngine::mnrEnabledChanged,  w, [syncAetherDsp](bool){ syncAetherDsp(); });
        connect(m_audio, &AudioEngine::dfnrEnabledChanged, w, [syncAetherDsp](bool){ syncAetherDsp(); });
        connect(m_audio, &AudioEngine::rn2EnabledChanged,  w, [syncAetherDsp](bool){ syncAetherDsp(); });
        connect(m_audio, &AudioEngine::nvAfxEnabledChanged, w, [syncAetherDsp](bool){ syncAetherDsp(); });
        connect(m_audio, &AudioEngine::nnrEnabledChanged,   w, [syncAetherDsp](bool){ syncAetherDsp(); });
        syncAetherDsp();  // apply current state to this freshly-wired slice
    }

    // AetherTX button on the per-slice DSP tab — toggles the Aetherial
    // Audio Channel Strip, matching the existing menu / chain entry points.
    connect(w, &VfoWidget::aetherVoiceRequested,
            this, &MainWindow::toggleAetherialStrip);

    // Per-slice VFO marker style (#1526): push user's saved line thickness and
    // filter-edge visibility preferences to this slice's overlay whenever they
    // change. Also fires once on setSlice() below to apply loaded defaults.
    connect(w, &VfoWidget::markerStyleChanged, this,
            [this, sliceId](int markerWidth, bool hideEdges) {
        auto* sl = m_radioModel.slice(sliceId);
        if (!sl) return;
        if (auto* sw = spectrumForSlice(sl))
            sw->setSliceOverlayMarkerStyle(sliceId, markerWidth, hideEdges);
    });

    // Adaptive RX filter (RFC #3878): show/hide this slice's floor-level edge
    // markers on its panadapter overlay as the feature is toggled.
    connect(s, &SliceModel::adaptiveFilterEnabledChanged, this,
            [this, sliceId](bool on) {
        auto* sl = m_radioModel.slice(sliceId);
        if (!sl) return;
        if (auto* sw = spectrumForSlice(sl))
            sw->setSliceOverlayAdaptive(sliceId, on);
    });
    // ...and the green/red status ball follows the live-fit (active) state.
    connect(s, &SliceModel::adaptiveActiveChanged, this,
            [this, sliceId](bool active) {
        auto* sl = m_radioModel.slice(sliceId);
        if (!sl) return;
        if (auto* sw = spectrumForSlice(sl))
            sw->setSliceOverlayAdaptiveActive(sliceId, active);
    });

    // Pan re-apply after NR mono-mix (#1460, #1796): keep AudioEngine in sync
    // with the active Flex-backed slice's radio-side pan value. Kiwi-backed
    // slices update their own external source pan via
    // updateKiwiSdrVirtualAudioControlsForSlice().
    connect(s, &SliceModel::audioPanChanged, this, [this](int) {
        syncFlexRxPanToAudioEngine();
    });
    connect(s, &SliceModel::rxAntennaChanged, this, [this, sliceId](const QString&) {
        if (auto* sl = m_radioModel.slice(sliceId)) {
            if (auto* sw = spectrumForSlice(sl)) {
                sw->reacquireNoiseFloorLock();
            }
        }
    });
    connect(w, &VfoWidget::autoSqlMarginDbChanged,
            this, [this, s](int marginDb) {
        if (m_panStack) {
            for (PanadapterApplet* applet : m_panStack->allApplets()) {
                if (!applet || !applet->spectrumWidget()) {
                    continue;
                }
                applet->spectrumWidget()->setAutoSqlMarginDb(marginDb);
            }
        } else if (SpectrumWidget* sw = spectrumForSlice(s)) {
            sw->setAutoSqlMarginDb(marginDb);
        }
        updateKiwiSdrVirtualReceiverControlsForSlice(s);
        syncActiveSliceSquelchLineToSpectrums();
    });

    // Wire slice data into widget
    w->setRadioModel(&m_radioModel);
    w->setSlice(s);
    w->setAntennaList(m_radioModel.antennaList());
    w->setTransmitModel(&m_radioModel.transmitModel());
    applyTuningIndicator(); // a new or moved flag of the active slice gets the bar
    applyZeroBeatAvailability();
}

void MainWindow::applyTuningIndicator()
{
    TuningIndicatorBar* target = nullptr;
    if (m_tuningIndicator) {
        SliceModel* s = m_radioModel.slice(m_tuningIndicator->sliceId());
        SpectrumWidget* sw = s ? spectrumForSlice(s) : nullptr;
        if (VfoWidget* vfo = sw ? sw->vfoWidget(s->sliceId()) : nullptr) {
            target = vfo->tuningIndicatorBar();
        }
    }
    // Only the active slice's flag shows the bar: the model reads that slice's audio.
    if (m_tuningBarShown && m_tuningBarShown != target) {
        m_tuningBarShown->setReading({});
    }
    m_tuningBarShown = target;
    if (target) {
        target->setReading(m_tuningIndicator->reading());
    }
}

void MainWindow::applyZeroBeatAvailability()
{
    // Same test as the zeroBeatRequested handler: no decoder pitch, no retune.
    QString reason;
    if (m_cwDecoder.estimatedPitch() <= 0.0f) {
        if (!CwDecodeSettings::rxEnabled()) {
            reason = tr("Zero Beat needs the CW decoder: Decode RX is off in Radio Setup → Phone & CW");
        } else if (!m_cwDecoder.isRunning()) {
            reason = tr("Zero Beat needs the CW decoder, which is closed; "
                        "change the mode away from CW and back to reopen it");
        } else {
            reason = tr("Zero Beat needs a CW tone; the decoder has not measured one yet");
        }
    }
    // Zero Beat acts on the active slice only, so only that flag is told.
    SliceModel* s = activeSlice();
    SpectrumWidget* sw = s ? spectrumForSlice(s) : nullptr;
    VfoWidget* target = sw ? sw->vfoWidget(s->sliceId()) : nullptr;
    // A reconnect can reclaim the same flag without another sliceAdded.
    // Keep its reason while the slice is temporarily outside the live map.
    if (!target) {
        return;
    }
    if (m_zeroBeatFlag && m_zeroBeatFlag != target) {
        m_zeroBeatFlag->setZeroBeatUnavailableReason({});
    }
    m_zeroBeatFlag = target;
    target->setZeroBeatUnavailableReason(reason);
}

// wireActiveVfoSignals removed — NR2/RN2 are now wired permanently
// in wireVfoWidget() so connections survive focus switches (#227).


// ─── One-shot meter wiring (#3351 Phase 2a) ─────────────────────────────────
//
// Extracted verbatim from the constructor: MeterModel → S-Meter / Tuner /
// MTR / HLTH / TX applet routing. Runs once at construction; kept in this
// TU with the rest of the model→UI wiring.

SharedTxMeterSelection MainWindow::sharedTxMeterSelection()
{
    int maxWatts = m_radioModel.transmitModel().maxPowerLevel();
    if (m_radioModel.model().startsWith("AU-") && maxWatts <= 100) {
        maxWatts = 500;
    }
    const bool amplifierActive = m_radioModel.amplifier().present()
        && m_radioModel.amplifier().operate();
    const bool kpa500Active = m_kpa500Conn.hasLiveTxMeters();
    return selectSharedTxMeters(maxWatts, amplifierActive, kpa500Active,
                                m_kat500Model.ampKeyBlockConfirmed(),
                                m_kxpa100Association && m_kxpa100Association->associated()
                                    && m_kxpa100Model.amplifierMeterEligible(),
                                m_passiveAmpModel.estimating(),
                                static_cast<int>(std::ceil(m_passiveAmpModel.meterScaleOnBand())),
                                static_cast<int>(std::ceil(m_passiveAmpModel.nominalOnBand())));
}

void MainWindow::updatePassiveAmpMeterQualifier()
{
    if (!m_appletPanel) {
        return;
    }
    TxPowerQualifier qualifier = TxPowerQualifier::None;
    if (sharedTxMeterSelection().source == SharedTxMeterSource::PassiveAmplifier) {
        qualifier = TxPowerQualifier::Estimated;
    }
    m_appletPanel->setMeterTxPowerQualifier(qualifier);
}

// One owner for amplifier TX meters on the shared readouts (S-Meter,
// cross-needle, TMate2). The radio relay and port-9008 status agree within
// 0.05 dB but run at different rates (meter packets vs 5 Hz poll), so the relay
// wins while fresh and the socket takes over ~1 s after it stops; otherwise the
// S-Meter would jitter between them.
void MainWindow::applyAmpTxMeters(float watts, float swr, bool fromRelay, bool swrMeasured)
{
    if (sharedTxMeterSelection().source != SharedTxMeterSource::Amplifier) {
        return;
    }
    if (fromRelay) {
        m_ampRelayTxStamp.restart();
    } else if (m_ampRelayTxStamp.isValid()
                   && m_ampRelayTxStamp.elapsed() < kRelayMeterFreshnessMs) {
        // Dropped, not applied-then-overwritten: applying it first is what
        // made the needle visibly step back to the slower sample.
        return;
    }

    m_appletPanel->setMeterTxValues(watts, swr, swrMeasured);
#ifdef HAVE_HIDAPI
    m_tmate2TxWatts = watts;
    if (m_radioModel.transmitModel().isTransmitting()) {
        updateTMate2Display();
        updateTMate2Indicators();
    }
#endif
}

void MainWindow::openPowerGeniusSetup()
{
    const auto radios = [this]() {
        QStringList serials{m_radioModel.chassisSerial()}; // not discovered when remote
        for (const RadioInfo& radio : m_discovery.discoveredRadios()) {
            serials.append(radio.serial);
        }
        return serials;
    };
    const auto transmitting = [this]() {
        return m_radioModel.isRadioTransmitting() || m_radioModel.transmitModel().isTransmitting();
    };
    PowerGeniusSetupDialog::open(&m_pgxlConn, radios, transmitting, this);
}

void MainWindow::wireMeters()
{
    auto* relativeTimer = new QTimer(this);
    relativeTimer->setInterval(100);
    const auto updateKpa500Drive = [this] {
        if (m_appletPanel && m_appletPanel->kpa500Applet()) {
            m_appletPanel->kpa500Applet()->updateRadioDrive(
                m_radioModel.meterModel(), m_radioModel.isConnected());
        }
    };
    // Poll even without meter packets so an expired radio reading clears in AMP mode too.
    connect(relativeTimer, &QTimer::timeout, this, updateKpa500Drive);
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, updateKpa500Drive);
    updateKpa500Drive();
    connect(relativeTimer, &QTimer::timeout, this, [this] {
        if (!m_appletPanel) { return; }
        auto* meter = m_appletPanel->sMeterWidget();
        const auto& meters = m_radioModel.meterModel();
        const MeterDef* def = meters.meterDef(meters.findMeter("SLC", "LEVEL", m_activeSliceId));
        if ((def && def->unit == "dBFS") || meter->relativeLevel()) {
            meter->setRelativeLevel(meters.relativeLevelForSlice(m_activeSliceId), m_activeSliceId,
                def ? def->unavailableReason : QString());
        }
    });
    relativeTimer->start();
    // ── S-Meter: MeterModel → SMeterWidget (active slice only) ─────────────
    connect(&m_radioModel.meterModel(), &MeterModel::sLevelChanged,
            this, [this](int sliceIndex, float dbm) {
        if (sliceIndex == m_activeSliceId
            && (!m_kiwiSdrManager
                || m_kiwiSdrManager
                       ->assignedProfileForSlice(sliceIndex).isEmpty())) {
            deferReceivePresentation(
                ReceivePresentationSource::Flex,
                ReceivePresentationSurface::Meter,
                [this, sliceIndex, dbm]() {
                    if (!m_appletPanel
                        || sliceIndex != m_activeSliceId
                        || (m_kiwiSdrManager
                            && !m_kiwiSdrManager
                                    ->assignedProfileForSlice(sliceIndex)
                                    .isEmpty())) {
                        return;
                    }
                    m_appletPanel->sMeterWidget()->setLevel(dbm);
#ifdef HAVE_HIDAPI
                    m_tmate2SmeterDbm = dbm;
                    updateTMate2Display();
                    updateTMate2Indicators();
#endif
                },
                QString::number(sliceIndex));
        }
    });
    // Symmetric with the amp-side guard at line ~3654 and the PGXL TCP path
    // at line ~3525: in OPERATE the amp owns the analog S-Meter, so drop the
    // exciter sample here to stop the alternating-writer pulse where exciter
    // (~100 W) and amp (~1500 W) values race into the same widget. (#2927)
    connect(&m_radioModel.meterModel(), &MeterModel::txMetersChanged,
            this, [this](float fwd, float swr, bool swrValid) {
        m_passiveAmpModel.setRadioForward(fwd, swr, swrValid);
        if (sharedTxMeterSelection().source == SharedTxMeterSource::Amplifier
            || sharedTxMeterSelection().source == SharedTxMeterSource::Kxpa100) {
            return;
        }
        if (sharedTxMeterSelection().source == SharedTxMeterSource::PassiveAmplifier) {
            // The radio's forward power drives the amplifier. Its SWR is the
            // amplifier input's; the S-Meter shows none under the qualifier.
            const PassiveAmpTxReadings tx = passiveAmpTxReadings(
                m_passiveAmpModel, fwd, m_radioModel.meterModel().fwdPowerInstant());
            m_appletPanel->setStandardRadioMeterTxValues(
                tx.displayWatts, tx.swrQualifyingWatts, swrValid ? swr : 1.0f, swrValid);
#ifdef HAVE_HIDAPI
            m_tmate2TxWatts = tx.tmate2Watts;
            if (m_radioModel.transmitModel().isTransmitting()) {
                updateTMate2Display();
                updateTMate2Indicators();
            }
#endif
            return;
        }
        // Absent SWR is forwarded as 1.0: RadioSwrValidityFilter downstream
        // reads <1.0 WITH forward power as the radio's over-range sentinel
        // and would peg the S-meter full-scale on a matched antenna (#4536
        // review, blocker 2). 1.0 is the meter's rest position.
        m_appletPanel->setStandardRadioMeterTxValues(
            fwd, m_radioModel.meterModel().fwdPowerInstant(),
            swrValid ? swr : 1.0f, swrValid);
#ifdef HAVE_HIDAPI
        m_tmate2TxWatts = fwd;
        if (m_radioModel.transmitModel().isTransmitting()) {
            updateTMate2Display();
            updateTMate2Indicators();
        }
#endif
    });
    connect(&m_radioModel.meterModel(),
            &MeterModel::directionalPowerMetersChanged,
            this, [this](float fwd, float reflected, float swr,
                         bool swrValid, bool reflectedPowerMeasured) {
        if (sharedTxMeterSelection().source == SharedTxMeterSource::Amplifier
            || sharedTxMeterSelection().source == SharedTxMeterSource::Kxpa100) {
            return;
        }
        if (sharedTxMeterSelection().source == SharedTxMeterSource::PassiveAmplifier) {
            // The radio's SWR is the amplifier input's and says nothing about
            // the antenna, so no reflected needle is derived from it.
            m_appletPanel->setCrossNeedleDirectionalValues(
                passiveAmpCrossNeedleWatts(m_passiveAmpModel, fwd), 0.0f, 1.0f, false);
            return;
        }
        // The cross-needle already clamps sub-1.0 values to 1.0 (its rest
        // position); absent maps there explicitly rather than by accident.
        m_appletPanel->setCrossNeedleDirectionalValues(
            fwd, reflected, swrValid ? swr : 1.0f, reflectedPowerMeasured);
    });
    // The S-meter's TX "Level" face reads the first argument: MICPEAK on a
    // radio that publishes no MIC meter (HL2).
    connect(&m_radioModel.meterModel(), &MeterModel::micMetersChanged,
            m_appletPanel->sMeterWidget(),
            [this](float micLevel, float compLevel, float micPeak, float compPeak) {
        const MeterModel& meters = m_radioModel.meterModel();
        // As the P/CW compression gauge: a FLEX-8000 can publish a pegged
        // COMPPEAK while receiving or with the processor off.
        const bool compressing = m_radioModel.isRadioTransmitting()
            && m_radioModel.transmitModel().speechProcessorEnable();
        m_appletPanel->sMeterWidget()->setMicMeters(
            meters.transmitLevelFaceValue(micLevel, micPeak),
            compLevel, micPeak, compressing ? compPeak : 0.0f);
    });
    // ── S-Meter: the ALC, Id and Vd scales ─────────────────────────────────
    connect(&m_radioModel.meterModel(), &MeterModel::alcValueChanged,
            m_appletPanel->sMeterWidget(), [this](float value, const QString& unit) {
        SMeterWidget* meter = m_appletPanel->sMeterWidget();
        // On receive a FLEX-8000's ALC meter idles near full scale.
        if (unit.isEmpty() || !m_radioModel.isRadioTransmitting()) {
            meter->setAlc(std::nullopt);
            return;
        }
        // swAlc() puts either unit on the P/CW ALC gauge's -20..0 range.
        const float fraction = 1.0f + m_radioModel.meterModel().swAlc() / 20.0f;
        const bool percent = unit.compare(QLatin1String("Percent"), Qt::CaseInsensitive) == 0;
        meter->setAlc(qBound(0.0f, fraction, 1.0f),
                      QStringLiteral("%1 %2").arg(value, 0, 'f', 0)
                          .arg(percent ? QStringLiteral("%") : unit));
    });
    connect(&m_radioModel.meterModel(), &MeterModel::paCurrentChanged,
            m_appletPanel->sMeterWidget(), [this](float amps) {
        m_appletPanel->sMeterWidget()->setPaCurrent(amps);
    });
    // A radio on its own battery, such as an IC-705 at 7.4 V, is below the
    // 10 V foot of the usual Vd scale. A reading near zero is no reading. Once
    // low, it takes 10.5 V to go back, so a supply near the edge does not flip it.
    const auto onLowRail = [this]() {
        const MeterModel& meters = m_radioModel.meterModel();
        return meters.hasSupplyVoltage() && meters.supplyVolts() > 1.0f
            && meters.supplyVolts()
                < (m_appletPanel->sMeterWidget()->scaleSupport().voltageLow == 6.0f ? 10.5f : 9.5f);
    };
    const auto updateScaleSupport = [this, onLowRail]() {
        const MeterModel& meters = m_radioModel.meterModel();
        MeterScaleSupport support;
        if (m_radioModel.isConnected()) {
            // The capabilities, not the meters' existence, for Id and Vd: a
            // radio can define PACURRENT and still not report it usably.
            const RadioCapabilities caps = m_radioModel.backendCapabilities();
            support.compression = meters.hasCompressionMeter();
            support.alc = meters.hasAlcMeter();
            support.alcInDbfs = meters.alcUnit().compare(QLatin1String("dBFS"), Qt::CaseInsensitive) == 0;
            support.current = caps.hasPaCurrentTelemetry;
            support.voltage = caps.hasSupplyVoltageTelemetry;
            const MeterDef* current =
                meters.meterDef(meters.findMeter(QStringLiteral("RAD"), QStringLiteral("PACURRENT")));
            if (support.current && current && current->high > 0.0) {
                support.currentFullScaleAmps = static_cast<float>(current->high);
            }
            const MeterDef* voltage =
                meters.meterDef(meters.findMeter(QStringLiteral("RAD"), QStringLiteral("+13.8A")));
            if (support.voltage && voltage && voltage->high > 20.0
                && std::isfinite(voltage->high)) {
                // A high-voltage PA, such as the IC-7851's 48 V rail.
                support.voltageHigh = static_cast<float>(voltage->high);
                support.voltageLow = support.voltageHigh - 12.0f;
            } else if (support.voltage) {
                if (voltage && voltage->high > support.voltageHigh && voltage->high <= 20.0) {
                    support.voltageHigh = std::floor(static_cast<float>(voltage->high));
                }
                if (onLowRail()) {
                    support.voltageLow = 6.0f;
                }
            }
        }
        SMeterWidget* meter = m_appletPanel->sMeterWidget();
        meter->setScaleSupport(support);
        // A reading cannot outlive its meter, and a removal signals no value.
        if (!meters.hasPaCurrent()) {
            meter->setPaCurrent(std::nullopt);
        }
        if (!meters.hasSupplyVoltage()) {
            meter->setPaVoltage(std::nullopt);
        }
    };
    // The unit is the transmit slice's, which can be known after the definitions.
    connect(&m_radioModel.meterModel(), &MeterModel::alcValueChanged,
            m_appletPanel->sMeterWidget(), [this, updateScaleSupport](float, const QString& unit) {
        const bool dbfs = unit.compare(QLatin1String("dBFS"), Qt::CaseInsensitive) == 0;
        if (dbfs != m_appletPanel->sMeterWidget()->scaleSupport().alcInDbfs) {
            updateScaleSupport();
        }
    });
    connect(&m_radioModel.meterModel(), &MeterModel::hwTelemetryChanged,
            m_appletPanel->sMeterWidget(),
            [this, onLowRail, updateScaleSupport](float, float volts) {
        const MeterScaleSupport& shown = m_appletPanel->sMeterWidget()->scaleSupport();
        if (shown.voltageHigh <= 20.0f && onLowRail() != (shown.voltageLow == 6.0f)) {
            updateScaleSupport();
        }
        // Also emitted for PA temperature alone, with no voltage behind it.
        m_appletPanel->sMeterWidget()->setPaVoltage(
            m_radioModel.meterModel().hasSupplyVoltage() ? std::optional(volts) : std::nullopt);
    });
    connect(&m_radioModel.meterModel(), &MeterModel::meterDefinitionChanged,
            this, updateScaleSupport);
    connect(&m_radioModel.meterModel(), &MeterModel::meterRemoved, this, updateScaleSupport);
    connect(&m_radioModel.meterModel(), &MeterModel::metersCleared, this,
            [this, updateScaleSupport]() {
        m_appletPanel->sMeterWidget()->setAlc(std::nullopt);
        m_appletPanel->sMeterWidget()->setPaCurrent(std::nullopt);
        m_appletPanel->sMeterWidget()->setPaVoltage(std::nullopt);
        updateScaleSupport();
    });
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, updateScaleSupport);
    connect(&m_radioModel, &RadioModel::infoChanged, this, updateScaleSupport);
    connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            m_appletPanel, &AppletPanel::setMeterTransmitting);

    // ── Tuner: MeterModel TX meters → TunerApplet gauges ────────────────
    // Use TGXL-specific meters when available (disambiguated from PGXL by handle)
    connect(&m_radioModel.meterModel(), &MeterModel::tgxlMetersChanged,
            m_appletPanel->tunerApplet(), &TunerApplet::setRadioMeters);
    // txMetersChanged is not connected to TunerApplet (exciter power would
    // overwrite TGXL readings). The port-9010 status (TunerApplet::setTunerModel)
    // carries the same readings; each feed is stamped and the relay wins while
    // fresh, since the socket is polled at 1 Hz (#625).
    m_appletPanel->tunerApplet()->setTunerModel(&m_radioModel.tunerModel());
    m_appletPanel->tunerApplet()->setMeterModel(&m_radioModel.meterModel());

    m_tgxlTxController = new TgxlTxController(&m_radioModel, &m_radioModel.tunerModel(), this);
    connect(m_appletPanel->tunerApplet(), &TunerApplet::carrierTuneRequested, this, [this]() {
        if (!m_tgxlTxController) {
            return;
        }
        const std::shared_ptr<TxController> controller = m_radioModel.localTxController();
        const TxController::Input input = controller
            ? controller->captureProgram(TxController::Activity::Tune)
            : TxController::Input{};
        (void)m_tgxlTxController->start(input);
    });
    connect(m_appletPanel->tunerApplet(), &TunerApplet::carrierTuneCancelRequested, this, [this]() {
        if (m_tgxlTxController) {
            m_tgxlTxController->cancel();
        }
    });
    connect(m_tgxlTxController, &TgxlTxController::busyChanged,
            m_appletPanel->tunerApplet(), &TunerApplet::setCarrierTuneActive);
    connect(m_tgxlTxController, &TgxlTxController::cancelStarted,
            m_appletPanel->tunerApplet(), &TunerApplet::notifyCarrierTuneCanceled);
    connect(m_tgxlTxController, &TgxlTxController::noticeRaised,
            m_appletPanel->tunerApplet(), &TunerApplet::showCarrierTuneNotice);
    for (QPushButton* tuneBtn : m_appletPanel->tunerApplet()->tuneButtons()) {
        registerTxKeyingAction(tuneBtn, [this](const std::shared_ptr<TxController>& controller,
            const QString& action, const QString&) -> TxKeyingAction::Prepared {
            auto* tuner = m_appletPanel ? m_appletPanel->tunerApplet() : nullptr;
            if (!tuner || !controller || !controller->belongsTo(&m_radioModel)
                || (action != QLatin1String("click") && action != QLatin1String("toggle"))) {
                return {};
            }
            if (tuner->isTuneBusy()) {
                // Fix STOP intent at preparation: if the tune finishes before
                // the deferred action runs, this must never start a new tune.
                const QPointer<TunerApplet> guardedTuner(tuner);
                return [guardedTuner]() {
                    if (guardedTuner && guardedTuner->isTuneBusy()) {
                        guardedTuner->activateTuneControl();
                    }
                };
            }
            if (!tuner->usesCarrierTune()) {
                // Legacy TGXL autotune (radio-relayed or TGXL-interlock PTT)
                // has no TxController-scoped admission/revocation yet; refuse
                // bridge starts on that path until it has an owner.
                return {};
            }
            const TxController::Input input = controller->captureProgram(TxController::Activity::Tune);
            return [this, input]() {
                if (m_tgxlTxController) {
                    (void)m_tgxlTxController->start(input);
                }
            };
        });
    }

    // ── Tuner: what is feeding port A ───────────────────────────────────
    // The TGXL's status says nothing about each port's source, so the
    // expanded front-panel presentation gets it from the radio this client
    // is connected to. The model names the port; the frequency follows the
    // TX slice via refreshTunerPortFrequency() (see onSliceAdded).
    {
        auto* tuner = m_appletPanel->tunerApplet();
        auto pushModelName = [this, tuner]() {
            tuner->setRadioModelName(m_radioModel.model());
        };
        connect(&m_radioModel, &RadioModel::infoChanged, this, pushModelName);
        connect(&m_radioModel, &RadioModel::connectionStateChanged, this,
                [this, tuner, pushModelName](bool connected) {
                    tuner->setRadioConnected(connected);
                    pushModelName();
                    refreshTunerPortFrequency();
                });
        pushModelName();
        tuner->setRadioConnected(m_radioModel.isConnected());
        refreshTunerPortFrequency();
    }

    // Show/hide TUNE button + applet based on TGXL presence
    connect(&m_radioModel.tunerModel(), &TunerModel::presenceChanged,
            m_appletPanel, &AppletPanel::setTunerVisible);
    connect(&m_radioModel.tunerModel(), &TunerModel::presenceChanged,
            this, [this](bool present) {
        m_tgxlContainer->setVisible(present);
        m_tgxlSeparator->setVisible(present);
        updateStatusBarMinimumWidth();
        // Auto-connect/disconnect direct TGXL connection for manual relay control (#469)
        if (present) {
            const AppSettings& settings = AppSettings::instance();
            QString ip = settings.value("TGXL_ManualIp", "").toString().trimmed();
            const quint16 port = ip.isEmpty() ? 9010
                : static_cast<quint16>(settings.value("TGXL_ManualPort", "9010").toInt());
            if (ip.isEmpty()) {
                ip = m_radioModel.tunerModel().tgxlIp();
            }
            if (!ip.isEmpty() && !m_tgxlConn.isConnected()
                && PeripheralSettings::autoConnect(QStringLiteral("tgxl"))) {
                if ((!m_tgxlConn.isConnecting() || m_tgxlConn.isRetryingElsewhere(ip, port))
                    && !m_tgxlConn.isAuthBlocked()) {
                    m_tgxlConn.autoConnectToTgxl(ip, port);
                }
            }
        } else if (AppSettings::instance().value("TGXL_ManualIp", "").toString().trimmed().isEmpty()
                   && !m_tgxlConn.isRestartExpected()) { // a restarting tuner comes back
            m_tgxlConn.disconnect();
        }
    });
    // Apply auto-reconnect setting at startup so it's active before any connection is made
    {
        const bool ar = PeripheralSettings::autoReconnect();
        m_tgxlConn.setAutoReconnect(ar);
        m_pgxlConn.setAutoReconnect(ar);
        m_antennaGenius.setAutoReconnect(ar);
        m_acomConn.setAutoReconnect(ar);
        m_speConn.setAutoReconnect(ar);
        m_vkampConn.setAutoReconnect(ar);
        m_kpa1500Conn.setAutoReconnect(ar);
        m_rfkitConn.setAutoReconnect(ar);
        m_omPowerConn.setAutoReconnect(ar);
        m_trioModel.setAutoReconnect(ar);
        m_lpMeterConn.setAutoReconnect(ar);
        m_lp500Conn.setAutoReconnect(ar);
        m_kpa500Conn.setAutoReconnect(
            ar && PeripheralSettings::autoConnect(QStringLiteral("kpa500")));
        m_kat500Model.setAutoReconnect(ar && PeripheralSettings::autoConnect(QStringLiteral("kat500")));
        m_kxpa100Model.setAutoReconnect(ar && PeripheralSettings::autoConnect(QStringLiteral("kxpa100")));
    }

    // Wire TgxlConnection to TunerModel
    m_radioModel.tunerModel().setDirectConnection(&m_tgxlConn);
    // Ordinary peripherals connect immediately. An AUTH greeting alone asks
    // the OS vault; the attempt token discards replies to an abandoned socket.
    connect(&m_tgxlConn, &TgxlConnection::authCodeRequired, this,
            [this](quint64 attempt) {
        PeripheralAuthStore::load(PeripheralAuthStore::Device::Tgxl,
            PeripheralAuthStore::endpoint(m_tgxlConn.attemptHost(), m_tgxlConn.peerAddress(), m_tgxlConn.peerPort()), this,
            [this, attempt](const PeripheralAuthStore::LoadResult& result) {
                m_tgxlConn.setAuthCodeForAttempt(attempt, result.code,
                    result.status == PeripheralAuthStore::LoadStatus::Unavailable);
            });
    });
    connect(&m_pgxlConn, &PgxlConnection::authCodeRequired, this,
            [this](quint64 attempt) {
        PeripheralAuthStore::load(PeripheralAuthStore::Device::Pgxl,
            PeripheralAuthStore::endpoint(m_pgxlConn.attemptHost(), m_pgxlConn.peerAddress(), m_pgxlConn.peerPort()), this,
            [this, attempt](const PeripheralAuthStore::LoadResult& result) {
                m_pgxlConn.setAuthCodeForAttempt(attempt, result.code,
                    result.status == PeripheralAuthStore::LoadStatus::Unavailable);
            });
    });
    connect(&m_antennaGenius, &AntennaGeniusModel::authCodeRequired, this,
            [this](quint64 attempt) {
        PeripheralAuthStore::load(PeripheralAuthStore::Device::AntennaGenius,
            PeripheralAuthStore::endpoint(m_antennaGenius.attemptHost(), m_antennaGenius.peerAddress(), m_antennaGenius.peerPort()), this,
            [this, attempt](const PeripheralAuthStore::LoadResult& result) {
                m_antennaGenius.setAuthCodeForAttempt(attempt, result.code,
                    result.status == PeripheralAuthStore::LoadStatus::Unavailable);
            });
    });
    // Persist a newly entered code only after an AUTH reply accepts it.
    // A rejected typo must not replace a previously working keychain entry.
    const auto saveAcceptedCode = [this](PeripheralAuthStore::Device device,
                                         const QString& endpoint, const QString& code) {
        PeripheralAuthStore::save(device, endpoint, code, this, [this](bool ok) {
            if (!ok && PeripheralAuthStore::persistentStoreAvailable()) {
                statusBar()->showMessage(
                    tr("Authorization code could not be saved; it works for this session only."),
                    15000);
            }
        });
    };
    connect(&m_tgxlConn, &TgxlConnection::authCodeAccepted, this,
            [this, saveAcceptedCode](const QString& code) {
        saveAcceptedCode(PeripheralAuthStore::Device::Tgxl,
            PeripheralAuthStore::endpoint(m_tgxlConn.attemptHost(), m_tgxlConn.peerAddress(), m_tgxlConn.peerPort()), code);
    });
    connect(&m_pgxlConn, &PgxlConnection::authCodeAccepted, this,
            [this, saveAcceptedCode](const QString& code) {
        saveAcceptedCode(PeripheralAuthStore::Device::Pgxl,
            PeripheralAuthStore::endpoint(m_pgxlConn.attemptHost(), m_pgxlConn.peerAddress(), m_pgxlConn.peerPort()), code);
    });
    connect(&m_antennaGenius, &AntennaGeniusModel::authCodeAccepted, this,
            [this, saveAcceptedCode](const QString& code) {
        saveAcceptedCode(PeripheralAuthStore::Device::AntennaGenius,
            PeripheralAuthStore::endpoint(m_antennaGenius.attemptHost(), m_antennaGenius.peerAddress(), m_antennaGenius.peerPort()), code);
    });
    const auto showBlockedConnection = [this](const QString& device,
                                               const QString& reason, bool blocked) {
        if (blocked) {
            statusBar()->showMessage(device + ": " + reason, 15000);
        }
    };
    connect(&m_tgxlConn, &TgxlConnection::connectionFailed, this,
            [this, showBlockedConnection](const QString& reason) {
        const bool blocked = m_tgxlConn.isAuthBlocked();
        if (blocked) {
            m_appletPanel->tunerApplet()->setDirectFailureReason(reason);
        }
        showBlockedConnection("TGXL", reason, blocked);
    });
    connect(&m_pgxlConn, &PgxlConnection::connectionFailed, this,
            [this, showBlockedConnection](const QString& reason) {
        const bool blocked = m_pgxlConn.isAuthBlocked();
        if (blocked) {
            m_appletPanel->ampApplet()->setDirectFailureReason(reason);
        }
        showBlockedConnection("PGXL", reason, blocked);
    });
    connect(&m_antennaGenius, &AntennaGeniusModel::connectionError, this,
            [this, showBlockedConnection](const QString& reason) {
        const QString device = AntennaGeniusModel::isShackSwitch(m_antennaGenius.connectedDevice())
            ? QStringLiteral("ShackSwitch") : QStringLiteral("Antenna Genius");
        showBlockedConnection(device, reason, m_antennaGenius.isAuthBlocked());
    });
    connect(&m_tgxlConn, &TgxlConnection::authBlockCleared, this, [this]() {
        m_appletPanel->tunerApplet()->setDirectFailureReason(QString());
    });
    connect(&m_pgxlConn, &PgxlConnection::authBlockCleared, this, [this]() {
        m_appletPanel->ampApplet()->setDirectFailureReason(QString());
    });
    connect(&m_tgxlConn, &TgxlConnection::connected, this, [this]() {
        m_appletPanel->tunerApplet()->setDirectFailureReason(QString());
    });
    // Gear in the TGXL applet's title bar: the same window as Radio Setup's TGXL Setup….
    QPushButton* const tgxlSettings = m_appletPanel->tgxlSettingsButton();
    connect(tgxlSettings, &QPushButton::clicked, this, [this]() {
        TunerGeniusSetupDialog::open(&m_tgxlConn, this);
    });
    const auto updateTgxlSettings = [this, tgxlSettings]() {
        TunerGeniusSetupDialog::updateOpener(tgxlSettings, m_tgxlConn.isConnected(),
                                             m_appletPanel->tunerApplet()->hasRadioRelay());
    };
    connect(&m_tgxlConn, &TgxlConnection::connected, this, updateTgxlSettings);
    connect(&m_tgxlConn, &TgxlConnection::disconnected, this, updateTgxlSettings);
    connect(m_appletPanel->tunerApplet(), &TunerApplet::radioRelayChanged, this, updateTgxlSettings);
    updateTgxlSettings();
    // The light beside its title pulses when the tuner answers, or, through
    // the radio, with the radio's own heartbeat.
    connect(&m_tgxlConn, &TgxlConnection::statusUpdated, m_appletPanel->tunerApplet(),
            [this]() { m_appletPanel->tunerApplet()->noteLinkActivity(true); });
    connect(&m_radioModel, &RadioModel::pingReceived, m_appletPanel->tunerApplet(),
            [this]() { m_appletPanel->tunerApplet()->noteLinkActivity(false); });
    ContainerStatusLight* const tgxlLight = m_appletPanel->tgxlStatusLight();
    tgxlLight->setBlinkEnabled(
        AppSettings::instance().value("HeartbeatBlinkEnabled", "True").toString() == "True");
    connect(m_titleBar, &TitleBar::blinkEnabledChanged, tgxlLight,
            &ContainerStatusLight::setBlinkEnabled);
    // A saved manual address can go stale while the radio still reports the
    // device. When an automatic connect to it never reaches the device, try
    // the radio-reported address once, on the default port, as an alternate:
    // reconnects keep aiming at the manual address. Queued, so the failed
    // socket finishes its error handling before the next attempt starts.
    {
        auto tgxlFallbackTried = std::make_shared<bool>(false);
        auto pgxlFallbackTried = std::make_shared<bool>(false);
        connect(&m_tgxlConn, &TgxlConnection::connected, this,
                [tgxlFallbackTried]() { *tgxlFallbackTried = false; });
        connect(&m_pgxlConn, &PgxlConnection::connected, this,
                [pgxlFallbackTried]() { *pgxlFallbackTried = false; });
        connect(&m_tgxlConn, &TgxlConnection::unreachable, this,
                [this, tgxlFallbackTried](const QString& attemptedHost) {
            if (m_tgxlConn.isConnected() || m_tgxlConn.isConnecting()) return;
            const QString host = peripheralFallbackHost(
                attemptedHost,
                AppSettings::instance().value("TGXL_ManualIp", "").toString(),
                m_radioModel.tunerModel().tgxlIp(),
                m_tgxlConn.isAuthBlocked(), *tgxlFallbackTried);
            if (!host.isEmpty() && m_radioModel.tunerModel().isPresent()
                && PeripheralSettings::autoConnect(QStringLiteral("tgxl"))) {
                *tgxlFallbackTried = true;
                m_tgxlConn.tryAlternateTgxl(host, 9010);
            }
        }, Qt::QueuedConnection);
        connect(&m_pgxlConn, &PgxlConnection::unreachable, this,
                [this, pgxlFallbackTried](const QString& attemptedHost) {
            if (m_pgxlConn.isConnected() || m_pgxlConn.isConnecting()) return;
            const QString host = peripheralFallbackHost(
                attemptedHost,
                AppSettings::instance().value("PGXL_ManualIp", "").toString(),
                m_radioModel.amplifier().ip(),
                m_pgxlConn.isAuthBlocked(), *pgxlFallbackTried);
            if (!host.isEmpty() && m_radioModel.amplifier().present()
                && PeripheralSettings::autoConnect(QStringLiteral("pgxl"))) {
                *pgxlFallbackTried = true;
                m_pgxlConn.tryAlternatePgxl(host, 9008);
            }
        }, Qt::QueuedConnection);
    }
    // OPERATE / STANDBY / BYPASS need a ready direct link or a radio relay.
    // Without either, nothing was sent. Every surface (applet keys, the status-bar
    // cycle, the SWR sweep's bypass) funnels through TunerModel, so one
    // connection announces them all.
    connect(&m_radioModel.tunerModel(), &TunerModel::relayedCommandRefused,
            this, [this](const QString& command) {
        qCWarning(lcDevices) << "TGXL" << command
                             << "refused: no ready direct connection and no FlexRadio relay;"
                             << "nothing was sent";
        showUnsupportedControlNotice(
            tr("TGXL command not sent: no ready direct connection or FlexRadio relay is available."));
    });
    // Same for the PGXL: the per-port block, the state word and the alert
    // channel live in the model rather than being decoded into the applet
    // here, so the applet has one source for them whichever path they arrive
    // on.
    m_radioModel.amplifier().setDirectConnection(&m_pgxlConn);
    m_appletPanel->ampApplet()->setAmpModel(&m_radioModel.amplifier());
    connect(&m_radioModel, &RadioModel::connectionStateChanged,
            m_appletPanel->ampApplet(), &AmpApplet::setRadioConnected);
    m_appletPanel->ampApplet()->setRadioConnected(m_radioModel.isConnected());
    // ACOM deliberately does NOT route through AmpModel — it has its own
    // dedicated AcomApplet talking straight to AcomConnection (commands and
    // telemetry alike), so AmpModel stays 100% PGXL/Flex-relay-only. Wiring
    // ACOM into AmpModel's shared presence signal previously caused the AMP
    // (PGXL) panel to appear whenever ACOM connected, since AmpModel::present()
    // couldn't distinguish "PGXL relayed" from "ACOM direct". See
    // docs/architecture/acom-600s-amplifier-design.md.
    // Also attempt connection when TGXL IP arrives (may come after presence)
    connect(&m_radioModel.tunerModel(), &TunerModel::stateChanged, this, [this]() {
        auto* tuner = &m_radioModel.tunerModel();
        if (tuner->isPresent() && !m_tgxlConn.isConnected()) {
            const AppSettings& settings = AppSettings::instance();
            QString ip = settings.value("TGXL_ManualIp", "").toString().trimmed();
            const quint16 port = ip.isEmpty() ? 9010
                : static_cast<quint16>(settings.value("TGXL_ManualPort", "9010").toInt());
            if (ip.isEmpty()) {
                ip = tuner->tgxlIp();
            }
            if (!ip.isEmpty() && !m_tgxlConn.isAuthBlocked()
                && (!m_tgxlConn.isConnecting() || m_tgxlConn.isRetryingElsewhere(ip, port))
                && PeripheralSettings::autoConnect(QStringLiteral("tgxl"))) {
                m_tgxlConn.autoConnectToTgxl(ip, port);
            }
        }
    });

    // Auto-connect to PGXL when detected
    connect(&m_radioModel.amplifier(), &AmpModel::presenceChanged, this, [this](bool present) {
        if (present && !m_pgxlConn.isConnected()) {
            const AppSettings& settings = AppSettings::instance();
            QString ip = settings.value("PGXL_ManualIp", "").toString().trimmed();
            const quint16 port = ip.isEmpty() ? 9008
                : static_cast<quint16>(settings.value("PGXL_ManualPort", "9008").toInt());
            if (ip.isEmpty()) {
                ip = m_radioModel.amplifier().ip();
            }
            if (!ip.isEmpty() && !m_pgxlConn.isConnecting() && !m_pgxlConn.isAuthBlocked()
                && PeripheralSettings::autoConnect(QStringLiteral("pgxl"))) {
                m_pgxlConn.autoConnectToPgxl(ip, port);
            }
        } else if (!present && AppSettings::instance().value("PGXL_ManualIp", "")
                                      .toString().trimmed().isEmpty()) {
            m_pgxlConn.disconnect();
        }
    });
    // PGXL status → AmpApplet (direct telemetry: vac, vdd, id, temp, hltemp, state, etc.)
    connect(&m_pgxlConn, &PgxlConnection::statusUpdated, this, [this](const QMap<QString, QString>& kvs) {
        QMap<QString, QString> logged = kvs;
        if (logged.contains("authcode")) {
            logged["authcode"] = QStringLiteral("<redacted>");
        }
        qCDebug(lcTuner) << "PGXL status:" << logged;
        auto* amp = m_appletPanel->ampApplet();
        // Heatsink temperatures, in degrees Celsius:
        //   `temp` is the PA heatsink.
        //   `hltemp` is the Harmonic Load heatsink (seen on firmware 3.8.9
        //   and 3.9.8).
        // Two other forms are accepted but have never been seen in a capture:
        // both temperatures packed into `temp` as "PA/HL" (e.g. "30.5/26.5"),
        // and the HL temperature named `tempb`.
        if (kvs.contains("temp")) {
            const QString tv = kvs["temp"];
            const int slash = tv.indexOf('/');
            if (slash >= 0) {
                amp->setPaHeatsinkTemp(tv.left(slash).toFloat());
                amp->setHarmonicLoadHeatsinkTemp(tv.mid(slash + 1).toFloat());
            } else {
                amp->setPaHeatsinkTemp(tv.toFloat());
            }
        }
        if (kvs.contains("hltemp"))
            amp->setHarmonicLoadHeatsinkTemp(kvs["hltemp"].toFloat());
        else if (kvs.contains("tempb"))
            amp->setHarmonicLoadHeatsinkTemp(kvs["tempb"].toFloat());
        if (kvs.contains("id"))
            amp->setDrainCurrent(kvs["id"].toFloat());
        if (kvs.contains("vdd"))
            amp->setDrainVoltage(kvs["vdd"].toFloat());
        if (kvs.contains("vac"))
            amp->setMainsVoltage(kvs["vac"].toInt());
        // The state word is NOT applied here: AmpModel owns it (it also has to
        // derive the per-port keying from it) and the applet follows
        // AmpModel::ampStateChanged on both paths.
        if (kvs.contains("fanmode"))
            amp->setFanMode(kvs["fanmode"]);
        // MEffA is not set here: AmpModel::meffaChanged owns it (with whether
        // the `setup` group is known well enough to write). The `state` word
        // puts the S-Meter in TX mode; values come from directMetersChanged.
        // Gated on the amp being in OPERATE, or STANDBY would force the meters
        // out of TX mode at 5 Hz during barefoot TX (moxChanged is the
        // authoritative edge).
        if (kvs.contains("state")
                && m_radioModel.amplifier().present()
                && m_radioModel.amplifier().operate()) {
            m_appletPanel->setMeterTransmitting(
                kvs.value("state").startsWith("TRANSMIT"));
        }
    });
    // The amp's own forward power and SWR from port-9008 status; AmpModel does
    // the dBm→W and return-loss→SWR conversions. Uses `fwd`, not `peakfwd`,
    // which the device latches without decay (an idle PGXL reported 44.8 dBm);
    // the gauges do their own peak-hold.
    connect(&m_radioModel.amplifier(), &AmpModel::directMetersChanged,
            this, [this](float watts, float swr) {
        m_appletPanel->ampApplet()->setDeviceMeters(watts, swr);
        if (!m_radioModel.amplifier().present()
                || !m_radioModel.amplifier().operate()) {
            // Out of circuit: the barefoot exciter feed owns the scale.
            return;
        }
        applyAmpTxMeters(watts, swr, /*fromRelay=*/false);
    });
    connect(&m_pgxlConn, &PgxlConnection::connected, this, [this]() {
        qDebug() << "PGXL direct connection established, version:" << m_pgxlConn.version();
        m_appletPanel->ampApplet()->setDirectConnected(true);
    });
    connect(&m_pgxlConn, &PgxlConnection::disconnected, this, [this]() {
        m_appletPanel->ampApplet()->setDirectConnected(false);
    });
    // The title bar's connection light pulses with whichever path carries the
    // amplifier: its own replies, or the radio's, as the radio tab's dot does.
    connect(&m_pgxlConn, &PgxlConnection::statusUpdated, m_appletPanel->ampApplet(),
            [this]() { m_appletPanel->ampApplet()->noteLinkActivity(true); });
    connect(&m_radioModel, &RadioModel::pingReceived, m_appletPanel->ampApplet(),
            [this]() { m_appletPanel->ampApplet()->noteLinkActivity(false); });
    ContainerStatusLight* const ampLight = m_appletPanel->ampStatusLight();
    ampLight->setBlinkEnabled(
        AppSettings::instance().value("HeartbeatBlinkEnabled", "True").toString() == "True");
    connect(m_titleBar, &TitleBar::blinkEnabledChanged, ampLight,
            &ContainerStatusLight::setBlinkEnabled);
    // Gear in the PGXL applet's title bar: the same window as Radio Setup's PGXL Setup….
    connect(m_appletPanel->ampSettingsButton(), &QPushButton::clicked,
            this, &MainWindow::openPowerGeniusSetup);
    const auto updateAmpSettings = [this]() {
        PowerGeniusSetupDialog::updateOpener(m_appletPanel->ampSettingsButton(),
                                             m_pgxlConn.isConnected());
    };
    connect(&m_pgxlConn, &PgxlConnection::connected, this, updateAmpSettings);
    connect(&m_pgxlConn, &PgxlConnection::disconnected, this, updateAmpSettings);
    updateAmpSettings();
    // No PGXL telemetry is read from the radio's amplifier status. On a
    // FLEX-8600 (SmartSDR 4.2.20) with a PGXL on firmware 3.9.8, that status
    // carries only ip, model, serial_num, ant and state, both idle and while
    // transmitting. The readings the radio does relay arrive as meters: FWD,
    // RL, DRV, ID and TEMP (see the MeterModel connections below). Vdd, Vac,
    // the Harmonic Load heatsink temperature, fan mode and MEffA are
    // available only over the direct connection. See
    // docs/pgxl-telemetry-source-evidence.md.
    // Fan mode is sent via AmpModel (wired in AmpApplet::setAmpModel), because
    // a `setup` write carries the whole group (see AmpModel::writeSetupGroup)
    // and a fanmode-only write would drop the rest.
    // OPERATE button → standby/operate via the radio's amplifier API
    // (AmpModel::setOperate; no-op without an amp handle) (#4094).
    connect(m_appletPanel->ampApplet(), &AmpApplet::operateToggled, this, [this](bool on) {
        m_radioModel.amplifier().setOperate(on);
    });

    // ── ACOM S-series amplifier — serial or ser2net, no FlexRadio relay ─────
    // See docs/architecture/acom-600s-amplifier-design.md. All signal wiring
    // happens before the startup auto-connect trigger at the bottom of this
    // block — connectSerial() can call onTransportUp() synchronously (unlike
    // connectNetwork(), which waits on the TCP handshake), so wiring after
    // triggering auto-connect would silently miss the first connected()/
    // modelChanged() emission on every app start with a saved serial config.
    connect(&m_acomConn, &AcomConnection::connected, this, [this]() {
        auto* acom = m_appletPanel->acomApplet();
        // Source label from the live transport, not the persisted
        // ConnectionMode setting — the two can diverge (mode combo switched in
        // Radio Setup without a reconnect), which would mislabel an active
        // serial link as "NETWORK". See AcomConnection::sourceLabel().
        acom->setSource(m_acomConn.sourceLabel());
        acom->setConnected(true);
        m_appletPanel->setAcomVisible(true);
    });
    connect(&m_acomConn, &AcomConnection::disconnected, this, [this]() {
        m_appletPanel->acomApplet()->setConnected(false);
        m_appletPanel->setAcomVisible(false);
    });
    connect(m_appletPanel->acomApplet(), &AcomApplet::clearFaultClicked, this, [this]() {
        m_acomConn.clearFaults();
    });
    connect(m_appletPanel->acomApplet(), &AcomApplet::operateToggled, this, [this](bool on) {
        m_acomConn.setOperate(on);
    });
    connect(m_appletPanel->acomApplet(), &AcomApplet::offClicked, this, [this]() {
        m_acomConn.powerOff();
    });

    // Gauge ranges (and the temperature-offset used per telemetry frame below)
    // re-apply every time the effective model changes — at connect ("default"
    // = 600S, our one confirmed model), when a SystemConfig reply confirms a
    // model ("confirmed"), and whenever observed forward power outgrows the
    // current tier ("auto-scaled"). See design doc §6 for why there's no
    // model-selector dropdown driving this instead.
    connect(&m_acomConn, &AcomConnection::modelChanged, this,
            [this](const QString& model, const QString& reason) {
        const auto& spec = AetherSDR::Acom::modelSpec(model);
        auto* acom = m_appletPanel->acomApplet();
        acom->setPowerRange(spec.nominalForwardW, spec.maxForwardW);
        acom->setReflectedRange(spec.nominalReflectedW, spec.maxReflectedW);
        acom->setDiagnosticTooltip(QStringLiteral("Scaled for %1 (%2)").arg(model, reason));
    });
    // SystemConfig (0x11) is one-shot diagnostic info — firmware/serial/the
    // raw amplifierType byte — surfaced so a user with an unrecognized model
    // can report it back to the project (design doc §6's "help us confirm").
    connect(&m_acomConn, &AcomConnection::systemConfigReceived, this,
            [this](const AetherSDR::Acom::SystemConfig& cfg) {
        auto* acom = m_appletPanel->acomApplet();
        const QString modelGuess = AetherSDR::Acom::modelNameForAmplifierType(cfg.amplifierType);
        const QString identity = modelGuess.isEmpty()
            ? QStringLiteral("type %1 (unrecognized)").arg(cfg.amplifierType)
            : modelGuess;
        acom->setDiagnosticTooltip(QStringLiteral(
            "Detected: %1 · FW %2.%3 · S/N %4\nUnrecognized type? Please report it — "
            "see docs/architecture/acom-600s-amplifier-design.md")
            .arg(identity)
            .arg(cfg.fwVersion)
            .arg(cfg.fwSubVersion)
            .arg(cfg.serialNumberHex));
    });

    connect(&m_acomConn, &AcomConnection::telemetryUpdated, this,
            [this](const AetherSDR::Acom::Telemetry& t) {
        auto* acom = m_appletPanel->acomApplet();
        const QString effectiveModel = m_acomConn.currentModel();
        const auto& spec = AetherSDR::Acom::modelSpec(effectiveModel);

        acom->setForwardPower(static_cast<float>(t.forwardPowerW));
        acom->setReflectedPower(static_cast<float>(t.reflectedPowerW));
        acom->setSwr(t.swr_x100 / 100.0f);
        acom->setDrainCurrent(t.id1_mA / 1000.0f);
        acom->setDrainVoltage(t.hv1_x10V / 10.0f);
        acom->setTemp(static_cast<float>(t.paTempRaw) - static_cast<float>(spec.temperatureOffset));
        acom->setBand(AetherSDR::Acom::bandName(t.activeBand));
        acom->setUptime(t.systemClockSec);
        acom->setMode(t.mode);
        acom->setFaultText(t.errorCode == 0xFF
            ? QString()
            : AetherSDR::Acom::errorCodeName(t.errorCode));
        acom->setClearFaultEnabled(t.errorCode != 0xFF);
    });

    // Startup auto-connect from saved Peripherals settings — deliberately
    // last in this block (see the comment above). Unlike PGXL/TGXL (which
    // auto-connect when the *radio* reports their IP), the ACOM has no
    // radio-side presence signal at all — the saved setting is the only
    // trigger there will ever be.
    {
        const QString mode = PeripheralSettings::deviceString("Acom", "ConnectionMode",
#ifdef HAVE_SERIALPORT
            "Serial"
#else
            "Network"
#endif
        );
        if (mode == "Network") {
            const QString ip = PeripheralSettings::deviceString("Acom", "ManualIp");
            const int port = PeripheralSettings::deviceInt("Acom", "ManualPort", 7000);
            if (!ip.isEmpty())
                m_acomConn.connectNetwork(ip, static_cast<quint16>(port));
        }
#ifdef HAVE_SERIALPORT
        else {
            const QString port = PeripheralSettings::deviceString("Acom", "SerialPort");
            if (!port.isEmpty())
                m_acomConn.connectSerial(port);
        }
#endif
    }

    // ── SPE Expert amplifier — serial or ser2net, no FlexRadio relay ────────
    // See docs/architecture/spe-expert-amplifier-design.md. Same structure as
    // the ACOM block above, and the same ordering rule: all signal wiring
    // happens before the startup auto-connect trigger at the bottom, because
    // connectSerial() can call onTransportUp() synchronously.
    connect(&m_speConn, &SpeConnection::connected, this, [this]() {
        auto* spe = m_appletPanel->speApplet();
        // Source label from the live transport, not the persisted
        // ConnectionMode setting — same divergence rationale as ACOM.
        spe->setSource(m_speConn.sourceLabel());
        spe->setConnected(true);
        spe->setPowerOnNote(QString());
        // The original 1K-FA is known from the operator's choice, not from a
        // Status, and ON is pressed precisely while it is off and silent —
        // so its capabilities (ON semantics, no mirror, no ATU SWR) apply
        // now rather than on the first Status. The newer family identifies
        // itself; until it does, the default row applies, so a variant
        // switch never leaves the previous model's state behind.
        const bool legacy =
            m_speConn.activeVariant() == AetherSDR::Spe::Variant::Legacy1k;
        const QString modelId = legacy
            ? QString::fromLatin1(AetherSDR::Spe::Legacy::kModelId) : QString();
        const AetherSDR::Spe::ModelSpec& spec = AetherSDR::Spe::modelSpec(modelId);
        if (legacy) {
            spe->setModelName(spec.displayName);
        }
        spe->setModelCapabilities(spec);
        m_appletPanel->setSpeVisible(true);
    });
    connect(&m_speConn, &SpeConnection::disconnected, this, [this]() {
        m_appletPanel->speApplet()->setConnected(false);
        m_appletPanel->speApplet()->setPowerOnNote(QString());
        m_appletPanel->setSpeVisible(false);
    });
    // Over a network bridge ON can fall short without any error on the wire;
    // say so where the operator pressed it (the log carries the detail).
    connect(&m_speConn, &SpeConnection::powerOnReported, this,
            [this](SpeConnection::PowerOnResult result) {
        QString note;
        switch (result) {
            case SpeConnection::PowerOnResult::NoLineControl:
                note = tr("ON cannot work over this connection: the network"
                          " bridge does not support RFC 2217 line control"
                          " (e.g. a plain serial-to-Ethernet converter)."
                          " Power the amplifier on at its front panel.");
                break;
            case SpeConnection::PowerOnResult::ProxyRefused:
                note = tr("ON sent, but the proxy refused RFC 2217 line"
                          " control, so it may not reach the amplifier.");
                break;
            case SpeConnection::PowerOnResult::Sent:
                break;
        }
        m_appletPanel->speApplet()->setPowerOnNote(note);
    });
    // Poll-silence tracking: with ser2net the TCP link outlives the amp being
    // switched off, so respondingChanged — not disconnected — is what greys
    // the panel out in that topology.
    connect(&m_speConn, &SpeConnection::respondingChanged, this, [this](bool responding) {
        m_appletPanel->speApplet()->setResponding(responding);
        if (responding) {
            m_appletPanel->speApplet()->setPowerOnNote(QString());
        }
    });

    // Model-dependent layout follows the Status ID field — the SPE identifies
    // itself in every status reply, so this fires once on the first poll reply
    // (no auto-ranging heuristics; contrast the ACOM block). The gauge range
    // is NOT set here: modelChanged and statusUpdated are emitted from the same
    // frame, and the statusUpdated handler below derives the level-dependent
    // scale that supersedes the model's HIGH scale anyway.
    connect(&m_speConn, &SpeConnection::modelChanged, this, [this](const QString& modelId) {
        const auto& spec = AetherSDR::Spe::modelSpec(modelId);
        m_appletPanel->speApplet()->setModelName(spec.displayName);
        m_appletPanel->speApplet()->setModelCapabilities(spec);
    });

    connect(&m_speConn, &SpeConnection::statusUpdated, this,
            [this](const AetherSDR::Spe::Status& s) {
        auto* spe = m_appletPanel->speApplet();
        const auto& spec = AetherSDR::Spe::modelSpec(s.id);

        // The power gauge rescales with the selected LOW/MID/HIGH level,
        // exactly like the amplifier's own bar display. The whole axis comes
        // from the protocol layer's model table (Spe::levelGaugeRange) rather
        // than being re-derived here, so a corrected model row moves the bar.
        // setPowerRange no-ops when the level hasn't changed.
        const auto range = AetherSDR::Spe::levelGaugeRange(spec, s.powerLevel);
        spe->setPowerRange(range.nominalW, range.warnW, range.maxW);

        spe->setForwardPower(s.outputPowerW);
        spe->setSwrAnt(s.swrAnt, s.swrEstimated);
        spe->setSwrAtu(s.swrAtu);
        spe->setSupplyVoltage(s.paVoltageV);
        spe->setSupplyCurrent(s.paCurrentA);
        spe->setTemps(s.tempUpper, s.tempLower, s.tempCombiner, spec.hasCombiner);
        spe->setBand(AetherSDR::Spe::bandName(s.bandIndex));
        spe->setAntenna(s.txAntenna, s.atuState);
        spe->setInputPort(s.input);
        spe->setPowerLevel(AetherSDR::Spe::powerLevelName(s.powerLevel, spec));
        spe->setMode(s.operate, s.transmitting);

        // One banner for both severity tiers, alarms first. The original
        // 1K-FA reports faults as text rather than letter codes.
        const QString alarm = !s.alarmDetail.isEmpty()
            ? s.alarmDetail : AetherSDR::Spe::alarmText(s.alarm);
        const QString warning = !s.warningDetail.isEmpty()
            ? s.warningDetail : AetherSDR::Spe::warningText(s.warning);
        QString fault;
        if (!alarm.isEmpty())
            fault = QStringLiteral("ALARM: %1").arg(alarm);
        if (!warning.isEmpty())
            fault += (fault.isEmpty() ? QString() : QStringLiteral("  ·  "))
                + QStringLiteral("Warning: %1").arg(warning);
        spe->setFaultText(fault);
    });

    // Applet buttons -> front-panel keystrokes.
    {
        auto* spe = m_appletPanel->speApplet();
        // ON is a hardware pulse on the serial control lines, not a
        // keystroke — works while the amp is off/silent (design note §4).
        connect(spe, &SpeApplet::powerOnClicked, this, [this]() { m_speConn.powerOn(); });
        connect(spe, &SpeApplet::operateClicked, this, [this]() { m_speConn.toggleOperate(); });
        connect(spe, &SpeApplet::powerLevelClicked, this, [this]() { m_speConn.cyclePowerLevel(); });
        connect(spe, &SpeApplet::tuneClicked, this, [this]() { m_speConn.tune(); });
        connect(spe, &SpeApplet::offClicked, this, [this]() { m_speConn.switchOff(); });
        connect(spe, &SpeApplet::inputClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::Input);
        });
        connect(spe, &SpeApplet::antennaClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::Antenna);
        });
        // ▲/▼ are the Expert's front-panel arrow keys — they adjust the
        // drive power the amp requests from the radio over CAT.
        connect(spe, &SpeApplet::driveDownClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::LeftArrow);
        });
        connect(spe, &SpeApplet::driveUpClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::RightArrow);
        });
        // FRONT PANEL group (floating layout): manual band, the amp-menu SET
        // key, and manual ATU L/C stepping — each a literal keystroke.
        connect(spe, &SpeApplet::bandDownClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::BandDown);
        });
        connect(spe, &SpeApplet::bandUpClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::BandUp);
        });
        connect(spe, &SpeApplet::setKeyClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::Set);
        });
        connect(spe, &SpeApplet::lMinusClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::LMinus);
        });
        connect(spe, &SpeApplet::lPlusClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::LPlus);
        });
        connect(spe, &SpeApplet::cMinusClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::CMinus);
        });
        connect(spe, &SpeApplet::cPlusClicked, this, [this]() {
            m_speConn.sendKey(AetherSDR::Spe::Key::CPlus);
        });
        // LCD mirror: poll only while the floating presentation shows it.
        connect(spe, &SpeApplet::lcdPollingWanted, this, [this](bool wanted) {
            m_speConn.setLcdPolling(wanted);
        });
        connect(&m_speConn, &SpeConnection::lcdFrameReceived, this,
                [this](const AetherSDR::Spe::Lcd::Frame& frame) {
            m_appletPanel->speApplet()->setLcdFrame(frame);
        });
        connect(&m_speConn, &SpeConnection::lcdFreshChanged, this,
                [this](bool fresh) {
            m_appletPanel->speApplet()->setLcdFresh(fresh);
        });
    }

    // Startup auto-connect from saved Peripherals settings — deliberately
    // last in this block (see the ordering comment above). Like the ACOM,
    // the SPE has no radio-side presence signal; the saved setting is the
    // only trigger there will ever be.
    {
        m_speConn.setVariant(AetherSDR::Spe::variantFromKey(
            PeripheralSettings::deviceString("SpeExpert", "Model")));
        const QString mode = PeripheralSettings::deviceString("SpeExpert", "ConnectionMode",
#ifdef HAVE_SERIALPORT
            "Serial"
#else
            "Network"
#endif
        );
        if (mode == "Network") {
            const QString ip = PeripheralSettings::deviceString("SpeExpert", "ManualIp");
            const int port = PeripheralSettings::deviceInt("SpeExpert", "ManualPort", 7000);
            if (!ip.isEmpty())
                m_speConn.connectNetwork(ip, static_cast<quint16>(port));
        }
#ifdef HAVE_SERIALPORT
        else {
            const QString port = PeripheralSettings::deviceString("SpeExpert", "SerialPort");
            if (!port.isEmpty())
                m_speConn.connectSerial(port);
        }
#endif
    }

    // ── VK3AMP amplifier — TCP control/status + UDP telemetry, no FlexRadio
    // relay ─────────────────────────────────────────────────────────────────
    // See docs/architecture/vkamp-amplifier-design.md. Deliberately does NOT
    // route through AmpModel, same reasoning as ACOM above (§2 of the ACOM
    // design doc, applied here from the start): a shared AmpModel/AmpApplet
    // would make the PGXL panel appear whenever an unrelated peripheral
    // connects.
    connect(&m_vkampConn, &VkampConnection::connected, this, [this]() {
        m_appletPanel->vkampApplet()->setConnected(true);
        m_appletPanel->setVkampVisible(true);
    });
    connect(&m_vkampConn, &VkampConnection::disconnected, this, [this]() {
        m_appletPanel->vkampApplet()->setConnected(false);
        m_appletPanel->setVkampVisible(false);
    });
    connect(m_appletPanel->vkampApplet(), &VkampApplet::bypassToggled, this, [this](bool on) {
        m_vkampConn.setBypass(on);
    });
    connect(m_appletPanel->vkampApplet(), &VkampApplet::coolingToggled, this, [this](bool on) {
        m_vkampConn.setCoolingOverride(on);
    });
    connect(m_appletPanel->vkampApplet(), &VkampApplet::antennaSelected, this, [this](int port) {
        m_vkampConn.selectAntenna(port);
    });
    connect(m_appletPanel->vkampApplet(), &VkampApplet::voltageSelected, this, [this](bool low) {
        m_vkampConn.setVoltage(low);
    });
    connect(m_appletPanel->vkampApplet(), &VkampApplet::resetRequested, this, [this]() {
        m_vkampConn.startReset();
    });
    connect(&m_vkampConn, &VkampConnection::resetProgress, this, [this](double remaining) {
        m_appletPanel->vkampApplet()->setResetProgress(remaining, remaining > 0.0);
    });
    connect(&m_vkampConn, &VkampConnection::resetFinished, this, [this]() {
        m_appletPanel->vkampApplet()->setResetProgress(0.0, false);
    });

    connect(&m_vkampConn, &VkampConnection::statusUpdated, this,
            [this](const AetherSDR::Vkamp::Status& s) {
        auto* vkamp = m_appletPanel->vkampApplet();
        vkamp->setTemp(static_cast<float>(s.temp_c));
        vkamp->setSupplyVoltage(s.volts);
        vkamp->setBand(AetherSDR::Vkamp::bandName(s.band));
        vkamp->setAntenna(s.antenna);
        vkamp->setBypass(s.bypass);
        vkamp->setCoolingOverride(s.cooling_override);
        // Inferred from the live volts reading, gated on !bypass at the
        // source (Status::voltageLow()) — see design doc Section 5's
        // real-hardware safety finding on why bypass must never be read as
        // a rail selection.
        vkamp->setVoltageLow(s.bypass ? false : s.voltageLow());
        vkamp->setFaultCode(s.error_code);
    });
    connect(&m_vkampConn, &VkampConnection::telemetryUpdated, this,
            [this](const AetherSDR::Vkamp::Telemetry& t) {
        auto* vkamp = m_appletPanel->vkampApplet();
        vkamp->setForwardPower(t.outputWatts());
        vkamp->setReflectedPower(t.reflectedWatts());
        vkamp->setSwr(t.swr());
        vkamp->setCurrent(t.currentAmps());
    });
    // Telemetry is TX-gated (design doc Section 3.2) -- the amp goes silent
    // the moment a transmission ends, so without this the last transmit
    // frame stays on the power/SWR/current readouts for the whole idle
    // period, showing a keyed amplifier that isn't transmitting. Status
    // fields keep flowing on TCP and are deliberately left alone.
    connect(&m_vkampConn, &VkampConnection::telemetryStalled, this, [this]() {
        m_appletPanel->vkampApplet()->clearTelemetry();
    });

    // Startup auto-connect from saved Peripherals settings — same reasoning
    // as ACOM above: no radio-side presence signal exists for this
    // peripheral, so the saved setting is the only trigger there will ever
    // be.
    {
        const QString ip = PeripheralSettings::deviceString("Vkamp", "ManualIp");
        const int port = PeripheralSettings::deviceInt("Vkamp", "ManualPort", 5005);
        if (!ip.isEmpty())
            m_vkampConn.connectNetwork(ip, static_cast<quint16>(port));
    }
    // Forward-power gauge scale for whichever hardware variant (600W/1000W/
    // 2000W) was last selected in Peripherals settings -- see
    // RadioSetupDialog::vkampVariantChanged for the live-update path.
    {
        const int savedVariant = PeripheralSettings::deviceInt(
            "Vkamp", "Variant", static_cast<int>(AetherSDR::Vkamp::Variant::W2000));
        m_appletPanel->vkampApplet()->setVariant(static_cast<AetherSDR::Vkamp::Variant>(savedVariant));
    }

    // ── Elecraft KPA1500 — direct TCP or UDP, no FlexRadio relay (#4097) ─
    // See docs/architecture/kpa1500-amplifier-design.md. Same structure and
    // the same ordering rule as the ACOM/SPE/VKAMP blocks above: ALL signal
    // wiring first, the auto-connect trigger LAST, so nothing misses the
    // first connected().
    //
    // Deliberately absent from this block: any transmit-path wiring. The
    // amp's `^TX` network keying is implemented in Kpa1500Connection but is
    // not reachable from the UI or the engine, pending the maintainer
    // decision on #4097 about whether Ethernet keying is trusted as the sole
    // keying path. Constitution Principle VI — a path that can transmit
    // fails closed when the operator's intent is not unambiguous.
    connect(&m_kpa1500Conn, &Kpa1500Connection::connected, this, [this]() {
        m_appletPanel->kpa1500Applet()->setConnected(true);
        m_appletPanel->setKpa1500Visible(true);
    });
    connect(&m_kpa1500Conn, &Kpa1500Connection::disconnected, this, [this]() {
        m_appletPanel->kpa1500Applet()->setConnected(false);
        // A confirmed-asleep amp keeps its applet so POWER can wake it.
        if (!m_kpa1500Conn.isAsleepOffline()) {
            m_appletPanel->setKpa1500Visible(false);
        }
    });
    connect(&m_kpa1500Conn, &Kpa1500Connection::asleepOfflineChanged, this, [this](bool asleep) {
        m_appletPanel->kpa1500Applet()->setAsleepOffline(
            asleep, m_kpa1500Conn.canWakeFromSleep(), m_kpa1500Conn.sleepNetWake());
        if (asleep) {
            m_appletPanel->setKpa1500Visible(true);
        } else if (!m_kpa1500Conn.isConnected()) {
            m_appletPanel->setKpa1500Visible(false);
        }
    });
    connect(&m_kpa1500Conn, &Kpa1500Connection::statusUpdated, this,
            [this](const AetherSDR::Kpa1500::Status& status) {
        m_appletPanel->kpa1500Applet()->setStatus(status);
    });
    connect(m_appletPanel->kpa1500Applet(), &Kpa1500Applet::operateToggled, this,
            [this](bool operate) {
        m_kpa1500Conn.setOperate(operate);
    });
    // Starts or cancels the amp's full-search tune. The exciter must supply
    // RF for it to finish; that stays with the operator (the radio's own
    // TUNE), so nothing here keys the radio.
    connect(m_appletPanel->kpa1500Applet(), &Kpa1500Applet::tuneRequested, this, [this]() {
        m_kpa1500Conn.startTune();
    });
    connect(m_appletPanel->kpa1500Applet(), &Kpa1500Applet::tuneCancelRequested, this, [this]() {
        m_kpa1500Conn.cancelTune();
    });
    connect(m_appletPanel->kpa1500Applet(), &Kpa1500Applet::atuInlineToggled, this,
            [this](bool inLine) {
        m_kpa1500Conn.setAtuInline(inLine);
    });
    connect(m_appletPanel->kpa1500Applet(), &Kpa1500Applet::antennaSelected, this,
            [this](int port) {
        m_kpa1500Conn.selectAntenna(port);
    });
    connect(m_appletPanel->kpa1500Applet(), &Kpa1500Applet::faultClearRequested, this, [this]() {
        m_kpa1500Conn.clearFault();
    });
    connect(m_appletPanel->kpa1500Applet(), &Kpa1500Applet::fanMinimumRequested, this,
            [this](int level) {
        m_kpa1500Conn.setFanMinimum(level);
    });
    connect(m_appletPanel->kpa1500Applet(), &Kpa1500Applet::powerRequested, this,
            [this](bool on) {
        m_kpa1500Conn.setPower(on);
    });
    connect(m_appletPanel->kpa1500Applet(), &Kpa1500Applet::followTxToggled, this,
            [this](bool on) {
        m_kpa1500Conn.setFollowTx(on);
        refreshTunerPortFrequency();
    });
    m_kpa1500Conn.setFollowTx(m_appletPanel->kpa1500Applet()->followTx());
    connect(&m_kpa1500Conn, &Kpa1500Connection::controlUnconfirmed, this,
            [this](const QString& control) {
        m_appletPanel->kpa1500Applet()->showControlUnconfirmed(control);
    });
    connect(&m_kpa1500Conn, &Kpa1500Connection::controlRefused, this,
            [this](const QString& message) {
        m_appletPanel->kpa1500Applet()->showControlNotice(message);
    });
    // The MAC Wake-on-LAN needs, kept with the device's peripheral record so
    // POWER can wake an amp that was already asleep when this run started.
    connect(&m_kpa1500Conn, &Kpa1500Connection::macAddressReported, this, [](const QString& mac) {
        if (PeripheralSettings::deviceString("Kpa1500", "MacAddress") != mac) {
            PeripheralSettings::setDeviceString("Kpa1500", "MacAddress", mac);
        }
    });

    // Startup auto-connect from saved Peripherals settings — same reasoning
    // as ACOM/VK3AMP above: the Flex radio has no idea this amplifier
    // exists, so the saved setting is the only trigger there will ever be.
    {
        const QString ip = PeripheralSettings::deviceString("Kpa1500", "ManualIp");
        const int port = PeripheralSettings::deviceInt(
            "Kpa1500", "ManualPort", AetherSDR::Kpa1500::kDefaultPort);
        m_kpa1500Conn.setTransport(AetherSDR::Kpa1500::transportFromSettingValue(
            PeripheralSettings::deviceString("Kpa1500", "Transport")));
        m_kpa1500Conn.setWakeMacAddress(PeripheralSettings::deviceString("Kpa1500", "MacAddress"));
        if (!ip.isEmpty()) {
            m_kpa1500Conn.connectNetwork(ip, static_cast<quint16>(port));
        }
    }

    // ── RF-KIT amplifier — REST/JSON over HTTP, no FlexRadio relay ────────
    // See docs/architecture/rfkit-amplifier-design.md. Same structure and the
    // same ordering rule as the ACOM/SPE/VKAMP/KPA1500 blocks above: ALL
    // signal wiring first, the auto-connect trigger LAST, so nothing misses
    // the first connected().
    //
    // Deliberately absent from this block: any transmit-path wiring (the API
    // has no keying endpoint; the tune request below only asks the amplifier to
    // tune and keys nothing), and any control of the operational interface (it
    // can cut the amp off from the radio that drives it).

#ifdef HAVE_SERIALPORT
    // Optional read-only Kenwood FA responder for the amplifier's dedicated CAT port.
    // Never open a station-specific COM port by default and never execute CAT TX/RX.
    auto* omCat = new QSerialPort(this);
    auto* omCatTick = new QTimer(omCat);
    omCatTick->setInterval(1000);
    struct OmCatState { QByteArray input; QString openedFor; qint64 rxFrequency = 0; bool discard = false; };
    const auto catState = std::make_shared<OmCatState>();
    const auto updateCatFrequency = [this, catState]() {
        if (!m_radioModel.isConnected() || !m_radioModel.backendCanTransmit()) {
            catState->rxFrequency = 0;
            return;
        }
        const auto* tx = m_radioModel.txSlice();
        if (!tx) { catState->rxFrequency = 0; return; }
        const auto& model = m_radioModel.transmitModel();
        if (model.isTransmitting() || model.isTuning() || m_radioModel.isRadioTransmitting()) return;
        if (!m_radioModel.amplifierControlRxReady()) { catState->rxFrequency = 0; return; }
        const bool duplexAllModes = m_radioModel.backendCapabilities().vfoWideRepeaterDuplex.has_value();
        const double mhz = tx->frequency() + tx->effectiveTxOffsetMhz(duplexAllModes)
            + (tx->xitOn() ? tx->xitFreq() / 1.0e6 : 0.0);
        catState->rxFrequency = std::isfinite(mhz) && mhz >= 1.8 && mhz <= 29.7 ? qRound64(mhz * 1.0e6) : 0;
    };
    const auto refreshCat = [this, omCat, catState, updateCatFrequency]() {
        const QString configured = PeripheralSettings::deviceString("OmPower", "CatPort").trimmed();
        if (configured.isEmpty() || !m_omPowerConn.isConnected() || !m_radioModel.isConnected()
                || (omCat->isOpen() && catState->openedFor != configured)) {
            if (omCat->isOpen()) omCat->close();
            *catState = OmCatState{};
            if (configured.isEmpty() || !m_omPowerConn.isConnected() || !m_radioModel.isConnected()) return;
        }
        updateCatFrequency();
        if (omCat->isOpen() || !m_radioModel.amplifierControlRxReady() || !catState->rxFrequency) return;
        omCat->setPortName(configured);
        omCat->setBaudRate(QSerialPort::Baud9600);
        omCat->setDataBits(QSerialPort::Data8);
        omCat->setParity(QSerialPort::NoParity);
        omCat->setStopBits(QSerialPort::OneStop);
        omCat->setFlowControl(QSerialPort::NoFlowControl);
        if (omCat->open(QIODevice::ReadWrite)) {
            catState->openedFor = configured;
            qCInfo(lcOmPower) << "OM Power CAT connected" << configured;
        }
    };
    connect(omCatTick, &QTimer::timeout, this, refreshCat);
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, refreshCat);
    connect(&m_omPowerConn, &OmPowerConnection::disconnected, this, refreshCat);
    connect(&m_omPowerConn, &OmPowerConnection::connected, this, refreshCat);
    connect(omCat, &QSerialPort::errorOccurred, this, [omCat, catState](QSerialPort::SerialPortError error) {
        if (error == QSerialPort::ResourceError || error == QSerialPort::DeviceNotFoundError
                || error == QSerialPort::ReadError || error == QSerialPort::WriteError) {
            *catState = OmCatState{};
            if (omCat->isOpen()) omCat->close();
        }
    });
    connect(omCat, &QSerialPort::readyRead, this, [this, omCat, catState, updateCatFrequency]() {
        const auto bytes = omCat->readAll();
        if (!m_omPowerConn.isConnected() || !m_radioModel.isConnected()
                || !m_radioModel.backendCanTransmit() || !m_radioModel.txSlice()
                || catState->openedFor != PeripheralSettings::deviceString("OmPower", "CatPort").trimmed()) {
            *catState = OmCatState{};
            return;
        }
        for (const char byte : bytes) {
            if (catState->discard) {
                if (byte == ';') catState->discard = false;
                continue;
            }
            if (byte != ';') {
                if (catState->input.size() >= 64) { catState->input.clear(); catState->discard = true; }
                else catState->input.append(byte);
                continue;
            }
            catState->input.append(';');
            const auto cmd = catState->input.trimmed();
            catState->input.clear();
            updateCatFrequency();
            const auto answer = OmPower::catFrequencyReply(std::string_view(cmd.constData(), static_cast<size_t>(cmd.size())), catState->rxFrequency);
            if (answer) omCat->write(QByteArray(answer->data(), static_cast<qsizetype>(answer->size())));
        }
    });
    omCatTick->start();
#endif

    // OM Power: telemetry and guarded operator control.
    auto updateOmPowerRadioState = [this](bool heartbeat) {
        using State = OmPowerConnection::RadioState;
        const auto& tx = m_radioModel.transmitModel();
        State state = State::Unknown;
        if (m_radioModel.isConnected()) {
            if (tx.isTuning()) state = State::Tune;
            else if (tx.isTransmitting() || m_radioModel.isRadioTransmitting()) state = State::Transmit;
            else if (heartbeat && m_radioModel.amplifierControlRxReady()) state = State::Receive;
        }
        m_omPowerConn.setRadioState(state);
    };
    connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged, this, [updateOmPowerRadioState]() { updateOmPowerRadioState(false); });
    connect(&m_radioModel.transmitModel(), &TransmitModel::tuneChanged, this, [updateOmPowerRadioState]() { updateOmPowerRadioState(false); });
    connect(&m_radioModel.transmitModel(), &TransmitModel::transmittingChanged, this, [updateOmPowerRadioState]() { updateOmPowerRadioState(false); });
    connect(&m_radioModel, &RadioModel::radioTransmittingChanged, this, [updateOmPowerRadioState]() { updateOmPowerRadioState(false); });
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, [updateOmPowerRadioState]() { updateOmPowerRadioState(false); });
    connect(&m_omPowerConn, &OmPowerConnection::connected, this, [updateOmPowerRadioState]() { updateOmPowerRadioState(false); });
    connect(&m_radioModel, &RadioModel::pingReceived, this, [updateOmPowerRadioState]() { updateOmPowerRadioState(true); });
    connect(&m_radioModel, &RadioModel::backendRebuilt, this, [this]() { m_omPowerConn.setRadioState(OmPowerConnection::RadioState::Unknown); });
    updateOmPowerRadioState(false);

    const QString omPowerSettingsPath = AppSettings::instance().filePath();
    if (!omPowerSettingsPath.isEmpty()) {
        m_omPowerConn.setJournalPathForConnect(QDir(QFileInfo(omPowerSettingsPath).absolutePath()).filePath(QStringLiteral("om-power-command-state.json")));
    }
    constexpr qint64 omStartupWindowMs = 5 * 60 * 1000;
    // Direct operator commands; no automatic replay on reconnect.
    struct OmPowerLivePermit {
        quint64 generation = 0;
        quint64 nextAttempt = 0;
        QElapsedTimer startupAge;
        QString lastObserved;
        std::optional<quint64> autoOperateSession;
    };
    const auto omPermit = std::make_shared<OmPowerLivePermit>();
    connect(&m_omPowerConn, &OmPowerConnection::startupInvalidated, this, [omPermit] {
        omPermit->autoOperateSession.reset();
        ++omPermit->generation;
    });
    auto omAudit = [](const QString& message) {
        qCInfo(lcOmPower).noquote() << message;
    };
    auto omReady = [this](bool resetFault = false) {
        using State = OmPowerConnection::RadioState;
        if (!m_omPowerConn.isConnected()
            || !m_radioModel.amplifierControlRxReady()
            || m_omPowerConn.currentRadioState() != State::Receive
            || m_omPowerConn.commandStorageError() || m_omPowerConn.commandInterrupted()
            || m_omPowerConn.commandTimedOut() || m_omPowerConn.commandPending()) return false;
        const auto raw = m_omPowerConn.rawPower();
        if (resetFault) return raw.has_value() && *raw == 0 && m_omPowerConn.faultLatched();
        // An unknown inactive amplifier is NOT proven off. The existing
        // POWER ON is only requested by an explicit operator button click.
        if (!m_omPowerConn.lastMode().has_value() && !raw.has_value()) return true;
        return m_omPowerConn.modeFresh() && raw.has_value() && *raw == 0;
    };
    auto refreshOmPower = [this, omPermit, omReady]() {
        const auto mode = m_omPowerConn.lastMode();
        const QString observed = QStringLiteral("session=%1 link=%2 radio=%3 mode=%4 fresh=%5 rawAvailable=%6 zero=%7 fault=%8 uncertain=%9")
            .arg(m_omPowerConn.sessionGeneration()).arg(m_omPowerConn.isConnected())
            .arg(int(m_omPowerConn.currentRadioState())).arg(mode ? int(*mode) : -1)
            .arg(m_omPowerConn.modeFresh()).arg(m_omPowerConn.rawPower().has_value())
            .arg(m_omPowerConn.rawPower() == 0).arg(m_omPowerConn.faultLatched())
            .arg(m_omPowerConn.commandInterrupted() || m_omPowerConn.commandTimedOut() || m_omPowerConn.commandStorageError());
        if (observed != omPermit->lastObserved) {
            ++omPermit->generation;
            omPermit->lastObserved = observed;
            if (m_omPowerConn.isConnected()) qCDebug(lcOmPower).noquote() << observed;
        }
        m_appletPanel->omPowerApplet()->setSnapshot(
            m_omPowerConn.isConnected(), m_omPowerConn.rawPower(),
            m_omPowerConn.lastMode(), m_omPowerConn.modeFresh(),
            m_omPowerConn.faultLatched());
        using State = OmPowerConnection::RadioState;
        QString safety;
        switch (m_omPowerConn.currentRadioState()) {
        case State::Receive: safety = tr("RX"); break;
        case State::Transmit: safety = tr("TX — amplifier controls blocked"); break;
        case State::Tune: safety = tr("TUNE — amplifier controls blocked"); break;
        default: safety = tr("UNKNOWN — control requires FlexRadio in confirmed RX"); break;
        }
        m_appletPanel->omPowerApplet()->setRadioSafety(safety, m_omPowerConn.currentRadioState() == State::Receive ? 1 : (m_omPowerConn.currentRadioState() == State::Unknown ? 0 : 2));

        using OmCmd = OmPowerConnection::Command;
        auto* applet = m_appletPanel->omPowerApplet();
        const bool modeTimeout = m_omPowerConn.commandTimedOut()
            && (m_omPowerConn.pendingCommand() == OmCmd::Standby
                || m_omPowerConn.pendingCommand() == OmCmd::Operate);
        QString commandStatus;
        if (m_omPowerConn.commandStorageError()) {
            commandStatus = tr("COMMAND STORAGE ERROR - CONTROL BLOCKED");
        } else if (m_omPowerConn.commandInterrupted()) {
            commandStatus = tr("PREVIOUS COMMAND RESULT UNKNOWN - CONTROL BLOCKED");
        } else if (m_omPowerConn.commandPending()) {
            commandStatus = m_omPowerConn.commandTimedOut()
                ? (modeTimeout ? tr("COMMAND TIMEOUT - CHECK MODE AND ACKNOWLEDGE")
                               : tr("COMMAND TIMEOUT - RESULT UNKNOWN - RECOVER CONNECTION"))
                : tr("COMMAND REQUESTED - WAITING FOR RESPONSE");
        }
        if (commandStatus.isEmpty()) {
            const auto completed = m_omPowerConn.lastCompletedCommand();
            if (completed) {
                switch (*completed) {
                case OmCmd::PowerOn: commandStatus = tr("POWER ON — startup confirmed by telemetry"); break;
                case OmCmd::PowerOff: commandStatus = tr("POWER OFF — reply received; verify physical state"); break;
                case OmCmd::Standby: commandStatus = tr("STANDBY — state confirmed"); break;
                case OmCmd::Operate: commandStatus = tr("OPERATE — state confirmed"); break;
                case OmCmd::ResetFault: commandStatus = tr("RESET FAULT — reply and readback confirmed"); break;
                }
            }
        }
        applet->setCommandStatus(commandStatus, m_omPowerConn.commandTimedOut() || m_omPowerConn.commandInterrupted() || m_omPowerConn.commandStorageError());
        const bool recoverTimeout = m_omPowerConn.commandTimedOut() && m_omPowerConn.isConnected()
            && !m_omPowerConn.commandStorageError();
        applet->setCommandAcknowledgement(m_omPowerConn.commandInterrupted() || recoverTimeout,
            ((recoverTimeout && !modeTimeout) || m_omPowerConn.canAcknowledgeInterruptedCommand()
                || (m_omPowerConn.canAcknowledgePhysicallyOff()))
                && m_radioModel.amplifierControlRxReady());
        const bool allowed = omReady();
        applet->setCommandEnabled(0, allowed && m_omPowerConn.commandAvailable(OmCmd::PowerOn, true));
        applet->setCommandEnabled(1, allowed && m_omPowerConn.commandAvailable(OmCmd::PowerOff));
        applet->setCommandEnabled(2, allowed && m_omPowerConn.commandAvailable(OmCmd::Standby));
        applet->setCommandEnabled(3, allowed && m_omPowerConn.commandAvailable(OmCmd::Operate));
        const bool resetAllowed = omReady(true)
            && m_omPowerConn.commandAvailable(OmCmd::ResetFault);
        applet->setCommandEnabled(4, resetAllowed);
        if (m_omPowerConn.faultLatched() && !resetAllowed && !m_omPowerConn.commandPending()
            && !m_omPowerConn.commandInterrupted() && !m_omPowerConn.commandStorageError()) {
            applet->setCommandStatus(tr("RESET BLOCKED - CHECK RX, ZERO RF AND CONNECTION"), true);
        }
        const QString ip = PeripheralSettings::deviceString("OmPower", "ManualIp").trimmed();
        const int port = PeripheralSettings::deviceInt("OmPower", "ManualPort", OmPower::kDefaultPort);
        const bool configured = !ip.isEmpty() && port > 0 && port <= 65535;
        applet->setConnectionControl(configured, m_omPowerConn.isConnected(), m_omPowerConn.connectionRequested());
        m_appletPanel->setOmPowerVisible(configured || m_omPowerConn.connectionRequested());
    };
    auto omOperatorRequest = [this, omPermit, omAudit, omReady, refreshOmPower](int index) -> bool {
        // Invalidate queued transitions even if the new request is declined.
        ++omPermit->generation;
        omPermit->autoOperateSession.reset();
        if (index < 0 || index >= 5) {
            return false;
        }
        using Cmd = OmPowerConnection::Command;
        const Cmd commands[] = {Cmd::PowerOn, Cmd::PowerOff, Cmd::Standby, Cmd::Operate, Cmd::ResetFault};
        const QString names[] = {QStringLiteral("POWER ON"), QStringLiteral("POWER OFF"), QStringLiteral("STANDBY"), QStringLiteral("OPERATE"), QStringLiteral("RESET FAULT")};
        const QString name = names[index];
        const QString id = QString::number(++omPermit->nextAttempt);
        const auto permitGeneration = omPermit->generation;
        const auto session = m_omPowerConn.sessionGeneration();
        const Cmd command = commands[index];
        auto finish = [&](const QString& result) {
            omAudit(QStringLiteral("RESULT id=") + id + QLatin1Char(' ') + result + QLatin1Char(' ') + name);
            refreshOmPower();
        };
        omAudit(QStringLiteral("ATTEMPT id=") + id + QLatin1Char(' ') + name);
        if (!omReady(command == Cmd::ResetFault) || !m_omPowerConn.commandAvailable(command, command == Cmd::PowerOn)) {
            finish(QStringLiteral("BLOCKED BEFORE REQUEST"));
            return false;
        }
        // A direct click is the explicit operator request, not proof of RF inhibit.
        const bool confirmed = command == Cmd::PowerOn;
        const auto stillValid = [&]() {
            return omPermit->generation == permitGeneration
                && m_omPowerConn.sessionGeneration() == session
                && omReady(command == Cmd::ResetFault) && m_radioModel.amplifierControlRxReady()
                && m_omPowerConn.currentRadioState() == OmPowerConnection::RadioState::Receive
                && m_omPowerConn.commandAvailable(command, confirmed);
        };
        if (!stillValid()) { finish(QStringLiteral("BLOCKED BEFORE DISPATCH")); return false; }
        omAudit(QStringLiteral("DISPATCH AUTHORIZED id=") + id + QLatin1Char(' ') + name);
        if (!stillValid()) {
            finish(QStringLiteral("BLOCKED BEFORE DISPATCH"));
            return false;
        }
        // Invalidate earlier request context before dispatch.
        ++omPermit->generation;
        const bool accepted = m_omPowerConn.sendCommand(command, confirmed);
        finish(accepted ? QStringLiteral("REQUEST ACCEPTED - AWAIT READBACK")
                        : QStringLiteral("REQUEST FAILED OR UNCERTAIN - CHECK STATUS"));
        if (accepted && command == Cmd::PowerOn
            && PeripheralSettings::deviceInt("OmPower", "AutoOperate", 0) != 0) {
            omPermit->startupAge.start();
            omPermit->autoOperateSession = session;
        }
        return accepted;
    };
    connect(m_appletPanel->omPowerApplet(), &OmPowerApplet::commandRequested, this,
            [omOperatorRequest](int index) { (void)omOperatorRequest(index); });
    connect(m_appletPanel->omPowerApplet(), &OmPowerApplet::connectionToggleRequested, this, [this, refreshOmPower] {
        if (m_omPowerConn.isConnected() || m_omPowerConn.connectionRequested()) {
            m_omPowerConn.disconnectNetwork();
        } else {
            const QString ip = PeripheralSettings::deviceString("OmPower", "ManualIp").trimmed();
            const int port = PeripheralSettings::deviceInt("OmPower", "ManualPort", OmPower::kDefaultPort);
            if (!ip.isEmpty() && port > 0 && port <= 65535)
                m_omPowerConn.connectNetwork(ip, static_cast<quint16>(port));
        }
        refreshOmPower();
    });
    connect(m_appletPanel->omPowerApplet(), &OmPowerApplet::acknowledgeCommandRequested, this, [this, omAudit, omPermit, refreshOmPower] {
        // Mode timeouts support explicit same-session recovery with fresh RX
        // telemetry. Power/reset uncertainty retains the reconnect procedure.
        using Cmd = OmPowerConnection::Command;
        const bool modeTimeout = m_omPowerConn.commandTimedOut()
            && (m_omPowerConn.pendingCommand() == Cmd::Standby
                || m_omPowerConn.pendingCommand() == Cmd::Operate);
        if (m_omPowerConn.commandTimedOut() && !modeTimeout
            && !m_omPowerConn.canAcknowledgeInterruptedCommand()) {
            if (!m_radioModel.amplifierControlRxReady() || !m_omPowerConn.isConnected()
                || m_omPowerConn.commandStorageError()) {
                return;
            }
            const QString ip = PeripheralSettings::deviceString("OmPower", "ManualIp").trimmed();
            const int port = PeripheralSettings::deviceInt("OmPower", "ManualPort", OmPower::kDefaultPort);
            if (ip.isEmpty() || port < 1 || port > 65535
                || m_omPowerConn.description() != ip + QLatin1Char(58) + QString::number(port)) {
                return;
            }
            m_omPowerConn.connectNetwork(ip, static_cast<quint16>(port));
            return;
        }
        if (!m_omPowerConn.canAcknowledgeInterruptedCommand() && m_omPowerConn.canAcknowledgePhysicallyOff()) {
            if (!m_radioModel.amplifierControlRxReady()) return;
            const auto session = m_omPowerConn.sessionGeneration();
            const auto generation = omPermit->generation;
            const auto answer = QMessageBox::question(this, tr("OM Power - Physically OFF recovery"),
                tr("The previous command result is unknown. Confirm by independent physical inspection that the amplifier is OFF, no command or power transition is still in progress, and all external TX sources are disabled. This clears only command uncertainty, not hardware status. No command will be sent."),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (answer != QMessageBox::Yes || session != m_omPowerConn.sessionGeneration()
                || generation != omPermit->generation || !m_radioModel.amplifierControlRxReady()
                || !m_omPowerConn.canAcknowledgePhysicallyOff()) return;
            omAudit(QStringLiteral("RECOVERY PHYSICALLY OFF - OPERATOR CONFIRMED - NO HARDWARE COMMAND"));
            if (session != m_omPowerConn.sessionGeneration() || !m_radioModel.amplifierControlRxReady()
                || !m_omPowerConn.canAcknowledgePhysicallyOff()) return;
            const bool recovered = m_omPowerConn.acknowledgePhysicallyOff();
            omAudit(recovered ? QStringLiteral("RECOVERY PHYSICALLY OFF - UNCERTAINTY CLEARED")
                              : QStringLiteral("RECOVERY PHYSICALLY OFF - FAILED"));
            refreshOmPower();
            return;
        }
        if (!m_radioModel.amplifierControlRxReady() || !m_omPowerConn.canAcknowledgeInterruptedCommand()) return;
        const auto session = m_omPowerConn.sessionGeneration();
        const auto answer = QMessageBox::question(this, tr("OM Power - Command status"), tr("The previous command result is unknown. Confirm that you have independently checked the actual amplifier state and that it is safe to resume control."), QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) return;
        if (session != m_omPowerConn.sessionGeneration()) return;
        if (!m_radioModel.amplifierControlRxReady()) return;
        if (!m_omPowerConn.canAcknowledgeInterruptedCommand()) return;
        m_omPowerConn.acknowledgeInterruptedCommand();
    });
    auto* omMeterApplet = m_appletPanel->omPowerApplet();
    if (!omMeterApplet->restoreMeterConfiguration(AppSettings::instance().value(
            "OmPowerMeterConfiguration", "").toString())) {
        qCWarning(lcOmPower, "OM Power: invalid meter configuration preserved; editing disabled");
    }
    connect(omMeterApplet, &OmPowerApplet::meterConfigurationChanged, this, [omMeterApplet] {
        auto& store = AppSettings::instance();
        const auto key = QStringLiteral("OmPowerMeterConfiguration");
        const auto expected = omMeterApplet->meterConfiguration();
        if (!store.storeWritable()) {
            omMeterApplet->reportMeterConfigurationSaveFailure();
            return;
        }
        store.setValue(key, expected);
        store.save();
        QString persisted;
        if (!store.readAppRowFromDisk(key, persisted) || persisted != expected)
            omMeterApplet->reportMeterConfigurationSaveFailure();
    });
    connect(&m_omPowerConn, &OmPowerConnection::powerSampleReceived,
            m_appletPanel->omPowerApplet(), &OmPowerApplet::recordPowerSample);
    connect(&m_omPowerConn, &OmPowerConnection::statusUpdated, this, refreshOmPower);
    connect(&m_omPowerConn, &OmPowerConnection::statusUpdated, this,
        [this, omPermit, omOperatorRequest, omReady]() {
            using State = OmPowerConnection::RadioState;
            using Cmd = OmPowerConnection::Command;
            using Kind = OmPower::EventKind;
            if (!omPermit->autoOperateSession) return;
            const auto session = *omPermit->autoOperateSession;
            if (session != m_omPowerConn.sessionGeneration() || !m_omPowerConn.isConnected()
                || PeripheralSettings::deviceInt("OmPower", "AutoOperate", 0) == 0
                || m_omPowerConn.currentRadioState() != State::Receive
                || m_omPowerConn.faultLatched() || m_omPowerConn.commandTimedOut()
                || m_omPowerConn.commandInterrupted() || m_omPowerConn.commandStorageError()
                || omPermit->startupAge.hasExpired(omStartupWindowMs)) {
                omPermit->autoOperateSession.reset();
                return;
            }
            if (m_omPowerConn.lastMode() == Kind::Operate && m_omPowerConn.modeFresh()) {
                omPermit->autoOperateSession.reset();  // Some amplifiers enter OPERATE themselves.
                return;
            }
            if (m_omPowerConn.lastCompletedCommand() != Cmd::PowerOn || !omReady()
                || !m_omPowerConn.commandAvailable(Cmd::Operate)) return;
            omPermit->autoOperateSession.reset();  // At most one transition per explicit power-on.
            const auto generation = omPermit->generation;
            QTimer::singleShot(0, this, [this, omPermit, omOperatorRequest, omReady, session, generation]() {
                if (omPermit->startupAge.hasExpired(omStartupWindowMs) || session != m_omPowerConn.sessionGeneration() || generation != omPermit->generation
                    || PeripheralSettings::deviceInt("OmPower", "AutoOperate", 0) == 0
                    || !omReady() || !m_omPowerConn.commandAvailable(OmPowerConnection::Command::Operate)) return;
                (void)omOperatorRequest(3);
            });
        });
    connect(&m_omPowerConn, &OmPowerConnection::connected, this, refreshOmPower);
    connect(&m_omPowerConn, &OmPowerConnection::disconnected, this, refreshOmPower);
    connect(&m_omPowerConn, &OmPowerConnection::connectionFailed, this, [refreshOmPower](const QString&) { refreshOmPower(); });
    refreshOmPower();
    auto clearOmPowerDrive = [this]() {
        m_appletPanel->omPowerApplet()->setDrivePower({});
    };
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, clearOmPowerDrive);
    {
        const QString ip = PeripheralSettings::deviceString("OmPower", "ManualIp").trimmed();
        const int port = PeripheralSettings::deviceInt("OmPower", "ManualPort", OmPower::kDefaultPort);
        if (!ip.isEmpty() && port > 0 && port <= 65535) {
            m_omPowerConn.connectNetwork(ip, static_cast<quint16>(port));
            refreshOmPower();
        }
    }
    connect(&m_radioModel.meterModel(), &MeterModel::txMetersChanged,
            this, [this](float fwd, float, bool) {
        if (m_radioModel.isConnected())
            m_appletPanel->omPowerApplet()->setDrivePower(fwd);
        else
            m_appletPanel->omPowerApplet()->setDrivePower({});
    });

    connect(&m_rfkitConn, &RfkitConnection::connected, this, [this]() {
        m_appletPanel->rfkitApplet()->setConnected(true);
        m_appletPanel->setRfkitVisible(true);
    });
    connect(&m_rfkitConn, &RfkitConnection::disconnected, this, [this]() {
        m_appletPanel->rfkitApplet()->setConnected(false);
        m_appletPanel->setRfkitVisible(false);
    });
    connect(&m_rfkitConn, &RfkitConnection::statusUpdated, this,
            [this](const AetherSDR::Rfkit::Status& status) {
        m_appletPanel->rfkitApplet()->setStatus(status);
    });
    connect(m_appletPanel->rfkitApplet(), &RfkitApplet::operateToggled, this,
            [this](bool operate) {
        m_rfkitConn.setOperate(operate);
    });
    connect(m_appletPanel->rfkitApplet(), &RfkitApplet::antennaSelected, this,
            [this](const AetherSDR::Rfkit::Antenna& antenna) {
        m_rfkitConn.selectAntenna(antenna);
    });
    connect(m_appletPanel->rfkitApplet(), &RfkitApplet::errorResetRequested, this, [this]() {
        m_rfkitConn.resetError();
    });
    connect(m_appletPanel->rfkitApplet(), &RfkitApplet::tuneRequested, this, [this]() {
        m_rfkitConn.startTune();
    });

    // The TUNE button is the operator's own statement, never a probe: off unless
    // they ticked "Amplifier runs the modified server (TUNE)".
    m_rfkitConn.setTuneEnabled(
        PeripheralSettings::deviceInt("Rfkit", "ModifiedServer", 0) != 0);

    // Startup auto-connect from saved Peripherals settings — same reasoning as
    // the other direct amplifiers: the Flex radio has no idea this amplifier
    // exists, so the saved setting is the only trigger there will ever be.
    {
        const QString ip = PeripheralSettings::deviceString("Rfkit", "ManualIp");
        const int port = PeripheralSettings::deviceInt(
            "Rfkit", "ManualPort", AetherSDR::Rfkit::kDefaultPort);
        if (!ip.isEmpty())
            m_rfkitConn.connectNetwork(ip, static_cast<quint16>(port));
    }

    // ── microHAM Trio antenna switch ──────────────────────────────────────
    // The Peripherals page shows its state and labels; the link below sends
    // the antenna picks made in RX ANT / TX ANT to it. Its session is taken at
    // startup only with "Connect automatically" on, like the KPA500/KAT500 rows.
    m_trioModel.loadSettings(PeripheralSettings::autoConnect(
        QLatin1String(MicrohamTrioSettings::kPeripheralId)));
    // The Trio is told which radio is connected (the Peripherals page reads and
    // stores that radio's port on it), and its antenna ports are offered in
    // the RX ANT / TX ANT menus beside the radio's own.
    m_trioLink = new MicrohamTrioRadioLink(&m_radioModel, &m_trioModel, this);
    connect(&m_trioModel, &MicrohamTrioModel::notice, this, [this](const QString& message) {
        statusBar()->showMessage(message, 8000);
    });

    // ── LP-100A wattmeter — serial, ser2net, or the radio's USB passthrough ─
    // See docs/architecture/lp-100a-wattmeter-design.md. Same structure and
    // the same ordering rule as the ACOM/SPE/VKAMP blocks above: ALL signal
    // wiring first, the auto-connect trigger LAST. connectSerial() can call
    // onTransportUp() synchronously, so anything wired after the trigger
    // misses the first connected().
    // Radio mode: the meter on the radio's own USB port. The connection
    // stays free of radio types; these hooks and the cable model's signals
    // are its only route to the radio.
    {
        const auto snapshotOf = [this](const QString& serial) {
            AetherSDR::LpMeter::CableSnapshot snap;
            const auto& cables = m_radioModel.usbCableModel().cables();
            const auto it = cables.constFind(serial);
            if (it == cables.constEnd()) { return snap; }
            snap.known = true;
            snap.pluggedIn = it->present;
            snap.type = it->type;
            snap.speed = it->speed;
            snap.dataBits = it->dataBits;
            snap.parity = it->parity;
            snap.stopBits = it->stopBits;
            snap.flowControl = it->flowControl;
            return snap;
        };
        LpMeterConnection::RadioCableHooks hooks;
        hooks.snapshot = snapshotOf;
        hooks.configure = [this](const QString& serial, const AetherSDR::LpMeter::CableChange& change) {
            using Setting = AetherSDR::LpMeter::CableChange::Setting;
            using Field = UsbCableRequest::Field;
            UsbCableRequest request{serial, -1, Field::Type, change.text};
            switch (change.setting) {
                case Setting::Type:        request.field = Field::Type; break;
                case Setting::Speed:       request.field = Field::SerialSpeed; request.value = change.number; break;
                case Setting::DataBits:    request.field = Field::DataBits; request.value = change.number; break;
                case Setting::Parity:      request.field = Field::Parity; break;
                case Setting::StopBits:    request.field = Field::StopBits; request.value = change.number; break;
                case Setting::FlowControl: request.field = Field::FlowControl; break;
            }
            if (m_radioModel.requestUsbCable(request) != ReceiveDispatch::Dispatched) {
                return false;
            }
            // The radio pushes a status for a type change but not for the serial
            // settings (measured on a FLEX-8600, 4.3.16), so ask it to resend the
            // cable status; the connection waits for that, not for R|0|.
            if (change.setting != Setting::Type) {
                m_radioModel.requestUsbCableStatus();
            }
            return true;
        };
        hooks.write = [this](const QString& serial, const QByteArray& bytes) {
            return m_radioModel.requestUsbCableWrite(serial, bytes) == ReceiveDispatch::Dispatched;
        };
        m_lpMeterConn.setRadioCableHooks(std::move(hooks));
        auto& cables = m_radioModel.usbCableModel();
        const auto forward = [this, snapshotOf](const QString& serial) {
            m_lpMeterConn.onRadioCableStatus(serial, snapshotOf(serial));
        };
        connect(&cables, &UsbCableModel::cableAdded, this, forward);
        connect(&cables, &UsbCableModel::cableChanged, this, forward);
        // A type change re-creates the cable (cableRemoved, then cableAdded in
        // the same call). Read it a turn later so only a real removal or a
        // radio disconnect looks like an unplug; a cable another client
        // re-typed must not look like a replug the connection may configure.
        connect(&cables, &UsbCableModel::cableRemoved, this, [this, forward](const QString& serial) {
            QTimer::singleShot(0, this, [forward, serial] { forward(serial); });
        });
        connect(&cables, &UsbCableModel::passthroughDataReceived, this,
                [this](const QString& serial, const QByteArray& bytes) {
            m_lpMeterConn.onRadioCableData(serial, bytes);
        });
        const int pollMs = PeripheralSettings::deviceInt("Lp100a", "PollIntervalMs",
            static_cast<int>(AetherSDR::LpMeter::PollGate::kSoloPollIntervalMs));
        m_lpMeterConn.setPollIntervalMs(pollMs);
        m_appletPanel->lpMeterApplet()->setPollIntervalMs(m_lpMeterConn.pollIntervalMs());
    }
    connect(&m_lpMeterConn, &LpMeterConnection::connected, this, [this]() {
        auto* lp = m_appletPanel->lpMeterApplet();
        // Derived from the LIVE transport, never the persisted setting — the
        // two diverge when the operator switches the Radio Setup mode combo
        // without disconnecting. Same rationale as the ACOM block.
        lp->setSource(m_lpMeterConn.sourceLabel());
        lp->setConnected(true);
        m_appletPanel->setLpMeterVisible(true);
    });
    connect(&m_lpMeterConn, &LpMeterConnection::disconnected, this, [this]() {
        m_appletPanel->lpMeterApplet()->setConnected(false);
        m_appletPanel->setLpMeterVisible(false);
    });
    connect(&m_lpMeterConn, &LpMeterConnection::readingUpdated, this,
            [this](const AetherSDR::LpMeter::Reading& r) {
        auto* lp = m_appletPanel->lpMeterApplet();
        lp->setReading(r);
        // Riding-along state is cheap to push per reading and drives only a
        // tooltip; the applet does no work with it beyond storing it.
        lp->setRidingAlong(m_lpMeterConn.isRidingAlong(),
                           m_lpMeterConn.foreignIntervalMs());
    });
    // The meter reports WHICH range is active but never that range's ceiling
    // in watts, so the scale comes from the connection's RangeTracker rather
    // than from the reading.
    connect(&m_lpMeterConn, &LpMeterConnection::gaugeCeilingChanged, this,
            [this](double ceilingW, bool autoExpanded) {
        m_appletPanel->lpMeterApplet()->setPowerCeiling(ceilingW, autoExpanded);
    });
    // Link up, meter silent. Deliberately does NOT hide the tile: the LP-100A
    // can wedge with the serial link perfectly healthy, and hiding the applet
    // would remove the only surface that could explain it.
    connect(&m_lpMeterConn, &LpMeterConnection::dataFlowingChanged, this,
            [this](bool flowing) {
        m_appletPanel->lpMeterApplet()->setDataFlowing(flowing);
    });
    connect(m_appletPanel->lpMeterSettingsButton(), &QPushButton::clicked, this, [this]() {
        LpMeterSettingsDialog::open(&m_lpMeterConn, m_appletPanel->lpMeterApplet(), this);
    });
    // Power-range full scale is a display preference owned by the applet, so
    // the applet is where it is edited; the connection only consumes it.
    connect(m_appletPanel->lpMeterApplet(), &LpMeterApplet::ceilingsChanged, this,
            [this](const AetherSDR::LpMeter::RangeCeilings& c, int editedRange) {
        // From the settings window, so it is authoritative and overrides an
        // auto-expanded ceiling -- see RangeTracker::CeilingSource.
        m_lpMeterConn.setRangeCeilings(
            c, AetherSDR::LpMeter::RangeTracker::CeilingSource::OperatorEdit,
            editedRange >= 0 ? std::optional<int>(editedRange) : std::nullopt);
        // Persisted as int: the edit dialog offers 0 decimals, so a fractional
        // full scale is unreachable and the cast cannot lose anything today.
        PeripheralSettings::setDeviceInt("Lp100a", "RangeHighW",
                                         static_cast<int>(c.highW));
        PeripheralSettings::setDeviceInt("Lp100a", "RangeMidW",
                                         static_cast<int>(c.midW));
        PeripheralSettings::setDeviceInt("Lp100a", "RangeLowW",
                                         static_cast<int>(c.lowW));
    });

    // Stored ceilings, then the auto-connect trigger LAST (see above).
    {
        AetherSDR::LpMeter::RangeCeilings c;
        c.highW = PeripheralSettings::deviceInt("Lp100a", "RangeHighW",
                                                static_cast<int>(c.highW));
        c.midW = PeripheralSettings::deviceInt("Lp100a", "RangeMidW",
                                               static_cast<int>(c.midW));
        c.lowW = PeripheralSettings::deviceInt("Lp100a", "RangeLowW",
                                               static_cast<int>(c.lowW));
        m_lpMeterConn.setRangeCeilings(
            c, AetherSDR::LpMeter::RangeTracker::CeilingSource::ConfigLoad);
        m_appletPanel->lpMeterApplet()->setCeilings(c);

        const QString mode = PeripheralSettings::deviceString("Lp100a", "ConnectionMode",
#ifdef HAVE_SERIALPORT
            "Serial"
#else
            "Network"
#endif
        );
        if (mode == "Network") {
            const QString ip = PeripheralSettings::deviceString("Lp100a", "ManualIp");
            // 2000 rather than the ACOM row's 7000: it is ser2net's own
            // common default and the port the reference station uses.
            const int port = PeripheralSettings::deviceInt("Lp100a", "ManualPort", 2000);
            if (!ip.isEmpty())
                m_lpMeterConn.connectNetwork(ip, static_cast<quint16>(port));
        } else if (mode == "Radio") {
            // Waits for the radio to report the cable; no radio is needed yet.
            const QString cable = PeripheralSettings::deviceString("Lp100a", "RadioCable");
            if (!cable.isEmpty())
                m_lpMeterConn.connectRadioCable(
                    cable, AetherSDR::LpMeterConnection::RadioCableIntent::Saved);
        }
#ifdef HAVE_SERIALPORT
        else {
            const QString port = PeripheralSettings::deviceString("Lp100a", "SerialPort");
            if (!port.isEmpty())
                m_lpMeterConn.connectSerial(port);
        }
#endif
    }

    // ── LP-500 / LP-700 station monitor — USB HID ─────────────────────────────
    // See docs/architecture/lp-500-wattmeter-design.md. Signals first, the
    // saved-connection trigger last, as for the LP-100A above.
    connect(&m_lp500Conn, &Lp500Connection::connected, this, [this]() {
        auto* lp = m_appletPanel->lp500MeterApplet();
        lp->setSource(m_lp500Conn.description());
        lp->setConnected(true);
        m_appletPanel->setLp500Visible(true);
    });
    connect(&m_lp500Conn, &Lp500Connection::disconnected, this, [this]() {
        m_appletPanel->lp500MeterApplet()->setConnected(false);
        m_appletPanel->setLp500Visible(false);
    });
    connect(&m_lp500Conn, &Lp500Connection::readingUpdated, this,
            [this](const AetherSDR::Lp500::Reading& r) {
        m_appletPanel->lp500MeterApplet()->setReading(r);
    });
    // Link up, meter silent: the tile stays and says NO DATA.
    connect(&m_lp500Conn, &Lp500Connection::dataFlowingChanged, this, [this](bool flowing) {
        m_appletPanel->lp500MeterApplet()->setDataFlowing(flowing);
    });
    connect(m_appletPanel->lp500MeterApplet(), &Lp500MeterApplet::stepChannelRequested,
            &m_lp500Conn, &Lp500Connection::stepChannel);
    connect(m_appletPanel->lp500MeterApplet(), &Lp500MeterApplet::stepRangeRequested,
            &m_lp500Conn, &Lp500Connection::stepRange);
    // The saved-connection trigger is in wireExternalControllers(): the meter's
    // USB I/O runs on the ExtControllers thread, which is created there.

    // ── Elecraft KPA500 amplifier — serial or raw TCP, no FlexRadio relay ──────────
    // See docs/architecture/elecraft-kpa500-kat500-design.md. Wire ALL signals
    // before the auto-connect trigger — connectSerial() can call
    // onTransportUp() synchronously, so anything wired after the trigger
    // misses the first connected().
    connect(&m_kpa500Conn, &Kpa500Connection::connected, this, [this]() {
        m_appletPanel->kpa500Applet()->setConnected(true);
        m_appletPanel->kpa500Applet()->setConnectionDescription(m_kpa500Conn.description());
    });
    connect(&m_kpa500Conn, &Kpa500Connection::disconnected, this, [this]() {
        m_appletPanel->kpa500Applet()->setConnected(false);
    });
    connect(&m_kpa500Conn, &Kpa500Connection::detectedChanged,
            m_appletPanel, &AppletPanel::setKpa500Visible);
    connect(&m_kpa500Conn, &Kpa500Connection::respondingChanged, this, [this](bool responding) {
        m_appletPanel->kpa500Applet()->setResponding(responding);
    });
    connect(&m_kpa500Conn, &Kpa500Connection::statusUpdated, this,
            [this](const AetherSDR::Kpa500::Status& s) {
        m_appletPanel->kpa500Applet()->applyStatus(s);
        if (!(m_radioModel.amplifier().present() && m_radioModel.amplifier().operate())
            && m_kpa500Conn.hasLiveTxMeters()) {
            applyAmpTxMeters(s.forwardPowerW.value(), s.swr.value_or(1.0f),
                             /*fromRelay=*/false, s.swr.has_value());
        }
    });
    connect(m_appletPanel->kpa500Applet(), &Kpa500Applet::operateToggled,
            this, [this](bool on) { m_kpa500Conn.setOperate(on); });
    connect(m_appletPanel->kpa500Applet(), &Kpa500Applet::clearFaultClicked,
            this, [this]() { m_kpa500Conn.clearFault(); });
    connect(m_appletPanel->kpa500Applet(), &Kpa500Applet::fanSpeedChangeRequested,
            this, [this](int n) { m_kpa500Conn.setFanSpeed(n); });

    auto* kpa = m_appletPanel->kpa500Applet();
    connect(kpa, &Kpa500Applet::advancedSettingsRequested, this, [this] {
        if (RadioSetupDialog* dialog = openRadioSetupPage(QStringLiteral("Peripherals"))) {
            dialog->revealKpa500AdvancedSettings();
        }
    });
    connect(&m_kpa500Conn, &Kpa500Connection::maintenanceBusyChanged, kpa, &Kpa500Applet::setMaintenanceBusy);
    connect(kpa, &Kpa500Applet::powerRequested, &m_kpa500Conn, &Kpa500Connection::setPower);
    connect(kpa, &Kpa500Applet::speakerRequested, &m_kpa500Conn, &Kpa500Connection::setSpeaker);
    connect(kpa, &Kpa500Applet::bandRequested, &m_kpa500Conn, &Kpa500Connection::requestBand);
    connect(kpa, &Kpa500Applet::followTxChanged, &m_kpa500Conn, &Kpa500Connection::setFollowTx);
    connect(&m_kpa500Conn, &Kpa500Connection::diagnostic, kpa, &Kpa500Applet::appendDiagnostic);
    connect(&m_kpa500Conn, &Kpa500Connection::telemetryReceived, kpa, &Kpa500Applet::recordTelemetry);
    connect(&m_kpa500Conn, &Kpa500Connection::bandTrackingChanged, kpa, &Kpa500Applet::setBandTrackingText);
    connect(&m_radioModel.transmitModel(), &TransmitModel::transmittingChanged,
            this, [this](bool) { refreshTunerPortFrequency(); });
    connect(&m_radioModel, &RadioModel::radioTransmittingChanged,
            this, [this](bool) { refreshTunerPortFrequency(); });
    connect(&m_radioModel, &RadioModel::connectionStateChanged,
            this, [this](bool) { refreshTunerPortFrequency(); });
    connect(&m_radioModel, &RadioModel::capabilitiesChanged,
            this, [this] { refreshTunerPortFrequency(); });
    if (m_bandPlanMgr) {
        connect(m_bandPlanMgr, &BandPlanManager::planChanged, this, &MainWindow::refreshTunerPortFrequency);
    }
    m_kpa500Conn.setFollowTx(kpa->followTx());
    refreshTunerPortFrequency();
    kpa->setBandTrackingText(m_kpa500Conn.bandTrackingText());

    // Startup auto-connect from saved Peripherals settings.
    if (PeripheralSettings::autoConnect(QStringLiteral("kpa500"))) {
        const QString mode = PeripheralSettings::deviceString("Kpa500", "ConnectionMode", "Serial");
        if (mode == "Network") {
            const QString host = PeripheralSettings::deviceString("Kpa500", "ManualIp").trimmed();
            const int port = PeripheralSettings::deviceInt("Kpa500", "ManualPort", 2000);
            if (!host.isEmpty() && port > 0 && port <= 65535) {
                m_kpa500Conn.connectToHost(host, static_cast<quint16>(port));
            }
        }
#ifdef HAVE_SERIALPORT
        else if (mode == "Serial") {
            const QString port = PeripheralSettings::deviceString("Kpa500", "SerialPort");
            if (!port.isEmpty()) {
                const int baud = PeripheralSettings::deviceInt("Kpa500", "BaudRate", 4800);
                m_kpa500Conn.connectSerial(port, baud);
            }
        }
#endif
    }

    auto* kat = m_appletPanel->kat500Applet();
    // The station switch guard includes local TX and the interlock tail.
    // A second Multi-Flex client can hold the radio while this client receives.
    m_kat500Model.setFollowPermit([radio = QPointer<RadioModel>(&m_radioModel)] {
        return radio && radio->isConnected() && radio->backendCanTransmit() && radio->txSlice()
            && !radio->isRadioTransmitting() && !radio->stationAntennaSwitchBlocked();
    });
    kat->setModel(&m_kat500Model);
    connect(kat, &Kat500Applet::preTuneRequested, this, [this] {
        if (!m_kat500PreTuneDialog) {
            auto* controller = new Kat500TxController(&m_radioModel, &m_kat500Model, this);
            auto* dialog = new AtuPreTuneDialog(&m_radioModel, m_bandPlanMgr, this, controller);
            controller->setParent(dialog);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            m_kat500PreTuneDialog = dialog;
        }
        m_kat500PreTuneDialog->show();
        m_kat500PreTuneDialog->raise();
        m_kat500PreTuneDialog->activateWindow();
    });
    connect(&m_kat500Model, &Kat500Model::detectedChanged, m_appletPanel, &AppletPanel::setKat500Visible);
    connect(kat, &Kat500Applet::advancedSettingsRequested, this, [this] {
        if (RadioSetupDialog* dialog = openRadioSetupPage(QStringLiteral("Peripherals"))) {
            dialog->revealKat500AdvancedSettings();
        }
    });
    connect(kat, &Kat500Applet::followTxChanged, this, [this] { refreshTunerPortFrequency(); });
    connect(&m_kat500Model, &Kat500Model::availabilityChanged, this, [this] {
        if (m_kat500Model.followTxFrequency() && m_kat500Model.unavailableReason(true).isEmpty()) {
            refreshTunerPortFrequency();
        }
    });
    if (PeripheralSettings::autoConnect(QStringLiteral("kat500"))) {
        const QString mode = PeripheralSettings::deviceString("Kat500", "ConnectionMode", "Serial");
        if (mode == "Network") {
            const QString host = PeripheralSettings::deviceString("Kat500", "ManualIp").trimmed();
            const int port = PeripheralSettings::deviceInt("Kat500", "ManualPort", 2000);
            if (!host.isEmpty() && port > 0 && port <= 65535) {
                m_kat500Model.connectToHost(host, static_cast<quint16>(port));
            }
        }
#ifdef HAVE_SERIALPORT
        else if (mode == "Serial") {
            const QString port = PeripheralSettings::deviceString("Kat500", "SerialPort");
            if (!port.isEmpty()) {
                m_kat500Model.connectSerial(port, PeripheralSettings::deviceInt("Kat500", "BaudRate", 38400));
            }
        }
#endif
    }

    m_kxpa100Association = new Kxpa100RadioAssociation(&m_radioModel, &m_kxpa100Model, this);
    connect(m_kxpa100Association, &Kxpa100RadioAssociation::changed,
            this, &MainWindow::refreshTunerPortFrequency);
    auto* kx = m_appletPanel->kxpa100Applet();
    kx->setModel(&m_kxpa100Model);
    connect(&m_kxpa100Model, &Kxpa100Model::detectedChanged, m_appletPanel, &AppletPanel::setKxpa100Visible);
    connect(kx, &Kxpa100Applet::advancedSettingsRequested, this, [this] {
        if (auto* dialog = openRadioSetupPage(QStringLiteral("Peripherals"))) { dialog->revealKxpa100AdvancedSettings(); }
    });
    connect(kx, &Kxpa100Applet::associateRadioRequested, this, [this, kx] {
        const bool saved = m_kxpa100Association && m_kxpa100Association->associated()
            ? Kxpa100RadioAssociation::dissociate(&m_radioModel, &m_kxpa100Model)
            : Kxpa100RadioAssociation::associate(&m_radioModel, &m_kxpa100Model);
        refreshTunerPortFrequency();
        kx->setAssociationResult(saved);
    });
    connect(&m_kxpa100Model, &Kxpa100Model::associationChanged, this, &MainWindow::refreshTunerPortFrequency);
    connect(&m_kxpa100Model, &Kxpa100Model::availabilityChanged, this, &MainWindow::refreshTunerPortFrequency);
    connect(&m_radioModel, &RadioModel::infoChanged, this, &MainWindow::refreshTunerPortFrequency);
    if (PeripheralSettings::autoConnect(QStringLiteral("kxpa100"))) {
        const QString mode = PeripheralSettings::deviceString("Kxpa100", "ConnectionMode", "Serial");
        if (mode == "Network") {
            const QString host = PeripheralSettings::deviceString("Kxpa100", "ManualIp").trimmed();
            const int port = PeripheralSettings::deviceInt("Kxpa100", "ManualPort", 2000);
            if (!host.isEmpty() && port > 0 && port <= 65535) { m_kxpa100Model.connectToHost(host, static_cast<quint16>(port)); }
        } else {
#ifdef HAVE_SERIALPORT
            const QString port = PeripheralSettings::deviceString("Kxpa100", "SerialPort");
            if (!port.isEmpty()) { m_kxpa100Model.connectSerial(port, PeripheralSettings::deviceInt("Kxpa100", "BaudRate", 38400)); }
#endif
        }
    }

    // Shared TX meter data and scale use the same confirmed selection.
    auto updatePowerScale = [this]() {
        const SharedTxMeterSelection selection = sharedTxMeterSelection();
        if (selection.source != m_sharedTxMeterSource) {
            m_sharedTxMeterSource = selection.source;
            m_appletPanel->setMeterTxValues(0.0f, 1.0f);
            m_appletPanel->meterSourceChanged();
            m_ampRelayTxStamp.invalidate();
#ifdef HAVE_HIDAPI
            m_tmate2TxWatts = 0.0f;
            if (m_radioModel.transmitModel().isTransmitting()) {
                updateTMate2Display();
            }
#endif
        }
        int radioMaxWatts = m_radioModel.transmitModel().maxPowerLevel();
        if (m_radioModel.model().startsWith("AU-") && radioMaxWatts <= 100) {
            radioMaxWatts = 500;
        }
        const bool integratedAmp = m_radioModel.amplifier().present()
            && m_radioModel.amplifier().operate();
        m_appletPanel->txApplet()->setPowerScale(radioMaxWatts, integratedAmp);
        m_appletPanel->healthApplet()->setPowerScale(radioMaxWatts, integratedAmp);
        m_appletPanel->setMeterPowerScale(selection.maxWatts, selection.highPowerAmplifier,
                                          selection.fittedRedStartWatts);
        updatePassiveAmpMeterQualifier();
    };
    connect(&m_kxpa100Model, &Kxpa100Model::statusUpdated, this, updatePowerScale);
    connect(&m_kxpa100Model, &Kxpa100Model::availabilityChanged, this, updatePowerScale);
    connect(m_kxpa100Association, &Kxpa100RadioAssociation::changed, this, updatePowerScale);
    connect(&m_kxpa100Model, &Kxpa100Model::statusUpdated, this, [this](const Kxpa100::Status& status) {
        if (sharedTxMeterSelection().source != SharedTxMeterSource::Kxpa100) { return; }
        const float watts = status.forwardWatts.value_or(0);
        const float swr = watts > 0 ? status.swr.value_or(1) : 1;
        m_appletPanel->setMeterTxValues(watts, swr, status.swr.has_value());
        const bool reflectedFresh = m_kxpa100Model.fieldAgeMs("^PV") >= 0 && m_kxpa100Model.fieldAgeMs("^PV") <= 5000;
        m_appletPanel->setCrossNeedleDirectionalValues(watts, status.reflectedWatts.value_or(0), swr, reflectedFresh);
#ifdef HAVE_HIDAPI
        m_tmate2TxWatts = watts;
        if (m_radioModel.transmitModel().isTransmitting()) { updateTMate2Display(); updateTMate2Indicators(); }
#endif
    });
    connect(&m_kat500Model, &Kat500Model::statusUpdated, this, updatePowerScale);
    connect(&m_kat500Model, &Kat500Model::availabilityChanged, this, updatePowerScale);

    // Passive amplifier (no data link): listed under Peripherals, estimated
    // output on the shared meters while in line on a band it covers.
    m_passiveAmpModel.loadFromSettings();
    const auto feedPassiveAmpRadio = [this]() {
        PassiveAmpRadio radio;
        if (m_radioModel.isConnected()) {
            const RadioSettingsScope scope = m_radioModel.settingsScope();
            radio.family = scope.family();
            radio.radioId = scope.radioId();
            radio.name = !m_radioModel.nickname().isEmpty() ? m_radioModel.nickname()
                : !m_radioModel.model().isEmpty() ? m_radioModel.model() : scope.radioId();
        }
        m_passiveAmpModel.setConnectedRadio(radio);
    };
    feedPassiveAmpRadio();
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, feedPassiveAmpRadio);
    connect(&m_radioModel, &RadioModel::infoChanged, this, feedPassiveAmpRadio);
    connect(&m_radioModel.meterModel(), &MeterModel::txPeakChanged, &m_passiveAmpModel,
            [this](float watts) { m_passiveAmpModel.setRadioForwardInstant(watts); });
    // No estimate on a TX output the radio cannot meter (the HL2's RF1): the
    // TX applet already tracks the output and says "not measured" there.
    m_passiveAmpModel.setTxOutputMetering(m_appletPanel->txApplet()->txOutputMetered(),
                                          m_appletPanel->txApplet()->unmeteredTxOutput());
    connect(m_appletPanel->txApplet(), &TxApplet::txOutputMeteringChanged, &m_passiveAmpModel,
            &PassiveAmpModel::setTxOutputMetering);
    m_appletPanel->passiveAmpApplet()->setModel(&m_passiveAmpModel);
    m_appletPanel->setPassiveAmpVisible(m_passiveAmpModel.present());
    connect(&m_passiveAmpModel, &PassiveAmpModel::stateChanged, this, [this, updatePowerScale]() {
        m_appletPanel->setPassiveAmpVisible(m_passiveAmpModel.present());
        updatePowerScale();
    });
    connect(&m_passiveAmpModel, &PassiveAmpModel::configChanged, this, updatePowerScale);
    connect(&m_passiveAmpModel, &PassiveAmpModel::estimateChanged,
            this, &MainWindow::updatePassiveAmpMeterQualifier);
    updatePowerScale();
    // The amplifier's drive ceiling goes to every backend from construction;
    // the applet shows what the connected radio holds.
    const auto pushPassiveAmpCeiling = [this]() {
        m_radioModel.setTransmitDriveCeiling(m_passiveAmpModel.driveCeiling());
    };
    pushPassiveAmpCeiling();
    connect(&m_passiveAmpModel, &PassiveAmpModel::driveCeilingChanged, this, pushPassiveAmpCeiling);
    const auto feedPassiveAmpHeldCeiling = [this]() {
        const RadioCapabilities caps = m_radioModel.backendCapabilities();
        PassiveAmpRadioDrive drive;
        drive.supported = m_radioModel.isConnected() && caps.transmitDriveCeiling.has_value();
        drive.heldPercent = m_radioModel.transmitModel().driveCeilingPercent();
        drive.heldWatts = m_radioModel.transmitModel().driveCeilingWatts();
        if (drive.supported) {
            drive.fullDriveWatts = caps.txPowerMaxWattsAt(m_passiveAmpModel.txFrequencyMhz() * 1.0e6);
            drive.fullDriveOutputWatts = caps.transmitDriveCeiling->fullDriveOutputWatts;
            drive.lowestStepWatts = caps.transmitDriveCeiling->lowestStepWatts;
        }
        m_passiveAmpModel.setRadioDriveCeiling(drive);
    };
    feedPassiveAmpHeldCeiling();
    connect(&m_radioModel.transmitModel(), &TransmitModel::driveCeilingChanged,
            this, feedPassiveAmpHeldCeiling);
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, feedPassiveAmpHeldCeiling);
    connect(&m_radioModel, &RadioModel::capabilitiesChanged, this, feedPassiveAmpHeldCeiling);
    connect(&m_radioModel.amplifier(), &AmpModel::presenceChanged, this, updatePowerScale);
    connect(&m_radioModel.amplifier(), &AmpModel::stateChanged, this, updatePowerScale);
    // Re-evaluate scale when KPA500 operate state changes or disconnects.
    connect(&m_kpa500Conn, &Kpa500Connection::statusUpdated, this, updatePowerScale);
    connect(&m_kpa500Conn, &Kpa500Connection::disconnected, this, updatePowerScale);
    connect(&m_kpa500Conn, &Kpa500Connection::respondingChanged, this, updatePowerScale);
    // Also refresh on infoChanged (#4813): maxPowerLevelChanged does not fire
    // when the radio's limit equals the 100 W default (the AU- case), and
    // infoChanged is the signal tied to the model() data this reads.

    connect(&m_radioModel, &RadioModel::infoChanged, this, updatePowerScale);

    // TGXL/PGXL indicator: two-line — label on top, state smaller below.
    // OPERATE green, BYPASS amber, STANDBY the standby key's amber (RFC #6816),
    // each from its own token so a theme can separate them.
    auto setIndicatorStyle = [](QLabel* nameLbl, QLabel* stateLbl,
                                const QString& state, const QString& colorToken) {
        ThemeManager::instance().applyStyleSheet(nameLbl,
            QStringLiteral("QLabel { color: {{%1}}; font-size:18px; font-weight:bold; }")
                .arg(colorToken));
        ThemeManager::instance().applyStyleSheet(stateLbl,
            QStringLiteral("QLabel { color: {{%1}}; font-size:11px; }").arg(colorToken));
        stateLbl->setText(state);
        // The TUN/AMP container is the keyboard target; its description leads
        // with the state, which the color alone otherwise carries.
        if (QWidget* container = stateLbl->parentWidget()) {
            const QString cycle = container->property("aetherStateCycle").toString();
            if (!cycle.isEmpty()) {
                const QString described = QStringLiteral("%1. %2").arg(state, cycle);
                if (container->accessibleDescription() != described) {
                    container->setAccessibleDescription(described);
                }
            }
        }
    };

    auto updateTgxlStyle = [this, setIndicatorStyle]() {
        auto& t = m_radioModel.tunerModel();
        if (t.isOperate() && !t.isBypass())
            setIndicatorStyle(m_tgxlIndicator, m_tgxlStateLabel, "OPERATE",
                              QStringLiteral("color.accessory.indicator.operate.foreground"));
        else if (t.isOperate() && t.isBypass())
            setIndicatorStyle(m_tgxlIndicator, m_tgxlStateLabel, "BYPASS",
                              QStringLiteral("color.accessory.indicator.bypass.foreground"));
        else
            setIndicatorStyle(m_tgxlIndicator, m_tgxlStateLabel, "STANDBY",
                              QStringLiteral("color.accessory.key.standby.foreground"));
    };
    connect(&m_radioModel.tunerModel(), &TunerModel::stateChanged, this, updateTgxlStyle);

    // PGXL indicator: OPERATE (green) or STANDBY (amber) — no bypass for PGXL
    auto updatePgxlStyle = [this, setIndicatorStyle]() {
        if (m_radioModel.amplifier().operate())
            setIndicatorStyle(m_pgxlIndicator, m_pgxlStateLabel, "OPERATE",
                              QStringLiteral("color.accessory.indicator.operate.foreground"));
        else
            setIndicatorStyle(m_pgxlIndicator, m_pgxlStateLabel, "STANDBY",
                              QStringLiteral("color.accessory.key.standby.foreground"));
    };
    // The applet is NOT seeded from operate() here. That flag is derived from
    // the state word and cannot say TRANSMIT_A or FAULT, so writing it back
    // would overwrite the real word — and with it the port keying lamps the
    // panel derives from it. AmpModel::ampStateChanged carries the word itself
    // on both paths, which is what the applet follows.
    connect(&m_radioModel.amplifier(), &AmpModel::stateChanged, this,
            [updatePgxlStyle]() { updatePgxlStyle(); });

    connect(&m_radioModel.amplifier(), &AmpModel::presenceChanged, this, [this, updatePgxlStyle](bool present) {
        m_pgxlContainer->setVisible(present);
        m_pgxlSeparator->setVisible(present);
        m_appletPanel->setAmpVisible(present);
        updateStatusBarMinimumWidth();
        if (present) updatePgxlStyle();
    });

    // KPA500 main-window indicator — RFC #7092, click action RFC #7549.
    // Six states in priority order: FAULT > TX > OPERATE > STANDBY > OFF > "–".
    // Clickable: OPERATE↔STANDBY and FAULT→clearFault; click ignored when !controlAvailable().
    // Show/hide on detectedChanged only (not on radio-disconnect teardown).
    auto updateKpa500Style = [this, setIndicatorStyle](bool force) {
        const bool live = m_kpa500Conn.isConnected() && m_kpa500Conn.isResponding();
        const auto [label, token] = kpa500IndicatorState(
            m_kpa500Conn.lastStatus(), live, m_kpa500Conn.hasLiveTxMeters());
        const auto clickAction = kpa500ClickAction(label, !m_kpa500Conn.controlAvailable());
        const Qt::CursorShape wantedCursor = clickAction != Kpa500ClickAction::None
            ? Qt::PointingHandCursor : Qt::ArrowCursor;
        // Compute action text once — shared by the tooltip and accessible description
        // so the two cannot drift. Blocked states in the click cycle show the reason;
        // transmitActive() identifies the transmit case so other blocking conditions
        // (power-off pending, power-check mode, non-responding link) get a neutral
        // message rather than the misleading "while transmitting". (#7549)
        QString actionText;
        if (clickAction == Kpa500ClickAction::Standby) {
            actionText = tr("Click to switch to Standby");
        } else if (clickAction == Kpa500ClickAction::Operate) {
            actionText = tr("Click to switch to Operate");
        } else if (clickAction == Kpa500ClickAction::ClearFault) {
            actionText = tr("Click to clear fault");
        } else if (kpa500ClickAction(label, false) != Kpa500ClickAction::None) {
            // State is in the click cycle but control is blocked — give the reason.
            if (m_kpa500Conn.maintenanceBusy()) {
                actionText = tr("Unavailable during amplifier maintenance");
            } else if (m_kpa500Conn.transmitActive()) {
                actionText = tr("Unavailable while transmitting");
            } else if (!m_kpa500Conn.lastStatus().forwardPowerW.has_value()) {
                actionText = tr("Waiting for amplifier power readback");
            } else {
                actionText = tr("Unavailable");
            }
        }
        // Skip full re-paint when label, cursor, and action text are all unchanged.
        // actionText catches reason changes (e.g. maintenance→transmit) where the
        // cursor stays at arrow and the label stays the same. (#7549)
        if (!force && m_kpa500StateLabel->text() == label
                && m_kpa500Container->cursor().shape() == wantedCursor
                && m_kpa500Container->accessibleDescription() == actionText) {
            return;
        }
        setIndicatorStyle(m_kpa500Indicator, m_kpa500StateLabel, label, token);
        m_kpa500Container->setCursor(wantedCursor);
        // Tooltip: "Elecraft KPA500" with the action or reason on the second line,
        // or just the plain name when no action is available.
        if (!actionText.isEmpty())
            m_kpa500Container->setToolTip(tr("Elecraft KPA500\n%1").arg(actionText));
        else
            m_kpa500Container->setToolTip(tr("Elecraft KPA500"));
        // Accessible description per-state (docs/a11y.md, #7549).
        if (m_kpa500Container->accessibleDescription() != actionText)
            m_kpa500Container->setAccessibleDescription(actionText);
        // Accessibility: state word in the name, not just color (docs/a11y.md).
        m_kpa500Container->setAccessibleName(
            QStringLiteral("KPA500: %1").arg(
                label == QStringLiteral("–") ? QStringLiteral("Unknown") : label));
    };
    updateKpa500Style(true);
    connect(&m_kpa500Conn, &Kpa500Connection::detectedChanged, this, [this, updateKpa500Style](bool detected) {
        m_kpa500Container->setVisible(detected);
        m_kpa500Separator->setVisible(detected);
        updateStatusBarMinimumWidth();
        if (detected) {
            updateKpa500Style(false);
        }
    });
    connect(&m_kpa500Conn, &Kpa500Connection::statusUpdated, this,
            [updateKpa500Style](const AetherSDR::Kpa500::Status&) { updateKpa500Style(false); });
    connect(&m_kpa500Conn, &Kpa500Connection::respondingChanged, this,
            [updateKpa500Style]() { updateKpa500Style(false); });
    // controlAvailabilityChanged fires whenever controlAvailable() may have changed:
    // on transmit state, maintenance busy/done, and power-check mode transitions.
    // The cursor, tooltip and description update immediately; the click gate reads
    // the live value regardless. (#7549)
    connect(&m_kpa500Conn, &Kpa500Connection::controlAvailabilityChanged, this,
            [updateKpa500Style]() { updateKpa500Style(false); });

    // Drain current and PA heatsink temperature, relayed by the radio as the
    // PGXL's ID and TEMP meters. The applet prefers these while they are
    // fresh and falls back to the PGXL's own values; see
    // AmpApplet::setRadioDrainCurrent.
    connect(&m_radioModel.meterModel(), &MeterModel::ampVitalsChanged,
            this, [this](float drainCurrent, bool drainCurrentValid, bool drainCurrentUpdated,
                         float paHeatsinkTemp, bool paHeatsinkTempValid,
                         bool paHeatsinkTempUpdated) {
        auto* amp = m_appletPanel->ampApplet();
        // Each setter restamps its reading's freshness, so only the reading
        // that arrived (or was withdrawn) is passed on.
        if (drainCurrentUpdated || !drainCurrentValid)
            amp->setRadioDrainCurrent(drainCurrent, drainCurrentValid);
        if (paHeatsinkTempUpdated || !paHeatsinkTempValid)
            amp->setRadioPaHeatsinkTemp(paHeatsinkTemp, paHeatsinkTempValid);
    });
    connect(&m_radioModel.meterModel(), &MeterModel::ampMetersChanged,
            this, [this](float fwdPwr, float swr, float /*temp*/,
                         float drivePwr, bool driveValid) {
        // hasAmpPower() says whether a forward-power or SWR sample has ever
        // landed. ampMetersChanged also fires for TEMP and DRV, and the applet
        // must not read those as the relay being the live source of power.
        m_appletPanel->ampApplet()->setRadioMeters(
            fwdPwr, swr, m_radioModel.meterModel().hasAmpPower());
        // Exciter power at the amplifier's input — the amp's own DRV meter,
        // relayed by the radio. There is no second source for it: the PGXL's
        // port-9008 status carries no drive field (probed on firmware 3.8.9;
        // `drive`, `meter`, `meters` and `help` all answer 50000015, unknown
        // command), so the relay is the only way to see it.
        m_appletPanel->ampApplet()->setDrivePower(drivePwr, driveValid);
        // S-Meter TX power follows the scale: amp output when PGXL is OPERATE,
        // exciter output when it's STANDBY (txMetersChanged already handles that
        // path, so we just stop overriding it here).
        if (m_radioModel.meterModel().hasAmpPower()
                && m_radioModel.amplifier().present()
                && m_radioModel.amplifier().operate()) {
            applyAmpTxMeters(fwdPwr, swr, /*fromRelay=*/true);
            static int ampDbg = 0;
            if (++ampDbg % 50 == 1)
                qCDebug(lcTuner) << "AMP→SMeter: fwd=" << fwdPwr << "W swr=" << swr;
        }
    });
    connect(&m_radioModel.transmitModel(), &TransmitModel::maxPowerLevelChanged,
            this, updatePowerScale);

    // ── Meter applet: all meters consolidated ──────────────────────────────
    m_appletPanel->meterApplet()->setMeterModel(&m_radioModel.meterModel());
    {
        auto* supplyAvailability = new ControlAvailabilityRegistry(m_radioModel, this);
        supplyAvailability->registerWidget(m_appletPanel->meterApplet()->supplyGauge(),
            MeterApplet::supplyVoltageUnavailableReason(),
            &MeterApplet::supplyVoltageAvailable);
    }

    // ── PROF applet: Global / TX / Mic profile switcher (#3376) ─────────────
    m_appletPanel->profileSwitcherApplet()->setRadioModel(&m_radioModel);

    // ── HLTH applet: same meter model — derives antenna-health state from
    //    SWR / power trends across radio / tuner / amp sources.
    m_appletPanel->healthApplet()->setMeterModel(&m_radioModel.meterModel());

    // ── TX applet: meters + model ───────────────────────────────────────────
    connect(&m_radioModel.meterModel(), &MeterModel::txMetersChanged,
            m_appletPanel->txApplet(), &TxApplet::updateMeters);
    // PEP peak-hold tick on the FWDPWR gauge: feed the raw pre-smoothed
    // sample and reset the hold on un-key. (#2561)
    connect(&m_radioModel.meterModel(), &MeterModel::txPeakChanged,
            m_appletPanel->txApplet(), &TxApplet::updatePeakPower);
    auto updateTxMeterGate = [this]() {
        const auto& tx = m_radioModel.transmitModel();
        m_appletPanel->txApplet()->setTransmitting(
            tx.isTransmitting() || tx.isTuning()
            || m_radioModel.isRadioTransmitting());
    };
    connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            this, [updateTxMeterGate](bool) { updateTxMeterGate(); });
    connect(&m_radioModel.transmitModel(), &TransmitModel::tuneChanged,
            this, [updateTxMeterGate](bool) { updateTxMeterGate(); });
    connect(&m_radioModel, &RadioModel::radioTransmittingChanged,
            this, [updateTxMeterGate](bool) { updateTxMeterGate(); });
    updateTxMeterGate();
    m_appletPanel->txApplet()->setTransmitModel(&m_radioModel.transmitModel());
    m_appletPanel->txApplet()->setTunerModel(&m_radioModel.tunerModel());
    // ATU right-click → pre-tune dialog needs RadioModel for slice access
    // and BandPlanManager for region-correct band edges. (#2624)
    m_appletPanel->txApplet()->setRadioModel(&m_radioModel);
    m_appletPanel->txApplet()->setBandPlanManager(m_bandPlanMgr);
    m_appletPanel->rxApplet()->setRadioModel(&m_radioModel);
    m_appletPanel->wfmApplet()->setRadioModel(&m_radioModel);
    m_appletPanel->rxApplet()->setKiwiSdrManager(m_kiwiSdrManager);
    m_appletPanel->rxApplet()->setTransmitModel(&m_radioModel.transmitModel());
    connect(m_appletPanel->rxApplet(), &RxApplet::kiwiRxAntennaSelected,
            this, &MainWindow::setKiwiSdrVirtualAntennaForSlice);
    connect(m_appletPanel->rxApplet(), &RxApplet::flexRxAntennaSelected,
            this, &MainWindow::clearKiwiSdrVirtualAntennaForSlice);
    connect(m_appletPanel->rxApplet(), &RxApplet::antennaChoiceRefused,
            this, &MainWindow::announceAntennaChoiceRefused);

    // Hide APD row on radios that don't support it
    connect(&m_radioModel.transmitModel(), &TransmitModel::apdStateChanged, this, [this]() {
        m_appletPanel->txApplet()->setApdVisible(
            m_radioModel.transmitModel().apdConfigurable());
    });

    if (m_appletPanel && m_appletPanel->bandApplet()) {
        // Same band-plan lookup as the overlay's Band panel, so the two
        // highlights agree under every regional plan.
        m_appletPanel->bandApplet()->setBandPlanManager(m_bandPlanMgr);
        connect(m_appletPanel->bandApplet(), &BandApplet::bandSelected,
                this, [this](const QString& bandName, double freqMhz, const QString& mode,
                             const QString& stackKeyHint) {
            PanadapterApplet* pan = nullptr;
            if (SliceModel* s = activeSlice()) {
                pan = m_panStack ? m_panStack->panadapter(s->panId()) : nullptr;
            }
            if (!pan && m_panStack) {
                pan = m_panStack->activeApplet();
                if (!pan && !m_panStack->allApplets().isEmpty())
                    pan = m_panStack->allApplets().first();
            }
            if (pan && pan->spectrumWidget() && pan->spectrumWidget()->overlayMenu()) {
                emit pan->spectrumWidget()->overlayMenu()->bandSelected(
                    bandName, freqMhz, mode, stackKeyHint);
            }
        });
        connect(m_appletPanel->bandApplet(), &BandApplet::xvtrSetupRequested,
                this, [this]() {
            openRadioSetupPage(QStringLiteral("XVTR"));
        });
    }
}

// Adaptive RX filter (RFC #3878): per FFT frame, drive the fit engine for every
// SSB slice on the pan that produced the frame. The engine itself gates on
// mode/enabled and only does real work for enabled SSB slices, so this is a
// cheap pan/slice lookup otherwise. The pan span + noise floor come from the
// same source the S-History detector uses (SpectrumWidget::noiseFloorDbm()).
void MainWindow::onSpectrumReadyForAdaptiveFilter(quint32 streamId,
                                                  const QVector<float>& bins,
                                                  qint64 emittedNs)
{
    if (m_shuttingDown || !m_panStack) return;
    // Suspend while transmitting: the panadapter shows the TX signal (or muted
    // RX), so fitting against it would chase garbage. Returning early holds the
    // current passband and per-slice state untouched, so the fit resumes cleanly
    // on unkey instead of re-fitting from scratch.
    if (m_radioModel.isRadioTransmitting()) return;
    if (!m_adaptiveFilterEngine)
        m_adaptiveFilterEngine = new AdaptiveFilterEngine(this);

    for (auto* pan : m_radioModel.panadapters()) {
        if (!pan || pan->panStreamId() != streamId) continue;

        SpectrumWidget* sw = m_panStack->spectrum(pan->panId());
        const float noiseFloor = sw ? sw->noiseFloorDbm() : -1000.0f;

        for (auto* slice : m_radioModel.slices()) {
            if (!slice || slice->panId() != pan->panId()) continue;
            m_adaptiveFilterEngine->processFrame(
                slice, pan->centerMhz(), pan->bandwidthMhz(), bins, noiseFloor,
                emittedNs);
        }
        break;  // one pan owns this stream id
    }
}

// ─── Split entry, audio memory and offsets (#2242, #311) ────────────────────

namespace {

// The facts SplitEntryPolicy decides on, read from the model in one place so
// enterSplit() and splitEntryBlocker() cannot drift apart (#7669).
AetherSDR::SplitEntryPolicy::Decision splitEntryDecision(const RadioModel& model,
                                                         bool splitActive, int rxSliceId)
{
    const RadioCapabilities caps = model.backendCapabilities();
    AetherSDR::SplitEntryPolicy::Inputs in;
    in.splitActive = splitActive;
    in.connected = model.isConnected();
    in.canTransmit = caps.canTransmit;
    in.canCreateSlices = caps.canCreateSlices;
    in.canCreatePan = caps.panLifecycleControl
        && caps.panLifecycleControl->supports(PanLifecycleAction::Create);
    in.canSplitOnNewReceiver = caps.panLifecycleControl
        && caps.panLifecycleControl->splitOnNewReceiver
            == PanLifecycleControl::SplitOnNewReceiver::Supported;
    in.txMoveRefusedWhileKeyed = model.isRadioTransmitting() && caps.txSliceControl
        && caps.txSliceControl->changeWhileKeyed
            == RadioCapabilities::TxSliceControl::ChangeWhileKeyed::Refused;
    in.slices = static_cast<int>(model.slices().size());
    in.maxSlices = model.maxSlices();
    in.rxSliceExists = model.slice(rxSliceId) != nullptr;
    return AetherSDR::SplitEntryPolicy::decide(in);
}

} // namespace

void MainWindow::toggleSplit(int sliceId, bool fromBadge)
{
    using Kind = AetherSDR::SplitPairs::ToggleAction::Kind;
    const auto action = AetherSDR::SplitPairs::toggle(splitPairSlices(), liveSplitPairs(),
        {sliceId, fromBadge, m_splitActive, m_splitRxSliceId, m_radioModel.isRadioTransmitting()});
    switch (action.kind) {
    case Kind::Nothing:
        return;
    case Kind::Enter:
        enterSplit(sliceId);
        return;
    case Kind::EndGui:
        disableSplit();
        return;
    case Kind::RefusedKeyed:
        showPanadapterInterlockNotification(tr("Split can't end while transmitting."),
                                            QStringLiteral("split-keyed"));
        return;
    case Kind::EndClient:
        m_radioModel.endClientSplit(m_radioModel.slice(action.rxId), m_radioModel.slice(action.txId),
            [self = QPointer<MainWindow>(this)] {
                if (!self) { return; }
                self->showPanadapterInterlockNotification(
                    tr("Split not ended: the radio kept transmit on the split slice."),
                    QStringLiteral("split-end-refused"));
            });
        return;
    }
}

void MainWindow::enterSplit(int rxSliceId, std::optional<double> offsetMhz)
{
    using AetherSDR::SplitEntryPolicy::Refusal;
    using AetherSDR::SplitEntryPolicy::Route;
    const auto decision = splitEntryDecision(m_radioModel, m_splitActive, rxSliceId);
    if (decision.refusal == Refusal::Unsupported) {
        qCWarning(lcDevices) << "Split entry ignored: no transmit slice can be created for split";
        showUnsupportedControlNotice();
        return;
    }
    if (decision.refusal == Refusal::TransmitKeyed) {
        showPanadapterInterlockNotification(tr("TX slice can't change while transmitting."),
                                            QStringLiteral("split-keyed"));
        return;
    }
    if (decision.route == Route::Refused) { return; }
    auto* rxSlice = m_radioModel.slice(rxSliceId);
    if (!rxSlice) return;

    // CW split: offset 1 kHz up (convention). Other modes: 5 kHz up. A Split
    // Up N control passes its own offset instead (#311).
    const double offset =
        offsetMhz.value_or(isCwMode(rxSlice->mode()) ? 0.001 : 0.005);
    const double txFreq = rxSlice->frequency() + offset;

    if (decision.route == Route::ReceiverOnNewPan) {
        enterSplitOnNewReceiver(rxSlice, txFreq);
        return;
    }

    // Create TX slice on the SAME pan as the RX slice
    QString panId = rxSlice->panId();
    if (panId.isEmpty())
        panId = m_panStack ? m_panStack->activePanId() : m_radioModel.panId();

    m_splitActive = true;
    m_splitRxSliceId = rxSliceId;
    m_splitRxIdentity = rxSlice;
    m_splitRxFrequencyMhz = rxSlice->reportedFrequency();
    const quint64 revision = ++m_splitCreateRevision;
    const QPointer<SliceModel> originalRx(rxSlice);
    const quint64 ticket = m_radioModel.createSlice({panId, txFreq * 1.0e6, {}, {}}, this,
        [this, revision, originalRx](const SliceCreationResult& result) {
            if (revision != m_splitCreateRevision || !m_splitActive || !originalRx
                || m_radioModel.slice(originalRx->sliceId()) != originalRx) {
                if (result.created.valid()) { m_radioModel.removeCreatedSlice(result.created); }
                return;
            }
            m_splitCreateTicket = 0;
            if (result.result.kind != RadioControlReply::Kind::Accepted || !result.created.valid()) {
                m_splitActive = false;
                m_splitRxIdentity.clear();
                m_splitRxSliceId = -1;
                m_splitTxSliceId = -1;
                m_splitRxFrequencyMhz = 0.0;
                updateSplitState();
                if (result.result.kind != RadioControlReply::Kind::Cancelled) {
                    showPanadapterInterlockNotification(
                        tr("Split setup failed: %1").arg(result.result.message), QStringLiteral("split-create-failed"));
                }
                return;
            }
            SliceModel* target = m_radioModel.resolveCreatedSlice(result.created);
            if (!target) { return; }
            m_splitCreatedSlice = result.created;
            m_splitTxSliceId = target->sliceId();
            target->setTxSlice(true);
            target = m_radioModel.resolveCreatedSlice(result.created);
            if (!target || revision != m_splitCreateRevision || !m_splitActive || !originalRx) { return; }
            applyAndArmSplitAudio(originalRx, target);
            if (SpectrumWidget* sw = spectrum()) { sw->setSplitPair(m_splitRxSliceId, m_splitTxSliceId); }
            updateSplitState();
            setActiveSlice(target->sliceId());
        }, true);
    if (m_splitActive && revision == m_splitCreateRevision && !m_splitCreatedSlice.valid()) {
        m_splitCreateTicket = ticket;
    }
}

QString MainWindow::splitEntryBlocker(int rxSliceId) const
{
    // The same refusals enterSplit() makes, in words, so a control that cannot
    // act says why instead of just being grey.
    using AetherSDR::SplitEntryPolicy::Refusal;
    switch (splitEntryDecision(m_radioModel, m_splitActive, rxSliceId).refusal) {
    case Refusal::None:          return {};
    case Refusal::AlreadyActive: return tr("A split is already running or being set up.");
    case Refusal::Unsupported:   return tr("This radio cannot create a split slice.");
    case Refusal::NoFreeSlice:   return tr("No free slice for the transmit side of a split.");
    case Refusal::NoSlice:       return tr("No slice to split.");
    case Refusal::TransmitKeyed: return tr("TX slice can't change while transmitting.");
    }
    return {};
}

void MainWindow::enterSplitOnNewReceiver(SliceModel* rxSlice, double txFreqMhz)
{
    // One receiver per pan (HL2, #7669): the TX side is a second receiver with
    // its own pan, opened the way TCI split opens one. Native creation answers
    // before createPanadapter() returns, so the new slice is found by diffing
    // the slice list, never by predicting an id.
    QSet<int> before;
    for (SliceModel* s : m_radioModel.slices())
        if (s) before.insert(s->sliceId());

    m_splitActive = true;
    m_splitRxSliceId = rxSlice->sliceId();
    m_splitRxIdentity = rxSlice;
    m_splitRxFrequencyMhz = rxSlice->reportedFrequency();
    ++m_splitCreateRevision;
    const QPointer<SliceModel> originalRx(rxSlice);

    const bool requested = m_radioModel.createPanadapter();
    SliceModel* target = nullptr;
    for (SliceModel* s : m_radioModel.slices()) {
        if (s && !before.contains(s->sliceId())) {
            target = s;
            break;
        }
    }
    if (!requested || !target || !originalRx || !m_splitActive) {
        m_splitActive = false;
        m_splitRxIdentity.clear();
        m_splitRxSliceId = -1;
        m_splitTxSliceId = -1;
        m_splitRxFrequencyMhz = 0.0;
        updateSplitState();
        showPanadapterInterlockNotification(
            tr("Split setup failed: %1").arg(tr("no receiver could be opened for the transmit side.")),
            QStringLiteral("split-create-failed"));
        return;
    }

    m_splitCreatedPan = m_radioModel.panadapter(target->panId());
    m_splitTxSliceId = target->sliceId();
    // A new receiver starts as a copy of the first one; split transmits in the
    // mode the operator is listening in.
    if (target->mode() != originalRx->mode()) { target->setMode(originalRx->mode()); }
    applyTuneRequest(target, txFreqMhz, TuneIntent::AbsoluteJump, "split-enter");
    target->setTxSlice(true);
    applyAndArmSplitAudio(originalRx, target);
    updateSplitState();
    setActiveSlice(target->sliceId());
}

bool MainWindow::activeSplitPair(SliceModel*& rx, SliceModel*& tx) const
{
    // The pair on the pan the operator is looking at. Falls back to the sole
    // pair when the active slice is on a pan that has none, so Monitor TX and
    // the Split Up offsets still act on the split the operator can see rather
    // than doing nothing.
    rx = nullptr; tx = nullptr;
    QHash<QString, SliceModel*> txByPan, rxByPan;
    resolveSplitPairs(txByPan, rxByPan);

    QString panId;
    if (auto* a = m_radioModel.slice(m_activeSliceId))
        panId = a->panId();
    if (!panId.isEmpty() && txByPan.contains(panId) && rxByPan.contains(panId)) {
        tx = txByPan.value(panId);
        rx = rxByPan.value(panId);
        return tx && rx;
    }
    // Only when there is exactly ONE pair: with two, which one a keyboard
    // Split Up would retune is not something to pick by hash order.
    SliceModel* soleTx = nullptr;
    SliceModel* soleRx = nullptr;
    int pairs = 0;
    for (auto it = txByPan.cbegin(); it != txByPan.cend(); ++it) {
        // A cross-pan split is indexed on both pans. Count it on its TX pan.
        if (it.key() != it.value()->panId()) { continue; }
        if (auto* partner = rxByPan.value(it.key(), nullptr)) {
            soleTx = it.value();
            soleRx = partner;
            ++pairs;
        }
    }
    if (pairs != 1) return false;
    tx = soleTx;
    rx = soleRx;
    return tx && rx;
}

bool MainWindow::splitPairForSlice(int sliceId, SliceModel*& rx, SliceModel*& tx) const
{
    rx = nullptr; tx = nullptr;
    const auto* s = m_radioModel.slice(sliceId);
    if (!s) return false;
    QHash<QString, SliceModel*> txByPan, rxByPan;
    resolveSplitPairs(txByPan, rxByPan);
    tx = txByPan.value(s->panId(), nullptr);
    rx = rxByPan.value(s->panId(), nullptr);
    if (tx && rx) return true;
    rx = nullptr; tx = nullptr;
    return false;
}

void MainWindow::applySplitOffsetKHz(double offsetKHz, int rxSliceId)
{
    SliceModel* rx = nullptr;
    SliceModel* tx = nullptr;
    // From a badge, only the split on that slice's own panadapter; from a
    // shortcut (no slice), the split the operator is looking at.
    const bool paired = rxSliceId >= 0 ? splitPairForSlice(rxSliceId, rx, tx)
                                       : activeSplitPair(rx, tx);
    if (paired) {
        // The TX slice moves, never the RX slice — the whole point of the
        // control is that the frequency you are listening to stays put (#311).
        applyTuneRequest(tx, rx->frequency() + offsetKHz / 1000.0,
                         TuneIntent::IncrementalTune, "split-offset");
        return;
    }
    // No split yet: one touch enters it at the chosen offset (#311).
    enterSplit(rxSliceId >= 0 ? rxSliceId : m_activeSliceId, offsetKHz / 1000.0);
}

// The split audio arrangement is learned from what the operator does (TX
// unmute, pans, TX gain) and replayed next split; nothing is configured.
// Learned only from the typed audio intent signals: the *Changed signals also fire
// on radio status (see SliceModel.h), so they would record radio state, other
// clients or profile loads as the operator's preference.

AetherSDR::SplitAudioProfile MainWindow::loadSplitAudioProfile() const
{
    const QString raw = AppSettings::instance()
        .value(QLatin1String(AetherSDR::SplitAudioProfile::kSettingsKey)).toString();
    if (raw.isEmpty())
        return {};
    const auto doc = QJsonDocument::fromJson(raw.toUtf8());
    if (!doc.isObject())
        return {};
    return AetherSDR::SplitAudioProfile::fromJson(doc.object());
}

void MainWindow::saveSplitAudioProfile(const AetherSDR::SplitAudioProfile& p)
{
    AppSettings::instance().setValue(
        QLatin1String(AetherSDR::SplitAudioProfile::kSettingsKey),
        QString::fromUtf8(QJsonDocument(p.toJson()).toJson(QJsonDocument::Compact)));
}

void MainWindow::applyAndArmSplitAudio(SliceModel* rx, SliceModel* tx)
{
    if (!tx) return;

    // Everything the apply writes is OUR write, not the operator's. The flag
    // keeps it out of the recorder.
    m_splitAudioApplying = true;
    const auto applied =
        AetherSDR::applySplitAudioProfile(loadSplitAudioProfile(), rx, tx);
    m_splitAudioApplying = false;

    // Armed with what the apply FOUND (the RX pan before it moved anything),
    // not with the slices as they are now — otherwise a replayed RX pan would
    // become the "before" and never be put back.
    armSplitAudioMirror(rx, tx, applied);

    // Say it once. A feature that silently rearranges audio is indistinguishable
    // from a bug, and this is the only place that can name what just happened
    // and where to change it.
    if (applied.restored && !m_splitAudioNoticeShown) {
        m_splitAudioNoticeShown = true;
        statusBar()->showMessage(
            tr("Split audio restored from your last split. "
               "Right-click SPLIT to change or forget it."),
            8000);
    }
}

void MainWindow::armSplitAudioMirror(SliceModel* rx, SliceModel* tx,
                                     const AetherSDR::SplitAudioApplyResult& applied)
{
    disarmSplitAudioMirror();
    if (!tx) return;

    m_splitAudioRxSliceId = rx ? rx->sliceId() : -1;
    m_splitAudioRxSlice   = rx;
    m_splitAudioRecorder.arm(applied.rxPanBefore, applied.rxPanMoved);
    qCInfo(lcGui) << "Split audio: armed rx=" << m_splitAudioRxSliceId
                  << "tx=" << tx->sliceId()
                  << "rxPanBefore=" << applied.rxPanBefore
                  << "rxPanMovedByApply=" << applied.rxPanMoved
                  << "restored=" << applied.restored;

    m_splitAudioConns.append(connect(tx, &SliceModel::receiveAudioRequested, this,
        [this](const SliceAudioRequest& request) {
            if (!m_splitAudioApplying) {
                m_splitAudioRecorder.noteTxAudioIntent(request);
            }
        }));
    if (rx) {
        // RX pan only. Its volume and mute are the operator's everyday
        // listening level and stay out of this entirely (#2242) — a split must
        // not come back later and change how the radio sounds the rest of the
        // time.
        m_splitAudioConns.append(connect(rx, &SliceModel::receiveAudioRequested, this,
            [this](const SliceAudioRequest& request) {
                if (!m_splitAudioApplying) {
                    m_splitAudioRecorder.noteRxAudioIntent(request);
                }
            }));
    }
}

void MainWindow::disarmSplitAudioMirror()
{
    for (const auto& c : m_splitAudioConns)
        disconnect(c);
    m_splitAudioConns.clear();
    m_splitAudioRecorder.disarm();
    m_splitAudioRxSliceId = -1;
    m_splitAudioRxSlice.clear();
}

void MainWindow::recordSplitAudioMirror(bool deferRestore)
{
    if (!m_splitAudioRecorder.armed()) return;

    // A momentary hold is not an arrangement. Unwind it first so ending the
    // split mid-monitor records what the operator set up, not what the hold
    // was temporarily doing to it.
    endSplitMonitor(deferRestore);

    saveSplitAudioProfile(m_splitAudioRecorder.merge(loadSplitAudioProfile()));

    // Put the RX slice's pan back. The operator panned it left FOR the split,
    // not for everything they do afterwards. Only onto the same RX object.
    const int restore = m_splitAudioRecorder.rxPanToRestore();
    qCInfo(lcGui) << "Split audio: ended rx=" << m_splitAudioRxSliceId
                  << "rxPanToRestore=" << restore
                  << "deferred=" << deferRestore;
    if (restore >= 0) {
        const QPointer<SliceModel> rx = m_splitAudioRxSlice;
        const int rxId = m_splitAudioRxSliceId;
        auto apply = [this, rx, rxId, restore]() {
            if (!rx || m_radioModel.slice(rxId) != rx.data()
                || rx->externalReceiveReplacementActive())
                return;
            m_splitAudioApplying = true;
            rx->setAudioPan(restore);
            m_splitAudioApplying = false;
        };
        if (deferRestore)
            QTimer::singleShot(0, this, apply);
        else
            apply();
    }

    disarmSplitAudioMirror();
}

// The widget refused before any send, so commandDropped() never fires; this is
// the operator's only feedback (MainWindow::showUnsupportedControlNotice()).
void MainWindow::announceAntennaChoiceRefused(bool tx)
{
    qCWarning(lcDevices) << (tx ? "TX" : "RX")
                         << "antenna choice refused: this radio publishes no"
                         << "antenna port to choose";
    showUnsupportedControlNotice();
}


void MainWindow::wirePureSignalApplet(IRadioBackend* backend)
{
    // The applet binds only to an advertised extension and otherwise unbinds.
    if (m_appletPanel && m_appletPanel->pureSignalApplet()) {
        m_appletPanel->pureSignalApplet()->setBackend(backend);
    }
    // The HL2 TX proc applet binds on the same rule (hl2.txprocessing).
    if (m_appletPanel && m_appletPanel->txProcApplet()) {
        m_appletPanel->txProcApplet()->setBackend(backend);
    }
}

} // namespace AetherSDR
