// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: which decodes WSJT-X's right-hand "Rx
// Frequency" window shows (mainwindow.cpp ~7268-7344, bDisplayRight): a message
// addressed to us, or any decode within 10 Hz of the Rx audio offset. (Its
// "<my call> <his call>" clause waits for a DX call; there is none yet.)

#include "Ft8Message.h"

#include <QString>
#include <QStringList>

#include <cstdlib>

namespace AetherSDR {

struct Ft8RxPaneRule {
    static constexpr int kTolHz = 10;   // WSJT-X's ftol for FT8

    // WSJT-X's for_us (mainwindow.cpp:7270-7285): the message's first word,
    // with '<' and '>' removed, is our call, and the message has at least two
    // words. A plain call matches by its base call; a call with a prefix or
    // suffix only by the whole call (a different prefix is another station).
    static bool forUs(const QString& message, const QString& myCall)
    {
        if (myCall.isEmpty()) return false;
        QString text = message;
        text.remove(QLatin1Char('<')).remove(QLatin1Char('>'));
        const QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (words.size() < 2) return false;
        const QString base = Ft8Message::baseCall(myCall);
        return words[0].contains(base) && words[0] == (base == myCall ? base : myCall);
    }

    // True when the decode belongs in the Rx Frequency pane.
    static bool shows(const QString& message, const QString& myCall, int audioHz, int rxHz)
    {
        return forUs(message, myCall) || std::abs(audioHz - rxHz) <= kTolHz;
    }
};

} // namespace AetherSDR
