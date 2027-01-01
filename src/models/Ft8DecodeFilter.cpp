// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8DecodeFilter.h"

#include "core/CtyDatParser.h"
#include "core/WorkedBefore.h"
#include "models/Ft8Message.h"

#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

namespace AetherSDR {

namespace {

// The message as WSJT-X filters it: upper case, a hashed call's <> removed
// (mainwindow.cpp "text = decodedtext.string().replace("<","").replace(">","")").
QString filterText(const QString& message)
{
    return message.toUpper().remove(QLatin1Char('<')).remove(QLatin1Char('>'));
}

QStringList wordsOf(const QString& text)
{
    return text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

// An entry matches when it is not empty and the text has it (anywhere, or at its start).
bool anyEntry(const QStringList& entries, const QString& text, bool atStart)
{
    for (const QString& e : entries) {
        if (e.isEmpty()) continue;
        if (atStart ? text.startsWith(e) : text.contains(e)) return true;
    }
    return false;
}

bool inList(const QStringList& list, const QString& call)
{
    return !call.isEmpty() && list.contains(call);
}

} // namespace

bool Ft8DecodeFilter::isCqMessage(const QString& message, bool also73)
{
    const QStringList words = wordsOf(message.toUpper());
    if (words.contains(QStringLiteral("CQ")) || words.contains(QStringLiteral("CQDX"))
        || words.contains(QStringLiteral("QRZ")))
        return true;
    return also73 && (words.contains(QStringLiteral("73")) || words.contains(QStringLiteral("RR73")));
}

QString Ft8DecodeFilter::callingWord(const QString& message)
{
    static const QString none = QStringLiteral("___");
    const QString text = filterText(message);
    const QStringList tw = wordsOf(text);
    if (tw.size() < 2) return none;
    static const QRegularExpression twoLetters(QStringLiteral("\\w\\w"));
    if (tw[1].size() == 2 && twoLetters.match(tw[1]).hasMatch())   // a directional call
        return tw.size() > 2 ? tw[2] : none;
    if (text.contains(QLatin1Char(';'))) return tw.size() > 3 ? tw[3] : none;   // a combined message
    return tw[1];
}

const QList<QPair<QString, QString>>& Ft8DecodeFilter::abbreviations()
{
    // mainwindow.cpp 6579-6598, in WSJT-X's order.
    static const QList<QPair<QString, QString>> list = {
        {QStringLiteral("Islands"), QStringLiteral("Is.")}, {QStringLiteral("Island"), QStringLiteral("Is.")},
        {QStringLiteral("North "), QStringLiteral("N. ")}, {QStringLiteral("Northern "), QStringLiteral("N. ")},
        {QStringLiteral("South "), QStringLiteral("S. ")}, {QStringLiteral("East "), QStringLiteral("E. ")},
        {QStringLiteral("Eastern "), QStringLiteral("E. ")}, {QStringLiteral("West "), QStringLiteral("W. ")},
        {QStringLiteral("Western "), QStringLiteral("W. ")}, {QStringLiteral("Central "), QStringLiteral("C. ")},
        {QStringLiteral(" and "), QStringLiteral(" & ")}, {QStringLiteral("Republic"), QStringLiteral("Rep.")},
        {QStringLiteral("United States of America"), QStringLiteral("U.S.A.")},
        {QStringLiteral("United States"), QStringLiteral("U.S.A.")},
        {QStringLiteral("Fed. Rep. of "), QString()}, {QStringLiteral("French "), QStringLiteral("Fr.")},
        {QStringLiteral("Asiatic"), QStringLiteral("AS")}, {QStringLiteral("European"), QStringLiteral("EU")},
        {QStringLiteral("African"), QStringLiteral("AF")},
    };
    return list;
}

QString Ft8DecodeFilter::territoryName(const QString& entityName)
{
    QString n = entityName;
    for (const auto& a : abbreviations()) n.replace(a.first, a.second);
    return n;
}

QList<Ft8DecodeFilter::CountryName> Ft8DecodeFilter::countryNames(const CtyDatParser& cty)
{
    QList<CountryName> out;
    for (const DxccEntity& e : cty.entities()) out.append({territoryName(e.name), e.primaryPrefix, e.continent});
    std::sort(out.begin(), out.end(), [](const CountryName& a, const CountryName& b) {
        const int c = a.name.compare(b.name, Qt::CaseInsensitive);
        return c != 0 ? c < 0 : a.prefix < b.prefix;
    });
    return out;
}

int Ft8DecodeFilter::territoryMatches(const CtyDatParser& cty, const QString& territory)
{
    if (territory.isEmpty()) return 0;
    int n = 0;
    for (const DxccEntity& e : cty.entities())
        if (inTerritory(e.name, territory)) ++n;
    return n;
}

bool Ft8DecodeFilter::inTerritory(const QString& entityName, const QString& territory)
{
    return !territory.isEmpty() && territoryName(entityName).contains(territory);
}

bool Ft8DecodeFilter::hidden(const QString& message, const Ft8ToolConfig::Filters& f, const Ft8FilterContext& ctx)
{
    // CQ only (displaytext.cpp:515): everything but CQ, CQDX, QRZ (and 73 / RR73) is kept out.
    if (f.cqOnly && !isCqMessage(message, ctx.also73)) return true;
    // BP: WSJT-X tests !cbBypass at each of the rules below; CQ only is not one of them (8454-8459).
    if (ctx.bypass) return false;

    const QString text = filterText(message);
    const Ft8Message msg = Ft8Message::parse(message.toUpper());
    const QString call = msg.from;   // WSJT-X's deCall
    const bool wordOnly = f.callingOnly;
    const QString subject = wordOnly ? callingWord(message) : text;

    const bool pass = f.alwaysPassOn && anyEntry(f.alwaysPass, subject, wordOnly);
    if (!pass) {
        if (f.hideListOn && anyEntry(f.hideList, subject, wordOnly)) return true;
        if (f.showOnlyOn && !anyEntry(f.showOnly, subject, wordOnly)) return true;

        const DxccEntity* e = (ctx.cty && !call.isEmpty()) ? ctx.cty->entityForCallsign(call) : nullptr;
        if (e) {
            for (size_t i = 0; i < 4; ++i)
                if (f.hideTerritory[i] && inTerritory(e->name, f.territory[i])) return true;
            if (f.hideContinents.contains(e->continent)) return true;
        }
        if (f.hideWorkedBand && !call.isEmpty() && ctx.worked && ctx.worked->callWorked(call, ctx.band, ctx.mode))
            return true;
    }

    // After the block above, so Always Pass does not reach them (mainwindow.cpp 6796-6820).
    if (f.hideIgnored && inList(f.ignoreList, call)) return true;
    if (f.hideWorkedToday && !call.isEmpty() && ctx.worked) {
        const QDate last = ctx.worked->lastQsoDate(call);
        if (last.isValid() && (last == ctx.today || (f.twoDays && last == ctx.today.addDays(-1)))) return true;
    }
    return false;
}

bool Ft8DecodeFilter::hiddenByLists(const QString& message, const Ft8ToolConfig::Filters& f,
                                    const Ft8FilterContext&)
{
    const QString text = filterText(message);
    const bool wordOnly = f.callingOnly;
    const QString subject = wordOnly ? callingWord(message) : text;
    if (f.alwaysPassOn && anyEntry(f.alwaysPass, subject, wordOnly)) return false;
    return (f.hideListOn && anyEntry(f.hideList, subject, wordOnly))
        || (f.showOnlyOn && !anyEntry(f.showOnly, subject, wordOnly));
}

QSet<QString> Ft8DecodeFilter::highlightKeys(const QString& message, const Ft8ToolConfig::Filters& f,
                                             const Ft8FilterContext& ctx)
{
    QSet<QString> keys;
    const QString call = Ft8Message::parse(message.toUpper()).from;
    if (call.isEmpty()) return keys;

    if (ctx.worked && ctx.worked->callWorked(call, ctx.band, ctx.mode)) keys.insert(QStringLiteral("workedBand"));
    // Not in WSJT-X: worked before on any band (an empty band is any band), by mode as "on band".
    if (ctx.worked && ctx.worked->callWorked(call, QString(), ctx.mode)) keys.insert(QStringLiteral("worked"));
    if (ctx.worked) {
        const QDate last = ctx.worked->lastQsoDate(call);
        if (last.isValid() && (last == ctx.today || (f.twoDays && last == ctx.today.addDays(-1))))
            keys.insert(QStringLiteral("workedToday"));
    }
    if (inList(f.ignoreList, call)) keys.insert(QStringLiteral("ignored"));
    if (const DxccEntity* e = ctx.cty ? ctx.cty->entityForCallsign(call) : nullptr)
        for (size_t i = 0; i < 4; ++i)
            if (inTerritory(e->name, f.territory[i])) keys.insert(QStringLiteral("territory%1").arg(i + 1));
    // "Highlight Whitelist entries": the call has an entry in it (mainwindow.cpp 7176).
    if (call.size() > 2 && anyEntry(f.showOnly, call, false)) keys.insert(QStringLiteral("whitelist"));
    return keys;
}

} // namespace AetherSDR
