#include "GlassPopups.h"

#include "CanonWindow.h"
#include "FramelessMessageBox.h"
#include "FramelessResizer.h"
#include "FramelessWindowTitleBar.h"
#include "GlassControls.h"
#include "GlassGround.h"
#include "GlassMenus.h"
#include "RoundedMenu.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileDialog>
#include <QFontDialog>
#include <QIcon>
#include <QLayout>
#include <QList>
#include <QMargins>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRadioButton>
#include <QTimer>

namespace AetherSDR {

namespace {

QString popupRules(const QWidget* scope)
{
    return GlassGround::bodyRules(scope) + QStringLiteral(
        ".QFrame { border: none; }"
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
        "QPlainTextEdit, QTextEdit, QAbstractItemView { border: 1px solid {{color.canon.muted}}; }"
        "QAbstractItemView::item { padding: 5px 7px; border: 1px solid transparent; }"
        // A translucent tab fill can blend with the desktop's highlight.
        "QAbstractItemView::item:selected { background: {{color.canon.keyOnDark}};"
        " color: {{color.canon.ink}}; border-color: {{color.canon.cyan}}; }"
        // Qt's menu delegate for a combo can draw the fill without the edge.
        "QComboBox, QComboBox QAbstractItemView { selection-background-color: {{color.canon.cyan}};"
        " selection-color: {{color.canon.onAccent}}; }"
        "QComboBox QAbstractItemView::item:selected, QComboBox QListView::item:selected {"
        " background: {{color.canon.cyan}}; color: {{color.canon.onAccent}};"
        " border: 1px solid {{color.canon.cyan}}; }"
        "QPushButton#disconnectButton:disabled, QPushButton:disabled { background: transparent;"
        " color: {{color.control.unavailable}}; border-color: {{color.canon.line}}; }"
        "QProgressBar { background: {{color.canon.nested}}; border: 1px solid {{color.canon.line}};"
        " border-radius: 3px; text-align: center; }"
        "QProgressBar::chunk { background: {{color.canon.cyan}}; border-radius: 3px; }")
        // One lit key: the dialog's named main action, or else its default button.
        .arg(scope->findChild<QPushButton*>(QStringLiteral("primaryButton"))
                 ? QStringLiteral("QPushButton#primaryButton:enabled") : QStringLiteral("QPushButton:default:enabled"));
}

// Brings a dialog's own layout margins level with the title above them.
constexpr int kSideMarginPx = 5;

// Keeps one dressed pop-up's header in place, and hands the dialog back its own
// style sheet if the theme changes to one without glass while it is open.
class PopupDress final : public QObject {
public:
    explicit PopupDress(QDialog* dialog)
        : QObject(dialog), m_dialog(dialog)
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
                // QInputDialog and some callers add their buttons after Polish.
                apply();
                fitFixedHeight();
            }
            if (event->type() == QEvent::Hide && m_frame != m_glass) {
                // A reusable dialog can change its native frame safely between shows.
                QTimer::singleShot(0, this, &PopupDress::apply);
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
        // An unscoped popup inherits its parent's colors on flat themes, even
        // when the parent (e.g. AetherTX on Default Light) has its own glass.
        const bool unscoped = theme::containerOf(m_dialog).isEmpty();
        const bool glass = unscoped
            ? !tm.valueAt(QStringLiteral("dialog"), QStringLiteral("color.canon.glass.top")).isEmpty()
            : GlassGround::active(m_dialog);
        if (!glass && !m_ground) {
            return;
        }
        if (glass && unscoped) {
            theme::setContainer(m_dialog, QStringLiteral("dialog"));
            m_addedScope = true;
            if (m_ground) {
                // ThemeManager may have refreshed the hidden ground before the
                // dialog regained its own scope.
                m_ground->show();
                if (auto* bar = m_ownBar ? m_ownBar : m_bar) {
                    bar->setGlass(true);
                }
            }
        }
        if (!m_ground) {
            prepare();
        }
        // Replacing an on-screen handle can break the modal owner/focus chain.
        // Keep the current frame until the dialog closes. Colors change now.
        if (!m_dialog->isVisible()) {
            updateFrame(glass);
        }
        if (glass && !m_glass) {
            m_ownSheet = m_dialog->styleSheet();
        }
        // On leaving glass, ThemeManager has already restored tracked sheets.
        const bool restoreOwnSheet = !glass && m_glass && tm.tokensForWidget(m_dialog).isEmpty();
        if (glass || restoreOwnSheet) {
            m_dialog->setStyleSheet(glass ? tm.resolveFor(m_dialog, popupRules(m_dialog)) : m_ownSheet);
        }
        m_glass = glass;
        syncButtonIcons(glass);
        if (m_bar && m_frame) {
            m_dialog->setContentsMargins(kSideMarginPx, m_bar->minimumHeight(), kSideMarginPx, kSideMarginPx);
            m_dialog->setMinimumWidth(qMax(m_dialog->minimumWidth(), m_bar->sizeHint().width()));
            place();
        } else if (auto* box = qobject_cast<FramelessMessageBox*>(m_dialog)) {
            box->refreshTitleBar();
        }
        if (!glass && !m_frame) {
            if (m_addedScope) {
                theme::setContainer(m_dialog, QString());
                m_addedScope = false;
            }
            if (!m_wasTranslucent) {
                m_ground->hide();
            }
            if (m_ownBar) {
                m_ownBar->setGlass(false);
            }
        }
    }

