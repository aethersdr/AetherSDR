// MainWindow_DigitalModes.cpp — digital-mode subsystems: RADE, classic FreeDV
// (FDVU/FDVL) display/meters/Reporter, DAX start/stop and per-slice channels,
// AX.25 / AetherModem with KISS TNC, RTTY decoder routing, WFM software demod
// with NCO-Doppler tracking (DAX IQ, #3407).

#include "MainWindow.h"
#include "DvkAvailabilityGate.h"
#include "DvkPanel.h"
#include "VoiceModeGate.h"
#include "core/ThemeManager.h"
#include "models/BandSettings.h"
#include "models/XvtrPolicy.h"
#include "models/VoiceKeyerController.h"

#include <QActionGroup>
#include <QDesktopServices>
#include <QDir>
#include <QMenu>
#include <QPointer>
#include <QStatusBar>
#include <QUrl>
#include "DStarAvailabilityGate.h"
#include "core/AppActivity.h"

#include "AppletPanel.h"
#include "Ax25HfPacketDecodeDialog.h"
#include "Ft8Window.h"
#include "models/Ft8ReceiveModel.h"
#include "PskReporterMapDialog.h"
#include "models/PathForecastLayerModel.h"
#include "DaxApplet.h"
#include "DecoderInputHint.h"
#include "PhoneCwApplet.h"
#include "RxApplet.h"
#include "VfoWidget.h"
#include "DaxIqApplet.h"
#include "IqRecorderApplet.h"
#include "MainWindowHelpers.h"
#include "PanadapterApplet.h"
#include "PanadapterStack.h"
#include "RttyDecodeSettings.h"
#include "models/CwDecodeSettings.h"
#include "SpectrumOverlayMenu.h"
#include "SpectrumWidget.h"
#include "WfmDeviceDialog.h"
// RadeApplet is display-only: it shows RAD2 and the radio's own FreeDV waveform.
#ifdef HAVE_RADE_V2
#include "RadeApplet.h"
#endif
#ifdef AETHER_ENABLE_RADE_V2
#include "core/RadeV2Controller.h"
#endif
#if defined(Q_OS_MACOS)
#include "core/VirtualAudioBridge.h"
#elif defined(HAVE_PIPEWIRE)
#include "core/PipeWireAudioBridge.h"
#endif
#include "core/AppSettings.h"
#include "core/DigitalVoiceFeature.h"
#include "core/DigitalVoiceWaveformProcess.h"
#include "core/DigitalVoiceWaveformSettings.h"
#include "core/aprs/AprsSettings.h"
#include "core/tnc/AgwpeService.h"
#include "core/LogManager.h"
#include "models/CquamModel.h"
#include "models/IqRecorderModel.h"
#include "core/WfmDemodulator.h"
#include "core/WfmSettings.h"
#include "models/BandPlanManager.h"
#include "models/RadioModel.h"
#include "models/DaxReceiveModel.h"
#include "models/RttyTxModel.h"
#include "models/SliceModel.h"
#include "models/TunerModel.h"

#include <QCoreApplication>
#include <QMessageBox>
#include <QStatusBar>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {
DecoderInputHint decoderInputHint(DecoderAudioModel::RouteStatus status)
{
    using Status = DecoderAudioModel::RouteStatus;
    return AetherSDR::decoderInputHint(status == Status::SharedRxAudio,
                                      status == Status::DaxTransportUnavailable);
}
} // namespace

void MainWindow::refreshCwInputStatus()
{
    if (m_cwDecoderApplet && m_cwAudio) {
        const DecoderInputHint hint = decoderInputHint(m_cwAudio->routeStatus());
        m_cwDecoderApplet->setCwInputHint(hint.text, hint.reason);
    }
}

void MainWindow::refreshRttyInputStatus()
{
    if (m_rttyDecoderApplet && m_rttyAudio) {
        const DecoderInputHint hint = decoderInputHint(m_rttyAudio->routeStatus());
        m_rttyDecoderApplet->setRttyInputHint(hint.text, hint.reason);
    }
}

void MainWindow::stopCwRx()
{
    if (m_cwAudio) { m_cwAudio->setEnabled(false); }
    m_cwDecoder.stop();
    applyZeroBeatAvailability();
}


#ifdef HAVE_CW_RX_BACKENDS
void MainWindow::selectCwRxBackend(const QString& backend)
{
    if (!m_cwDecoder.selectBackend(backend)) { return; }
    m_cwCallsignSpotter.clear();
    CwDecodeSettings::setBackend(backend);
    if (m_cwDecoderApplet && m_cwDecoder.supportsTuning()) {
        m_cwDecoder.setPitchRange(m_cwDecoderApplet->pitchRangeLow(), m_cwDecoderApplet->pitchRangeHigh());
        m_cwDecoder.setSpeedRange(m_cwDecoderApplet->speedRangeLow(), m_cwDecoderApplet->speedRangeHigh());
    }
    if (m_panStack) {
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            for (VfoWidget* vfo : applet->findChildren<VfoWidget*>()) {
                vfo->refreshCwDecoderControls();
            }
        }
    }
    if (m_cwDecoderApplet) {
        m_cwDecoderApplet->clearCwText();
        m_cwDecoderApplet->setCwStats(0, 0);
    }
    refreshCwDecodeState();
}
void MainWindow::refreshCwRxStatus()
{
    // Every pan builds its own engine combo and tuning controls, so stating
    // only the targeted applet leaves the others advertising the wrong backend
    // and, worse, leaves a previously-targeted pan's controls disabled for good.
    // Same broadcast selectCwRxBackend() already does for the Zero Beat button.
    if (m_panStack) {
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            applet->setCwBackendState(m_cwDecoder.backendKey(), m_cwDecoder.supportsTuning(),
                m_cwDecoder.status(), m_cwDecoder.preparing(), m_cwDecoder.canRetry(),
                m_cwDecoder.detail());
        }
    } else if (m_cwDecoderApplet) {
        m_cwDecoderApplet->setCwBackendState(m_cwDecoder.backendKey(), m_cwDecoder.supportsTuning(),
            m_cwDecoder.status(), m_cwDecoder.preparing(), m_cwDecoder.canRetry(), m_cwDecoder.detail());
    }
}
void MainWindow::cwRxModelAction()
{
    if (m_cwDecoder.preparing()) { m_cwDecoder.cancelPreparation(); }
    else { m_cwDecoder.retry(); }
}
void MainWindow::appendUnscoredCwText(const QString& text)
{
    if (m_cwDecoderApplet && m_cwDecoder.isRunning()) {
        m_cwDecoderApplet->appendUnscoredCwText(text);
    }
}
void MainWindow::appendColoredCwText(const QString& text, float cost)
{
    if (m_cwDecoderApplet && m_cwDecoder.isRunning()) {
        m_cwDecoderApplet->appendColoredCwText(text, cost);
    }
}
void MainWindow::refreshCwRxBackend()
{
    m_cwDecoder.selectBackend(CwDecodeSettings::backend());
    connect(&m_cwDecoder, &CwRxModel::unscoredTextDecoded,
        this, &MainWindow::appendUnscoredCwText, Qt::UniqueConnection);
    connect(&m_cwDecoder, &CwRxModel::coloredTextDecoded,
        this, &MainWindow::appendColoredCwText, Qt::UniqueConnection);
    connect(&m_cwDecoder, &CwRxModel::statusChanged,
        this, &MainWindow::refreshCwRxStatus, Qt::UniqueConnection);
    if (m_cwDecoderApplet) {
        connect(m_cwDecoderApplet, &PanadapterApplet::cwEngineChanged,
            this, &MainWindow::selectCwRxBackend, Qt::UniqueConnection);
        connect(m_cwDecoderApplet, &PanadapterApplet::cwModelActionRequested,
            this, &MainWindow::cwRxModelAction, Qt::UniqueConnection);
        connect(m_cwDecoderApplet, &PanadapterApplet::cwPanelCloseRequested,
            this, &MainWindow::stopCwRx, Qt::UniqueConnection);
    }
    refreshCwRxStatus();
}
#endif

void MainWindow::scheduleDigitalVoiceAutoStart()
{
    if (!kLocalDigitalVoiceWaveformAvailable
        || !DigitalVoiceWaveformSettings::autoStart()
        || !m_radioModel.backendCapabilities().hasWaveforms) {
        return;
    }

    QTimer::singleShot(3000, this, [this] {
        // The helper must reach the radio directly; a SmartLink/WAN session's
        // advertised LAN address is not a usable transport endpoint.
        // hasWaveforms is the same gate as Tools ▸ Waveforms… and the
        // AetherModem D-STAR tab: without a SmartSDR waveform API the
        // helper cannot register and would run with no reachable Stop.
        if (!dstarServiceCanStart(m_radioModel.isConnected(), m_radioModel.isWan(),
                                  m_radioModel.backendCapabilities().hasWaveforms)) {
            return;
        }
        m_radioModel.dstarModel().start(
            m_radioModel.radioAddress(), m_radioModel.callsign());
    });
}

void MainWindow::stopDigitalVoiceService(bool waitForExit)
{
    if (waitForExit) {
        DigitalVoiceWaveformProcess::instance().stopAndWait();
    } else {
        DigitalVoiceWaveformProcess::instance().stop();
    }
}

void MainWindow::showAx25HfPacketDecodeDialog()
{
    SliceModel* slice = activeSlice();

    // Construct on first open if it didn't already come up via
    // startKissTncOnStartupIfConfigured(). Intentionally NOT using
    // showOrRaisePersistent() here because that template sets
    // WA_DeleteOnClose: closing the window would destroy the dialog and
    // along with it the KISS TCP server, dropping every connected client
    // without warning. The TNC server lifecycle is decoupled from the
    // window's open/close cycle — the dialog stays alive as long as
    // MainWindow does and is just hidden on close.
    if (!m_ax25HfPacketDecodeDialog) {
        auto* dlg = new Ax25HfPacketDecodeDialog(m_audio, &m_radioModel, slice, this);
        m_ax25HfPacketDecodeDialog = dlg;
    }
    m_ax25HfPacketDecodeDialog->setAttachedSlice(slice);
#ifdef HAVE_MQTT
    m_ax25HfPacketDecodeDialog->setMqttClient(m_mqttClient);
#endif
    m_ax25HfPacketDecodeDialog->show();
    m_ax25HfPacketDecodeDialog->raise();
    m_ax25HfPacketDecodeDialog->activateWindow();
}

