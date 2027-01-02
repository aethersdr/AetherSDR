#pragma once

#include <QAbstractButton>
#include <QDialogButtonBox>
#include <QIcon>
#include <QList>
#include <QPointer>
#include <QWidget>

namespace AetherSDR {

// The stock icons of a dialog's OK, Cancel and like buttons, taken off while
// the theme is glass and put back when it is not.
class GlassDialogIcons {
public:
    // Safe to repeat, for buttons added later.
    void sync(QWidget* dialog, bool glass)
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
        for (auto* box : dialog->findChildren<QDialogButtonBox*>()) {
            for (QAbstractButton* button : box->buttons()) {
                if (!button->icon().isNull()) {
                    m_icons.append(Entry{button, button->icon()});
                    button->setIcon(QIcon());
                }
            }
        }
    }

private:
    struct Entry {
        QPointer<QAbstractButton> button;
        QIcon icon;
    };
    QList<Entry> m_icons;
};

}  // namespace AetherSDR
