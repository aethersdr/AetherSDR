#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "gui/VfoDisplayDefaults.h"
#include "gui/VfoWidget.h"
#include "models/SliceModel.h"

#include <QApplication>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest>

using namespace AetherSDR;
using Size = VfoDisplayDefaults::FrequencySize;

namespace {

const QString kGlass = QStringLiteral("AetherSDR 2027");
const QString kFlat = QStringLiteral("AetherSDR 2026");

QPushButton* button(const QWidget* flag, const QString& accessibleName)
{
    for (QPushButton* candidate : flag->findChildren<QPushButton*>()) {
        if (candidate->accessibleName() == accessibleName) {
            return candidate;
        }
    }
    return nullptr;
}

} // namespace

class VfoFlagGlassTest : public QObject
{
    Q_OBJECT
private slots:
    void init()
    {
        AppSettings::instance().remove(QStringLiteral("VfoDisplayDefaults"));
        QVERIFY(ThemeManager::instance().setActiveTheme(kGlass));
    }

    void frequencyStartsLargerOnlyOnGlass()
    {
        QCOMPARE(VfoWidget::defaultFrequencySize(), Size::Medium);
        QVERIFY(ThemeManager::instance().setActiveTheme(kFlat));
        QCOMPARE(VfoWidget::defaultFrequencySize(), Size::Small);

        QVERIFY(ThemeManager::instance().setActiveTheme(kGlass));
        for (const Size chosen : {Size::Small, Size::Medium, Size::Large}) {
            VfoDisplayDefaults::setFrequencySize(chosen);
            QCOMPARE(VfoWidget::defaultFrequencySize(), chosen);
        }
    }

    // The main window's sheet paints an opaque ground on every plain widget.
    void windowSheetDoesNotCoverTheWell()
    {
        QWidget pan;
        pan.resize(1200, 600);
        pan.setStyleSheet(QStringLiteral("QWidget { background-color: #ff00ff; }"));
        SliceModel slice(0);
        auto* flag = new VfoWidget(&pan);
        flag->setSlice(&slice);
        flag->show();
        pan.show();
        const auto* stack = qobject_cast<QStackedWidget*>(flag->freqLabel()->parentWidget());
        QVERIFY(stack);
        const QImage shot = flag->grab().toImage();
        const QColor ground = shot.pixelColor(
            (QPointF(stack->mapTo(flag, QPoint(2, stack->height() / 2)))
             * shot.devicePixelRatio()).toPoint());
        QVERIFY2(ground.red() < 64 && ground.blue() < 96, qPrintable(ground.name()));
    }

    void switchingThemesRestoresTheFlatControls()
    {
        QVERIFY(ThemeManager::instance().setActiveTheme(kFlat));
        QWidget pan;
        pan.resize(1200, 600);
        SliceModel slice(0);
        auto* flag = new VfoWidget(&pan);
        flag->setSlice(&slice);
        QPushButton* squelch = button(flag, QStringLiteral("Squelch"));
        QVERIFY(squelch);
        const QString flat = squelch->styleSheet();
        const int width = flag->width();

        QVERIFY(ThemeManager::instance().setActiveTheme(kGlass));
        QVERIFY(squelch->styleSheet() != flat);
        QVERIFY(ThemeManager::instance().setActiveTheme(kFlat));
        QCOMPARE(squelch->styleSheet(), flat);
        QCOMPARE(flag->width(), width);
    }

    // A receive-only radio's transmit antenna must never light up as if live.
    void unavailableAntennaStaysDimmedAcrossThemes()
    {
        QWidget pan;
        SliceModel slice(0);
        auto* flag = new VfoWidget(&pan);
        flag->setSlice(&slice);
        QPushButton* antenna = button(flag, QStringLiteral("TX antenna"));
        QVERIFY(antenna);
        ThemeManager& theme = ThemeManager::instance();
        const QString token = QStringLiteral("color.control.unavailable");
        theme.setWidgetForegroundToken(antenna, token);
        for (const QString& name : {kFlat, kGlass, kFlat}) {
            QVERIFY(theme.setActiveTheme(name));
            antenna->ensurePolished();
            QCOMPARE(antenna->palette().color(QPalette::ButtonText).rgb(),
                     theme.color(antenna, token).rgb());
        }
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("vfo-flag-glass-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    VfoFlagGlassTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "vfo_flag_glass_test.moc"
