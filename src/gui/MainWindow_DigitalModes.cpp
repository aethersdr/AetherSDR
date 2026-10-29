// MainWindow_DigitalModes.cpp — digital-mode subsystems: RADE, classic FreeDV
// (FDVU/FDVL) display/meters/Reporter, DAX start/stop and per-slice channels,
// AX.25 / AetherModem with KISS TNC, RTTY decoder routing, WFM software demod
// with NCO-Doppler tracking (DAX IQ, #3407).

#include "MainWindow.h"
#include "DvkAvailabilityGate.h"
#include "DvkPanel.h"
#include "VoiceModeGate.h"
#include "core/ThemeManager.h"
#include "models/VoiceKeyerController.h"

#include <QActionGroup>
#include <QDesktopServices>
#include <QDir>
#include <QMenu>
#include <QUrl>
#include "DStarAvailabilityGate.h"
#include "core/AppActivity.h"

#include "AppletPanel.h"
#include "Ax25HfPacketDecodeDialog.h"
#include "PskReporterMapDialog.h"
#include "DaxApplet.h"
#include "DecoderInputHint.h"
#include "PhoneCwApplet.h"
#include "RxApplet.h"
#include "VfoWidget.h"
#include "DaxIqApplet.h"
#include "MainWindowHelpers.h"
#include "PanadapterApplet.h"
#include "PanadapterStack.h"
#include "RttyDecodeSettings.h"
#include "models/CwDecodeSettings.h"
#include "SpectrumOverlayMenu.h"
#include "SpectrumWidget.h"
#include "WfmDeviceDialog.h"
// RadeApplet is display-only and serves BOTH engines (§10.20b), so its include
// is not tied to V1. RADEEngine is V1's codec and stays behind HAVE_RADE.
#if defined(HAVE_RADE) || defined(HAVE_RADE_V2)
#include "RadeApplet.h"
#endif
#ifdef HAVE_RADE
#include "core/RADEEngine.h"
#endif
#ifdef AETHER_ENABLE_RADE_V2
#include "core/RADEV2Engine.h"
#include "core/backends/flex/FlexWaveformTransport.h"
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
#include "core/WfmDemodulator.h"
#include "core/WfmSettings.h"
#include "models/BandPlanManager.h"
#include "models/RadioModel.h"
#include "models/DaxReceiveModel.h"
#include "models/SliceModel.h"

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
    }
    refreshRttyInputStatus();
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


#ifdef AETHER_ENABLE_RADE_V2
// ─── RADE V2 ───────────────────────────────────────────────────────────────
//
// Read activateRADE() below for the contrast; that is the point of keeping the
// two side by side rather than generalising one into the other.
//
// V1 activation rewrites the slice's mode to DIGU/DIGL, forces `audio_mute=1`,
// remembers the previous mute so it can be put back, acquires a DAX channel
// with reference counting, and grafts a parallel "RADE" badge onto a slice the
// radio believes is in a plain digital mode. Every one of those is a
// consequence of the radio not knowing what RADE is.
//
// Here the radio does know. `RAD2` is a registered waveform mode, so the slice
// is genuinely in it, the radio routes its audio through us natively, and none
// of the above exists: no mute, no DAX, no mode rewrite, no badge, nothing to
// strand if activation fails halfway.
//
// What replaces all of it is a registration handshake (§7.1 R1) and a pair of
// UDP streams, both owned by FlexWaveformTransport.
// Register the waveform with the radio. THIS is what puts `RAD2` in the mode
// dropdown, and it has to happen before anyone can select it.
//
// ─── The deadlock this exists to avoid ─────────────────────────────────────
// A slice's mode list comes from the RADIO (`mode_list` in slice status), and
// the radio only advertises `RAD2` once a waveform by that name is registered
// on our connection. The first cut of this code registered inside
// activateRADEV2(), which is triggered by the slice mode BECOMING RAD2 — so
// the mode could never appear, could never be selected, and the registration
// could never run. The dropdown simply had no RAD2 in it, with nothing logged,
// nothing failing, and nothing to grep for.
//
// §7.1 R8 is what makes the fix trivial: registration needs no slice and no
// panadapter. It is a property of the CONNECTION, not of a slice — which is
// also exactly how the §10.4 experiment was run, with a script registering the
// waveform first and a slice being put into it afterwards.
void MainWindow::ensureRadeV2Waveform()
{
    if (m_radeV2Transport) return;
    if (!m_radioModel.isConnected()) return;

    // The Flex Waveform API is a Flex protocol. AetherSDR carries three
    // backends behind IRadioBackend (flex / hl2 / sim) and will carry more; on
    // the others `sendCmd` reaches nothing at all, so the registration would be
    // written into a void and the reply callback carrying the six stream ids
    // would never fire. No error, no timeout, no audio — the exact silent-hang
    // shape §7.1 is full of. Refuse up front instead.
    if (!m_radioModel.usesFlexCommandPlane())
        return;

    // §7.2 — the transport is HANDED its way onto the wire. `FlexBackend` is
    // not modified and does not know RADE exists; the dependency points one way
    // and rade_v2_backend_boundary_test enforces it.
    //
    // The sink is RadioModel::sendCmdPublic rather than
    // IRadioBackend::invokeExtension for a measured reason, recorded here
    // because the wrong choice compiles and half-works: invokeExtension CANNOT
    // CARRY A REPLY BODY. It answers extensionResult(requestId, true), which
    // acknowledges *dispatch*, not the radio's response. `waveform create`
    // returns the six stream ids in its reply body (§7.1 R7) and there is no
    // other way to learn them.
    m_radeV2Transport = new FlexWaveformTransport(this);
    m_radeV2Transport->setCommandSink(
        [this](const QString& cmd, FlexWaveformProvider::ReplyFn onReply) {
            m_radioModel.sendCmdPublic(cmd, onReply);
        });
    m_radeV2Transport->setRadioAddress(m_radioModel.radioAddress());

    connect(m_radeV2Transport, &FlexWaveformTransport::failed, this,
            [this](const QString& reason) {
        // Warned rather than swallowed: the visible symptom of a failed
        // registration is a mode that never appears, which looks like nothing
        // at all happening.
        qCWarning(lcRade) << "MainWindow: RAD2 waveform registration failed —"
                          << reason << "— RAD2 will not be offered";
    });
    connect(m_radeV2Transport, &FlexWaveformTransport::ready, this, [this]() {
        // ─── Registering with the RADIO is only half of it ─────────────────
        //
        // `DigitalVoiceModeRegistry` gates slice claims on the mode being
        // *running*: SliceModel::setMode() resolves RAD2 through the registry
        // and calls transferSlice(), which refuses with "The requested
        // digital-voice mode is not running" unless activateMode() has been
        // called. On that refusal setMode() RETURNS EARLY — so `m_mode` is
        // never assigned, no `slice set mode=` is sent, and modeChanged()
        // never fires.
        //
        // The result is a uniquely confusing failure, seen on air: the mode
        // combo shows RAD2 (it holds its own selection), while the slice is
        // still in USB — the buttons beside it say USB, the audio is USB, and
        // keying produces no waveform. Nothing looks broken except that
        // nothing happened.
        //
        // D-STAR satisfies this gate when its helper process starts
        // (DigitalVoiceWaveformProcess.cpp:271). The exact analogue for RAD2
        // is HERE: the waveform now exists on the radio, so the mode is
        // genuinely available to be claimed.
        QString ownershipError;
        if (!DigitalVoiceModeRegistry::instance().activateMode(
                DigitalVoiceModeId::RadeV2, &ownershipError)) {
            // Expected when D-STAR already holds the registry — one
            // digital-voice mode at a time, by design.
            qCWarning(lcRade) << "MainWindow: RAD2 registered with the radio but"
                              << "cannot claim a slice —" << ownershipError;
            return;
        }
        qCInfo(lcRade) << "MainWindow: RAD2 waveform registered — the radio now"
                          " offers it in each slice's mode list";
    });

    // Binds the UDP port, then registers — in that order, because §7.1 R1 sends
    // `udpport` last and the number has to exist first.
    if (!m_radeV2Transport->start()) {
        qCWarning(lcRade) << "MainWindow: RAD2 transport failed to bind a UDP port";
        m_radeV2Transport->deleteLater();
        m_radeV2Transport = nullptr;
    }
}

