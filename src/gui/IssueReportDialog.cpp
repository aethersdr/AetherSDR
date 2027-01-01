#include "IssueReportDialog.h"

#include "CanonIndicators.h"
#include "CanonMessageBox.h"
#include "CanonScrollBarStyle.h"
#include "FramelessResizer.h"
#include "ModemChrome.h"
#include "ScopedChildWidget.h"
#include "core/ExternalFilePath.h"
#include "core/IssueReport.h"
#include "core/ThemeManager.h"

#include <QAccessible>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>

#include <utility>

namespace AetherSDR {

namespace {

// What the shared canon dialog sheet leaves out: the report field and its
// right-click menu, the text inks and the outlined Submit button.
constexpr const char* kIssueRules = R"(
QLabel#issueReportSteps {
    color: {{color.canon.inkSoft}};
}
QLabel#issueReportStatus {
    color: {{color.canon.ink}};
}
QPlainTextEdit {
    color: {{color.canon.ink}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
    selection-background-color: {{color.canon.control}};
    selection-color: {{color.canon.ink}};
}
QPushButton#issueReportSubmit {
    color: {{color.canon.cyan}};
    border-color: {{color.canon.cyan}};
}
QMenu {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.lineHi}};
}
QMenu::item {
    padding: 4px 18px;
}
QMenu::item:selected {
    color: {{color.canon.keyOnInk|color.canon.onAccent}};
    background: {{color.canon.tabOn|color.canon.cyan}};
}
QMenu::item:disabled {
    color: {{color.control.unavailable}};
}
)";

QString aiPrompt(const SupportBundle::RadioInfo& radio)
{
#if defined(Q_OS_MACOS)
    const QString os = QStringLiteral("macOS");
#elif defined(Q_OS_WIN)
    const QString os = QStringLiteral("Windows");
#else
    const QString os = QStringLiteral("Linux");
#endif
    const QString radioText = radio.connected
        ? QStringLiteral("%1 fw %2").arg(radio.model, radio.firmware)
        : QStringLiteral("not connected");

    static const QString kPromptTemplate = QString::fromUtf8(
        "I'm experiencing an issue with AetherSDR, a Linux/macOS/Windows SDR client\n"
        "for FlexRadio transceivers (https://github.com/aethersdr/AetherSDR).\n\n"
        "My system:\n"
        "- AetherSDR version: %1\n"
        "- Qt version: %2\n"
        "- OS: %3\n"
        "- Radio: %4\n\n"
        "Before writing the bug report, please read the AetherSDR project context at\n"
        "https://raw.githubusercontent.com/aethersdr/AetherSDR/main/AGENTS.md\n"
        "for architecture overview, data flow, protocol details, and known issues.\n\n"
        "Based on my description below, write a complete GitHub bug report.\n"
        "Do NOT ask me follow-up questions — just write the best report you can\n"
        "from what I've provided. Output it in one response, ready to paste.\n"
        "Use GitHub-flavored Markdown formatting (headers, code blocks, bullet points).\n"
        "Leave out radio, OS and version sections: AetherSDR adds them to the report.\n\n"
        "Format it as:\n"
        "### Title: (short, descriptive)\n"
        "### What happened?\n"
        "(expand on my description with clear, specific language)\n"
        "### What did you expect?\n"
        "(infer the expected behavior from context)\n"
        "### Steps to reproduce\n"
        "(numbered steps based on my description)\n"
        "### Developer Notes\n"
        "(After reviewing the codebase, suggest which source files and functions\n"
        "are most likely involved, what logging categories to enable in\n"
        "Help → Support & Diagnostics to capture diagnostic data, and any potential\n"
        "root causes based on the code architecture. Reference specific file paths\n"
        "and line numbers where possible.)\n\n"
        "Here is my issue:\n\n"
        "[Describe what went wrong — for example: \"The waterfall freezes after\n"
        "about 10 minutes\" or \"Audio cuts out when I switch bands\"]");

    return kPromptTemplate.arg(QCoreApplication::applicationVersion(),
                               QString::fromLatin1(qVersion()), os, radioText);
}

} // namespace

