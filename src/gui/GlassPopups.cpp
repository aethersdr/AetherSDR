#include "GlassPopups.h"

#include "CanonWindow.h"
#include "FramelessMessageBox.h"
#include "FramelessWindowTitleBar.h"
#include "GlassGround.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"

#include <QAbstractButton>
#include <QApplication>
#include <QColorDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileDialog>
#include <QFontDialog>
#include <QLayout>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>

namespace AetherSDR {

namespace {

QString popupRules(const QWidget* scope)
{
    return GlassGround::bodyRules(scope) + QStringLiteral(
        "QFrame { border: none; }"
        "QLabel { color: {{color.canon.inkSoft}}; }"
        "QLabel#title, QLabel#reconnectTitle, QLabel#wdspSetupTitle, QLabel#radioModel {"
        " color: {{color.canon.ink}}; font-size: 16px; font-weight: 600; }"
        "QLabel#eyebrow, QLabel#sectionHeader, QLabel#sectionLabel {"
        " color: {{color.canon.cyan}}; font-weight: 600; }"
        "QLabel#prompt, QLabel#infoLabel { color: {{color.canon.muted}}; }"
        "QFrame#stationRow { background: {{color.canon.nested}};"
        " border: 1px solid {{color.canon.line}}; border-radius: 6px; }"
        "QPushButton { padding: 6px 16px; font-weight: 600; }"
        "%1 { background: {{color.canon.keyOn}};"
        " color: {{color.canon.keyOnInk}}; border-color: {{color.canon.cyan}}; }"
        "QPushButton#disconnectButton { background: {{color.canon.keyOnDark}};"
        " color: {{color.canon.danger}}; }"
        "QLineEdit, QAbstractSpinBox, QComboBox { min-height: 24px; padding-left: 6px; }"
        "QAbstractItemView::item { padding: 6px 8px; }"
        "QAbstractItemView::item:selected { background: {{color.canon.keyOnDark}};"
        " color: {{color.canon.ink}}; }"
        "QPushButton#disconnectButton:disabled, QPushButton:disabled { background: transparent;"
        " color: {{color.control.unavailable}}; border-color: {{color.canon.line}}; }"
        "QProgressBar { background: {{color.canon.nested}}; border: 1px solid {{color.canon.line}};"
        " border-radius: 3px; text-align: center; }"
        "QProgressBar::chunk { background: {{color.canon.cyan}}; border-radius: 3px; }")
        // One lit key: the dialog's named main action, or else its default button.
        .arg(scope->findChild<QPushButton*>(QStringLiteral("primaryButton"))
                 ? QStringLiteral("QPushButton#primaryButton") : QStringLiteral("QPushButton:default"));
}

// Brings a dialog's own layout margins level with the title above them.
constexpr int kSideMarginPx = 5;

// Keeps one dressed pop-up's header in place, and hands the dialog back its own
// style sheet if the theme changes to one without glass while it is open.
class PopupDress final : public QObject {
public:
    PopupDress(QDialog* dialog, FramelessWindowTitleBar* bar)
        : QObject(dialog), m_dialog(dialog), m_bar(bar), m_ownSheet(dialog->styleSheet())
    {
        apply();
        // After ThemeManager's own pass over the sheets it tracks.
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                this, &PopupDress::apply, Qt::QueuedConnection);
        dialog->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == m_dialog) {
            if (event->type() == QEvent::Show) {
                dropButtonIcons();
                fitFixedHeight();
            }
            if (m_bar && event->type() == QEvent::WindowTitleChange) {
                m_bar->setTitleText(m_dialog->windowTitle());
            }
            if (event->type() == QEvent::Resize || event->type() == QEvent::Show) {
                place();
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void apply()
    {
        auto& tm = ThemeManager::instance();
        const bool glass = GlassGround::active(m_dialog);
        // Set directly, not through applyStyleSheet: a dialog that registered
        // a themed sheet there already has it back once the glass goes.
        if (glass || tm.tokensForWidget(m_dialog).isEmpty()) {
            m_dialog->setStyleSheet(glass ? tm.resolveFor(m_dialog, popupRules(m_dialog)) : m_ownSheet);
        }
        if (m_bar) {
            m_dialog->setContentsMargins(kSideMarginPx, m_bar->minimumHeight(), kSideMarginPx, kSideMarginPx);
            // Wide enough for the whole title beside the close button.
            m_dialog->setMinimumWidth(qMax(m_dialog->minimumWidth(), m_bar->sizeHint().width()));
            place();
        } else if (auto* box = qobject_cast<FramelessMessageBox*>(m_dialog)) {
            box->refreshTitleBar();
        }
    }

    // A glass key carries its label alone, not the desktop's icon. Done as the
    // dialog is shown: QInputDialog builds its buttons only then.
    void dropButtonIcons()
    {
        for (auto* box : m_dialog->findChildren<QDialogButtonBox*>()) {
            for (QAbstractButton* button : box->buttons()) {
                button->setIcon(QIcon());
            }
        }
    }

    // Glass keys and the glass header are taller than the flat ones, and a few
    // pop-ups fix their height: grow those to what their content needs.
    void fitFixedHeight()
    {
        QLayout* layout = m_dialog->layout();
        if (!layout || m_dialog->minimumHeight() != m_dialog->maximumHeight()) {
            return;
        }
        for (QWidget* child : m_dialog->findChildren<QWidget*>()) {
            child->ensurePolished();
        }
        layout->invalidate();
        // Both: a centered, wrapped label reports its lines only in the hint.
        const int need = qMax(layout->totalHeightForWidth(m_dialog->width()),
                              layout->totalSizeHint().height());
        if (need > m_dialog->height()) {
            m_dialog->setFixedHeight(need);
        }
    }

    void place()
    {
        if (!m_bar) {
            return;
        }
        m_bar->setGeometry(0, 0, m_dialog->width(), m_bar->minimumHeight());
        m_bar->raise();
    }

    QDialog*                 m_dialog;
    FramelessWindowTitleBar* m_bar;   // null where the dialog brought its own
    QString                  m_ownSheet;
};

// QWidget::destroy() and create() are protected.
struct NativeWindow : QWidget {
    static void remake(QWidget* window)
    {
        (window->*(&NativeWindow::destroy))(true, true);
        (window->*(&NativeWindow::create))(0, true, true);
    }
};

}  // namespace

void GlassPopups::install(QApplication* app)
{
    app->installEventFilter(new GlassPopups(app));
}

// On the application, so it sees every event: a dialog built where it is used has
// no other hook. All but the one Polish of each window leave at the first test.
bool GlassPopups::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Polish && watched->isWidgetType()
        && static_cast<QWidget*>(watched)->isWindow()) {
        if (auto* dialog = qobject_cast<QDialog*>(watched)) {
            dress(dialog);
        }
    }
    return QObject::eventFilter(watched, event);
}

