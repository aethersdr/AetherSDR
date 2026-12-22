// Help → File an Issue (#8076): the window survives the round trip to an AI
// site, and only a button writes the clipboard or makes a support bundle. The
// browser, the bundle and the radio are stand-ins.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "gui/IssueReportDialog.h"

#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QList>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QUrlQuery>

#include <cstdio>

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
}

// With the longest status showing, wrapped text is never clipped.
void legible()
{
    auto& tm = ThemeManager::instance();
    const QString before = tm.activeTheme();
    for (const char* theme : {"Default Dark", "Default Light"}) {
        tm.setActiveTheme(QLatin1String(theme));
        Fake fake;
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
    legible();

    return g_failures ? 1 : 0;
}
