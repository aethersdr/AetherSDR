#include "models/Ft8ToolConfig.h"

#include <QDateTime>
#include <QTimeZone>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cstdio>

// The FT8/FT4 tool settings document, through its pure functions only (no AppSettings): a save never loses what it
// does not know (another version's keys, other named sets, a newer schema), and bad input is read as defaults.

namespace {

using AetherSDR::Ft8ToolConfig;

int fail(const char* message)
{
    std::fprintf(stderr, "ft8_config_test: %s\n", message);
    return 1;
}

QJsonObject parse(const char* json)
{
    return QJsonDocument::fromJson(QByteArray(json)).object();
}

int testUnknownKeysSurvive()
{
    const QJsonObject existing = parse(R"({
        "schema": 1, "active": "Default", "future": [1, 2],
        "sets": {
            "Default": { "station": {"myCall": "OLD", "diplomat": "x"}, "extra": {"k": 1},
                         "waterfall": {"startHz": 200, "zoom": 3},
                         "display": {"miles": true, "sparkle": 9} },
            "Contest": { "station": {"myCall": "N0CALL"} }
        }})");
    Ft8ToolConfig c = Ft8ToolConfig::fromDocument(existing);
    c.station.myCall = QStringLiteral("K5PTB");
    const QJsonObject out = Ft8ToolConfig::toDocument(existing, c);

    if (out.value("future").toArray().size() != 2) return fail("unknown top-level key lost");
    const QJsonObject sets = out.value("sets").toObject();
    if (sets.value("Contest").toObject().value("station").toObject().value("myCall").toString()
        != "N0CALL")
        return fail("another set was changed or lost");
    const QJsonObject def = sets.value("Default").toObject();
    if (def.value("extra").toObject().value("k").toInt() != 1) return fail("unknown section lost");
    if (def.value("station").toObject().value("diplomat").toString() != "x")
        return fail("unknown key in a known section lost");
    if (def.value("waterfall").toObject().value("zoom").toInt() != 3)
        return fail("unknown key in the waterfall section lost");
    if (def.value("display").toObject().value("sparkle").toInt() != 9)
        return fail("unknown key in the display section lost");
    if (!def.value("display").toObject().value("miles").toBool() || !Ft8ToolConfig::fromDocument(out).display.miles)
        return fail("a stored display field was not kept");
    if (def.value("station").toObject().value("myCall").toString() != "K5PTB")
        return fail("the edited field was not written");
    if (def.value("waterfall").toObject().value("startHz").toInt() != 200)
        return fail("an unedited known field changed");

    // The active set is the one read and written.
    const QJsonObject other = parse(R"({"active":"Contest","sets":{
        "Default":{"station":{"myCall":"AAA"}},"Contest":{"station":{"myCall":"bbb"}}}})");
    Ft8ToolConfig oc = Ft8ToolConfig::fromDocument(other);
    if (oc.station.myCall != "BBB") return fail("the active set is not the one read");
    oc.station.myCall = QStringLiteral("CCC");
    const QJsonObject os = Ft8ToolConfig::toDocument(other, oc).value("sets").toObject();
    if (os.value("Default").toObject().value("station").toObject().value("myCall").toString() != "AAA"
        || os.value("Contest").toObject().value("station").toObject().value("myCall").toString() != "CCC")
        return fail("the active set is not the one written");
    return 0;
}