void MainWindow::teardownRadeV2Waveform()
{
    deactivateRADEV2();
    if (m_radeV2Transport) {
        m_radeV2Transport->stop();          // `waveform remove`
        m_radeV2Transport->deleteLater();
        m_radeV2Transport = nullptr;
    }
    // Release the registry claim taken on registration, or the next session —
    // and any other digital-voice mode — finds RAD2 still holding it.
    DigitalVoiceModeRegistry::instance().deactivateMode(DigitalVoiceModeId::RadeV2);
}

void MainWindow::activateRADEV2(int sliceId)
{
    if (m_radeV2SliceId == sliceId && m_radeV2Engine)
        return;
    if (m_radeV2SliceId >= 0 && m_radeV2SliceId != sliceId)
        deactivateRADEV2();

    auto* s = m_radioModel.slice(sliceId);
    if (!s) return;

    // Normally already registered — the slice could not be in RAD2 otherwise,
    // because the mode would never have been offered. Kept for the path where
    // the radio restores the mode across a reconnect.
    ensureRadeV2Waveform();
    if (!m_radeV2Transport) {
        qCWarning(lcRade) << "MainWindow: slice" << sliceId
                          << "is in RAD2 but no waveform is registered";
        return;
    }

    // The waveform's TX pump is driven by the radio's `tx_stream_in` for THIS
    // slice, so it has to be the TX slice to transmit at all. Unlike V1 there
    // is no failure path that needs the previous owner restored — nothing else
    // has been mutated yet at this point.
    if (!s->isTxSlice())
        s->setTxSlice(true);

    m_radeV2SliceId = sliceId;

    // ─── Engine: worker thread ─────────────────────────────────────────────
    m_radeV2Engine = new RADEV2Engine;   // no parent — moved to the worker
    m_radeV2Thread = new QThread(this);
    m_radeV2Thread->setObjectName("RADEV2Engine");
    m_radeV2Engine->moveToThread(m_radeV2Thread);
    connect(m_radeV2Thread, &QThread::finished, m_radeV2Engine, &QObject::deleteLater);
    m_radeV2Thread->start();

    bool ok = false;
    QMetaObject::invokeMethod(m_radeV2Engine, [this, &ok]() {
        ok = m_radeV2Engine->start();
    }, Qt::BlockingQueuedConnection);
    if (!ok) {
        qCWarning(lcRade) << "MainWindow: RADE V2 engine failed to start";
        deactivateRADEV2();
        return;
    }

    // ─── The seam ──────────────────────────────────────────────────────────
    //
    // Signals, not an interface pointer, precisely so these cross-thread hops
    // are the compiler's problem and not the caller's. Every one of them is
    // between the main thread and the worker, so they auto-queue; they are
    // spelled Qt::QueuedConnection anyway, because a reader should not have to
    // deduce the threading from where the objects happen to live.
    connect(m_radeV2Transport, &FlexWaveformTransport::rxPassband,
            m_radeV2Engine, &RADEV2Engine::onRxPassband, Qt::QueuedConnection);
    connect(m_radeV2Transport, &FlexWaveformTransport::txClockTick,
            m_radeV2Engine, &RADEV2Engine::onTxClockTick, Qt::QueuedConnection);

    connect(m_radeV2Engine, &RADEV2Engine::decodedAudioReady,
            m_radeV2Transport, &FlexWaveformTransport::submitDecodedAudio,
            Qt::QueuedConnection);
    connect(m_radeV2Engine, &RADEV2Engine::modulatedAudioReady,
            m_radeV2Transport, &FlexWaveformTransport::submitModulatedAudio,
            Qt::QueuedConnection);

    // §7.1 T3, and the reason the drain is started BY THE CODEC rather than
    // from the PTT hook directly: only the codec knows when the over is really
    // over, and the transport's synthesized clock does not start by itself. If
    // nothing starts it the tail is never transmitted and readyToUnkey() never
    // arrives, so the carrier is held until something else rescues it.
    // See RADEV2Engine::txTailQueued().
    connect(m_radeV2Engine, &RADEV2Engine::txTailQueued,
            m_radeV2Transport, &FlexWaveformTransport::requestEndTx,
            Qt::QueuedConnection);
    connect(m_radeV2Engine, &RADEV2Engine::txTailComplete,
            m_radeV2Transport, &FlexWaveformTransport::notifyTxTailComplete,
            Qt::QueuedConnection);

    // ─── Telemetry → GUI (§10.20b) ─────────────────────────────────────────
    //
    // The engine has always emitted these; nothing consumed them, so a
    // successful live decode gave the operator audio and no way to tell
    // whether it was synced, at what SNR, or from whom. The widgets already
    // have the setters — this reuses V1's surfaces rather than adding any.
    //
    // textDecoded(QString, float) connects to setRadeCallsign(QString): Qt
    // drops the trailing confidence argument. V1 feeds the same slot from its
    // EOO frame; V2 carries the callsign inline instead (§9.2), so the source
    // differs but the destination is identical.
    //
    // ⛔ DELIBERATELY NOT WIRED: the FreeDV Reporter client, which V1 does
    // connect (see the V1 block above). RAD2 is experimental, and reporting
    // its spots would put development traffic on a live network where it
    // cannot be distinguished from real activity. This asymmetry with V1 is a
    // decision, not an oversight — do not "fix" it without asking the
    // operator.
    if (auto* sw = spectrumForSlice(m_radioModel.slice(sliceId))) {
        if (auto* vfo = sw->vfoWidget(sliceId)) {
            // Labelled RAD2, not RADE. Both engines can be built into the same
            // binary and both drive these same widgets, so an indicator that
            // said "RADE" either way would leave the operator unable to tell
            // which one produced the SNR they are looking at.
            vfo->setRadeActive(true, QStringLiteral("RAD2"));
            vfo->setRadeSynced(false);
            connect(m_radeV2Engine, &RADEV2Engine::syncChanged,
                    vfo, &VfoWidget::setRadeSynced, Qt::QueuedConnection);
            connect(m_radeV2Engine, &RADEV2Engine::snrChanged,
                    vfo, &VfoWidget::setRadeSnr, Qt::QueuedConnection);
            connect(m_radeV2Engine, &RADEV2Engine::freqOffsetChanged,
                    vfo, &VfoWidget::setRadeFreqOffset, Qt::QueuedConnection);
            // Received text is deliberately NOT shown on the VFO flag — it
            // goes to the applet only. The flag is a glanceable status
            // indicator beside the slice marker; arbitrary decoded text there
            // competes with the frequency readout for the operator's eye and
            // can be up to 15 characters. The applet has room to label it.
        }
    }

    if (auto* applet = m_appletPanel->radeApplet()) {
        applet->setRadeActive(true, QStringLiteral("RAD2"));
        applet->setRadeTextCaption(tr("Received Text:"));
        applet->setRadeSynced(false);
        connect(m_radeV2Engine, &RADEV2Engine::syncChanged,
                applet, &RadeApplet::setRadeSynced, Qt::QueuedConnection);
        connect(m_radeV2Engine, &RADEV2Engine::snrChanged,
                applet, &RadeApplet::setRadeSnr, Qt::QueuedConnection);
        connect(m_radeV2Engine, &RADEV2Engine::freqOffsetChanged,
                applet, &RadeApplet::setRadeFreqOffset, Qt::QueuedConnection);
        connect(m_radeV2Engine, &RADEV2Engine::textDecoded,
                applet, &RadeApplet::setRadeCallsign, Qt::QueuedConnection);
    }

    // ─── Mic ───────────────────────────────────────────────────────────────
    //
    // §9 — the transmit CLOCK comes from `tx_stream_in` (§7.1 T1) and the
    // AUDIO comes from AudioEngine. Keeping those separate is what makes
    // "can tx_stream_in carry usable mic audio" (§10.9 D: flowing, but silent)
    // an open question rather than a blocker.
    //
    // setRadeMode() is the raw-mic tap: onTxAudioReady() emits txRawPcmReady
    // and returns before the Opus voice path. V2 wants exactly that and
    // nothing else — the modulated audio goes out our own waveform stream, so
    // sendModemTxAudio()/dax_tx is never involved.
    // Restore client-side mic gain for RADE. The radio's mic input is unused in
    // RADE mode so PcMicGain applies regardless of the current mic_selection.
    {
        const int gain = AppSettings::instance().value("PcMicGain", 100).toInt();
        m_audio->setPcMicGain(gain);
    }

    // Start mic capture if not already running
    if (!m_audio->isTxStreaming()) {
        audioStartTx(m_radioModel.radioAddress(), 4991);
    }

    m_audio->setRadeMode(true);
    connect(m_audio, &AudioEngine::txRawPcmReady,
            m_radeV2Engine, &RADEV2Engine::feedTxAudio, Qt::QueuedConnection);

    // ─── PTT & TxCoordinator authority ────────────────────────────────────
    //
    // The contract from §7.1 T3: after the operator unkeys, the ~120 ms EOO
    // tail still has to go out, and it cannot ride the normal pump because the
    // radio has stopped asking. So the unkey is INTERCEPTED, the tail is
    // clocked out on a synthesized clock, and only readyToUnkey() releases the
    // transmitter.
    //
    // Layer 1 — PttOffHook fires BEFORE setMox(false), so the carrier is still
    // up while the tail drains.
    m_radioModel.transmitModel().setPttOffHook(
            [this](TransmitModel::PttRelease release) {
        if (m_radeV2UnkeyPending) return;
        m_radeV2UnkeyPending = true;
        // Captured, not reconstructed later: the release carries the fence for
        // this specific over (TransmitModel.h's own warning).
        m_radeV2PttRelease = std::move(release);
        if (m_audio) {
            QMetaObject::invokeMethod(m_audio, [audio = m_audio] {
                audio->setRawMicrophoneContext({});
            }, Qt::QueuedConnection);
        }
        QMetaObject::invokeMethod(m_radeV2Engine, [this]() {
            m_radeV2Engine->endTx();
        }, Qt::QueuedConnection);
    });

    // Layer 2 — the transport has clocked the whole tail out. THIS, and only
    // this, is when the carrier may drop. It fires on every exit path the
    // transport has (complete / timeout / cancel / never-keyed), so a stuck
    // codec cannot hold the transmitter keyed indefinitely: a truncated EOO is
    // a decode problem, a stuck carrier is an interference problem.
    connect(m_radeV2Transport, &FlexWaveformTransport::readyToUnkey, this, [this]() {
        if (!m_radeV2UnkeyPending) return;
        m_radeV2UnkeyPending = false;
        m_radeV2TxActive = false;

        if (m_audio) {
            QMetaObject::invokeMethod(m_audio, [audio = m_audio] {
                audio->setRawMicrophoneContext({});
            }, Qt::QueuedConnection);
        }

        // Prefer the captured release: it is fenced to the over whose tail just
        // drained, so it is a no-op if that over has already been superseded.
        // setTransmit(false) is the fallback for an unkey that was never
        // intercepted — Layer 3's hardware-PTT and interlock paths, which
        // provide no release.
        const TransmitModel::PttRelease release = m_radeV2PttRelease;
        m_radeV2PttRelease = {};
        if (release.current()) {
            release.release();
        } else if (!release.isCurrent) {
            m_radioModel.setTransmit(false);
        }
    });

    // Layer 3 — MOX edges and PTT intent. Key: acquire media authority from
    // TxCoordinator (#5659) and reset the codec for a new over (§7.1 T9's
    // fourth obligation lives inside beginTx() — flush() is terminal, so the
    // resampler must be reset or the SECOND over is silent). Unkey without an
    // interception (hardware PTT, interlock) still has to drain the tail.
    const TxCoordinator::Producer radeV2Producer = m_radioModel.registerTxProducer(m_radeV2Engine);
    const auto beginOver = [this, radeV2Producer] {
        if (!m_radeV2Engine || !m_radeV2Transport) return;
        if (m_radeV2TxActive && !m_radeV2UnkeyPending) return;

        m_radeV2TxActive = true;
        m_radeV2UnkeyPending = false;
        m_radeV2Transport->beginTx();

        const TxCoordinator::Context context = m_radioModel.captureTxMedia(radeV2Producer);
        if (m_audio) {
            QMetaObject::invokeMethod(m_audio, [audio = m_audio, context] {
                audio->setRawMicrophoneContext(context);
            }, Qt::QueuedConnection);
        }

        QMetaObject::invokeMethod(m_radeV2Engine, [this]() {
            m_radeV2Engine->beginTx();
        }, Qt::QueuedConnection);
    };

    m_radeV2PttIntentConn = connect(&m_radioModel, &RadioModel::localTransmitEngaged, this, beginOver);
    m_radeV2MoxConn = connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
                              this, [this, beginOver](bool tx) {
        if (!m_radeV2Engine || !m_radeV2Transport) return;
        if (tx) {
            beginOver();
        } else if (!m_radeV2UnkeyPending && m_radeV2TxActive) {
            m_radeV2UnkeyPending = true;
            if (m_audio) {
                QMetaObject::invokeMethod(m_audio, [audio = m_audio] {
                    audio->setRawMicrophoneContext({});
                }, Qt::QueuedConnection);
            }
            QMetaObject::invokeMethod(m_radeV2Engine, [this]() {
                m_radeV2Engine->endTx();
            }, Qt::QueuedConnection);
        }
    });

    // ─── Callsign (§9.2, framing provisional) ──────────────────────────────
    {
        auto& cs = AppSettings::instance();
        QString callsign;
        if (cs.value("FreeDvUseRadioCallsign", "True").toString() == "True"
                && !m_radioModel.callsign().isEmpty()) {
            callsign = m_radioModel.callsign();
        } else {
            callsign = cs.value("FreeDvMyCallsign", "").toString().trimmed().toUpper();
        }
        if (!callsign.isEmpty()) {
            QMetaObject::invokeMethod(m_radeV2Engine, [this, callsign]() {
                m_radeV2Engine->setTxCallsign(callsign);
            }, Qt::QueuedConnection);
        } else {
            // V1 warns here and V2 did not, which made an unconfigured callsign
            // indistinguishable from a working one. The data symbol is STICKY
            // (rade_tx_v2.c:48): never setting it transmits a continuous run of
            // -1 with no queue to starve and no underrun to report, so the
            // channel looks alive from every angle and carries nothing. On air
            // that costs a whole transmission before anyone notices.
            qCWarning(lcRade) << "MainWindow: RAD2 TX callsign not set — the "
                                 "inline data channel will transmit nothing; "
                                 "configure callsign in SpotHub FreeDV tab";
        }
    }

    // ─── Diagnostics ───────────────────────────────────────────────────────
    //
    // §7.1b — SYNC IS NOT A CHECK ON ANYTHING. A conjugation error still
    // acquires, stays acquired, and emits MORE frames than correct input; the
    // SNR estimate is the only tell, and it is a ~29 dB one. So the two are
    // always logged together, and any future RAD2 display must show them
    // together for the same reason.
    connect(m_radeV2Engine, &RADEV2Engine::syncChanged, this, [this](bool synced) {
        qCInfo(lcRade) << "RADE V2: sync" << synced
                       << "snr" << (m_radeV2Engine ? m_radeV2Engine->snrDb() : 0.0f) << "dB";
    }, Qt::QueuedConnection);

    // Deactivate if the slice leaves RAD2 by any path — another client, a
    // profile load, TCI. §7.1 N1 says the radio reverts the slice cleanly on
    // its own, so this is about tearing down OUR side, not about rescuing the
    // radio's.
    m_radeV2ModeConn = connect(s, &SliceModel::modeChanged,
                               this, &MainWindow::onRadeV2SliceModeChanged,
                               Qt::UniqueConnection);

    qCInfo(lcRade) << "MainWindow: RADE V2 codec running on slice" << sliceId;
}

