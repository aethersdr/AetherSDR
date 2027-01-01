// MainWindow_Shortcuts.cpp — keyboard-shortcut system: the shortcut-state
// definitions (declared in MainWindowShortcutState.h), registerShortcutActions(),
// the slider shortcut lease (#745) with eventFilter() (and app-quit
// interception), handleCwMomentaryShortcut() and keyPress/keyRelease overrides.

#include "MainWindow.h"
#include "Kpa500IndicatorState.h"
#include "core/TxKeyingMarker.h"
#include "TxInputKeyEvent.h"
#include "TxKeyActivationGuard.h"
#include "SliderLeaseTxGate.h"
#include "PttHoldKeyStep.h"
#include "ShortcutContext.h"
#include "ShortcutRefusalNotice.h"
#include "ShortcutTooltips.h"
#include "TwoToneTuneGate.h"
#include "core/IambicKeyer.h"

#include <QApplication>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QTouchEvent>
#include <QScroller>
#include <QAbstractScrollArea>
#include <QAbstractItemView>

#include "MainWindowHelpers.h"
#include "VoiceModeGate.h"   // isCwMode() — one CW-mode list, not thirteen
#include "AppletPanel.h"
#include "AmpApplet.h"
#include "AntennaGeniusApplet.h"
#include "BandStackPanel.h"
#include "CwxPanel.h"
#include "DvkPanel.h"
#include "GuardedSlider.h"
#include "MeterSlider.h"
#include "PanLayoutDialog.h"
#include "PanZoomModeGate.h"
#include "PanadapterStack.h"
#include "RxApplet.h"
#include "SpectrumOverlayMenu.h"
#include "SpectrumWidget.h"
#include "TitleBar.h"
#include "TunerApplet.h"
#include "VfoWidget.h"
#include "MainWindowShortcutState.h"
#include "core/AppSettings.h"
#include "core/CwTrace.h"
#include "core/DigitalVoiceFeature.h"
#include "core/LogManager.h"
#include "core/ThemeManager.h"
#include "models/BandDefs.h"
#include "models/VoiceKeyerController.h"
#include "models/SliceModel.h"
#include "workspace/WorkspaceController.h"
#include "WindowRepaintScheduler.h"

#include <QAbstractSlider>
#include <QJsonObject>
#include <QToolTip>
#include <QApplication>
#include <QApplicationStateChangeEvent>
#include <QComboBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QStatusBar>
#include <QTextEdit>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <optional>

