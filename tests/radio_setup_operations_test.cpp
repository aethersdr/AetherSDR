#include "FlexStatusTestSupport.h"
#include "FlexRadioStatusTestSupport.h"
#include "TestSettingsProfile.h"
#include "RadioSetupControlFixture.h"
#include "TestWindowActivation.h"
#include "core/AppSettings.h"
#include "gui/RadioSetupDialog.h"
#include "gui/TxBandDialog.h"

#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QPointer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSlider>
#include <QTabWidget>
#include <QtTest>

using namespace AetherSDR;
namespace {
QLineEdit* editNextTo(QWidget& root, const QString& caption)
{
    for (QGridLayout* grid : root.findChildren<QGridLayout*>()) {
        for (int index = 0; index < grid->count(); ++index) {
            QLabel* label = qobject_cast<QLabel*>(grid->itemAt(index)->widget());
            if (!label || label->text() != caption) { continue; }
            int row, column, rows, columns;
            grid->getItemPosition(index, &row, &column, &rows, &columns);
            QLayoutItem* item = grid->itemAtPosition(row, column + 1);
            return item ? qobject_cast<QLineEdit*>(item->widget()) : nullptr;
        }
    }
    return nullptr;
}
QPushButton* buttonNamed(QWidget& root, const QString& text)
{
    for (QPushButton* button : root.findChildren<QPushButton*>()) {
        if (button->text() == text) { return button; }
    }
    return nullptr;
}
QGroupBox* groupNamed(QWidget& root, const QString& title)
{
    for (QGroupBox* group : root.findChildren<QGroupBox*>()) {
        if (group->title() == title) { return group; }
    }
    return nullptr;
}
}

