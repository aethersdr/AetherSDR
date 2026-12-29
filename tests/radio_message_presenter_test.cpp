#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/FramelessMessageBox.h"
#include "gui/RadioMessagePresenter.h"

#include <QAbstractButton>
#include <QApplication>
#include <QEvent>
#include <QMainWindow>
#include <QStatusBar>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <chrono>
#include <cstdio>

using namespace AetherSDR;
using namespace std::chrono_literals;

namespace {

int g_failures = 0;
bool g_nestedLoop = false;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) {
        ++g_failures;
    }
}

class ShowCounter : public QObject {
public:
    int shows{0};

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Show) {
            ++shows;
        }
        return QObject::eventFilter(watched, event);
    }
};

QString expectedTitle(const char* title)
{
#ifdef Q_OS_MACOS
    Q_UNUSED(title);
    return QString();
#else
    return QString::fromUtf8(title);
#endif
}

QList<QMessageBox*> visibleBoxes()
{
    QList<QMessageBox*> boxes;
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        auto* box = qobject_cast<QMessageBox*>(widget);
        if (box && box->isVisible()) {
            boxes.append(box);
        }
    }
    return boxes;
}

void dismissAll()
{
    while (!visibleBoxes().isEmpty()) {
        visibleBoxes().constFirst()->button(QMessageBox::Ok)->click();
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void testTunerNoticesUseTheStatusBar()
{
    QMainWindow window;
    window.show();
    RadioMessagePresenter presenter(&window);
    const QStringList notices{
        QStringLiteral("Untuned SWR above 3:1. ATU power limited to 250W."),
        QStringLiteral("ATU power limit cleared. Full power restored."),
    };
    for (const QString& notice : notices) {
        presenter.present(notice, MessageSeverity::Warning);
        check(visibleBoxes().isEmpty(), "a tuner power-limit notice opens no dialog");
        check(window.statusBar()->currentMessage() == notice,
              "a tuner power-limit notice reaches the status bar");
        dismissAll();
    }
}

void testOtherNoticesStillReachTheOperator()
{
    struct Case {
        const char* text;
        MessageSeverity severity;
        QMessageBox::Icon icon;
        const char* title;
    };
    const Case cases[] = {
        {"Untuned SWR above 3:1. ATU tune aborted.", MessageSeverity::Warning,
         QMessageBox::Warning, "Radio"},
        {"ATU power limit exceeded. Transmit stopped.", MessageSeverity::Warning,
         QMessageBox::Warning, "Radio"},
        {"Synthetic error", MessageSeverity::Error, QMessageBox::Critical, "Radio — Error"},
        {"ATU power limited to 250W.", MessageSeverity::Error, QMessageBox::Critical,
         "Radio — Error"},
        {"Synthetic fatal", MessageSeverity::Fatal, QMessageBox::Critical, "Radio — Fatal"},
    };
    for (const Case& c : cases) {
        QMainWindow window;
        window.show();
        RadioMessagePresenter presenter(&window);
        presenter.present(QString::fromUtf8(c.text), c.severity);
        const auto boxes = visibleBoxes();
        check(boxes.size() == 1 && boxes.constFirst()->text() == QString::fromUtf8(c.text)
                  && boxes.constFirst()->icon() == c.icon
                  && boxes.constFirst()->windowTitle() == expectedTitle(c.title)
                  && boxes.constFirst()->isModal(),
              c.text);
        dismissAll();
    }
}

void testInfoAndInterlockOpenNoDialog()
{
    QMainWindow window;
    window.show();
    RadioMessagePresenter presenter(&window);
    presenter.present(QStringLiteral("Client connected"), MessageSeverity::Info);
    check(visibleBoxes().isEmpty()
              && window.statusBar()->currentMessage() == QStringLiteral("Client connected"),
          "an Info message uses the status bar");
    presenter.present(QStringLiteral("Interlock is preventing transmit"), MessageSeverity::Error);
    check(visibleBoxes().isEmpty(), "an interlock message opens no dialog");
    dismissAll();
}

void testBurstSharesOneDialog()
{
    QMainWindow window;
    window.show();
    RadioMessagePresenter presenter(&window);
    int mostBoxes = 0;
    int delivered = 0;
    const auto deliver = [&](const QString& text, MessageSeverity severity) {
        QTimer::singleShot(0, &window, [&, text, severity] {
            QTimer::singleShot(0, &window, [&] {
                mostBoxes = qMax(mostBoxes, int(visibleBoxes().size()));
            });
            ++delivered;
            presenter.present(text, severity);
        });
    };
    deliver(QStringLiteral("synthetic warning one"), MessageSeverity::Warning);
    deliver(QStringLiteral("synthetic warning one"), MessageSeverity::Warning);
    deliver(QStringLiteral("synthetic error two"), MessageSeverity::Error);
    deliver(QStringLiteral("synthetic warning one"), MessageSeverity::Warning);
    deliver(QStringLiteral("synthetic warning three"), MessageSeverity::Warning);
    QTest::qWait(300);
    check(delivered == 5, "the whole burst is delivered");
    std::printf("       most dialogs at once: %d\n", mostBoxes);
    check(mostBoxes == 1, "a burst never shows more than one dialog");
    const auto boxes = visibleBoxes();
    check(!boxes.isEmpty()
              && boxes.constFirst()->text()
                  == QStringLiteral("synthetic warning one\n\nsynthetic error two\n\n"
                                    "synthetic warning three")
              && boxes.constFirst()->icon() == QMessageBox::Critical
              && boxes.constFirst()->windowTitle() == expectedTitle("Radio — Error"),
          "the dialog lists each distinct message once at the highest severity");
    if (!boxes.isEmpty()) {
        boxes.constFirst()->button(QMessageBox::Ok)->click();
    }
    check(visibleBoxes().isEmpty(), "one dismissal clears the burst");
    dismissAll();
}

void testRepeatAfterDismissal()
{
    const QString text = QStringLiteral("synthetic repeating warning");
    QMainWindow window;
    window.show();
    {
        RadioMessagePresenter presenter(&window, 1h);
        presenter.present(text, MessageSeverity::Warning);
        for (QMessageBox* box : visibleBoxes()) {
            box->button(QMessageBox::Ok)->click();
        }
        presenter.present(text, MessageSeverity::Warning);
        check(visibleBoxes().isEmpty() && window.statusBar()->currentMessage() == text,
              "a repeat right after dismissal goes to the status bar");
        presenter.present(QStringLiteral("a different warning"), MessageSeverity::Warning);
        check(visibleBoxes().size() == 1
                  && visibleBoxes().constFirst()->text() == QStringLiteral("a different warning"),
              "a different message right after dismissal opens its own dialog");
        dismissAll();
    }
    {
        RadioMessagePresenter presenter(&window, 0ms);
        presenter.present(text, MessageSeverity::Warning);
        dismissAll();
        presenter.present(text, MessageSeverity::Warning);
        check(visibleBoxes().size() == 1, "the same message opens a dialog again after the window");
        dismissAll();
    }
}

void testOngoingFaultReopensTheDialog()
{
    for (const MessageSeverity severity :
         {MessageSeverity::Warning, MessageSeverity::Error, MessageSeverity::Fatal}) {
        const QString text = QStringLiteral("synthetic ongoing message");
        const bool warning = severity == MessageSeverity::Warning;
        QMainWindow window;
        window.show();
        RadioMessagePresenter presenter(&window, 1000ms);
        presenter.present(text, severity);
        dismissAll();
        QTest::qWait(600);
        presenter.present(text, severity);
        check(visibleBoxes().isEmpty(), "a repeat inside the window opens no dialog");
        QTest::qWait(600);
        presenter.present(text, severity);
        check(visibleBoxes().isEmpty() == warning,
              warning ? "a warning that keeps repeating stays on the status bar"
                      : "an error or fatal that keeps repeating opens the dialog again");
        dismissAll();
    }
}

void testRepeatingWarningDoesNotHoldBackAnError()
{
    const QString warning = QStringLiteral("synthetic repeating warning");
    const QString error = QStringLiteral("synthetic ongoing error");
    QMainWindow window;
    window.show();
    RadioMessagePresenter presenter(&window, 1000ms);
    presenter.present(warning, MessageSeverity::Warning);
    presenter.present(error, MessageSeverity::Error);
    dismissAll();
    QTest::qWait(600);
    presenter.present(warning, MessageSeverity::Warning);
    QTest::qWait(600);
    presenter.present(warning, MessageSeverity::Warning);
    check(visibleBoxes().isEmpty(), "the warning keeps repeating on the status bar");
    presenter.present(error, MessageSeverity::Error);
    check(visibleBoxes().size() == 1 && visibleBoxes().constFirst()->text() == error,
          "a repeating warning does not hold back an ongoing error");
    dismissAll();
}

void testLongListStaysBounded()
{
    QMainWindow window;
    window.show();
    RadioMessagePresenter presenter(&window);
    presenter.present(QStringLiteral("synthetic fatal"), MessageSeverity::Fatal);
    for (int i = 1; i <= 20; ++i) {
        presenter.present(QStringLiteral("synthetic warning %1").arg(i), MessageSeverity::Warning);
    }
    const auto boxes = visibleBoxes();
    const QStringList lines = boxes.isEmpty()
        ? QStringList() : boxes.constFirst()->text().split(QStringLiteral("\n\n"));
    check(boxes.size() == 1 && lines.size() == 9
              && lines.constFirst() == QStringLiteral("More messages are in the log.")
              && lines.at(1) == QStringLiteral("synthetic fatal")
              && lines.constLast() == QStringLiteral("synthetic warning 20"),
          "a long run keeps the worst and the newest messages in view");
    dismissAll();
}

void testWarningNeverReplacesAnError()
{
    QMainWindow window;
    window.show();
    RadioMessagePresenter presenter(&window);
    QStringList expected{QStringLiteral("More messages are in the log.")};
    for (int i = 1; i <= 8; ++i) {
        const QString text = QStringLiteral("synthetic error %1").arg(i);
        presenter.present(text, MessageSeverity::Error);
        expected.append(text);
    }
    presenter.present(QStringLiteral("late warning"), MessageSeverity::Warning);
    const auto boxes = visibleBoxes();
    check(boxes.size() == 1
              && boxes.constFirst()->text().split(QStringLiteral("\n\n")) == expected,
          "a full list of errors keeps every error when a warning arrives");
    if (!boxes.isEmpty()) {
        ShowCounter counter;
        boxes.constFirst()->installEventFilter(&counter);
        presenter.present(QStringLiteral("late warning"), MessageSeverity::Warning);
        check(counter.shows == 0, "a message the full list drops does not show the dialog again");
        presenter.present(QStringLiteral("late error"), MessageSeverity::Error);
        check(counter.shows == 1
                  && boxes.constFirst()->text().endsWith(QStringLiteral("late error")),
              "a message that changes the full list updates the dialog");
    }
    dismissAll();
}

}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("radio-message-presenter"));
    QApplication app(argc, argv);
    AppSettings::instance().load();
    QTimer watchdog;
    QObject::connect(&watchdog, &QTimer::timeout, [] {
        if (QThread::currentThread()->loopLevel() > 0) {
            g_nestedLoop = true;
            dismissAll();
        }
    });
    watchdog.start(100);
    testTunerNoticesUseTheStatusBar();
    testOtherNoticesStillReachTheOperator();
    testInfoAndInterlockOpenNoDialog();
    testBurstSharesOneDialog();
    testRepeatAfterDismissal();
    testOngoingFaultReopensTheDialog();
    testRepeatingWarningDoesNotHoldBackAnError();
    testLongListStaysBounded();
    testWarningNeverReplacesAnError();
    check(!g_nestedLoop, "no radio message starts a nested event loop");
    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