namespace AetherSDR {

namespace {
// Slider keeps the keyboard-shortcut lease this long after the last
// interaction (#745); moved with its only users from MainWindow.cpp.
constexpr int kSliderShortcutLeaseMs = 2000;

// The actions eventFilter() drives itself, because QShortcut has no release:
// handleCwMomentaryShortcut, handlePttHoldShortcut, handleSplitMonitorShortcut.
bool isHoldKeyActionId(const QString& id)
{
    return id == QLatin1String(kPttHoldActionId)
        || id == QLatin1String(kCwStraightKeyActionId)
        || id == QLatin1String(kCwLeftPaddleActionId)
        || id == QLatin1String(kCwRightPaddleActionId)
        || id == QLatin1String(kSplitMonitorActionId);
}
} // namespace

// ─── Shortcut state (definitions — declared in MainWindowShortcutState.h) ───

bool s_keyboardShortcutsEnabled = false;
bool s_sliderShortcutLeaseActive = false;

bool textInputCaptured()
{
    auto* w = QApplication::focusWidget();
    if (!w) return false;
    return w->property("aetherTextEntry").toBool()
        || qobject_cast<QLineEdit*>(w) || qobject_cast<QTextEdit*>(w)
        || qobject_cast<QPlainTextEdit*>(w) || qobject_cast<QSpinBox*>(w)
        || qobject_cast<QComboBox*>(w);
}

// Like textInputCaptured(), but for TX keying (Space PTT / CW keys): a
// focused NON-editable QComboBox keeps focus after its popup closes (#3908)
// but takes no text, so it must not swallow a keying press (it still blocks
// arrow shortcuts via textInputCaptured()). An editable combo's QLineEdit is
// the focus widget, so it still captures.
bool textEntryCaptured()
{
    auto* w = QApplication::focusWidget();
    if (!w) return false;
    if (auto* combo = qobject_cast<QComboBox*>(w))
        return combo->isEditable();
    return w->property("aetherTextEntry").toBool()
        || qobject_cast<QLineEdit*>(w) || qobject_cast<QTextEdit*>(w)
        || qobject_cast<QPlainTextEdit*>(w) || qobject_cast<QSpinBox*>(w);
}

bool shortcutInputCaptured()
{
    if (s_sliderShortcutLeaseActive)
        return true;
    return textInputCaptured();
}

bool shortcutGuard() {
    return s_keyboardShortcutsEnabled && !shortcutInputCaptured();
}

// True while the lease holder is actively being dragged with the mouse, so the
// lease must not time out mid-drag.  Covers both QAbstractSlider handles and the
// MeterSlider (TCI/DAX) custom fader.
bool leaseHolderBusy(QWidget* w) {
    if (auto* s = qobject_cast<QAbstractSlider*>(w)) return s->isSliderDown();
    if (auto* m = qobject_cast<AetherSDR::MeterSlider*>(w)) return m->isDragging();
    return false;
}



// ─── Key events ─────────────────────────────────────────────────────────────

void MainWindow::keyPressEvent(QKeyEvent* event)
{
    QMainWindow::keyPressEvent(event);
    // Only a key no child widget accepted gets here: it did nothing (#5483).
    noticeRefusedShortcut(event);
}

void MainWindow::keyReleaseEvent(QKeyEvent* event)
{
    QMainWindow::keyReleaseEvent(event);
}


bool MainWindow::handleCwMomentaryShortcut(QKeyEvent* keyEvent, QEvent::Type eventType)
{
    if (!keyEvent || keyEvent->isAutoRepeat())
        return false;
    if (eventType != QEvent::KeyPress && eventType != QEvent::KeyRelease)
        return false;

    enum class CwAction { None, StraightKey, LeftPaddle, RightPaddle };

    const QKeySequence seq = shortcutSequenceFromKeyEvent(keyEvent);
    const auto* action = m_shortcutManager.actionForKey(seq);

    CwAction cwAction = CwAction::None;
    if (action) {
        if (action->id == QLatin1String(kCwStraightKeyActionId))
            cwAction = CwAction::StraightKey;
        else if (action->id == QLatin1String(kCwLeftPaddleActionId))
            cwAction = CwAction::LeftPaddle;
        else if (action->id == QLatin1String(kCwRightPaddleActionId))
            cwAction = CwAction::RightPaddle;
    }

    // Modifier-tolerant release (Principle VI): a combo binding released
    // modifier-first delivers a KeyRelease whose `seq` no longer matches the
    // bound `modifiers|key`, so the un-key above would miss and TX would stay
    // keyed. On a release, if any CW momentary action is active whose bound
    // base key matches this key, release that one — fail safe to RX.
    if (cwAction == CwAction::None && eventType == QEvent::KeyRelease) {
        const bool scoped = dynamic_cast<const TxInputKeyEvent*>(keyEvent) != nullptr;
        if ((m_cwStraightKeyActive || scoped)
            && keyEventMatchesActionBaseKey(kCwStraightKeyActionId, keyEvent))
            cwAction = CwAction::StraightKey;
        else if ((m_cwLeftPaddleActive || scoped)
            && keyEventMatchesActionBaseKey(kCwLeftPaddleActionId, keyEvent))
            cwAction = CwAction::LeftPaddle;
        else if ((m_cwRightPaddleActive || scoped)
            && keyEventMatchesActionBaseKey(kCwRightPaddleActionId, keyEvent))
            cwAction = CwAction::RightPaddle;
    }

    if (cwAction == CwAction::None)
        return false;

    const bool press = eventType == QEvent::KeyPress;
    if (const auto* scoped = dynamic_cast<const TxInputKeyEvent*>(keyEvent)) {
        const QString id = cwAction == CwAction::StraightKey ? QLatin1String(kCwStraightKeyActionId)
            : cwAction == CwAction::LeftPaddle ? QLatin1String(kCwLeftPaddleActionId)
                                             : QLatin1String(kCwRightPaddleActionId);
        return handleScopedCwMomentaryShortcut(id, press, scoped->controller);
    }
    const bool currentlyActive =
        cwAction == CwAction::StraightKey ? m_cwStraightKeyActive :
        cwAction == CwAction::LeftPaddle ? m_cwLeftPaddleActive :
                                           m_cwRightPaddleActive;

    if (press && (!m_keyboardShortcutsEnabled || textEntryCaptured()))
        return false;
    if (!press && !currentlyActive)
        return m_keyboardShortcutsEnabled && !textEntryCaptured();

    const quint64 sourceMs = cwTraceNowMs();
    const quint64 traceId = nextCwTraceId();
    const bool down = press;

    switch (cwAction) {
    case CwAction::StraightKey:
        setCwStraightKeyState(down, QStringLiteral("keyboard:cwkey"), traceId, sourceMs);
        break;
    case CwAction::LeftPaddle:
        setCwLeftPaddleState(down, QStringLiteral("keyboard:cwdit"), traceId, sourceMs);
        break;
    case CwAction::RightPaddle:
        setCwRightPaddleState(down, QStringLiteral("keyboard:cwdah"), traceId, sourceMs);
        break;
    case CwAction::None:
        break;
    }

    return true;
}

bool MainWindow::handleScopedCwMomentaryShortcut(const QString& action, bool press,
                                                const std::shared_ptr<TxController>& controller, bool keyboard)
{
    if (!controller || !controller->belongsTo(&m_radioModel)) { return true; }
    if (press && (!controller->valid() || (keyboard && (!m_keyboardShortcutsEnabled || textEntryCaptured()))
                  || !m_radioModel.isConnected())) { return true; }
    if (action == QLatin1String(kCwStraightKeyActionId)) {
        const TxController::Input input = press ? controller->capture(TxController::Activity::CwKey)
                                               : controller->current(TxController::Activity::CwKey);
        if (press) { (void)input.start(); } else { input.stop(); }
        return true;
    }
    // The existing keyer has one physical input pair. Keep a compound squeeze
    // under its original producer, including the mode-B release tail. A late
    // release from a different client cannot change that pair or native keys.
    const bool ours = m_scopedPaddleController && m_scopedPaddleController->sameController(controller);
    if (!press && !ours) { return true; }
    if (!press && !controller->captureProgram(TxController::Activity::CwKey).request()
                       .sameInputEpoch(m_scopedPaddleInput)) { return true; }
    if (press && (m_cwLeftPaddleActive || m_cwRightPaddleActive || m_serialCwPaddleHeld
                  || (!ours && m_scopedPaddleInput.valid() && (m_scopedDit || m_scopedDah)))) {
        return true;
    }
    if (press && (!ours || !m_scopedPaddleInput.valid() || (!m_scopedDit && !m_scopedDah))) {
        m_scopedPaddleController = controller;
        m_scopedPaddleInput = controller->captureProgram(TxController::Activity::CwKey).request();
        m_scopedDit = false;
        m_scopedDah = false;
    }
    if (action == QLatin1String(kCwLeftPaddleActionId)) { m_scopedDit = press; }
    else { m_scopedDah = press; }
    const bool held = m_scopedDit || m_scopedDah;
    m_radioModel.setProducerCwPaddleHeld(m_scopedPaddleInput, held);
    if (held && !m_radioModel.transmitModel().admitsCwKeyEdge(true)) { return true; }
    if (m_iambicKeyer && m_iambicKeyer->isRunning()) {
        m_iambicKeyer->setPaddleState(m_scopedDit, m_scopedDah, m_scopedPaddleInput);
    } else {
        // The non-iambic fallback is a straight-key hold, not a derived
        // element. Keep it separate from the unbound squeeze root.
        const TxController::Input input = held ? controller->capture(TxController::Activity::CwKey)
                                              : controller->current(TxController::Activity::CwKey);
        if (held) { (void)input.start(); } else { input.stop(); }
    }
    return true;
}


bool MainWindow::handlePttHoldShortcut(QKeyEvent* keyEvent, QEvent::Type eventType)
{
    // PTT (Hold) can't go through a QShortcut (no key-released signal), so it
    // is driven here from the app-level event filter. Resolve the bound key
    // through ShortcutManager — exactly like handleCwMomentaryShortcut — so a
    // reassigned PTT-hold key actually keys the radio instead of staying stuck
    // on the old Space default (#3879).
    if (!keyEvent || keyEvent->isAutoRepeat())
        return false;
    if (eventType != QEvent::KeyPress && eventType != QEvent::KeyRelease)
        return false;

    const QKeySequence seq = shortcutSequenceFromKeyEvent(keyEvent);
    const auto* action = m_shortcutManager.actionForKey(seq);
    bool isPttHold = action && action->id == QLatin1String(kPttHoldActionId);

    // Modifier-tolerant release (Principle VI): a combo binding like Ctrl+T
    // released modifier-first delivers the `T` KeyRelease after Ctrl is already
    // gone, so `seq` resolves to plain `T` and no longer matches `Ctrl+T` — the
    // un-key would never fire and TX would stay keyed. While PTT-hold is active,
    // also accept a release whose base key matches the bound key, ignoring
    // modifiers, so releasing any part of the combo fails safe to RX.
    if (!isPttHold && eventType == QEvent::KeyRelease
        && (m_pttHoldActive || dynamic_cast<const TxInputKeyEvent*>(keyEvent)))
        isPttHold = keyEventMatchesActionBaseKey(kPttHoldActionId, keyEvent);

    if (!isPttHold)
        return false;

    if (const auto* scoped = dynamic_cast<const TxInputKeyEvent*>(keyEvent)) {
        const auto controller = scoped->controller;
        if (!controller || !controller->belongsTo(&m_radioModel)) { return true; }
        if (eventType == QEvent::KeyRelease) {
            controller->current(TxController::Activity::Mox).stop();
        } else if (m_keyboardShortcutsEnabled && !textEntryCaptured()
                   && m_radioModel.isConnected() && controller->valid()) {
            (void)controller->capture(TxController::Activity::Mox).start();
        }
        return true;
    }

    // The gates (connected, not typing, shortcuts on) apply to a new press
    // only; the release of a live hold always un-keys. Use
    // textEntryCaptured() (not textInputCaptured()) so a focused non-editable
    // combo -- which keeps focus after its popup closes (#3908) -- doesn't
    // swallow the first Space/PTT press. See PttHoldKeyStep.h.
    switch (pttHoldKeyStep(eventType, m_pttHoldActive, m_keyboardShortcutsEnabled,
                           textEntryCaptured(), m_radioModel.isConnected())) {
    case PttHoldKeyStep::PassThrough:
        return false;
    case PttHoldKeyStep::Consume:
        return true;
    case PttHoldKeyStep::KeyTx:
        // Route through the PTT coordinator (not the raw setTransmit() path) so
        // the Quindar intro/outro runs for keyboard PTT just like the GUI MOX
        // button. requestPttOn/Off still terminate in an `xmit` command, so the
        // interlock/gating in RadioModel's xmit handler is preserved; the
        // coordinator's preflight applies the same local interlock check.
        // (#3610)
        m_pttHoldActive = true;
        m_pttHoldInput = m_radioModel.localTxController()->capture(TxController::Activity::Mox);
        (void)m_pttHoldInput.start();
        return true;
    case PttHoldKeyStep::UnkeyTx:
        m_pttHoldActive = false;
        m_pttHoldInput.stop();
        return true;
    }
    return true;
}


void MainWindow::noticeRefusedShortcut(QKeyEvent* keyEvent)
{
    if (!keyEvent) {
        return;
    }
    const auto* action = m_shortcutManager.operatingActionForKey(
        shortcutSequenceFromKeyEvent(keyEvent));
    if (!action) {
        return;
    }
    // The capture test this action would have met with shortcuts on.
    const bool captured = shortcutRefusalInputCaptured(
        isHoldKeyActionId(action->id), textEntryCaptured(),
        shortcutInputCaptured());
    // Minimal mode hides the status bar; the notice waits until it shows.
    const auto* refused = m_shortcutRefusalNotice.take(
        keyEvent, m_keyboardShortcutsEnabled, captured,
        statusBar()->isVisible(), action);
    if (!refused) {
        return;
    }

    qCInfo(lcGui).noquote() << "Keyboard shortcuts are off:" << refused->displayName
                            << "(" + shortcutKeyText(refused->currentKey) + ") not run;"
                            << "Settings > Keyboard Shortcuts turns them on";
    showShortcutNotice(tr("Keyboard shortcuts are off"), 10000);
}

bool MainWindow::fireVoiceKeyerSlot(int id, const TxController::Input& input)
{
    if (!m_dvkPanel || !m_dvkPanel->keyer()) return false;
    if (m_dvkPanel->stopSlotIfPlaying(id)) return true;
    if (!m_dvkPanel->slotStartable(id)) return false;
    m_dvkPanel->markSelected(id);
    m_dvkPanel->keyer()->playbackStartFrom(id, input.request());
    return true;
}

void MainWindow::refuseControlAction(const QString& name, bool transmitSetup)
{
    // Only actions that change transmit setup use the keyed refusal wording.
    const bool keyed = transmitSetup && m_radioModel.transmitModel().isTransmitting();
    const QString message = keyed ? tr("%1 is not available while transmitting").arg(name)
                                  : tr("%1 is not available right now").arg(name);
    // A held key or a spinning encoder refuses many times a second: say it
    // once while the notice is up, not once per step (docs/a11y.md).
    // The message stays current while the bar is hidden in minimal mode.
    if (name == m_lastRefusedAction && statusBar()->currentMessage() == message) {
        return;
    }
    m_lastRefusedAction = name;
    qCInfo(lcGui).noquote() << "Control action not available:" << name;
    showShortcutNotice(message, 5000);
}

// Shortcut and controller refusals share the stationary status-message overlay.
void MainWindow::showShortcutNotice(const QString& text, int durationMs)
{
    statusBar()->showMessage(text, durationMs);
}


bool MainWindow::handleSplitMonitorShortcut(QKeyEvent* keyEvent,
                                            QEvent::Type eventType)
{
    // Monitor TX (Hold) — the XFC/TF-SET/TXW control. Same shape as
    // handlePttHoldShortcut(), and for the same reason: QShortcut has no
    // "released" signal, so a hold control cannot be one and has to be driven
    // from the app-level event filter, resolving its rebindable key through
    // ShortcutManager rather than hardcoding one.
    if (!keyEvent || keyEvent->isAutoRepeat())
        return false;   // a held key must not re-issue the mute pair per repeat
    if (eventType != QEvent::KeyPress && eventType != QEvent::KeyRelease)
        return false;

    const QKeySequence seq = shortcutSequenceFromKeyEvent(keyEvent);
    const auto* action = m_shortcutManager.actionForKey(seq);
    bool isMonitor = action && action->id == QLatin1String(kSplitMonitorActionId);

    // Modifier-tolerant release (Principle VI), exactly as PTT-hold: a combo
    // binding released modifier-first delivers the base key on KeyRelease, so
    // `seq` no longer matches the binding. Without this the restore never runs
    // and the split is left monitoring — the operator hears the wrong slice,
    // with nothing on screen to say why.
    if (!isMonitor && eventType == QEvent::KeyRelease && m_splitMonitor.active())
        isMonitor = keyEventMatchesActionBaseKey(kSplitMonitorActionId, keyEvent);

    if (!isMonitor)
        return false;

    // Release is unconditional while a hold is live. Unlike the press below it
    // is never gated on focus or on the shortcuts-enabled flag: whatever became
    // true mid-hold, the audio has to go back.
    if (eventType == QEvent::KeyRelease) {
        if (!m_splitMonitor.active())
            return false;
        endSplitMonitor();
        return true;
    }

    // Don't steal the key from a text field, and honour the global disable.
    // textEntryCaptured() (not textInputCaptured()) for the same reason
    // PTT-hold uses it: a focused non-editable combo keeps focus after its
    // popup closes (#3908) and would otherwise swallow the first press.
    if (textEntryCaptured() || !m_keyboardShortcutsEnabled)
        return false;

    beginSplitMonitor(/*keyHeld=*/true);
    return true;   // consume the bound key so it can't also activate a button
}


// Momentary Monitor TX (#2242), like Icom XFC / Kenwood TF-SET / Yaesu TXW:
// hold to hear the TX frequency. Solo mutes RX and unmutes TX; Both makes both
// audible. SplitMonitorHold records which native mute the press changed and the
// release restores exactly that, never a slice whose audio DAX/TCI/Kiwi has
// replaced.

void MainWindow::beginSplitMonitor(bool keyHeld)
{
    if (m_splitMonitor.active()) return;
    SliceModel* rx = nullptr;
    SliceModel* tx = nullptr;
    if (!activeSplitPair(rx, tx)) {
        // A control that does nothing should say so (#5265). With more than
        // one split running, the operator has to say which by selecting it.
        QHash<QString, SliceModel*> txByPan, rxByPan;
        resolveSplitPairs(txByPan, rxByPan);
        statusBar()->showMessage(rxByPan.isEmpty()
            ? tr("Monitor TX needs a split.")
            : tr("Monitor TX: select a slice on the split to monitor."), 3000);
        return;
    }

    m_splitAudioApplying = true;
    const bool began = m_splitMonitor.begin(rx, tx, loadSplitAudioProfile().monitor);
    m_splitAudioApplying = false;
    m_splitMonitorKeyHeld = began && keyHeld;
}

void MainWindow::endSplitMonitor(bool deferWrites)
{
    if (!m_splitMonitor.active()) return;
    m_splitMonitorKeyHeld = false;
    // The hold is over NOW (its ids may be reused by the next slice); only the
    // restoring writes may wait a turn — see recordSplitAudioMirror().
    auto hold = m_splitMonitor;
    m_splitMonitor = {};
    if (deferWrites) {
        // A live removal: the removed slice is gone for good; restore the
        // survivor after the radio's queued status burst.
        QTimer::singleShot(0, this, [this, hold]() mutable {
            m_splitAudioApplying = true;
            hold.end(m_radioModel.slice(hold.rxId()), m_radioModel.slice(hold.txId()));
            m_splitAudioApplying = false;
        });
        return;
    }
    // Released while the connection is down: RadioModel has parked the slices
    // (alive, out of the live map) and will reclaim the SAME objects. The
    // radio still holds the hold's mutes, so the restore must wait for them.
    const bool rxParked = hold.rxObject() && !m_radioModel.slice(hold.rxId());
    const bool txParked = hold.txObject() && !m_radioModel.slice(hold.txId());
    if (rxParked || txParked) {
        m_splitMonitorPendingRelease = hold;
        qCInfo(lcGui) << "Split monitor: released while slices are parked;"
                      << "restore waits for the reclaim";
        return;
    }
    m_splitAudioApplying = true;
    hold.end(m_radioModel.slice(hold.rxId()), m_radioModel.slice(hold.txId()));
    m_splitAudioApplying = false;
}

void MainWindow::tryCompletePendingMonitorRelease()
{
    auto& p = m_splitMonitorPendingRelease;
    if (!p.active()) return;
    const bool rxParked = p.rxObject() && !m_radioModel.slice(p.rxId());
    const bool txParked = p.txObject() && !m_radioModel.slice(p.txId());
    if (rxParked || txParked) return;   // not everything is back yet
    // Reclaimed objects are restored; a destroyed or replaced one is not
    // written (SplitMonitorHold's identity fence).
    m_splitAudioApplying = true;
    p.end(m_radioModel.slice(p.rxId()), m_radioModel.slice(p.txId()));
    m_splitAudioApplying = false;
}

void MainWindow::endSplitMonitorForSlice(int sliceId, bool deferWrites)
{
    if (m_splitMonitor.active()
        && (sliceId == m_splitMonitor.rxId() || sliceId == m_splitMonitor.txId()))
        endSplitMonitor(deferWrites);
}

void MainWindow::endSplitMonitorForPan(const QString& panId)
{
    if (!m_splitMonitor.active() || panId.isEmpty()) return;
    for (const int id : {m_splitMonitor.rxId(), m_splitMonitor.txId()}) {
        if (auto* s = m_radioModel.slice(id); s && s->panId() == panId) {
            endSplitMonitor();
            return;
        }
    }
}


bool MainWindow::keyEventMatchesActionBaseKey(const char* actionId,
                                              const QKeyEvent* ev)
{
    if (!ev)
        return false;
    const auto* a = m_shortcutManager.action(QLatin1String(actionId));
    if (!a || a->currentKey.isEmpty())
        return false;
    // currentKey[0] is the (modifiers | key) combination; compare the key half
    // only, so a combo binding matches on release regardless of which
    // modifiers are still down.
    const int bound = static_cast<int>(a->currentKey[0].key());
    if (bound == ev->key())
        return true;
    // A sided modifier binding (#7354) matches its own side; a release whose
    // side cannot be read still matches the generic key, so it fails safe to
    // RX rather than leaving the paddle keyed.
    if (isShortcutSidedKey(bound)) {
        const Qt::Key side = shortcutSidedKeyFromEvent(ev);
        if (side != Qt::Key_unknown)
            return side == bound;
        return ev->key() == shortcutSidedKeyGeneric(bound);
    }
    return false;
}


bool MainWindow::dispatchMomentaryKey(QKeyEvent* keyEvent, QEvent::Type eventType)
{
    if (handleCwMomentaryShortcut(keyEvent, eventType))
        return true;
    // PTT (Hold) — resolves its (rebindable) key through ShortcutManager
    // rather than a hardcoded Space, so reassigning it actually moves the
    // transmit key (#3879).
    if (handlePttHoldShortcut(keyEvent, eventType))
        return true;
    // Monitor TX (Hold) — same event-filter treatment as PTT-hold, for the
    // same missing-released-signal reason.
    return handleSplitMonitorShortcut(keyEvent, eventType);
}

std::optional<bool> MainWindow::handleSidedModifierEvent(QKeyEvent* keyEvent,
                                                         QEvent::Type eventType)
{
    if (!keyEvent || keyEvent->isAutoRepeat() || !isShortcutModifierKey(keyEvent->key())
        || isShortcutSidedKey(keyEvent->key())
        || dynamic_cast<const TxInputKeyEvent*>(keyEvent))
        return std::nullopt;
    if (eventType != QEvent::KeyPress && eventType != QEvent::KeyRelease)
        return std::nullopt;
    const bool press = eventType == QEvent::KeyPress;
    const Qt::Key side = shortcutSidedKeyFromEvent(keyEvent);
    const std::optional<quint8> osDown = shortcutPollSidedModifierState();
    // The native fields and the OS key state are what a tester has to
    // confirm, so log them for every modifier event, decoded or not.
    qCDebug(lcCw).noquote().nospace()
        << "Modifier key " << (press ? "press" : "release")
        << " key=0x" << QString::number(keyEvent->key(), 16)
        << " scan=0x" << QString::number(keyEvent->nativeScanCode(), 16)
        << " vk=0x" << QString::number(keyEvent->nativeVirtualKey(), 16)
        << " side=" << (side == Qt::Key_unknown ? QStringLiteral("unknown")
                                                : shortcutKeyText(QKeySequence(side)))
        << (osDown ? " os=0x" + QString::number(*osDown, 16) : QString());
    if (side == Qt::Key_unknown)
        return std::nullopt;   // no native side: the generic key path

    if (!m_sidedModifiers.acceptDelivery(keyEvent->timestamp(), side, press))
        return false;

    const QList<ShortcutSidedEdge> edges = osDown
        ? m_sidedModifiers.sync(side, press, *osDown)
        : m_sidedModifiers.observe(side, press);
    if (lcCw().isDebugEnabled()) {
        QStringList edgeText;
        for (const auto& e : edges)
            edgeText << QString::fromLatin1(e.press ? "+" : "-")
                            + shortcutKeyText(QKeySequence(e.key));
        qCDebug(lcCw).noquote() << "Modifier edges:" << edgeText.join(QLatin1Char(' '));
    }

    bool consumed = false;
    for (const auto& e : edges) {
        QKeyEvent edge(e.press ? QEvent::KeyPress : QEvent::KeyRelease, e.key, Qt::NoModifier);
        consumed |= dispatchMomentaryKey(&edge, edge.type());
    }
    return consumed;
}

void MainWindow::failSafeMomentaryKeyingToRx(const char* reason)
{
    // Principle VI fail-safe: a held momentary-keying key whose KeyRelease is
    // lost (focus left the window) would otherwise strand the transmitter. On
    // deactivation force the whole family back to RX. Cheap and safe to call on
    // every deactivation: bail out unless something is actually keyed.
    // Whoever was holding it, the fail-safe owns the release from here.
    m_dialPttHoldActive = false;
    // A release that never arrives leaves its side marked down; forget it.
    m_sidedModifiers.reset();

    const bool anyActive = m_pttHoldActive || m_cwStraightKeyActive
        || m_cwLeftPaddleActive || m_cwRightPaddleActive;
    if (!anyActive)
        return;

    qCInfo(lcCw).noquote().nospace()
        << "Fail-safe to RX on " << (reason ? reason : "deactivate")
        << " — releasing held momentary keying (ptt=" << m_pttHoldActive
        << " straight=" << m_cwStraightKeyActive
        << " dit=" << m_cwLeftPaddleActive
        << " dah=" << m_cwRightPaddleActive << ")";

    if (m_pttHoldActive) {
        m_pttHoldActive = false;
        // Same un-key path as the normal KeyRelease branch, so the interlock
        // gating in RadioModel's xmit handler and the Quindar outro both run.
        m_pttHoldInput.stop();
    }

    // setCw*State(false, …) clears its own flag and issues the un-key through
    // the existing sendCwKey / paddle path; each no-ops when already released,
    // so calling all three unconditionally is safe.
    const quint64 sourceMs = cwTraceNowMs();
    const quint64 traceId = nextCwTraceId();
    setCwStraightKeyState(false, QStringLiteral("failsafe:deactivate"), traceId, sourceMs);
    setCwLeftPaddleState(false, QStringLiteral("failsafe:deactivate"), traceId, sourceMs);
    setCwRightPaddleState(false, QStringLiteral("failsafe:deactivate"), traceId, sourceMs);
}


void MainWindow::beginSliderShortcutLease(QWidget* slider)
{
    if (!slider) return;

    m_sliderShortcutLease = slider;
    s_sliderShortcutLeaseActive = true;
    m_shortcutManager.setShortcutsEnabled(false);
    renewSliderShortcutLease();
}

void MainWindow::renewSliderShortcutLease()
{
    if (!m_sliderShortcutLease) {
        releaseSliderShortcutLease(false);
        return;
    }

    s_sliderShortcutLeaseActive = true;
    m_shortcutManager.setShortcutsEnabled(false);

    if (leaseHolderBusy(m_sliderShortcutLease.data())) {
        m_sliderShortcutLeaseTimer.stop();
        return;
    }

    m_sliderShortcutLeaseTimer.start(kSliderShortcutLeaseMs);
}

void MainWindow::syncOperatingShortcutsEnabled()
{
    m_shortcutManager.setShortcutsEnabled(m_keyboardShortcutsEnabled
                                          && !s_sliderShortcutLeaseActive);
}

void MainWindow::releaseSliderShortcutLease(bool clearFocus)
{
    auto* slider = m_sliderShortcutLease.data();

    if (clearFocus && slider && leaseHolderBusy(slider)) {
        renewSliderShortcutLease();
        return;
    }

    m_sliderShortcutLeaseTimer.stop();
    m_sliderShortcutLease.clear();
    s_sliderShortcutLeaseActive = false;
    // Back to the master switch, not unconditionally on: with keyboard
    // shortcuts off, the lease ending must not re-arm every bound key (#5483).
    syncOperatingShortcutsEnabled();

    if (clearFocus && slider && QApplication::focusWidget() == slider)
        slider->clearFocus();
}

bool MainWindow::eventFilter(QObject* obj, QEvent* event)
{
    if (obj == qApp && event->type() == QEvent::Quit) {
        if (!m_shuttingDown) {
            if (m_panStack) {
                m_panStack->setShuttingDown(true);
            }
            QTimer::singleShot(0, this, [this]() { close(); });
            return true;
        }
    }

    // Belt-and-suspenders for the deactivation fail-safe (#3888, Principle VI):
    // on macOS the per-window QEvent::ActivationChange can be unreliable when
    // the whole app is backgrounded, so also unkey any held momentary key when
    // the application leaves the active state. Do not consume the event.
    if (obj == qApp && event->type() == QEvent::ApplicationStateChange) {
        auto* stateEvent = static_cast<QApplicationStateChangeEvent*>(event);
        if (stateEvent->applicationState() != Qt::ApplicationActive) {
            if (m_touchHoldTimer) { m_touchHoldTimer->stop(); }
            m_touchHoldSwallowRelease = false;
            failSafeMomentaryKeyingToRx("app-deactivate");
            // A Monitor TX hold whose KeyRelease went to another application
            // would otherwise leave the split's audio rearranged with no key
            // left to release. Same fail-safe reasoning as the line above.
            // A controller toggle has no release to lose and is left alone.
            if (m_splitMonitorKeyHeld)
                endSplitMonitor();
        }
    }

    // Enable kinetic touch-scroll on every scroll area app-wide (band stack,
    // memory/profile lists, the radio-setup menus, any QScrollArea/item view),
    // once, the first time each is shown. With QScroller grabbed a touch drag
    // flick-scrolls instead of rubber-band selecting, while a stationary tap
    // still falls through as a click. Widgets whose drag means something else
    // (AppletPanel's applet drag-and-drop) opt out via _aetherNoTouchScroll.
    if (event->type() == QEvent::Show) {
        // Any window can hold a map, a scope or a pan: none is drawn while minimized or hidden (#7286).
        if (auto* window = qobject_cast<QWidget*>(obj); window && window->isWindow()) {
            const Qt::WindowType type = window->windowType();
            if (type == Qt::Window || type == Qt::Dialog || type == Qt::Tool) { WindowRepaintScheduler::watch(window); }
        }
        if (auto* area = qobject_cast<QAbstractScrollArea*>(obj)) {
            if (!area->property("_aetherTouchScroll").toBool()
                && !area->property("_aetherNoTouchScroll").toBool()) {
                area->setProperty("_aetherTouchScroll", true);
                QScroller::grabGesture(area->viewport(), QScroller::TouchGesture);
                if (auto* view = qobject_cast<QAbstractItemView*>(area)) {
                    view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
                    view->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
                }
            }
        }
    }

    // Touch tap-and-hold -> right-click. On a touchscreen Qt synthesizes a LEFT
    // click from a tap; watch those synthesized mouse events and, when a press is
    // held in place long enough, turn it into a right-button click (plus a
    // context-menu event) so press-and-hold acts like the right mouse button with
    // no physical mouse. The press the touch already armed on the widget is
    // cancelled and its release swallowed, so a fired hold performs exactly one
    // action (the context menu), never also the normal click. Real
    // (non-synthesized) mouse input is untouched.
    static constexpr int kTouchHoldMs = 600;     // hold this long -> right-click
    static constexpr int kTouchHoldSlopPx = 12;  // move more than this -> it's a drag
    if (event->type() == QEvent::MouseButtonPress
        || event->type() == QEvent::MouseButtonRelease
        || event->type() == QEvent::MouseMove) {
        auto* me = static_cast<QMouseEvent*>(event);
        const bool synthesized =
            me->source() == Qt::MouseEventSynthesizedByQt
            || me->source() == Qt::MouseEventSynthesizedBySystem;
        if (event->type() == QEvent::MouseButtonPress
            && me->button() == Qt::LeftButton && synthesized) {
            if (!m_touchHoldTimer) {
                m_touchHoldTimer = new QTimer(this);
                m_touchHoldTimer->setSingleShot(true);
                connect(m_touchHoldTimer, &QTimer::timeout, this, [this]() {
                    QWidget* w = m_touchHoldWidget
                        ? m_touchHoldWidget.data()
                        : QApplication::widgetAt(m_touchHoldGlobalPos);
                    if (!w) { return; }
                    const QPointF global(m_touchHoldGlobalPos);
                    const QPointF local = w->mapFromGlobal(m_touchHoldGlobalPos);
                    // Cancel the left press the synthesized touch already armed on
                    // this widget, WITHOUT activating it: a release delivered
                    // outside the widget un-arms a QAbstractButton (and ends a
                    // pan-drag) without emitting clicked()/tuning. Then swallow the
                    // real release on finger-lift (below), so the hold never also
                    // performs the click.
                    QMouseEvent cancel(QEvent::MouseButtonRelease, QPointF(-1, -1),
                                       w->mapToGlobal(QPoint(-1, -1)),
                                       Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QApplication::sendEvent(w, &cancel);
                    m_touchHoldSwallowRelease = true;
                    // Right-button click: SpectrumWidget and other inline handlers
                    // open their menu straight from mousePressEvent().
                    QMouseEvent press(QEvent::MouseButtonPress, local, global,
                                      Qt::RightButton, Qt::RightButton,
                                      Qt::NoModifier);
                    QApplication::sendEvent(w, &press);
                    QMouseEvent release(QEvent::MouseButtonRelease, local, global,
                                        Qt::RightButton, Qt::NoButton,
                                        Qt::NoModifier);
                    QApplication::sendEvent(w, &release);
                    // Widgets that use contextMenuEvent() instead of an inline
                    // right-button check get their menu this way -- but only if the
                    // press was not already consumed, so a widget that opened its
                    // menu from the press does not get a second, propagated one.
                    if (!press.isAccepted()) {
                        QContextMenuEvent cme(QContextMenuEvent::Mouse, local.toPoint(),
                                              m_touchHoldGlobalPos);
                        QApplication::sendEvent(w, &cme);
                    }
                });
            }
            m_touchHoldGlobalPos = me->globalPosition().toPoint();
            m_touchHoldWidget = QApplication::widgetAt(m_touchHoldGlobalPos);
            m_touchHoldSwallowRelease = false;
            m_touchHoldTimer->start(kTouchHoldMs);
        } else if (event->type() == QEvent::MouseMove && m_touchHoldTimer
                   && m_touchHoldTimer->isActive()) {
            if ((me->globalPosition().toPoint() - m_touchHoldGlobalPos)
                    .manhattanLength() > kTouchHoldSlopPx) {
                m_touchHoldTimer->stop();  // moved -> it's a drag/scroll, not a hold
            }
        } else if (event->type() == QEvent::MouseButtonRelease
                   && me->button() == Qt::LeftButton) {
            if (m_touchHoldTimer) { m_touchHoldTimer->stop(); }
            if (m_touchHoldSwallowRelease) {
                m_touchHoldSwallowRelease = false;
                return true;   // the hold acted; drop the click this release would do
            }
        }
    }
    // A touch flick inside a QScroller-grabbed viewport is owned by the scroller,
    // so the synthesized MouseMove/Release above may never arrive. Cancel a
    // pending hold on touch movement past the slop or a touch cancel too.
    if (m_touchHoldTimer && m_touchHoldTimer->isActive()) {
        if (event->type() == QEvent::TouchCancel) {
            m_touchHoldTimer->stop();
        } else if (event->type() == QEvent::TouchUpdate) {
            for (const QEventPoint& pt : static_cast<QTouchEvent*>(event)->points()) {
                if ((pt.globalPosition().toPoint() - m_touchHoldGlobalPos)
                        .manhattanLength() > kTouchHoldSlopPx) {
                    m_touchHoldTimer->stop();
                    break;
                }
            }
        }
    }

    if (auto* slider = qobject_cast<QAbstractSlider*>(obj)) {
        if (event->type() == QEvent::MouseButtonPress
            || event->type() == QEvent::MouseButtonDblClick) {
            beginSliderShortcutLease(slider);
        } else if (event->type() == QEvent::MouseButtonRelease
                   && m_sliderShortcutLease.data() == slider) {
            renewSliderShortcutLease();
        }
    } else if (auto* meter = qobject_cast<AetherSDR::MeterSlider*>(obj)) {
        // MeterSlider (TCI/DAX gain) gets the same lease so a mouse drag hands
        // off to keyboard nudges, then global shortcuts resume after a beat.
        if (event->type() == QEvent::MouseButtonPress
            || event->type() == QEvent::MouseButtonDblClick) {
            beginSliderShortcutLease(meter);
        } else if (event->type() == QEvent::MouseButtonRelease
                   && m_sliderShortcutLease.data() == meter) {
            renewSliderShortcutLease();
        }
    }

    // Applet-panel floating window — save geometry on move/resize, and
    // dock back on close so the menu action stays in sync.
    if (obj == m_appletPanelFloatWindow) {
        if (event->type() == QEvent::Move || event->type() == QEvent::Resize) {
            AppSettings::instance().setValue(
                "AppletPanelFloatGeometry",
                m_appletPanelFloatWindow->saveGeometry().toBase64());
        } else if (event->type() == QEvent::Close) {
            // Distinguish user-initiated close from app shutdown.
            // During shutdown, leave AppletPanelFloating=True so the
            // next launch re-opens the panel floating — the user
            // didn't "dock it back", the whole app is exiting.
            if (m_shuttingDown) {
                AppSettings::instance().setValue(
                    "AppletPanelFloatGeometry",
                    m_appletPanelFloatWindow->saveGeometry().toBase64());
                // Fall through — let Qt close the window normally.
            } else {
                // User clicked the X on the floating window — dock the
                // panel back and persist AppletPanelFloating=False.
                QTimer::singleShot(0, this, [this]() {
                    toggleAppletPanelFloating(false);
                });
            }
        }
    }

    // Space PTT: intercept at application level so it works regardless of
    // which widget has focus (buttons, combos, etc. won't steal Space).
    if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (m_swrSweep.running) {
            if (event->type() == QEvent::KeyPress
                && ke->key() == Qt::Key_Escape
                && !ke->isAutoRepeat()) {
                finishSwrSweep(true, QStringLiteral("SWR sweep stopped"));
            }
            return true;
        }

        // A Ctrl/Shift/Alt whose side is known reaches the hold handlers as
        // one edge per physical side instead (#7354).
        if (const auto sided = handleSidedModifierEvent(ke, event->type())) {
            if (*sided)
                return true;
        } else if (dispatchMomentaryKey(ke, event->type())) {
            m_shortcutManager.maskStartMenu(ke);
            return true;
        } else if (m_shortcutManager.dispatchSuperKey(ke, [this](bool applicationWide) {
                       return shortcutContextActive(this, applicationWide);
                   })) {
            return true;
        }

        // After every hold handler, so a hold's release always ends it. With
        // shortcuts off a bound key reaches the focused widget, but never a
        // TX-keying button: a clicked MOX keeps focus (#5483).
        if (refuseTxKeyActivation(obj, ke, m_keyboardShortcutsEnabled, m_shortcutManager)) {
            // Consumed here, so this press never reaches keyPressEvent().
            if (shortcutRefusalReceiverInWindow(obj, this)) {
                noticeRefusedShortcut(ke);
            }
            return true;
        }

        // MeterSlider (TCI/DAX gain) handles its own arrow stepping, badge,
        // and Enter-to-release inside keyPressEvent; the lease only frees the
        // arrows from the global tune/AF shortcuts.  Renew it on each step so
        // it doesn't expire mid-adjustment, then let the key fall through.
        if (event->type() == QEvent::KeyPress) {
            auto* meter = qobject_cast<AetherSDR::MeterSlider*>(QApplication::focusWidget());
            if (meter && m_sliderShortcutLease.data() == meter && s_sliderShortcutLeaseActive) {
                int k = ke->key();
                if (k == Qt::Key_Left || k == Qt::Key_Right
                    || k == Qt::Key_Up || k == Qt::Key_Down)
                    renewSliderShortcutLease();
            }
        }

        // A clicked slider gets a short keyboard lease so arrow nudges adjust
        // the slider, then global operating shortcuts automatically resume.
        // The bridge gates these keys by its own copy of the list,
        // bridgeKeyMovesTxSetpoint() in SliderLeaseTxGate.h: change both together.
        if (event->type() == QEvent::KeyPress) {
            auto* slider = qobject_cast<QAbstractSlider*>(QApplication::focusWidget());
            if (slider && m_sliderShortcutLease.data() == slider && s_sliderShortcutLeaseActive) {
                int k = ke->key();
                // Enter hands keyboard control straight back to the panadapter's
                // global shortcuts, instead of waiting for the lease to time out.
                if (k == Qt::Key_Return || k == Qt::Key_Enter) {
                    releaseSliderShortcutLease(true);
                    return true;
                }
                // After a keyboard nudge, flash the same value badge the mouse
                // drag shows so keyboard and mouse give identical feedback.
                // GuardedSlider has no Q_OBJECT macro, so reach it via
                // dynamic_cast rather than qobject_cast.
                auto flashBadge = [slider]() {
                    if (auto* gs = dynamic_cast<GuardedSlider*>(slider))
                        gs->flashDragValue();
                };
                if (k == Qt::Key_Left || k == Qt::Key_Right
                    || k == Qt::Key_Up || k == Qt::Key_Down) {
                    bool increase = (k == Qt::Key_Right || k == Qt::Key_Up);
                    int step = (ke->modifiers() & Qt::ControlModifier)
                                   ? slider->pageStep() : slider->singleStep();
                    slider->setValue(slider->value() + (increase ? step : -step));
                    flashBadge();
                    renewSliderShortcutLease();
                    return true;
                }
                if (k == Qt::Key_PageUp || k == Qt::Key_PageDown) {
                    const int step = slider->pageStep();
                    slider->setValue(slider->value()
                                     + (k == Qt::Key_PageUp ? step : -step));
                    flashBadge();
                    renewSliderShortcutLease();
                    return true;
                }
                if (k == Qt::Key_Home || k == Qt::Key_End) {
                    slider->setValue(k == Qt::Key_Home
                                         ? slider->minimum()
                                         : slider->maximum());
                    flashBadge();
                    renewSliderShortcutLease();
                    return true;
                }
            }
        }
    }

    if (obj == m_paTempLabel && event->type() == QEvent::MouseButtonPress) {
        setPaTempDisplayUnit(!m_paTempUseFahrenheit);
        return true;
    }
    const bool isNetworkStatus = obj == m_networkStatusBlock || obj == m_networkLabel;
    if (isNetworkStatus && event->type() == QEvent::MouseButtonDblClick) {
        activateStatusIndicator(m_networkStatusBlock);
        return true;
    }
    if (isNetworkStatus && event->type() == QEvent::Enter) {
        m_networkTooltipRefreshTimer.start();
    }
    if (isNetworkStatus && event->type() == QEvent::Leave) {
        m_networkTooltipRefreshTimer.stop();
        QToolTip::hideText();
    }
    if (isNetworkStatus && event->type() == QEvent::ToolTip) {
        const QString tooltip = buildNetworkTooltip(m_radioModel,
                                                     m_adaptiveFpsCap,
                                                     m_radioModel.pendingThrottleLift());
        m_networkLabel->setToolTip(tooltip);
        m_networkStatusBlock->setToolTip(tooltip);
        auto* helpEvent = static_cast<QHelpEvent*>(event);
        QToolTip::showText(helpEvent->globalPos(), tooltip, m_networkStatusBlock);
        m_networkTooltipRefreshTimer.start();
        return true;
    }
    if (obj == m_tnfIndicator && event->type() == QEvent::ToolTip) {
        const QString tooltip = buildTnfTooltip(m_radioModel.tnfModel());
        m_tnfIndicator->setToolTip(tooltip);
        auto* helpEvent = static_cast<QHelpEvent*>(event);
        QToolTip::showText(helpEvent->globalPos(), tooltip, m_tnfIndicator);
        return true;
    }
    if (obj == m_stationNickLabel && event->type() == QEvent::MouseButtonDblClick) {
        toggleConnectionDialog();
        return true;
    }
    // Status-bar indicators: a press and the keyboard (StatusIndicator's
    // Return/Enter/Space and the accessible Press action) run one action.
    if (event->type() == QEvent::MouseButtonPress && isStatusIndicator(obj)) {
        // Left button only: TX must not key from a stray right-click, the
        // firmware row must not open a browser from under a context menu, and
        // the amplifier must not enter Operate from a stray right-click.
        if ((obj == m_txIndicator || obj == m_radioVersionLabel || obj == m_kpa500Container)
            && static_cast<QMouseEvent*>(event)->button() != Qt::LeftButton) {
            return true;
        }
        activateStatusIndicator(obj);
        return true;
    }
    return QMainWindow::eventFilter(obj, event);
}

bool MainWindow::isStatusIndicator(const QObject* obj) const
{
    if (!obj) {
        return false;
    }
#ifdef AETHER_ASR_ENABLED
    if (obj == m_asrIndicator) {
        return true;
    }
#endif
    return obj == m_cwxIndicator || obj == m_tnfIndicator
        || obj == m_fdxIndicator || obj == m_bandStackIndicator || obj == m_tgxlContainer
        || obj == m_pgxlContainer || obj == m_kpa500Container || obj == m_txIndicator
        || obj == m_addPanLabel || obj == m_dvkIndicator || obj == m_radioVersionLabel;
}

void MainWindow::activateStatusIndicator(QObject* obj)
{
    // Network uses this keyboard/AT path without joining the single-click indicators.
    if (obj == m_networkStatusBlock) {
        m_networkTooltipRefreshTimer.stop();
        QToolTip::hideText();
        showNetworkDiagnosticsDialog();
        return;
    }
#ifdef AETHER_ASR_ENABLED
    if (obj == m_asrIndicator) {
        if (!m_asrIndicator->isEnabled()) return;
        showCopyAssist();           // toggles the docked Copy Assist panel
        updateKeyerAvailability();  // refresh the indicator's active/available style
        return;
    }
#endif
    if (obj == m_radioVersionLabel) {
        openFirmwareUpdate();   // no-op unless the row shows out-of-date firmware
        return;
    }
    if (obj == m_cwxIndicator) {
        if (!m_cwxIndicator->isEnabled()) return;
        toggleCwKeyerPanel();
        return;
    }
    if (obj == m_tnfIndicator) {
        m_radioModel.tnfModel().requestGlobalTnfEnabled(!m_radioModel.tnfModel().globalEnabled());
        return;
    }
    if (obj == m_fdxIndicator) {
        bool on = !m_radioModel.fullDuplexEnabled();
        m_radioModel.requestFullDuplex(on, this,
            [this](const RadioControlReply& result) {
                if (result.kind != RadioControlReply::Kind::Accepted
                    && result.kind != RadioControlReply::Kind::Cancelled) {
                    showPanadapterInterlockNotification(
                        QString("FDX not available: %1").arg(result.message.trimmed()),
                        QStringLiteral("fdx-unavailable"));
                }
            });
        return;
    }
    if (obj == m_bandStackIndicator) {
        bool show = !m_panStack->bandStackPanel()->isVisible();
        setBandStackPanelVisible(show);
        updateBandStackIndicator();
        return;
    }
    if (obj == m_tgxlContainer) {
        auto& t = m_radioModel.tunerModel();
        // Cycle: OPERATE → BYPASS → STANDBY → OPERATE
        if (t.isOperate() && !t.isBypass())
            t.setBypass(true);
        else if (t.isOperate() && t.isBypass())
            t.setOperate(false);
        else {
            t.setBypass(false);
            t.setOperate(true);
        }
        return;
    }
    if (obj == m_pgxlContainer) {
        // Simple toggle: OPERATE ↔ STANDBY (PGXL has no BYPASS)
        m_radioModel.amplifier().setOperate(!m_radioModel.amplifier().operate());
        return;
    }
    if (obj == m_kpa500Container) {
        // OPERATE → STANDBY, STANDBY → OPERATE, FAULT → clearFault. (#7549)
        // kpa500ClickAction() folds controlAvailable() into the None case.
        const bool live = m_kpa500Conn.isConnected() && m_kpa500Conn.isResponding();
        const QString label = kpa500IndicatorState(
            m_kpa500Conn.lastStatus(), live, m_kpa500Conn.hasLiveTxMeters()).label;
        switch (kpa500ClickAction(label, !m_kpa500Conn.controlAvailable())) {
        case Kpa500ClickAction::Standby:    m_kpa500Conn.setOperate(false); break;
        case Kpa500ClickAction::Operate:    m_kpa500Conn.setOperate(true);  break;
        case Kpa500ClickAction::ClearFault: m_kpa500Conn.clearFault();      break;
        case Kpa500ClickAction::None:       break;
        }
        return;
    }
    if (obj == m_txIndicator) {
        cancelTransmitFromIndicator();
        return;
    }
    if (obj == m_addPanLabel) {
        showAddPanadapterDialog();
        return;
    }
    if (obj == m_dvkIndicator) {
        if (!m_dvkIndicator->isEnabled()) return;
        toggleVoiceKeyerPanel();
        return;
    }
}

// Shared by the status-bar +PAN affordance and Tools ▸ Add Panadapter… so both
// go through the layout machinery. A bare createPanadapter() would make the pan
// on the radio without ever updating PanadapterLayout or placing it, and the
// next launch would re-apply the stale layout. Layout ids are not 1:1 with pan
// counts (two pans is "2v" or "2h"), so the arrangement is the operator's pick.
void MainWindow::showAddPanadapterDialog()
{
    if (!m_radioModel.isConnected()) return;
    const int maxPans = m_radioModel.maxPanadapters();
    if (maxPans <= 0) {
        showPanadapterSliceCapacityMessage();
        return;
    }
    // Determine current layout from actual pan count, not saved setting
    const bool canvasEnabled = m_workspaceController
        && m_workspaceController->isEnabled();
    const int activePanCount = canvasEnabled
        ? m_workspaceController->activeMainPanIdsForLayout().size()
        : (m_panStack ? m_panStack->count() : 1);
    QString currentLayout = "1";
    if (activePanCount >= 2)
        currentLayout = AppSettings::instance()
            .value("PanadapterLayout", "1").toString();
    PanLayoutDialog dlg(maxPans, currentLayout, this);
    if (dlg.exec() != QDialog::Accepted || dlg.selectedLayout().isEmpty())
        return;
    const QString layoutId = dlg.selectedLayout();
    const int requestedPanCount = panCountForLayoutId(layoutId);
    const int additionalPans = qMax(0, requestedPanCount - activePanCount);
    const int globalPanCount = m_panStack ? m_panStack->count() : 0;
    if (globalPanCount + additionalPans > m_radioModel.maxPanadapters()) {
        showPanadapterSliceCapacityMessage();
        return;
    }
    m_suppressStartupPanLayoutRearrange = true;
    auto& s = AppSettings::instance();
    const QString previousLayout = s.value("PanadapterLayout", "1").toString();
    s.setValue("PanadapterLayout", layoutId);
    s.save();
    const QString appliedLayout = applyPanLayout(layoutId, previousLayout);
    if (appliedLayout != layoutId) {
        s.setValue("PanadapterLayout", appliedLayout);
        s.save();
    }
}

// Voice-keyer twin of toggleCwKeyerPanel(). Extracted for the same reason: the
// two panels share one splitter slot and one mutual-exclusion rule, so keeping
// a second inline copy on the status-bar indicator is how they drift apart.
// Indicator styling belongs to updateKeyerAvailability(), which knows the
// disabled state too — the old inline copy could only express two of three.
void MainWindow::toggleVoiceKeyerPanel()
{
    if (!m_dvkPanel) {
        return;
    }
    // Opening follows the indicator's gate; closing an open panel is always
    // allowed, so Tools never offers a tick that cannot be cleared.
    const bool show = !m_dvkPanel->isVisible();
    if (show && (!m_dvkIndicator || !m_dvkIndicator->isEnabled())) {
        return;
    }
    if (show && m_cwxPanel && m_cwxPanel->isVisible()) {
        m_cwxPanel->hide();
    }
    if (show && m_voiceKeyer) {
        m_voiceKeyer->reloadLocalSlots();  // pick up WAVs dropped into the folder
    }

    m_dvkPanel->setVisible(show);
    updateKeyerAvailability();
    if (show && m_splitter) {
        m_dvkPanel->restorePaneWidth(m_splitter, centralPanWidget());
    }
}

void MainWindow::toggleCwKeyerPanel()
{
    if (!m_cwxPanel || !m_cwxIndicator || !m_cwxIndicator->isEnabled()) {
        return;
    }

    const bool show = !m_cwxPanel->isVisible();
    // CW and voice keyer panels share the left splitter slot.
    if (show && m_dvkPanel && m_dvkPanel->isVisible()) {
        m_dvkPanel->hide();
    }

    m_cwxPanel->setVisible(show);
    if (show) {
        m_radioModel.requestCwStoredMacros(false);
    }
    updateKeyerAvailability();
    if (show && m_splitter) {
        auto sizes = m_splitter->sizes();
        if (sizes.size() >= 4) {
            constexpr int kKeyerWidth = 250;
            const int total = sizes[0] + sizes[1] + sizes[2];
            sizes[0] = kKeyerWidth;
            sizes[1] = 0;
            sizes[2] = qMax(0, total - kKeyerWidth);
            m_splitter->setSizes(sizes);
        }
    }
}


void MainWindow::cycleModeAction(int direction)
{
    auto* s = activeSlice();
    const QString next = nextCycledMode(modeActionModes(), s ? s->mode() : QString(),
                                        direction, s ? s->modeList() : QStringList());
    if (next.isEmpty())
        return;
    if (auto* a = m_shortcutManager.action(QStringLiteral("mode_%1").arg(next.toLower())))
        if (a->handler) a->handler();
}

void MainWindow::registerShortcutActions()
{
    // Helper: nudge active slice frequency by N steps.
    // Share the incremental tune policy with wheel/knob/VFO tuning so pan
    // follow uses the same trigger + settle margins everywhere.
    auto nudgeFreq = [this](int steps) { nudgeActiveSliceSteps(steps); };

    // Step cycle helper
    auto cycleStep = [this](int dir) {
        auto* sw = spectrum();
        if (!sw) return;
        static const int steps[] = {10, 50, 100, 250, 500, 1000, 2500, 5000, 10000};
        int cur = sw->stepSize();
        // A deliberate step change, so it reaches the slice and the applet too.
        // Clamped at both ends, unlike RxApplet::cycleStepUp(), which wraps.
        const auto applyCycled = [this](int hz) {
            if (auto* applet = m_appletPanel ? m_appletPanel->rxApplet() : nullptr)
                applet->setInitialStepSize(hz);   // label + index only, no re-entry
            applyOperatorTuningStep(hz);
        };
        if (dir > 0) {
            for (int i = 0; i < static_cast<int>(std::size(steps)); ++i)
                if (steps[i] > cur) { sw->setStepSize(steps[i]); applyCycled(steps[i]); return; }
        } else {
            for (int i = static_cast<int>(std::size(steps)) - 1; i >= 0; --i)
                if (steps[i] < cur) { sw->setStepSize(steps[i]); applyCycled(steps[i]); return; }
        }
    };

    auto stepActivePanRfGain = [this](int direction) {
        if (!m_radioModel.isConnected()) return;
        auto* pan = m_radioModel.activePanadapter();
        if (!pan) return;

        auto* sw = m_panStack ? m_panStack->spectrum(pan->panId()) : spectrum();
        if (!sw) sw = spectrum();

        const int step = std::max(1, pan->rfGainStep());
        const int current = sw ? sw->rfGainValue() : pan->rfGain();
        const int next = std::clamp(current + (direction * step),
                                    pan->rfGainLow(),
                                    pan->rfGainHigh());
        if (next == current) return;

        m_radioModel.setPanRfGain(next);
        if (!sw) return;

        sw->setRfGain(next);
        if (auto* menu = sw->overlayMenu())
            menu->setRfGain(next);

        auto& settings = AppSettings::instance();
        settings.setValue(rfGainSettingsKey(sw), QString::number(next));
        settings.save();
    };

    // ── Frequency ───────────────────────────────────────────────────────
    // autoRepeat=true so holding the key continuously tunes (accessibility).
    m_shortcutManager.registerAction("tune_up_1", "Tune Up (1 step)", "Frequency",
        QKeySequence(Qt::Key_Right), [nudgeFreq]() { nudgeFreq(1); }, true);
    m_shortcutManager.registerAction("tune_down_1", "Tune Down (1 step)", "Frequency",
        QKeySequence(Qt::Key_Left), [nudgeFreq]() { nudgeFreq(-1); }, true);
    m_shortcutManager.registerAction("tune_up_10", "Tune Up (10 steps)", "Frequency",
        QKeySequence(Qt::SHIFT | Qt::Key_Right), [nudgeFreq]() { nudgeFreq(10); }, true);
    m_shortcutManager.registerAction("tune_down_10", "Tune Down (10 steps)", "Frequency",
        QKeySequence(Qt::SHIFT | Qt::Key_Left), [nudgeFreq]() { nudgeFreq(-10); }, true);
    m_shortcutManager.registerAction("tune_up_1mhz", "Tune Up 1 MHz", "Frequency",
        QKeySequence(), [nudgeFreq]() { nudgeFreq(10000); });
    m_shortcutManager.registerAction("tune_down_1mhz", "Tune Down 1 MHz", "Frequency",
        QKeySequence(), [nudgeFreq]() { nudgeFreq(-10000); });
    m_shortcutManager.registerAction("go_to_freq", "Go to Frequency", "Frequency",
        QKeySequence(Qt::Key_G), [this]() {
            auto* s = activeSlice();
            auto* sw = s ? spectrumForSlice(s) : nullptr;
            auto* vfo = (s && sw) ? sw->vfoWidget(s->sliceId()) : nullptr;
            if (!s || !vfo) return;
            QPointer<VfoWidget> vfoGuard = vfo;
            QTimer::singleShot(0, this, [vfoGuard]() {
                if (vfoGuard)
                    vfoGuard->beginDirectEntry("go-to-frequency");
            });
        });

    // ── Band ────────────────────────────────────────────────────────────
    // Sourced from the canonical kBands (BandDefs.h) rather than a local
    // copy so freq/mode can never drift from the UI's BAND_GRID again
    // (#4967 review). This list intentionally names only the 12 bands that
    // have always had shortcut/MIDI bindings — it is not "every kBands
    // entry" and adding to it means adding a new shortcut, not just data.
    static constexpr const char* kShortcutBandNames[] = {
        "160m", "80m", "60m", "40m", "30m", "20m",
        "17m",  "15m", "12m", "10m", "6m",  "2m",
    };
    for (const char* name : kShortcutBandNames) {
        const auto it = std::find_if(std::begin(kBands), std::end(kBands),
            [name](const BandDef& b) { return std::strcmp(b.name, name) == 0; });
        // kShortcutBandNames is a fixed, hand-checked list, so a miss means
        // it fell out of sync with kBands — fail loudly in dev/CI builds
        // rather than silently dropping a shortcut. Still guarded for
        // release builds, where Q_ASSERT_X compiles out.
        Q_ASSERT_X(it != std::end(kBands), "registerBandShortcuts",
                   "kShortcutBandNames entry missing from kBands");
        if (it == std::end(kBands))
            continue;
        QString bandName = QString::fromLatin1(it->name);
        double freq = it->defaultFreqMhz;
        QString mode = QString::fromLatin1(it->defaultMode);
        const QString id = QStringLiteral("band_%1").arg(bandName);
        m_shortcutManager.registerAction(id, bandName, "Band",
            QKeySequence(), [this, bandName, freq, mode]() {
                if (!m_radioModel.isConnected()) return;
                auto* s = activeSlice();
                if (!s) return;
                if (s->isLocked()) {
                    s->notifyTuneBlockedByLock();
                    return;
                }
                selectBand(s->panId(), bandName, freq, mode);
            });
    }

    // ── Mode ────────────────────────────────────────────────────────────
    const QStringList modes = modeActionModes();
    for (const QString& m : modes) {
        m_shortcutManager.registerAction(
            QString("mode_%1").arg(m.toLower()), m, "Mode",
            QKeySequence(), [this, m]() {
                if (!m_radioModel.isConnected()) return;
                auto* s = activeSlice();
                if (s) s->setMode(m);
            });
    }

    // ── TX ──────────────────────────────────────────────────────────────
    const auto registerTxShortcut = [this](const QString& id, const QString& name,
        const QKeySequence& sequence, TxController::Activity activity,
        std::function<void(const TxController::Input&)> handler) {
        m_shortcutManager.registerAction(id, name, "TX", sequence, [this, activity, handler] {
            if (m_radioModel.isConnected()) {
                const std::shared_ptr<TxController> controller = m_radioModel.localTxController();
                handler(controller->capture(activity));
            }
        }, /*autoRepeat=*/false, /*keysTx=*/true);
        ShortcutManager::Action* action = m_shortcutManager.action(id);
        action->txActivity = activity;
        action->txHandler = std::move(handler);
    };
    registerTxShortcut("mox_toggle", "MOX Toggle", QKeySequence(Qt::Key_T),
        TxController::Activity::Mox, [this](const TxController::Input& input) {
            // Route through the PTT coordinator so Quindar tones fire for the
            // keyboard MOX toggle, matching the GUI MOX button. (#3610)
            auto& tx = m_radioModel.transmitModel();
            if (tx.isTransmitting()) {
                input.stop();
            } else {
                (void)input.start();
            }
        });
    // PTT (Hold) is handled by the app-level event filter (handlePttHoldShortcut)
    // because QShortcut has no "released" signal. Register with a null handler so
    // the keyboard map shows it as bound; the event filter looks the binding up
    // by kPttHoldActionId so a reassigned key takes effect (#3879). keysTx even
    // with a null handler: the flag is declared where the action is, so a future
    // direct handler is born gated (#4057 review).
    m_shortcutManager.registerAction(kPttHoldActionId, "PTT (Hold)", "TX",
        QKeySequence(Qt::Key_Space), nullptr, /*autoRepeat=*/false, /*keysTx=*/true);
    registerTxShortcut("atu_start", "ATU Start", {}, TxController::Activity::Atu,
        [](const TxController::Input& input) { (void)input.start(); });
    registerTxShortcut("tune_toggle", "TUNE Toggle", {}, TxController::Activity::Tune,
        [this](const TxController::Input& input) {
            if (m_radioModel.transmitModel().isTuning()) {
                input.stop();
            } else {
                (void)input.start();
            }
        });
    registerTxShortcut("two_tone_tune", "Two-Tone Tune", {}, TxController::Activity::Tune,
        [this](const TxController::Input& input) {
            if (m_radioModel.transmitModel().isTuning()) {
                const bool ownedTune = input.active();
                input.stop();
                // Only revert the mode after OUR tune actually stopped. A
                // foreign producer's two-tone keeps its mode: input.stop() is
                // void and is refused when someone else owns the Tune intent,
                // and flipping the mode under a carrier we did not stop
                // changes what is on the air mid-transmission. Mirrors
                // MidiTxDispatch.h's guard on the same action.
                if (ownedTune && !m_radioModel.transmitModel().isTuning()) {
                    m_radioModel.transmitModel().setTuneMode(QStringLiteral("single_tone"));
                }
            } else {
                // Refuse before any keying call: a radio with no two-tone
                // generator would key a single carrier.
                if (!twoToneTuneMayStart(m_radioModel, [this](const QString& why) {
                        statusBar()->showMessage(why, 6000);
                    })) {
                    return;
                }
                (void)input.start(true);
            }
        });
    m_shortcutManager.registerAction("vox_toggle", "VOX Toggle", "TX",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            // Same refusal as dax_toggle: a radio that declares no VOX would
            // flip the optimistic voxEnable() and transmit nothing.
            if (!m_radioModel.voxAvailable()) {
                qCWarning(lcDevices) << "vox_toggle refused: this radio has no VOX";
                showUnsupportedControlNotice();
                return;
            }
            auto& tx = m_radioModel.transmitModel();
            tx.setVoxEnable(!tx.voxEnable());
        }, /*autoRepeat=*/false, /*keysTx=*/true);
    m_shortcutManager.registerAction("speech_proc_toggle", "Speech Processor Toggle", "TX",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& tx = m_radioModel.transmitModel();
            tx.setSpeechProcessorEnable(!tx.speechProcessorEnable());
        });
    m_shortcutManager.registerAction("dax_toggle", "DAX TX Toggle", "TX",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            // A radio with no DAX plane has no DAX TX to switch: the DAX
            // button is already hidden there (applyCapabilitiesToUi), and the
            // optimistic daxOn() flip would mark the client TX chain not-ready
            // (the `!tx.daxOn()` readiness tests) while the transmit set
            // dax= wire text is dropped. Refuse before the flip, and say so.
            if (!m_radioModel.hasDaxStreams()) {
                qCWarning(lcDevices) << "dax_toggle refused: this radio has no DAX plane";
                showUnsupportedControlNotice();
                return;
            }
            auto& tx = m_radioModel.transmitModel();
            tx.setDax(!tx.daxOn());
        });
    m_shortcutManager.registerAction("tx_monitor_toggle", "TX Monitor Toggle", "TX",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            if (!m_radioModel.transmitMonitorAvailable()) {
                qCWarning(lcDevices) << "tx_monitor_toggle refused: this radio has no transmit monitor";
                showUnsupportedControlNotice();
                return;
            }
            auto& tx = m_radioModel.transmitModel();
            tx.setSbMonitor(!tx.sbMonitor());
        });

    // ── Audio ───────────────────────────────────────────────────────────
    m_shortcutManager.registerAction("af_gain_up", "AF Gain Up", "Audio",
        QKeySequence(Qt::Key_Up), [this]() {
            auto* s = activeSlice();
            AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
            if (s) s->setAudioGain(std::min(100.0f, s->audioGain() + 5.0f));
        });
    m_shortcutManager.registerAction("af_gain_down", "AF Gain Down", "Audio",
        QKeySequence(Qt::Key_Down), [this]() {
            auto* s = activeSlice();
            AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
            if (s) s->setAudioGain(std::max(0.0f, s->audioGain() - 5.0f));
        });
    m_shortcutManager.registerAction("mute_toggle", "Mute Toggle", "Audio",
        QKeySequence(Qt::Key_M), [this]() {
            auto* s = activeSlice();
            AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
            if (s) s->setAudioMute(!s->audioMute());
        });
    m_shortcutManager.registerAction("mute_all_slices_toggle", "Mute All Slices", "Audio",
        QKeySequence(), [this]() { onMuteAllSlicesToggle(); });
    m_shortcutManager.registerAction("master_mute_toggle", "Master Mute Toggle", "Audio",
        QKeySequence(), [this]() {
            m_audio->setMuted(!m_audio->isMuted());
        });
    // Master volume up/down — mirrors the Aether Control "VolumeUp"/"VolumeDown"
    // dispatch (MainWindow_Controllers.cpp): clamp MasterVolume ±5 in [0,100],
    // update the title-bar slider, and push to the audio path. No default key
    // (Up/Down are taken by per-slice AF Gain); the user binds keys themselves.
    m_shortcutManager.registerAction("master_volume_up", "Master Volume Up", "Audio",
        QKeySequence(), [this]() {
            const int next = std::clamp(
                m_radioModel.activeOutputVolumePercent() + 5, 0, 100);
            if (m_titleBar) m_titleBar->setMasterVolume(next);
            applyMasterVolume(next);
        }, /*autoRepeat=*/true);
    m_shortcutManager.registerAction("master_volume_down", "Master Volume Down", "Audio",
        QKeySequence(), [this]() {
            const int next = std::clamp(
                m_radioModel.activeOutputVolumePercent() - 5, 0, 100);
            if (m_titleBar) m_titleBar->setMasterVolume(next);
            applyMasterVolume(next);
        }, /*autoRepeat=*/true);
    m_shortcutManager.registerAction("squelch_toggle", "Squelch Toggle", "Audio",
        QKeySequence(), [this]() {
            auto* s = activeSlice();
            if (s) {
                s->setSquelch(!s->receiveSquelchOn(),
                              s->receiveSquelchLevel());
            }
        });

    // ── Slice ───────────────────────────────────────────────────────────
    m_shortcutManager.registerAction("next_slice", "Next Slice", "Slice",
        QKeySequence(), [this]() {
            const auto& slices = m_radioModel.slices();
            if (slices.size() <= 1) return;
            int idx = 0;
            for (int i = 0; i < slices.size(); ++i)
                if (slices[i]->sliceId() == m_activeSliceId) { idx = i; break; }
            setActiveSlice(slices[(idx + 1) % slices.size()]->sliceId());
        });
    m_shortcutManager.registerAction("prev_slice", "Prev Slice", "Slice",
        QKeySequence(), [this]() {
            const auto& slices = m_radioModel.slices();
            if (slices.size() <= 1) return;
            int idx = 0;
            for (int i = 0; i < slices.size(); ++i)
                if (slices[i]->sliceId() == m_activeSliceId) { idx = i; break; }
            setActiveSlice(slices[(idx - 1 + slices.size()) % slices.size()]->sliceId());
        });
    m_shortcutManager.registerAction("split_toggle", "Split Toggle", "Slice",
        QKeySequence(), [this]() {
            toggleSplit(m_activeSliceId);
        });
    // Monitor TX (Hold) is driven by the app-level event filter
    // (handleSplitMonitorShortcut) because QShortcut has no "released" signal.
    // Registered with a null handler so the keyboard map lists it as bindable
    // — the same arrangement PTT (Hold) uses, and the place operators look for
    // hold-style controls. No default key: it is opt-in, and every unmodified
    // letter is already spoken for.
    m_shortcutManager.registerAction(kSplitMonitorActionId, "Monitor TX (Hold)",
        "Slice", QKeySequence(), nullptr);
    // Split Up N — the one-touch pileup offsets every modern rig has (#311).
    // These tune the TX slice; the RX slice does not move.
    m_shortcutManager.registerAction("split_up_1", "Split Up 1 kHz", "Slice",
        QKeySequence(), [this]() { applySplitOffsetKHz(1.0); });
    m_shortcutManager.registerAction("split_up_5", "Split Up 5 kHz", "Slice",
        QKeySequence(), [this]() { applySplitOffsetKHz(5.0); });
    m_shortcutManager.registerAction("split_up_10", "Split Up 10 kHz", "Slice",
        QKeySequence(), [this]() { applySplitOffsetKHz(10.0); });
    m_shortcutManager.registerAction("cycle_tx_slice", "Cycle TX Slice", "Slice",
        QKeySequence(), [this]() {
            const auto slices = m_radioModel.slices();
            if (slices.size() <= 1) return;
            int txIdx = 0;
            for (int i = 0; i < slices.size(); ++i) {
                if (slices[i]->isTxSlice()) { txIdx = i; break; }
            }
            slices[(txIdx + 1) % slices.size()]->setTxSlice(true);
        });

    // ── Filter ──────────────────────────────────────────────────────────
    // Step through the per-mode preset list via RxApplet so LSB/CWL/DIGL/RTTY
    // get the correct edge moved (issue #2208 — naive +/-100 Hz on the upper
    // edge collapsed the passband on lower-sideband modes).
    m_shortcutManager.registerAction("filter_widen", "Filter Widen", "Filter",
        QKeySequence(), [this]() {
            if (auto* rx = m_appletPanel->rxApplet()) rx->stepFilterWidth(+1);
        });
    m_shortcutManager.registerAction("filter_narrow", "Filter Narrow", "Filter",
        QKeySequence(), [this]() {
            if (auto* rx = m_appletPanel->rxApplet()) rx->stepFilterWidth(-1);
        });

    // ── Tuning ──────────────────────────────────────────────────────────
    m_shortcutManager.registerAction("step_up", "Step Size Up", "Tuning",
        QKeySequence(Qt::Key_BracketRight), [cycleStep]() { cycleStep(1); });
    m_shortcutManager.registerAction("step_down", "Step Size Down", "Tuning",
        QKeySequence(Qt::Key_BracketLeft), [cycleStep]() { cycleStep(-1); });
    m_shortcutManager.registerAction("lock_toggle", "Tune Lock Toggle", "Tuning",
        QKeySequence(Qt::Key_L), [this]() {
            auto* s = activeSlice();
            if (s) s->setLocked(!s->isLocked());
        });
    m_shortcutManager.registerAction("center_lock_toggle", "Center Lock Active Slice", "Tuning",
        QKeySequence(), [this]() {
            SliceModel* slice = activeSlice();
            if (slice) {
                setCenterLockForSlice(slice, !centerLockActiveForSlice(slice));
            }
        });

    // ── DSP ─────────────────────────────────────────────────────────────
    m_shortcutManager.registerAction("nb_toggle", "NB Toggle", "DSP",
        QKeySequence(), [this]() {
            auto* s = activeSlice();
            if (s) s->setNb(!s->nbOn());
        });
    m_shortcutManager.registerAction("nr2_toggle", "NR2 Toggle", "DSP",
        QKeySequence(), [this]() {
            m_aetherDspModePolicy.noteUserOverride();
            if (m_audio->nr2Enabled()) {
                QMetaObject::invokeMethod(m_audio, [this]() {
                    m_audio->setNr2Enabled(false);
                });
            } else {
                enableNr2WithWisdom();
            }
        });
    m_shortcutManager.registerAction("rn2_toggle", "RN2 (RNNoise) Toggle", "DSP",
        QKeySequence(), [this]() {
            m_aetherDspModePolicy.noteUserOverride();
            QMetaObject::invokeMethod(m_audio, [this]() {
                m_audio->setRn2Enabled(!m_audio->rn2Enabled());
            });
        });
    m_shortcutManager.registerAction("nr4_toggle", "NR4 Toggle", "DSP",
        QKeySequence(), [this]() {
            m_aetherDspModePolicy.noteUserOverride();
            QMetaObject::invokeMethod(m_audio, [this]() {
                m_audio->setNr4Enabled(!m_audio->nr4Enabled());
            });
        });
    m_shortcutManager.registerAction("dfnr_toggle", "DFNR Toggle", "DSP",
        QKeySequence(), [this]() {
            m_aetherDspModePolicy.noteUserOverride();
            QMetaObject::invokeMethod(m_audio, [this]() {
                m_audio->setDfnrEnabled(!m_audio->dfnrEnabled());
            });
        });
    m_shortcutManager.registerAction("tnf_toggle", "TNF Global Toggle", "DSP",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            // Through the model rather than a raw command string, so the
            // shortcut reaches a host-DSP notch as well as a Flex TNF.
            const bool wasOn = m_radioModel.tnfModel().globalEnabled();
            m_radioModel.tnfModel().requestGlobalTnfEnabled(!wasOn);
        });
    m_shortcutManager.registerAction("nr_cycle", "NR Cycle (Off/NR/NR2/NR4/DFNR)", "DSP",
        QKeySequence(), [this]() {
            auto* s = activeSlice();
            if (!s) return;
            // Every step but off → NR changes a client method. That one only
            // turns on the radio's own NR, so it leaves a remembered client
            // method for the automatic restore.
            const bool stepsClientMethod = m_audio->dfnrEnabled()
                || m_audio->nr4Enabled() || m_audio->nr2Enabled() || s->nrOn()
                || !m_radioModel.radioSideNoiseReductionAvailable(s->mode());
            if (stepsClientMethod) {
                m_aetherDspModePolicy.noteUserOverride();
            }
            if (m_audio->dfnrEnabled()) {
                // DFNR → off
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setDfnrEnabled(false); });
            } else if (m_audio->nr4Enabled()) {
                // NR4 → DFNR
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setNr4Enabled(false); });
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setDfnrEnabled(true); });
            } else if (m_audio->nr2Enabled()) {
                // NR2 → NR4
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setNr2Enabled(false); });
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setNr4Enabled(true); });
            } else if (s->nrOn()) {
                // NR → NR2
                s->setNr(false);
                enableNr2WithWisdom();
            } else if (!m_radioModel.radioSideNoiseReductionAvailable(s->mode())) {
                // off → NR2: a radio with no NR in this mode has no NR step.
                enableNr2WithWisdom();
            } else {
                // off → NR
                s->setNr(true);
            }
        });
    m_shortcutManager.registerAction("anf_toggle", "ANF Toggle", "DSP",
        QKeySequence(), [this]() {
            auto* s = activeSlice();
            if (s && !m_radioModel.requestRadioAutoNotch(s, !s->anfOn())) {
                showUnsupportedControlNotice();
            }
        });

    // ── AGC ─────────────────────────────────────────────────────────────
    m_shortcutManager.registerAction("agc_cycle", "AGC Mode Cycle", "AGC",
        QKeySequence(), [this]() {
            auto* s = activeSlice();
            if (!s) return;
            static const char* modes[] = {"off", "slow", "med", "fast"};
            QString cur = s->receiveAgcMode().toLower();
            int idx = 0;
            for (int i = 0; i < 4; ++i)
                if (cur == modes[i]) { idx = i; break; }
            s->setAgcMode(modes[(idx + 1) % 4]);
        });
    m_shortcutManager.registerAction("rf_gain_up", "RF Gain Up", "AGC",
        QKeySequence(), [stepActivePanRfGain]() {
            stepActivePanRfGain(1);
        }, true);
    m_shortcutManager.registerAction("rf_gain_down", "RF Gain Down", "AGC",
        QKeySequence(), [stepActivePanRfGain]() {
            stepActivePanRfGain(-1);
        }, true);
    // #5384: the AGC-T knob follows the slice's AGC mode (agc_off_level while
    // AGC is off, agc_threshold otherwise) as the on-screen slider does; the
    // range follows the same choice.
    m_shortcutManager.registerAction("agct_up", "AGC-T Up", "AGC",
        QKeySequence(), [this]() {
            if (auto* s = activeSlice()) {
                s->setAgcTKnobLevel(std::min(s->agcTKnobMaximum(),
                                             s->agcTKnobLevel() + 5));
            }
        }, true);
    m_shortcutManager.registerAction("agct_down", "AGC-T Down", "AGC",
        QKeySequence(), [this]() {
            if (auto* s = activeSlice()) {
                s->setAgcTKnobLevel(std::max(s->agcTKnobMinimum(),
                                             s->agcTKnobLevel() - 5));
            }
        }, true);

    // ── CW ──────────────────────────────────────────────────────────────
    m_shortcutManager.registerAction("cw_speed_up", "CW Speed Up (+5 WPM)", "CW",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& tx = m_radioModel.transmitModel();
            tx.setCwSpeed(std::min(100, tx.cwSpeed() + 5));
        });
    m_shortcutManager.registerAction("cw_speed_down", "CW Speed Down (-5 WPM)", "CW",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& tx = m_radioModel.transmitModel();
            tx.setCwSpeed(std::max(5, tx.cwSpeed() - 5));
        });
    m_shortcutManager.registerAction("cw_sidetone_toggle", "CW Sidetone Toggle", "CW",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& tx = m_radioModel.transmitModel();
            tx.setCwSidetone(!tx.cwSidetone());
        });
    m_shortcutManager.registerAction("cw_iambic_toggle", "CW Iambic Toggle", "CW",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& tx = m_radioModel.transmitModel();
            tx.setCwIambic(!tx.cwIambic());
        });
    m_shortcutManager.registerAction("cw_iambic_mode_toggle", "CW Iambic Mode Toggle (A/B)", "CW",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& tx = m_radioModel.transmitModel();
            tx.setCwIambicMode(tx.cwIambicMode() == 0 ? 1 : 0);
        });
    m_shortcutManager.registerAction("cw_swap_paddles_toggle", "CW Swap Paddles Toggle", "CW",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& tx = m_radioModel.transmitModel();
            tx.setCwSwapPaddles(!tx.cwSwapPaddles());
        });
    m_shortcutManager.registerAction("cwl_toggle", "CWL Frequency Offset Toggle", "CW",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            // The keyboard twin of the cw.cwlEnable MIDI gate
            // (MainWindow_Controllers.cpp): with no command plane the
            // `cw cwl_enabled` wire text is dropped, yet the optimistic
            // cwlEnabled() flip still lands and zero-beat mirrors its
            // correction on it (#5213). Refuse before the flip, and say so.
            if (!m_radioModel.hasCommandPlane()) {
                qCWarning(lcDevices) << "cwl_toggle refused: this radio takes CWL"
                                     << "as a slice mode, not an offset flag";
                showUnsupportedControlNotice();
                return;
            }
            auto& tx = m_radioModel.transmitModel();
            tx.setCwlEnabled(!tx.cwlEnabled());
        });
    m_shortcutManager.registerAction("cw_breakin_toggle", "CW Break-In (QSK) Toggle", "CW",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& tx = m_radioModel.transmitModel();
            tx.setCwBreakIn(!tx.cwBreakIn());
        });
    // Momentary CW actions are handled by the app-level event filter so
    // key release edges reach the netCW path too. keysTx even with null
    // handlers: CW keying IS transmitting; the flag lives with the action so a
    // future direct handler is born gated (#4057 review).
    m_shortcutManager.registerAction(kCwStraightKeyActionId, kCwStraightKeyActionName, "CW",
        QKeySequence(), nullptr, /*autoRepeat=*/false, /*keysTx=*/true);
    m_shortcutManager.registerAction(kCwLeftPaddleActionId, kCwLeftPaddleActionName, "CW",
        QKeySequence(), nullptr, /*autoRepeat=*/false, /*keysTx=*/true);
    m_shortcutManager.registerAction(kCwRightPaddleActionId, kCwRightPaddleActionName, "CW",
        QKeySequence(), nullptr, /*autoRepeat=*/false, /*keysTx=*/true);
    // The momentary handlers drive these press/release; they are the only
    // actions a left/right modifier key can trigger (#7354).
    for (const char* id : {kPttHoldActionId, kSplitMonitorActionId, kCwStraightKeyActionId,
                           kCwLeftPaddleActionId, kCwRightPaddleActionId})
        m_shortcutManager.markHoldKeyAction(QLatin1String(id));

    // ── EQ ──────────────────────────────────────────────────────────────
    m_shortcutManager.registerAction("tx_eq_toggle", "TX EQ Toggle", "EQ",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& eq = m_radioModel.equalizerModel();
            eq.setTxEnabled(!eq.txEnabled());
        });
    m_shortcutManager.registerAction("rx_eq_toggle", "RX EQ Toggle", "EQ",
        QKeySequence(), [this]() {
            if (!m_radioModel.isConnected()) return;
            auto& eq = m_radioModel.equalizerModel();
            eq.setRxEnabled(!eq.rxEnabled());
        });

    // ── Display ─────────────────────────────────────────────────────────
    // Band/Segment Zoom read the pan's radio-authoritative model state — see
    // togglePanZoomModeForPan below for why no client-side bool exists. (#4057)
    m_shortcutManager.registerAction("band_zoom", "Band Zoom", "Display",
        QKeySequence(), [this]() { togglePanZoomMode(/*segmentZoom=*/false); });
    m_shortcutManager.registerAction("segment_zoom", "Segment Zoom", "Display",
        QKeySequence(), [this]() { togglePanZoomMode(/*segmentZoom=*/true); });
    // Keyboard step uses kPanZoomFactor per press; rotary dials use a finer
    // per-detent factor (kRotaryPanZoomFactor in MainWindowHelpers.h).
    m_shortcutManager.registerAction("pan_zoom_in", "Panadapter Zoom In", "Display",
        QKeySequence(Qt::Key_Equal), [this]() { zoomActivePanadapter(1.0 / kPanZoomFactor); });
    m_shortcutManager.registerAction("pan_zoom_out", "Panadapter Zoom Out", "Display",
        QKeySequence(Qt::Key_Minus), [this]() { zoomActivePanadapter(kPanZoomFactor); });
    m_shortcutManager.registerAction("open_memories", "Open Memories Dialog", "Display",
        QKeySequence(Qt::Key_Slash), [this]() { showMemoryDialog(); });
