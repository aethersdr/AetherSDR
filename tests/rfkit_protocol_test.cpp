// Pure-codec tests for the RF-KIT REST/JSON protocol layer.
//
// Two things matter here:
//
//  1. The documents are asserted against the shapes in the vendor's "RFKIT API
//     and SDK Documentation" (OpenAPI 0.9.0), not against this codec's own
//     output (constitution Principle I/IV).
//
//  2. These bytes come straight off a LAN peer (Principle VII): oversized
//     bodies, non-JSON, wrong shapes, out-of-range antennas and control enums
//     the codec cannot interpret must all yield nullopt rather than a
//     half-filled struct, and the request builders must refuse out-of-range
//     antennas so they never reach the wire.

#include "core/RfkitProtocol.h"

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>
#include <cstdio>

using namespace AetherSDR::Rfkit;

namespace {

int g_failed = 0;

void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) {
        ++g_failed;
    }
}

bool nearlyEqual(float a, float b, float tolerance = 0.001f)
{
    return std::fabs(a - b) <= tolerance;
}

const QByteArray kPowerJson =
    R"({"temperature":{"value":41.5,"unit":"°C"},"voltage":{"value":50.2,"unit":"V"},)"
    R"("current":{"value":12.3,"unit":"A"},"forward":{"value":1200,"max_value":1500,"unit":"W"},)"
    R"("reflected":{"value":30,"max_value":300,"unit":"W"},)"
    R"("swr":{"value":1.4,"max_value":10.0,"unit":""}})";

}  // namespace

