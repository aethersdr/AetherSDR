#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientEq.h"
#include "core/ClientFinalLimiter.h"
#include "gui/ClientEqParamRow.h"
#include "gui/StripFinalOutputPanel.h"

#include <QAccessible>
#include <QApplication>
#include <QLineEdit>
#include <QSet>
#include <QtTest>

using namespace AetherSDR;

class AetherTxControlAccessibilityTest : public QObject {
    Q_OBJECT

private slots:
    void eqFieldsAnnounceBandAndParameter();
    void limiterCeilingUsesTheSameRangeForKeyboardAndAccessibility();
};

void AetherTxControlAccessibilityTest::eqFieldsAnnounceBandAndParameter()
{
    ClientEq eq;
    eq.setActiveBandCount(3);
    ClientEqParamRow row;
    row.setEq(&eq);

    const QList<QLineEdit*> editors = row.findChildren<QLineEdit*>();
    QCOMPARE(editors.size(), 3 * eq.activeBandCount());
    QSet<QString> names;
    for (QLineEdit* editor : editors) {
        auto* accessible = QAccessible::queryAccessibleInterface(editor);
        QVERIFY(accessible);
        names.insert(accessible->text(QAccessible::Name));
    }
    for (int band = 1; band <= eq.activeBandCount(); ++band) {
        QVERIFY(names.contains(QStringLiteral("Band %1 frequency").arg(band)));
        QVERIFY(names.contains(QStringLiteral("Band %1 gain").arg(band)));
        QVERIFY(names.contains(QStringLiteral("Band %1 Q").arg(band)));
    }
}

void AetherTxControlAccessibilityTest::limiterCeilingUsesTheSameRangeForKeyboardAndAccessibility()
{
    AudioEngine audio;
    auto* limiter = audio.clientFinalLimiterTx();
    QVERIFY(limiter);
    limiter->setCeilingDb(-6.0f);
    StripFinalOutputPanel panel(&audio);
    panel.show();
    panel.syncControlsFromEngine();

    QWidget* ceiling = nullptr;
    for (QWidget* widget : panel.findChildren<QWidget*>()) {
        if (widget->accessibleName() == QStringLiteral("Limiter ceiling")) {
            ceiling = widget;
            break;
        }
    }
    QVERIFY(ceiling);
    QVERIFY(ceiling->focusPolicy() & Qt::TabFocus);
    auto* accessible = QAccessible::queryAccessibleInterface(ceiling);
    QVERIFY(accessible);
    QCOMPARE(accessible->role(), QAccessible::Slider);
    auto* value = accessible->valueInterface();
    QVERIFY(value);
    QCOMPARE(value->minimumValue().toFloat(), -12.0f);
    QCOMPARE(value->maximumValue().toFloat(), 0.0f);
    QCOMPARE(value->minimumStepSize().toFloat(), 0.1f);
    QCOMPARE(accessible->text(QAccessible::Value), QStringLiteral("-6.0 dBFS"));

    ceiling->setFocus();
    QTest::keyClick(ceiling, Qt::Key_Right);
    QCOMPARE(limiter->ceilingDb(), -5.9f);
    QCOMPARE(value->currentValue().toFloat(), limiter->ceilingDb());
    QTest::keyClick(ceiling, Qt::Key_Down, Qt::ControlModifier);
    QCOMPARE(limiter->ceilingDb(), -6.9f);
    QTest::keyClick(ceiling, Qt::Key_Up, Qt::KeypadModifier | Qt::ControlModifier);
    QCOMPARE(limiter->ceilingDb(), -5.9f);
    QTest::keyClick(ceiling, Qt::Key_Left, Qt::KeypadModifier);
    QCOMPARE(limiter->ceilingDb(), -6.0f);
    QTest::keyClick(ceiling, Qt::Key_Home);
    QCOMPARE(limiter->ceilingDb(), -12.0f);
    QTest::keyClick(ceiling, Qt::Key_End);
    QCOMPARE(limiter->ceilingDb(), 0.0f);

    value->setCurrentValue(-4.2f);
    QCOMPARE(limiter->ceilingDb(), -4.2f);
    QCOMPARE(accessible->text(QAccessible::Value), QStringLiteral("-4.2 dBFS"));
    value->setCurrentValue(QStringLiteral("invalid"));
    QCOMPARE(limiter->ceilingDb(), -4.2f);
    value->setCurrentValue(-30.0f);
    QCOMPARE(limiter->ceilingDb(), -12.0f);
}

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("aethertx-control-accessibility"));
    if (!settings.isValid()) { return 1; }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    AetherTxControlAccessibilityTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "aethertx_control_accessibility_test.moc"
