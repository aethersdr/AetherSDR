// #7314: exercise the outgoing flush and incoming restore on two applets.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/PanadapterApplet.h"
#include "gui/RangeSlider.h"
#include "gui/RttyDecodeSettings.h"
#include "models/CwDecodeSettings.h"

#include <QApplication>
#include <QComboBox>
#include <QEventLoop>
#include <QMenu>
#include <QPushButton>
#include <QSlider>
#include <QTextEdit>
#include <QTimer>

#include <cmath>
#include <cstdio>

using namespace AetherSDR;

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

    // The radio can remove a pan while its decoder menu is open.
    auto* removedPan = new PanadapterApplet;
    removedPan->setRttyBackend(QStringLiteral("fldigi"));
    auto* menuButton = removedPan->findChild<QPushButton*>(QStringLiteral("rttyDecoderSettings"));
    bool menuWasOpen = false;
    QTimer::singleShot(0, &app, [&] {
        menuWasOpen = qobject_cast<QMenu*>(QApplication::activePopupWidget()) != nullptr;
        delete removedPan;
    });
    if (menuButton) { menuButton->click(); }
    check(menuButton && menuWasOpen, "Removing a pan with its RTTY decoder menu open is safe");

    return failures == 0 ? 0 : 1;
}
