#include "TestSettingsProfile.h"
#include "gui/HGauge.h"
#include "TestWindowActivation.h"

#include <QAccessible>
#include <QApplication>
#include <QEventLoop>
#include <QKeyEvent>
#include <QPushButton>
#include <QScopeGuard>
#include <QTimer>
#include <QVBoxLayout>

#include <iostream>

namespace {

QObject* watchedGauge = nullptr;
QStringList readings;
int failures = 0;

void recordUpdate(QAccessibleEvent* event)
{
    if (event->type() == QAccessible::ValueChanged && event->object() == watchedGauge) {
        const auto* value = static_cast<const QAccessibleValueChangeEvent*>(event);
        readings.append(value->value().toString());
    }
}

void expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void waitForEvents(int milliseconds)
{
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
}

} // namespace

int main(int argc, char** argv)
{
    const TestSettingsProfile profile(QStringLiteral("hgauge-a11y-test"));
    QApplication app(argc, argv);
    QWidget host;
    QVBoxLayout layout(&host);
    QPushButton previous(QStringLiteral("Previous control"), &host);
    AetherSDR::HGauge gauge(0.0f, 200.0f, 170.0f, QStringLiteral("PWR"),
                           QStringLiteral("watts"), {}, &host);
    gauge.setAccessibleName(QStringLiteral("Forward power"));
    gauge.setValueImmediate(142.0f);
    gauge.setReversed(true);
    layout.addWidget(&previous);
    layout.addWidget(&gauge);
    QWidget::setTabOrder(&previous, &gauge);
    host.show();
    activateForTest(host);
    previous.setFocus();
    QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
    QCoreApplication::sendEvent(&previous, &tab);
    expect(gauge.hasFocus() && gauge.focusPolicy() == Qt::TabFocus,
           "Tab reaches the meter");

    QAccessibleInterface* accessible = QAccessible::queryAccessibleInterface(&gauge);
    expect(accessible && accessible->role() == QAccessible::Indicator,
           "the gauge exposes an indicator role");
    expect(accessible && accessible->text(QAccessible::Name) == "Forward power",
           "the panel's explicit name takes precedence over the face label");
    expect(accessible && accessible->text(QAccessible::Value) == "142.0 watts",
           "the reversed gauge exposes the true value and units");
    QAccessibleValueInterface* range = accessible ? accessible->valueInterface() : nullptr;
    expect(range && accessible->state().readOnly && range->currentValue().toFloat() == 142.0f
               && range->minimumValue().toFloat() == 0.0f && range->maximumValue().toFloat() == 200.0f,
           "the value interface exposes the read-only reading and scale");
    if (range) {
        range->setCurrentValue(80.0);
        expect(gauge.value() == 142.0f, "assistive technology cannot write the meter");
    }
    if (failures != 0) {
        return 1;
    }

    AetherSDR::HGauge swr(0.0f, 5.0f, 2.0f, {}, {}, {}, &host);
    swr.setAccessibleReadout(QStringLiteral("1.00:1"));
    QAccessibleInterface* ratio = QAccessible::queryAccessibleInterface(&swr);
    expect(ratio && !ratio->valueInterface() && ratio->text(QAccessible::Value) == "1.00:1",
           "idle SWR reads one, without exposing the nonlinear scale");
    swr.setValue(1.0f);
    swr.setAccessibleReadout(QStringLiteral("1.50:1"));
    expect(ratio && ratio->text(QAccessible::Value) == "1.50:1",
           "SWR reports the measurement instead of the bar position");
    swr.setValue(3.0f);
    swr.setAccessibleReadout(QStringLiteral("8.00:1"));
    expect(ratio && ratio->text(QAccessible::Value) == "8.00:1",
           "clipping the bar does not clip the accessible reading");

    watchedGauge = &gauge;
    const bool wasActive = QAccessible::isActive();
    const auto oldHandler = QAccessible::installUpdateHandler(recordUpdate);
    const auto restoreAccessibility = qScopeGuard([&] {
        QAccessible::installUpdateHandler(oldHandler);
        QAccessible::setActive(wasActive);
        watchedGauge = nullptr;
    });
    QAccessible::setActive(true);
    if (!QAccessible::isActive()) {
        std::cerr << "SKIP: this platform has no live accessibility backend\n";
        return 77;
    }

    for (int value = 143; value <= 151; ++value) {
        gauge.setValue(static_cast<float>(value));
    }
    gauge.setValueImmediate(152.0f);
    waitForEvents(40);
    expect(readings.isEmpty(), "meter updates wait for the announcement interval");
    waitForEvents(150);
    expect(readings == QStringList{QStringLiteral("152.0 watts")},
           "a burst announces its final value once");
    readings.clear();
    gauge.setValueImmediate(152.0f);
    waitForEvents(150);
    expect(readings.isEmpty(), "an unchanged value is quiet");

    gauge.setValue(160.0f);
    previous.setFocus();
    gauge.setValueImmediate(180.0f);
    waitForEvents(150);
    expect(readings.isEmpty(), "focus loss cancels a pending update and further readings stay quiet");
    gauge.setFocus();
    gauge.setValue(152.0f);
    waitForEvents(150);
    expect(readings == QStringList{QStringLiteral("152.0 watts")},
           "a reading that returns to its previous value is announced after focus returns");

    readings.clear();
    gauge.setUnit(QStringLiteral("degrees Fahrenheit"));
    gauge.setValueImmediate(158.0f);
    waitForEvents(150);
    expect(readings == QStringList{QStringLiteral("158.0 degrees Fahrenheit")},
           "a scale and unit change announces the new value and unit together");

    gauge.setEnabled(false);
    expect(accessible->text(QAccessible::Value) == "Unavailable",
           "disabled meters expose their unavailable state");
    return failures == 0 ? 0 : 1;
}