void MainWindow::deactivateRADEV2()
{
    if (m_radeV2SliceId < 0 && !m_radeV2Engine && !m_radeV2Transport)
        return;

    if (m_radeV2SliceId >= 0) {
        if (auto* s = m_radioModel.slice(m_radeV2SliceId))
            disconnect(s, &SliceModel::modeChanged,
                       this, &MainWindow::onRadeV2SliceModeChanged);

        // §10.20b — clear the telemetry surfaces. Qt drops the connections
        // itself when the engine is destroyed, so this is not about dangling
        // pointers: it is about the widgets. Left alone they keep showing
        // "RADE active" with the last SNR and callsign from an engine that
        // has stopped, which reads as a live decode of whatever the slice
        // moved to.
        if (auto* sw = spectrumForSlice(m_radioModel.slice(m_radeV2SliceId))) {
            if (auto* vfo = sw->vfoWidget(m_radeV2SliceId)) {
                if (m_radeV2Engine) disconnect(m_radeV2Engine, nullptr, vfo, nullptr);
                vfo->setRadeSynced(false);
                vfo->setRadeCallsign(QString());
                vfo->setRadeActive(false);
            }
        }
        if (auto* applet = m_appletPanel ? m_appletPanel->radeApplet() : nullptr) {
            if (m_radeV2Engine) disconnect(m_radeV2Engine, nullptr, applet, nullptr);
            applet->setRadeSynced(false);
            applet->setRadeCallsign(QString());
            // Reset the caption too, or a later V1 session inherits V2's.
            applet->setRadeTextCaption(QString());
            applet->setRadeActive(false);
        }

        m_radeV2SliceId = -1;
    }

    m_radioModel.transmitModel().clearPttOffHook();
    disconnect(m_radeV2PttIntentConn);
    disconnect(m_radeV2MoxConn);
    disconnect(m_radeV2ModeConn);
    m_radeV2UnkeyPending = false;
    m_radeV2TxActive = false;

    // For hardware mics, reset to full gain — the radio controls hardware levels.
    // PC mic keeps its PcMicGain so SSB sessions are unaffected.
    if (m_radioModel.transmitModel().micSelection() != "PC") {
        m_audio->setPcMicGain(100);
        if (m_audio->isTxStreaming()) {
            audioStopTx();
        }
    }

    if (m_audio) {
        m_audio->setRawMicrophoneContext({});
        m_audio->setRadeMode(false);
        if (m_radeV2Engine)
            disconnect(m_audio, &AudioEngine::txRawPcmReady, m_radeV2Engine, nullptr);
    }

    // The transport deliberately SURVIVES this. Deactivation means the slice
    // left RAD2, not that the mode should stop being offered — tearing the
    // registration down here would remove RAD2 from the dropdown the moment
    // the operator switched away from it, and they could never switch back.
    // Only a disconnect (teardownRadeV2Waveform) unregisters.
    if (m_radeV2Transport && m_radeV2Engine) {
        disconnect(m_radeV2Transport, nullptr, m_radeV2Engine, nullptr);
        disconnect(m_radeV2Engine, nullptr, m_radeV2Transport, nullptr);
    }

    if (m_radeV2Engine) {
        QMetaObject::invokeMethod(m_radeV2Engine, &RADEV2Engine::stop,
                                  Qt::BlockingQueuedConnection);
        if (m_radeV2Thread) {
            m_radeV2Thread->quit();
            m_radeV2Thread->wait(2000);
            m_radeV2Thread->deleteLater();
            m_radeV2Thread = nullptr;
        }
        m_radeV2Engine = nullptr;   // deleteLater on thread finish owns it
    }

    qCInfo(lcRade) << "MainWindow: RADE V2 deactivated";
}

