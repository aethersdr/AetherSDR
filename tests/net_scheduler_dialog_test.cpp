#include "TestSettingsProfile.h"

#include "core/AppSettings.h"
#include "core/NetScheduleStore.h"
#include "core/NetScheduleService.h"
#include "core/ThemeManager.h"
#include "gui/CanonMessageBox.h"
#include "gui/CanonWindow.h"
#include "gui/NetReminderBanner.h"
#include "gui/NetSchedulerDialog.h"
#include "gui/NetReminderBanner.h"
#include "gui/ScopedChildWidget.h"

#include <QAccessible>
#include <QLabel>
#include <QAbstractSpinBox>
#include <QToolButton>
#include <QFontDatabase>
#include <QApplication>
#include <QByteArray>
#include <QComboBox>
#include <QImage>
#include <QLineEdit>
#include <QMenu>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QSize>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QTimeZone>
#include <QWidget>
#include <QtTest>

#include <functional>

using namespace AetherSDR;

namespace {

const QString kGeometryKey = QStringLiteral("NetSchedulerDialogGeometry");

QList<NetEntry> twoNets()
{
    NetEntry on;
    on.id = QStringLiteral("net-on");
    on.name = QStringLiteral("Tuesday 20 m Net");
    on.rrule = QStringLiteral("FREQ=WEEKLY;BYDAY=TU");
    NetEntry off = on;
    off.id = QStringLiteral("net-off");
    off.name = QStringLiteral("Sunday 20 m Net");
    off.enabled = false;
    return {on, off};
}

QPushButton* buttonByText(QWidget& parent, const QString& text)
{
    for (QPushButton* button : parent.findChildren<QPushButton*>()) {
        if (button->text() == text)
            return button;
    }
    return nullptr;
}

class TestSchedule {
public:
    TestSchedule() : service(dir.filePath("nets.json"))
    {
        for (const auto& entry : twoNets()) { service.write("add", entry); }
    }
    QTemporaryDir dir;
    NetScheduleService service;
};

// Runs `act` on the modal box the next click opens, from inside its exec().
// The box is closed afterwards even when a check in `act` fails, and the poll
// gives up after two seconds, so a failure ends the case instead of hanging it
// or reaching into the next one.
void onNextModal(std::function<void(QWidget*)> act)
{
    auto* poll = new QTimer(qApp);
    poll->setInterval(10);
    auto* deadline = new QElapsedTimer;
    deadline->start();
    QObject::connect(poll, &QTimer::timeout, qApp, [poll, deadline, act] {
        QWidget* modal = QApplication::activeModalWidget();
        if (!modal && deadline->elapsed() < 2000)
            return;
        poll->stop();
        poll->deleteLater();
        delete deadline;
        if (!modal)
            return;
        const QPointer<QWidget> guard(modal);
        act(modal);
        if (guard && guard->isVisible()) {
            if (auto* dialog = qobject_cast<QDialog*>(guard.data()))
                dialog->reject();
        }
    });
    poll->start();
}

} // namespace

class NetSchedulerDialogTest : public QObject {
    Q_OBJECT

private slots:
    void init() { AppSettings::instance().remove(kGeometryKey); }