#ifdef Q_OS_MACOS
    const QKeySequence windowMinimizeKey(QStringLiteral("Ctrl+M"));
    const QKeySequence windowFullScreenKey(QStringLiteral("Ctrl+Meta+F"));
#else
    const QKeySequence windowMinimizeKey;
    const QKeySequence windowFullScreenKey(Qt::Key_F11);
#endif
    m_shortcutManager.registerAction(
        "window_minimize", "Minimize Active Window", "Display",
        windowMinimizeKey, [this]() { minimizeActiveApplicationWindow(); },
        false, false, ShortcutManager::ShortcutPolicy::WindowManagement);
    m_shortcutManager.registerAction(
        "window_fullscreen", "Toggle Active Window Full Screen", "Display",
        windowFullScreenKey,
        [this]() { toggleActiveApplicationWindowFullScreen(); },
        false, false, ShortcutManager::ShortcutPolicy::WindowManagement);
    // No key sequence: Ctrl+Shift+M lives as an application QShortcut in
    // MainWindow.cpp (it must work with the menu bar hidden, which is
    // minimal mode's whole situation).  Registering the ACTION makes the
    // toggle reachable for MIDI bindings and the bridge's `shortcut`
    // verb — until now nothing could drive minimal mode programmatically,
    // which is also why the canvas-vs-minimal handoff went untested.
    m_shortcutManager.registerAction("minimal_mode", "Minimal Mode Toggle", "Display",
        QKeySequence(), [this]() { toggleMinimalModeFromAction(); });

    // ── RIT/XIT ─────────────────────────────────────────────────────────
    m_shortcutManager.registerAction("rit_toggle", "RIT Toggle", "RIT/XIT",
        QKeySequence(), [this]() {
            auto* s = activeSlice();
            if (s) s->setRit(!s->ritOn(), s->ritFreq());
        });
    m_shortcutManager.registerAction("xit_toggle", "XIT Toggle", "RIT/XIT",
        QKeySequence(), [this]() {
            auto* s = activeSlice();
            if (s) s->setXit(!s->xitOn(), s->xitFreq());
        });

    // ── Registry-declared actions (keyboard side; MIDI side publishes in
    // registerMidiParams). Before loadBindings so their saved keys load. ──
    const auto agApplet = [this]() {
        return m_appletPanel ? m_appletPanel->agApplet() : nullptr;
    };
    const auto selectAgAntenna = [this, agApplet](int portId, int antennaId) {
        auto* applet = agApplet();
        if (!applet || !applet->selectAntennaFromShortcut(portId, antennaId)) {
            refuseControlAction(tr("Antenna Genius Port %1 Antenna %2")
                                    .arg(portId == 1 ? QStringLiteral("A") : QStringLiteral("B"))
                                    .arg(antennaId));
        }
    };
    m_shortcutManager.registerAction("ag_a_antenna_1", "Antenna Genius Port A Antenna 1", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(1, 1); });
    m_shortcutManager.registerAction("ag_a_antenna_2", "Antenna Genius Port A Antenna 2", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(1, 2); });
    m_shortcutManager.registerAction("ag_a_antenna_3", "Antenna Genius Port A Antenna 3", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(1, 3); });
    m_shortcutManager.registerAction("ag_a_antenna_4", "Antenna Genius Port A Antenna 4", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(1, 4); });
    m_shortcutManager.registerAction("ag_a_antenna_5", "Antenna Genius Port A Antenna 5", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(1, 5); });
    m_shortcutManager.registerAction("ag_a_antenna_6", "Antenna Genius Port A Antenna 6", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(1, 6); });
    m_shortcutManager.registerAction("ag_a_antenna_7", "Antenna Genius Port A Antenna 7", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(1, 7); });
    m_shortcutManager.registerAction("ag_a_antenna_8", "Antenna Genius Port A Antenna 8", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(1, 8); });
    m_shortcutManager.registerAction("ag_a_cycle", "Antenna Genius Port A Cycle Antenna", "Antenna",
        QKeySequence(), [this, agApplet]() {
            auto* applet = agApplet();
            if (!applet || !applet->cycleAntennaFromShortcut(1)) {
                refuseControlAction(tr("Antenna Genius Port A Cycle Antenna"));
            }
        });
    m_shortcutManager.registerAction("ag_a_auto_toggle", "Antenna Genius Port A Toggle AUTO", "Antenna",
        QKeySequence(), [this, agApplet]() {
            auto* applet = agApplet();
            if (!applet || !applet->toggleAutoFromShortcut(1)) {
                refuseControlAction(tr("Antenna Genius Port A Toggle AUTO"));
            }
        });

    m_shortcutManager.registerAction("ag_b_antenna_1", "Antenna Genius Port B Antenna 1", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(2, 1); });
    m_shortcutManager.registerAction("ag_b_antenna_2", "Antenna Genius Port B Antenna 2", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(2, 2); });
    m_shortcutManager.registerAction("ag_b_antenna_3", "Antenna Genius Port B Antenna 3", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(2, 3); });
    m_shortcutManager.registerAction("ag_b_antenna_4", "Antenna Genius Port B Antenna 4", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(2, 4); });
    m_shortcutManager.registerAction("ag_b_antenna_5", "Antenna Genius Port B Antenna 5", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(2, 5); });
    m_shortcutManager.registerAction("ag_b_antenna_6", "Antenna Genius Port B Antenna 6", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(2, 6); });
    m_shortcutManager.registerAction("ag_b_antenna_7", "Antenna Genius Port B Antenna 7", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(2, 7); });
    m_shortcutManager.registerAction("ag_b_antenna_8", "Antenna Genius Port B Antenna 8", "Antenna",
        QKeySequence(), [selectAgAntenna]() { selectAgAntenna(2, 8); });
    m_shortcutManager.registerAction("ag_b_cycle", "Antenna Genius Port B Cycle Antenna", "Antenna",
        QKeySequence(), [this, agApplet]() {
            auto* applet = agApplet();
            if (!applet || !applet->cycleAntennaFromShortcut(2)) {
                refuseControlAction(tr("Antenna Genius Port B Cycle Antenna"));
            }
        });
    m_shortcutManager.registerAction("ag_b_auto_toggle", "Antenna Genius Port B Toggle AUTO", "Antenna",
        QKeySequence(), [this, agApplet]() {
            auto* applet = agApplet();
            if (!applet || !applet->toggleAutoFromShortcut(2)) {
                refuseControlAction(tr("Antenna Genius Port B Toggle AUTO"));
            }
        });

    m_shortcutManager.registerAction("pgxl_operate_toggle", "Power Genius XL Toggle OPERATE / STANDBY", "Amplifier",
        QKeySequence(), [this]() {
            auto* applet = m_appletPanel ? m_appletPanel->ampApplet() : nullptr;
            if (!applet || !applet->toggleOperate()) {
                refuseControlAction(tr("Power Genius XL Toggle OPERATE / STANDBY"));
            }
        });
    m_shortcutManager.registerAction("tgxl_operate_cycle", "Tuner Genius XL Cycle OPERATE / BYPASS / STANDBY", "Tuner",
        QKeySequence(), [this]() {
            auto* applet = m_appletPanel ? m_appletPanel->tunerApplet() : nullptr;
            if (!applet || !applet->cycleOperateFromShortcut()) {
                refuseControlAction(tr("Tuner Genius XL Cycle OPERATE / BYPASS / STANDBY"));
            }
        });

    registerControlActions();
    m_controlActions.publishShortcuts(m_shortcutManager);

    // ── Load user bindings and create QShortcuts ────────────────────────
    m_shortcutManager.loadBindings();
    s_keyboardShortcutsEnabled = m_keyboardShortcutsEnabled;
    syncOperatingShortcutsEnabled();
    m_shortcutManager.rebuildShortcuts(this, shortcutGuard);

    // Buttons name their bound key; the registry reads it live from here, so a
    // remap shows on the next hover and bindingsChanged rewrites the rest.
    m_controlActions.setBindingLookup([this](const QString& id) {
        const ShortcutManager::Action* a = m_shortcutManager.action(id);
        return a ? a->currentKey : QKeySequence();
    });
    m_shortcutTooltips = new ShortcutTooltips(m_controlActions, this);
    m_shortcutTooltips->setShortcutsEnabled(m_keyboardShortcutsEnabled);
    m_shortcutTooltips->refresh();
    connect(&m_shortcutManager, &ShortcutManager::bindingsChanged,
            m_shortcutTooltips, &ShortcutTooltips::refresh);

    m_sliderShortcutLeaseTimer.setSingleShot(true);
    connect(&m_sliderShortcutLeaseTimer, &QTimer::timeout, this,
            [this]() { releaseSliderShortcutLease(true); });

    // Temporarily yield global shortcuts while a clicked slider is being
    // nudged, then return keyboard control to the operator shortcuts.
    connect(qApp, &QApplication::focusChanged, this,
            [this](QWidget* /*old*/, QWidget* now) {
        if (auto* slider = qobject_cast<QAbstractSlider*>(now))
            beginSliderShortcutLease(slider);
        else if (auto* meter = qobject_cast<AetherSDR::MeterSlider*>(now))
            beginSliderShortcutLease(meter);
        else
            releaseSliderShortcutLease(false);
    });
}

