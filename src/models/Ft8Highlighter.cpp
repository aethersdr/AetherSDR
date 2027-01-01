// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8Highlighter.h"

#include "core/CtyDatParser.h"
#include "core/WorkedBefore.h"
#include "models/Ft8DecodeFilter.h"
#include "models/Ft8LotwUsers.h"
#include "models/Ft8Message.h"

#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

// The first enabled rule among `types`, in priority order, decides alone.
void pick(const QList<Ft8ToolConfig::Highlight::Rule>& rules, const QSet<QString>& types, Ft8Highlight& out)
{
    for (int i = 0; i < rules.size(); ++i) {
        const auto& r = rules[i];
        if (!r.enabled || !types.contains(r.key)) continue;
        out.matched = true;
        out.key = r.key;
        out.priority = i;
        out.color = r.color;
        return;
    }
}

double linear(double c)
{
    return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double luminance(const QColor& c)
{
    return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF()) + 0.0722 * linear(c.blueF());
}

} // namespace

Ft8Highlight Ft8Highlighter::classify(const QString& message, const Ft8ToolConfig::Highlight& cfg,
                                      const Ft8HighlightContext& ctx)
{
    Ft8Highlight out;
    pick(cfg.rules, matchedKeys(message, cfg, ctx), out);
    return out;
}