int testBadInput()
{
    // Not an object at all: QJsonDocument gives an empty object.
    if (!(Ft8ToolConfig::fromDocument(QJsonDocument::fromJson("garbage{").object()) == Ft8ToolConfig{}))
        return fail("a corrupt document must give the defaults");

    for (const char* json : {R"({"sets": 5})", R"({"sets": []})", R"({"sets": {"Default": 7}})",
                             R"({"sets": {"Default": {"station": "x", "decoder": [], "waterfall": 1}}})",
                             R"({"active": 3, "sets": null})"}) {
        if (!(Ft8ToolConfig::fromDocument(parse(json)) == Ft8ToolConfig{}))
            return fail("a malformed sets structure must give the defaults");
    }

    // Wrong field types fall back per field.
    const Ft8ToolConfig c = Ft8ToolConfig::fromDocument(parse(
        R"({"sets":{"Default":{"station":{"myCall":5,"autoGrid":"yes"},
            "decoder":{"depth":"deep","hideAp":"yes"},"display":{"miles":"x","showDxcc":0},
            "waterfall":{"startHz":"x","palette":"fire"}}}})"));
    if (c.station.myCall != "" || c.station.autoGrid || c.decoder.depth != 3
        || c.waterfall.startHz != 100 || c.waterfall.palette != "fire"
        || c.decoder.hideAp || c.display.miles || !c.display.showDxcc)
        return fail("a wrong-typed field must fall back alone");

    // Saving over a non-object sets still writes a usable document.
    Ft8ToolConfig s;
    s.station.myCall = QStringLiteral("K5PTB");
    const QJsonObject doc = Ft8ToolConfig::toDocument(parse(R"({"sets": 5})"), s);
    if (!(Ft8ToolConfig::fromDocument(doc) == s)) return fail("toDocument over a bad sets value");
    return 0;
}

int testNewerSchema()
{
    const QJsonObject newer = parse(R"({"schema": 7, "novel": {"a": 1},
        "sets": {"Default": {"decoder": {"depth": 1, "quantum": true}}}})");
    Ft8ToolConfig c = Ft8ToolConfig::fromDocument(newer);
    if (c.decoder.depth != 1) return fail("a newer schema is still read for known fields");
    c.decoder.depth = 2;
    const QJsonObject out = Ft8ToolConfig::toDocument(newer, c);
    if (out.value("schema").toInt() != 7) return fail("a newer schema number must be kept");
    if (out.value("novel").toObject().value("a").toInt() != 1) return fail("a newer top-level key lost");
    const QJsonObject dc = out.value("sets").toObject().value("Default").toObject()
                               .value("decoder").toObject();
    if (dc.value("quantum").toBool() != true || dc.value("depth").toInt() != 2)
        return fail("a newer key lost or the edit missing");
    return 0;
}

// What the operator typed or chose on the Colors, Filters and Alerts pages comes back after a save.
int testColorsFiltersAlertsKept()
{
    Ft8ToolConfig c;
    c.highlight.rules.move(0, 3);
    c.highlight.rules[1].enabled = !c.highlight.rules[1].enabled;
    c.highlight.rules[2].color = QStringLiteral("#123456");
    c.highlight.lotwDays = 90;
    c.filters.hideListOn = true;
    c.filters.hideList = {QStringLiteral("K1ABC")};
    c.filters.showOnly = {QStringLiteral("DX")};
    c.filters.alwaysPass = {QStringLiteral("POTA")};
    c.filters.ignoreList = {QStringLiteral("W9XYZ")};
    c.filters.territory[2] = QStringLiteral("Germany");
    c.filters.hideContinents = {QStringLiteral("EU")};
    c.alerts.enabled = true;
    c.alerts.categories = {QStringLiteral("myCall")};
    c.alerts.wanted = {QStringLiteral("VP8;")};
    c.normalize();
    if (c.filters.hideList.isEmpty() || c.filters.ignoreList.isEmpty() || c.alerts.wanted.isEmpty())
        return fail("normalize dropped a list");
    if (!(Ft8ToolConfig::fromDocument(Ft8ToolConfig::toDocument({}, c)) == c))
        return fail("a color, filter or alert setting was lost");
    return 0;
}

} // namespace

int main()
{
    if (int rc = testUnknownKeysSurvive()) return rc;
    if (int rc = testBadInput()) return rc;
    if (int rc = testNewerSchema()) return rc;
    if (int rc = testColorsFiltersAlertsKept()) return rc;
    std::puts("ft8_config_test: ok");
    return 0;
}
