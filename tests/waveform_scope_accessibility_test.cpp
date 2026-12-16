#include "TestSettingsProfile.h"
#include "gui/WaveformWidget.h"

#include <QAccessible>
#include <QApplication>
#include <QLocale>
#include <QtTest>
#include <array>

using AetherSDR::WaveformWidget;

class WaveformScopeAccessibilityTest final : public QObject {
    Q_OBJECT

private slots:
    void readsTheDisplayedScope()
    {
        WaveformWidget scope;
        scope.show();
        QAccessibleInterface* interface = QAccessible::queryAccessibleInterface(&scope);
        QVERIFY(interface);
        QCOMPARE(interface->role(), QAccessible::Graphic);
        QCOMPARE(interface->text(QAccessible::Name), QStringLiteral("WAVE waveform scope"));
        const auto value = [interface] { return interface->text(QAccessible::Value); };
        QCOMPARE(value(), QStringLiteral("Receive audio. Scope view. No audio."));

        const auto append = [&scope](const std::array<float, 2>& samples, bool tx) {
            const QByteArray pcm(reinterpret_cast<const char*>(samples.data()), sizeof(samples));
            scope.appendScopeSamples(pcm, 24'000, tx);
        };
        append({0.5f, -0.5f}, false);
        QCOMPARE(value(), QStringLiteral("Receive audio. Scope view. RMS -6.0 dBFS. "
                                        "Peak -6.0 dBFS. Clipped samples 0."));

        scope.setViewMode(WaveformWidget::ViewMode::VerticalBars);
        append({1.0f, -1.0f}, true);
        scope.setTransmitting(true);
        QCOMPARE(value(), QStringLiteral("Transmit audio. Bands view. RMS 0.0 dBFS. "
                                        "Peak 0.0 dBFS. Clipped samples 2."));
#ifdef Q_OS_LINUX
        QVERIFY(interface->text(QAccessible::Description).startsWith(value()));
#endif

        QTest::mouseClick(&scope, Qt::LeftButton);
        QTRY_VERIFY(scope.isPausedByUser());
        scope.setTransmitting(false);
        QCOMPARE(value(), QStringLiteral("Transmit audio. Bands view. Paused. RMS 0.0 dBFS. "
                                        "Peak 0.0 dBFS. Clipped samples 2."));

        QTest::mouseClick(&scope, Qt::LeftButton);
        QTRY_VERIFY(!scope.isPausedByUser());
        append({0.5f, -0.5f}, false);
        QTRY_COMPARE(value(), QStringLiteral("Receive audio. Bands view. No audio."));
    }

    void stripUsesTheSameAccessibleInterface()
    {
        WaveformWidget scope(WaveformWidget::Profile::Strip);
        QAccessibleInterface* interface = QAccessible::queryAccessibleInterface(&scope);
        QVERIFY(interface);
        QCOMPARE(interface->text(QAccessible::Name), QStringLiteral("Strip waveform scope"));
        QCOMPARE(interface->text(QAccessible::Value), QStringLiteral("Receive audio. Scope view. No audio."));
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-waveform-scope-accessibility-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    QLocale::setDefault(QLocale::c());
    WaveformScopeAccessibilityTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "waveform_scope_accessibility_test.moc"
