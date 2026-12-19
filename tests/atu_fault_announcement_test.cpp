#include "TestWindowActivation.h"
#include "core/backends/TransmitDelta.h"
#include "gui/StatusBarMessageOverlay.h"
#include "models/TransmitModel.h"

#include <QAccessible>
#include <QApplication>
#include <QLineEdit>
#include <QMainWindow>
#include <QScopeGuard>
#include <QStatusBar>
#include <QTest>

#include <iostream>

namespace {

using Politeness = QAccessible::AnnouncementPoliteness;
QList<QPair<QString, Politeness>> announcements;

void recordAnnouncement(QAccessibleEvent* event)
{
    if (event->type() == QAccessible::Announcement) {
        const auto* announcement = static_cast<const QAccessibleAnnouncementEvent*>(event);
        announcements.append({announcement->message(), announcement->politeness()});
    }
}

bool expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
    }
    return condition;
}

} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    const bool wasActive = QAccessible::isActive();
    const auto previousHandler = QAccessible::installUpdateHandler(recordAnnouncement);
    const auto restoreAccessibility = qScopeGuard([&] {
        QAccessible::installUpdateHandler(previousHandler);
        QAccessible::setActive(wasActive);
    });
    QAccessible::setActive(true);
    if (!QAccessible::isActive()) {
        std::cerr << "SKIP: this platform has no live accessibility backend\n";
        return 77;
    }

    QMainWindow window;
    auto* editor = new QLineEdit(&window);
    window.setCentralWidget(editor);
    QStatusBar* bar = window.statusBar();
    AetherSDR::StatusBarMessageOverlay notice(bar, editor);
    AetherSDR::TransmitModel transmitter;
    QObject::connect(&transmitter, &AetherSDR::TransmitModel::atuTuneFailed,
                     &notice, [&notice](AetherSDR::ATUStatus, const QString& detail) {
        notice.showFaultMessage(QStringLiteral("ATU Tune Failed - %1").arg(detail), 5000);
    });
    window.show();
    bar->hide();
    activateForTest(window);
    editor->setFocus();
    QCoreApplication::processEvents();

    AetherSDR::TransmitDelta status;
    status.atuStatusRaw = QStringLiteral("TUNE_IN_PROGRESS");
    transmitter.applyChanges(status);
    status.atuStatusRaw = QStringLiteral("TUNE_FAIL");
    transmitter.applyChanges(status);
    const QString first = QStringLiteral("ATU Tune Failed - ATU tune failed to find a match.");
    bool passed = expect(editor->hasFocus() && !notice.isVisible() && bar->currentMessage() == first,
                         "fault text is available under the hidden bar and the editor keeps focus");
    passed &= expect(announcements == decltype(announcements){{first, Politeness::Assertive}},
                     "the tune fault is announced assertively before returning to the event loop");

    transmitter.applyChanges(status);
    notice.showFaultMessage(first, 5000);
    QTest::qWait(150);
    passed &= expect(announcements.size() == 1, "duplicate active faults stay quiet");

    bar->clearMessage();
    status.atuStatusRaw = QStringLiteral("TUNE_IN_PROGRESS");
    transmitter.applyChanges(status);
    status.atuStatusRaw = QStringLiteral("TUNE_FAIL_BYPASS");
    transmitter.applyChanges(status);
    passed &= expect(announcements.size() == 2 && announcements.constLast().second == Politeness::Assertive,
                     "a new bypass fault is announced independently");

    announcements.clear();
    bar->showMessage(QStringLiteral("Saved"));
    passed &= expect(QTest::qWaitFor([&] { return announcements.size() == 1; })
                        && announcements.constLast() == qMakePair(QStringLiteral("Saved"), Politeness::Polite),
                     "routine messages still use the polite announcement timer");
    return passed ? 0 : 1;
}
