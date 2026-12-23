#include "RadioMessagePresenter.h"

#include "FramelessMessageBox.h"
#include "core/LogManager.h"

#include <QMainWindow>
#include <QStatusBar>
#include <QStringList>

#include <algorithm>
#include <utility>

namespace AetherSDR {

namespace {

constexpr int kStatusBarMessageMs = 5000;
constexpr qsizetype kMaximumDialogNotices = 8;

bool isTunerPowerLimitNotice(const QString& text)
{
    return text.contains(QStringLiteral("ATU power limited to"), Qt::CaseInsensitive)
        || text.contains(QStringLiteral("ATU power limit cleared"), Qt::CaseInsensitive);
}

}

RadioMessagePresenter::RadioMessagePresenter(QMainWindow* window,
                                             std::chrono::milliseconds repeatWindow)
    : QObject(window)
    , m_window(window)
    , m_repeatWindow(repeatWindow)
{
}

void RadioMessagePresenter::present(const QString& text, MessageSeverity severity)
{
    switch (severity) {
    case MessageSeverity::Info:
        qCInfo(lcGui) << "Radio M-message [Info]:" << text;
        showOnStatusBar(text);
        return;
    case MessageSeverity::Warning:
        qCWarning(lcGui) << "Radio M-message [Warning]:" << text;
        if (isTunerPowerLimitNotice(text)) {
            showOnStatusBar(text);
            return;
        }
        break;
    case MessageSeverity::Error:
        qCCritical(lcGui) << "Radio M-message [Error]:" << text;
        break;
    case MessageSeverity::Fatal:
        qCCritical(lcGui) << "Radio M-message [Fatal]:" << text;
        break;
    }
    if (text.contains(QStringLiteral("interlock"), Qt::CaseInsensitive)) {
        return;
    }
    showInDialog({text, severity});
}

void RadioMessagePresenter::showOnStatusBar(const QString& text)
{
    m_window->statusBar()->showMessage(text, kStatusBarMessageMs);
}

void RadioMessagePresenter::showInDialog(const Notice& notice)
{
    if (m_box) {
        if (m_notices.contains(notice)) {
            return;
        }
    } else {
        // An ongoing error or fatal opens the dialog again; a repeating warning does not.
        const bool warning = notice.severity == MessageSeverity::Warning;
        const QElapsedTimer& since = warning ? m_sinceWarningRepeat : m_sinceAcknowledged;
        if (m_notices.contains(notice) && since.durationElapsed() < m_repeatWindow) {
            if (warning) {
                m_sinceWarningRepeat.start();
            }
            showOnStatusBar(notice.text);
            return;
        }
        m_notices.clear();
        m_noticesDropped = false;
        m_box = new FramelessMessageBox(m_window);
        m_box->setObjectName(QStringLiteral("radioMessageDialog"));
        m_box->setAttribute(Qt::WA_DeleteOnClose);
        m_box->setModal(true);
        m_box->setTextFormat(Qt::PlainText);
        m_box->setStandardButtons(QMessageBox::Ok);
        connect(m_box, &QDialog::finished, this, [this] {
            m_box = nullptr;
            m_sinceAcknowledged.start();
            m_sinceWarningRepeat.start();
        });
    }

    const QList<Notice> listed = m_notices;
    const bool alreadyDropped = m_noticesDropped;
    m_notices.append(notice);
    if (m_notices.size() > kMaximumDialogNotices) {
        m_notices.erase(std::ranges::min_element(m_notices, {}, &Notice::severity));
        m_noticesDropped = true;
    }
    if (alreadyDropped && m_notices == listed) {
        return;
    }
    // FramelessMessageBox refreshes its title and margins only when shown.
    if (m_box->isVisible()) {
        m_box->hide();
    }

    const MessageSeverity severity =
        std::ranges::max_element(m_notices, {}, &Notice::severity)->severity;
    m_box->setIcon(severity == MessageSeverity::Warning ? QMessageBox::Warning
                                                        : QMessageBox::Critical);
    m_box->setWindowTitle(severity == MessageSeverity::Fatal ? tr("Radio — Fatal")
                          : severity == MessageSeverity::Error ? tr("Radio — Error")
                                                               : tr("Radio"));
    QStringList lines;
    if (m_noticesDropped) {
        lines.append(tr("More messages are in the log."));
    }
    for (const Notice& shown : std::as_const(m_notices)) {
        lines.append(shown.text);
    }
    m_box->setText(lines.join(QStringLiteral("\n\n")));
    m_box->show();
}

}