void GlassPopups::dress(QDialog* dialog)
{
    if (qobject_cast<CanonWindow*>(dialog) || qobject_cast<QFileDialog*>(dialog)
        || qobject_cast<QColorDialog*>(dialog) || qobject_cast<QFontDialog*>(dialog)
        || dialog->findChild<GlassGround*>(Qt::FindDirectChildrenOnly)) {
        return;
    }
    const bool unscoped = theme::containerOf(dialog).isEmpty();
    if (unscoped) {
        theme::setContainer(dialog, QStringLiteral("dialog"));
    }
    if (!GlassGround::active(dialog)) {
        if (unscoped) {
            theme::setContainer(dialog, QString());   // as it was: its parent's scope
        }
        return;
    }

    auto* ownBar = dialog->findChild<FramelessWindowTitleBar*>(Qt::FindDirectChildrenOnly);
    FramelessWindowTitleBar* newBar = nullptr;
    // QProgressDialog places its children itself and leaves no room for a header.
    const bool frameless = !qobject_cast<QProgressDialog*>(dialog)
        && AppSettings::instance().value("FramelessWindow", "True").toString() == "True";
    if (!ownBar && frameless) {
        dialog->setWindowFlag(Qt::FramelessWindowHint);
        newBar = new FramelessWindowTitleBar(dialog->windowTitle(), dialog);
    }
    if (auto* bar = ownBar ? ownBar : newBar) {
        bar->setCloseOnly();
    }
    new GlassGround(dialog, nullptr, ownBar ? ownBar : newBar);
    // show() makes the native window before it polishes the dialog, and a window
    // made opaque stays opaque: make it again, or its round corners are black.
    // It isn't on screen yet, and setWindowFlags() replaces it the same way.
    // (A dialog may be polished while it is being built, before it is frameless.)
    if (frameless || dialog->windowFlags().testFlag(Qt::FramelessWindowHint)) {
        dialog->setAttribute(Qt::WA_TranslucentBackground);
        if (dialog->testAttribute(Qt::WA_WState_Created)) {
            NativeWindow::remake(dialog);
        }
    }
    new PopupDress(dialog, newBar);
}

}  // namespace AetherSDR
