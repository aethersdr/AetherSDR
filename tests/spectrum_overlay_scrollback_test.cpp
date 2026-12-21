// The Display panel's Scrollback row (#8077): laid out like NB Blank, applied on
// release, dimmed with a reason while off. Widget only, offscreen, no backend.

#include "TestSettingsProfile.h"
#include "gui/SpectrumOverlayMenu.h"
#include "gui/WaterfallValue.h"

#include <QApplication>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>
#include <QWidget>

#include <cstdio>

using namespace AetherSDR;

static int g_failed = 0;

static void check(bool ok, const char* name)
{
    if (!ok) {
        ++g_failed;
        std::fprintf(stderr, "FAIL: %s\n", name);
    }
}

int main(int argc, char* argv[])
{
    TestSettingsProfile profile(QStringLiteral("spectrum-overlay-scrollback"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    QWidget parent;
    SpectrumOverlayMenu menu(&parent);

    auto* slider = parent.findChild<QSlider*>(
        QStringLiteral("displayWfScrollbackSlider"));
    auto* button = parent.findChild<QPushButton*>(
        QStringLiteral("displayWfScrollbackBtn"));
    auto* blankerSlider = parent.findChild<QSlider*>(
        QStringLiteral("displayWfBlankerThreshSlider"));
    auto* blankerButton = parent.findChild<QPushButton*>(
        QStringLiteral("displayWfBlankerBtn"));
    if (!slider || !button || !blankerSlider || !blankerButton) {
        std::fprintf(stderr, "FAIL: the Scrollback and NB Blank rows exist\n");
        return 1;
    }

    auto* grid = qobject_cast<QGridLayout*>(slider->parentWidget()->layout());
    if (!grid) {
        std::fprintf(stderr, "FAIL: the row is in the panel's grid\n");
        return 1;
    }
    const auto cell = [grid](QWidget* widget) {
        int row = 0;
        int column = 0;
        int rowSpan = 0;
        int columnSpan = 0;
        grid->getItemPosition(grid->indexOf(widget), &row, &column, &rowSpan,
                              &columnSpan);
        return QRect(column, row, columnSpan, rowSpan);
    };
    check(cell(slider) == cell(blankerSlider).translated(0, 1)
              && cell(button) == cell(blankerButton).translated(0, 1),
          "the row sits under NB Blank in the same columns");
    check(button->size() == blankerButton->size(), "the buttons match");
    auto* value = qobject_cast<QLabel*>(
        grid->itemAtPosition(cell(slider).y(), 3)->widget());
    check(value && value->text() == QStringLiteral("20 min"),
          "the default length shows its unit");
    check(slider->minimum() == 1 && slider->maximum() == 20
              && slider->value() == 20 && slider->isEnabled(),
          "1 to 20 minutes, 20 by default");
    check(button->isChecked() && button->text() == QStringLiteral("On"),
          "on by default");
    check(!slider->accessibleName().isEmpty() && !button->accessibleName().isEmpty()
              && !button->toolTip().isEmpty(), "both controls are named");

    QSignalSpy minutes(&menu, &SpectrumOverlayMenu::wfScrollbackMinutesChanged);
    QSignalSpy enabled(&menu, &SpectrumOverlayMenu::wfScrollbackEnabledChanged);
    slider->setSliderDown(true);
    slider->setValue(3);
    check(minutes.isEmpty(), "a drag discards nothing until release");
    check(value && value->text() == QStringLiteral("3 min"),
          "the label follows the drag");
    slider->setSliderDown(false);
    check(minutes.size() == 1 && minutes.at(0).at(0).toInt() == 3,
          "release applies the length");
    slider->setValue(8);
    check(minutes.size() == 2 && minutes.at(1).at(0).toInt() == 8,
          "a key or wheel step applies at once");

    const QString lengthDescription = slider->accessibleDescription();
    button->click();
    check(enabled.size() == 1 && !enabled.at(0).at(0).toBool()
              && button->text() == QStringLiteral("Off"), "the button turns it off");
    check(!slider->isEnabled() && slider->value() == 8,
          "off dims the slider and keeps its value");
    check(slider->accessibleDescription() != lengthDescription
              && !slider->accessibleDescription().isEmpty(),
          "the dimmed slider says why");

    menu.syncWaterfallScrollback(true, 12);
    check(enabled.size() == 1 && minutes.size() == 2,
          "sync from the widget does not echo back");
    check(slider->isEnabled() && slider->value() == 12 && button->isChecked()
              && value && value->text() == QStringLiteral("12 min"),
          "sync updates the whole row");

    // The Black Level slider sends an offset in SW and HW. What it sends has to
    // move FFT-derived rows (fallback and transmit) as well as tile rows.
    auto* black = parent.findChild<QSlider*>(
        QStringLiteral("displayBlackLevelSlider"));
    auto* blackMode = parent.findChild<QPushButton*>(
        QStringLiteral("displayAutoBlackBtn"));
    check(black && blackMode && blackMode->text() == QStringLiteral("SW"),
          "Black Level starts in SW");
    if (black) {
        QSignalSpy offsets(&menu, &SpectrumOverlayMenu::wfAutoBlackOffsetChanged);
        QSignalSpy manual(&menu, &SpectrumOverlayMenu::wfBlackLevelChanged);
        black->setValue(30);
        black->setValue(70);
        check(offsets.size() == 2 && manual.isEmpty(),
              "in SW the slider sends the offset only");
        const auto levelFor = [&offsets](int index) {
            WaterfallValue::Controls controls;
            controls.autoBlackOffset = offsets.value(index).value(0).toInt();
            return WaterfallValue::level(
                WaterfallValue::encode(-70.0f),
                WaterfallValue::codeWindow(
                    {WaterfallValue::RowKind::FftDbm, false, -130.0f, 0.0f},
                    controls));
        };
        check(levelFor(1) > levelFor(0),
              "raising the slider brightens a stored FFT-derived row");
    }
    return g_failed == 0 ? 0 : 1;
}