int MainWindow::fireShortcutAction(const QString& id, bool allowTx)
{
    // The meta-object entry does not know the bridge's power ceiling: assume armed.
    return fireShortcutAction(id, allowTx, /*txCeilingArmed=*/true, {});
}

int MainWindow::fireShortcutAction(const QString& id, bool allowTx, bool txCeilingArmed,
                                   const std::shared_ptr<TxController>& controller)
{
    // Mirrors the MIDI dispatch path (fireShortcut in MainWindow_Controllers.cpp):
    // look up the registered action and run its handler directly. Actions with
    // no key sequence and no menu entry — e.g. Band Zoom / Segment Zoom — are
    // only reachable this way, so this is how the bridge exercises them.
    // The distinct result codes let the caller report honestly: "unknown id",
    // "keys TX" (per the action's registration-site keysTx flag — one source of
    // truth, no parallel id list), and "event-filter-driven" (ptt_hold, CW keys
    // register null handlers on purpose) are three different situations, not one
    // generic false (#4057 review).
    auto* a = m_shortcutManager.action(id);
    if (!a) {
        return ShortcutFireUnknownId;
    }
    if (a->keysTx && !allowTx) {
        return ShortcutFireTxBlocked;
    }
    if (ShortcutManager::bridgeRefusesTxDrive(*a, txCeilingArmed)) {
        return ShortcutFireTxDriveBlocked;
    }
    if (!a->handler && !a->txHandler) {
        return ShortcutFireNoDirectHandler;
    }
    if (a->keysTx) {
        if (a->txHandler) {
            if (!controller || !controller->valid() || !controller->belongsTo(&m_radioModel)) {
                return ShortcutFireTxBlocked;
            }
            if (m_radioModel.isConnected()) {
                // Copy before invoking: nested configuration may rebuild actions.
                const auto handler = a->txHandler;
                const TxController::Input input = controller->capture(a->txActivity);
                handler(input);
            }
        } else if (a->handler) {
            if (m_radioModel.isConnected()) {
                a->handler();
            }
        }
        return ShortcutFireTxOk;
    }
    a->handler();
    return ShortcutFireOk;
}

