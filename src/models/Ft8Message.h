// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: who sent a decoded FT8/FT4 message, who
// it is addressed to, and the grid it carries, for the waterfall labels, the
// map and the QSO pane. Standard messages only; free text and the rarer
// formats parse as "no sender" and are shown but not placed.

#include <QRegularExpression>
#include <QString>
#include <QStringList>

namespace AetherSDR {

struct Ft8Message {
    bool    cq = false;     // CQ or QRZ
    QString cqTag;          // "DX", "POTA", "NA", ... after CQ; empty if none
    QString to;             // the station addressed; empty for CQ
    QString from;           // the sender; empty when the message is not standard
    QString grid;           // 4-character grid, uppercase; empty if none
    QString tail;           // what follows the calls: grid, report, RR73, 73

    bool hasSender() const { return !from.isEmpty(); }

    // "<K1ABC>" (a hashed call jt9 resolved) -> "K1ABC"; "<...>" -> "".
    static QString bareCall(QString call)
    {
        if (call.startsWith(QLatin1Char('<')) && call.endsWith(QLatin1Char('>')))
            call = call.mid(1, call.size() - 2);
        return call == QStringLiteral("...") ? QString() : call;
    }

    // A plausible callsign: letters and digits (and '/'), at least one of each.
    static bool looksLikeCall(const QString& call)
    {
        static const QRegularExpression re(
            QStringLiteral(R"(^(?=.*[A-Z])(?=.*[0-9])[A-Z0-9/]{3,11}$)"));
        return re.match(call).hasMatch();
    }

    static bool isGrid(const QString& s)
    {
        static const QRegularExpression re(QStringLiteral(R"(^[A-R]{2}[0-9]{2}$)"));
        return s != QStringLiteral("RR73") && re.match(s).hasMatch();
    }

    static Ft8Message parse(const QString& text)
    {
        Ft8Message m;
        const QStringList t = text.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (t.size() < 2) return m;
        int i = 0;
        if (t[0] == QStringLiteral("CQ") || t[0] == QStringLiteral("QRZ")) {
            m.cq = true;
            i = 1;
            // "CQ DX K1ABC FN42", "CQ POTA K1ABC FN42", "CQ 291 K1ABC FN42":
            // a tag is the token before the call, never a call itself.
            if (t.size() >= 3 && !looksLikeCall(bareCall(t[1])) && looksLikeCall(bareCall(t[2]))) {
                m.cqTag = t[1];
                i = 2;
            }
            m.from = bareCall(t[i]);
            ++i;
        } else {
            m.to = bareCall(t[0]);
            m.from = bareCall(t[1]);
            i = 2;
        }
        if (!looksLikeCall(m.from)) {
            // Free text, telemetry, ... -- or a sender jt9 could not resolve
            // ("K5PTB <...> RR73"), which is still addressed to someone.
            Ft8Message r;
            if (!m.cq && t[1] == QStringLiteral("<...>") && looksLikeCall(m.to)) r.to = m.to;
            return r;
        }
        if (!m.to.isEmpty() && !looksLikeCall(m.to)) m.to.clear();
        m.tail = t.mid(i).join(QLatin1Char(' '));
        if (t.size() > i && isGrid(t[i])) m.grid = t[i];
        return m;
    }

    // The call the sender is known by, without a /P or a prefix: what to
    // compare with the operator's own call. "W1/K1ABC/P" -> "K1ABC". Of two parts as long, the
    // later one, as in WSJT-X (Radio::base_callsign): "VP2E/W1AW" -> "W1AW".
    static QString baseCall(const QString& call)
    {
        QString best;
        for (const QString& part : call.split(QLatin1Char('/'), Qt::SkipEmptyParts))
            if (looksLikeCall(part) && part.size() >= best.size()) best = part;
        return best.isEmpty() ? call : best;
    }
};

} // namespace AetherSDR
