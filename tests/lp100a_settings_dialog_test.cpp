// The LP-100A settings window against an in-memory meter that, like the real
// one, only knows "next" and never answers a command. Binds no port or socket.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/LpMeterConnection.h"
#include "gui/LpMeterApplet.h"
#include "gui/LpMeterSettingsDialog.h"

#include <QAbstractButton>
#include <QApplication>
#include <QIODevice>
#include <QLabel>
#include <QSpinBox>

#include <cstdio>

namespace {

int g_failed = 0;

void check(const char* what, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    g_failed += ok ? 0 : 1;
}

class Meter final : public QIODevice {
public:
    Meter() { open(QIODevice::WriteOnly | QIODevice::Unbuffered); }
    int alarm{2};
    int power{1};
    int screens{0};
    bool deaf{false};
    QByteArray watts{"0000.00"};

    QByteArray reading() const
    {
        return ";" + watts + ",046.3,088.5," + QByteArray::number(alarm) + ",NF0T  ,2,"
            + QByteArray::number(power) + ",-2.3,1.00";
    }

protected:
    qint64 readData(char*, qint64) override { return 0; }
    qint64 writeData(const char* data, qint64 size) override
    {
        if (!deaf) {
            alarm = *data == 'A' ? (alarm + 1) % 6 : alarm;
            power = *data == 'F' ? (power + 1) % 3 : power;
            screens += *data == 'M' ? 1 : 0;
        }
        return size;
    }
};

} // namespace

namespace AetherSDR {

class LpMeterSettingsDialogTest {
public:
    static void run()
    {
        Meter meter;
        LpMeterConnection link;
        LpMeterApplet applet;
        LpMeterSettingsDialog dialog(&link, &applet, nullptr);
        const auto button = [&dialog](const char* id, int value) {
            return dialog.findChild<QAbstractButton*>(QString::fromLatin1(id) + QString::number(value));
        };
        const auto status = [&dialog] {
            return dialog.findChild<QLabel*>(QStringLiteral("lpMeterSettingsStatus"))->text();
        };
        auto* next = dialog.findChild<QAbstractButton*>(QStringLiteral("lpMeterNextScreen"));
        check("without the meter nothing is marked or can be pressed",
              !button("lpMeterPower", 1)->isChecked() && !button("lpMeterPower", 1)->isEnabled()
                  && !button("lpMeterAlarm", 0)->isEnabled() && !next->isEnabled() && !status().isEmpty());

        link.m_device = &meter;
        link.onTransportUp();
        link.m_pollTimer.stop();
        const auto turns = [&](int count) {
            for (int i = 0; i < count; ++i) {
                link.pollTick();
                link.m_parser.feed(meter.reading());
            }
        };
        turns(1);
        check("it shows what the meter reports",
              button("lpMeterPower", 1)->isChecked() && button("lpMeterAlarm", 2)->isChecked() && status().isEmpty());

        button("lpMeterPower", 0)->click();
        check("the mark waits for the meter", button("lpMeterPower", 1)->isChecked() && meter.power == 1);
        turns(6);
        check("and follows it", button("lpMeterPower", 0)->isChecked() && meter.power == 0 && status().isEmpty());
        button("lpMeterAlarm", 1)->click();
        turns(12);
        check("the alarm goes the long way round", button("lpMeterAlarm", 1)->isChecked() && meter.alarm == 1);
        next->click();
        turns(2);
        check("the next screen is one step", meter.screens == 1 && meter.alarm == 1 && meter.power == 0);

        meter.watts = "0100.00";
        turns(1);
        check("the alarm is dimmed while there is power, the power reading is not",
              !button("lpMeterAlarm", 0)->isEnabled() && button("lpMeterPower", 0)->isEnabled() && !status().isEmpty());
        meter.watts = "0000.00";
        meter.deaf = true;
        turns(1);
        button("lpMeterPower", 2)->click();
        for (int i = 0; i < 16; ++i) {
            turns(1);
            link.m_powerSteps.atMs -= 2000;
        }
        check("a meter that doesn't follow is reported",
              button("lpMeterPower", 0)->isChecked() && button("lpMeterPower", 0)->isEnabled()
                  && status().contains(QLatin1String("didn't change")));

        int edited = -2;
        LpMeter::RangeCeilings kept;
        QObject::connect(&applet, &LpMeterApplet::ceilingsChanged, &dialog,
                         [&](const LpMeter::RangeCeilings& c, int range) { kept = c; edited = range; });
        dialog.findChild<QSpinBox*>(QStringLiteral("lpMeterScale1"))->setValue(400);
        check("a full scale is handed on", edited == 1 && kept.midW == 400.0 && kept.highW == 1500.0);
        dialog.findChild<QAbstractButton*>(QStringLiteral("lpMeterScaleReset"))->click();
        check("and reset", edited == -1 && kept.midW == 150.0
                  && dialog.findChild<QSpinBox*>(QStringLiteral("lpMeterScale1"))->value() == 150);

        dialog.show();
        dialog.resize(600, 420);
        QCoreApplication::processEvents();
        dialog.hide();
        check("the window's size is kept in the applet's settings object",
              AppSettings::instance().value(QStringLiteral("LpMeterApplet")).toString()
                  .contains(QLatin1String("\"SettingsWindow\":\"")));

        if (const QString shots = qEnvironmentVariable("AETHER_TEST_SHOTS"); !shots.isEmpty()) {
            meter.deaf = false;
            button("lpMeterPower", 2)->click();
            turns(12);
            dialog.show();
            QCoreApplication::processEvents();
            dialog.grab().save(shots + QStringLiteral("/lp100a-settings.png"));
            dialog.resize(dialog.minimumSizeHint().expandedTo(dialog.minimumSize()));
            QCoreApplication::processEvents();
            dialog.grab().save(shots + QStringLiteral("/lp100a-settings-small.png"));
            dialog.hide();
        }
        link.onTransportDown();
        check("a lost link clears the marks", !button("lpMeterPower", 2)->isChecked() && !next->isEnabled());
        link.m_device = nullptr;
    }
};

} // namespace AetherSDR

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("lp100a_settings_dialog_test"));
    if (!settings.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AetherSDR::AppSettings::instance().load();
    AetherSDR::LpMeterSettingsDialogTest::run();
    return g_failed == 0 ? 0 : 1;
}