IssueReportDialog::IssueReportDialog(Hooks hooks, QWidget* parent)
    : CanonWindow(QStringLiteral("AI-Assisted Bug Report"), parent)
    , m_hooks(std::move(hooks))
{
    setObjectName(QStringLiteral("IssueReportDialog"));
    theme::setContainer(this, QStringLiteral("canon/support"));
    // Submitting opens a browser: only a deliberate press does it.
    setReturnClicksDefault(false);
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] {
        return ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon)
             + canonScrollBarRules() + QString::fromLatin1(kIssueRules);
    });
    buildUI();
}

void IssueReportDialog::buildUI()
{
    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(18, 14, 18, 16);
    root->setSpacing(10);
    root->addWidget(makeCanonHeader(QStringLiteral("AI-Assisted Bug Report")));

    auto* steps = new QLabel(QStringLiteral(
        "<ol>"
        "<li><b>Choose your AI.</b> This copies a prompt with your system info.</li>"
        "<li><b>Paste the prompt</b> into the AI and describe what happened.</li>"
        "<li><b>Paste the AI's report</b> below and click <b>Submit Bug Report</b>. "
        "GitHub and your support bundle folder (logs + settings) open.</li>"
        "<li><b>Drag the bundle .zip</b> onto the large text box on the GitHub page, "
        "or click <i>Paste, drop, or click to add files</i> below it.</li>"
        "</ol>"));
    steps->setObjectName(QStringLiteral("issueReportSteps"));
    steps->setTextFormat(Qt::RichText);
    steps->setWordWrap(true);
    root->addWidget(steps);

    struct Provider { const char* name; const char* url; };
    static constexpr Provider kProviders[] = {
        {"Claude",     "https://claude.ai/new"},
        {"ChatGPT",    "https://chat.openai.com/"},
        {"Gemini",     "https://gemini.google.com/"},
        {"Grok",       "https://grok.x.ai/"},
        {"Perplexity", "https://www.perplexity.ai/"},
    };
    auto* aiRow = new QHBoxLayout;
    aiRow->setSpacing(8);
    for (const Provider& p : kProviders) {
        const QString name = QString::fromLatin1(p.name);
        const QUrl url(QString::fromLatin1(p.url));
        auto* button = new QPushButton(name);
        button->setObjectName(QStringLiteral("issueReportAi") + name);
        button->setAccessibleDescription(
            QStringLiteral("Copies the prompt to your clipboard and opens %1 in your browser")
                .arg(name));
        connect(button, &QPushButton::clicked, this, [this, name, url] { openAi(name, url); });
        aiRow->addWidget(button);
    }
    aiRow->addStretch(1);
    root->addLayout(aiRow);

    auto* caption = new QLabel(QStringLiteral("AI's report, or your own description:"));
    caption->setWordWrap(true);
    root->addWidget(caption);

    m_report = new QPlainTextEdit;
    m_report->setObjectName(QStringLiteral("issueReportText"));
    m_report->setAccessibleName(QStringLiteral("Bug report text"));
    m_report->setTabChangesFocus(true);
    m_report->setMinimumHeight(110);
    caption->setBuddy(m_report);
    root->addWidget(m_report, 1);

    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("issueReportStatus"));
    m_status->setTextFormat(Qt::PlainText);   // carries a file name
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status->hide();
    root->addWidget(m_status);

    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(8);
    buttons->addStretch(1);
    auto* submitButton = new QPushButton(QStringLiteral("Submit Bug Report"));
    submitButton->setObjectName(QStringLiteral("issueReportSubmit"));
    submitButton->setAccessibleDescription(QStringLiteral(
        "Opens a pre-filled GitHub issue in your browser and the folder with your support bundle"));
    connect(submitButton, &QPushButton::clicked, this, &IssueReportDialog::submit);
    buttons->addWidget(submitButton);
    root->addLayout(buttons);

    setMinimumWidth(620);
    resize(660, 560);
}

// A window's own minimum ignores height-for-width, so wrapped text would be cut
// off when the status appears or the window is made small. Track it here.
void IssueReportDialog::fitHeight()
{
    if (QLayout* layout = bodyWidget()->layout()) {
        layout->activate();
        setMinimumHeight(layout->totalMinimumHeightForWidth(width() - 2 * kInset) + 2 * kInset);
    }
}

