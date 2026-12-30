// #7314: exercise the outgoing flush and incoming restore on two applets.
// #7814: the RTTY pane's transmit line, its keys and its settings menu.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AutomationServer.h"
#include "gui/PanadapterApplet.h"
#include "gui/RangeSlider.h"
#include "gui/RttyDecodeSettings.h"
#include "models/RadioModel.h"
#include "models/CwDecodeSettings.h"

#include <QApplication>
#include <QComboBox>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSlider>
#include <QStringList>
#include <QTextEdit>
#include <QTimer>

#include <cmath>
#include <cstdio>

using namespace AetherSDR;

namespace AetherSDR {
class AutomationServerTestAccess {
public:
    // In process: no socket is opened.
    static QJsonObject request(AutomationServer& server, const QJsonObject& object)
    {
        return server.handleLine(QJsonDocument(object).toJson(QJsonDocument::Compact), nullptr);
    }
};
} // namespace AetherSDR

namespace {

QSlider* sensitivitySlider(PanadapterApplet& pan)
{
    for (QSlider* slider : pan.findChildren<QSlider*>()) {
        if (slider->accessibleName() == QStringLiteral("CW decode sensitivity")) {
            return slider;
        }
    }
    return nullptr;
}

int savedGgmorseSensitivity()
{
    return AppSettings::instance().value("CwDecoderSensitivity", "30").toString().toInt();
}

bool hasGgmorseThreshold(const PanadapterApplet& pan, int sensitivity)
{
    const float expected = 1.0f - (sensitivity / 100.0f) * 0.9f;
    return std::abs(pan.cwCostThreshold() - expected) < 1e-4f;
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("cw-sens-pan-move"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "Could not create the isolated settings profile\n");
        return 1;
    }

    QApplication app(argc, argv);
    AppSettings& settings = AppSettings::instance();
    settings.load();
    settings.setValue("CwDecoderSensitivity", "30");

    int failures = 0;
    const auto check = [&failures](bool condition, const char* description) {
        std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", description);
        if (!condition) {
            ++failures;
        }
    };

    PanadapterApplet outgoingPan;
    PanadapterApplet incomingPan;
    QSlider* outgoingSlider = sensitivitySlider(outgoingPan);
    QSlider* incomingSlider = sensitivitySlider(incomingPan);
    check(outgoingSlider && incomingSlider, "Both CW Sens sliders are present");
    if (!outgoingSlider || !incomingSlider) {
        return 1;
    }
    check(hasGgmorseThreshold(incomingPan, 30), "Incoming pan starts at saved Sens 30");

    outgoingSlider->setValue(80);
    outgoingPan.flushCwSens();
    check(savedGgmorseSensitivity() == 80, "Outgoing pan flushes pending Sens 80");
    incomingPan.restoreCwSens();
    check(incomingSlider->value() == 80, "Incoming slider shows saved Sens 80");
    check(hasGgmorseThreshold(incomingPan, 80), "Incoming threshold follows saved Sens 80");

    incomingSlider->setValue(40);
    emit incomingSlider->sliderReleased();
    // Process the outgoing slider's still-pending 500 ms debounce.
    QEventLoop debounceWindow;
    QTimer::singleShot(800, &debounceWindow, &QEventLoop::quit);
    debounceWindow.exec();
    check(savedGgmorseSensitivity() == 40, "Outgoing debounce preserves incoming Sens 40");

    incomingSlider->setValue(55);
    settings.setValue("CwDecoderSensitivity", "10");
    incomingPan.restoreCwSens();
    check(incomingSlider->value() == 55, "Restore preserves an unsaved slider edit");
    incomingPan.flushCwSens();

    settings.setValue("CwDecoderSensitivity", "250");
    outgoingPan.restoreCwSens();
    check(outgoingSlider->value() == 100 && hasGgmorseThreshold(outgoingPan, 100),
          "Out-of-range saved Sens clamps to 100");

#ifdef HAVE_CW_RX_BACKENDS
    settings.setValue("CwDecoderSensitivity", "60");
    CwDecodeSettings::setSensitivity(QStringLiteral("deepfist"), 50);
    incomingPan.setCwBackendState(QStringLiteral("deepfist"), false, {}, false, false, {});
    check(incomingSlider->value() == 50, "DeepFist slider shows its saved Sens 50");
    check(hasGgmorseThreshold(incomingPan, 60), "ggmorse keeps its own saved Sens with DeepFist selected");
#endif

