// PhoneCwApplet — APF row on the CW face (#4879).
//
// Three things are pinned here, and each of them broke (or would have broken)
// something an operator can see:
//
//   1. THE SLICE BINDING DOESN'T STACK. AppletPanel::setSlice() is called on
//      every active-slice change, and the connection it used to make had no
//      matching disconnect — so returning to a slice you had used before added
//      another modeChanged handler each time. The applet now owns both edges of
//      the binding. §3 counts the receivers directly: revisiting a slice must
//      leave exactly one.
//
//   2. THE ROW IS CAPABILITY-GATED. APF's only effect is `slice set <n> apf=`,
//      a Flex firmware verb — hasRadioSideDsp is too coarse (Icom declares
//      that for NR/NB/notch). Ungated on the always-visible CW face, the button
//      would move and persist while the audio never changed. §4.
//
//   3. THE TWO DIRECTIONS ROUND-TRIP, AND THE LEVEL FOLLOWS ENGAGEMENT. The
//      radio-side echo drives the UI (Principle II) and the slider is inert
//      while the filter is disengaged (#4658) — a slider that talks to a
//      filter that is off reads as "APF is broken". §1, §2.
//
// Deliberately NOT asserted: pixel geometry or styling. Those belong to the
// visual pass; what matters here is that the control is wired to the model and
// gated on the radio.

#include "gui/PhoneCwApplet.h"
#include "gui/AgcModeAvailability.h"
#include "gui/HGauge.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "core/backends/TransmitDelta.h"

#include <QAccessible>
#include <QApplication>
#include <QWheelEvent>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>

#include <cstdio>

using AetherSDR::PhoneCwApplet;
using AetherSDR::SliceModel;
using AetherSDR::SliceDspRequest;

static int g_failures = 0;

static void check(const char* what, bool ok, const QString& detail = {})
{
    std::printf("%s %s%s\n", ok ? "  ok  " : "  FAIL", what,
                (ok || detail.isEmpty())
                    ? ""
                    : qPrintable(QStringLiteral("  (%1)").arg(detail)));
    if (!ok) {
        ++g_failures;
    }
}

// receivers() is protected on QObject, which is exactly the introspection §3
// needs: the stacking bug is invisible from the outside, because a duplicated
// modeChanged handler just runs an idempotent setMode() twice.
class ProbeSlice : public SliceModel {
public:
    using SliceModel::SliceModel;
    int modeReceivers() const { return receivers(SIGNAL(modeChanged(QString))); }
};

