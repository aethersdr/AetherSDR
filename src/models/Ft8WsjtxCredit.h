// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice is below (kNotice).
#pragma once

namespace AetherSDR::Ft8WsjtxCredit {

// WSJT-X 3.0.2 asks every derivative work that makes fair use of it under the GPL to display
// this notice prominently (widgets/mainwindow.cpp, MainWindow::on_actionCopyright_Notice_triggered).
// Quoted exactly, and not translated. The FT8/FT4 window shows it from its header's credit.
inline constexpr const char* kNotice =
    "The algorithms, source code, look-and-feel of WSJT-X and related programs, and protocol "
    "specifications for the modes FSK441, FST4, FT8, JT4, JT6M, JT9, JT65, JTMS, QRA64, Q65, "
    "MSK144 are Copyright (C) 2001-2026 by one or more of the following authors: Joseph Taylor, "
    "K1JT; Bill Somerville, G4WJS; Steven Franke, K9AN; Nico Palermo, IV3NWV; Greg Beam, KI7MT; "
    "Michael Black, W9MDB; Edson Pereira, PY2SDR; Philip Karn, KA9Q; Uwe Risse, DG2YCB; Brian "
    "Moran, N9ADG; Roger Rehr, W3SZ; John Nelson, G4KLA; Charlie Suckling, DL3WDG; Terrell "
    "Deppe, KJ5HST; and other members of the WSJT Development Group.";

// The header's one-line credit (UTF-8): the notice above is behind it.
inline constexpr const char* kShortCredit =
    "Derived from WSJT-X \xC2\xB7 \xC2\xA9 2001\xE2\x80\x93" "2026 K1JT and the WSJT Development Group";

} // namespace AetherSDR::Ft8WsjtxCredit