    QSlider* firstSens = outgoingPan.findChild<QSlider*>(QStringLiteral("rttySensSlider"));
    QSlider* secondSens = incomingPan.findChild<QSlider*>(QStringLiteral("rttySensSlider"));
    QTextEdit* decoded = incomingPan.findChild<QTextEdit*>(QStringLiteral("rttyDecodeText"));
    check(firstSens && secondSens && decoded, "RTTY Sens sliders and decoded text are present");
    if (!firstSens || !secondSens || !decoded) {
        return 1;
    }

    QComboBox* firstBaud = outgoingPan.findChild<QComboBox*>(QStringLiteral("rttyBaudCombo"));
    QPushButton* firstReverse = outgoingPan.findChild<QPushButton*>(QStringLiteral("rttyReverseButton"));
    QComboBox* secondBaud = incomingPan.findChild<QComboBox*>(QStringLiteral("rttyBaudCombo"));
    QPushButton* secondReverse = incomingPan.findChild<QPushButton*>(QStringLiteral("rttyReverseButton"));
    check(firstBaud && firstReverse && secondBaud && secondReverse, "Both panes expose Baud and REV");
    if (!firstBaud || !firstReverse || !secondBaud || !secondReverse) {
        return 1;
    }

    outgoingPan.setRttyPanelVisible(true);
    firstBaud->setCurrentText(QStringLiteral("75"));
    firstReverse->setChecked(true);
    firstSens->setValue(80);
    outgoingPan.setRttyPanelVisible(false);
    incomingPan.setRttyPanelVisible(true);
    check(secondSens->value() == 80, "A pending RTTY Sens edit follows the decoder");
    incomingPan.appendRttyText(QStringLiteral("A"), 0.60f);
    incomingPan.appendRttyText(QStringLiteral("B"), 0.95f);
    check(decoded->toPlainText() == QStringLiteral("B"), "The destination filters at the new Sens");

    check(incomingPan.rttyBaud() == 75.0f && incomingPan.rttyReverse(),
          "The destination supplies the selected baud and polarity to the decoder");
    secondBaud->setCurrentText(QStringLiteral("100"));
    secondReverse->setChecked(false);
    secondSens->setValue(20);
    incomingPan.setRttyPanelVisible(true);
    check(secondSens->value() == 20, "Refreshing the same pane preserves the current edit");
    emit secondSens->sliderReleased();
    QTimer::singleShot(800, &debounceWindow, &QEventLoop::quit);
    debounceWindow.exec();
    check(RttyDecodeSettings::sensitivity() == 20, "The previous pan's timer preserves the newer edit");
    incomingPan.setRttyPanelVisible(false);
    outgoingPan.setRttyPanelVisible(true);
    check(outgoingPan.rttyBaud() == 100.0f && !outgoingPan.rttyReverse(),
          "The new baud and normal polarity follow the decoder back");
    check(firstSens->value() == 20, "An already saved RTTY Sens edit follows the decoder back");

    // An edit made on a hidden pane (no UI path, but setValue can) is shown
    // and saved, not replaced by the setting and then written back.
    outgoingPan.setRttyPanelVisible(false);
    secondSens->setValue(65);
    incomingPan.setRttyPanelVisible(true);
    check(secondSens->value() == 65 && RttyDecodeSettings::sensitivity() == 65,
          "An edit made while hidden survives the pane being shown");
    QTimer::singleShot(800, &debounceWindow, &QEventLoop::quit);
    debounceWindow.exec();
    check(RttyDecodeSettings::sensitivity() == 65, "The hidden edit's debounce writes the same value");

    // The model button keeps one accessible name, so its description carries the action.
    auto* modelAction = incomingPan.findChild<QPushButton*>(QStringLiteral("rttyModelAction"));
    check(modelAction != nullptr, "The RTTY model button is present");
    if (modelAction) {
        incomingPan.setRttyBackendState({}, {}, {}, true, false);
        const QString cancel = modelAction->accessibleDescription();
        incomingPan.setRttyBackendState({}, {}, {}, false, true);
        const QString retry = modelAction->accessibleDescription();
        check(cancel.startsWith(QLatin1String("Cancel")) && retry.startsWith(QLatin1String("Retry")),
              "A screen reader is told whether the RTTY model button cancels or retries");
    }

