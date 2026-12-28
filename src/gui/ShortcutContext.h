#pragma once

#include <QApplication>
#include <QWidget>

namespace AetherSDR {

inline bool shortcutContextActive(const QWidget* owner, bool applicationWide)
{
    if (!owner) {
        return false;
    }
    if (applicationWide) {
        return !QApplication::activeModalWidget();
    }
    const QWidget* active = QApplication::activePopupWidget();
    if (!active) {
        active = QApplication::activeWindow();
    }
    if (active && active != owner->window() && active->windowType() == Qt::Tool
        && active->parentWidget()) {
        active = active->parentWidget()->window();
    }
    return active && active == owner->window();
}

} // namespace AetherSDR