int main()
{
    // ── /power ────────────────────────────────────────────────────────────
    {
        const auto p = parsePower(kPowerJson);
        report("parsePower decodes a well-formed document", p.has_value());
        if (p) {
            report("forward watts and the device's own full scale",
                   p->forward.value == 1200 && p->forward.maxValue == 1500 && p->forward.unit == "W");
            report("reflected watts and full scale", p->reflected.value == 30 && p->reflected.maxValue == 300);
            report("swr is a float", nearlyEqual(p->swr.value, 1.4f) && nearlyEqual(p->swr.maxValue, 10.0f));
            report("temperature/voltage/current decode",
                   nearlyEqual(p->temperature.value, 41.5f) && nearlyEqual(p->voltage.value, 50.2f)
                       && nearlyEqual(p->current.value, 12.3f));
            report("units are carried through", p->current.unit == "A" && p->voltage.unit == "V");
        }
    }
    {
        // max_value is descriptive: absent means "not reported" (0), not a failure.
        const auto p = parsePower(
            R"({"temperature":{"value":30,"unit":"C"},"voltage":{"value":50,"unit":"V"},)"
            R"("current":{"value":1,"unit":"A"},"forward":{"value":0,"unit":"W"},)"
            R"("reflected":{"value":0,"unit":"W"},"swr":{"value":1.0,"unit":""}})");
        report("a missing max_value decodes as 0 (not reported)",
               p.has_value() && p->forward.maxValue == 0 && p->reflected.maxValue == 0);
    }
    report("parsePower rejects a document missing a required block",
           !parsePower(R"({"forward":{"value":1,"max_value":2,"unit":"W"}})").has_value());
    report("parsePower rejects a non-numeric value",
           !parsePower(
               R"({"temperature":{"value":"hot","unit":"C"},"voltage":{"value":1,"unit":"V"},)"
               R"("current":{"value":1,"unit":"A"},"forward":{"value":1,"unit":"W"},)"
               R"("reflected":{"value":1,"unit":"W"},"swr":{"value":1,"unit":""}})").has_value());
    report("parsePower rejects non-JSON", !parsePower("<html>not an api</html>").has_value());
    report("parsePower rejects an empty body", !parsePower(QByteArray()).has_value());
    report("parsePower rejects a JSON array", !parsePower("[1,2,3]").has_value());
    {
        // Principle VII: a body larger than any endpoint can legitimately send
        // is dropped without parsing.
        QByteArray huge = kPowerJson;
        huge.append(QByteArray(kMaxBodyBytes, ' '));
        report("an oversized body is rejected", !parsePower(huge).has_value());
    }

    // ── /data ─────────────────────────────────────────────────────────────
    {
        const auto d = parseData(
            R"({"band":{"value":20,"unit":"m"},"frequency":{"value":14200,"unit":"kHz"},"status":"High SWR"})");
        report("parseData decodes band, frequency and status",
               d.has_value() && d->band.value == 20 && d->band.unit == "m"
                   && d->frequency.value == 14200 && d->status == "High SWR");
    }
    report("parseData rejects a document without a frequency",
           !parseData(R"({"band":{"value":20,"unit":"m"},"status":"OK"})").has_value());

    // ── /info ─────────────────────────────────────────────────────────────
    {
        const auto i = parseInfo(
            R"({"device":"RFKIT","software_version":{"GUI":12,"controller":34},"custom_device_name":"Shack amp"})");
        report("parseInfo decodes identity and versions",
               i.has_value() && i->device == "RFKIT" && i->customName == "Shack amp"
                   && i->guiVersion == 12 && i->controllerVersion == 34);
    }
    report("parseInfo rejects a document with no device name",
           !parseInfo(R"({"software_version":{"GUI":1,"controller":2}})").has_value());

    // ── /tuner ────────────────────────────────────────────────────────────
    {
        const auto t = parseTuner(
            R"({"mode":"AUTO","setup":"CL","L":{"value":12,"unit":"nH"},"C":{"value":340,"unit":"pF"},)"
            R"("tuned_frequency":{"value":14200,"unit":"kHz"},"segment_size":{"value":50,"unit":"kHz"}})");
        report("parseTuner decodes mode, setup and the L/C network",
               t.has_value() && t->mode == TunerMode::Auto && t->setup == TunerSetup::CL
                   && t->l && t->l->value == 12 && t->c && t->c->value == 340);
    }
    {
        const auto t = parseTuner(R"({"mode":"BYPASS"})");
        report("parseTuner needs only mode; the rest is optional",
               t.has_value() && t->mode == TunerMode::Bypass && t->setup == TunerSetup::Unknown
                   && !t->l && !t->c);
    }
    {
        // The OpenAPI enum lists the literal false beside the names.
        const auto asBool = parseTuner(R"({"mode":false})");
        const auto asString = parseTuner(R"({"mode":"false"})");
        report("the document's literal false decodes as tuner OFF (boolean and string)",
               asBool && asBool->mode == TunerMode::Off && asString && asString->mode == TunerMode::Off);
    }
    report("an unknown tuner mode is Unknown rather than a rejection",
           parseTuner(R"({"mode":"WARP"})")->mode == TunerMode::Unknown);
    report("parseTuner rejects a document with no mode", !parseTuner(R"({"setup":"CL"})").has_value());
    report("the word OFF (what a real RF2K-S sends for a switched-off tuner) decodes as Off",
           parseTuner(R"({"mode": "OFF"})")->mode == TunerMode::Off);

    // The four states a real RF2K-S gave for the header pill, plus OFF.
    {
        const auto pillOf = [](const char* json) { return tunerPill(*parseTuner(json)); };
        report("AUTO reads as ATU IN",
               pillOf(R"({"mode": "AUTO", "setup": "CL", "L": {"value": 755, "unit": "nH"}, "C": {"value": 439, "unit": "pF"}})")
                   == TunerPill::On);
        report("MANUAL with a CL network reads as ATU MAN",
               pillOf(R"({"mode": "MANUAL", "setup": "CL", "L": {"value": 0, "unit": "nH"}, "C": {"value": 0, "unit": "pF"}})")
                   == TunerPill::Manual);
        report("MANUAL with the BYPASS setup reads as ATU MAN BYP",
               pillOf(R"({"mode": "MANUAL", "setup": "BYPASS", "tuned_frequency": {"value": 7188, "unit": "kHz"}})")
                   == TunerPill::ManualBypass);
        report("mode BYPASS (nothing else sent) reads as ATU BYP",
               pillOf(R"({"mode": "BYPASS"})") == TunerPill::Bypass);
        report("mode OFF reads as ATU OFF", pillOf(R"({"mode": "OFF"})") == TunerPill::Off);
        report("a tune in progress still reads as ATU IN",
               pillOf(R"({"mode": "AUTO_TUNING_FROM_AUTO", "setup": "CL"})") == TunerPill::On);
        report("AUTO with setup NOT TUNED reads as ATU NO TUNE (transmission is blocked)",
               pillOf(R"({"mode": "AUTO", "setup": "NOT TUNED"})") == TunerPill::NotTuned);
        report("MANUAL with setup NOT TUNED also reads as ATU NO TUNE",
               pillOf(R"({"mode": "MANUAL", "setup": "NOT TUNED"})") == TunerPill::NotTuned);
        report("a tune in progress from an untuned state reads as ATU IN, not NO TUNE",
               pillOf(R"({"mode": "AUTO_TUNING_FROM_AUTO", "setup": "NOT TUNED"})") == TunerPill::On);
        report("BYPASS and OFF win over a NOT TUNED setup",
               pillOf(R"({"mode": "BYPASS", "setup": "NOT TUNED"})") == TunerPill::Bypass
                   && pillOf(R"({"mode": "OFF", "setup": "NOT TUNED"})") == TunerPill::Off);
        report("ATU NO TUNE is red and still allows a tune",
               tunerPillLabel(TunerPill::NotTuned) == "ATU NO TUNE" && !tunerPillInUse(TunerPill::NotTuned)
                   && tunerPillIsAlert(TunerPill::NotTuned)
                   && tuneAllowed(*parseTuner(R"({"mode": "AUTO", "setup": "NOT TUNED"})")));
        report("an unknown mode gives the neutral pill", pillOf(R"({"mode": "WARP"})") == TunerPill::Unknown);

        // The whole mode x setup table, pinned (RFC #6712). Precedence: an
        // unknown mode is neutral; Off and Bypass win over any setup; a tune in
        // progress is IN; otherwise NOT TUNED (red) beats the rest, and only a
        // MANUAL mode reads the BYPASS setup as MAN BYP.
        {
            const TunerMode modes[] = {TunerMode::Unknown, TunerMode::Bypass, TunerMode::Manual,
                                       TunerMode::AutoTuning, TunerMode::Auto, TunerMode::Off};
            const TunerSetup setups[] = {TunerSetup::Unknown, TunerSetup::NotTuned, TunerSetup::Bypass,
                                         TunerSetup::CL, TunerSetup::LC};
            const auto expected = [](TunerMode m, TunerSetup su) {
                switch (m) {
                case TunerMode::Unknown:    return TunerPill::Unknown;
                case TunerMode::Bypass:     return TunerPill::Bypass;
                case TunerMode::Off:        return TunerPill::Off;
                case TunerMode::AutoTuning: return TunerPill::On;
                case TunerMode::Auto:
                    return su == TunerSetup::NotTuned ? TunerPill::NotTuned : TunerPill::On;
                case TunerMode::Manual:
                    return su == TunerSetup::NotTuned ? TunerPill::NotTuned
                           : su == TunerSetup::Bypass ? TunerPill::ManualBypass : TunerPill::Manual;
                }
                return TunerPill::Unknown;
            };
            bool all = true;
            bool noRedUnknown = true;
            for (const TunerMode m : modes) {
                for (const TunerSetup su : setups) {
                    Tuner t;
                    t.mode = m;
                    t.setup = su;
                    const TunerPill got = tunerPill(t);
                    all = all && got == expected(m, su);
                    if (m == TunerMode::Unknown || su == TunerSetup::Unknown) {
                        // Unknown never reads as the red NO TUNE.
                        noRedUnknown = noRedUnknown
                            && !(m == TunerMode::Unknown && tunerPillIsAlert(got))
                            && !(su == TunerSetup::Unknown && got == TunerPill::NotTuned);
                    }
                }
            }
            report("the full tuner mode x setup table maps as documented (30 cases)", all);
            report("an unknown mode or setup never reads as the red ATU NO TUNE", noRedUnknown);
        }
        report("pill labels use the KPA1500's ATU wording",
               tunerPillLabel(TunerPill::On) == "ATU IN" && tunerPillLabel(TunerPill::Manual) == "ATU MAN"
                   && tunerPillLabel(TunerPill::ManualBypass) == "ATU MAN BYP"
                   && tunerPillLabel(TunerPill::Bypass) == "ATU BYP"
                   && tunerPillLabel(TunerPill::Off) == "ATU OFF");
        report("green only when the tuner is in use (On, Manual)",
               tunerPillInUse(TunerPill::On) && tunerPillInUse(TunerPill::Manual)
                   && !tunerPillInUse(TunerPill::ManualBypass) && !tunerPillInUse(TunerPill::Bypass)
                   && !tunerPillInUse(TunerPill::Off) && !tunerPillInUse(TunerPill::Unknown));
        report("only NO TUNE is an alert; BYP, MAN BYP, OFF and the in-use states are not",
               !tunerPillIsAlert(TunerPill::On) && !tunerPillIsAlert(TunerPill::Manual)
                   && !tunerPillIsAlert(TunerPill::ManualBypass) && !tunerPillIsAlert(TunerPill::Bypass)
                   && !tunerPillIsAlert(TunerPill::Off) && !tunerPillIsAlert(TunerPill::Unknown));
        report("a tune is allowed in manual bypass but not in BYPASS or OFF",
               tuneAllowed(*parseTuner(R"({"mode": "MANUAL", "setup": "BYPASS"})"))
                   && !tuneAllowed(*parseTuner(R"({"mode": "BYPASS"})"))
                   && !tuneAllowed(*parseTuner(R"({"mode": "OFF"})")));
    }
    report("a tune in progress (AUTO_TUNING_FROM_AUTO) decodes as AutoTuning",
           parseTuner(R"({"mode":"AUTO_TUNING_FROM_AUTO","setup":"CL"})")->mode == TunerMode::AutoTuning);
    report("plain AUTO_TUNING still decodes as AutoTuning",
           parseTuner(R"({"mode":"AUTO_TUNING"})")->mode == TunerMode::AutoTuning);

    // ── PUT /tuner (modified servers only) ────────────────────────────────
    report("the tune start body is exact",
           buildTunerStartBody() == QByteArray(R"({"tuner_mode":"START"})"));
    {
        const auto mk = [](TunerMode m) { Tuner t; t.mode = m; return t; };
        report("a tune is allowed only from automatic or manual mode",
               tuneAllowed(mk(TunerMode::Auto)) && tuneAllowed(mk(TunerMode::Manual))
                   && !tuneAllowed(mk(TunerMode::Off)) && !tuneAllowed(mk(TunerMode::Bypass))
                   && !tuneAllowed(mk(TunerMode::AutoTuning)) && !tuneAllowed(mk(TunerMode::Unknown)));
    }

    // ── Tune drive window (manual section 7.2: 4 to 39 W, 10 W recommended) ─
    {
        const auto driveAt = [](int watts, const char* unit = "W") {
            Power p;
            p.forward.value = watts;
            p.forward.unit = QString::fromLatin1(unit);
            return tuneDrive(p);
        };
        report("3 W is outside the tuning range", driveAt(3) == TuneDrive::Outside);
        report("4 W is the bottom of the range, flagged low", driveAt(4) == TuneDrive::Low);
        report("9 W is in range but under the recommended 10 W", driveAt(9) == TuneDrive::Low);
        report("10 W is recommended", driveAt(10) == TuneDrive::Good);
        report("39 W is the top of the range", driveAt(39) == TuneDrive::Good);
        report("40 W is outside the tuning range", driveAt(40) == TuneDrive::Outside);
        report("an idle amplifier (0 W) is outside the range", driveAt(0) == TuneDrive::Outside);
        report("an unexpected unit gives no verdict", driveAt(13, "kW") == TuneDrive::Unknown);
        report("an unset unit is read as watts", driveAt(13, "") == TuneDrive::Good);
    }

    // ── /operate-mode ─────────────────────────────────────────────────────
    report("OPERATE decodes", parseOperateMode(R"({"operate_mode":"OPERATE"})") == OperateMode::Operate);
    report("STANDBY decodes", parseOperateMode(R"({"operate_mode":"STANDBY"})") == OperateMode::Standby);
    // A control state this codec cannot interpret is refused, never guessed.
    report("an unknown operate mode is rejected, not guessed to a default",
           !parseOperateMode(R"({"operate_mode":"BOOST"})").has_value());
    report("a lower-case operate mode is rejected (the enum is exact)",
           !parseOperateMode(R"({"operate_mode":"operate"})").has_value());
    report("a missing operate_mode is rejected", !parseOperateMode("{}").has_value());

    // ── /operational-interface ────────────────────────────────────────────
    {
        const auto s = parseInterface(R"({"operational_interface":"TCI","error":"link lost"})");
        report("parseInterface decodes the interface and the read-only error",
               s.has_value() && s->active == OperationalInterface::Tci && s->error == "link lost");
    }
    report("all four interfaces decode",
           parseInterface(R"({"operational_interface":"UNIV"})")->active == OperationalInterface::Univ
               && parseInterface(R"({"operational_interface":"CAT"})")->active == OperationalInterface::Cat
               && parseInterface(R"({"operational_interface":"UDP"})")->active == OperationalInterface::Udp);
    report("an unknown interface is rejected",
           !parseInterface(R"({"operational_interface":"RS232"})").has_value());

    // ── Antennas ──────────────────────────────────────────────────────────
    {
        const auto a = parseAntenna(R"({"type":"INTERNAL","number":3})");
        report("an internal antenna decodes",
               a.has_value() && a->type == AntennaType::Internal && a->number == 3);
    }
    {
        // A real RF2K-S lists the external entry with no number while it is
        // not active...
        const auto a = parseAntenna(R"({"type":"EXTERNAL"})");
        report("the un-numbered external antenna decodes",
               a.has_value() && a->type == AntennaType::External && a->number == 0);
        // ...and the API document gives it a number (the external switch port,
        // readOnly) otherwise. The selection itself carries none.
        const auto b = parseAntenna(R"({"type":"EXTERNAL","number":16})");
        report("a number on the external antenna is not part of the selection",
               b.has_value() && b->type == AntennaType::External && b->number == 0);
    }
    report("internal antenna 5 is out of range (the API allows 1-4)",
           !parseAntenna(R"({"type":"INTERNAL","number":5})").has_value());
    report("internal antenna 0 is out of range",
           !parseAntenna(R"({"type":"INTERNAL","number":0})").has_value());
    report("an unknown antenna type is rejected",
           !parseAntenna(R"({"type":"MAGIC","number":1})").has_value());
    report("a non-integer antenna number is rejected",
           !parseAntenna(R"({"type":"INTERNAL","number":"one"})").has_value());
    {
        const auto list = parseAntennas(
            R"([{"type":"INTERNAL","number":1,"state":"ACTIVE"},)"
            R"({"type":"INTERNAL","number":2,"state":"AVAILABLE"},)"
            R"({"type":"EXTERNAL","state":"DISABLED"}])");
        report("parseAntennas decodes the list with states",
               list.has_value() && list->size() == 3
                   && list->at(0).state == AntennaState::Active
                   && list->at(1).state == AntennaState::Available
                   && list->at(2).state == AntennaState::Disabled
                   && list->at(2).antenna.type == AntennaType::External);
    }
    {
        // One bad entry costs only itself.
        const auto list = parseAntennas(
            R"([{"type":"INTERNAL","number":9,"state":"ACTIVE"},)"
            R"({"type":"INTERNAL","number":2,"state":"WARM"},)"
            R"(7,{"type":"INTERNAL","number":4,"state":"AVAILABLE"}])");
        report("malformed antenna entries are skipped, valid ones survive",
               list.has_value() && list->size() == 1 && list->at(0).antenna.number == 4);
    }
    {
        // The shape a real RF2K-S sends: the list wrapped in {"antennas":[...]}.
        const auto list = parseAntennas(
            R"({"antennas":[{"type":"INTERNAL","number":1,"state":"ACTIVE"},)"
            R"({"type":"INTERNAL","number":2,"state":"AVAILABLE"},)"
            R"({"type":"INTERNAL","number":3,"state":"DISABLED"},)"
            R"({"type":"INTERNAL","number":4,"state":"DISABLED"},)"
            R"({"type":"EXTERNAL","state":"AVAILABLE"}]})");
        report("parseAntennas accepts the list wrapped in an object",
               list.has_value() && list->size() == 5
                   && list->at(0).state == AntennaState::Active
                   && list->at(1).state == AntennaState::Available
                   && list->at(2).state == AntennaState::Disabled
                   && list->at(4).antenna.type == AntennaType::External
                   && list->at(4).antenna.number == 0
                   && list->at(4).state == AntennaState::Available);
    }
    {
        // The vendor's example for an active external antenna: the entry
        // carries the external switch port (1-16).
        const auto list = parseAntennas(
            R"([{"type":"INTERNAL","number":1,"state":"AVAILABLE"},)"
            R"({"type":"EXTERNAL","number":16,"state":"ACTIVE"}])");
        report("an external entry keeps the switch port it reports",
               list.has_value() && list->size() == 2
                   && list->at(1).antenna.type == AntennaType::External
                   && list->at(1).state == AntennaState::Active
                   && list->at(1).externalPort == 16);
        const auto none = parseAntennas(R"([{"type":"EXTERNAL","state":"AVAILABLE"}])");
        report("an external entry without a number has no port",
               none.has_value() && none->size() == 1 && none->at(0).externalPort == 0);
        const auto bad = parseAntennas(R"([{"type":"EXTERNAL","number":17,"state":"ACTIVE"}])");
        report("an out-of-range external port is dropped, the entry kept",
               bad.has_value() && bad->size() == 1 && bad->at(0).externalPort == 0
                   && bad->at(0).state == AntennaState::Active);
    }
    report("an antenna list that is not an array is rejected",
           !parseAntennas(R"({"type":"INTERNAL","number":1,"state":"ACTIVE"})").has_value());
    report("an empty antenna array is a valid, empty list",
           parseAntennas("[]").has_value() && parseAntennas("[]")->isEmpty());

    // ── Error body ────────────────────────────────────────────────────────
    {
        const auto e = parseApiError(R"({"status":"error","reason":"Function currently disabled"})");
        report("parseApiError decodes status and reason",
               e.has_value() && e->status == "error" && e->reason == "Function currently disabled");
    }
    report("parseApiError rejects non-JSON", !parseApiError("Conflict").has_value());

    // ── Request builders ──────────────────────────────────────────────────
    {
        const QJsonObject o = QJsonDocument::fromJson(buildOperateModeBody(OperateMode::Operate)).object();
        report("OPERATE body", o.value("operate_mode").toString() == "OPERATE" && o.size() == 1);
        const QJsonObject s = QJsonDocument::fromJson(buildOperateModeBody(OperateMode::Standby)).object();
        report("STANDBY body", s.value("operate_mode").toString() == "STANDBY");
    }
    {
        // The API document marks ExternalAntenna.number readOnly, so the request
        // carries none. (Not observed on a unit: nobody has tried it.)
        report("external antenna body carries no number",
               buildAntennaBody({AntennaType::External, 0}) == QByteArray(R"({"type":"EXTERNAL"})"));
    }
    {
        const QJsonObject o = QJsonDocument::fromJson(
            buildAntennaBody({AntennaType::Internal, 4})).object();
        report("internal antenna body",
               o.value("type").toString() == "INTERNAL" && o.value("number").toInt() == 4);
    }
    report("an out-of-range internal antenna is never built",
           buildAntennaBody({AntennaType::Internal, 5}).isEmpty()
               && buildAntennaBody({AntennaType::Internal, 0}).isEmpty());
    report("a numbered external antenna is never built",
           buildAntennaBody({AntennaType::External, 1}).isEmpty()
               && buildAntennaBody({AntennaType::External, -1}).isEmpty());
    {
        // A built body must round-trip through the parser the device's reply uses.
        const auto round = parseAntenna(buildAntennaBody({AntennaType::External, 0}));
        report("a built antenna body parses back to the same antenna",
               round.has_value() && *round == Antenna{AntennaType::External, 0});
    }

    // ── Presentation helpers ──────────────────────────────────────────────
    report("temperature in °C passes through", nearlyEqual(temperatureCelsius({40.0f, "°C"}), 40.0f));
    report("temperature in °F is converted", nearlyEqual(temperatureCelsius({104.0f, "°F"}), 40.0f));
    report("frequency in kHz formats as MHz", formatFrequency({14200, "kHz"}) == "14.200 MHz");
    report("frequency in Hz formats as MHz", formatFrequency({7074000, "Hz"}) == "7.074 MHz");
    report("frequency in MHz formats as MHz", formatFrequency({28, "MHz"}) == "28.000 MHz");
    report("an unrecognized frequency unit is shown as given, not mis-scaled",
           formatFrequency({14200, "furlongs"}) == "14200 furlongs");
    report("band is value plus unit", formatBand({20, "m"}) == "20 m");
    report("band with no unit is just the value", formatBand({20, ""}) == "20");
    report("internal antenna label", antennaLabel({AntennaType::Internal, 2}) == "2");
    report("external antenna label", antennaLabel({AntennaType::External, 0}) == "EXT");

    std::printf("\n%d RF-KIT protocol test(s) failed.\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