void IssueReportDialog::resizeEvent(QResizeEvent* event)
{
    CanonWindow::resizeEvent(event);
    fitHeight();
}

void IssueReportDialog::openAi(const QString& name, const QUrl& url)
{
    QApplication::clipboard()->setText(aiPrompt(m_hooks.radioInfo()));
    if (m_hooks.openUrl(url)) {
        showStatus(QStringLiteral("Prompt copied to your clipboard. Paste it into %1, describe "
                                  "your issue, then paste its report above and click Submit Bug "
                                  "Report.").arg(name));
    } else {
        showStatus(QStringLiteral("Prompt copied to your clipboard, but your browser could not be "
                                  "opened. Go to %1 and paste it there.").arg(url.toString()));
    }
}

void IssueReportDialog::submit()
{
    const SupportBundle::RadioInfo radio = m_hooks.radioInfo();

    // One bundle per window. Made here rather than on opening, so it holds the
    // logs of a problem reproduced meanwhile, and none is left by just looking.
    if (m_bundlePath.isEmpty() || !QFileInfo::exists(m_bundlePath))
        m_bundlePath = m_hooks.createBundle(radio);

    const IssueSubmission issue =
        prepareIssueSubmission(SupportBundle::collectSystemInfo(), radio,
                               m_hooks.logTail(), m_report->toPlainText());
    // Set only when the link cannot carry the report; it includes the pasted text.
    if (!issue.clipboardText.isEmpty())
        QApplication::clipboard()->setText(issue.clipboardText);

    QStringList status;
    if (!m_hooks.openUrl(issue.url)) {
        status << QStringLiteral("Your browser could not be opened. File the report at "
                                 "https://github.com/aethersdr/AetherSDR/issues/new instead.");
        if (!issue.clipboardText.isEmpty())
            status << QStringLiteral("The report is on your clipboard: paste it there.");
    } else if (!issue.clipboardText.isEmpty()) {
        status << QStringLiteral("GitHub is open in your browser. The report was too long for the "
                                 "link, so it is on your clipboard: paste it there.");
    } else {
        status << QStringLiteral("GitHub is open in your browser with the report filled in. "
                                 "Check it before you submit it.");
    }

    if (m_bundlePath.isEmpty()) {
        status << QStringLiteral("The support bundle could not be created. Attach your log file "
                                 "instead: Help → Support & Diagnostics… → Open Log Folder.");
    } else {
        const QFileInfo bundle(ExternalFilePath::resolve(m_bundlePath));
        m_hooks.openUrl(QUrl::fromLocalFile(bundle.absolutePath()));
        status << QStringLiteral("Drag %1 onto the large text box on the "
                                 "GitHub page, or click \"Paste, drop, or click to add files\" "
                                 "below it.").arg(bundle.fileName());
    }
    showStatus(status.join(QLatin1Char('\n')));
}

void IssueReportDialog::reject()
{
    if (!m_report->toPlainText().trimmed().isEmpty() && !confirmDiscard())
        return;
    CanonWindow::reject();
}

bool IssueReportDialog::confirmDiscard()
{
    const QPointer<IssueReportDialog> self(this);
    ScopedChildWidget<CanonMessageBox> boxOwner(
        QStringLiteral("Close the bug report?"),
        QStringLiteral("The text in the report field will be lost."), this);
    CanonMessageBox& box = *boxOwner.get();
    box.setObjectName(QStringLiteral("issueReportDiscard"));
    // Return keeps the text; discarding it takes a click.
    box.setDefaultButton(box.addButton(QStringLiteral("Cancel"), CanonMessageBox::Role::Reject));
    QPushButton* discard =
        box.addButton(QStringLiteral("Discard"), CanonMessageBox::Role::Destructive);
    box.exec();
    return self && boxOwner && box.clickedButton() == discard;
}

void IssueReportDialog::showStatus(const QString& text)
{
    m_status->setText(text);
    m_status->show();
    fitHeight();
    QAccessibleAnnouncementEvent event(m_status, text);
    QAccessible::updateAccessibility(&event);
}

} // namespace AetherSDR