void MainWindow::showFt8Window()
{
    // The model is created on first use, so nothing runs (and no jt9
    // is looked for) until the operator opens the tool: it starts decoding when it opens.
    if (!m_ft8Receive) {
        m_ft8Receive = std::make_unique<Ft8ReceiveModel>(m_radioModel);
        m_ft8Receive->setSlice(activeSlice());
    }
    if (!m_ft8Window) {
        m_ft8Window = new Ft8Window(m_ft8Receive.get(), &m_dxccProvider, this);
        connect(m_ft8Window, &Ft8Window::tuneRequested, this, &MainWindow::tuneFt8Slice);
    }
    m_ft8Window->refreshSlice();
    m_ft8Window->showAndActivate();
    m_ft8Window->startMonitoringAtOpen();
}

// The FT8 tool's band selector: tune its slice to a dial frequency and set the
// mode (DIGU). The same path as a net tune (tuneToNet): the lock and SWR-sweep
// guards, the transverter refusal and applyTuneRequest(). Never transmits.
void MainWindow::tuneFt8Slice(double mhz, const QString& mode)
{
    if (!m_ft8Receive || mhz <= 0.0) return;
    // A tune moves the dial under a transmission.
    if (m_radioModel.transmitModel().isTransmitting()) {
        statusBar()->showMessage(tr("Not tuning while transmitting"), 3000);
        return;
    }
    SliceModel* slice = m_ft8Receive->slice();
    if (!slice || m_radioModel.slice(slice->sliceId()) != slice) {
        statusBar()->showMessage(tr("No slice to tune for FT8"), 3000);
        return;
    }
    if (slice->isLocked()) {
        slice->notifyTuneBlockedByLock();
        statusBar()->showMessage(tr("Unlock the slice to tune it for FT8"), 3000);
        return;
    }

    const RadioCapabilities backendCaps = m_radioModel.backendCapabilities();
    const double hz = mhz * 1.0e6;
    if ((!mode.isEmpty() && !slice->modeList().isEmpty() && !slice->modeList().contains(mode))
        || (mhz <= 54.0 && ((backendCaps.tuningMinHz > 0 && hz < backendCaps.tuningMinHz)
                            || (backendCaps.tuningMaxHz > 0 && hz > backendCaps.tuningMaxHz)))) {
        if (m_ft8Window) { m_ft8Window->showWarning(tr("Frequency or mode unavailable on this slice")); }
        return;
    }

    // As in tuneToNet(): a band above 54 MHz may be transverter-only, and an
    // AbsoluteJump skips the band-stack check that would refuse it (#3930).
    if (mhz > 54.0 || slice->frequency() > 54.0) {
        const QString targetBand = BandSettings::bandForFrequency(mhz);
        const QString currentBand = BandSettings::bandForFrequency(slice->frequency());
        if (targetBand != currentBand) {
            const auto xvtrs = xvtrPolicyBandsFrom(m_radioModel.xvtrList());
            const auto admissibility = XvtrPolicy::evaluateBandTune(
                backendCaps.radioBandStack.has_value(), targetBand, mhz,
                backendCaps.tuningMinHz, backendCaps.tuningMaxHz, xvtrs,
                m_radioModel.capabilities());
            if (!admissibility.supported) {
                statusBar()->showMessage(
                    tr("Can't tune %1 \u2014 %2").arg(targetBand, bandTuneRefusalText(admissibility, targetBand)),
                    5000);
                return;
            }
        }
    }

    const int sliceId = slice->sliceId();
    const QPointer<MainWindow> alive(this);
    const QPointer<SliceModel> original(slice);
    const RadioControlSession session = m_radioModel.controlSession();
    applyTuneRequest(slice, mhz, TuneIntent::AbsoluteJump, "ft8-band");
    if (!alive || !original || !m_radioModel.controlSessionCurrent(session)
        || m_radioModel.slice(sliceId) != original)
        return;
    if (!mode.isEmpty() && slice->mode() != mode) slice->setMode(mode);
}

void MainWindow::startKissTncOnStartupIfConfigured()
{
    if (m_ax25HfPacketDecodeDialog)
        return; // already constructed (e.g. user opened the window)
    // One-shot migration from legacy flat keys (AetherModemKissTnc*) into
    // the nested-JSON blob (Constitution Principle V). Safe to call on
    // every startup — no-op once the blob exists.
    TncSettings::migrateLegacy();
    // Three launch-time services live in the AetherModem dialog: the KISS TCP
    // server, the APRS modem autostart and the AGWPE server (its Enable is
    // saved, and a host program such as Pat expects the port to be there
    // without the window being opened). Any one warrants constructing the
    // dialog now.
    if (!TncSettings::startOnStartup() && !AprsSettings::modemAutostart()
        && !AgwpeSettings::load().enabled)
        return;

    // Construct the AetherModem window hidden and persistent (no WA_DeleteOnClose)
    // so the KISS TCP server / APRS modem / AGWPE server runs from launch and survives the
    // window being closed. The dialog's constructor auto-starts the TNC and
    // the modem per their respective settings.
    auto* dlg = new Ax25HfPacketDecodeDialog(m_audio, &m_radioModel, activeSlice(), this);
    m_ax25HfPacketDecodeDialog = dlg;
#ifdef HAVE_MQTT
    m_ax25HfPacketDecodeDialog->setMqttClient(m_mqttClient);
#endif
}

Ax25HfPacketDecodeDialog* MainWindow::ensureAx25HfPacketDecodeDialog()
{
    if (m_ax25HfPacketDecodeDialog)
        return m_ax25HfPacketDecodeDialog.data();

    // Construct hidden and persistent, exactly as
    // startKissTncOnStartupIfConfigured() does. The automation bridge must be
    // able to drive the modem on a headless soak box where nobody ever opened
    // the window; the dialog is a service host, not just a view.
    TncSettings::migrateLegacy();
    auto* dlg = new Ax25HfPacketDecodeDialog(m_audio, &m_radioModel, activeSlice(), this);
    m_ax25HfPacketDecodeDialog = dlg;
#ifdef HAVE_MQTT
    dlg->setMqttClient(m_mqttClient);
#endif
    return dlg;
}

QJsonObject MainWindow::automationModemCommand(const QString& verb,
                                               const QString& action,
                                               const QString& value,
                                               const std::shared_ptr<TxController>& controller,
                                               const TxController::Input& input)
{
    Ax25HfPacketDecodeDialog* dlg = ensureAx25HfPacketDecodeDialog();
    if (!dlg) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("could not construct the AetherModem window")}};
    }
    return dlg->automationCommand(verb, action, value, controller, input);
}

// External-controller methods (FlexControl, HID encoders / RC-28 / TMate 2 /
// Ulanzi / PowerMate / Shuttle, StreamDeck labels, control-devices snapshot)
// live in MainWindow_Controllers.cpp (#3351 Phase 1a).


void MainWindow::routeRttyDecoderOutput()
{
    PanadapterApplet* target = nullptr;
    if (auto* s = activeSlice(); s && m_panStack && !s->panId().isEmpty())
        target = m_panStack->panadapter(s->panId());
    if (!target) target = m_panApplet;

    if (target == m_rttyDecoderApplet) return;

    if (m_rttyDecoderApplet) {
        // Keep the old pan from retaining a visible RTTY dock when startup
        // status ordering or a slice switch moves decoder ownership (#4409).
        m_rttyDecoderApplet->setRttyPanelVisible(false);
        disconnect(&m_rttyDecoder, &RttyRxModel::textDecoded,
                   m_rttyDecoderApplet, &PanadapterApplet::appendRttyText);
        disconnect(&m_rttyDecoder, &RttyRxModel::statsUpdated,
                   m_rttyDecoderApplet, &PanadapterApplet::setRttyStats);
        disconnect(m_rttyDecoderApplet, &PanadapterApplet::rttyBaudChanged,
                   &m_rttyDecoder, &RttyRxModel::setBaudRate);
        disconnect(m_rttyDecoderApplet, &PanadapterApplet::rttyReverseChanged,
                   &m_rttyDecoder, &RttyRxModel::setReversePolarity);
        disconnect(&m_rttyDecoder, &RttyRxModel::offsetChanged,
                   m_rttyDecoderApplet, &PanadapterApplet::setRttyOffset);
        m_rttyDecoderApplet->setRttyBackendState({}, {}, {}, false, false);
        m_rttyDecoderApplet->setRttyTxPending({});   // the queue moves with the pane
    }

    m_rttyDecoderApplet = target;

    if (m_rttyDecoderApplet) {
        connect(&m_rttyDecoder, &RttyRxModel::textDecoded,
                m_rttyDecoderApplet, &PanadapterApplet::appendRttyText);
        connect(&m_rttyDecoder, &RttyRxModel::statsUpdated,
                m_rttyDecoderApplet, &PanadapterApplet::setRttyStats);
        connect(m_rttyDecoderApplet, &PanadapterApplet::rttyBaudChanged,
                &m_rttyDecoder, &RttyRxModel::setBaudRate);
        connect(m_rttyDecoderApplet, &PanadapterApplet::rttyReverseChanged,
                &m_rttyDecoder, &RttyRxModel::setReversePolarity);
        connect(&m_rttyDecoder, &RttyRxModel::offsetChanged,
                m_rttyDecoderApplet, &PanadapterApplet::setRttyOffset);
        connect(&m_rttyDecoder, &RttyRxModel::statusChanged,
                this, &MainWindow::refreshRttyRxStatus, Qt::UniqueConnection);
        refreshRttyRxStatus();
        pushRttyTxToPane();
    }
    refreshRttyInputStatus();
}

