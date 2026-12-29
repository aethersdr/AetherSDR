#pragma once

#include "core/ThemeManager.h"

#include <QLabel>
#include <QString>

namespace AetherSDR {

inline QString statusBarCompactLabelStyle(const QString& color, bool bold = false)
{
    return QStringLiteral(
        "QLabel#statusBarCompactLabel { color: %1; font-size: 12px; font-weight: %2; "
        "background: transparent; }")
        .arg(color, bold ? QStringLiteral("bold") : QStringLiteral("normal"));
}

inline void applyStatusBarCompactLabelStyle(QLabel* label, const QString& color, bool bold = false)
{
    if (!label) {
        return;
    }

    label->setObjectName(QStringLiteral("statusBarCompactLabel"));
    ThemeManager::instance().applyStyleSheet(label, statusBarCompactLabelStyle(color, bold));
}

inline void applyStatusBarMenuHeadingStyle(QLabel* label)
{
    label->setContentsMargins(8, 9, 8, 3);
    ThemeManager::instance().applyStyleSheet(label, QStringLiteral(
        "QLabel { color: {{color.canon.muted}}; font-size: 11px; font-weight: bold; "
        "background: transparent; }"));
}

} // namespace AetherSDR
