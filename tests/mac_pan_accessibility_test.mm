#include "TestSettingsProfile.h"
#include "gui/CenterMarkSlider.h"

#include <QAccessible>
#include <QApplication>
#include <QGuiApplication>
#import <AppKit/AppKit.h>

#include <cstdio>

@interface NSObject (AetherQtAccessibilityElement)
+ (id)elementWithId:(QAccessible::Id)anId;
- (void)accessibilityPerformAction:(NSString*)action;
@end

namespace {

int failures = 0;

void check(bool ok, const char* message)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", message);
    if (!ok) {
        ++failures;
    }
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("mac-pan-accessibility-test"));
    QApplication app(argc, argv);
    if (QGuiApplication::platformName() != QStringLiteral("cocoa")) {
        std::puts("SKIP: native accessibility checks require QT_QPA_PLATFORM=cocoa");
        return 77;
    }

    @autoreleasepool {
        CenterMarkSlider pan(50, Qt::Horizontal);
        pan.setRange(0, 100);
        pan.setValue(29);

        Class elementClass = NSClassFromString(@"QMacAccessibilityElement");
        QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(&pan);
        id element = elementClass && iface
            ? [elementClass elementWithId:QAccessible::uniqueId(iface)] : nil;
        check(element != nil, "Qt exposes the pan as a native accessibility element");
        if (!element) {
            return 1;
        }

        const auto value = [element] {
            const QString text = QString::fromNSString([[element accessibilityValue] description]);
            std::printf("AXValue=%s\n", qPrintable(text));
            return text;
        };
        check([[element accessibilityRole] isEqualToString:NSAccessibilitySliderRole],
              "the pan is a native slider");
        check(value() == QStringLiteral("L21"), "the native value left of centre reads L21");
        pan.setValue(50);
        check(value() == QStringLiteral("C"), "the native value at centre reads C");
        pan.setValue(80);
        check(value() == QStringLiteral("R30"), "the native value right of centre reads R30");

        [element accessibilityPerformAction:NSAccessibilityIncrementAction];
        check(pan.value() == 81, "the native increment action steps the pan up by one");
        [element accessibilityPerformAction:NSAccessibilityDecrementAction];
        [element accessibilityPerformAction:NSAccessibilityDecrementAction];
        check(pan.value() == 79, "the native decrement action steps the pan down by one");
        check(value() == QStringLiteral("R29"), "the native value follows the step");
    }

    std::printf("Native pan accessibility checks: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
