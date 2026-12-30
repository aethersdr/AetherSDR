#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/StatusBarDateTimeWidget.h"
#include "gui/StatusBarLayout.h"

#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QStringList>
#include <QTimeZone>
#include <QtTest>

using namespace AetherSDR;
using Clock = StatusBarDateTimeWidget;

namespace {

const QString kClockKey = QStringLiteral("StatusBarClock");

QAction* action(Clock& clock, const QString& text)
{
    for (QAction* item : clock.findChild<QMenu*>()->actions()) {
        if (item->text() == text) {
            return item;
        }
    }
    return nullptr;
}

QLabel* label(Clock& clock, const QString& name)
{
    for (QLabel* item : clock.findChildren<QLabel*>()) {
        if (item->accessibleName() == name) {
            return item;
        }
    }
    return nullptr;
}

} // namespace

class StatusBarClockTest : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        AppSettings::instance().remove(kClockKey);
    }

    void presentation_data()
    {
        QTest::addColumn<bool>("local");
        QTest::addColumn<bool>("twelveHour");
        QTest::addColumn<bool>("seconds");
        QTest::addColumn<QString>("expected");
        QTest::newRow("utc-24") << false << false << true << QStringLiteral("19:42:08Z");
        QTest::newRow("utc-12") << false << true << true << QStringLiteral("7:42:08 PM UTC");
        QTest::newRow("local-24") << true << false << true << QStringLiteral("15:42:08");
        QTest::newRow("local-12") << true << true << true << QStringLiteral("3:42:08 PM");
        QTest::newRow("utc-24-minutes") << false << false << false << QStringLiteral("19:42Z");
        QTest::newRow("utc-12-minutes") << false << true << false << QStringLiteral("7:42 PM UTC");
        QTest::newRow("local-24-minutes") << true << false << false << QStringLiteral("15:42");
        QTest::newRow("local-12-minutes") << true << true << false << QStringLiteral("3:42 PM");
    }

    void presentation()
    {
        QFETCH(bool, local);
        QFETCH(bool, twelveHour);
        QFETCH(bool, seconds);
        QFETCH(QString, expected);
        const QDateTime utc(QDate(2026, 8, 16), QTime(19, 42, 8), QTimeZone::UTC);
        const QTimeZone zone = QTimeZone::fromSecondsAheadOfUtc(-4 * 3600);
        const Clock::Options options{local, twelveHour, seconds};
        QCOMPARE(Clock::format(utc, options, zone, QLocale("de_DE")).time, expected);

        const QDateTime midnight(QDate(2027, 1, 1), QTime(0, 1, 2), QTimeZone::UTC);
        const Clock::Display display = Clock::format(midnight, options, zone, QLocale("en_US"));
        QCOMPARE(display.date, local ? QStringLiteral("12/31/2026") : QStringLiteral("1/1/2027"));
        QCOMPARE(Clock::format(midnight, options, zone, QLocale("en_GB")).date,
                 local ? QStringLiteral("31/12/2026") : QStringLiteral("01/01/2027"));
    }

    void menuAndPersistence()
    {
        Clock clock;
        QAction* utc = action(clock, "UTC");
        QAction* local = action(clock, "Local");
        QAction* day = action(clock, "24-hour");
        QAction* amPm = action(clock, "12-hour (AM/PM)");
        QAction* seconds = action(clock, "Show seconds");
        QAction* steady = action(clock, "Steady (:)");
        QAction* alternating = action(clock, "Alternating (: / ·)");
        QVERIFY(utc && local && day && amPm && seconds && steady && alternating);
        QVERIFY(steady->isChecked() && !alternating->isChecked());
        QVERIFY(utc->isChecked() && day->isChecked() && seconds->isChecked());
        QVERIFY(!local->isChecked() && !amPm->isChecked());
        QVERIFY(!AppSettings::instance().value(kClockKey).isValid());

        clock.show();
        const int width = clock.minimumSizeHint().width();
        clock.setGpsTime("2026-12-31", "00:59:59Z", true);
        QLabel* time = label(clock, "UTC time");
        QVERIFY(time);
        QCOMPARE(time->text(), "00:59:59Z");
        amPm->trigger();
        QVERIFY(utc->isChecked() && amPm->isChecked() && !day->isChecked());
        QCOMPARE(time->text(), "12:59:59 AM UTC");
        QVERIFY(width >= time->fontMetrics().horizontalAdvance(time->text()));
        QCOMPARE(clock.minimumSizeHint().width(), width);
        alternating->trigger();
        QVERIFY(alternating->isChecked() && !steady->isChecked());
        seconds->trigger();
        QCOMPARE(time->text(), "12:59 AM UTC");
        local->trigger();
        QVERIFY(!utc->isChecked() && local->isChecked() && amPm->isChecked());
        QCOMPARE(time->accessibleName(), "Local time");
        QVERIFY(!time->text().contains("UTC"));
        QCOMPARE(time->text().count(':'), 1);
        QCOMPARE(clock.minimumSizeHint().width(), width);

        auto& settings = AppSettings::instance();
        settings.load();
        const QJsonObject saved = QJsonDocument::fromJson(settings.value(kClockKey).toByteArray()).object();
        QCOMPARE(saved.size(), 4);
        QCOMPARE(saved.value("separator").toString(), "Alternating");
        QCOMPARE(saved.value("timeZone").toString(), "Local");
        QCOMPARE(saved.value("format").toString(), "12Hour");
        QCOMPARE(saved.value("showSeconds"), QJsonValue(false));
        Clock restored;
        for (const QString& text : {restored.accessibleName(), restored.accessibleDescription(),
                                    restored.toolTip()}) {
            QVERIFY(text.contains("Local") && text.contains("12-hour") && text.contains("without seconds"));
            QVERIFY(text.contains("alternating colon and middle dot"));
        }
        QVERIFY(label(restored, "Local time"));
        QVERIFY(label(restored, "Date"));
    }

    void invalidPreferences()
    {
        auto& settings = AppSettings::instance();
        settings.setValue(kClockKey, QStringLiteral("not JSON"));
        Clock missing;
        QVERIFY(missing.accessibleName().contains("UTC"));
        QVERIFY(missing.accessibleName().contains("24-hour"));
        QVERIFY(missing.accessibleName().contains("with seconds"));
        settings.setValue(kClockKey, QStringLiteral(
            R"({"timeZone":"Other","format":"12Hour","showSeconds":"false","separator":"Unknown"})"));
        Clock partial;
        QVERIFY(partial.accessibleName().contains("UTC"));
        QVERIFY(partial.accessibleName().contains("12-hour"));
        QVERIFY(partial.accessibleName().contains("steady colon"));
        QVERIFY(partial.accessibleName().contains("with seconds"));
        settings.setValue(kClockKey, QStringLiteral(R"({"timeZone":"Local","format":12})"));
        Clock wrongType;
        QVERIFY(wrongType.accessibleName().contains("Local"));
        QVERIFY(wrongType.accessibleName().contains("24-hour"));
    }

    void gpsFallback()
    {
        Clock clock;
        QLabel* time = label(clock, "UTC time");
        QLabel* date = label(clock, "Date");
        QVERIFY(time && date);
        const QDateTime sample(QDate(2004, 2, 29), QTime(11, 22, 33), QTimeZone::UTC);
        const QString gpsDay = Clock::format(sample, {}, QTimeZone::UTC, QLocale::system()).date;
        const QDateTime midnight(QDate(2027, 1, 1), QTime(0, 0), QTimeZone::UTC);
        QCOMPARE(Clock::gpsSample({}, "23:59:58Z", midnight.addSecs(1)), midnight.addSecs(-2));
        QCOMPARE(Clock::gpsSample({}, "00:00:02Z", midnight.addSecs(-1)), midnight.addSecs(2));
        QCOMPARE(Clock::gpsSample("2027-01-01", "23:59:58Z", midnight), midnight.addSecs(86398));

        // A lock change carries cached fields, not a new time observation.
        clock.setGpsTime("2004-02-29", "11:22:33Z", true);
        QCOMPARE(date->text(), gpsDay);
        QTRY_VERIFY_WITH_TIMEOUT(time->text() != "11:22:33Z", 3500);
        clock.setGpsTime("2004-02-29", "11:22:33Z", false);
        QVERIFY(date->text() != gpsDay);
        clock.setGpsTime("2004-02-29", "11:22:33Z", true);
        QCOMPARE(date->text(), gpsDay);
        QVERIFY(time->text() != "11:22:33Z");

        clock.setGpsTime({}, "11:22:33Z", true);
        QCOMPARE(time->text(), "11:22:33Z");
        for (const char* invalid : {"", "1:22:33Z", "11:22:33", "11:22:33Z ", "24:00:00Z", "00:60:00Z"}) {
            clock.setGpsTime("2004-02-29", "11:22:33Z", true);
            QCOMPARE(date->text(), gpsDay);
            QCOMPARE(time->text(), "11:22:33Z");
            const QDateTime before = QDateTime::currentDateTimeUtc();
            clock.setGpsTime("2004-02-29", invalid, true);
            const QDateTime after = QDateTime::currentDateTimeUtc();
            QVERIFY(date->text() != gpsDay);
            QVERIFY(time->text() == before.toString("HH:mm:ss'Z'")
                    || time->text() == after.toString("HH:mm:ss'Z'"));
        }
        clock.setGpsTime("2004-02-29", "11:22:33Z", true);
        clock.setGpsTime("2004-02-29junk", "11:22:33Z", true);
        QVERIFY(date->text() != gpsDay);
    }

    void crowdedStatusRow()
    {
        QWidget row;
        auto* layout = new QHBoxLayout(&row);
        layout->setSizeConstraint(QLayout::SetNoConstraint);
        QHBoxLayout* controls = initStatusBarRow(layout);
        for (int i = 0; i < 12; ++i) {
            auto* telemetry = new QWidget(&row);
            telemetry->setMinimumWidth(95);
            controls->addWidget(telemetry);
        }
        QLabel tx("TX", &row);
        tx.setFixedSize(36, 36);
        controls->addWidget(&tx);
        Clock clock(&row);
        layout->addWidget(&clock);
        row.resize(1024, 46);
        row.show();
        layout->activate();
        QCOMPARE(row.width(), 1024);
        const QRect reserved = clock.geometry();
        QVERIFY(reserved.width() >= clock.minimumSizeHint().width());
        QVERIFY(row.rect().contains(reserved));
        QVERIFY(!tx.geometry().intersects(reserved));

        QAction* amPm = action(clock, "12-hour (AM/PM)");
        QVERIFY(amPm);
        amPm->trigger();
        clock.setGpsTime("2026-12-31", "12:59:59Z", true);
        layout->activate();
        QCOMPARE(clock.geometry(), reserved);
        QLabel* time = label(clock, "UTC time");
        QVERIFY(time);
        QVERIFY(clock.rect().contains(time->geometry()));
        QVERIFY(time->width() >= time->fontMetrics().horizontalAdvance(time->text()));
    }

    void contextMenu()
    {
        Clock clock;
        clock.show();
        QVERIFY(clock.focusPolicy() & Qt::TabFocus);
        QMenu* menu = clock.findChild<QMenu*>();
        QVERIFY(menu);
        QTest::keyClick(&clock, Qt::Key_Menu);
        QVERIFY(menu->isVisible());
        QAccessibleInterface* accessibleMenu = QAccessible::queryAccessibleInterface(menu);
        QVERIFY(accessibleMenu);
        QStringList headings;
        for (int i = 0; i < accessibleMenu->childCount(); ++i) {
            QAccessibleInterface* item = accessibleMenu->child(i);
            QVERIFY(item);
            if (item->role() == QAccessible::Heading) {
                QVERIFY(!item->state().disabled && !item->state().invisible);
                QVERIFY(!item->rect().isEmpty());
                headings.append(item->text(QAccessible::Name));
            }
        }
        QCOMPARE(headings, QStringList({"Time zone", "Format", "Separator"}));
        menu->close();
        QTest::keyClick(&clock, Qt::Key_F10, Qt::ShiftModifier);
        QVERIFY(menu->isVisible());
        menu->close();
        for (QLabel* row : clock.findChildren<QLabel*>(Qt::FindDirectChildrenOnly)) {
            QVERIFY(row->testAttribute(Qt::WA_TransparentForMouseEvents));
            const QPoint point = row->geometry().center();
            QContextMenuEvent event(QContextMenuEvent::Mouse, point, clock.mapToGlobal(point));
            QApplication::sendEvent(&clock, &event);
            QVERIFY(menu->isVisible());
            menu->close();
        }
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("status-bar-clock"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    StatusBarClockTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "status_bar_clock_test.moc"