class RadioSetupOperationsTest : public QObject {
    Q_OBJECT
private slots:
    void setupObservationsRefreshWithoutSendingAndRetireEditors()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        RadioSetupControlTestAccess::transverter(radio, 2);
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Filters"));
        QSlider* level = dialog.findChild<QSlider*>(QStringLiteral("filterSharpnessVoiceLevel"));
        QPushButton* automatic = dialog.findChild<QPushButton*>(QStringLiteral("filterSharpnessVoiceAuto"));
        QVERIFY(level && automatic);
        backend->commands.clear();
        FlexSetupStatusTestPeer::deliver(radio, "radio filter_sharpness VOICE", {{"level", "3"}, {"auto_level", "1"}});
        QCOMPARE(level->value(), 3);
        QVERIFY(automatic->isChecked());
        QVERIFY(!level->isEnabled());
        QVERIFY(backend->commands.isEmpty());
        dialog.selectTab(QStringLiteral("Transverters"));
        QWidget* oldPage = nullptr;
        for (QWidget* widget : dialog.findChildren<QWidget*>()) {
            if (widget->property("transverterId").isValid() && widget->property("transverterId").toInt() == 2) {
                oldPage = widget;
                break;
            }
        }
        QVERIFY(oldPage);
        QLineEdit* oldName = editNextTo(*oldPage, QStringLiteral("Name:"));
        QVERIFY(oldName);
        FlexSetupStatusTestPeer::deliver(radio, "xvtr 2", {{"in_use", "0"}});
        FlexSetupStatusTestPeer::deliver(radio, "xvtr 2", {{"name", "replacement"}});
        oldName->setText(QStringLiteral("stale edit"));
        emit oldName->editingFinished();
        QVERIFY(backend->commands.isEmpty());
        dialog.selectTab(QStringLiteral("Radio"));
        FlexSetupStatusTestPeer::deliver(radio, "license", {{"radio_id", "abc"}, {"highest_major_version", "4"}});
        QLabel* license = dialog.findChild<QLabel*>(QStringLiteral("licenseRadioIdValue"));
        QVERIFY(license);
        QCOMPARE(license->text(), QStringLiteral("ABC"));
        FlexSetupStatusTestPeer::reset(radio);
        QCOMPARE(license->text(), QString::fromUtf8("—"));
        QVERIFY(backend->commands.isEmpty());
    }

    void invalidCallsignEditPreservesSavedIdentity()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        radio.setStationCallsign(QStringLiteral("N0CALL"));
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Radio"));
        QLineEdit* callsign = nullptr;
        for (QLineEdit* edit : dialog.findChildren<QLineEdit*>()) {
            if (edit->accessibleName() == QStringLiteral("Station callsign")) {
                callsign = edit;
                break;
            }
        }
        QVERIFY(callsign);
        QSignalSpy dropped(&radio, &RadioModel::commandDropped);
        for (const QString& input : {QStringLiteral("#"), QStringLiteral("@_!"),
                                    QString::fromUtf8("雪"), QStringLiteral(" ")}) {
            backend->commands.clear();
            callsign->setText(input);
            emit callsign->editingFinished();
            QCOMPARE(callsign->text(), QStringLiteral("N0CALL"));
            QVERIFY(backend->commands.isEmpty());
            QString persisted;
            QVERIFY(AppSettings::instance().readAppRowFromDisk(QStringLiteral("StationCallsign"), persisted));
            QCOMPARE(persisted, QStringLiteral("N0CALL"));
        }
        QVERIFY(dropped.isEmpty());
        callsign->setText(QStringLiteral("ki4ttz/p"));
        emit callsign->editingFinished();
        QCOMPARE(backend->commands, QStringList{QStringLiteral("radio callsign KI4TTZ/P")});
        QCOMPARE(callsign->text(), QStringLiteral("KI4TTZ/P"));
        QString persisted;
        QVERIFY(AppSettings::instance().readAppRowFromDisk(QStringLiteral("StationCallsign"), persisted));
        QCOMPARE(persisted, QStringLiteral("KI4TTZ/P"));
    }

    void calibrationSeparatesAcceptanceFromCompletion()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Receive"));
        QGroupBox* group = groupNamed(dialog, QStringLiteral("Frequency Offset"));
        QVERIFY(group);
        QLineEdit* frequency = editNextTo(*group, QStringLiteral("Cal Frequency (MHz):"));
        QPushButton* start = buttonNamed(*group, QStringLiteral("Start"));
        QVERIFY(frequency && start);
        frequency->setText(QStringLiteral("10.000000"));
        start->click();
        QCOMPARE(backend->commands, QStringList{"radio set cal_freq=10.000000"});
        backend->acceptCalibrationPrelude();
        QCOMPARE(backend->commands, QStringList({"radio set cal_freq=10.000000",
                                                "radio set freq_error_ppb=0", "radio pll_start"}));
        QVERIFY(!start->isEnabled());
        backend->replyLast({RadioSetupReply::Kind::Accepted});
        QVERIFY(!start->isEnabled());
        emit radio.frequencyCalibrationReported(true, QString());
        QVERIFY(!start->isEnabled());
        emit radio.frequencyCalibrationReported(false, QString());
        emit radio.frequencyCalibrationReported(true, QStringLiteral("-23"));
        QVERIFY(start->isEnabled());
        bool completed = false;
        for (QLabel* label : group->findChildren<QLabel*>()) {
            completed |= label->text() == QStringLiteral("Complete (-23 ppb)");
        }
        QVERIFY(completed);
        backend->commands.clear();
        frequency->setText(QStringLiteral("not-a-frequency"));
        start->click();
        QVERIFY(backend->commands.isEmpty());
        QVERIFY(start->isEnabled());
    }

    // Start passes focus to the offset field. The calibration result must still
    // show there, and leaving the field must not send the old offset back.
    void calibrationResultIsNotOverwrittenByTheOldOffset()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        const auto reportOffset = [&radio](const QString& ppb) {
            FlexSetupStatusTestPeer::deliver(radio, "radio", {{"freq_error_ppb", ppb}});
        };
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Receive"));
        dialog.show();
        activateForTest(dialog);
        QGroupBox* group = groupNamed(dialog, QStringLiteral("Frequency Offset"));
        QVERIFY(group);
        QLineEdit* frequency = editNextTo(*group, QStringLiteral("Cal Frequency (MHz):"));
        QLineEdit* offset = nullptr;
        for (QLineEdit* edit : group->findChildren<QLineEdit*>()) {
            if (edit->accessibleName() == QStringLiteral("Frequency offset in ppb")) { offset = edit; }
        }
        QVERIFY(frequency && offset);
        // Arrives with the dialog open: Qt emits editingFinished on focus loss
        // only when the text has changed, and this change is what armed it.
        reportOffset(QStringLiteral("-2010"));
        QCOMPARE(offset->text(), QStringLiteral("-2010"));

        offset->setFocus();
        QVERIFY(offset->hasFocus());
        reportOffset(QStringLiteral("0"));
        reportOffset(QStringLiteral("-3170"));
        frequency->setFocus();
        QCOMPARE(backend->commands, QStringList());
        QCOMPARE(offset->text(), QStringLiteral("-3170"));

        // Assistive technology sets the text without typing it; that is an edit.
        offset->setFocus();
        QAccessibleInterface* accessible = QAccessible::queryAccessibleInterface(offset);
        QVERIFY(accessible);
        accessible->setText(QAccessible::Value, QStringLiteral("63"));
        frequency->setFocus();
        QCOMPARE(backend->commands, QStringList{"radio set freq_error_ppb=63"});
    }

    void calibrationFailureDisconnectAndDialogClose()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        auto dialog = std::make_unique<RadioSetupDialog>(&radio);
        dialog->selectTab(QStringLiteral("Receive"));
        QGroupBox* group = groupNamed(*dialog, QStringLiteral("Frequency Offset"));
        QVERIFY(group);
        QLineEdit* frequency = editNextTo(*group, QStringLiteral("Cal Frequency (MHz):"));
        QPushButton* start = buttonNamed(*group, QStringLiteral("Start"));
        QVERIFY(frequency && start);
        frequency->setText(QStringLiteral("10"));
        start->click();
        backend->replyLast({RadioSetupReply::Kind::Failed, 9, QStringLiteral("rejected")});
        QVERIFY(start->isEnabled());
        QCOMPARE(backend->commands.size(), 1);
        backend->commands.clear();
        start->click();
        backend->replyLast({RadioSetupReply::Kind::Accepted});
        backend->replyLast({RadioSetupReply::Kind::Failed, 10, QStringLiteral("reset rejected")});
        QCOMPARE(backend->commands.size(), 2);
        QVERIFY(start->isEnabled());
        start->click();
        backend->acceptCalibrationPrelude();
        backend->replyLast({RadioSetupReply::Kind::Accepted});
        backend->live = false;
        emit radio.connectionStateChanged(false);
        QVERIFY(start->isEnabled());
        emit radio.frequencyCalibrationReported(false, QString());
        emit radio.frequencyCalibrationReported(true, QString());
        bool disconnected = false;
        for (QLabel* label : group->findChildren<QLabel*>()) {
            disconnected |= label->text() == QStringLiteral("Disconnected");
        }
        QVERIFY(disconnected);
        backend->live = true;
        emit radio.connectionStateChanged(true);
        start->click();
        const RadioSetupCompletion closed = backend->replies.back();
        const qsizetype dispatched = backend->commands.size();
        dialog.reset();
        closed({RadioSetupReply::Kind::Accepted});
        QCOMPARE(backend->commands.size(), dispatched);
        QCoreApplication::processEvents();
    }

    void calibrationCompletionDeadlineStartsAfterAcceptance()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Receive"));
        QGroupBox* group = groupNamed(dialog, QStringLiteral("Frequency Offset"));
        QVERIFY(group);
        QLineEdit* frequency = editNextTo(*group, QStringLiteral("Cal Frequency (MHz):"));
        QPushButton* start = buttonNamed(*group, QStringLiteral("Start"));
        QVERIFY(frequency && start);
        frequency->setText(QStringLiteral("10"));
        start->click();
        QTest::qWait(21000);
        QVERIFY(!start->isEnabled());
        QCOMPARE(backend->commands, QStringList{"radio set cal_freq=10.000000"});
        backend->acceptCalibrationPrelude();
        backend->replyLast({RadioSetupReply::Kind::Accepted});
        QVERIFY(!start->isEnabled());
        emit radio.frequencyCalibrationReported(false, QString());
        emit radio.frequencyCalibrationReported(true, QString());
        QVERIFY(start->isEnabled());
    }

    void transverterCreationFollowsObservedInventory()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        auto dialog = std::make_unique<RadioSetupDialog>(&radio);
        dialog->selectTab(QStringLiteral("Transverters"));
        QPushButton* create = buttonNamed(*dialog, QStringLiteral("Create New Transverter"));
        QVERIFY(create);
        QTabWidget* inventory = nullptr;
        for (QTabWidget* tabs : dialog->findChildren<QTabWidget*>()) {
            if (tabs->count() && tabs->tabText(tabs->count() - 1) == QStringLiteral("+")) { inventory = tabs; }
        }
        QVERIFY(inventory);
        create->click();
        QCOMPARE(backend->commands, QStringList{"xvtr create"});
        QCOMPARE(inventory->count(), 1);
        QVERIFY(backend->replies.empty());
        RadioSetupControlTestAccess::transverter(radio, 2);
        QCOMPARE(inventory->count(), 2);
        QCOMPARE(inventory->widget(0)->property("transverterId").toInt(), 2);
        QCOMPARE(inventory->currentWidget(), inventory->widget(0));   // our Create's tab is selected
        inventory->setCurrentWidget(create->parentWidget());
        backend = installRadioSetupBackend(radio);
        QCOMPARE(inventory->count(), 1);
        RadioSetupControlTestAccess::transverter(radio, 3);
        QCOMPARE(inventory->count(), 2);
        QCOMPARE(inventory->widget(0)->property("transverterId").toInt(), 3);
        QCOMPARE(inventory->currentWidget(), create->parentWidget());   // only one tab per Create
        QVERIFY(backend->commands.isEmpty());
        create->click();
        dialog.reset();
        RadioSetupControlTestAccess::transverter(radio, 4);
        QCOMPARE(radio.xvtrList().size(), 2);
    }

    // A transverter field that merely has focus must follow the radio, and
    // leaving it must not send the value it held before.
    void transverterFieldsAreNotOverwrittenByOldValues_data()
    {
        QTest::addColumn<QString>("caption");
        QTest::addColumn<QString>("key");
        QTest::addColumn<QString>("before");
        QTest::addColumn<QString>("after");
        QTest::addColumn<QString>("shown");
        QTest::addColumn<QString>("edited");
        QTest::addColumn<QString>("sent");
        QTest::newRow("name") << "Name:" << "name" << "2M" << "70CM-A" << "70CM" << "23CM" << "name=23CM";
        QTest::newRow("rf") << "RF Freq (MHz):" << "rf_freq" << "144.000000" << "432.000000" << "432.000" << "1296.000" << "rf_freq=1296.000000";
        QTest::newRow("if") << "IF Freq (MHz):" << "if_freq" << "28.000000" << "21.000000" << "21.000" << "14.000" << "if_freq=14.000000";
        QTest::newRow("lo-error") << "LO Error (MHz):" << "lo_error" << "0.001000" << "0.002000" << "0.002000" << "0.003000" << "lo_error=0.003000";
        QTest::newRow("rx-gain") << "RX Gain (dB):" << "rx_gain" << "10.0" << "12.0" << "12.0" << "15.0" << "rx_gain=15.0";
        QTest::newRow("max-power") << "Max Power (dBm):" << "max_power" << "5.0" << "7.0" << "7.0" << "6.0" << "max_power=6.0";
    }
    void transverterFieldsAreNotOverwrittenByOldValues()
    {
        QFETCH(QString, caption);
        QFETCH(QString, key);
        QFETCH(QString, before);
        QFETCH(QString, after);
        QFETCH(QString, shown);
        QFETCH(QString, edited);
        QFETCH(QString, sent);
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        FlexSetupStatusTestPeer::deliver(radio, "xvtr 2", {{"name", "2M"}, {"rf_freq", "144.000000"},
            {"if_freq", "28.000000"}, {"lo_error", "0.000000"}, {"rx_gain", "0.0"},
            {"max_power", "0.0"}, {"is_valid", "1"}});
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Transverters"));
        dialog.show();
        activateForTest(dialog);
        QWidget* editor = nullptr;
        for (QWidget* widget : dialog.findChildren<QWidget*>()) {
            if (widget->property("transverterId").isValid()) { editor = widget; }
        }
        QVERIFY(editor);
        QLineEdit* field = editNextTo(*editor, caption);
        QLineEdit* other = editNextTo(*editor, QStringLiteral("LO Freq (MHz):"));
        QVERIFY(field && other);
        FlexSetupStatusTestPeer::deliver(radio, "xvtr 2", {{key, before}});
        backend->commands.clear();

        field->setFocus();
        QVERIFY(field->hasFocus());
        FlexSetupStatusTestPeer::deliver(radio, "xvtr 2", {{key, after}});
        other->setFocus();
        QCOMPARE(backend->commands, QStringList());
        QCOMPARE(field->text(), shown);

        // The same value again must leave the cursor alone, also where the
        // field's length limit shortened what the radio sent.
        field->setFocus();
        field->setCursorPosition(1);
        FlexSetupStatusTestPeer::deliver(radio, "xvtr 2", {{key, after}});
        QCOMPARE(field->cursorPosition(), 1);
        other->setFocus();
        QCOMPARE(backend->commands, QStringList());

        field->setFocus();
        field->selectAll();
        QTest::keyClicks(field, edited);
        other->setFocus();
        QVERIFY2(!backend->commands.isEmpty() && backend->commands.first().contains(sent),
                 qPrintable(backend->commands.join(QLatin1Char('|'))));

        // An IF edit reformats the power field; that is not the operator's edit.
        backend->commands.clear();
        editNextTo(*editor, QStringLiteral("Max Power (dBm):"))->setFocus();
        other->setFocus();
        QCOMPARE(backend->commands, QStringList());
    }

    // The field shows a decimal point whatever the system's region. Where a
    // point separates thousands, leaving the field must not turn 1.0 dBm into
    // 10, and a typed decimal comma must not be dropped.
    void transverterMaxPowerIgnoresTheSystemDecimalMark_data()
    {
        QTest::addColumn<QString>("region");
        for (const char* region : {"en_US", "nl_BE", "de_DE", "fr_BE"}) {
            QTest::newRow(region) << QString::fromLatin1(region);
        }
    }
    void transverterMaxPowerIgnoresTheSystemDecimalMark()
    {
        QFETCH(QString, region);
        const QLocale previous;
        const auto restore = qScopeGuard([&previous] { QLocale::setDefault(previous); });
        QLocale::setDefault(QLocale(region));
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        FlexSetupStatusTestPeer::deliver(radio, "xvtr 2", {{"name", "2M"}, {"rf_freq", "144.000000"},
            {"if_freq", "28.000000"}, {"max_power", "1.0"}, {"is_valid", "1"}});
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Transverters"));
        dialog.show();
        activateForTest(dialog);
        QLineEdit* power = editNextTo(dialog, QStringLiteral("Max Power (dBm):"));
        QLineEdit* other = editNextTo(dialog, QStringLiteral("LO Freq (MHz):"));
        QVERIFY(power && other);
        backend->commands.clear();

        for (const QString& value : {QStringLiteral("1.0"), QStringLiteral("0.5"), QStringLiteral("-1.0")}) {
            FlexSetupStatusTestPeer::deliver(radio, "xvtr 2", {{"max_power", value}});
            power->setFocus();
            QVERIFY(power->hasFocus());
            other->setFocus();
            QCOMPARE(backend->commands, QStringList());
            QCOMPARE(power->text(), value);
        }

        for (const QString& typed : {QStringLiteral("0.5"), QStringLiteral("0,5"), QStringLiteral("6,5")}) {
            backend->commands.clear();
            power->setFocus();
            power->selectAll();
            QTest::keyClicks(power, typed);
            other->setFocus();
            const QString sent = QStringLiteral("max_power=") + QString(typed).replace(QLatin1Char(','), QLatin1Char('.'));
            QVERIFY2(backend->commands.size() == 1 && backend->commands.first().contains(sent),
                     qPrintable(typed + QStringLiteral(" sent: ") + backend->commands.join(QLatin1Char('|'))));
        }
    }

    void transverterNameUsesTheRadioLimit()
    {
        RadioModel radio;
        installRadioSetupBackend(radio);
        RadioSetupControlTestAccess::transverter(radio, 2);
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Transverters"));
        QLineEdit* name = editNextTo(dialog, QStringLiteral("Name:"));
        QVERIFY(name);
        QCOMPARE(name->maxLength(), 4);
        name->setText(QStringLiteral("abcdefgh"));
        QCOMPARE(name->text(), QStringLiteral("abcd"));
    }

    void bandDialogUsesTypedRequestsAndNormalizesNumbers()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        RadioSetupControlTestAccess::band(radio, 9);
        FlexStatusTestPeer::status(radio, QStringLiteral("transmit band 9"),
            {{QStringLiteral("hwalc_enabled"), QStringLiteral("1")}});
        TxBandDialog dialog(&radio);
        dialog.show();
        // A confirmed-on value is shown without being written back.
        QVERIFY(backend->commands.isEmpty());
        QVERIFY(dialog.findChildren<QCheckBox*>().at(7)->isChecked());
        const QList<QLineEdit*> editors = dialog.findChildren<QLineEdit*>();
        QCOMPARE(editors.size(), 2);
        editors[0]->setText(QStringLiteral("42"));
        emit editors[0]->editingFinished();
        editors[1]->setText(QStringLiteral("11"));
        emit editors[1]->editingFinished();
        QCOMPARE(backend->commands, QStringList({"transmit bandset 9 rfpower=42", "transmit bandset 9 tunepower=11"}));
        backend->commands.clear();
        editors[0]->setText(QStringLiteral("42 inhibit=0"));
        emit editors[0]->editingFinished();
        QCOMPARE(editors[0]->text(), QStringLiteral("37"));
        QVERIFY(backend->commands.isEmpty());
        editors[1]->setText(QStringLiteral("101"));
        emit editors[1]->editingFinished();
        QCOMPARE(editors[1]->text(), QStringLiteral("100"));
        QCOMPARE(backend->commands, QStringList{"transmit bandset 9 tunepower=100"});
        backend->commands.clear();
        editors[0]->setText(QStringLiteral("999999999999999999999"));
        emit editors[0]->editingFinished();
        QCOMPARE(editors[0]->text(), QStringLiteral("37"));
        QVERIFY(backend->commands.isEmpty());
        // Eight bandset toggles, then the row's RCA-suppression toggle (#6524).
        const QList<QCheckBox*> toggles = dialog.findChildren<QCheckBox*>();
        QCOMPARE(toggles.size(), 9);
        toggles[0]->setChecked(true);
        QCOMPARE(backend->commands, QStringList{"transmit bandset 9 inhibit=1"});
        // A report that doesn't carry the clicked value leaves the click in
        // place until the radio echoes it; the radio's own later report moves
        // the box without writing it back.
        backend->commands.clear();
        FlexStatusTestPeer::status(radio, QStringLiteral("transmit band 9"),
            {{QStringLiteral("rfpower"), QStringLiteral("37")}});
        QCoreApplication::processEvents();
        QVERIFY(toggles[0]->isChecked());
        FlexStatusTestPeer::status(radio, QStringLiteral("transmit band 9"),
            {{QStringLiteral("inhibit"), QStringLiteral("1")}});
        QCoreApplication::processEvents();
        QVERIFY(toggles[0]->isChecked());
        FlexStatusTestPeer::status(radio, QStringLiteral("transmit band 9"),
            {{QStringLiteral("inhibit"), QStringLiteral("0")}});
        QCoreApplication::processEvents();
        QVERIFY(!toggles[0]->isChecked());
        QVERIFY(backend->commands.isEmpty());
        // A change the radio refuses after it was sent shows the radio's value.
        toggles[1]->setChecked(true);
        QCOMPARE(backend->commands, QStringList{"interlock bandset 9 acc_tx_enabled=1"});
        backend->replyLast({RadioSetupReply::Kind::Failed, 0x50000015, QStringLiteral("refused")});
        QVERIFY(!toggles[1]->isChecked());
        toggles[2]->setChecked(true);
        backend->replyLast({RadioSetupReply::Kind::Accepted, 0, {}});
        QVERIFY(toggles[2]->isChecked());
        editors[0]->setText(QStringLiteral("50"));
        emit editors[0]->editingFinished();
        backend->replyLast({RadioSetupReply::Kind::Failed, 0x50000015, QStringLiteral("refused")});
        QCOMPARE(editors[0]->text(), QStringLiteral("37"));
        backend->commands.clear();
        backend = installRadioSetupBackend(radio);
        RadioSetupControlTestAccess::band(radio, 9);
        QSignalSpy dropped(&radio, &RadioModel::commandDropped);
        const QPointer<QLineEdit> stale = editors[0];
        editors[0]->setText(QStringLiteral("55"));
        emit editors[0]->editingFinished();
        QVERIFY(backend->commands.isEmpty());
        QVERIFY(dropped.isEmpty());
        // The open table is rebuilt for the new session, and its fields write.
        QCoreApplication::processEvents();
        QVERIFY(!stale);
        const QList<QLineEdit*> fresh = dialog.findChildren<QLineEdit*>();
        QCOMPARE(fresh.size(), 2);
        fresh[0]->setText(QStringLiteral("55"));
        emit fresh[0]->editingFinished();
        QCOMPARE(backend->commands, QStringList{"transmit bandset 9 rfpower=55"});
        // Text being typed when the table is rebuilt is dropped, not written.
        backend->commands.clear();
        const QList<QLineEdit*> typing = dialog.findChildren<QLineEdit*>();
        dialog.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&dialog));
        typing[0]->setFocus();
        QTRY_VERIFY(typing[0]->hasFocus());
        QTest::keyClicks(typing[0], QStringLiteral("9"));
        radio.transmitModel().setActiveProfile(QStringLiteral("Contest"));
        QCoreApplication::processEvents();
        QVERIFY(backend->commands.isEmpty());
        // Focus returns to the same field in the new table.
        QTRY_VERIFY(dialog.findChildren<QLineEdit*>().value(0)
                    && dialog.findChildren<QLineEdit*>().value(0)->hasFocus());
    }

    void staticNetworkExplainsInvalidFieldsWithoutDispatch()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Network"));
        QGroupBox* group = groupNamed(dialog, QStringLiteral("IP Configuration"));
        QVERIFY(group);
        QLineEdit* address = editNextTo(*group, QStringLiteral("IP Address:"));
        QLineEdit* mask = editNextTo(*group, QStringLiteral("Mask:"));
        QLineEdit* gateway = editNextTo(*group, QStringLiteral("Gateway:"));
        QPushButton* apply = buttonNamed(*group, QStringLiteral("Apply"));
        QPushButton* staticMode = buttonNamed(*group, QStringLiteral("Static"));
        QVERIFY(address && mask && gateway && apply && staticMode);
        QSignalSpy dropped(&radio, &RadioModel::commandDropped);
        staticMode->click();
        address->setText(QStringLiteral("192.0."));
        gateway->setText(QStringLiteral("192.0.2.1"));
        mask->setText(QStringLiteral("255.0.255.0"));
        QVERIFY(!apply->isEnabled());
        QVERIFY(!address->toolTip().isEmpty());
        QVERIFY(!mask->accessibleDescription().isEmpty());
        emit backend->capabilitiesChanged();
        QVERIFY(!apply->toolTip().isEmpty());
        emit apply->clicked();
        QVERIFY(backend->commands.isEmpty());
        address->setText(QStringLiteral("192.0.2.2"));
        mask->setText(QStringLiteral("255.255.255.0"));
        QVERIFY(apply->isEnabled());
        QVERIFY(address->toolTip().isEmpty());
        apply->click();
        QCOMPARE(backend->commands, QStringList{"radio static_net_params ip=192.0.2.2 gateway=192.0.2.1 netmask=255.255.255.0"});
        QVERIFY(dropped.isEmpty());
    }

    void cableSourceDetailSelectsThePortOrSlice_data()
    {
        QTest::addColumn<QString>("type");
        QTest::addColumn<QString>("detailName");
        QTest::newRow("cat") << QStringLiteral("cat") << QStringLiteral("catSourceDetail");
        QTest::newRow("bcd") << QStringLiteral("bcd") << QStringLiteral("bcdSourceDetail");
        QTest::newRow("vbcd") << QStringLiteral("vbcd") << QStringLiteral("bcdSourceDetail");
    }

    void cableSourceDetailSelectsThePortOrSlice()
    {
        QFETCH(QString, type);
        QFETCH(QString, detailName);
        const QString serial = QStringLiteral("CABLE1");
        const QString object = QStringLiteral("usb_cable ") + serial;
        const QString prefix = QStringLiteral("usb_cable set %1 ").arg(serial);
        // The radio does not echo an accepted setting, so each one asks for status.
        const QString reread = QStringLiteral("sub usb_cable all");

        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        backend->setSessionCommandSinkForTest([backend](const QString& command, const auto&, const auto&) {
            backend->commands.append(command);
            return true;
        });
        RadioSetupControlTestAccess::openSession(radio);
        FlexCommandTestAccess::establish(radio);
        SliceModel* slice = RadioSetupControlTestAccess::addSlice(radio, 0);
        SliceDelta antennas;
        antennas.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2"), QStringLiteral("RX_A")};
        slice->applyChanges(antennas);
        FlexSetupStatusTestPeer::deliver(radio, object, {{"type", type}, {"plugged_in", "1"},
            {"source", "tx_ant"}, {"source_tx_ant", "ANT2"}, {"source_rx_ant", "RX_A"}});
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("USB Cables"));
        dialog.show();
        for (QListWidget* list : dialog.findChildren<QListWidget*>()) {
            if (list->count() == 1 && list->item(0)->data(Qt::UserRole).toString() == serial) {
                list->setCurrentRow(0);
            }
        }
        backend->commands.clear();

        QComboBox* detail = dialog.findChild<QComboBox*>(detailName);
        QVERIFY2(detail, qPrintable(QStringLiteral("no antenna/slice selector on the %1 page").arg(type)));
        QComboBox* source = nullptr;
        for (QComboBox* combo : detail->parentWidget()->findChildren<QComboBox*>()) {
            if (combo->accessibleName() == QLatin1String("Cable source")) { source = combo; }
        }
        QVERIFY(source);

        QVERIFY(detail->isVisible());
        QCOMPARE(detail->currentText(), QStringLiteral("ANT2"));
        QVERIFY(detail->findText(QStringLiteral("ANT1")) >= 0);
        QVERIFY(detail->findText(QStringLiteral("RX_A")) < 0);
        SliceDelta transmit;
        transmit.txAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
        slice->applyChanges(transmit);
        FlexSetupStatusTestPeer::deliver(radio, object, {{"source_tx_ant", "ANT2"}, {"name", "Tuner"}});
        QStringList transmitPorts;
        for (int i = 0; i < detail->count(); ++i) { transmitPorts += detail->itemText(i); }
        QCOMPARE(transmitPorts, (QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")}));
        QCOMPARE(detail->currentText(), QStringLiteral("ANT2"));
        QVERIFY(backend->commands.isEmpty());
        detail->setCurrentText(QStringLiteral("ANT1"));
        QTRY_COMPARE(backend->commands, (QStringList{prefix + QStringLiteral("source_tx_ant=ANT1"), reread}));
        // The radio refused it: the status it sends back restores its own value.
        QTRY_VERIFY(!radio.usbCableStatusPending());
        FlexSetupStatusTestPeer::deliver(radio, object, {{"source", "tx_ant"}, {"source_tx_ant", "ANT2"}});
        QCOMPARE(detail->currentText(), QStringLiteral("ANT2"));

        backend->commands.clear();
        SliceDelta transverter;
        transverter.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2"),
                                                QStringLiteral("RX_A"), QStringLiteral("XVTR")};
        transverter.txAntennaList = QStringList{QStringLiteral("XVTR")};
        slice->applyChanges(transverter);
        FlexSetupStatusTestPeer::deliver(radio, object, {{"source_tx_ant", "ANT2"}, {"name", "Amp"}});
        transmitPorts.clear();
        for (int i = 0; i < detail->count(); ++i) { transmitPorts += detail->itemText(i); }
        QCOMPARE(transmitPorts, (QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2"), QStringLiteral("XVTR")}));
        QCOMPARE(detail->currentText(), QStringLiteral("ANT2"));
        QVERIFY(backend->commands.isEmpty());

        source->setCurrentText(QStringLiteral("RX Ant"));
        QTRY_COMPARE(backend->commands, (QStringList{prefix + QStringLiteral("source=rx_ant"), reread}));
        QCOMPARE(detail->currentText(), QStringLiteral("RX_A"));
        detail->setCurrentText(QStringLiteral("ANT2"));
        QTRY_COMPARE(backend->commands.mid(2), (QStringList{prefix + QStringLiteral("source_rx_ant=ANT2"), reread}));

        backend->commands.clear();
        source->setCurrentText(QStringLiteral("Ordinal Slice"));
        QTRY_COMPARE(backend->commands, (QStringList{prefix + QStringLiteral("source=ordinal_slice"), reread}));
        QCOMPARE(detail->count(), radio.maxSlices());
        QCOMPARE(detail->currentIndex(), -1);
        detail->setCurrentText(QStringLiteral("B"));
        QTRY_COMPARE(backend->commands.mid(2), (QStringList{prefix + QStringLiteral("source_slice=B"), reread}));
        QTRY_VERIFY(!radio.usbCableStatusPending());
        FlexSetupStatusTestPeer::deliver(radio, object, {{"source", "ordinal_slice"}, {"source_slice", "B"}});
        source->setCurrentText(QStringLiteral("TX Slice"));
        source->setCurrentText(QStringLiteral("Ordinal Slice"));
        QCOMPARE(detail->currentText(), QStringLiteral("B"));

        QTRY_VERIFY(!radio.usbCableStatusPending());
        backend->commands.clear();
        FlexSetupStatusTestPeer::deliver(radio, object, {{"source", "ordinal_slice"}, {"source_slice", "A"}});
        QCOMPARE(detail->currentText(), QStringLiteral("A"));
        QCOMPARE(detail->count(), radio.maxSlices());
        FlexSetupStatusTestPeer::deliver(radio, object, {{"source", "tx_ant"}, {"source_tx_ant", "XVTA"}});
        QCOMPARE(detail->currentText(), QStringLiteral("XVTA"));
        FlexSetupStatusTestPeer::deliver(radio, object, {{"source", "tx_slice"}});
        QVERIFY(!detail->isVisible());
        QVERIFY(backend->commands.isEmpty());
    }

    void bitCableTxAntennaListsTransmitPorts()
    {
        const QString serial = QStringLiteral("CABLE1");
        const QString object = QStringLiteral("usb_cable ") + serial;
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        SliceModel* slice = RadioSetupControlTestAccess::addSlice(radio, 0);
        SliceDelta antennas;
        antennas.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2"), QStringLiteral("RX_A")};
        antennas.txAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
        slice->applyChanges(antennas);
        FlexSetupStatusTestPeer::deliver(radio, object, {{"type", "bit"}, {"plugged_in", "1"}});
        FlexSetupStatusTestPeer::deliver(radio, object + QStringLiteral(" bit 0"),
            {{"source", "tx_ant"}, {"source_tx_ant", "XVTA"}, {"source_rx_ant", "RX_A"}});
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("USB Cables"));
        dialog.show();
        for (QListWidget* list : dialog.findChildren<QListWidget*>()) {
            if (list->count() == 1 && list->item(0)->data(Qt::UserRole).toString() == serial) {
                list->setCurrentRow(0);
            }
        }
        QComboBox* detail = dialog.findChild<QComboBox*>(QStringLiteral("bitSourceDetail"));
        QVERIFY(detail);
        const auto ports = [detail] {
            QStringList items;
            for (int i = 0; i < detail->count(); ++i) { items += detail->itemText(i); }
            return items;
        };
        QCOMPARE(ports(), (QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")}));
        QCOMPARE(detail->currentText(), QStringLiteral("XVTA"));
        QVERIFY(backend->commands.isEmpty());
        detail->setCurrentText(QStringLiteral("ANT2"));
        QCOMPARE(backend->commands, QStringList{QStringLiteral("usb_cable setbit CABLE1 0 source_tx_ant=ANT2")});

        SliceDelta transverter;
        transverter.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2"),
                                                QStringLiteral("RX_A"), QStringLiteral("XVTR")};
        transverter.txAntennaList = QStringList{QStringLiteral("XVTR")};
        slice->applyChanges(transverter);
        QTRY_VERIFY(!radio.usbCableStatusPending());
        FlexSetupStatusTestPeer::deliver(radio, object + QStringLiteral(" bit 0"), {{"source_tx_ant", "ANT1"}});
        QCOMPARE(ports(), (QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2"), QStringLiteral("XVTR")}));
        QCOMPARE(detail->currentText(), QStringLiteral("ANT1"));

        FlexSetupStatusTestPeer::deliver(radio, object + QStringLiteral(" bit 0"), {{"source", "rx_ant"}});
        QVERIFY(ports().contains(QStringLiteral("RX_A")));
        QCOMPARE(detail->currentText(), QStringLiteral("RX_A"));

        // An RX port stays in TX Ant when a slice can transmit on it.
        SliceDelta transmitOnRx;
        transmitOnRx.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("RX_A"), QStringLiteral("RX_B")};
        transmitOnRx.txAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("RX_B")};
        slice->applyChanges(transmitOnRx);
        FlexSetupStatusTestPeer::deliver(radio, object + QStringLiteral(" bit 0"), {{"source", "tx_ant"}});
        QVERIFY(ports().contains(QStringLiteral("RX_B")));
        QVERIFY(!ports().contains(QStringLiteral("RX_A")));

        FlexSetupStatusTestPeer::deliver(radio, object + QStringLiteral(" bit 0"),
            {{"source", "ordinal_slice"}, {"source_slice", "A"}});
        QCOMPARE(ports().size(), radio.maxSlices());
        QCOMPARE(detail->currentText(), QStringLiteral("A"));
        backend->commands.clear();
        detail->setCurrentText(QStringLiteral("B"));
        QCOMPARE(backend->commands, QStringList{QStringLiteral("usb_cable setbit CABLE1 0 source_slice=B")});
    }

    void malformedTimingsRestoreObservedValues()
    {
        RadioModel radio;
        RadioSetupTestBackend* backend = installRadioSetupBackend(radio);
        RadioSetupDialog dialog(&radio);
        dialog.selectTab(QStringLiteral("Transmit"));
        QLineEdit* delay = editNextTo(dialog, QStringLiteral("TX Delay:"));
        QLineEdit* timeout = editNextTo(dialog, QStringLiteral("Timeout (sec):"));
        QVERIFY(delay && timeout);
        const QString observedDelay = delay->text();
        const QString observedTimeout = timeout->text();
        for (const QString& input : {QStringLiteral("oops"), QStringLiteral("999999999999999999999")}) {
            delay->setText(input);
            emit delay->editingFinished();
            QCOMPARE(delay->text(), observedDelay);
        }
        timeout->setText(QStringLiteral("2147484"));
        emit timeout->editingFinished();
        QCOMPARE(timeout->text(), observedTimeout);
        QVERIFY(backend->commands.isEmpty());
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("radio-setup-operations"));
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    AppSettings::instance().load();
    RadioSetupOperationsTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "radio_setup_operations_test.moc"