void MainWindow::onRadeV2SliceModeChanged(const QString& mode)
{
    // RAD2 is the mode — so leaving it IS the deactivation. Contrast V1, whose
    // equivalent watches for the slice leaving DIGU/DIGL because its real mode
    // was never RADE in the first place, and whose job is to make sure a
    // stranded `audio_mute=1` gets cleared. There is no mute here to strand.
    if (mode.compare(QLatin1String("RAD2"), Qt::CaseInsensitive) != 0)
        deactivateRADEV2();
}
#endif  // AETHER_ENABLE_RADE_V2

#ifdef HAVE_RADE
void MainWindow::activateRADE(int sliceId)
{
    // Guard against duplicate activation (VfoWidget + RxApplet both selecting RADE)
    if (m_radeSliceId == sliceId && m_radeEngine && m_radeEngine->isActive())
        return;

    // If RADE is already active on a different slice, deactivate it first
    if (m_radeSliceId >= 0 && m_radeSliceId != sliceId)
        deactivateRADE();

    auto* s = m_radioModel.slice(sliceId);
    if (!s) return;

    // RADE receives DAX channel audio (PanadapterStream::daxPcmReady), and only
    // a Flex backend has a PanadapterStream. Decline before anything below
    // mutates station state (TX badge, PTT-off hook, setRadeMode(), mic
    // capture), which would otherwise leave a half-RADE radio. Mirrors
    // startDax()'s guard.
    if (!m_radioModel.panStream()) {
        qCWarning(lcRade) << "MainWindow: RADE needs DAX audio, which this radio"
                          << "does not provide — refusing to activate on slice"
                          << sliceId;
        // Un-stick the control that asked. RADE is selected by a TOGGLE
        // (RxApplet/VfoWidget::radeActivated), not by the slice mode — it runs
        // on an ordinary DIGU/DIGL slice — so the slice's mode is the
        // operator's choice and is deliberately left alone. What must be reset
        // is the toggle, which has already drawn itself active; the same three
        // setters deactivateRADE() uses, so a decline and a teardown leave the
        // UI in the identical state.
        if (auto* sw = spectrumForSlice(s)) {
            if (auto* vfo = sw->vfoWidget(sliceId))
                vfo->setRadeActive(false);
        }
        if (m_appletPanel) {
            m_appletPanel->phoneCwApplet()->setRadeActive(false);
            if (auto* applet = m_appletPanel->radeApplet())
                applet->setRadeActive(false);
        }
        QMessageBox::warning(this, tr("RADE Unavailable"),
            tr("RADE needs DAX audio, which this radio does not provide.\n\n"
               "RADE's modem receives on a DAX channel, and only a FlexRadio "
               "offers one."));
        return;
    }

    // Capture TX slice owner before potentially moving the badge, so the
    // failure path can restore it.  -1 means no TX slice existed.
    int prevTxSliceId = sliceId;
    if (!s->isTxSlice()) {
        prevTxSliceId = -1;
        for (auto* sl : m_radioModel.slices()) {
            if (sl && sl->isTxSlice()) { prevTxSliceId = sl->sliceId(); break; }
        }
    }

    // RADE needs to be the TX slice so it can transmit modem audio.
    // Move TX badge to the RADE slice automatically.
    if (!s->isTxSlice())
        s->setTxSlice(true);

    // Set radio mode to DIGU/DIGL (passthrough for OFDM modem).
    // Use band convention from BandDefs to pick sideband — 60m is USB
    // despite being below 10 MHz (#875).
    double freqMhz = s->frequency();
    QString mode = "DIGU";
    for (const auto& band : AetherSDR::kBands) {
        if (freqMhz >= band.lowMhz && freqMhz <= band.highMhz) {
            mode = (QString(band.defaultMode) == "LSB") ? "DIGL" : "DIGU";
            break;
        }
    }
    const QString prevMode       = s->mode();
    const int     prevFilterLow  = s->filterLow();
    const int     prevFilterHigh = s->filterHigh();
    s->setMode(mode);
    if (mode == "DIGL")
        s->setFilterWidth(-2250, -750);
    else
        s->setFilterWidth(750, 2250);

    // Remember which slice and its previous mute state
    m_radeSliceId = sliceId;
    m_radePrevMute = s->audioMute();
    s->setAudioMute(true);

    // Auto-deactivate if the slice mode is changed externally (TCI, profile
    // load, remote SmartSDR client) — those paths bypass the VfoWidget and
    // RxApplet combos and would otherwise leave audio_mute=1 stranded.
    connect(s, &SliceModel::modeChanged,
            this, &MainWindow::onRadeSliceModeChanged,
            Qt::UniqueConnection);

    // Create RADE engine on a worker thread for multi-core utilization
    if (!m_radeEngine) {
        m_radeEngine = new RADEEngine;  // no parent — will be moved to worker thread
        m_radeThread = new QThread(this);
        m_radeThread->setObjectName("RADEEngine");
        m_radeEngine->moveToThread(m_radeThread);
        connect(m_radeThread, &QThread::finished, m_radeEngine, &QObject::deleteLater);
        AetherSDR::startStreamThread(m_radeThread);   // High QoS; see AppActivity.h
    }
    // start() must be invoked on the worker thread
    bool ok = false;
    QMetaObject::invokeMethod(m_radeEngine, [this, &ok]() {
        ok = m_radeEngine->start();
    }, Qt::BlockingQueuedConnection);
    if (!ok) {
        qCWarning(lcRade) << "MainWindow: RADE engine failed to start — restoring slice state";
        deactivateRADE();
        if (auto* sl = m_radioModel.slice(sliceId)) {
            sl->setMode(prevMode);
            sl->setFilterWidth(prevFilterLow, prevFilterHigh);
            if (prevTxSliceId != sliceId) {
                if (prevTxSliceId >= 0) {
                    if (auto* prevTx = m_radioModel.slice(prevTxSliceId)) {
                        prevTx->setTxSlice(true);
                    }
                } else {
                    sl->setTxSlice(false);
                }
            }
        }
        return;
    }
    m_radioModel.setDigitalVoiceTxSlice(sliceId);

    // Encode the operator callsign into the EOO frame so the far end can decode it.
    // Resolution order mirrors startFreeDvReporting: radio-stored callsign if
    // "Use radio" is set and non-empty, otherwise the user's saved FreeDV callsign.
    {
        auto& cs = AppSettings::instance();
        QString callsign;
        if (cs.value("FreeDvUseRadioCallsign", "True").toString() == "True"
                && !m_radioModel.callsign().isEmpty()) {
            callsign = m_radioModel.callsign();
        } else {
            callsign = cs.value("FreeDvMyCallsign", "").toString().trimmed().toUpper();
        }
        if (!callsign.isEmpty()) {
            QMetaObject::invokeMethod(m_radeEngine, [this, callsign]() {
                m_radeEngine->setTxCallsign(callsign);
            }, Qt::QueuedConnection);
        } else {
            qCWarning(lcRade) << "MainWindow: RADE TX EOO callsign not set — configure callsign in SpotHub FreeDV tab";
        }
    }

    // RADE sends VITA-49 modem audio directly (like TCI), so it needs its own
    // dax_tx stream regardless of platform.  On Windows the ExternalDaxRouteOnly
    // path used by updateDaxTxMode() is intentionally blocked by policy (SmartSDR
    // DAX2 owns the audio-device layer), but that policy doesn't apply here —
    // RADE never touches Windows audio devices.  RadeModemTx is always allowed.
    m_radioModel.ensureDaxTxStream(DaxTxRequestReason::RadeModemTx);

    // Only route mic→RADE when the RADE slice IS the TX slice.
    // If another slice is TX (e.g. USB voice), leave its audio path alone.
    m_audio->setRadeMode(s->isTxSlice());
    syncRadeTransmitDax(s->isTxSlice());

    // TX path: mic -> RADEEngine (worker) -> sendModemTxAudio (main)
    connect(m_audio, &AudioEngine::txRawPcmReady,
            m_radeEngine, &RADEEngine::feedTxAudio, Qt::QueuedConnection);
    connect(m_radeEngine, &RADEEngine::txModemReady,
            m_audio, &AudioEngine::sendModemTxAudio, Qt::QueuedConnection);

    // Phase 3: PTT Orchestration — three-layer intercept to hold TX open until
    // the EOO frame has fully played out on the radio before set_mox=0 is sent.
    //
    // Layer 1 — PttOffHook: catches MOX button (TxApplet) and TciServer callers
    // that go through TransmitModel::requestPttOff(). Fires BEFORE setMox(false),
    // so the radio stays in TX while EOO is generated and sent.
    m_radioModel.transmitModel().setPttOffHook([this](TransmitModel::PttRelease release) {
        if (m_radeEooPending && m_radePttRelease.current()) {
            qCDebug(lcRade) << "MainWindow: PttOffHook — EOO already pending, ignoring duplicate";
            return;
        }
        m_radePttRelease = release;
        const quint64 requestId = ++m_radeEooRequestId;
        m_radeEooPending = true;
        syncKiwiSdrTransmitMute();
        qCDebug(lcRade) << "MainWindow: PttOffHook — intercepted requestPttOff, deferring for RADE EOO";
        QMetaObject::invokeMethod(m_radeEngine, [engine = m_radeEngine, release, requestId]() {
            if (release.current()) {
                engine->setEooRequested(true, requestId);
            }
        }, Qt::QueuedConnection);
    });

    // Layer 2 — eooFinished: once EOO audio is queued in AudioEngine, close the
    // audio gate (after EOO packets) then wait for the full EOO playout before
    // dropping the carrier. EOO=144ms + silence=60ms + margin=50ms = 254ms.
    connect(m_radeEngine, &RADEEngine::eooFinished, this, [this](quint64 requestId) {
        if (requestId != m_radeEooRequestId) {
            return;
        }
        const TransmitModel::PttRelease release = m_radePttRelease;
        if (!m_radeEooPending || !release.current()) {
            qCDebug(lcRade) << "MainWindow: eooFinished — no pending PTT release (EOO triggered without an intercepted unkey; no carrier to release)";
            return;
        }
        m_radeEooPending = false;
        m_radeTxActive = false;
        syncKiwiSdrTransmitMute();

        // Post setTransmitting(false) AFTER the queued txModemReady(eoo/silence)
        // signals so the audio gate closes only after EOO is in the UDP send buffer.
        if (m_audio)
            QMetaObject::invokeMethod(m_audio, [audio = m_audio, release]() {
                if (release.current()) {
                    audio->setTransmitting(false);
                }
            }, Qt::QueuedConnection);

        constexpr int kEooPlaybackMs = RADEEngine::kEooFrameMs
                                     + RADEEngine::kEooSilenceTailMs
                                     + RADEEngine::kEooTransportMarginMs;
        qCDebug(lcRade) << "MainWindow: RADE eooFinished — deferring xmit 0 by"
                        << kEooPlaybackMs << "ms for EOO playback";
        QTimer::singleShot(kEooPlaybackMs, this, [release]() {
            qCDebug(lcRade) << "MainWindow: RADE EOO playback timer expired — releasing radio PTT";
            release.release();
        });
    });

    // Layer 3 — moxChanged fallback: catches interlock and hardware PTT paths
    // (radio-initiated unkey) that bypass both layers above.
    // tx=true: new over starting — clear pending flag and reset engine EOO state.
    // tx=false + !pending + isTransmitting: unintercepted unkey — request EOO as
    //   best-effort (radio may already be in RX, but at least the app won't hang).
    const TxCoordinator::Producer radeProducer = m_radioModel.registerTxProducer(m_radeEngine);
    const auto beginOver = [this, radeProducer] {
        if (!m_radeEngine || !m_radeEngine->isActive()
            || (m_radeTxActive && !m_radeEooPending)) {
            return;
        }
        ++m_radeEooRequestId;
        if (m_radeFallbackReleaseFence) {
            m_radeFallbackReleaseFence->store(false, std::memory_order_release);
        }
        m_radeEooPending = false;
        m_radeTxActive = true;
        syncKiwiSdrTransmitMute();
        const TxCoordinator::Context context = m_radioModel.captureDaxTxMedia(radeProducer);
        QMetaObject::invokeMethod(m_radeEngine, [engine = m_radeEngine, context]() {
            if (context.permitsDispatch(TxCoordinator::monotonicMs())) {
                engine->resetTx(context);
            }
        }, Qt::QueuedConnection);
        QMetaObject::invokeMethod(m_audio, [audio = m_audio, context] {
            audio->setRawMicrophoneContext(context);
        }, Qt::QueuedConnection);
        qCDebug(lcRade) << "MainWindow: MOX asserted — RADE TX state reset for new over";
    };
    // A re-engage during EOO may leave optimistic MOX true and emit no state
    // edge at all. Its explicit intent still has to restart the encoder.
    m_radePttIntentConn = connect(&m_radioModel, &RadioModel::localTransmitEngaged, this, beginOver);
    m_radeMoxFallbackConn = connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            this, [this, beginOver](bool tx) {
        if (!m_radeEngine || !m_radeEngine->isActive()) return;
        if (tx) {
            beginOver();
        } else if (!m_radeEooPending && m_radeTxActive) {
            qCDebug(lcRade) << "MainWindow: moxChanged(false) fallback — unintercepted PTT release, requesting EOO";
            m_radeEooPending = true;
            // The radio already unkeyed. Finish the old audio pipeline only;
            // there is no carrier-release authority to borrow from a later TX.
            m_radeFallbackReleaseFence = std::make_shared<std::atomic<bool>>(true);
            const std::shared_ptr<std::atomic<bool>> fence = m_radeFallbackReleaseFence;
            m_radePttRelease = {[fence] { return fence->load(std::memory_order_acquire); }, {}, {}};
            const quint64 requestId = ++m_radeEooRequestId;
            syncKiwiSdrTransmitMute();
            QMetaObject::invokeMethod(m_radeEngine, [engine = m_radeEngine, fence, requestId]() {
                if (fence->load(std::memory_order_acquire)) {
                    engine->setEooRequested(true, requestId);
                }
            }, Qt::QueuedConnection);
        }
    });

    // RX path: DAX RX audio -> RADEEngine (worker) -> decoded speech -> speaker (main)
    // Filter by the RADE slice's DAX channel so other slices' DAX audio is ignored.
    // Look up the channel live so it tracks if the user changes DAX assignment.
    int sid = sliceId;
    connect(m_radioModel.panStream(), &PanadapterStream::daxPcmReady,
            m_radeEngine, [this, sid](int channel, const PcmFrame& frame) {
        const QByteArray pcm = frame.legacyStereo24();
        if (pcm.isEmpty()) {
            return;
        }
        auto* s = m_radioModel.slice(sid);
        if (s && channel == s->daxChannel())
            m_radeEngine->feedRxAudio(channel, pcm);
    }, Qt::QueuedConnection);
    connect(m_radeEngine, &RADEEngine::rxSpeechReady,
            m_audio, &AudioEngine::feedDecodedSpeech, Qt::QueuedConnection);

    // Hold the RADE slice's DAX channel via the centralized manager (#3305).
    // It creates the radio-side stream only if no other consumer (TCI, the
    // DAX bridge) already holds the channel; registration comes from
    // RadioModel's central status path — RADE's old private registration hook
    // had no client_handle filter and could adopt a foreign client's stream.
    {
        SliceModel* radeSlice = m_radioModel.slice(sliceId);
        int daxCh = radeSlice ? radeSlice->daxChannel() : 0;
        if (daxCh >= 1 && daxCh <= 8) {
            m_radeDaxChannel = daxCh;
            m_radioModel.acquireDaxChannel(
                daxCh, PanadapterStream::DaxConsumer::Rade);
        } else {
            qWarning() << "MainWindow: RADE slice" << sliceId
                       << "has no DAX channel assigned — RX audio will not flow";
        }
        // Follow mid-session dax= changes on the RADE slice: RADE stays active
        // across a channel edit (only a mode change deactivates it), and its
        // RX filter already retargets live via s->daxChannel() — so the Rade
        // hold must move with it or the old channel's stream leaks and the
        // new one is never created. Independent of the DAX bridge's
        // reconciler, which is Bridge-only and absent on Windows.
        // (PR #4017 review item 2)
        if (radeSlice) {
            m_radeDaxReconcileConn = connect(
                radeSlice, &SliceModel::daxChannelChanged,
                this, [this](int newCh) {
                auto* ps = m_radioModel.panStream();
                if (!ps) return;
                const int oldCh = m_radeDaxChannel;
                m_radeDaxChannel = (newCh >= 1 && newCh <= 8) ? newCh : 0;
                if (m_radeDaxChannel)
                    ps->acquireDaxChannel(m_radeDaxChannel,
                                          PanadapterStream::DaxConsumer::Rade);
                if (oldCh >= 1 && oldCh <= 8 && oldCh != m_radeDaxChannel)
                    ps->releaseDaxChannel(oldCh,
                                          PanadapterStream::DaxConsumer::Rade);
                qCInfo(lcRade) << "MainWindow: RADE dax hold moved"
                               << oldCh << "->" << m_radeDaxChannel;
            });
        }
    }

    // Restore client-side mic gain for RADE. The radio's mic input is unused in
    // RADE mode so PcMicGain applies regardless of the current mic_selection.
    {
        int gain = AppSettings::instance().value("PcMicGain", 100).toInt();
        m_audio->setPcMicGain(gain);
    }
    m_appletPanel->phoneCwApplet()->setRadeActive(true);

    // Start mic capture if not already running
    if (!m_audio->isTxStreaming()) {
        audioStartTx(m_radioModel.radioAddress(), 4991);
    }

    // RADE status indicator in VFO widget.
    // Use spectrumForSlice() to find the correct pan — in multi-pan layouts
    // spectrum() returns the *active* pan, which may not be the RADE slice's pan.
    if (auto* sw = spectrumForSlice(m_radioModel.slice(sliceId))) {
        if (auto* vfo = sw->vfoWidget(sliceId)) {
            vfo->setRadeActive(true);
            // Show initial unsynchronised state immediately — syncChanged only fires
            // from feedRxAudio() which requires DAX audio to be flowing first.
            vfo->setRadeSynced(false);
            connect(m_radeEngine, &RADEEngine::syncChanged,
                    vfo, &VfoWidget::setRadeSynced);
            connect(m_radeEngine, &RADEEngine::snrChanged,
                    vfo, &VfoWidget::setRadeSnr);
            connect(m_radeEngine, &RADEEngine::freqOffsetChanged,
                    vfo, &VfoWidget::setRadeFreqOffset);
            connect(m_radeEngine, &RADEEngine::eooCallsignReceived,
                    vfo, &VfoWidget::setRadeCallsign, Qt::QueuedConnection);
        }
    }

    if (auto* applet = m_appletPanel->radeApplet()) {
        applet->setRadeActive(true);
        applet->setRadeSynced(false);
        connect(m_radeEngine, &RADEEngine::syncChanged,
                applet, &RadeApplet::setRadeSynced);
        connect(m_radeEngine, &RADEEngine::snrChanged,
                applet, &RadeApplet::setRadeSnr);
        connect(m_radeEngine, &RADEEngine::freqOffsetChanged,
                applet, &RadeApplet::setRadeFreqOffset);
        connect(m_radeEngine, &RADEEngine::eooCallsignReceived,
                applet, &RadeApplet::setRadeCallsign, Qt::QueuedConnection);
    }

    // Store far-end callsign received in EOO frame for display / future use.
    connect(m_radeEngine, &RADEEngine::eooCallsignReceived,
            this, [this](const QString& callsign) {
                m_lastRadeRxCallsign = callsign;
                qCDebug(lcRade) << "RADE EOO callsign received:" << callsign;
            });

    // FreeDV Reporter: station reporting when the user has opted in.
    if (AppSettings::instance().value("FreeDvAutoReport", "False").toString() == "True")
        startFreeDvReporting(sliceId);

    qInfo() << "MainWindow: RADE mode activated on slice" << sliceId;
}

