// Help → File an Issue (#8076): the window survives the round trip to an AI
// site, and only a button writes the clipboard or makes a support bundle. The
// browser, the bundle and the radio are stand-ins.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "gui/CanonMessageBox.h"
#include "gui/IssueReportDialog.h"

#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QList>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QUrlQuery>

#include <cstdio>
#include <utility>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool ok, const char* name)
{
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", name);
    g_failures += !ok;
}

struct Fake {
    QTemporaryDir dir;
    QList<QUrl> opened;
    int bundles{0};
    bool bundleFails{false};
    bool browserFails{false};

    IssueReportDialog::Hooks hooks()
    {
        IssueReportDialog::Hooks h;
        h.radioInfo = [] { return SupportBundle::RadioInfo{}; };
        h.logTail = [] { return QStringLiteral("log line"); };
        h.createBundle = [this](const SupportBundle::RadioInfo&) {
            ++bundles;
            if (bundleFails)
                return QString();
            const QString path = dir.filePath(QStringLiteral("support-bundle-%1.zip").arg(bundles));
            QFile f(path);
            return f.open(QIODevice::WriteOnly) ? path : QString();
        };
        h.openUrl = [this](const QUrl& url) {
            opened << url;
            return !browserFails;
        };
        return h;
    }
};

void press(IssueReportDialog& d, const char* name)
{
    auto* button = d.findChild<QPushButton*>(QLatin1String(name));
    check(button != nullptr, name);
    if (button)
        QTest::mouseClick(button, Qt::LeftButton);
}

QString body(const QUrl& url)
{
    return QUrlQuery(url).queryItemValue(QStringLiteral("body"), QUrl::FullyDecoded);
}

void roundTrip()
{
    QClipboard* clipboard = QApplication::clipboard();
    clipboard->setText(QStringLiteral("the user's own text"));

    Fake fake;
    IssueReportDialog d(fake.hooks());
    d.show();
    check(QTest::qWaitForWindowExposed(&d), "the window opens");
    check(!d.isModal(), "it is not modal");
    check(clipboard->text() == "the user's own text", "opening leaves the clipboard alone");
    check(fake.bundles == 0 && fake.opened.isEmpty(), "opening makes no bundle and opens nothing");

    auto* status = d.findChild<QLabel*>(QStringLiteral("issueReportStatus"));
    auto* text = d.findChild<QPlainTextEdit*>(QStringLiteral("issueReportText"));
    check(status && text, "the status line and report field exist");
    if (!status || !text)
        return;

    for (const char* ai : {"issueReportAiClaude", "issueReportAiChatGPT", "issueReportAiGemini",
                           "issueReportAiGrok", "issueReportAiPerplexity"}) {
        clipboard->clear();
        fake.opened.clear();
        press(d, ai);
        check(d.isVisible(), "an AI button keeps the window open");
        check(clipboard->text().contains("write a complete GitHub bug report"),
              "an AI button copies the prompt");
        check(fake.opened.size() == 1 && fake.opened.first().scheme() == "https",
              "an AI button opens one site");
    }
    check(fake.bundles == 0, "an AI button makes no bundle");
    check(status->isVisible() && status->text().contains("Submit Bug Report"),
          "the status says what to do next");

    clipboard->setText(QStringLiteral("AI output"));
    text->setPlainText(QStringLiteral("### Title: Audio stops\n### What happened?\nIt went quiet"));
    fake.opened.clear();
    press(d, "issueReportSubmit");
    check(d.isVisible(), "Submit keeps the window open");
    check(clipboard->text() == "AI output", "Submit leaves the clipboard alone when the link fits");
    check(fake.opened.size() == 2 && body(fake.opened.at(0)).contains("It went quiet"),
          "Submit opens GitHub with the pasted report");
    check(fake.opened.size() == 2 && fake.opened.at(1).isLocalFile(),
          "Submit opens the bundle's folder");
    check(status->text().contains("support-bundle-1.zip")
              && status->text().contains("large text box"),
          "the status names the bundle and where to drop it");

    press(d, "issueReportSubmit");
    check(fake.bundles == 1, "a second Submit reuses the bundle");

    text->setPlainText(QString(9000, QLatin1Char('y')));
    press(d, "issueReportSubmit");
    check(clipboard->text().contains(QString(9000, QLatin1Char('y'))),
          "a report too long for the link goes to the clipboard");
    check(status->text().contains("clipboard"), "and the status says so");
}

void failures()
{
    Fake fake;
    fake.bundleFails = true;
    fake.browserFails = true;
    IssueReportDialog d(fake.hooks());
    d.show();
    press(d, "issueReportSubmit");
    auto* status = d.findChild<QLabel*>(QStringLiteral("issueReportStatus"));
    check(status && status->text().contains("browser could not be opened")
              && status->text().contains("bundle could not be created"),
          "both failures are reported");
    check(fake.opened.size() == 1, "no folder is opened without a bundle");

    // The browser fails on a report too long for the link: the clipboard was
    // replaced, so the status has to say the report is on it.
    QClipboard* clipboard = QApplication::clipboard();
    clipboard->setText(QStringLiteral("the user's own text"));
    d.findChild<QPlainTextEdit*>()->setPlainText(QString(9000, QLatin1Char('y')));
    press(d, "issueReportSubmit");
    check(clipboard->text().contains(QString(9000, QLatin1Char('y'))),
          "the long report is on the clipboard");
    check(status && status->text().contains("browser could not be opened")
              && status->text().contains("The report is on your clipboard"),
          "a failed browser on a long report says the report is on the clipboard");
    d.findChild<QPlainTextEdit*>()->clear();
}

