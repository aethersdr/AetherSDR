// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8Alerts.h"

#include "models/Ft8Message.h"

#include <QHash>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR {

namespace {

// 4 or 6 characters of a Maidenhead grid.
bool looksLikeGrid(const QString& s)
{
    static const QRegularExpression re(QStringLiteral("^[A-R]{2}[0-9]{2}([A-X]{2})?$"));
    return re.match(s).hasMatch();
}

} // namespace

QStringList Ft8Alerts::parseWanted(const QString& text)
{
    QStringList out;
    for (const QString& part : text.toUpper().split(QRegularExpression(QStringLiteral("[,\\s]+")), Qt::SkipEmptyParts))
        if (!out.contains(part)) out.append(part);
    return out;
}

bool Ft8Alerts::matchesWanted(const QString& message, const QStringList& wanted)
{
    if (wanted.isEmpty()) return false;
    const QStringList words = message.toUpper().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const Ft8Message msg = Ft8Message::parse(message.toUpper());
    const QString call = Ft8Message::bareCall(msg.from);
    const QString grid4 = msg.grid.left(4);
    // A directional call, "CQ DX K1ABC FN42": the word after CQ, when a call follows it
    // (mainwindow.cpp:7167, tw.size() > 2).
    const QString direction = words.size() > 2 && words[0] == QLatin1String("CQ") ? words[1] : QString();
    for (const QString& e : wanted) {
        if (e.endsWith(QLatin1Char(';'))) {
            // A prefix: the call's first two or three letters (mainwindow.cpp:7144-7145).
            const QString prefix = e.chopped(1);
            if (call.size() > 2 && (prefix.size() == 2 || prefix.size() == 3) && call.startsWith(prefix)) return true;
            continue;
        }
        if (!call.isEmpty() && call.size() > 2 && e == call) return true;
        if (!grid4.isEmpty() && looksLikeGrid(e) && e.left(4) == grid4) return true;
        if (!direction.isEmpty() && e == direction) return true;
    }
    return false;
}

QString Ft8Alerts::category(const QString& message, const Ft8ToolConfig::Alerts& alerts,
                            const Ft8ToolConfig::Highlight& highlight, const Ft8HighlightContext& ctx)
{
    if (!alerts.enabled || alerts.categories.isEmpty()) return {};
    const QSet<QString> keys = Ft8Highlighter::matchedKeys(message, highlight, ctx);
    const bool muted = keys.contains(QStringLiteral("ignored"));
    const QStringList words = message.toUpper().split(QLatin1Char(' '), Qt::SkipEmptyParts);

    for (const QString& cat : Ft8ToolConfig::Alerts::categoryKeys()) {
        if (!alerts.categories.contains(cat)) continue;
        if (cat == QLatin1String("myCall")) {
            if (keys.contains(cat)) return cat;   // not muted by the Ignore List
            continue;
        }
        if (muted) continue;
        bool hit = false;
        if (cat == QLatin1String("wanted")) hit = matchesWanted(message, alerts.wanted);
        else if (cat == QLatin1String("cq")) hit = words.contains(QStringLiteral("CQ"));
        else hit = keys.contains(cat);
        if (hit) return cat;
    }
    return {};
}

// ---- the rate limit ----------------------------------------------------------------

QString Ft8AlertGate::offer(qint64 slotStartMs, int stage, const QString& category)
{
    QString due;
    if (m_open && (slotStartMs != m_slot || stage != m_stage)) due = settle();
    m_open = true;
    m_slot = slotStartMs;
    m_stage = stage;
    if (category.isEmpty()) return due;
    if (slotStartMs == m_playedSlot && m_played.contains(category)) return due;   // once per slot
    const auto& order = Ft8ToolConfig::Alerts::categoryKeys();
    if (m_best.isEmpty() || order.indexOf(category) < order.indexOf(m_best)) m_best = category;
    return due;
}

QString Ft8AlertGate::finish()
{
    return m_open ? settle() : QString();
}

void Ft8AlertGate::reset()
{
    m_open = false;
    m_best.clear();
    m_playedSlot = -1;
    m_played.clear();
}

QString Ft8AlertGate::settle()
{
    const QString best = m_best;
    m_best.clear();
    m_open = false;
    if (best.isEmpty()) return {};
    if (m_slot != m_playedSlot) {
        m_playedSlot = m_slot;
        m_played.clear();
    }
    m_played.insert(best);
    return best;
}

// ---- the tones ---------------------------------------------------------------------

QList<Ft8AlertTones::Note> Ft8AlertTones::notes(const QString& key)
{
    // Short, distinct phrases: a closer category is a longer, higher figure.
    static const QHash<QString, QList<Note>> table = {
        {QStringLiteral("myCall"), {{1319, 110}, {1760, 110}, {1319, 110}, {1760, 220}}},
        {QStringLiteral("wanted"), {{1047, 90}, {1319, 90}, {1568, 90}, {2093, 180}}},
        {QStringLiteral("dxcc"), {{784, 100}, {988, 100}, {1175, 100}, {1568, 200}}},
        {QStringLiteral("dxccBand"), {{784, 100}, {988, 100}, {1175, 160}}},
        {QStringLiteral("continent"), {{659, 120}, {880, 200}}},
        {QStringLiteral("continentBand"), {{659, 120}, {784, 160}}},
        {QStringLiteral("cqZone"), {{523, 100}, {698, 100}, {880, 160}}},
        {QStringLiteral("cqZoneBand"), {{523, 100}, {698, 160}}},
        {QStringLiteral("ituZone"), {{587, 100}, {740, 100}, {932, 160}}},
        {QStringLiteral("ituZoneBand"), {{587, 100}, {740, 160}}},
        {QStringLiteral("grid"), {{1109, 90}, {0, 60}, {1109, 140}}},
        {QStringLiteral("gridBand"), {{988, 140}}},
        {QStringLiteral("cq"), {{880, 90}}},
        {QStringLiteral("test"), {{523, 120}, {659, 120}, {784, 120}, {1047, 260}}},
    };
    return table.value(key);
}

int Ft8AlertTones::durationMs(const QString& key)
{
    int total = 0;
    for (const Note& n : notes(key)) total += n.ms;
    return total;
}

QByteArray Ft8AlertTones::pcm(const QString& key)
{
    QByteArray out;
    const int fade = kSampleRate / 100;   // 10 ms
    constexpr double kAmplitude = 0.3;    // of full scale: an alert, not a shout
    for (const Note& n : notes(key)) {
        const int count = n.ms * kSampleRate / 1000;
        const int start = out.size() / int(sizeof(qint16));
        out.resize(out.size() + count * int(sizeof(qint16)));
        auto* p = reinterpret_cast<qint16*>(out.data()) + start;
        for (int i = 0; i < count; ++i) {
            double v = 0;
            if (n.hz > 0) {
                const double env = std::min({1.0, double(i) / fade, double(count - 1 - i) / fade});
                v = kAmplitude * env * std::sin(2.0 * std::numbers::pi * n.hz * i / kSampleRate);
            }
            p[i] = qint16(std::lround(v * 32767.0));
        }
    }
    return out;
}

} // namespace AetherSDR