void MainWindow::refreshRttyRxStatus()
{
    if (m_rttyDecoderApplet) {
        m_rttyDecoderApplet->setRttyBackendState(m_rttyDecoder.status(), m_rttyDecoder.detail(),
                                                 m_rttyDecoder.delayNote(), m_rttyDecoder.preparing(),
                                                 m_rttyDecoder.canRetry());
    }
}

void MainWindow::rttyRxModelAction()
{
    if (sender() != m_rttyDecoderApplet) { return; }
    if (m_rttyDecoder.preparing()) { m_rttyDecoder.cancelPreparation(); }
    else { m_rttyDecoder.retry(); }
}

void MainWindow::onRttyDecoderMarkChosen(int hz)
{
    // The decoder has no mark of its own: the slice's change signal runs
    // refreshRttyDecodeState(), which hands the mark to the decoder. Only the
    // pane on screen speaks for the slice.
    if (sender() != m_rttyDecoderApplet) { return; }
    if (auto* s = activeSlice()) { s->setRttyMark(hz); }
}

void MainWindow::onRttyDecoderShiftChosen(int hz)
{
    // The decoder has no shift of its own: the slice's shift draws the
    // mark/space lines, and its change signal runs refreshRttyDecodeState(),
    // which hands it to the decoder. Only the pane on screen speaks for the
    // slice: another pan's hidden pane still holds its last value.
    if (sender() != m_rttyDecoderApplet) { return; }
    if (auto* s = activeSlice()) { s->setRttyShift(hz); }
}

void MainWindow::selectRttyRxBackend(const QString& backend)
{
    // Only the pane on screen speaks for the decoder.
    if (sender() != m_rttyDecoderApplet) { return; }
    if (!m_rttyDecoder.selectBackend(backend)) { return; }
    RttyDecodeSettings::setBackend(backend);
    // Every pan's pane shows the selection and that decoder's Sens.
    if (m_panStack) {
        for (PanadapterApplet* applet : m_panStack->allApplets()) { applet->setRttyBackend(backend); }
    } else if (m_rttyDecoderApplet) {
        m_rttyDecoderApplet->setRttyBackend(backend);
    }
    if (m_rttyDecoderApplet) {
        m_rttyDecoderApplet->clearRttyText();
        m_rttyDecoderApplet->setRttyStats(0.0f, 0.0f, false);
    }
    refreshRttyDecodeState();
}

void MainWindow::onRttyOptionsChanged(const QString& backend, const QVariantMap& options)
{
    if (sender() != m_rttyDecoderApplet) { return; }
    RttyDecodeSettings::setOptions(backend, options, RttyRxModel::defaultOptions(backend));
    m_rttyDecoder.setBackendOptions(backend, options);
}

void MainWindow::onRttyPanelCloseRequested()
{
    // The ✕ on the RTTY pane is the operator saying "I don't want this
    // window", not "hide it until something touches the slice" (#5353).
    // Record it before refreshing, or the very next refresh — a slice
    // switch, an active-pan change, or the rtty_mark echo the radio sends
    // on a band change — would recompute visibility from the mode alone
    // and put the pane straight back up.
    RttyDecodeSettings::setEnabled(false);
    refreshRttyDecodeState();
}

void MainWindow::refreshRttyDecodeState()
{
    auto* s = activeSlice();
    // Auto-activate only for RTTY mode; DIGL carries PSK31, FT8, SSTV etc.
    // Mode makes the decoder available; the persisted enable flag (default
    // True) records whether the operator wants it (#5353).
    const bool isRtty = s && s->mode() == "RTTY";
    const bool wanted = isRtty && RttyDecodeSettings::enabled();

    if (m_rttyAudio) {
        m_rttyAudio->setSlice(s);
        m_rttyAudio->setEnabled(wanted && m_rttyDecoderApplet);
    }

    setDecoderPanelVisibleOnly(m_rttyDecoderApplet, wanted,
                               &PanadapterApplet::setRttyPanelVisible);
    // Closing the pane, or moving it to another slice, ends an over on its slice.
    if (m_rttyTx) { m_rttyTx->setPaneSlice(wanted && m_rttyDecoderApplet ? s : nullptr); }

    if (!wanted) {
        if (m_rttyDecoder.isRunning()) m_rttyDecoder.stop();
        return;
    }

    // Can't push params or start without the applet — Baud and REV live in
    // its combos. Mark and Shift come from the slice.
    if (!m_rttyDecoderApplet) return;

    // Each decoder's saved settings, then the saved decoder when this build has it, else the
    // in-tree one.
    for (const QString& key : RttyRxModel::availableBackends()) {
        const QVariantMap options = RttyDecodeSettings::options(key);
        if (!options.isEmpty()) { m_rttyDecoder.setBackendOptions(key, options); }
    }
    const QString savedBackend = RttyDecodeSettings::backend();
    m_rttyDecoder.selectBackend(RttyRxModel::availableBackends().contains(savedBackend)
                                    ? savedBackend : QStringLiteral("aethersdr"));

    m_rttyDecoder.setMarkFreqHz(s->rttyMark());
    m_rttyDecoderApplet->setRttyMarkHz(s->rttyMark());
    m_rttyDecoder.setShiftHz(s->rttyShift());
    m_rttyDecoderApplet->setRttyShiftHz(s->rttyShift());
    m_rttyDecoder.setBaudRate(m_rttyDecoderApplet->rttyBaud());
    m_rttyDecoder.setReversePolarity(m_rttyDecoderApplet->rttyReverse());

    if (!m_rttyDecoder.isRunning()) m_rttyDecoder.start();
}

// ── RTTY transmit (#7814) ───────────────────────────────────────────────────

void MainWindow::wireRttyTransmit()
{
    m_rttyTx = new RttyTxModel(m_radioModel, m_audio, this);
    connect(m_rttyTx, &RttyTxModel::textSent, this, [this](const QString& text) {
        if (m_rttyDecoderApplet) { m_rttyDecoderApplet->appendRttyTxEcho(text); }
    });
    connect(m_rttyTx, &RttyTxModel::pendingChanged, this, [this](const QString& pending) {
        if (m_rttyDecoderApplet) { m_rttyDecoderApplet->setRttyTxPending(pending); }
    });
    connect(m_rttyTx, &RttyTxModel::transmittingChanged, this, &MainWindow::refreshRttyTxState);
    connect(m_rttyTx, &RttyTxModel::keyed, this, &MainWindow::refreshRttyTxState);
    connect(m_rttyTx, &RttyTxModel::stopRequestedChanged, this, &MainWindow::refreshRttyTxState);
    connect(m_rttyTx, &RttyTxModel::availabilityChanged, this, &MainWindow::refreshRttyTxState);
    connect(m_rttyTx, &RttyTxModel::configChanged, this, &MainWindow::pushRttyTxToPane);
    connect(m_rttyTx, &RttyTxModel::overEnded, this, [this](const QString& reason) {
        if (m_rttyDecoderApplet) { m_rttyDecoderApplet->setRttyTxOutcome(reason); }
        if (reason.isEmpty()) { return; }
        // Queued: leaving RTTY mode ends the over before it hides the pane.
        QMetaObject::invokeMethod(this, [this, reason] {
            if (m_rttyDecoderApplet && m_rttyDecoderApplet->rttyPanelVisible()) { return; }
            showPanadapterInterlockNotification(tr("The RTTY transmission ended. %1").arg(reason),
                                                QStringLiteral("rtty-ended"));
        }, Qt::QueuedConnection);
    });
    refreshRttyDecodeState();
    pushRttyTxToPane();
}

void MainWindow::refreshRttyTxState()
{
    if (!m_rttyTx || !m_rttyDecoderApplet) { return; }
    using Phase = PanadapterApplet::RttyTxPhase;
    const bool transmitting = m_rttyTx->isTransmitting();
    m_rttyDecoderApplet->setRttyTxAvailable(transmitting || m_rttyTx->transmitSupported());
    m_rttyDecoderApplet->setRttyTxState(!transmitting ? Phase::Idle
                                            : m_rttyTx->isStarting() ? Phase::Starting : Phase::Sending,
                                        m_rttyTx->stopRequested(),
                                        transmitting ? QString() : m_rttyTx->startRefusal());
}

void MainWindow::pushRttyTxToPane()
{
    if (!m_rttyTx || !m_rttyDecoderApplet) { return; }
    m_rttyDecoderApplet->setRttyTxConfig(m_rttyTx->config());
    m_rttyDecoderApplet->setRttyTxPending(m_rttyTx->pending());
    refreshRttyTxState();
}

void MainWindow::startRttyTx(bool send, const TxCoordinator::Request* origin)
{
    if (!m_rttyTx) { return; }
    PanadapterApplet* pane = m_rttyDecoderApplet;
    QString error;
    if (!pane || !pane->rttyPanelVisible()) {
        error = tr("Open the RTTY pane to transmit RTTY.");   // it holds Baud and REV
        showPanadapterInterlockNotification(error, QStringLiteral("rtty-refused"));
    } else {
        const bool accepted = send
            ? m_rttyTx->send(pane->rttyBaud(), pane->rttyReverse(), error, origin)
            : m_rttyTx->transmit(pane->rttyBaud(), pane->rttyReverse(), error, origin);
        if (accepted) { return; }
        pane->setRttyTxOutcome(error);
    }
    qCInfo(lcDax).noquote() << "RTTY TX: refused:" << error;
}

void MainWindow::onRttyTxStartRequested(bool send, const TxCoordinator::Request* origin)
{
    if (sender() == m_rttyDecoderApplet) { startRttyTx(send, origin); }
}

void MainWindow::onRttyTxStopRequested()
{
    if (m_rttyTx) { m_rttyTx->stopAfterQueue(); }
}

void MainWindow::onRttyTxAbortRequested()
{
    if (m_rttyTx) { m_rttyTx->abort(); }
}

void MainWindow::onRttyTxTyped(const QString& text)
{
    if (m_rttyTx && sender() == m_rttyDecoderApplet) { m_rttyTx->append(text); }
}

void MainWindow::onRttyTxBackspace()
{
    if (m_rttyTx && sender() == m_rttyDecoderApplet) { m_rttyTx->removeLast(); }
}

