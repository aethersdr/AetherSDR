#pragma once

// What the 4O3A setup windows (Antenna Genius, Tuner Genius XL) share: the
// look of their pages, and how the devices store text.

#include "CanonDestructiveStyle.h"
#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "CanonTableStyle.h"
#include "ModemChrome.h"

#include <QComboBox>
#include <QString>

namespace AetherSDR::GeniusSetup {

inline constexpr const char* kSetupRules = R"(
QTabWidget::pane {
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 10px;
    top: -1px;
}
QTabBar::tab {
    color: {{color.canon.muted}};
    background: transparent;
    border: none;
    border-bottom: 2px solid transparent;
    padding: 6px 12px;
    font-weight: 600;
}
QTabBar::tab:hover { color: {{color.canon.ink}}; }
QTabBar::tab:selected {
    color: {{color.canon.cyan}};
    border-bottom-color: {{color.canon.cyan}};
}
QGroupBox {
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
    margin-top: 14px;
    padding-top: 6px;
    font-weight: 700;
}
QGroupBox::title {
    subcontrol-origin: margin;
    left: 10px;
    padding: 0 4px;
    color: {{color.canon.cyan}};
}
QLineEdit { padding: 5px 10px; }
QPushButton { padding: 6px 14px; }
QTableWidget QLineEdit { border-radius: 0px; padding: 0px 6px; }
QLabel[tone="warning"] { color: {{color.accent.warning}}; }
)";


inline QString styleSheet()
{
    return ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon)
         + canonTableRules() + canonScrollBarRules()
         + QString::fromLatin1(kSetupRules)
         + canonItemCheckRules(QStringLiteral("QTableWidget"))
         + canonDestructiveButtonRules();
}

// A stored name as shown: the devices use '_' for a space.
inline QString shownName(QString name)
{
    return name.replace(QLatin1Char('_'), QLatin1Char(' '));
}

// A name as the devices store it: printable characters, '_' for spaces.
inline QString deviceName(const QString& text)
{
    QString name;
    const QString simplified = text.normalized(QString::NormalizationForm_C).simplified();
    for (const QChar c : simplified) {
        if (c == QLatin1Char(' ')) {
            name.append(QLatin1Char('_'));
        } else if (c.isPrint() && c != QLatin1Char('|') && c != QLatin1Char('=')) {
            name.append(c);
        }
    }
    return name;
}

// Select a value, adding it if the device reported one the list lacks.
inline void selectData(QComboBox* combo, const QString& value)
{
    int index = combo->findData(value);
    if (index < 0) {
        combo->addItem(value, value);
        index = combo->count() - 1;
    }
    combo->setCurrentIndex(index);
}

} // namespace AetherSDR::GeniusSetup
