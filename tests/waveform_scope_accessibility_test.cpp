#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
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

    void factoryColorIsNotAChoiceOnGlass()
    {
        // "Reset display defaults" saves the factory cyan. AetherTX's glass then
        // still shows its own color, and a color the operator picked wins.
        QVERIFY(AetherSDR::ThemeManager::instance().setActiveTheme(QStringLiteral("AetherSDR 2027")));
        const auto shows = [](const char* container, const QString& saved, const QColor& color) {
            AetherSDR::AppSettings::instance().setValue("DisplayFftFillColor", saved);
            QWidget window;
            if (container) {
                AetherSDR::theme::setContainer(&window, QString::fromLatin1(container));
            }
            WaveformWidget scope(WaveformWidget::Profile::Strip, &window);
            window.resize(400, 120);
            scope.setGeometry(window.rect());
            window.show();
            std::array<float, 4800> samples;
            for (std::size_t i = 0; i < samples.size(); ++i) {
                samples[i] = (i / 100) % 2 ? 0.7f : -0.7f;
            }
            scope.appendScopeSamples(QByteArray(reinterpret_cast<const char*>(samples.data()), sizeof(samples)),
                                     24'000, false);
            const QImage image = scope.grab().toImage();
            int hits = 0;
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    const QColor c = image.pixelColor(x, y);
                    hits += std::abs(c.red() - color.red()) < 30 && std::abs(c.green() - color.green()) < 30
                        && std::abs(c.blue() - color.blue()) < 30;
                }
            }
            return hits > 0;
        };
        const QString factory = QStringLiteral("#00e5ff");
        const QString picked = QStringLiteral("#ff8000");
        QVERIFY(shows(nullptr, factory, QColor(factory)));
        QVERIFY(!shows("canon/aetherTx", factory, QColor(factory)));
        QVERIFY(shows("canon/aetherTx", factory, QColor(QStringLiteral("#2b88ff"))));
        QVERIFY(shows("canon/aetherTx", picked, QColor(picked)));
        AetherSDR::AppSettings::instance().remove("DisplayFftFillColor");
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