void MainWindow::onRttyTxTextReplaced(const QString& text)
{
    if (m_rttyTx && sender() == m_rttyDecoderApplet) { m_rttyTx->setPending(text); }
}

void MainWindow::onRttyTxConfigChanged(const RttyTxConfig& config)
{
    if (!m_rttyTx || sender() != m_rttyDecoderApplet) { return; }
    if (!m_rttyTx->setConfig(config)) {
        m_rttyDecoderApplet->setRttyTxOutcome(tr("The transmit settings could not be saved for this radio."));
    }
    m_rttyDecoderApplet->setRttyTxConfig(m_rttyTx->config());
}


#ifdef AETHER_ENABLE_RADE_V2
// RAD2 activates from the MODE, not from a button. Selecting RAD2 from any
// surface (our combos, another client, a profile load, TCI) starts the codec,
// and so does a slice that arrives in RAD2, which reports no change of mode.
void MainWindow::followRadeV2Mode(const SliceModel* slice)
{
    if (!m_radeV2 || !slice) { return; }
    if (slice->mode().compare(QLatin1String("RAD2"), Qt::CaseInsensitive) == 0) {
        m_radeV2->activate(slice->sliceId());
    } else if (m_radeV2->sliceId() == slice->sliceId()) {
        m_radeV2->deactivate();
    }
}

void MainWindow::showRadeV2OnVfo(VfoWidget* vfo)
{
    vfo->setRadeActive(true, QStringLiteral("RAD2"));
    vfo->setRadeSynced(false);
    vfo->setRadeTuneHint(m_radeV2->tuneHint());
    connect(m_radeV2.get(), &RadeV2Controller::syncChanged, vfo, &VfoWidget::setRadeSynced);
    connect(m_radeV2.get(), &RadeV2Controller::snrChanged, vfo, &VfoWidget::setRadeSnr);
    connect(m_radeV2.get(), &RadeV2Controller::freqOffsetChanged,
            vfo, &VfoWidget::setRadeFreqOffset);
    connect(m_radeV2.get(), &RadeV2Controller::tuneHintChanged,
            vfo, &VfoWidget::setRadeTuneHint);
    // Received text goes to the applet only. The VFO flag is a glanceable
    // status beside the slice marker, and up to 32 characters of decoded
    // text there would compete with the frequency readout.
}

// RAD2's GUI half; RadeV2Controller owns the rest. RAD2 is a mode the radio
// offers and routes itself, so all the GUI does is show the codec's telemetry
// and run the PC mic.
void MainWindow::onRadeV2Engaged(int sliceId)
{
    // Labelled RAD2, not RADE: the radio's own FreeDV waveform drives these same
    // widgets, and the two cannot decode each other, so the operator must be
    // able to tell which one is talking.
    if (auto* sw = spectrumForSlice(m_radioModel.slice(sliceId))) {
        if (auto* vfo = sw->vfoWidget(sliceId)) { showRadeV2OnVfo(vfo); }
    }
    if (auto* applet = m_appletPanel->radeApplet()) {
        applet->setRadeActive(true, QStringLiteral("RAD2"));
        applet->setRadeTextCaption(tr("Received Text:"));
        applet->setRadeSynced(false);
        applet->setRadeTuneHint(m_radeV2->tuneHint());
        connect(m_radeV2.get(), &RadeV2Controller::syncChanged, applet, &RadeApplet::setRadeSynced);
        connect(m_radeV2.get(), &RadeV2Controller::snrChanged, applet, &RadeApplet::setRadeSnr);
        connect(m_radeV2.get(), &RadeV2Controller::freqOffsetChanged,
                applet, &RadeApplet::setRadeFreqOffset);
        connect(m_radeV2.get(), &RadeV2Controller::tuneHintChanged,
                applet, &RadeApplet::setRadeTuneHint);
        // textDecoded(QString, float) into setRadeCallsign(QString): Qt drops the
        // confidence.
        connect(m_radeV2.get(), &RadeV2Controller::textDecoded,
                applet, &RadeApplet::setRadeCallsign);
    }
    // FreeDV Reporter: station reporting when the user has opted in.
    if (AppSettings::instance().value("FreeDvAutoReport", "False").toString() == "True") {
        startFreeDvReporting(sliceId);
    }

    // The gain follows microphoneTaken().
    if (m_audio && !m_audio->isTxStreaming()) {
        audioStartTx(m_radioModel.radioAddress(), 4991);
    }
}

// RAD2 transmits the PC mic whatever mic the radio has selected, so a radio-side
// selection must not stop capture while a slice is in RAD2, also while transmit
// is on another slice: it can come back at any time.
bool MainWindow::radeV2NeedsMicCapture() const
{
    return m_radeV2 && m_radeV2->sliceId() >= 0;
}

void MainWindow::onRadeV2ReceivingData(bool receiving)
{
    const QString shown = statusBar()->currentMessage();
    if (receiving) {
        if (!m_radeV2NoDataMessage.isEmpty() && shown == m_radeV2NoDataMessage) {
            statusBar()->clearMessage();
        }
        m_radeV2NoDataMessage.clear();
        return;
    }
    // Reported again for as long as it lasts, so another message only covers it.
    if (!shown.isEmpty() && shown != m_radeV2NoDataMessage) { return; }
    m_radeV2NoDataMessage = m_radioModel.sessionOverTailscale()
        ? tr("RAD2 isn't receiving: no data is arriving from the radio. AetherSDR's Tailscale "
             "service inside the radio doesn't carry RAD2.")
        : tr("RAD2 isn't receiving: no data is arriving from the radio. A firewall, a VPN "
             "or another program providing RAD2 may be the cause.");
    statusBar()->showMessage(m_radeV2NoDataMessage);
}

void MainWindow::onRadeV2Disengaged(int sliceId)
{
    onRadeV2ReceivingData(true);  // no longer ours to say
    stopFreeDvReporting(sliceId);

    // Left alone, the widgets keep showing the last SNR and callsign, which reads
    // as a live decode of whatever the slice moved to.
    if (auto* sw = spectrumForSlice(m_radioModel.slice(sliceId))) {
        if (auto* vfo = sw->vfoWidget(sliceId)) {
            disconnect(m_radeV2.get(), nullptr, vfo, nullptr);
            vfo->setRadeSynced(false);
            vfo->setRadeActive(false);
        }
    }
    if (auto* applet = m_appletPanel ? m_appletPanel->radeApplet() : nullptr) {
        disconnect(m_radeV2.get(), nullptr, applet, nullptr);
        applet->setRadeSynced(false);
        applet->setRadeCallsign(QString());
        applet->setRadeTextCaption(QString());  // or the FreeDV display inherits it
        applet->setRadeActive(false);
        // The radio's own FreeDV waveform may still be running on another slice.
        if (m_fdvDisplaySliceId >= 0) {
            applet->setRadeActive(true, QStringLiteral("FreeDV"));
            applet->setRadeSynced(m_fdvSynced);
        }
    }
    if (m_audio && m_radioModel.transmitModel().micSelection() != "PC"
        && m_audio->isTxStreaming()) {
        audioStopTx();
    }
}

bool MainWindow::selectRad2(SliceModel* slice)
{
    const QString rad2 =
        DigitalVoiceModeRegistry::descriptor(DigitalVoiceModeId::RadeV2).radioMode;
    if (!slice || !digitalVoiceModeSelectable(rad2)) { return false; }
    // The mode change itself starts the codec; see followRadeV2Mode().
    if (slice->mode().compare(rad2, Qt::CaseInsensitive) != 0) { slice->setMode(rad2); }
    return true;
}
#else
bool MainWindow::radeV2NeedsMicCapture() const { return false; }
#endif  // AETHER_ENABLE_RADE_V2

#ifdef HAVE_RADE_V2
RadeApplet* MainWindow::fdvApplet() const
{
#ifdef AETHER_ENABLE_RADE_V2
    if (m_radeV2 && m_radeV2->sliceId() >= 0) { return nullptr; }
#endif
    return m_appletPanel ? m_appletPanel->radeApplet() : nullptr;
}

void MainWindow::activateFdvDisplay(int sliceId)
{
    if (m_fdvDisplaySliceId == sliceId)
        return;

    if (m_fdvDisplaySliceId >= 0)
        deactivateFdvDisplay();

    m_fdvDisplaySliceId = sliceId;

    auto* s = m_radioModel.slice(sliceId);
    if (!s) return;

    if (auto* sw = spectrumForSlice(s)) {
        if (auto* vfo = sw->vfoWidget(sliceId)) {
            vfo->setRadeActive(true, QStringLiteral("FreeDV"));
            vfo->setRadeSynced(false);
        }
    }

    if (auto* applet = fdvApplet()) {
        applet->setRadeActive(true, QStringLiteral("FreeDV"));
        applet->setRadeSynced(false);
    }

    m_fdvSnrMeterIndex = m_radioModel.meterModel()
                             .findMeter("EXT_WVF", "FreeDV_SNR");

    connect(&m_radioModel.meterModel(), &MeterModel::meterUpdated,
            this, &MainWindow::onFdvMeterUpdated,
            Qt::UniqueConnection);
    connect(&m_radioModel, &RadioModel::metersChanged,
            this, &MainWindow::onFdvMetersChanged,
            Qt::UniqueConnection);

    m_fdvSynced = false;
    qCInfo(lcGui) << "MainWindow: FreeDV display activated on slice" << sliceId;
}

void MainWindow::deactivateFdvDisplay()
{
    if (m_fdvDisplaySliceId < 0)
        return;

    if (auto* s = m_radioModel.slice(m_fdvDisplaySliceId)) {
        if (auto* sw = spectrumForSlice(s)) {
            if (auto* vfo = sw->vfoWidget(m_fdvDisplaySliceId))
                vfo->setRadeActive(false);
        }
    }

    if (auto* applet = fdvApplet())
        applet->setRadeActive(false);

    disconnect(&m_radioModel.meterModel(), &MeterModel::meterUpdated,
               this, &MainWindow::onFdvMeterUpdated);
    disconnect(&m_radioModel, &RadioModel::metersChanged,
               this, &MainWindow::onFdvMetersChanged);

    m_fdvDisplaySliceId = -1;
    m_fdvSnrMeterIndex  = -1;
    m_fdvSynced         = false;
    qCInfo(lcGui) << "MainWindow: FreeDV display deactivated";
}