int MainWindow::injectKeyEventForAutomation(const QString& spec, bool press, bool allowTx)
{
    Q_UNUSED(allowTx);
    // The meta-object compatibility entry has no trusted producer identity.
    return injectKeyEventForAutomation(spec, press, false, /*txCeilingArmed=*/true, {});
}

int MainWindow::injectKeyEventForAutomation(const QString& spec, bool press, bool allowTx,
                                           bool txCeilingArmed,
                                           const std::shared_ptr<TxController>& controller)
{
    // Resolve an action id to its CURRENT binding first, so a rebind moves the
    // injected key with it (#3879); fall back to a literal sequence such as
    // "Ctrl+T" so a test can drive the modifier-tolerant release branch on
    // purpose. (#5079)
    QKeySequence seq;
    const ShortcutManager::Action* a = m_shortcutManager.action(spec);
    if (a && !a->currentKey.isEmpty()) {
        seq = a->currentKey;
    } else if (a) {
        // The id exists but has no binding (the CW momentary ids ship
        // unbound): say so, rather than "not a known action id".
        return KeyInjectUnbound;
    } else {
        seq = shortcutKeyFromText(spec, QKeySequence::PortableText);
        // fromString() parses unrecognised text into a non-empty sequence whose
        // key is Qt::Key_unknown, so isEmpty() alone would let garbage through.
        if (seq.isEmpty() || seq[0].key() == Qt::Key_unknown)
            return KeyInjectUnknownKey;
        a = m_shortcutManager.actionForKey(seq);
    }

    // A multi-chord sequence ("Ctrl+K, Ctrl+B") would be silently truncated
    // to its first chord by the seq[0] injection below — reject it instead,
    // so the verb never reports ok/consumed for chords it did not deliver.
    // The momentary family is single-chord by construction. (#5079)
    if (seq.count() > 1)
        return KeyInjectUnknownKey;

    // TX gate on the PRESS only. Blocking a release would leave the transmitter
    // keyed with no way to drop it — the failure failSafeMomentaryKeyingToRx
    // exists to prevent. A release is always safe to deliver.
    const bool keysTx = a && a->keysTx;
    if (press && keysTx && (!allowTx || !controller || !controller->valid()))
        return KeyInjectTxBlocked;
    // Drive (RF power) under the ceiling gates the press only; a release moves nothing.
    if (press && a && ShortcutManager::bridgeRefusesTxDrive(*a, txCeilingArmed))
        return KeyInjectTxDriveBlocked;
    // Any key the slider lease would apply to a focused drive slider, bound or not.
    QWidget* focus = QApplication::focusWidget();
    const bool leased = qobject_cast<QAbstractSlider*>(focus)
        && m_sliderShortcutLease.data() == focus && s_sliderShortcutLeaseActive;
    if (press && bridgeKeyMovesTxSetpoint(leased ? focus : nullptr, seq[0].key(),
                                          txCeilingArmed))
        return KeyInjectTxDriveBlocked;

    if (keysTx && a->handler) {
        if (!press) { return KeyInjectOk; }
        const int result = fireShortcutAction(a->id, allowTx, txCeilingArmed, controller);
        return result == ShortcutFireTxOk ? KeyInjectTxOk : KeyInjectTxBlocked;
    }

    const QKeyCombination kc = seq[0];
    TxInputKeyEvent ev(press ? QEvent::KeyPress : QEvent::KeyRelease,
                       kc.key(), kc.keyboardModifiers(), controller);

    // Send (not post) to the main window, never the focus widget: app-level
    // filters still run the real key path synchronously (isAccepted() is
    // meaningful), and a focused widget could key TX itself (Space on an
    // ATU/CWX button, Return on a default button), bypassing the action gate
    // and aetherTxKeying. No window-manager involvement.
    QApplication::sendEvent(this, &ev);
    if (!ev.isAccepted())
        return KeyInjectNotConsumed;
    return (press && keysTx) ? KeyInjectTxOk : KeyInjectOk;
}

