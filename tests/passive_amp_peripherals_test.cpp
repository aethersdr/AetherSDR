// The passive amplifier row on Radio Setup → Peripherals: Add lists it and
// marks the model present, its page is the amplifier form with no connection
// controls, and the list line says how it is wired. A bare RadioModel, never
// connected; no sockets, no radio, no RF.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/PeripheralSettings.h"
#include "gui/PassiveAmpSettingsWidget.h"
#include "gui/RadioSetupDialog.h"
#include "models/PassiveAmpModel.h"
#include "models/RadioModel.h"

#include <QAction>
#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest>

using namespace AetherSDR;

namespace {

QListWidgetItem* rowFor(QListWidget* list, const QString& id)
{
    for (int i = 0; list && i < list->count(); ++i) {
        if (list->item(i)->data(Qt::UserRole).toString() == id) {
            return list->item(i);
        }
    }
    return nullptr;
}

}  // namespace

class PassiveAmpPeripheralsTest : public QObject {
    Q_OBJECT

private slots:
    void addListsTheAmplifier()
    {
        AppSettings::instance().load();
        PeripheralSettings::setVisibleDeviceIds({});
        PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
        RadioModel radio;
        PassiveAmpModel amp;
        amp.loadFromSettings();
        QVERIFY(!amp.present());
        RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                nullptr, nullptr, nullptr, nullptr, &amp);
        dialog.show();
        dialog.selectTab(QStringLiteral("Peripherals"));

        QAction* add = nullptr;
        for (QAction* action : dialog.findChildren<QAction*>()) {
            if (action->data().toString() == QLatin1String(PassiveAmpModel::kPeripheralId)) {
                add = action;
            }
        }
        QVERIFY(add);
        QCOMPARE(add->text(), QStringLiteral("Passive amplifier (no data link)"));
        add->trigger();
        QVERIFY(amp.present());
        QVERIFY(PeripheralSettings::visibleDeviceIds()->contains(
            QLatin1String(PassiveAmpModel::kPeripheralId)));

        auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
        QListWidgetItem* row = rowFor(list, QLatin1String(PassiveAmpModel::kPeripheralId));
        QVERIFY(row);
        QCOMPARE(list->currentItem(), row);
    }

    void savedSettingsAloneListNoRow()
    {
        AppSettings::instance().load();
        PeripheralSettings::setVisibleDeviceIds({});
        PassiveAmpConfig saved;
        saved.name = QStringLiteral("Imported");
        QVERIFY(PeripheralSettings::setDeviceObject(QLatin1String(PassiveAmpModel::kSettingsGroup),
                                                    saved.toJson()));
        RadioModel radio;
        PassiveAmpModel amp;
        amp.loadFromSettings();
        QVERIFY(!amp.present());
        RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                nullptr, nullptr, nullptr, nullptr, &amp);
        dialog.show();
        dialog.selectTab(QStringLiteral("Peripherals"));
        auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
        QVERIFY(list);
        // The dialog and the model agree: no row, not present, and Add offers it.
        QVERIFY(!rowFor(list, QLatin1String(PassiveAmpModel::kPeripheralId)));
        QAction* add = nullptr;
        for (QAction* action : dialog.findChildren<QAction*>()) {
            if (action->data().toString() == QLatin1String(PassiveAmpModel::kPeripheralId)) {
                add = action;
            }
        }
        QVERIFY(add && add->isEnabled());
        QVERIFY(!add->text().contains(QStringLiteral("already added")));
        add->trigger();
        QVERIFY(amp.present());
        QCOMPARE(amp.config().name, QStringLiteral("Imported"));
        PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
    }

    void pageIsTheFormWithoutConnectionControls()
    {
        AppSettings::instance().load();
        PeripheralSettings::setVisibleDeviceIds({QLatin1String(PassiveAmpModel::kPeripheralId)});
        RadioModel radio;
        PassiveAmpModel amp;
        amp.loadFromSettings();
        QVERIFY(amp.present());
        RadioSetupDialog dialog(&radio, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                nullptr, nullptr, nullptr, nullptr, &amp);
        dialog.show();
        dialog.selectTab(QStringLiteral("Peripherals"));
        auto* list = dialog.findChild<QListWidget*>(QStringLiteral("peripheralDeviceList"));
        QListWidgetItem* row = rowFor(list, QLatin1String(PassiveAmpModel::kPeripheralId));
        QVERIFY(row);
        list->setCurrentItem(row);

        auto* page = dialog.findChild<QWidget*>(QStringLiteral("peripheralDetail_passiveamp"));
        QVERIFY(page);
        auto* stack = dialog.findChild<QStackedWidget*>(QStringLiteral("peripheralDetailStack"));
        QCOMPARE(stack->currentWidget(), page);
        QVERIFY(page->findChild<PassiveAmpSettingsWidget*>());
        QVERIFY(!page->findChild<QPushButton*>(QStringLiteral("peripheralConnect_passiveamp")));
        auto* status = page->findChild<QLabel*>(QStringLiteral("peripheralStatus_passiveamp"));
        QVERIFY(status && status->text().startsWith(QStringLiteral("No data link")));

        QVERIFY(row->text().contains(QStringLiteral("In line")));
        QVERIFY(row->text().contains(QStringLiteral("No data link")));
        amp.setInLine(false);
        QVERIFY(row->text().contains(QStringLiteral("Bypassed")));
        QVERIFY(row->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("Bypassed")));
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("passive-amp-peripherals"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    PassiveAmpPeripheralsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "passive_amp_peripherals_test.moc"