QSet<QString> Ft8Highlighter::matchedKeys(const QString& message, const Ft8ToolConfig::Highlight& cfg,
                                          const Ft8HighlightContext& ctx)
{
    const QStringList words = message.toUpper().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const Ft8Message msg = Ft8Message::parse(message.toUpper());

    // Which messages get the worked-before, LoTW and CQ rules (displaytext.cpp:505-511).
    const bool cqLike = words.contains(QStringLiteral("CQ")) || words.contains(QStringLiteral("CQDX"))
                        || words.contains(QStringLiteral("QRZ"));
    const bool is73 = words.contains(QStringLiteral("73")) || words.contains(QStringLiteral("RR73"));
    const bool wsjtxEligible = cqLike || (cfg.also73 && is73);
    QSet<QString> types;   // every rule key that applies; the first enabled one in priority order wins
    // "Highlight all messages from a station" (not in WSJT-X): the sender of any message is judged.
    if (wsjtxEligible || cfg.allFromStation) {
        const QString call = msg.from;
        const bool lotw = ctx.lotw && !call.isEmpty() && ctx.lotw->isUser(call, cfg.lotwDays, ctx.today);
        if (!ctx.workedBeforeRules) {
            // displayDXCCEntity off (displaytext.cpp:559-570): CQ, and LoTW for a CQer.
            if (wsjtxEligible) types.insert(QStringLiteral("cq"));
            if (lotw && (msg.cq || cfg.allFromStation)) types.insert(QStringLiteral("lotw"));
        } else if (call.size() >= 3) {
            // appendWorkedB4 (displaytext.cpp:286-455).
            const QString mode = cfg.byMode ? ctx.modeGroup : QString();
            const WorkedBefore* w = ctx.worked;
            const DxccEntity* e = ctx.cty ? ctx.cty->entityForCallsign(call) : nullptr;

            const bool callB4 = w && w->callWorked(call, QString(), mode);
            const bool callB4Band = w && w->callWorked(call, ctx.band, mode);
            // No grid in the message: nothing to be new about (displaytext.cpp:318-321).
            const bool gridB4 = msg.grid.isEmpty() || (w && w->gridWorked(msg.grid, QString(), mode, cfg.onlyFields));
            const bool gridB4Band =
                msg.grid.isEmpty() || (w && w->gridWorked(msg.grid, ctx.band, mode, cfg.onlyFields));
            // An unknown entity is never flagged (logbook.cpp:50-56).
            const bool known = e != nullptr;
            const auto b4 = [&](auto query) { return !known || (w && query(QString())); };
            const auto b4Band = [&](auto query) { return !known || (w && query(ctx.band)); };

            if (!b4([&](const QString& b) { return w->entityWorked(*e, b, mode, cfg.includeWae); }))
                types.insert(QStringLiteral("dxcc"));
            if (!b4Band([&](const QString& b) { return w->entityWorked(*e, b, mode, cfg.includeWae); }))
                types.insert(QStringLiteral("dxccBand"));
            if (!gridB4) types.insert(QStringLiteral("grid"));
            if (!gridB4Band) types.insert(QStringLiteral("gridBand"));
            if (!callB4) types.insert(QStringLiteral("call"));
            if (!callB4Band) types.insert(QStringLiteral("callBand"));
            if (!b4([&](const QString& b) { return w->continentWorked(e->continent, b, mode); }))
                types.insert(QStringLiteral("continent"));
            if (!b4Band([&](const QString& b) { return w->continentWorked(e->continent, b, mode); }))
                types.insert(QStringLiteral("continentBand"));
            if (!b4([&](const QString& b) { return w->cqZoneWorked(e->cqZone, b, mode); }))
                types.insert(QStringLiteral("cqZone"));
            if (!b4Band([&](const QString& b) { return w->cqZoneWorked(e->cqZone, b, mode); }))
                types.insert(QStringLiteral("cqZoneBand"));
            if (!b4([&](const QString& b) { return w->ituZoneWorked(e->ituZone, b, mode); }))
                types.insert(QStringLiteral("ituZone"));
            if (!b4Band([&](const QString& b) { return w->ituZoneWorked(e->ituZone, b, mode); }))
                types.insert(QStringLiteral("ituZoneBand"));
            if (lotw) types.insert(QStringLiteral("lotw"));
            if (wsjtxEligible) types.insert(QStringLiteral("cq"));   // CQ in message stays CQ-only
        }
    }
    if (ctx.filters) {
        Ft8FilterContext fc;
        fc.band = ctx.band;
        fc.mode = cfg.byMode ? ctx.modeGroup : QString();
        fc.worked = ctx.worked;
        fc.cty = ctx.cty;
        fc.also73 = cfg.also73;
        fc.today = ctx.today;
        types.unite(Ft8DecodeFilter::highlightKeys(message, *ctx.filters, fc));
    }
    // My call (displaytext.cpp:620-648): a message to me is "My Call"; one that
    // only mentions me is "Transmitted message". They are ordinary matches, judged by the
    // rule order like every other rule: a Filters menu rule
    // placed above them, such as "worked before", wins even on a message to me.
    if (!ctx.myCall.isEmpty() && !words.isEmpty()) {
        const QString mine = ctx.myCall.toUpper();
        const QString base = Ft8Message::baseCall(mine);
        bool mentioned = false;
        for (const QString& w : words) {
            const QString bare = Ft8Message::bareCall(w);
            if (bare == mine || (mine.contains(QLatin1Char('/')) && bare == base)) mentioned = true;
        }
        if (mentioned) types.insert(words.first().contains(mine) ? QStringLiteral("myCall") : QStringLiteral("tx"));
    }
    return types;
}

double Ft8Highlighter::contrastRatio(const QColor& a, const QColor& b)
{
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

QColor Ft8Highlighter::readable(const QColor& color, const QColor& background)
{
    if (!color.isValid() || !background.isValid() || contrastRatio(color, background) >= kMinContrast) return color;
    const double h = color.hslHueF(), s = color.hslSaturationF(), l0 = color.lightnessF();
    // Away from the background first; the other way if that cannot reach it.
    const double bgL = background.lightnessF();
    const int first = l0 >= bgL ? 1 : -1;
    QColor best = color;
    double bestRatio = contrastRatio(color, background);
    for (int dir : {first, -first}) {
        for (int step = 1; step <= 100; ++step) {
            const double l = std::clamp(l0 + dir * step / 100.0, 0.0, 1.0);
            const QColor c = QColor::fromHslF(h < 0 ? 0.0 : h, s, l);
            const double ratio = contrastRatio(c, background);
            if (ratio >= kMinContrast) return c;
            if (ratio > bestRatio) { bestRatio = ratio; best = c; }
            if (l <= 0.0 || l >= 1.0) break;
        }
    }
    return best;
}

} // namespace AetherSDR