void MainWindow::togglePanZoomModeForPan(const QString& panId, bool segmentZoom)
{
    // Both native span zoom and radio-owned mode flags share the declaration
    // gate used by the B/S buttons and the controller actions.
    auto* pan = panId.isEmpty() ? nullptr : m_radioModel.panadapter(panId);
    const auto zoom = m_radioModel.backendCapabilities().panZoomModes;
    const auto refusal = panZoomModeRefusal(
        m_radioModel.isConnected(),
        zoom.has_value(),
        /*panKnown=*/pan != nullptr);
    if (refusal == PanZoomModeRefusal::NotDeclared) {
        qCWarning(lcDevices)
            << (segmentZoom ? "segment zoom" : "band zoom")
            << "ignored: this radio declares no band/segment zoom";
        showUnsupportedControlNotice();
        return;
    }
    if (refusal != PanZoomModeRefusal::None || refuseViewLockedRangeChange(panId)) {
        return;
    }
    if (zoom->control == RadioCapabilities::PanZoomModes::Control::NativeScopeSpan) {
        // Past the gate the button is enabled, so every refusal below is
        // announced: a press that does nothing silently is the failure
        // PanZoomModeGate.h exists to prevent.
        const char* what = segmentZoom ? "segment zoom" : "band zoom";
        if (const auto blocked = nativePanZoomBlockedReason(pan)) {
            qCWarning(lcDevices).noquote() << what << "refused:" << *blocked;
            statusBar()->showMessage(*blocked, 5000);
            return;
        }
        if (!m_bandPlanMgr || zoom->nativeWidthsHz.isEmpty()) {
            qCWarning(lcDevices) << what << "refused: no band plan or declared scope widths";
            showUnsupportedControlNotice();
            return;
        }
        SliceModel* slice = preferredMemorySlice(panId);
        if (!slice) {
            qCWarning(lcDevices) << what << "refused: no receiver on this panadapter";
            statusBar()->showMessage(tr("No receiver on this panadapter to zoom around."), 5000);
            return;
        }
        const auto region = bandPlanZoomRegion(slice->frequency(), segmentZoom);
        if (!region) {
            // Reachable: the IARU plans stop at 6 m, and no shipped plan has 23 cm.
            qCWarning(lcDevices) << what << "refused: the active band plan has no"
                                 << (segmentZoom ? "segment" : "band") << "at"
                                 << slice->frequency() << "MHz";
            statusBar()->showMessage(
                tr("The active band plan has no %1 at %2 MHz.")
                    .arg(segmentZoom ? tr("segment") : tr("band"))
                    .arg(slice->frequency(), 0, 'f', 3),
                6000);
            return;
        }
        const auto request = nativePanZoomRequest(
            pan->zoomPlacement() == PanZoomPlacement::CenterAllocation,
            pan->centerMhz(), slice->frequency(), pan->maxBandwidthMhz(),
            region->first, region->second,
            {zoom->nativeWidthsHz.constData(),
             static_cast<std::size_t>(zoom->nativeWidthsHz.size())});
        if (!request) {
            qCWarning(lcDevices) << what << "refused: no native scope window fits"
                                 << region->first << "-" << region->second << "MHz";
            showUnsupportedControlNotice();
            return;
        }
        const bool widthSame = qFuzzyCompare(pan->bandwidthMhz(), request->widthMhz);
        if (request->centerMhz) {
            if (widthSame
                && std::llround(pan->centerMhz() * 1.0e6)
                       == std::llround(*request->centerMhz * 1.0e6)) {
                return;
            }
            m_radioModel.requestPanCenter(panId, *request->centerMhz, request->widthMhz);
        } else if (!widthSame) {
            m_radioModel.requestPanBandwidth(panId, request->widthMhz);
        }
        return;
    }
    // Flex keeps its zoom flags in radio status, so a manual pan/zoom clears
    // the model flag before the next toggle. The backend handles exclusion.
    const bool on = segmentZoom ? !pan->segmentZoomOn() : !pan->bandZoomOn();
    m_radioModel.requestPanControl(pan, {
        segmentZoom ? PanControlField::SegmentZoom : PanControlField::BandZoom, on});
}