void MainWindow::deactivateRADE()
{
    // Capture slice ID before any field mutations below clear it.
    const int radeSliceId = m_radeSliceId;

    // Restore audio mute state on the RADE slice
    if (m_radeSliceId >= 0) {
        if (auto* s = m_radioModel.slice(m_radeSliceId)) {
            disconnect(s, &SliceModel::modeChanged,
                       this, &MainWindow::onRadeSliceModeChanged);
            s->setAudioMute(m_radePrevMute);
        }
        // Clear RADE status label and disconnect VFO signal connections before resetting sliceId.
        // Do this here (with m_radeSliceId still valid) rather than in the m_radeEngine block
        // below where the slice ID has already been cleared.
        if (auto* sw = spectrumForSlice(m_radioModel.slice(m_radeSliceId))) {
            if (auto* vfo = sw->vfoWidget(m_radeSliceId)) {
                vfo->setRadeActive(false);
                if (m_radeEngine) {
                    disconnect(m_radeEngine, &RADEEngine::syncChanged,         vfo, nullptr);
                    disconnect(m_radeEngine, &RADEEngine::snrChanged,           vfo, nullptr);
                    disconnect(m_radeEngine, &RADEEngine::freqOffsetChanged,    vfo, nullptr);
                    disconnect(m_radeEngine, &RADEEngine::eooCallsignReceived,  vfo, nullptr);
                }
            }
        }
        m_radeSliceId = -1;
    }

    m_radioModel.transmitModel().clearPttOffHook();
    disconnect(m_radeMoxFallbackConn);
    disconnect(m_radePttIntentConn);
    const TransmitModel::PttRelease pendingRelease = m_radePttRelease;
    m_radeEooPending = false;
    m_radeTxActive = false;
    // Leaving RADE during a pending tail must release that tail's own carrier,
    // not abandon it or borrow a newer transmission's authority.
    pendingRelease.release();
    ++m_radeEooRequestId;
    if (m_radeFallbackReleaseFence) {
        m_radeFallbackReleaseFence->store(false, std::memory_order_release);
    }
    m_radioModel.transmitModel().invalidatePttRelease();
    m_radePttRelease = {};
    syncKiwiSdrTransmitMute();

    m_audio->setRadeMode(false);
    syncRadeTransmitDax(false);
    m_radioModel.setDigitalVoiceTxSlice(-1);
    m_audio->clearTxAccumulators();  // flush stale RADE modem data (self-marshals)
    m_appletPanel->phoneCwApplet()->setRadeActive(false);

    if (auto* applet = m_appletPanel->radeApplet()) {
        applet->setRadeActive(false);
        if (m_radeEngine) {
            disconnect(m_radeEngine, &RADEEngine::syncChanged,        applet, nullptr);
            disconnect(m_radeEngine, &RADEEngine::snrChanged,         applet, nullptr);
            disconnect(m_radeEngine, &RADEEngine::freqOffsetChanged,  applet, nullptr);
            disconnect(m_radeEngine, &RADEEngine::eooCallsignReceived, applet, nullptr);
        }
    }

    // For hardware mics, reset to full gain — the radio controls hardware levels.
    // PC mic keeps its PcMicGain so SSB sessions are unaffected.
    if (m_radioModel.transmitModel().micSelection() != "PC") {
        m_audio->setPcMicGain(100);
    }
    m_lastRadeRxCallsign.clear();

    if (m_radeEngine) {
        disconnect(m_audio, &AudioEngine::txRawPcmReady,
                   m_radeEngine, nullptr);
        disconnect(m_radeEngine, &RADEEngine::txModemReady,
                   m_audio, nullptr);
        disconnect(m_radioModel.panStream(), &PanadapterStream::daxPcmReady,
                   m_radeEngine, nullptr);
        disconnect(m_radeEngine, &RADEEngine::rxSpeechReady,
                   m_audio, nullptr);
        disconnect(m_radeEngine, &RADEEngine::eooFinished,
                   this, nullptr);
        disconnect(m_radeEngine, &RADEEngine::eooCallsignReceived,
                   this, nullptr);
        disconnect(m_radeDaxReconcileConn);
        if (m_radeDaxChannel >= 1 && m_radeDaxChannel <= 8) {
            // Release RADE's hold; the centralized manager removes the
            // radio-side stream only when the LAST holder (TCI / DAX bridge /
            // RADE) releases — the ref-counting the old TODO here asked for
            // (#3305).
            m_radioModel.releaseDaxChannel(
                m_radeDaxChannel, PanadapterStream::DaxConsumer::Rade);
            m_radeDaxChannel = 0;
        }
        // Stop on the worker thread, then shut down the thread
        QMetaObject::invokeMethod(m_radeEngine, &RADEEngine::stop,
                                  Qt::BlockingQueuedConnection);
        if (m_radeThread) {
            m_radeThread->quit();
            m_radeThread->wait(2000);
            m_radeThread->deleteLater();
            m_radeThread = nullptr;
        }
        m_radeEngine = nullptr;  // deleteLater handles actual deletion
    }

    stopFreeDvReporting(radeSliceId);

    qInfo() << "MainWindow: RADE mode deactivated";
}

