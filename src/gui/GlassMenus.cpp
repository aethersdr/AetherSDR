#include "GlassMenus.h"

#include "RoundedMenu.h"
#include "core/ThemeManager.h"

#include <QMenu>
#include <QVariant>

namespace AetherSDR::glassmenu {

namespace {

constexpr const char* kDressedProperty = "aetherGlassMenu";

// QWidget::destroy() is protected.
struct NativeWindow : QWidget {
    static void drop(QWidget* window) { (window->*(&NativeWindow::destroy))(true, true); }
};

class MenuDress final : public QObject {
public:
    explicit MenuDress(QMenu* menu) : QObject(menu), m_menu(menu)
    {
        apply();
        connect(menu, &QMenu::aboutToShow, this, &MenuDress::apply);
        // Queued: after ThemeManager's own pass over the sheets it tracks.
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                this, &MenuDress::apply, Qt::QueuedConnection);
    }

private:
    void apply()
    {
        const bool glass = glassMenus();
        // Anything but our own sheet is the menu's, and it stays under the glass.
        if (const QString now = m_menu->styleSheet(); now != m_glassSheet || m_glassSheet.isEmpty()) {
            m_ownSheet = now;
        }
        if (glass) {
            m_glassSheet = m_ownSheet + ThemeManager::instance().resolveFor(m_menu, kRoundedMenuRules
                + QStringLiteral("QMenu::item:disabled, QMenu::item:disabled:selected {"
                                 " background: transparent; color: {{color.canon.muted|color.text.secondary}}; }"));
            syncMenuCheckColumn(m_menu);
        } else {
            m_glassSheet.clear();
        }
        const QString& sheet = glass ? m_glassSheet : m_ownSheet;
        if (m_menu->styleSheet() != sheet) {
            m_menu->setStyleSheet(sheet);
        }
        // The round corners need a see-through window, and one made opaque stays
        // opaque: drop it, and the next show makes it again.
        if (glass != m_clear && !m_menu->isVisible()) {
            m_clear = glass;
            m_menu->setAttribute(Qt::WA_TranslucentBackground, glass);
            if (!glass) {
                m_menu->setAttribute(Qt::WA_NoSystemBackground, false);   // the line above set it too
            }
            m_menu->setWindowFlag(Qt::NoDropShadowWindowHint, glass);
            if (m_menu->testAttribute(Qt::WA_WState_Created)) {
                NativeWindow::drop(m_menu);
            }
        }
    }

    QMenu*  m_menu;
    QString m_ownSheet;
    QString m_glassSheet;   // empty without glass
    bool    m_clear{false};
};

}  // namespace

void dress(QMenu* menu)
{
    if (menu->property(kRoundedMenuProperty).toBool() || menu->property(kDressedProperty).toBool()) {
        return;
    }
    menu->setProperty(kDressedProperty, true);
    new MenuDress(menu);
}

}  // namespace AetherSDR::glassmenu