    void prepare()
    {
        m_ownBar = m_dialog->findChild<FramelessWindowTitleBar*>(Qt::FindDirectChildrenOnly);
        m_wasFrameless = m_dialog->windowFlags().testFlag(Qt::FramelessWindowHint);
        m_wasTranslucent = m_dialog->testAttribute(Qt::WA_TranslucentBackground);
        // QProgressDialog lays out its own children and has no room for a bar.
        m_frameless = !qobject_cast<QProgressDialog*>(m_dialog)
            && AppSettings::instance().value("FramelessWindow", "True").toString() == "True";
        if (!m_ownBar && m_frameless) {
            m_bar = new FramelessWindowTitleBar(m_dialog->windowTitle(), m_dialog);
            m_bar->hide();
            FramelessResizer::install(m_dialog);
        }
        m_ground = new GlassGround(m_dialog, nullptr, m_ownBar ? m_ownBar : m_bar);
    }

    void updateFrame(bool glass)
    {
        if (glass == m_frame) {
            return;
        }
        m_frame = glass;
        if (m_ownBar) {
            m_ownBar->setCloseOnly(glass);
        }
        if (m_bar) {
            if (glass) {
                m_margins = m_dialog->contentsMargins();
                m_minWidth = m_dialog->minimumWidth();
                m_bar->setCloseOnly(true);
            } else {
                m_dialog->setContentsMargins(m_margins);
                m_dialog->setMinimumWidth(m_minWidth);
            }
            m_dialog->setWindowFlag(Qt::FramelessWindowHint, glass || m_wasFrameless);
            m_bar->setVisible(glass);
        }
        // An opaque native window keeps black corners. Qt can create the
        // handle before Polish, so recreate it here only while off screen.
        if (m_frameless || m_wasFrameless) {
            m_dialog->setAttribute(Qt::WA_TranslucentBackground, glass || m_wasTranslucent);
            if (m_dialog->testAttribute(Qt::WA_WState_Created)) {
                GlassGround::recreateWindow(m_dialog);
            }
        }
        m_ground->setVisible(glass || m_wasTranslucent);
        if (!glass && m_fixedHeight) {
            m_dialog->setFixedHeight(m_fixedHeight);
            m_fixedHeight = 0;
        }
    }

    struct ButtonIcon {
        QPointer<QAbstractButton> button;
        QIcon icon;
    };

