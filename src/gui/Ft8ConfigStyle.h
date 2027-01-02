// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: the style sheet roles shared by the FT8 settings window and the
// Log QSO dialog, so the two look alike. All colors are theme tokens.

#include <QString>

namespace AetherSDR {

// The sheet: the canon base from ModemChrome plus this window's roles, all
// tokens. The navigation's selection sits on the control band, never the accent.
inline QString ft8ConfigRules()
{
    return QStringLiteral(R"(
QLabel:disabled, QCheckBox:disabled, QRadioButton:disabled { color: {{color.control.unavailable}}; }
QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: none; }
QLabel#ft8CfgTitle { color: {{color.canon.ink}}; font-size: 20px; font-weight: 700; }
QLabel#ft8CfgHint { color: {{color.canon.muted}}; font-size: 11px; }
QLabel#ft8CfgError { color: {{color.accent.danger}}; font-size: 11px; }
QLineEdit#ft8CfgSearch { padding: 8px 11px; font-size: 13px; }
QTreeWidget#ft8CfgNav {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 12px;
    padding: 6px;
    outline: none;
}
/* Left of a selected row, the system's highlight would show. */
QTreeWidget#ft8CfgNav { selection-background-color: transparent; }
QTreeWidget#ft8CfgNav::branch { background: transparent; }
QTreeWidget#ft8CfgNav::item { min-height: 28px; padding: 2px 9px; border-radius: 6px; }
QTreeWidget#ft8CfgNav::item:selected { color: {{color.canon.ink}}; background: {{color.canon.control}}; }
QTreeWidget#ft8CfgNav::item:hover:!selected { color: {{color.canon.ink}}; background: {{color.canon.control}}; }
QGroupBox {
    color: {{color.canon.cyan}};
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.line}};
    border-radius: 8px;
    margin-top: 24px;
    font-weight: 700;
}
QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 1px; padding: 0; }
QTableWidget, QListWidget {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 6px;
}
/* A table row is shorter than a form field. */
QTableWidget QComboBox { min-height: 0; padding: 0 8px; }
QTableWidget#ft8CfgRules::item:selected { background: {{color.canon.control}}; color: {{color.canon.ink}}; }
QHeaderView::section { color: {{color.canon.muted}}; background: {{color.canon.control}}; border: none; padding: 3px 6px; }
/* Combo drop-down lists in the window's colors, not the platform's white;
   selection stays the platform highlight, never the accent. */
QComboBox QAbstractItemView {
    color: {{color.canon.ink}};
    background: {{color.canon.raised}};
    border: 1px solid {{color.canon.lineHi}};
    outline: 0;
}
QSplitter::handle { background: transparent; }
)");
}


} // namespace AetherSDR