void MainWindow::zoomActivePanadapter(double factor)
{
    if (!m_radioModel.isConnected()) {
        return;
    }

    auto* s = activeSlice();
    if (!s || s->panId().isEmpty()) {
        return;
    }

    auto* sw = spectrumForSlice(s);
    if (!sw) {
        return;
    }
    // A fixed span cannot zoom; skip the local preview too. A Kiwi pane's
    // zoom is that local view change, so it keeps working.
    if (panSpanFixedByBackend() && !kiwiSdrPanDisplaysKiwi(s->panId())) {
        return;
    }
    if (refuseViewLockedRangeChange(s->panId())) {
        return;
    }

    const double currentBw = sw->bandwidthMhz();
    // Clamp to limits so the final keypress snaps to exact min/max (#1458).
    const double newBw = std::clamp(currentBw * factor,
                                    m_radioModel.panMinBandwidthMhz(s->panId()),
                                    m_radioModel.panMaxBandwidthMhz(s->panId()));
    if (newBw == currentBw) {
        return;  // already at the hard limit
    }

    double newCenter = sw->centerMhz();

    // When zooming in, center on the active slice so repeated keypresses do
    // not push it toward the panadapter edge (#1932).
    if (factor < 1.0) {
        newCenter = s->frequency();
    }
    newCenter = std::max(newCenter, newBw / 2.0);

    sw->setFrequencyRange(newCenter, newBw);
    applyPanRangeRequest(s->panId(), newCenter, newBw, "pan-zoom");
}