    void externalAddSurvivesGuiToggle()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        dlg.selectReminder(QStringLiteral("net-on"));
        const auto stale = store.service.entries().first();
        NetEntry extra = stale;
        extra.id = NetScheduleStore::newId();
        extra.name = "Club net";
        extra.sourceUrl = "https://example.org/club";
        QVERIFY(store.service.write("add",extra)["ok"].toBool());
        auto* toggle = buttonByText(dlg, QStringLiteral("Disable"));
        QVERIFY(toggle && toggle->isEnabled());
        toggle->click();
        QCOMPARE(store.service.entries().size(), 3);
        QCOMPARE(store.service.write("delete",stale,stale.revision)["reason"].toString(), QString("stale_revision"));
        dlg.selectReminder(extra.id);
        auto* label = dlg.findChild<QLabel*>("netReminderSource");
        QVERIFY(label);
        QCOMPARE(label->text(), extra.sourceUrl);
        QAccessibleInterface* accessible = QAccessible::queryAccessibleInterface(label);
        QVERIFY(accessible);
        QCOMPARE(accessible->text(QAccessible::Description), extra.sourceUrl);
    }

    void selectedOccurrenceBelongsToOneNet()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, {});
        QLabel* label = dlg.findChild<QLabel*>("netReminderSource");
        QVERIFY(label);
        const NetEntry first = store.service.entries().first();
        const QDateTime start = QDateTime::fromString("2026-12-15T20:00:00Z", Qt::ISODate);
        dlg.selectReminder(first.id, start);
        NetEntry other = store.service.entries().last();
        other.name = "Renamed elsewhere";
        QVERIFY(store.service.write("edit", other, other.revision)["ok"].toBool());
        QCOMPARE(label->text(), start.toString(Qt::ISODate));
        QCOMPARE(label->accessibleDescription(), label->text());
        NetEntry rescheduled = first;
        rescheduled.timeOfDay = "21:00";
        QVERIFY(store.service.write("edit", rescheduled, first.revision)["ok"].toBool());
        QVERIFY(label->text().isEmpty());
        dlg.selectReminder(first.id, start.addSecs(3600));
        QVERIFY(!label->text().isEmpty());
        const NetEntry current = store.service.entries().first();
        QVERIFY(store.service.write("delete", current, current.revision)["ok"].toBool());
        QVERIFY(label->text().isEmpty());
        QVERIFY(label->accessibleDescription().isEmpty());
    }

    void editorPreservesAnchorWeekdayAndLead()
    {
        TestSchedule store;
        NetEntry net = store.service.entries().first();
        net.rrule = "FREQ=WEEKLY";
        net.startDate = "2026-12-01";
        net.reminderLeadMinutes = 17;
        QVERIFY(store.service.write("edit", net, net.revision)["ok"].toBool());
        NetSchedulerDialog dlg(store.service, {});
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        dlg.selectReminder(net.id);
        QPushButton* edit = buttonByText(dlg, QStringLiteral("Edit…"));
        QVERIFY(edit);
        onNextModal([](QWidget* modal) {
            QPushButton* accept = buttonByText(*modal, QStringLiteral("OK"));
            QVERIFY(accept);
            accept->click();
        });
        edit->click();
        const NetEntry saved = store.service.entries().first();
        QCOMPARE(saved.rrule, QStringLiteral("FREQ=WEEKLY;BYDAY=TU"));
        QCOMPARE(saved.reminderLeadMinutes, 17);
    }

    void modalEditCannotOverwriteANewerRevision()
    {
        TestSchedule store;
        NetEntry net = store.service.entries().first();
        net.reminderLeadMinutes = 1;
        QVERIFY(store.service.write("edit", net, net.revision)["ok"].toBool());
        NetSchedulerDialog dlg(store.service, {});
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        dlg.selectReminder(net.id);
        QPushButton* edit = buttonByText(dlg, QStringLiteral("Edit…"));
        QVERIFY(edit);
        bool sawConflict = false;
        onNextModal([&](QWidget* editor) {
            bool singular = false;
            for (const QComboBox* combo : editor->findChildren<QComboBox*>()) {
                singular |= combo->currentText() == QStringLiteral("1 minute before");
            }
            QVERIFY(singular);
            NetEntry concurrent = store.service.entries().first();
            concurrent.name = QStringLiteral("Newer name");
            QVERIFY(store.service.write("edit", concurrent, concurrent.revision)["ok"].toBool());
            QPushButton* accept = buttonByText(*editor, QStringLiteral("OK"));
            QVERIFY(accept);
            QTimer::singleShot(0, &dlg, [&sawConflict] {
                auto* notice = qobject_cast<CanonMessageBox*>(QApplication::activeModalWidget());
                if (notice) {
                    for (const QLabel* label : notice->findChildren<QLabel*>()) {
                        sawConflict |= label->text().contains(QStringLiteral("This reminder changed"));
                    }
                    notice->reject();
                }
            });
            accept->click();
        });
        edit->click();
        QVERIFY(sawConflict);
        QCOMPARE(store.service.entries().first().name, QStringLiteral("Newer name"));
    }

    void isACanonWorkspaceInTheCanonScope()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        QVERIFY(qobject_cast<CanonWindow*>(&dlg));
        QVERIFY(dlg.windowFlags().testFlag(Qt::FramelessWindowHint));
        QCOMPARE(dlg.windowFlags() & Qt::WindowType_Mask, Qt::Window);
        QCOMPARE(ThemeManager::instance().containerPathFor(&dlg),
                 QStringLiteral("canon/netScheduler"));
    }

    // A rectangle the PersistentDialog era saved restores in the canon window.
    void legacyGeometryCarriesOver()
    {
        const QSize minimum = [] {
            TestSchedule store;
            NetSchedulerDialog probe(store.service, [] { return MemoryEntry{}; });
            return probe.minimumSize();
        }();
        QWidget legacy;
        legacy.setGeometry(2, 20, minimum.width() + 6, minimum.height() + 6);
        const QByteArray saved = legacy.saveGeometry();

        // Qt fits legacy geometry to the screen. With wide fonts the minimum
        // can exceed the screen width, but the saved height still carries over.
        QWidget reference;
        QVERIFY(reference.restoreGeometry(saved));
        const QSize expected = reference.size().expandedTo(minimum);
        if (expected == minimum) {
            QSKIP("Neither dimension can restore above the dialog minimum");
        }
        AppSettings::instance().setValue(kGeometryKey, QString::fromLatin1(saved.toBase64()));

        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        QCOMPARE(dlg.size(), expected);
    }

    // A legacy rectangle smaller than the window's minimum opens at the minimum.
    void legacyGeometryBelowMinimumIsWidened()
    {
        QWidget legacy;
        legacy.setGeometry(10, 20, 640, 380);
        AppSettings::instance().setValue(kGeometryKey,
                                         QString::fromLatin1(legacy.saveGeometry().toBase64()));

        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        QVERIFY2(dlg.width() >= dlg.minimumWidth() && dlg.height() >= dlg.minimumHeight(),
                 qPrintable(QStringLiteral("%1x%2 under the %3x%4 minimum")
                                .arg(dlg.width()).arg(dlg.height())
                                .arg(dlg.minimumWidth()).arg(dlg.minimumHeight())));
        QVERIFY(dlg.width() >= 760 && dlg.height() >= 420);
    }

    // The pinned minimum never undercuts what the layout needs, whatever the
    // font: a wider one (letter-spaced here, as a stand-in for another
    // platform's metrics) grows the minimum instead of clipping a label.
    void minimumFitsTheLayout_data()
    {
        QTest::addColumn<int>("spacingPercent");
        QTest::newRow("application font") << 100;
        QTest::newRow("wide font") << 160;
    }

    void minimumFitsTheLayout()
    {
        QFETCH(int, spacingPercent);
        const QFont saved = QApplication::font();
        const auto restoreFont = qScopeGuard([&saved] { QApplication::setFont(saved); });
        QFont wide = saved;
        wide.setLetterSpacing(QFont::PercentageSpacing, spacingPercent);
        QApplication::setFont(wide);

        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        const QSize needs = dlg.minimumSizeHint();
        QVERIFY2(dlg.minimumWidth() >= needs.width() && dlg.minimumHeight() >= needs.height(),
                 qPrintable(QStringLiteral("minimum %1x%2, layout needs %3x%4")
                                .arg(dlg.minimumWidth()).arg(dlg.minimumHeight())
                                .arg(needs.width()).arg(needs.height())));
        QVERIFY(dlg.minimumWidth() >= 760 && dlg.minimumHeight() >= 420);

        dlg.resize(dlg.minimumSize());
        QTRY_COMPARE(dlg.size(), dlg.minimumSize());
        for (QPushButton* button : dlg.findChildren<QPushButton*>()) {
            if (!button->isVisible() || button->text().isEmpty())
                continue;
            QVERIFY2(button->width() >= button->sizeHint().width(),
                     qPrintable(QStringLiteral("%1 is %2 px, needs %3")
                                    .arg(button->text())
                                    .arg(button->width())
                                    .arg(button->sizeHint().width())));
        }
    }

    // Return in the Remove box takes Cancel, the default: the net stays.
    void removeDefaultsToCancel()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        QSignalSpy changed(&store.service, &NetScheduleService::changed);
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        dlg.findChild<QTableWidget*>()->setCurrentCell(0, 1);

        QString defaultText;
        onNextModal([&defaultText](QWidget* modal) {
            auto* box = qobject_cast<CanonMessageBox*>(modal);
            QVERIFY(box);
            for (QPushButton* b : box->findChildren<QPushButton*>()) {
                if (b->isDefault())
                    defaultText = b->text();
            }
            QTest::keyClick(box, Qt::Key_Return);
        });
        QPushButton* remove = buttonByText(dlg, QStringLiteral("Remove"));
        QVERIFY(remove && remove->isEnabled());
        remove->click();

        QCOMPARE(defaultText, QStringLiteral("Cancel"));
        QCOMPARE(dlg.entries().size(), 2);
        QCOMPARE(changed.count(), 0);
    }

    void removeConfirmedDeletesTheSelectedNet()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        QSignalSpy changed(&store.service, &NetScheduleService::changed);
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        dlg.findChild<QTableWidget*>()->setCurrentCell(0, 1);

        onNextModal([](QWidget* modal) {
            auto* confirm = modal->findChild<QPushButton*>(QStringLiteral("netRemoveConfirm"));
            QVERIFY(confirm);
            confirm->click();
        });
        QPushButton* remove = buttonByText(dlg, QStringLiteral("Remove"));
        QVERIFY(remove && remove->isEnabled());
        remove->click();

        QCOMPARE(dlg.entries().size(), 1);
        QCOMPARE(dlg.entries().constFirst().id, QStringLiteral("net-off"));
        QCOMPARE(changed.count(), 1);
    }

    // Return in the Import box takes Skip existing: a net already in the
    // schedule keeps its fields, and only the new one is added.
    void importDefaultsToSkipExisting()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QList<NetEntry> incoming = twoNets();
        incoming[0].name = QStringLiteral("Renamed by the import");
        incoming[1].id = QStringLiteral("net-new");
        const QString path = dir.filePath(QStringLiteral("nets.json"));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(NetScheduleStore::serialize({incoming[0], incoming[1]}));
        }

        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));

        bool sawPicker = false;
        QString defaultText;
        onNextModal([&](QWidget* modal) {
            auto* picker = qobject_cast<QFileDialog*>(modal);
            QVERIFY(picker);
            sawPicker = true;
            onNextModal([&defaultText](QWidget* next) {
                auto* box = qobject_cast<CanonMessageBox*>(next);
                QVERIFY(box);
                for (QPushButton* b : box->findChildren<QPushButton*>()) {
                    if (b->isDefault())
                        defaultText = b->text();
                }
                QTest::keyClick(box, Qt::Key_Return);
            });
            // The picker reads its answer from the file-name field; selectFile()
            // can lose to the directory model still loading on macOS.
            auto* nameField = picker->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
            QVERIFY(nameField);
            nameField->setText(path);
            static_cast<QDialog*>(picker)->accept();
        });
        QPushButton* import = buttonByText(dlg, QStringLiteral("Import…"));
        QVERIFY(import);
        import->click();

        QVERIFY(sawPicker);
        QCOMPARE(defaultText, QStringLiteral("Skip existing"));
        QCOMPARE(dlg.entries().size(), 3);
        QCOMPARE(dlg.entries().at(0).name, QStringLiteral("Tuesday 20 m Net"));
        QCOMPARE(dlg.entries().at(2).id, QStringLiteral("net-new"));
    }

    void enabledColumnSpeaksBothStates()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        auto* table = dlg.findChild<QTableWidget*>();
        auto* iface = QAccessible::queryAccessibleInterface(table);
        QVERIFY(iface && iface->tableInterface());
        for (int row : {0, 1}) {
            auto* cell = iface->tableInterface()->cellAt(row, 0);
            QVERIFY(cell);
            QCOMPARE(cell->text(QAccessible::Name), row == 0 ? QStringLiteral("Yes") : QStringLiteral("No"));
        }
    }

    void reminderGlyphFollowsFont_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("expected");
        QTest::newRow("missing") << QStringLiteral("/third_party/inter/Inter-Regular.ttf") << QStringLiteral("Net");
        QTest::newRow("available") << QStringLiteral("/tools/docs/pdf/fonts/NotoSansSymbols2-Regular.ttf") << QStringLiteral("📻");
    }

    void reminderGlyphFollowsFont()
    {
        QFETCH(QString, path);
        QFETCH(QString, expected);
        const int id = QFontDatabase::addApplicationFont(QStringLiteral(AETHER_SOURCE_DIR) + path);
        QVERIFY(id >= 0);
        const QFont saved = QApplication::font();
        const auto restore = qScopeGuard([&] {
            QApplication::setFont(saved);
            QFontDatabase::removeApplicationFont(id);
        });
        QFont font(QFontDatabase::applicationFontFamilies(id).first());
        font.setStyleStrategy(QFont::NoFontMerging);
        QApplication::setFont(font);
        NetReminderBanner banner;
        auto* label = banner.findChild<QLabel*>(QStringLiteral("netReminderGlyph"));
        QVERIFY(label);
        QCOMPARE(label->text(), expected);
        auto* close = makeCanonCloseButton(&banner);
        QCOMPARE(close->accessibleName(), QStringLiteral("Close"));
        QCOMPARE(close->text(), expected == QStringLiteral("Net") ? QStringLiteral("×") : QStringLiteral("✕"));
    }

    void reminderUsesThemeAndExplainsDisabledTune()
    {
        NetReminderBanner banner;
        banner.showReminder("net", "Reminder", "Detail", false);
        auto* tune = banner.findChild<QPushButton*>(QStringLiteral("NetReminderTune"));
        QVERIFY(tune);
        QCOMPARE(tune->accessibleDescription(), QStringLiteral("Connect a radio to tune to this net"));
        auto& theme = ThemeManager::instance();
        bool sawHeadline = false;
        for (auto* label : banner.findChildren<QLabel*>()) {
            if (label->text() == QStringLiteral("Reminder")) {
                label->ensurePolished();
                QCOMPARE(label->palette().color(QPalette::WindowText),
                         theme.color(label, QStringLiteral("color.text.primary")));
                sawHeadline = true;
            }
        }
        QVERIFY(sawHeadline);
        banner.showReminder("net", "Reminder", "Detail", true);
        QVERIFY(tune->accessibleDescription().isEmpty());
    }

    // A disabled net's muted ink follows a theme change.
    void disabledRowFollowsTheTheme()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        auto* table = dlg.findChild<QTableWidget*>();
        const QColor fresh(0x12, 0x34, 0x56);
        ThemeManager::instance().setColor(QStringLiteral("color.canon.muted"), fresh);
        QCOMPARE(table->item(1, 1)->foreground().color(), fresh);
        QVERIFY(table->item(0, 1)->foreground().color() != fresh);
    }

    // The Add / Edit editor is a canon dialog whose OK takes Return.
    void editorIsACanonDialogWithOkDefault()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));

        bool sawEditor = false;
        bool okDefault = false;
        onNextModal([&](QWidget* modal) {
            sawEditor = qobject_cast<CanonWindow*>(modal)
                && modal->windowTitle() == QStringLiteral("Add Net");
            if (auto* ok = buttonByText(*modal, QStringLiteral("OK")))
                okDefault = ok->isDefault();
            qobject_cast<QDialog*>(modal)->reject();
        });
        QPushButton* add = buttonByText(dlg, QStringLiteral("Add…"));
        QVERIFY(add);
        add->click();

        QVERIFY(sawEditor);
        QVERIFY(okDefault);
        QCOMPARE(dlg.entries().size(), 2);
    }

    // A new net defaults to the system zone, or to Etc/UTC when the system
    // zone is a name for UTC or one the schedule cannot save. The list starts
    // with that default, then Etc/UTC; every zone is listed once, and every
    // open lists the same zones. TZ steers the system zone only on Linux.
    void editorZoneListStartsWithTheDefault_data()
    {
        QTest::addColumn<QByteArray>("tz");
        QTest::addColumn<QString>("expected");
        QTest::newRow("inherited") << QByteArray() << QString();
        QTest::newRow("local zone") << QByteArray("America/Chicago")
                                    << QStringLiteral("America/Chicago");
        QTest::newRow("Etc/UTC") << QByteArray("Etc/UTC") << QStringLiteral("Etc/UTC");
        QTest::newRow("UTC") << QByteArray("UTC") << QStringLiteral("Etc/UTC");
        QTest::newRow("unsaveable") << QByteArray("Nowhere/Invalid") << QStringLiteral("Etc/UTC");
    }

    void editorZoneListStartsWithTheDefault()
    {
        QFETCH(QByteArray, tz);
        QFETCH(QString, expected);
#ifndef Q_OS_LINUX
        if (!tz.isEmpty())
            QSKIP("TZ selects the system zone only on Linux");
#endif
        const bool hadTz = qEnvironmentVariableIsSet("TZ");
        const QByteArray oldTz = qgetenv("TZ");
        const auto restoreTz = qScopeGuard([hadTz, oldTz] {
            if (hadTz)
                qputenv("TZ", oldTz);
            else
                qunsetenv("TZ");
        });
        if (!tz.isEmpty())
            qputenv("TZ", tz);

        const QByteArray systemId = QTimeZone::systemTimeZoneId();
        const QString utc = QStringLiteral("Etc/UTC");
        if (expected.isEmpty()) {
            expected = QTimeZone::isTimeZoneIdAvailable(systemId)
                    && !QTimeZone(systemId).hasAlternativeName("Etc/UTC")
                ? QString::fromUtf8(systemId) : utc;
        }

        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        QPushButton* add = buttonByText(dlg, QStringLiteral("Add…"));
        QVERIFY(add);

        QList<QStringList> opens;
        QStringList selected;
        for (int i = 0; i < 2; ++i) {
            const bool accept = i == 1;
            onNextModal([&](QWidget* modal) {
                auto* zone = modal->findChild<QComboBox*>(QStringLiteral("netEditorTimeZone"));
                if (!zone)
                    return;
                QStringList rows;
                for (int row = 0; row < zone->count(); ++row)
                    rows << zone->itemText(row);
                opens << rows;
                selected << zone->currentText();
                if (accept) {
                    if (QPushButton* ok = buttonByText(*modal, QStringLiteral("OK")))
                        ok->click();
                }
            });
            add->click();
        }

        QCOMPARE(opens.size(), 2);
        const QStringList& rows = opens.first();
        QVERIFY(rows.size() > 2);
        QCOMPARE(rows.at(0), expected);
        if (expected != utc)
            QCOMPARE(rows.at(1), utc);
        QCOMPARE(QSet<QString>(rows.cbegin(), rows.cend()).size(), rows.size());
        if (expected == utc && !systemId.isEmpty() && systemId != "Etc/UTC")
            QVERIFY(!rows.mid(0, 2).contains(QString::fromUtf8(systemId)));
        QCOMPARE(opens.at(1), rows);
        QCOMPARE(selected, QStringList({expected, expected}));

        QString savedZone;
        for (const NetEntry& entry : store.service.entries()) {
            if (entry.name == QStringLiteral("Unnamed Net"))
                savedZone = entry.timezone;
        }
        QCOMPARE(savedZone, expected);
    }

    // Dismiss closes the reminder without tuning, and a disabled Tune Now
    // gives its reason on the accessible channel as well as the tooltip.
    void reminderBannerTuneReasonAndDismiss()
    {
        QWidget host;
        host.resize(800, 600);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        NetReminderBanner banner(&host);
        QSignalSpy tune(&banner, &NetReminderBanner::tuneRequested);

        banner.showReminder(QStringLiteral("net-a"), QStringLiteral("Net starts in 10 min"),
                            QStringLiteral("14.250 MHz · USB"), false);
        auto* tuneButton = banner.findChild<QPushButton*>(QStringLiteral("NetReminderTune"));
        QVERIFY(tuneButton);
        QVERIFY(!tuneButton->isEnabled());
        QVERIFY(!tuneButton->toolTip().isEmpty());
        QCOMPARE(tuneButton->accessibleDescription(), tuneButton->toolTip());
        QPushButton* dismiss = buttonByText(banner, QStringLiteral("Dismiss"));
        QVERIFY(dismiss);
        dismiss->click();
        QVERIFY(!banner.isVisible());
        QCOMPARE(tune.count(), 0);

        banner.showReminder(QStringLiteral("net-b"), QStringLiteral("Net starts now"),
                            QStringLiteral("14.250 MHz · USB"), true);
        QVERIFY(tuneButton->isEnabled());
        QVERIFY(tuneButton->toolTip().isEmpty());
        QVERIFY(tuneButton->accessibleDescription().isEmpty());
        tuneButton->click();
        QVERIFY(!banner.isVisible());
        QCOMPARE(tune.count(), 1);
        QCOMPARE(tune.at(0).at(0).toString(), QStringLiteral("net-b"));
    }

    // A spin box's text sits as far in from its border as a line edit's does.
    void editorSpinTextIsInset()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));

        QStringList flush;
        int checked = 0;
        onNextModal([&](QWidget* modal) {
            for (auto* spin : modal->findChildren<QAbstractSpinBox*>()) {
                auto* editor = spin->findChild<QLineEdit*>();
                if (!editor)
                    continue;
                ++checked;
                if (editor->x() + editor->textMargins().left() < 12)
                    flush << spin->metaObject()->className();
            }
            qobject_cast<QDialog*>(modal)->reject();
        });
        QPushButton* add = buttonByText(dlg, QStringLiteral("Add…"));
        QVERIFY(add);
        add->click();

        QVERIFY(checked >= 6);
        QVERIFY2(flush.isEmpty(), qPrintable(flush.join(QStringLiteral(", "))));
    }

    // A field's standard right-click menu is a child of the field, so the
    // canon sheet's transparent-everything rule reaches it unless QMenu gets
    // its panel back.
    void editorFieldMenuIsOpaque()
    {
        TestSchedule store;
        NetSchedulerDialog dlg(store.service, [] { return MemoryEntry{}; });
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));

        bool sawField = false;
        bool parentedInside = false;
        int alpha = -1;
        onNextModal([&](QWidget* modal) {
            auto* canon = qobject_cast<CanonWindow*>(modal);
            const QList<QLineEdit*> edits = canon
                ? canon->bodyWidget()->findChildren<QLineEdit*>()
                : QList<QLineEdit*>{};
            if (!edits.isEmpty()) {
                sawField = true;
                QMenu* menu = edits.first()->createStandardContextMenu();
                parentedInside = menu->parentWidget() == edits.first();
                menu->popup(modal->mapToGlobal(QPoint(40, 40)));
                QTest::qWait(100);
                const QImage image = menu->grab().toImage();
                if (!image.isNull())
                    alpha = qAlpha(image.pixel(image.width() / 2, image.height() / 2));
                menu->close();
                delete menu;
            }
            qobject_cast<QDialog*>(modal)->reject();
        });
        QPushButton* add = buttonByText(dlg, QStringLiteral("Add…"));
        QVERIFY(add);
        add->click();

        QVERIFY(sawField);
        QVERIFY(parentedInside);
        QCOMPARE(alpha, 255);
    }

    // MainWindow opens the window with WA_DeleteOnClose. Every way out
    // destroys it, Esc included (QDialog::done() closes, it does not only
    // hide), so the next open starts from the schedule MainWindow passes in.
    void everyCloseDestroysTheWindow_data()
    {
        QTest::addColumn<int>("path");
        QTest::newRow("Esc") << 0;
        QTest::newRow("Ctrl+W / Cmd+W") << 1;
        QTest::newRow("corner close button") << 2;
    }

    void everyCloseDestroysTheWindow()
    {
        QFETCH(int, path);
        TestSchedule store;
        QPointer<NetSchedulerDialog> dlg =
            new NetSchedulerDialog(store.service, [] { return MemoryEntry{}; });
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        QVERIFY(QTest::qWaitForWindowExposed(dlg));
        // The close shortcut is window-scoped, so it needs the window active.
        // A desktop session can refuse the activation; offscreen (ctest) never does.
        if (path == 1) {
            dlg->activateWindow();
            if (!QTest::qWaitForWindowActive(dlg)) {
                delete dlg.data();
                QSKIP("the window system did not activate the window");
            }
        }
        if (path == 0)
            QTest::keyClick(dlg, Qt::Key_Escape);
        else if (path == 1)
            QTest::keySequence(dlg, QKeySequence::Close);
        else
            dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const bool destroyed = dlg.isNull();
        delete dlg.data();
        QVERIFY(destroyed);
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("net-scheduler-dialog"));
    if (!profile.isValid()) {
        return 1;
    }
    // The Import case drives Qt's own file picker; a native one runs outside
    // the event loop the test can reach.
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    AppSettings::instance().load();
    NetSchedulerDialogTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "net_scheduler_dialog_test.moc"
