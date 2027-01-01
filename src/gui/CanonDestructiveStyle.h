#pragma once

// A canon window's destructive button: the one that confirms a step that
// cannot be undone. Its text is color.canon.danger, which reads 4.5:1 on the
// canon button fill in both themes, and
// color.button.danger.foreground.disabled while disabled
// (docs/style/aethersdr-style-guide.md). Mark the button with
// markCanonDestructive() and append canonDestructiveButtonRules() after the
// rules that color the other buttons, which it outranks by coming last.
// On glass its key is the dark one, since the red is under 4.5:1 on the others.
// Template text for ThemeManager::applyStyleSheet() or applyCanonSheet().

#include <QString>
#include <QWidget>

namespace AetherSDR {

inline QString canonDestructiveButtonRules()
{
    return QStringLiteral(
        "QPushButton[role=\"destructive\"]:enabled { color: {{color.canon.danger}};"
        " background: {{color.canon.keyOnDark|color.canon.control}}; }"
        "QPushButton[role=\"destructive\"]:enabled:hover {"
        " background: {{color.canon.keyOnDark|color.canon.nested}}; }"
        "QPushButton[role=\"destructive\"]:disabled {"
        " color: {{color.button.danger.foreground.disabled}}; }");
}

inline void markCanonDestructive(QWidget* button)
{
    button->setProperty("role", QStringLiteral("destructive"));
}

} // namespace AetherSDR
