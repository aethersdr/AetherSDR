#pragma once

#include "CanonWindow.h"
#include "core/SupportBundle.h"

#include <QString>
#include <QUrl>

#include <functional>

class QLabel;
class QPlainTextEdit;

namespace AetherSDR {

// Help → File an Issue (#8076): writes a bug report with an AI's help and hands
// it to GitHub. It is a round trip to a browser and back, so the window is not
// modal and stays open until the operator closes it. The clipboard is written
// only by a button: an AI button copies the prompt, and Submit copies the report
// only when it is too long for the link. The support bundle is made by the first
// Submit and reused by later ones in the same window. Closing it while the
// report field holds text asks first, since the text would be lost.
class IssueReportDialog : public CanonWindow {
    Q_OBJECT

public:
    // Everything that reaches outside the window, so a test can stand in for it.
    struct Hooks {
        std::function<SupportBundle::RadioInfo()> radioInfo;
        std::function<QString()> logTail;
        // Returns the path of the new bundle, empty on failure.
        std::function<QString(const SupportBundle::RadioInfo&)> createBundle;
        std::function<bool(const QUrl&)> openUrl;
    };

    explicit IssueReportDialog(Hooks hooks, QWidget* parent = nullptr);

public slots:
    // Escape, ⌘W / Ctrl+W and the corner button all close through here.
    void reject() override;

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void buildUI();
    void fitHeight();
    void openAi(const QString& name, const QUrl& url);
    void submit();
    void showStatus(const QString& text);
    bool confirmDiscard();

    Hooks           m_hooks;
    QString         m_bundlePath;
    QPlainTextEdit* m_report{nullptr};
    QLabel*         m_status{nullptr};
};

} // namespace AetherSDR