void MainWindow::onFdvMeterUpdated(int index, float value)
{
    if (index != m_fdvSnrMeterIndex || m_fdvDisplaySliceId < 0)
        return;

    auto* s = m_radioModel.slice(m_fdvDisplaySliceId);
    if (!s) return;
    auto* sw = spectrumForSlice(s);
    if (!sw) return;
    auto* vfo = sw->vfoWidget(m_fdvDisplaySliceId);
    if (!vfo) return;

    const bool synced = (value > -98.9f);
    if (synced != m_fdvSynced) {
        m_fdvSynced = synced;
        vfo->setRadeSynced(synced);
        if (auto* applet = fdvApplet())
            applet->setRadeSynced(synced);
    }
    if (synced) {
        vfo->setRadeSnr(value);
        if (auto* applet = fdvApplet())
            applet->setRadeSnr(value);
    }
}

void MainWindow::onFdvMetersChanged()
{
    m_fdvSnrMeterIndex = m_radioModel.meterModel()
                             .findMeter("EXT_WVF", "FreeDV_SNR");
}

#endif  // HAVE_RADE_V2

#ifdef AETHER_ENABLE_RADE_V2
void MainWindow::startFreeDvReporting(int sliceId)
{
#ifndef HAVE_WEBSOCKETS
    // RADE without WebSockets: reporter client doesn't exist, no-op. (#2204)
    Q_UNUSED(sliceId);
#else
    if (!m_freedvClient) return;
    if (!m_radeV2 || m_radeV2->sliceId() != sliceId) return;

    auto& cs = AppSettings::instance();

    // Callsign: prefer radio-stored value if "Use radio" is set and it's populated.
    QString callsign;
    if (cs.value("FreeDvUseRadioCallsign", "True").toString() == "True"
            && !m_radioModel.callsign().isEmpty()) {
        callsign = m_radioModel.callsign();
    } else {
        callsign = cs.value("FreeDvMyCallsign", "").toString().trimmed().toUpper();
    }

    // Grid: GPS (if hardware present, locked, and user prefers it), else user-saved.
    QString grid;
    if (cs.value("FreeDvUseGpsGrid", "True").toString() == "True"
            && m_radioModel.hasGpsHardware()
            && !m_radioModel.gpsGrid().isEmpty()) {
        grid = m_radioModel.gpsGrid();
    } else {
        grid = cs.value("FreeDvMyGrid", "").toString().trimmed().toUpper();
    }

    // Refuse to broadcast placeholder data to the public FreeDV Reporter
    // map — the dialog already validates this when the user toggles the
    // checkbox, but RADE auto-activation can hit this path without going
    // through the toggle, so guard here too.
    if (callsign.isEmpty() || grid.isEmpty()) {
        qCWarning(lcDxCluster)
            << "FreeDvReporting: refusing to enable — callsign or grid empty"
            << "(callsign='" << callsign << "', grid='" << grid << "')";
        return;
    }

    // Turning reporting on twice must not leave two sets of connections.
    stopFreeDvReporting(m_freedvReportSliceId);
    m_freedvReportSliceId = sliceId;

    // RAD2 is upper sideband on every band.
    const QString mode     = QString::fromLatin1(FreeDvClient::ModeRadeV2);
    const QString sideband = QStringLiteral("USB");

    const QString message = cs.value("FreeDvMyMessage", "").toString();
    const QString swVer   = QString("AetherSDR %1").arg(QCoreApplication::applicationVersion());
    const double  freqMhz = m_radioModel.slice(sliceId)
                            ? m_radioModel.slice(sliceId)->frequency() : 0.0;

    // Auto-start the WebSocket connection if not already running — reporting is
    // independent of the user's FreeDV spot subscription.
    if (!m_freedvClient->isConnected())
        QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->startConnection(); });

    QMetaObject::invokeMethod(m_freedvClient,
        [this, mode, sideband, callsign, grid, message, swVer, freqMhz] {
            m_freedvClient->setReportingMode(mode, sideband);
            m_freedvClient->enableReporting(callsign, grid, message, swVer, freqMhz);
        });

    // TX report: evaluate tune/ATU guard on the main thread so we never report
    // a tune or ATU cycle as a voice transmission. Nor a transmission on another
    // slice, which is not RADE. Unkeying always goes through, or a change of TX
    // slice during the over would leave us shown as transmitting.
    m_freedvReportConns << connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            this, [this, sliceId](bool tx) {
                const TransmitModel& txm = m_radioModel.transmitModel();
                const SliceModel* slice = m_radioModel.slice(sliceId);
                if (tx && (txm.isTuning() || txm.atuStatus() == ATUStatus::InProgress
                           || m_radioModel.tunerModel().isTuning()
                           || !m_radioModel.pttForMicrophone() || !slice || !slice->isTxSlice()))
                    return;
                QMetaObject::invokeMethod(m_freedvClient, [this, tx] {
                    m_freedvClient->reportTxState(tx);
                });
            });

    const auto updateBlanked = [this](bool tx) {
        const bool blanked = tx && !m_radioModel.fullDuplexEnabled();
        QMetaObject::invokeMethod(m_freedvClient, [this, blanked] {
            m_freedvClient->setReceiveBlanked(blanked);
        });
    };
    updateBlanked(m_radioModel.isRadioTransmitting());
    m_freedvReportConns
        << connect(&m_radioModel, &RadioModel::radioTransmittingChanged, this, updateBlanked)
        << connect(m_radeV2.get(), &RadeV2Controller::snrChanged,
                   m_freedvClient, &FreeDvClient::updateRxSnr, Qt::QueuedConnection)
        << connect(m_radeV2.get(), &RadeV2Controller::syncChanged,
                   m_freedvClient, &FreeDvClient::updateRxSynced, Qt::QueuedConnection)
        << connect(m_radeV2.get(), &RadeV2Controller::textDecoded,
                   m_freedvClient, &FreeDvClient::updateRxText, Qt::QueuedConnection);
    if (SliceModel* radeSlice = m_radioModel.slice(sliceId)) {
        m_freedvReportConns << connect(radeSlice, &SliceModel::frequencyChanged,
                m_freedvClient, &FreeDvClient::reportFreqChange, Qt::QueuedConnection);
    }
#endif  // HAVE_WEBSOCKETS
}

void MainWindow::stopFreeDvReporting(int sliceId)
{
#ifndef HAVE_WEBSOCKETS
    Q_UNUSED(sliceId);
#else
    if (!m_freedvClient || m_freedvReportSliceId < 0 || sliceId != m_freedvReportSliceId)
        return;
    m_freedvReportSliceId = -1;

    for (const QMetaObject::Connection& conn : std::as_const(m_freedvReportConns)) {
        disconnect(conn);
    }
    m_freedvReportConns.clear();

    QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->disableReporting(); });
#endif
}
#endif  // AETHER_ENABLE_RADE_V2

#ifdef HAVE_WEBSOCKETS
void MainWindow::showFreeDvReporter()
{
    if (!m_freedvReporterDialog) {
        m_freedvReporterDialog = new FreeDvReporterDialog(this);
        connect(m_freedvClient, &FreeDvClient::stationsCleared,
                m_freedvReporterDialog, &FreeDvReporterDialog::onStationsCleared,
                Qt::QueuedConnection);
        connect(m_freedvClient, &FreeDvClient::stationUpdated,
                m_freedvReporterDialog, &FreeDvReporterDialog::onStationUpdated,
                Qt::QueuedConnection);
        connect(m_freedvClient, &FreeDvClient::stationRemoved,
                m_freedvReporterDialog, &FreeDvReporterDialog::onStationRemoved,
                Qt::QueuedConnection);
        // Status message (#4231) — the client lives on m_spotThread, so the
        // send hops threads via invokeMethod (mirrors the SpotHub wiring in
        // MainWindow_Menus.cpp), and the enable/disable state comes back over
        // a queued connection.
        connect(m_freedvReporterDialog, &FreeDvReporterDialog::messageChanged,
                this, [this](const QString& msg) {
            QMetaObject::invokeMethod(m_freedvClient,
                                      [this, msg] { m_freedvClient->updateMessage(msg); });
        });
        connect(m_freedvClient, &FreeDvClient::reportingStateChanged,
                m_freedvReporterDialog, &FreeDvReporterDialog::setReportingActive,
                Qt::QueuedConnection);
        connect(m_freedvReporterDialog, &FreeDvReporterDialog::tuneRequested,
                this, [this](double freqMhz) {
            auto* sl = activeSlice();
            if (!sl) return;
            // Don't select RAD2 on a frequency the slice never actually moved
            // to — pointless if the tune itself was refused (#4125 review).
            if (tuneBlockedByGuards(sl))
                return;
            applyTuneRequest(sl, freqMhz, TuneIntent::AbsoluteJump, "freedv-reporter");
#ifdef AETHER_ENABLE_RADE_V2
            // Where RAD2 is not offered this only tunes (#2298, #4125).
            if (AppSettings::instance().value("SpotAutoSwitchMode", "True").toString() == "True") {
                selectRad2(sl);
            }
#endif
        });
        // Seed: reporting may already be on when the dialog is first opened.
        m_freedvReporterDialog->setReportingActive(
            m_freedvClient->isReportingEnabled());
        if (auto* s = activeSlice())
            m_freedvReporterDialog->setActiveSlice(s);
        // Seed with current state — bulk_update fires at connect time, before the
        // dialog exists. Without this, the table fills slowly from live events only.
        for (const auto& [sid, info] : m_freedvClient->stations().asKeyValueRange())
            m_freedvReporterDialog->onStationUpdated(sid, info);
    }
    // Resolve GPS-aware grid every open — same logic as startFreeDvReporting()
    // so km/Hdg columns work when GPS grid is active and never written to AppSettings.
    {
        auto& cs = AppSettings::instance();
        QString grid;
        if (cs.value("FreeDvUseGpsGrid", "True").toString() == "True"
                && m_radioModel.hasGpsHardware()
                && !m_radioModel.gpsGrid().isEmpty()) {
            grid = m_radioModel.gpsGrid();
        } else {
            grid = cs.value("FreeDvMyGrid", "").toString().trimmed().toUpper();
        }
        if (grid.isEmpty())
            grid = m_freedvClient->myGrid();
        m_freedvReporterDialog->setMyGrid(grid);
    }
    // Re-read the message every open so an edit made in SpotHub's FreeDV tab
    // (same FreeDvMyMessage setting) doesn't leave this field stale (#4231).
    m_freedvReporterDialog->reloadMessage();
    m_freedvReporterDialog->show();
    m_freedvReporterDialog->raise();
    m_freedvReporterDialog->activateWindow();
}
#endif

