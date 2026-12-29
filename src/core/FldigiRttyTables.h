#pragma once
// fldigi's five-bit Baudot tables (4.2.13, src/rtty/rtty.cxx, blob 5c77a739: letters, USTTY_figures,
// ITA2_figures), indexed by code. One copy for the receive port and the transmit port, so the two
// cannot disagree. Credits: FldigiRttyDemod.h. GPL-3.0-or-later.

namespace AetherSDR::FldigiRtty {

inline constexpr char kLetters[32] = {
    '\0', 'E', '\n', 'A', ' ', 'S', 'I', 'U', '\r', 'D', 'R', 'J', 'N', 'F', 'C', 'K',
    'T', 'Z', 'L', 'W', 'H', 'Y', 'P', 'Q', 'O', 'B', 'G', ' ', 'M', 'X', 'V', ' '};
inline constexpr char kUsttyFigures[32] = {
    '\0', '3', '\n', '-', ' ', '\a', '8', '7', '\r', '$', '4', '\'', ',', '!', ':', '(',
    '5', '"', ')', '2', '#', '6', '0', '1', '9', '?', '&', ' ', '.', '/', ';', ' '};
inline constexpr char kIta2Figures[32] = {
    '\0', '3', '\n', '-', ' ', '\'', '8', '7', '\r', ' ', '4', '\a', ',', '!', ':', '(',
    '5', '+', ')', '2', '#', '6', '0', '1', '9', '?', '&', ' ', '.', '/', '=', ' '};

} // namespace AetherSDR::FldigiRtty