void MainWindow::syncRadeTransmitDax(bool radeOwnsTx)
{
    // RADE's modem audio goes out on the dax_tx stream, which the radio only
    // modulates while `transmit dax=1`. On macOS / PipeWire builds the
    // slice-mode sync in MainWindow_Wiring already sets it for the DIGU/DIGL
    // slice RADE runs on and clears it on the way back to voice. Elsewhere
    // nothing sets it, so RADE keyed a silent carrier until the operator
    // pressed DAX, and then voice was silent until they turned it off again
    // (#6579). Hold the flag only while RADE's slice is the TX slice. The
    // RadioModel table hands back what the operator had, so a SmartSDR DAX2
    // user's setting survives (#2315), and a TCI over that overlaps RADE
    // cannot clear it out from under RADE (#6538).
#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
    Q_UNUSED(radeOwnsTx);
#else
    constexpr auto kRade = RadioModel::DaxTxFlagHolder::Rade;
    // This runs on every slice mode and TX-slice change; acquiring again
    // would re-assert dax=1 over an operator who turned DAX off mid-RADE.
    if (radeOwnsTx && m_radioModel.hasCommandPlane()) {
        if (!m_radioModel.transmitDaxHeldBy(kRade)) {
            m_radioModel.acquireTransmitDax(kRade);
        }
    } else {
        m_radioModel.releaseTransmitDax(kRade);
    }
#endif
}