bool MainWindow::setActivePanSpan(double bandwidthMhz)
{
    if (!m_radioModel.isConnected()) return false;
    auto* s = activeSlice();
    if (!s || s->panId().isEmpty()) return false;
    auto* sw = spectrumForSlice(s);
    if (!sw) return false;
    if (panSpanFixedByBackend() && !kiwiSdrPanDisplaysKiwi(s->panId())) return false;
    // Handled, with its own notice: the radio supports the preset, the lock refuses it.
    if (refuseViewLockedRangeChange(s->panId())) return true;
    const double bw = std::clamp(bandwidthMhz,
                                 m_radioModel.panMinBandwidthMhz(s->panId()),
                                 m_radioModel.panMaxBandwidthMhz(s->panId()));
    const double center = std::max(s->frequency(), bw / 2.0);
    sw->setFrequencyRange(center, bw);
    applyPanRangeRequest(s->panId(), center, bw, "pan-span-preset");
    return true;
}

void MainWindow::setPanZoomMode(bool segmentZoom, bool enable)
{
    // The capability rung comes first, ahead of the slice and pan lookup.
    // Whether this radio accepts zoom at all is a property of the radio, so
    // ask with the pan taken as present -- the same question and call shape that
    // bandSegmentZoomAvailable() asks for the B/S buttons. Asking it here also
    // means the refusal is announced even when no slice happens to be active,
    // rather than disappearing into the `!s` return below.
    const bool panZoomDeclared =
        m_radioModel.backendCapabilities().panZoomModes.has_value();
    if (panZoomModeRefusal(m_radioModel.isConnected(), panZoomDeclared,
                           /*panKnown=*/true)
            == PanZoomModeRefusal::NotDeclared) {
        qCWarning(lcDevices)
            << (segmentZoom ? "segment zoom" : "band zoom")
            << "ignored: this radio declares no band/segment zoom";
        showUnsupportedControlNotice();
        return;
    }
    auto* s = activeSlice();
    if (!s) {
        return;
    }
    const QString panId = !s->panId().isEmpty()
        ? s->panId()
        : (m_panStack ? m_panStack->activePanId() : m_radioModel.panId());
    // The remaining rungs, through the same predicate as
    // togglePanZoomModeForPan above. This explicit-state form is reached from
    // the FlexControl and RC28 wheel handlers. It checked isConnected() and a pan
    // id and never the capability. NotDeclared is already handled at the top
    // of this function, so what is left here is NotConnected and NoPan, both
    // of which were silent early returns before this PR and stay silent.
    auto* pan = panId.isEmpty() ? nullptr : m_radioModel.panadapter(panId);
    if (!panZoomModeWritable(m_radioModel.isConnected(), panZoomDeclared,
                             /*panKnown=*/pan != nullptr)
        || refuseViewLockedRangeChange(panId)) {
        return;
    }
    const auto zoom = m_radioModel.backendCapabilities().panZoomModes;
    if (zoom->control == RadioCapabilities::PanZoomModes::Control::NativeScopeSpan) {
        // Native span has no mode to clear, so "off" is a no-op here: a
        // FlexControl or RC28 wheel zooms one way on these radios, by design.
        if (enable) {
            togglePanZoomModeForPan(panId, segmentZoom);
        }
        return;
    }
    const bool current = segmentZoom ? pan->segmentZoomOn() : pan->bandZoomOn();
    if (current != enable) {
        m_radioModel.requestPanControl(pan, {
            segmentZoom ? PanControlField::SegmentZoom : PanControlField::BandZoom, enable});
    }
}

void MainWindow::togglePanZoomMode(bool segmentZoom)
{
    // No isConnected() check here: it was a second copy of the NotConnected
    // rung this PR centralised, sitting AHEAD of the gate on five of the six
    // surfaces -- the same two-copies-of-one-condition shape the gate exists
    // to remove, one layer up. togglePanZoomModeForPan asks the one predicate;
    // this only resolves which pan it asks about. (Deleting it does not make a
    // disconnected press speak -- activeSlice() below still returns early, and
    // the disconnected path was silent before this PR and stays silent.)
    auto* s = activeSlice();
    if (!s) {
        return;
    }
    const QString panId = !s->panId().isEmpty()
        ? s->panId()
        : (m_panStack ? m_panStack->activePanId() : m_radioModel.panId());
    togglePanZoomModeForPan(panId, segmentZoom);
}


} // namespace AetherSDR
