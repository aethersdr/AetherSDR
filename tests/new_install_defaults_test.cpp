#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "gui/CrossNeedleMeterApplet.h"
#include "gui/CrossNeedleMeterSettings.h"
#include "gui/CrossNeedleMeterWidget.h"
#include "gui/DisplaySettings.h"
#include "gui/NewInstallDefaults.h"
#include "gui/VuMeterSettings.h"

#include <QApplication>
#include <QImage>
#include <QtTest>

using namespace AetherSDR;
namespace Pwr = CrossNeedleMeterSettingsCodec;
using Face = CrossNeedleMeterWidget::FaceTheme;

class NewInstallDefaultsTest : public QObject
{
    Q_OBJECT

    static bool multiScale()
    {
        return VuMeterSettingsCodec::decode(AppSettings::instance()
            .value(VuMeterSettingsCodec::kSettingsKey, QString()).toString().toUtf8()).multiScale;
    }
    static Face face(const CrossNeedleMeterApplet& applet)
    {
        return applet.findChild<CrossNeedleMeterWidget*>()->faceTheme();
    }

private slots:
    // Runs first: the store is made by this load().
    void newInstallStartsWithTheNewMeters()
    {
        AppSettings::instance().load();
        QVERIFY(AppSettings::instance().createdNewStore());
        NewInstallDefaults::apply();
        QVERIFY(DisplaySettings::smartMtr());
        QVERIFY(multiScale());
    }

    // An upgraded store that never saved a meter choice keeps the meters it had.
    void upgradeKeepsItsMeters()
    {
        AppSettings& settings = AppSettings::instance();
        settings.remove(QStringLiteral("Display"));
        settings.remove(VuMeterSettingsCodec::kSettingsKey);
        settings.save();
        settings.load();
        QVERIFY(!settings.createdNewStore());
        NewInstallDefaults::apply();
        QVERIFY(!DisplaySettings::smartMtr());
        QVERIFY(!settings.contains(VuMeterSettingsCodec::kSettingsKey));
    }

    void unpickedPwrFaceFollowsTheTheme()
    {
        ThemeManager& theme = ThemeManager::instance();
        AppSettings::instance().remove(Pwr::kSettingsKey);
        QVERIFY(theme.setActiveTheme(QStringLiteral("AetherSDR 2026")));
        CrossNeedleMeterApplet applet;
        QCOMPARE(face(applet), Face::DarkRoomUplight);
        QVERIFY(theme.setActiveTheme(QStringLiteral("AetherSDR 2027")));
        QCOMPARE(face(applet), Face::CanonLight);
        QVERIFY(theme.setActiveTheme(QStringLiteral("AetherSDR 2026")));
        QCOMPARE(face(applet), Face::DarkRoomUplight);
    }

    void pickedPwrFaceStays()
    {
        ThemeManager& theme = ThemeManager::instance();
        const std::pair<QString, Face> picks[] = {
            {Pwr::kClassicTheme, Face::ClassicWarm},
            {Pwr::kUplightTheme, Face::DarkRoomUplight},
            {Pwr::kDarkTheme, Face::GraphiteDark},
            {Pwr::kCanonLightTheme, Face::CanonLight},
        };
        for (const auto& [id, expected] : picks) {
            Pwr::Snapshot saved;
            saved.faceTheme = id;
            AppSettings::instance().setValue(Pwr::kSettingsKey, Pwr::encode(saved));
            CrossNeedleMeterApplet applet;
            for (const char* name : {"AetherSDR 2026", "AetherSDR 2027"}) {
                QVERIFY(theme.setActiveTheme(QString::fromLatin1(name)));
                QCOMPARE(face(applet), expected);
            }
        }
    }

    void silkWaveIsBundled()
    {
        QVERIFY(!QImage(QStringLiteral(":/bg-silk-wave.jpg")).isNull());
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("new-install-defaults-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    NewInstallDefaultsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "new_install_defaults_test.moc"