void MainWindow::onRadeSliceModeChanged(const QString& mode)
{
    // Fired when the RADE slice's mode changes via any path — TCI, profile
    // load, remote SmartSDR client. RADE requires DIGU or DIGL; deactivate
    // if the mode leaves that family so audio_mute is always restored.
    if (mode != "DIGU" && mode != "DIGL")
        deactivateRADE();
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

#ifdef HAVE_RADE
    if (auto* applet = m_appletPanel->radeApplet()) {
        applet->setRadeActive(true, QStringLiteral("FreeDV"));
        applet->setRadeSynced(false);
    }
#endif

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

#ifdef HAVE_RADE
    if (auto* applet = m_appletPanel->radeApplet())
        applet->setRadeActive(false);
#endif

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
#ifdef HAVE_RADE
        if (auto* applet = m_appletPanel->radeApplet())
            applet->setRadeSynced(synced);
#endif
    }
    if (synced) {
        vfo->setRadeSnr(value);
#ifdef HAVE_RADE
        if (auto* applet = m_appletPanel->radeApplet())
            applet->setRadeSnr(value);
#endif
    }
}

void MainWindow::onFdvMetersChanged()
{
    m_fdvSnrMeterIndex = m_radioModel.meterModel()
                             .findMeter("EXT_WVF", "FreeDV_SNR");
}