    // #5745: the CW pitch range keeps CwDecodeSettings::kPitchMinGap between its
    // handles, so it can never be zero wide; the WPM range has no gap.
    RangeSlider* pitchRange = nullptr;
    RangeSlider* speedRange = nullptr;
    for (RangeSlider* slider : incomingPan.findChildren<RangeSlider*>()) {
        if (slider->toolTip().contains(QLatin1String("pitch"))) { pitchRange = slider; }
        if (slider->toolTip().contains(QLatin1String("speed"))) { speedRange = slider; }
    }
    check(pitchRange && pitchRange->minimumGap() == CwDecodeSettings::kPitchMinGap
              && speedRange && speedRange->minimumGap() == 0,
          "The CW pitch range keeps a 50 Hz gap and the WPM range none");
    if (pitchRange) {
        pitchRange->setHigh(pitchRange->low());
        check(pitchRange->high() - pitchRange->low() == CwDecodeSettings::kPitchMinGap,
              "Moving the pitch range's high handle onto low leaves 50 Hz between them");
    }

    // The transmit line. What the pane asks for, in order.
    QStringList asked;
    QObject::connect(&incomingPan, &PanadapterApplet::rttyTxStartRequested, &app,
                     [&](bool send, const TxCoordinator::Request* origin) {
        asked << (send ? QStringLiteral("send") : QStringLiteral("tx")) + (origin ? "(device)" : "");
    });
    QObject::connect(&incomingPan, &PanadapterApplet::rttyTxStopRequested, &app, [&] { asked << "stop"; });
    QObject::connect(&incomingPan, &PanadapterApplet::rttyTxAbortRequested, &app, [&] { asked << "abort"; });
    QObject::connect(&incomingPan, &PanadapterApplet::rttyTxBackspace, &app, [&] { asked << "backspace"; });
    QObject::connect(&incomingPan, &PanadapterApplet::rttyTxTyped, &app,
                     [&](const QString& text) { asked << "typed:" + text; });
    QObject::connect(&incomingPan, &PanadapterApplet::rttyTxTextReplaced, &app,
                     [&](const QString& text) { asked << "replaced:" + text; });
    auto* box = incomingPan.findChild<QLineEdit*>(QStringLiteral("rttyTxText"));
    check(box != nullptr, "The RTTY transmit box is present");
    if (!box) { return 1; }
    auto* txLine = incomingPan.findChild<QWidget*>(QStringLiteral("rttyTxLine"));
    check(txLine && txLine->isHidden() && !incomingPan.rttyTxAvailable(),
          "Until a radio that transmits RTTY is connected, the transmit line is hidden");
    incomingPan.setRttyTxAvailable(true);
    check(txLine && !txLine->isHidden() && incomingPan.rttyTxAvailable(), "On a Flex the transmit line is shown");
    const auto press = [](QWidget* target, int key, Qt::KeyboardModifiers modifiers, const QString& text = {}) {
        QKeyEvent claim(QEvent::ShortcutOverride, key, modifiers, text);
        claim.setAccepted(false);
        QApplication::sendEvent(target, &claim);
        QKeyEvent down(QEvent::KeyPress, key, modifiers, text);
        QApplication::sendEvent(target, &down);
        return claim.isAccepted();   // true: no shortcut anywhere sees the key
    };
    const bool keptFromShortcuts = press(box, Qt::Key_T, Qt::ControlModifier)
        && press(box, Qt::Key_R, Qt::ControlModifier) && press(box, Qt::Key_Escape, Qt::NoModifier)
        && press(box, Qt::Key_T, Qt::NoModifier, QStringLiteral("t"))
        && press(box, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"))
        && press(box, Qt::Key_Backspace, Qt::NoModifier);
    check(asked == QStringList({"tx", "stop", "abort", "typed:t", "typed:\n", "backspace"}),
          "In the transmit box, Ctrl-T is TX, Ctrl-R Stop, Esc Abort, and letters are text");
    check(keptFromShortcuts, "and none of them reaches an application shortcut (T is MOX)");
    asked.clear();
    press(box, Qt::Key_NumberSign, Qt::ControlModifier | Qt::AltModifier, QStringLiteral("#"));
    press(box, Qt::Key_F, Qt::ControlModifier, QStringLiteral("\x06"));
    check(asked == QStringList{"typed:#"}, "A character typed with AltGr (Ctrl+Alt on Windows) is text");
    asked.clear();
    for (QWidget* elsewhere : {static_cast<QWidget*>(decoded), static_cast<QWidget*>(&incomingPan)}) {
        press(elsewhere, Qt::Key_T, Qt::ControlModifier);
        press(elsewhere, Qt::Key_R, Qt::ControlModifier);
        press(elsewhere, Qt::Key_Escape, Qt::NoModifier);
    }
    check(asked.isEmpty(), "Outside the box the same keys transmit, stop and abort nothing");

    incomingPan.setRttyTxPending(QStringLiteral("CQ\nDE"));
    check(box->text() == QStringLiteral("CQ\u21B5DE") && asked.isEmpty(),
          "The box shows the queue on one line, and showing it is not typing");
    box->setText(QStringLiteral("QRZ\u21B5"));
    check(asked == QStringList{"replaced:QRZ\n"}, "Text set by dictation becomes the queue");

    const auto control = [&](const char* name) {
        return incomingPan.findChild<QPushButton*>(QLatin1String(name));
    };
    using Phase = PanadapterApplet::RttyTxPhase;
    QPushButton* tx = control("rttyTxButton");
    QPushButton* send = control("rttyTxSendButton");
    QPushButton* stop = control("rttyTxStopButton");
    QPushButton* abort = control("rttyTxAbortButton");
    if (tx && send && stop && abort) {
        incomingPan.setRttyTxState(Phase::Idle, false, QStringLiteral("Slice B is the transmit slice."));
        check(!tx->isEnabled() && !send->isEnabled() && !stop->isEnabled() && !abort->isEnabled()
                  && tx->toolTip() == QLatin1String("Slice B is the transmit slice.")
                  && send->toolTip() == tx->toolTip()
                  && tx->accessibleDescription() == tx->toolTip()
                  && send->accessibleDescription() == tx->toolTip(),
              "Refused, TX and Send are greyed and say why");
        incomingPan.setRttyTxState(Phase::Idle, false, {});
        const bool withText = tx->isEnabled() && send->isEnabled();
        incomingPan.setRttyTxPending({});
        check(withText && tx->isEnabled() && !send->isEnabled(), "Send waits for text, TX does not");
        incomingPan.setRttyTxState(Phase::Sending, false, {});
        const bool sending = tx->isEnabled() && tx->isChecked() && !send->isEnabled()
            && stop->isEnabled() && abort->isEnabled();
        incomingPan.setRttyTxState(Phase::Sending, true, {});
        check(sending && !tx->isEnabled() && !stop->isEnabled() && abort->isEnabled(),
              "Transmitting, TX and Stop end the over once; Abort works until it has ended");
        incomingPan.setRttyTxState(Phase::Idle, false, {});
        const auto* status = incomingPan.findChild<QLabel*>(QStringLiteral("rttyTxStatus"));
        const auto says = [status](const char* text) {
            return status && status->text() == QLatin1String(text);
        };
        incomingPan.setRttyTxOutcome(QStringLiteral("Nothing was typed for 30 s."));
        const bool shown = says("Nothing was typed for 30 s.");
        incomingPan.setRttyTxState(Phase::Idle, false, QStringLiteral("Slice B is the transmit slice."));
        const bool refusalFirst = says("Slice B is the transmit slice.");
        incomingPan.setRttyTxState(Phase::Idle, false, {});
        press(box, Qt::Key_C, Qt::NoModifier, QStringLiteral("c"));
        check(shown && refusalFirst && says(""),
              "The line says why the over ended, a refusal comes first, typing clears it");
        incomingPan.setRttyTxState(Phase::Starting, false, {});
        const bool starting = says("Starting") && abort->isEnabled();
        incomingPan.setRttyTxState(Phase::Sending, false, {});
        check(starting && says("Transmitting"), "Until the radio is keyed the line says Starting, and Abort works");
        incomingPan.setRttyTxState(Phase::Idle, false, {});
        for (QPushButton* button : {tx, send}) {
            incomingPan.setRttyTxPending(QStringLiteral("CQ"));
            decoded->setFocus();
            asked.clear();
            button->click();
            check(asked.size() == 1 && incomingPan.focusWidget() == box,
                  "TX and Send put the cursor in the box, so the next letter is text");
        }
        incomingPan.setRttyTxPending({});
        // Moving TX to another slice: for a moment no slice has it.
        incomingPan.setRttyTxState(Phase::Idle, false, QStringLiteral("No transmit slice is assigned."));
        incomingPan.setRttyTxOutcome(QStringLiteral("No transmit slice is assigned."));
        incomingPan.setRttyTxState(Phase::Idle, false, QStringLiteral("Slice B is the transmit slice."));
        const bool current = says("Slice B is the transmit slice.");
        incomingPan.setRttyTxState(Phase::Idle, false, {});
        check(current && says(""), "A refusal that ended the over is gone from the line with its cause");
    } else {
        check(false, "The RTTY transmit buttons are present");
    }

    // Another family after a Flex: the line goes, and the pane is shorter by it.
    {
        incomingPan.setRttyPanelVisible(true);
        QWidget* rttyPanel = txLine ? txLine->parentWidget() : nullptr;
        const int flexHeight = rttyPanel ? rttyPanel->maximumHeight() : 0;
        incomingPan.setRttyTxAvailable(false);
        const bool hidden = txLine && txLine->isHidden() && rttyPanel
            && rttyPanel->maximumHeight() < flexHeight;
        incomingPan.setRttyTxAvailable(true);
        check(hidden && txLine && !txLine->isHidden() && rttyPanel
                  && rttyPanel->maximumHeight() == flexHeight,
              "Swapping to a radio without RTTY transmit hides the line, and back to a Flex shows it");
    }

    // The bridge cannot put text on the air without "Allow TX via MCP".
    {
        incomingPan.setRttyPanelVisible(true);
        incomingPan.setRttyTxAvailable(true);
        incomingPan.resize(600, 400);
        incomingPan.show();
        QEventLoop shown;
        QTimer::singleShot(100, &shown, &QEventLoop::quit);
        shown.exec();
        incomingPan.setRttyTxPending({});
        asked.clear();
        AutomationServer server;
        server.setTxAllowed(false);
        const QJsonObject reply = AutomationServerTestAccess::request(server,
            QJsonObject{{QStringLiteral("cmd"), QStringLiteral("invoke")},
                        {QStringLiteral("target"), QStringLiteral("rttyTxText")},
                        {QStringLiteral("action"), QStringLiteral("setText")},
                        {QStringLiteral("value"), QStringLiteral("CQ")}});
        std::printf("bridge reply: %s\n", QJsonDocument(reply).toJson(QJsonDocument::Compact).constData());
        check(box->isVisible() && !reply.value(QStringLiteral("ok")).toBool()
                  && reply.value(QStringLiteral("error")).toString().startsWith(QStringLiteral("blocked: 'rttyTxText'"))
                  && box->text().isEmpty() && asked.isEmpty(),
              "Without TX permission the bridge cannot set the transmit text");
        RadioModel radio;
        server.setRadioModel(&radio);
        server.setTxAllowed(true);
        const QJsonObject allowed = AutomationServerTestAccess::request(server,
            QJsonObject{{QStringLiteral("cmd"), QStringLiteral("invoke")},
                        {QStringLiteral("target"), QStringLiteral("rttyTxText")},
                        {QStringLiteral("action"), QStringLiteral("setText")},
                        {QStringLiteral("value"), QStringLiteral("CQ")}});
        QEventLoop deferred;
        QTimer::singleShot(100, &deferred, &QEventLoop::quit);
        deferred.exec();
        std::printf("bridge reply with TX allowed: %s\n",
                    QJsonDocument(allowed).toJson(QJsonDocument::Compact).constData());
        check(allowed.value(QStringLiteral("ok")).toBool() && asked == QStringList{"replaced:CQ"},
              "With TX permission the bridge's setText becomes the queue");
        server.setTxAllowed(false);
        server.setRadioModel(nullptr);
        incomingPan.setRttyTxPending({});
        asked.clear();
        incomingPan.hide();
    }

    // The radio can remove a pan while one of its menus is open.
    for (const char* name : {"rttyDecoderSettings", "rttyTxSettings"}) {
        auto* removedPan = new PanadapterApplet;
        removedPan->setRttyBackend(QStringLiteral("fldigi"));
        removedPan->setRttyTxAvailable(true);
        auto* menuButton = removedPan->findChild<QPushButton*>(QLatin1String(name));
        bool menuWasOpen = false;
        QTimer::singleShot(0, &app, [&] {
            menuWasOpen = qobject_cast<QMenu*>(QApplication::activePopupWidget()) != nullptr;
            delete removedPan;
        });
        if (menuButton) { menuButton->click(); }
        check(menuButton && menuWasOpen, "Removing a pan with an RTTY menu open is safe");
    }

    return failures == 0 ? 0 : 1;
}