#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
bool MainWindow::startDax()
{
    if (m_daxBridge) return true;

    bool nativeReceive = false;
#ifdef HAVE_WEBSOCKETS
    nativeReceive = m_radioModel.backendCapabilities().receiveAudioExport.has_value() && tciServer();
#endif
    if (!nativeReceive && !m_radioModel.daxReceive()) {
        qCDebug(lcDax) << "MainWindow: DAX unavailable for this backend/build";
        return false;
    }

#ifdef Q_OS_MACOS
    // Only start if the macOS HAL driver bundle is installed.
    if (!macDaxDriverInstalled()) {
        qWarning() << "MainWindow: DAX HAL plugin not installed";
        QMessageBox::warning(this, "DAX Audio Driver Missing",
            "The AetherSDR DAX audio driver is not installed on this Mac.\n\n"
            "Install the DAX Virtual Audio Driver from the AetherSDR DMG package, "
            "then enable DAX again.");
        return false;
    }
#endif

    m_daxBridge = new DaxBridge(this);
    // Open only as many DAX RX devices as the radio has slices — the audio
    // device list follows the radio (#4854). maxSlices() is known here: this
    // runs on the 3 s post-connect timer, well after the radio reported it.
    if (!m_daxBridge->open(m_radioModel.maxSlices(), nativeReceive)) {
        qWarning() << "MainWindow: failed to open DAX audio bridge";
        QMessageBox::warning(this, "DAX Audio Bridge Error",
            "AetherSDR could not open the DAX audio bridge.\n\n"
            "If the DAX driver was just installed, quit and relaunch AetherSDR and try again.");
        delete m_daxBridge;
        m_daxBridge = nullptr;
        return false;
    }

    if (!nativeReceive) {
        // Acquire DAX channels only for slices with a channel assigned.
        // FlexLib creates streams on demand, not all 8 unconditionally.
        // Creating unused streams causes the radio to round-robin audio
        // across all of them, starving the active channels.
        m_daxSliceLastCh.clear();
        for (auto* s : m_radioModel.slices()) {
            int ch = s->daxChannel();
            m_daxSliceLastCh[s->sliceId()] = ch;
            if (ch >= 1 && ch <= 8) {
                m_radioModel.acquireDaxChannel(
                    ch, DaxConsumer::Bridge);
            }
        }

        // #2895: the one-shot loop above only covers slices that ALREADY have a
        // DAX channel at bridge startup (typically just slice 0 / DAX 1). When the
        // user later assigns DAX 2-4 to another slice via the UI, SliceModel only
        // sends `slice set <id> dax=<ch>` — it never sends `stream create
        // type=dax_rx`, so the radio never registers a DAX client (dax_clients
        // stays 0) and sends silence. React to per-slice channel changes here and
        // create/remove the DAX RX stream on demand, mirroring the TCI path
        // (TciServer::ensureDaxForTci, #1331/#1439) and FlexLib
        // RequestDAXRXAudioStream(channel).
        for (auto* s : m_radioModel.slices()) {
            wireDaxSlice(s);
        }
        m_daxSliceConns.append(connect(&m_radioModel, &RadioModel::sliceAdded,
                                       this, [this](SliceModel* s) {
            if (!m_daxBridge || !s) return;
            // Let onDaxChannelChanged() see a 0 -> channel transition for slices
            // restored with DAX already assigned.
            m_daxSliceLastCh[s->sliceId()] = 0;
            wireDaxSlice(s);
            // A slice can arrive already carrying a DAX channel (radio profile
            // restore); make sure its stream exists too.
            if (s->daxChannel() >= 1 && s->daxChannel() <= 8) {
                onDaxChannelChanged(s, s->daxChannel());
            }
        }));
        // A slice removed out from under us (pan close, foreign client, profile
        // load) never fires daxChannelChanged — release its channel here or the
        // bridge holds it until stopDax (a silent radio-side orphan, #3305).
        m_daxSliceConns.append(connect(&m_radioModel, &RadioModel::sliceRemoved,
                                       this, [this](int sliceId) {
            if (!m_daxBridge) return;
            const int ch = m_daxSliceLastCh.take(sliceId);
            if (ch < 1 || ch > DaxBridge::NUM_CHANNELS) { return; }
            for (auto* s : m_radioModel.slices()) {
                if (s && s->daxChannel() == ch) return;  // channel hopped slices
            }
            m_radioModel.releaseDaxChannel(
                ch, DaxConsumer::Bridge);
        }));

        m_daxBridgeAudio = m_radioModel.daxReceive()->subscribePcm(
                m_daxBridge, [bridge = m_daxBridge](int channel, const PcmFrame& frame) {
            const QByteArray pcm = frame.legacyStereo24();
            if (!pcm.isEmpty()) {
                bridge->feedDaxAudio(channel, pcm);
            }
        });
    }

    // DAX-IQ stream-status routing, the VITA-49 IQ feed, level meter, and the
    // enable/disable/rate connections are wired ONCE at construction (see the
    // "DAX IQ wiring (all platforms)" block in the constructor) — they are
    // independent of the audio bridge and must outlive a DAX-audio stop, so
    // they are deliberately NOT wired here. Persisted-enabled IQ channels are
    // restored by the applet itself on connect (restoreEnabledChannels), which
    // now runs after the construction-time wiring on every platform.

    // Wire DAX level meters
    connect(m_daxBridge, &DaxBridge::daxRxLevel,
            m_appletPanel->daxApplet(), &DaxApplet::setDaxRxLevel);
    connect(m_daxBridge, &DaxBridge::daxTxLevel,
            m_appletPanel->daxApplet(), &DaxApplet::setDaxTxLevel);

    // Wire DAX gain sliders
    connect(m_appletPanel->daxApplet(), &DaxApplet::daxRxGainChanged,
            m_daxBridge, &DaxBridge::setChannelGain);
    connect(m_appletPanel->daxApplet(), &DaxApplet::daxTxGainChanged,
            m_daxBridge, &DaxBridge::setTxGain);

    // Apply saved gains to the bridge
    auto& ss = AppSettings::instance();
    for (int i = 1; i <= 8; ++i)
        m_daxBridge->setChannelGain(i, ss.value(QStringLiteral("DaxRxGain%1").arg(i), "0.5").toString().toFloat());
    m_daxBridge->setTxGain(ss.value("DaxTxGain", "0.5").toString().toFloat());

#ifdef HAVE_WEBSOCKETS
    if (nativeReceive) {
        auto* receive = new DaxReceiveModel(m_radioModel, *tciServer(), m_daxBridge);
        connect(receive, &DaxReceiveModel::audioReady, m_daxBridge, &DaxBridge::feedDaxAudio);
        connect(receive, &DaxReceiveModel::channelReset, m_daxBridge, &DaxBridge::resetRxChannel);
        connect(receive, &DaxReceiveModel::channelSliceChanged, m_appletPanel->daxApplet(),
                [this](int channel, int sliceId) {
            m_appletPanel->daxApplet()->setReceiveChannelSlice(channel,m_radioModel.slice(sliceId));
        });
        receive->setEnabled(true);
        qCInfo(lcDax) << "MainWindow: starting receive-only DAX audio bridge";
        return true;
    }
#endif

    // Wire DAX TX: apps → bridge → AudioEngine → VITA-49.
    // AudioEngine chooses packet format/routing based on DaxTxLowLatency.
    // This is one configured shared endpoint, not an inferred process identity.
    const TxCoordinator::Producer daxProducer = m_radioModel.registerTxProducer(m_daxBridge);
    connect(&m_radioModel, &RadioModel::localTransmitEngaged, m_daxBridge,
            [this, bridge = m_daxBridge, daxProducer] {
        bridge->setTxContext(m_radioModel.captureDaxTxMedia(daxProducer));
    });
    connect(m_daxBridge, &DaxBridge::txAudioReady,
            this, [this](const QByteArray& pcm, const TxCoordinator::Context& context) {
        m_audio->feedDaxBridgeTxAudio(pcm, context);
    });

    // Save current mic selection before forcing PC audio source.
    m_savedMicSelection = m_radioModel.transmitModel().micSelection();
    m_daxMicOverrideSession = m_radioModel.controlSession();

    // The radio-native DAX route (dax=1, int16 mono).
    m_audio->setDaxTxUseRadioRoute(true);
    m_radioModel.ensureDaxTxStream(DaxTxRequestReason::HostedDaxBridge);
    m_daxMicOverrideRevision = m_radioModel.transmitModel().micSelectionIntentRevision() + 1;
    m_radioModel.transmitModel().setMicSelection(QStringLiteral("PC"));
    // Don't force dax=1 here — radio-side DAX flag follows mode changes
    // via updateDaxTxMode(). Bridge up ≠ DAX TX active. (#534)

    qInfo() << "MainWindow: starting DAX audio bridge";
    return true;
}