    void syncButtonIcons(bool glass)
    {
        if (!glass) {
            // A caller may have replaced an icon while glass was active.
            for (auto it = m_icons.crbegin(); it != m_icons.crend(); ++it) {
                if (it->button && it->button->icon().isNull()) {
                    it->button->setIcon(it->icon);
                }
            }
            m_icons.clear();
            return;
        }
        for (auto* box : m_dialog->findChildren<QDialogButtonBox*>()) {
            for (QAbstractButton* button : box->buttons()) {
                if (!button->icon().isNull()) {
                    m_icons.append(ButtonIcon{button, button->icon()});
                    button->setIcon(QIcon());
                }
            }
        }
    }

    // Glass keys and the glass header are taller than the flat ones, and a few
    // pop-ups fix their height: grow those to what their content needs.
    void fitFixedHeight()
    {
        QLayout* layout = m_dialog->layout();
        if (!m_glass || !layout || m_dialog->minimumHeight() != m_dialog->maximumHeight()) {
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
            if (!m_fixedHeight) {
                m_fixedHeight = m_dialog->height();
            }
            m_dialog->setFixedHeight(need);
        }
    }

    void place()
    {
        if (!m_bar || !m_frame) {
            return;
        }
        m_bar->setGeometry(0, 0, m_dialog->width(), m_bar->minimumHeight());
        m_bar->raise();
    }

    QDialog*                 m_dialog;
    FramelessWindowTitleBar* m_bar{nullptr};
    FramelessWindowTitleBar* m_ownBar{nullptr};
    GlassGround*             m_ground{nullptr};
    QMargins                 m_margins;
    int                      m_minWidth{0};
    int                      m_fixedHeight{0};
    bool                     m_frameless{false};
    bool                     m_wasFrameless{false};
    bool                     m_wasTranslucent{false};
    bool                     m_addedScope{false};
    bool                     m_frame{false};
    bool                     m_glass{false};
    QString                  m_ownSheet;
    QList<ButtonIcon>        m_icons;
};

}  // namespace

void GlassPopups::install(QApplication* app)
{
    app->installEventFilter(new GlassPopups(app));
}

bool GlassPopups::eventFilter(QObject* watched, QEvent* event)
{
    // Most pop-ups are plain Qt dialogs created at the call site. Only their
    // initial polish needs inspection, so reject other events before casting.
    if (event->type() != QEvent::Polish || !watched->isWidgetType()) {
        return QObject::eventFilter(watched, event);
    }
    if (auto* combo = qobject_cast<QComboBox*>(watched)) {
        glasscontrol::dress(combo);
    } else if (qobject_cast<QCheckBox*>(watched) || qobject_cast<QRadioButton*>(watched)) {
        glasscontrol::dressIndicator(static_cast<QAbstractButton*>(watched));
    } else if (static_cast<QWidget*>(watched)->isWindow()) {
        if (auto* dialog = qobject_cast<QDialog*>(watched)) {
            dress(dialog);
        } else if (auto* menu = qobject_cast<QMenu*>(watched)) {
            glassmenu::dress(menu);
        } else if (watched->inherits("QComboBoxPrivateContainer")) {
            glasscontrol::dressList(static_cast<QWidget*>(watched));
        }
    }
    return QObject::eventFilter(watched, event);
}

void GlassPopups::dress(QDialog* dialog)
{
    if (qobject_cast<CanonWindow*>(dialog) || qobject_cast<QFileDialog*>(dialog)
        || qobject_cast<QFontDialog*>(dialog)
        || (qobject_cast<QColorDialog*>(dialog) && !glassMenus())
        || dialog->findChild<GlassGround*>(Qt::FindDirectChildrenOnly)) {
        return;
    }
    if (qobject_cast<QColorDialog*>(dialog)) {
        // Qt names every field but its two mouse areas.
        for (QWidget* part : dialog->findChildren<QWidget*>()) {
            const QLatin1StringView type(part->metaObject()->className());
            if (type == QLatin1StringView("QtPrivate::QColorPicker")) {
                part->setAccessibleName(tr("Hue and saturation"));
            } else if (type == QLatin1StringView("QtPrivate::QColorLuminancePicker")) {
                part->setAccessibleName(tr("Brightness"));
            }
        }
    }
    new PopupDress(dialog);
}

}  // namespace AetherSDR