void MainWindow::startFreeDvReporting(int sliceId)
{
#ifndef HAVE_WEBSOCKETS
    // RADE without WebSockets: reporter client doesn't exist, no-op. (#2204)
    Q_UNUSED(sliceId);
#else
    if (!m_freedvClient) return;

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

    const QString message = cs.value("FreeDvMyMessage", "").toString();
    const QString swVer   = QString("AetherSDR %1").arg(QCoreApplication::applicationVersion());
    const double  freqMhz = m_radioModel.slice(sliceId)
                            ? m_radioModel.slice(sliceId)->frequency() : 0.0;

    // Auto-start the WebSocket connection if not already running — reporting is
    // independent of the user's FreeDV spot subscription.
    if (!m_freedvClient->isConnected())
        QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->startConnection(); });

    QMetaObject::invokeMethod(m_freedvClient,
        [this, callsign, grid, message, swVer, freqMhz] {
            m_freedvClient->enableReporting(callsign, grid, message, swVer, freqMhz);
        });

    // TX report: evaluate tune/ATU guard on the main thread so we never report
    // a tune or ATU cycle as a voice transmission.
    m_freedvMoxConn = connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            this, [this](bool tx) {
                const TransmitModel& txm = m_radioModel.transmitModel();
                if (txm.isTuning() || txm.atuStatus() == ATUStatus::InProgress)
                    return;
                QMetaObject::invokeMethod(m_freedvClient, [this, tx] {
                    m_freedvClient->reportTxState(tx);
                });
            });

    if (m_radeEngine) {
        connect(m_radeEngine, &RADEEngine::snrChanged,
                m_freedvClient, &FreeDvClient::updateRxSnr, Qt::QueuedConnection);
        connect(m_radeEngine, &RADEEngine::syncChanged,
                m_freedvClient, &FreeDvClient::updateRxSynced, Qt::QueuedConnection);
        connect(m_radeEngine, &RADEEngine::eooCallsignReceived,
                m_freedvClient, &FreeDvClient::updateRxCallsign, Qt::QueuedConnection);
    }
    if (SliceModel* radeSlice = m_radioModel.slice(sliceId)) {
        connect(radeSlice, &SliceModel::frequencyChanged,
                m_freedvClient, &FreeDvClient::reportFreqChange, Qt::QueuedConnection);
    }
#endif  // HAVE_WEBSOCKETS
}

void MainWindow::stopFreeDvReporting(int sliceId)
{
#ifndef HAVE_WEBSOCKETS
    Q_UNUSED(sliceId);
#else
    if (!m_freedvClient) return;

    disconnect(m_freedvMoxConn);
    if (m_radeEngine) {
        disconnect(m_radeEngine, &RADEEngine::snrChanged,           m_freedvClient, nullptr);
        disconnect(m_radeEngine, &RADEEngine::syncChanged,          m_freedvClient, nullptr);
        disconnect(m_radeEngine, &RADEEngine::eooCallsignReceived,  m_freedvClient, nullptr);
    }
    if (auto* radeSlice = m_radioModel.slice(sliceId))
        disconnect(radeSlice, &SliceModel::frequencyChanged, m_freedvClient, nullptr);

    QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->disableReporting(); });
#endif
}

#endif  // HAVE_RADE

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
            // Don't force RADE on a frequency the slice never actually moved
            // to — pointless if the tune itself was refused (#4125 review).
            if (tuneBlockedByGuards(sl))
                return;
            applyTuneRequest(sl, freqMhz, TuneIntent::AbsoluteJump, "freedv-reporter");
#ifdef HAVE_RADE
            // activateRADE() needs HAVE_RADE and a PanadapterStream (Flex);
            // elsewhere it would pop a blocking warning on every double-click, so
            // skip it. Uses the DX Cluster SpotAutoSwitchMode gate (#2298, #4125).
            if (m_radioModel.panStream()
                    && AppSettings::instance().value("SpotAutoSwitchMode", "True").toString() == "True")
                activateRADE(sl->sliceId());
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
    if (!nativeReceive && !m_radioModel.panStream()) {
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

    // Stream status registration now lives in ONE place —
    // RadioModel::handleDaxRxStreamRegistry (#3305) — instead of per-consumer
    // raw status hooks with divergent filtering.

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
                    ch, PanadapterStream::DaxConsumer::Bridge);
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
                ch, PanadapterStream::DaxConsumer::Bridge);
        }));

        // Wire DAX RX: PanadapterStream routes registered DAX streams here
        connect(m_radioModel.panStream(), &PanadapterStream::daxPcmReady,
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

    // Default to the radio-native DAX route (dax=1, int16 mono).  RADE
    // mode overrides this to the low-latency route via setRadeMode()
    // when the user enters RADE — see AudioEngine::setRadeMode().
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

    if (m_radioModel.panStream()) {
        disconnect(m_radioModel.panStream(), &PanadapterStream::daxPcmReady, m_daxBridge, nullptr);
    }
    disconnect(m_daxBridge, &DaxBridge::txAudioReady,
               this, nullptr);

    // Release every channel the bridge holds. PanadapterStream removes a
    // radio-side stream only when the LAST holder releases, so a channel TCI
    // or RADE still uses survives a bridge teardown — the #3363/#2886 failure
    // class, now enforced structurally instead of by cross-consumer peeking
    // (#3305).
    if (!receiveOnly) {
        m_radioModel.releaseAllDaxChannels(PanadapterStream::DaxConsumer::Bridge);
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

// Reconcile a slice's DAX channel change (fires on real changes from both the
// UI setter and the radio echo) into refcounted acquire/release on
// PanadapterStream, and NOTHING ELSE (#3305, #4009). The radio answers a
// re-assert with a transient dax=0/dax=<ch> pair (state-machines.md §7.4), so
// sending commands from this echo path loops. The #1439 re-assert in
// RadioModel::handleDaxRxStreamRegistry is one-shot per stream via
// m_nudgedDaxStreams (#4383).
void MainWindow::onDaxChannelChanged(SliceModel* slice, int newCh)
{
    if (!slice || !m_daxBridge) return;
    auto* ps = m_radioModel.panStream();
    if (!ps) return;

    const int sliceId = slice->sliceId();
    const int oldCh = m_daxSliceLastCh.value(sliceId, 0);
    if (oldCh == newCh) return;
    // Record every transition, including 0: the tracker mirrors the slice's
    // channel so a genuine off→on retoggle is seen as 0→N and re-acquires.
    m_daxSliceLastCh[sliceId] = newCh;

    if (newCh >= 1 && newCh <= 8)
        ps->acquireDaxChannel(newCh, PanadapterStream::DaxConsumer::Bridge);
    if (oldCh >= 1 && oldCh <= 8) {
        // The Bridge's hold is per-channel, not per-slice: only release when
        // no slice references the old channel anymore (a channel can hop
        // between slices, and the moves can arrive in either order).
        bool stillWanted = false;
        for (auto* s : m_radioModel.slices()) {
            if (s && s->daxChannel() == oldCh) { stillWanted = true; break; }
        }
        if (!stillWanted)
            ps->releaseDaxChannel(oldCh, PanadapterStream::DaxConsumer::Bridge);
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
// MainWindow.cpp beside the RADE ones). Same activate/deactivate-overlay shape
// as activateRADE/deactivateRADE above.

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
            m_audio, &m_radioModel, m_propForecast, m_wsprFeed, this);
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

} // namespace AetherSDR