void MainWindow::stopDax()
{
    if (!m_daxBridge) return;

    const bool receiveOnly = m_daxBridge->isReceiveOnly();
    if (!receiveOnly) {
        m_audio->setDaxTxMode(false);
        m_audio->clearTxAccumulators();  // self-marshals
    }

    // #2895: drop the per-slice daxChannelChanged / sliceAdded reactions wired
    // in startDax() so they don't fire against a torn-down bridge.
    for (const auto& c : m_daxSliceConns) {
        disconnect(c);
    }
    m_daxSliceConns.clear();
    m_daxSliceLastCh.clear();

    disconnect(m_daxBridgeAudio);
    disconnect(m_daxBridge, &DaxBridge::txAudioReady,
               this, nullptr);

    // Release every channel the bridge holds. The backend removes a
    // radio-side stream only when the LAST holder releases, so a channel TCI
    // or RADE still uses survives a bridge teardown — the #3363/#2886 failure
    // class, now enforced structurally instead of by cross-consumer peeking
    // (#3305).
    if (!receiveOnly) {
        m_radioModel.releaseAllDaxChannels(DaxConsumer::Bridge);
    }

    // Restore original mic selection
    if (!receiveOnly && !m_savedMicSelection.isEmpty() && m_savedMicSelection != "PC"
        && m_radioModel.controlSessionCurrent(m_daxMicOverrideSession)
        && m_radioModel.transmitModel().micSelection() == QLatin1String("PC")
        && m_radioModel.transmitModel().micSelectionIntentRevision() == m_daxMicOverrideRevision) {
        m_radioModel.transmitModel().setMicSelection(m_savedMicSelection);
    }

    if (receiveOnly) {
        for (int channel = 1; channel <= DaxBridge::NUM_CHANNELS; ++channel) {
            m_appletPanel->daxApplet()->setReceiveChannelSlice(channel,nullptr);
        }
    }
    m_daxBridge->close();
    delete m_daxBridge;
    m_daxBridge = nullptr;
    qInfo() << "MainWindow: stopping DAX audio bridge";
}

// #2895: connect one slice's daxChannelChanged so a DAX channel (re)assigned
// after the bridge is already up still gets a radio-side DAX RX stream.
void MainWindow::wireDaxSlice(SliceModel* slice)
{
    if (!slice) return;
    m_daxSliceConns.append(connect(slice, &SliceModel::daxChannelChanged,
                                   this, [this, slice](int newCh) {
        if (!m_daxBridge) return;  // bridge torn down — ignore late signals
        onDaxChannelChanged(slice, newCh);
    }));
}

// Track demand only. Reasserting a slice binding from its echo would
// loop on the radio's transient unbind/rebind pair (#4009).
void MainWindow::onDaxChannelChanged(SliceModel* slice, int newCh)
{
    if (!slice || !m_daxBridge) return;
    auto* ps = m_radioModel.daxReceive();
    if (!ps) return;

    const int sliceId = slice->sliceId();
    const int oldCh = m_daxSliceLastCh.value(sliceId, 0);
    if (oldCh == newCh) return;
    // Record every transition, including 0: the tracker mirrors the slice's
    // channel so a genuine off→on retoggle is seen as 0→N and re-acquires.
    m_daxSliceLastCh[sliceId] = newCh;

    if (newCh >= 1 && newCh <= 8)
        ps->acquireDaxChannel(newCh, DaxConsumer::Bridge);
    if (oldCh >= 1 && oldCh <= 8) {
        // The Bridge's hold is per-channel, not per-slice: only release when
        // no slice references the old channel anymore (a channel can hop
        // between slices, and the moves can arrive in either order).
        bool stillWanted = false;
        for (auto* s : m_radioModel.slices()) {
            if (s && s->daxChannel() == oldCh) { stillWanted = true; break; }
        }
        if (!stillWanted)
            ps->releaseDaxChannel(oldCh, DaxConsumer::Bridge);
    }
}

// (#3626's deferred-removal + revalidation and #2895's cross-consumer
// ownership guards were absorbed into PanadapterStream's refcounted DAX
// channel manager — grace-window removal at last-holder release, per-consumer
// holds instead of tciUsing/radeUsing peeking. #3305)
#endif

// registerMidiParams() lives in MainWindow_Controllers.cpp (#3351 Phase 1a).

// ─── WFM software demodulator ────────────────────────────────────────────────
// Relocated here from MainWindow.cpp (#3407 follow-up). Per-slice software FM
// demod activated by the RxApplet/VfoWidget WFM toggles (those connects stay in
// MainWindow.cpp).

void MainWindow::activateWFM(int sliceId)
{
    if (m_wfmSliceId == sliceId) return;
    // WFM demodulates the pan's DAX IQ stream, which only a radio with a DAX
    // plane produces; on any other the demodulator starts on a stream nobody
    // feeds and its create command is dropped. The DAX panel holding the
    // button is hidden there, but refuse here too -- every entry point asks
    // the same question -- and say so instead of lighting a dead button.
    if (!m_radioModel.hasDaxStreams()) {
        qCWarning(lcDevices) << "WFM refused: this radio has no DAX IQ stream";
        showUnsupportedControlNotice();
        reflectWfmButtons(false, sliceId);   // un-stick the button that triggered us
        return;
    }
    deactivateWFM();
    if (m_radioModel.daxIqModel().stream(WfmDemodulator::DAX_CHANNEL).exists
        || m_radioModel.daxIqModel().createPending(WfmDemodulator::DAX_CHANNEL)) {
        qCWarning(lcDevices) << "WFM refused: DAX IQ channel 1 is already in use";
        statusBar()->showMessage(tr("WFM needs DAX IQ channel 1 to be free."), 5000);
        reflectWfmButtons(false, sliceId);
        return;
    }

    m_wfmCooldown = true;
    QTimer::singleShot(1000, this, [this]{ m_wfmCooldown = false; });

    auto* s = m_radioModel.slice(sliceId);
    if (!s) return;

    auto resolveAudioDevice = [this]() -> QString {
        QString deviceId = WfmSettings::audioDeviceId().trimmed();
        if (!deviceId.isEmpty())
            return deviceId;
        WfmDeviceDialog dlg(this);
        if (dlg.exec() != QDialog::Accepted || dlg.selectedDeviceId().isEmpty())
            return {};   // user cancelled
        deviceId = dlg.selectedDeviceId();
        if (dlg.rememberChoice())
            WfmSettings::setAudioDeviceId(deviceId);
        return deviceId;
    };

    const QString audioDeviceId = resolveAudioDevice();
    if (audioDeviceId.isEmpty()) {
        m_wfmSliceId = -1;
        reflectWfmButtons(false, sliceId);   // un-stick the button that triggered us
        return;
    }

    m_wfmPrevFilterLo = s->filterLow();
    m_wfmPrevFilterHi = s->filterHigh();
    s->setFilterWidth(-WfmDemodulator::FILTER_HZ, WfmDemodulator::FILTER_HZ);
    m_wfmSliceId = sliceId;

    // Centre the pan (and with it the DAX IQ stream) on the slice — once.
    // requestPanCenter() updates the local model as it puts the command on the
    // wire, so offsets computed before the radio echoes the new centre are
    // already correct — and during a profile load it defers the write instead of
    // letting it be dropped, which would have left the DAX IQ stream centred
    // somewhere the client no longer believed it was (#4142).
    // Returns whether the pan is centred on the slice NOW — a deferred
    // recenter (profile-load hold) is a promise, not a fact, and the NCO
    // must not be programmed as if it already happened.
    auto centerPanAtSlice = [this, s]() -> bool {
        const QString panId = s->panId();
        if (panId.isEmpty()) return false;
        const double freq = s->frequency();
        auto* pan = m_radioModel.panadapter(panId);
        // Effective (pending-else-model) compare suppresses re-requesting a
        // recenter already deferred in flight; "centred now" is only true
        // when the MODEL (radio truth) agrees (#4142).
        if (pan && qFuzzyCompare(m_radioModel.effectivePanCenterMhz(panId), freq))
            return qFuzzyCompare(pan->centerMhz(), freq);
        return m_radioModel.requestPanCenter(panId, freq);
    };
    centerPanAtSlice();

    m_wfmDemod = new WfmDemodulator(this);
    const RadioControlSession iqSession = m_radioModel.controlSession();
    const QPointer<PanadapterModel> iqPan(m_radioModel.panadapter(s->panId()));
    m_wfmDemod->setIqPanBinder([this, iqSession, iqPan](const QString& panId, int channel) {
        return iqPan && iqPan->panId() == panId && m_radioModel.controlSessionCurrent(iqSession)
            && m_radioModel.panadapter(panId) == iqPan
            && m_radioModel.requestPanIqBinding(iqPan, channel) != ReceiveDispatch::Unsupported;
    });
    m_wfmDemod->setVolume(static_cast<int>(s->audioGain()));
    connect(s, &SliceModel::audioGainChanged,
            m_wfmDemod, [demod = m_wfmDemod](float g) { demod->setVolume(static_cast<int>(g)); });
    m_wfmDemod->start(&m_radioModel.daxIqModel(), audioDeviceId, s->panId());
    if (!m_wfmDemod->isActive()) {
        WfmSettings::clearAudioDeviceId();
        delete m_wfmDemod;
        m_wfmDemod = nullptr;
        m_wfmSliceId = -1;
        reflectWfmButtons(false, sliceId);   // un-stick the button that triggered us
        return;
    }

    // Demod is live — reflect the real state onto both UI surfaces so the
    // surface that did NOT initiate (and any mode combo) tracks it too.
    reflectWfmButtons(true, sliceId);

    // SkyRoof policy: Doppler rides the demodulator's NCO while the pan (and
    // the DAX IQ centre) stays put — each retune is phase-continuous, so the
    // modem never unlocks and the pan is never yanked. Recentre only when the
    // slice would leave the usable IQ window (rare: at 70 cm the Doppler
    // swing is ±10 kHz vs a ±14.8 kHz window at 48 k).
    m_wfmFreqConn = connect(s, &SliceModel::frequencyChanged,
                            this, [this, s, centerPanAtSlice](double sliceFreqMhz) {
        if (!m_wfmDemod) return;
        auto* pan = m_radioModel.panadapter(s->panId());
        if (!pan) return;
        const float offsetHz = static_cast<float>(
            (sliceFreqMhz - pan->centerMhz()) * 1e6);
        if (qAbs(offsetHz) <= m_wfmDemod->maxFreqOffsetHz()) {
            m_wfmDemod->setFreqOffsetHz(offsetHz);
        } else if (centerPanAtSlice()) {
            m_wfmDemod->setFreqOffsetHz(0.0f);
        } else {
            // The recenter is deferred (profile-load hold) or could not be
            // dispatched — the DAX IQ stream is still centred where the radio
            // is. A zero offset here would tune the demod to the WRONG
            // frequency; keep best-effort audio at the clamped edge of the IQ
            // window instead. The deferred recenter self-heals at flush, and
            // the next frequencyChanged converges the offset. (#4142)
            const float maxOffsetHz = m_wfmDemod->maxFreqOffsetHz();
            m_wfmDemod->setFreqOffsetHz(
                std::clamp(offsetHz, -maxOffsetHz, maxOffsetHz));
        }
    });
}