// Answers the discard question when it appears; records whether it did.
struct DiscardAnswer {
    QString button;
    bool asked{false};
    bool cancelDefault{false};
    QTimer driver;

    explicit DiscardAnswer(QString b) : button(std::move(b))
    {
        QObject::connect(&driver, &QTimer::timeout, [this] {
            for (QWidget* w : QApplication::topLevelWidgets()) {
                auto* box = qobject_cast<CanonMessageBox*>(w);
                if (!box || !box->isVisible()
                    || box->objectName() != QLatin1String("issueReportDiscard"))
                    continue;
                asked = true;
                for (QPushButton* b : box->findChildren<QPushButton*>()) {
                    if (b->isDefault())
                        cancelDefault = b->text() == QLatin1String("Cancel");
                }
                for (QPushButton* b : box->findChildren<QPushButton*>()) {
                    if (b->text() == button) {
                        b->click();
                        return;
                    }
                }
                box->close();
                return;
            }
        });
        driver.start(20);
    }
};

void closeVia(IssueReportDialog* d, int path)
{
    if (path == 0) {
        QTest::keyClick(d, Qt::Key_Escape);
    } else if (path == 1) {
        d->activateWindow();
        check(QTest::qWaitForWindowActive(d), "the window takes the focus");
        QTest::keySequence(d, QKeySequence::Close);
    } else {
        for (QToolButton* b : d->findChildren<QToolButton*>()) {
            if (b->accessibleName() == QLatin1String("Close"))
                QTest::mouseClick(b, Qt::LeftButton);
        }
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

// Closing over text asks first, on every close path; an empty field does not.
void closeAsks()
{
    QTimer::singleShot(20000, [] {
        while (QWidget* m = QApplication::activeModalWidget())
            m->close();
    });
    static const char* const kPaths[] = {"Esc", "Ctrl+W / Cmd+W", "the corner button"};
    for (int path = 0; path < 3; ++path) {
        Fake fake;
        QPointer<IssueReportDialog> d = new IssueReportDialog(fake.hooks());
        d->setAttribute(Qt::WA_DeleteOnClose);
        d->show();
        check(QTest::qWaitForWindowExposed(d), "the window opens");
        d->findChild<QPlainTextEdit*>()->setPlainText(QStringLiteral("### Title: pasted"));

        {
            DiscardAnswer cancel(QStringLiteral("Cancel"));
            closeVia(d, path);
            check(cancel.asked, qPrintable(QStringLiteral("%1 over text asks first").arg(kPaths[path])));
            check(cancel.cancelDefault, "Cancel is the default answer");
            check(!d.isNull() && d->isVisible()
                      && d->findChild<QPlainTextEdit*>()->toPlainText() == "### Title: pasted",
                  "Cancel keeps the window and its text");
        }
        if (d.isNull())
            continue;
        {
            DiscardAnswer discard(QStringLiteral("Discard"));
            closeVia(d, path);
            check(discard.asked && d.isNull(), "Discard closes the window");
        }
        delete d.data();
    }

    Fake fake;
    QPointer<IssueReportDialog> d = new IssueReportDialog(fake.hooks());
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->show();
    check(QTest::qWaitForWindowExposed(d), "the window opens");
    d->findChild<QPlainTextEdit*>()->setPlainText(QStringLiteral("  \n "));
    DiscardAnswer none(QStringLiteral("Cancel"));
    closeVia(d, 0);
    check(!none.asked && d.isNull(), "a blank field closes without asking");
    delete d.data();
}

// With the longest status showing, wrapped text is never clipped.
void legible()
{
    auto& tm = ThemeManager::instance();
    const QString before = tm.activeTheme();
    for (const char* theme : {"Default Dark", "Default Light"}) {
        tm.setActiveTheme(QLatin1String(theme));
        Fake fake;
        fake.browserFails = true;   // the longest status: no browser, report on the clipboard
        IssueReportDialog d(fake.hooks());
        d.show();
        check(QTest::qWaitForWindowExposed(&d), theme);
        d.findChild<QPlainTextEdit*>()->setPlainText(QString(9000, QLatin1Char('y')));
        press(d, "issueReportSubmit");
        d.resize(1, 1);
        QTest::qWait(50);
        bool ok = true;
        for (QLabel* l : d.bodyWidget()->findChildren<QLabel*>()) {
            if (l->isVisible() && l->wordWrap() && l->height() < l->heightForWidth(l->width())) {
                ok = false;
                std::printf("  %s h=%d need=%d\n", qPrintable(l->objectName()), l->height(),
                            l->heightForWidth(l->width()));
            }
        }
        check(ok, "every line of text is readable");
        check(d.height() <= 700, "the window fits a 768 px screen");
        const QString shots = qEnvironmentVariable("ISSUE_DIALOG_SHOTS");
        if (!shots.isEmpty())
            d.grab().save(shots + QLatin1Char('/') + QLatin1String(theme) + QLatin1String(".png"));
    }
    tm.setActiveTheme(before);
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile("issue-report-dialog");
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    AppSettings::instance().load();

    roundTrip();
    failures();
    closeAsks();
    legible();

    return g_failures ? 1 : 0;
}