int main(int argc, char** argv)
{
    qputenv("AETHER_AUTOMATION", "1");
    QApplication app(argc, argv);

    QComboBox agc;
    agc.addItems({"Off", "Slow", "Med", "Fast"});
    AetherSDR::setAgcModeAvailability(&agc, {"slow", "med", "fast"});
    check("unsupported AGC Off is disabled", !AetherSDR::currentAgcModeAvailable(&agc));
    agc.setCurrentIndex(3);
    check("implemented AGC Fast remains available", AetherSDR::currentAgcModeAvailable(&agc));
    AetherSDR::setAgcModeAvailability(&agc, {"off", "slow", "med", "fast"});
    agc.setCurrentIndex(0);
    check("next capable session restores AGC Off", AetherSDR::currentAgcModeAvailable(&agc));

    PhoneCwApplet applet;
    ProbeSlice sliceA(0);
    ProbeSlice sliceB(1);

    auto* apfBtn = applet.findChild<QPushButton*>(QStringLiteral("cwApfBtn"));
    auto* apfSlider = applet.findChild<QSlider*>(QStringLiteral("cwApfSlider"));
    auto* apfRow = applet.findChild<QWidget*>(QStringLiteral("cwApfRow"));
    check("APF row, button and slider carry their automation objectNames",
          apfBtn && apfSlider && apfRow);
    if (!apfBtn || !apfSlider || !apfRow) {
        return 1;   // nothing below can run
    }

    QWidget* compression = nullptr;
    QWidget* alcPhone = nullptr;
    QWidget* alcCw = nullptr;
    for (QWidget* widget : applet.findChildren<QWidget*>()) {
        if (widget->accessibleName() == "Compression gauge") {
            compression = widget;
        }
        if (widget->accessibleName() == "ALC gauge (Phone)") {
            alcPhone = widget;
        }
        if (widget->accessibleName() == "ALC gauge (CW)") {
            alcCw = widget;
        }
    }
    check("meter widgets are discoverable", compression && alcPhone && alcCw);
    if (!compression || !alcPhone || !alcCw) {
        return 1;
    }
    applet.setCompressionMaximumDb(30.0f);
    applet.updateCompression(30.0f);
    check("30dB compression reaches the complete gauge range",
          compression->property("gaugeMin").toFloat() == -30.0f
              && compression->property("gaugeValue").toFloat() == -30.0f);
    applet.setCompressionMaximumDb(25.0f);
    applet.updateCompression(30.0f);
    check("Flex compression face restores its25dB bound",
          compression->property("gaugeMin").toFloat() == -25.0f
              && compression->property("gaugeValue").toFloat() == -25.0f);
    applet.setAlcMeterUnit("Percent");
    applet.updateAlc(37.5f);
    for (QWidget* gauge : {alcPhone, alcCw}) {
        check("ALC mirrors display native percent with fractional precision",
              gauge->property("gaugeMin").toFloat() == 0.0f
                  && gauge->property("gaugeMax").toFloat() == 100.0f
                  && gauge->property("gaugeValue").toFloat() == 37.5f
                  && gauge->property("gaugeUnit").toString() == "%");
    }
    auto* animatedAlc = static_cast<AetherSDR::HGauge*>(alcPhone);
    animatedAlc->setValueImmediate(37.5f);
    applet.resetAlc();
    check("unkey retains the established ALC decay instead of snapping",
          animatedAlc->filledFraction() > 0.0f);
    check("percent ALC resets to0at unkey", alcPhone->property("gaugeValue").toFloat() == 0.0f);
    applet.setAlcMeterUnit("dBFS");
    applet.updateAlc(-8.5f);
    check("Flex/HL2 session restores native dBFS scale and value",
          alcPhone->property("gaugeMin").toFloat() == -20.0f
              && alcPhone->property("gaugeMax").toFloat() == 0.0f
              && alcPhone->property("gaugeValue").toFloat() == -8.5f
              && alcPhone->property("gaugeUnit").toString() == "dBFS");

    // Capability changes clamp the editor without sending unsolicited writes.
    AetherSDR::TransmitModel tx;
    applet.setTransmitModel(&tx);
    QSignalSpy cwCommands(&tx, &AetherSDR::TransmitModel::controlRequested);
    QSlider* speed = nullptr;
    QSlider* pitchSlider = nullptr;
    QLineEdit* pitch = nullptr;
    QLineEdit* speedText = nullptr;
    for (QSlider* slider : applet.findChildren<QSlider*>()) {
        if (slider->accessibleName() == QStringLiteral("CW speed")) {
            speed = slider;
        }
    }
    for (QSlider* slider : applet.findChildren<QSlider*>()) {
        if (slider->accessibleName() == QStringLiteral("CW pitch")) {
            pitchSlider = slider;
        }
    }
    for (QLineEdit* editor : applet.findChildren<QLineEdit*>()) {
        if (editor->accessibleName() == QStringLiteral("CW speed value")) {
            speedText = editor;
        }
        if (editor->accessibleName() == QStringLiteral("CW pitch frequency")) {
            pitch = editor;
        }
    }
    check("CW controls are accessible", speed && pitch && speedText && pitchSlider);
    if (!speed || !pitch || !speedText || !pitchSlider) {
        return 1;
    }
    speed->setValue(60);
    cwCommands.clear();
    applet.setCwControlLimits(6, 48, 300, 900, 5);
    check("capability clamp reconciles speed slider and text",
          speed->value() == 48 && speedText->text() == QStringLiteral("48"));
    check("Icom CW speed endpoints", speed->minimum() == 6 && speed->maximum() == 48);
    check("changing CW capabilities emits no command", cwCommands.isEmpty());
    check("pitch range and step follow capabilities",
          pitchSlider->minimum() == 300 && pitchSlider->maximum() == 900
              && pitchSlider->singleStep() == 5);
    pitchSlider->setValue(612);
    check("slider snaps pitch and sends exactly one request",
          tx.cwPitch() == 610 && pitchSlider->value() == 610
              && pitch->text() == QStringLiteral("610") && cwCommands.size() == 1);
    cwCommands.clear();
    pitch->setText(QStringLiteral("623"));
    QMetaObject::invokeMethod(pitch, "editingFinished", Qt::DirectConnection);
    check("editor uses the same capability step with one request",
          tx.cwPitch() == 625 && pitchSlider->value() == 625
              && pitch->text() == QStringLiteral("625") && cwCommands.size() == 1);
    pitch->setText(QStringLiteral("950"));
    QMetaObject::invokeMethod(pitch, "editingFinished", Qt::DirectConnection);
    check("pitch text commits at the radio maximum", tx.cwPitch() == 900 && pitchSlider->value() == 900);
    pitch->setText(QStringLiteral("250"));
    QMetaObject::invokeMethod(pitch, "editingFinished", Qt::DirectConnection);
    check("pitch text commits at the radio minimum", tx.cwPitch() == 300 && pitchSlider->value() == 300);
    applet.setCwControlLimits(5, 100, 100, 6000, 10);
    check("subsequent Flex session restores CW speed endpoints",
          speed->minimum() == 5 && speed->maximum() == 100);
    cwCommands.clear();
    pitch->setText(QStringLiteral("2500"));
    QMetaObject::invokeMethod(pitch, "editingFinished", Qt::DirectConnection);
    QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(pitchSlider);
    check("Flex pitch: the slider exposes a typed 2500 with one request",
          tx.cwPitch() == 2500 && pitch->text() == QStringLiteral("2500")
              && pitchSlider->value() == 2500
              && pitchSlider->minimum() == 200 && pitchSlider->maximum() == 2500
              && iface && iface->valueInterface()
              && iface->valueInterface()->currentValue().toInt() == 2500
              && pitchSlider->singleStep() == 10 && cwCommands.size() == 1);
    cwCommands.clear();
    applet.setCwControlLimits(5, 100, 100, 6000, 10);
    check("refresh keeps the expanded pitch with no write",
          pitchSlider->value() == 2500 && cwCommands.isEmpty());
    auto wheel = [pitchSlider](int delta) {
        QWheelEvent event({}, {}, {}, QPoint(0, delta), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(pitchSlider, &event);
    };
    wheel(-120);
    check("one notch down from 2500 requests 2490",
          tx.cwPitch() == 2490 && pitchSlider->value() == 2490
              && pitchSlider->maximum() == 2490 && cwCommands.size() == 1);
    cwCommands.clear();
    AetherSDR::TransmitDelta echo;
    echo.cwPitch = 100;
    tx.applyChanges(echo);
    check("low radio echo expands without writing",
          pitchSlider->value() == 100 && pitchSlider->minimum() == 100
              && pitchSlider->maximum() == 1200 && cwCommands.isEmpty());
    wheel(120);
    check("one notch up from 100 requests 110",
          tx.cwPitch() == 110 && pitchSlider->value() == 110
              && pitchSlider->minimum() == 110 && cwCommands.size() == 1);
    cwCommands.clear();
    pitchSlider->setSliderDown(true);
    pitchSlider->setValue(500);
    check("moving the handle keeps the drag scale steady",
          pitchSlider->minimum() == 110 && pitchSlider->value() == 500);
    pitchSlider->setSliderDown(false);
    check("release restores the usual span without another command",
          pitchSlider->minimum() == 200 && pitchSlider->maximum() == 1200
              && pitchSlider->value() == 500 && cwCommands.size() == 1);
    cwCommands.clear();
    echo.cwPitch = 733;
    tx.applyChanges(echo);
    check("radio echo preserves pitch without rounding or sending a request",
          pitchSlider->minimum() == 200 && pitchSlider->maximum() == 1200
              && pitchSlider->value() == 733 && pitch->text() == QStringLiteral("733")
              && cwCommands.isEmpty());
    applet.setCwControlLimits(6, 48, 300, 700, 5);
    check("capability clamp preserves the authoritative pitch readout",
          pitchSlider->value() == 700 && pitch->text() == QStringLiteral("733")
              && tx.cwPitch() == 733 && cwCommands.isEmpty());
    AetherSDR::TransmitDelta unrelatedStatus;
    unrelatedStatus.cwSpeed = 31;
    tx.applyChanges(unrelatedStatus);
    check("unrelated status leaves the authoritative pitch readout unchanged",
          pitchSlider->value() == 700 && pitch->text() == QStringLiteral("733")
              && tx.cwPitch() == 733 && cwCommands.isEmpty());
    applet.setCwControlLimits(5, 100, 100, 6000, 10);
    check("expanded pitch range restores the slider from radio state without a request",
          pitchSlider->value() == 733 && pitch->text() == QStringLiteral("733")
              && tx.cwPitch() == 733 && cwCommands.isEmpty());

    // ── §1  Unbound, then bound ─────────────────────────────────────────────
    std::printf("\nSection 1 — binding\n");
    check("1.1  inert before any slice is bound", !apfBtn->isEnabled());

    applet.setSlice(&sliceA);
    check("1.2  enabled once a slice is bound", apfBtn->isEnabled());
    check("1.3  level row still inert while APF is off (#4658)",
          !apfSlider->isEnabled());

    // ── §2  Both directions ─────────────────────────────────────────────────
    std::printf("\nSection 2 — round trip\n");
    QSignalSpy cmds(&sliceA, &SliceModel::receiveDspRequested);

    apfBtn->click();
    check("2.1  clicking APF asks the radio to engage it",
          cmds.size() == 1
              && qvariant_cast<SliceDspRequest>(cmds.last().at(0)).feature == SliceDspRequest::Feature::Apf
              && qvariant_cast<SliceDspRequest>(cmds.last().at(0)).field == SliceDspRequest::Field::Enabled
              && qvariant_cast<SliceDspRequest>(cmds.last().at(0)).enabled);
    check("2.2  level row follows engagement", apfSlider->isEnabled());

    // Radio-side echo drives the UI, not the button (Principle II): an APF
    // change made from the DSP tab, another Multi-Flex client or the front
    // panel has to land on this face too.
    sliceA.setApfLevel(72);
    check("2.3  a level echoed by the radio reaches the slider",
          apfSlider->value() == 72, QString::number(apfSlider->value()));

    sliceA.setApf(false);
    check("2.4  disengaging from the model unchecks the button",
          !apfBtn->isChecked());
    check("2.5  ...and re-disables the level row", !apfSlider->isEnabled());

    // ── §3  Re-binding does not stack handlers ──────────────────────────────
    std::printf("\nSection 3 — re-binding (the #4879 adjacent defect)\n");
    check("3.1  one modeChanged receiver after the first bind",
          sliceA.modeReceivers() == 1,
          QString::number(sliceA.modeReceivers()));

    applet.setSlice(&sliceB);
    check("3.2  binding elsewhere drops the old slice's handler",
          sliceA.modeReceivers() == 0,
          QString::number(sliceA.modeReceivers()));

    applet.setSlice(&sliceA);
    check("3.3  RETURNING to a slice still leaves exactly one handler",
          sliceA.modeReceivers() == 1,
          QString::number(sliceA.modeReceivers()));

    // The shape that used to fail: setSlice on every active-slice change, so an
    // operator cycling A -> B -> A -> B -> A stacked a handler per visit.
    for (int i = 0; i < 4; ++i) {
        applet.setSlice(&sliceB);
        applet.setSlice(&sliceA);
    }
    check("3.4  eight more slice changes still leave exactly one",
          sliceA.modeReceivers() == 1,
          QString::number(sliceA.modeReceivers()));
    check("3.5  ...and none stranded on the other slice",
          sliceB.modeReceivers() == 0,
          QString::number(sliceB.modeReceivers()));

    // Unbinding entirely must not leave the row live against a dead slice.
    applet.setSlice(nullptr);
    check("3.6  unbinding disables the row", !apfBtn->isEnabled());
    check("3.7  ...and leaves no handler behind", sliceA.modeReceivers() == 0,
          QString::number(sliceA.modeReceivers()));

    // ── §4  Capability gate ─────────────────────────────────────────────────
    std::printf("\nSection 4 — hasAudioPeakingFilter gate\n");
    applet.setSlice(&sliceA);
    // Nothing is realised in an offscreen test that never show()s the applet,
    // and the CW face is the non-current page of a QStackedWidget besides — so
    // isVisible() is false for everything here regardless of the gate.
    // isHidden() is the flag the gate actually sets, and the one that decides
    // whether the row appears once the operator switches to CW.
    check("4.1  row shows by default (permissive while disconnected)",
          !apfRow->isHidden());

    applet.setHasAudioPeakingFilter(false);
    check("4.2  a radio with no audio peaking filter hides the row entirely",
          apfRow->isHidden());
    check("4.3  ...and the hidden control cannot be driven", !apfBtn->isEnabled());

    // A gated row must not keep SENDING, which is the half that makes this a
    // capability gate rather than a cosmetic hide. Hiding and disabling stops a
    // person, but setChecked() still emits toggled — so drive it the way the
    // automation bridge would and assert nothing reaches the radio.
    const int before = cmds.count();
    apfBtn->setChecked(true);
    apfSlider->setValue(33);
    applet.setSlice(&sliceB);
    applet.setSlice(&sliceA);
    check("4.4  a programmatic toggle under the gate issues no APF command",
          cmds.count() == before, QString::number(cmds.count() - before));
    apfBtn->setChecked(false);

    applet.setHasAudioPeakingFilter(true);
    check("4.5  the row comes back when a capable radio attaches",
          !apfRow->isHidden() && apfBtn->isEnabled());

    applet.setMode(QStringLiteral("CWR"));
    applet.setTransmitControlsAvailable(false);
    check("receive-only CW keeps pitch and APF reachable while disabling keyer controls",
          pitch->isEnabled() && apfBtn->isEnabled() && !speed->isEnabled()
              && !speedText->isEnabled() && !speed->accessibleDescription().isEmpty());
    tx.setReceiveCwPitchConfirmation(true);
    QSignalSpy receivePitch(&tx, &AetherSDR::TransmitModel::cwPitchCommandIssued);
    cwCommands.clear();
    const int acceptedReceivePitch = tx.cwPitch();
    pitch->setText(QStringLiteral("720"));
    QMetaObject::invokeMethod(pitch, "editingFinished", Qt::DirectConnection);
    check("receive pitch editor shows accepted pitch until adoption",
          receivePitch.size() == 1 && receivePitch.last().at(0).toInt() == 720
              && pitch->text() == QString::number(acceptedReceivePitch)
              && pitchSlider->value() == acceptedReceivePitch && cwCommands.isEmpty());
    AetherSDR::TransmitDelta acceptedPitch;
    acceptedPitch.cwPitch = 720;
    tx.applyChanges(acceptedPitch);
    check("accepted receive pitch reaches the existing CW editor",
          pitch->text() == QStringLiteral("720") && pitchSlider->value() == 720
              && receivePitch.size() == 1);
    pitchSlider->setValue(800);
    check("receive pitch slider retains accepted state until adoption",
          receivePitch.size() == 2 && receivePitch.last().at(0).toInt() == 800
              && pitchSlider->value() == 720 && pitch->text() == QStringLiteral("720")
              && tx.cwPitch() == 720 && cwCommands.isEmpty());
    acceptedPitch.cwPitch = 800;
    tx.applyChanges(acceptedPitch);
    check("accepted receive pitch updates both controls without another request",
          pitchSlider->value() == 800 && pitch->text() == QStringLiteral("800")
              && receivePitch.size() == 2);
    applet.setTransmitControlsAvailable(true);
    check("next transmitter session restores the existing keyer controls",
          speed->isEnabled() && speedText->isEnabled() && pitch->isEnabled());

    std::printf("\n%s — %d failure(s)\n", g_failures ? "FAILED" : "PASSED",
                g_failures);
    return g_failures ? 1 : 0;
}