// Always cleans up — the cooldown debounce lives in the wfmActivated
// handlers, NOT here, so activateWFM's switch-slice path can never leak a
// running demodulator (two demods writing to the same VAC device).
void MainWindow::deactivateWFM()
{
    if (m_wfmSliceId < 0) return;

    const int deactivatedSliceId = m_wfmSliceId;

    disconnect(m_wfmFreqConn);

    if (m_wfmDemod) {
        delete m_wfmDemod;
        m_wfmDemod = nullptr;
    }

    if (auto* s = m_radioModel.slice(m_wfmSliceId)) {
        if (m_wfmPrevFilterLo != 0 || m_wfmPrevFilterHi != 0)
            s->setFilterWidth(m_wfmPrevFilterLo, m_wfmPrevFilterHi);
    }

    m_wfmSliceId = -1;
    m_wfmPrevFilterLo = 0;
    m_wfmPrevFilterHi = 0;

    reflectWfmButtons(false, deactivatedSliceId);
}

// Mirror the real demod state onto the WFM toggle in the spectrum overlay DAX
// menu (the single WFM surface). It self-gates on its own slice, so passing the
// affected sliceId is enough; setWfmActive() blocks the button's signal, so this
// never loops back through the wfm handler.
void MainWindow::reflectWfmButtons(bool on, int sliceId)
{
    if (auto* sw = spectrumForSlice(m_radioModel.slice(sliceId))) {
        if (auto* menu = sw->overlayMenu())
            menu->setWfmActive(on, sliceId);
    }
}

void MainWindow::showPskReporterMapDialog()
{
    if (!m_pskReporterMapDialog) {
        auto* dlg = new PskReporterMapDialog(
            m_audio, &m_radioModel, m_propForecast, m_wsprFeed, m_pathForecast, this);
        m_pskReporterMapDialog = dlg;
    }
    m_pskReporterMapDialog->show();
    m_pskReporterMapDialog->raise();
    m_pskReporterMapDialog->activateWindow();
}


// ── Client-side voice keyer (RFC #4214) ─────────────────────────────────────
//
// The DVK panel drives either the radio's DVK or LocalVoiceKeyer. Local
// recordings come from the PC-mic tap (never keys TX), preview on this
// computer's speakers, and go on the air through GeneratedAudioTransmitter.


void MainWindow::wireLocalVoiceKeyer()
{
    m_voiceKeyer = new VoiceKeyerController(m_radioModel, m_audio, m_outputRouter, this);

    // Preview is heard on its own: live RX leaves the sink for the duration,
    // exactly as QSO-recorder and PooDoo playback do (see their handlers).
    connect(m_voiceKeyer, &VoiceKeyerController::muteRxRequested, this, [this](bool mute) {
        setRxPlaybackMute(QStringLiteral("voice-keyer-preview"), mute);
    });

    // The controller decides which keyer is bound; the panel only follows it.
    connect(m_voiceKeyer, &VoiceKeyerController::boundKeyerChanged,
            this, [this](VoiceKeyer* keyer) {
        if (m_dvkPanel) {
            m_dvkPanel->setPendingSourceNotice(QString());   // the wait is over
            m_dvkPanel->setKeyer(keyer);
        }
    });

    connect(m_voiceKeyer, &VoiceKeyerController::voxHeldOffChanged, this, [this](bool held) {
        if (m_dvkPanel)
            m_dvkPanel->setVoxHeldOff(held);
    });

    // A source change made mid-operation is applied when that operation ends,
    // not refused — so the operator has to be told, or the panel silently keeps
    // driving the other keyer while the menu already shows the new choice.
    connect(m_voiceKeyer, &VoiceKeyerController::sourceChangeDeferred,
            this, [this](VoiceKeyerSource wanted) {
        if (!m_dvkPanel)
            return;
        m_dvkPanel->setPendingSourceNotice(
            QStringLiteral("%1 keyer when this ends")
                .arg(wanted == VoiceKeyerSource::Local ? QStringLiteral("Local")
                                                       : QStringLiteral("Radio")));
    });
}

VoiceKeyerSource MainWindow::voiceKeyerSource() const
{
    return m_voiceKeyer ? m_voiceKeyer->resolvedSource() : VoiceKeyerSource::Radio;
}

void MainWindow::applyVoiceKeyerSource()
{
    if (m_voiceKeyer)
        m_voiceKeyer->refreshBinding();
}

void MainWindow::showVoiceKeyerSourceMenu(const QPoint& globalPos)
{
    const VoiceKeyerSourceSetting setting = m_voiceKeyer->sourceSetting();
    // What Automatic would pick on this radio, not the keyer bound now: with
    // Radio chosen on an unlicensed radio, "now: Radio" would hide that
    // Automatic is the way to Local.
    const bool autoLocal = resolveVoiceKeyerSource(
                               VoiceKeyerSourceSetting::Auto,
                               m_radioModel.hasVoiceKeyer(),
                               m_radioModel.licenseFeatureSeen(kDvkLicenseFeature),
                               m_radioModel.licenseFeatureEnabled(kDvkLicenseFeature),
                               m_radioModel.dvkLicenseRefused())
                           == VoiceKeyerSource::Local;

    QMenu menu(this);
    // The app-wide menu style sets one text colour for every item, which hides
    // Qt's own greying of a disabled one — restate it so an unavailable choice
    // reads as unavailable, not merely unresponsive.
    AetherSDR::ThemeManager::instance().applyStyleSheet(&menu,
        "QMenu::item:disabled, QMenu::item:disabled:checked "
        "{ color: {{color.button.foreground.disabled}}; }");
    auto* group = new QActionGroup(&menu);
    auto addChoice = [&](const QString& text, VoiceKeyerSourceSetting value) {
        QAction* a = menu.addAction(text);
        a->setCheckable(true);
        a->setChecked(setting == value);
        a->setData(static_cast<int>(value));
        group->addAction(a);
        return a;
    };
    addChoice(QStringLiteral("Automatic by radio license (now: %1)")
                  .arg(autoLocal ? QStringLiteral("Local") : QStringLiteral("Radio")),
              VoiceKeyerSourceSetting::Auto);
    // The radio's own DVK can only be chosen when this radio has one and has
    // not said the entitlement is off; a disabled action cannot be triggered.
    const QString radioUnavailable = radioVoiceKeyerUnavailableReason(
        m_radioModel.hasVoiceKeyer(),
        m_radioModel.licenseFeatureSeen(kDvkLicenseFeature),
        m_radioModel.licenseFeatureEnabled(kDvkLicenseFeature),
        m_radioModel.dvkLicenseRefused());
    QAction* radioChoice = addChoice(
        radioUnavailable.isEmpty()
            ? QStringLiteral("Radio DVK — recordings on the radio")
            : QStringLiteral("Radio DVK — %1").arg(radioUnavailable),
        VoiceKeyerSourceSetting::Radio);
    radioChoice->setEnabled(radioUnavailable.isEmpty());
    addChoice(QStringLiteral("Local — recordings on this computer"), VoiceKeyerSourceSetting::Local);
    menu.addSeparator();
    QAction* openFolder = menu.addAction(QStringLiteral("Open Local Recordings Folder"));
    openFolder->setToolTip(m_voiceKeyer->recordingsDir());

    QAction* chosen = menu.exec(globalPos);
    if (!chosen)
        return;
    if (chosen == openFolder) {
        const QString dir = m_voiceKeyer->recordingsDir();
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
        return;
    }
    m_voiceKeyer->setSourceSetting(static_cast<VoiceKeyerSourceSetting>(chosen->data().toInt()));
    updateKeyerAvailability();
}

void MainWindow::wireCquam()
{
    m_cquam = std::make_unique<CquamModel>(m_radioModel);
    m_cquam->setExternalSource({
        [this](int sliceId) { return kiwiServesSlice(sliceId); },
        [this](int sliceId, bool on) { setKiwiCquamEnabled(sliceId, on); },
    });
    m_cquam->setBlocker([this]() -> QString {
        if (m_wfmSliceId >= 0) {
            return tr("C-QUAM stereo needs DAX IQ channel 1, which WFM is using.");
        }
        return {};
    });
    connect(m_cquam.get(), &CquamModel::audioReady,
            m_audio, &AudioEngine::feedDecodedSpeech, Qt::QueuedConnection);
    m_cquam->setOutputAvailable(m_audio->isRxOutputOpen());
    connect(m_audio, &AudioEngine::rxOutputOpenChanged,
            m_cquam.get(), &CquamModel::setOutputAvailable, Qt::QueuedConnection);
    connect(m_cquam.get(), &CquamModel::statusMessage, this,
            [this](const QString& text) { statusBar()->showMessage(text, 5000); });
}

void MainWindow::wireIqRecorder()
{
    m_iqRecorder = std::make_unique<IqRecorderModel>(m_radioModel);
    m_appletPanel->iqRecorderApplet()->setModel(m_iqRecorder.get());
    // The applet may be closed or out of sight when a recording ends by itself.
    connect(m_iqRecorder.get(), &IqRecorderModel::statusMessage, this,
            [this](const QString& text) { statusBar()->showMessage(text, 5000); });
}

} // namespace AetherSDR
