// What a log has worked before (WorkedBefore), and the ADIF fields it reads.

#include "core/AdifParser.h"
#include "core/CallsignUtils.h"
#include "core/CtyDatParser.h"
#include "core/WorkedBefore.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool ok, const char* name)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    failures += !ok;
}

QVector<QsoRecord> parse(const QTemporaryDir& dir, const QByteArray& adif)
{
    QFile file(dir.filePath(QStringLiteral("log.adi")));
    if (!file.open(QIODevice::WriteOnly)) { return {}; }
    file.write("<EOH>\n" + adif);
    file.close();
    return AdifParser::parseFile(file.fileName());
}

QByteArray qso(const char* call, const char* band, const char* mode, const char* grid = "", const char* date = "")
{
    const auto field = [](const char* name, const QByteArray& value) {
        return value.isEmpty() ? QByteArray()
                               : '<' + QByteArray(name) + ':' + QByteArray::number(value.size()) + '>' + value;
    };
    return field("CALL", call) + field("BAND", band) + field("MODE", mode) + field("GRIDSQUARE", grid)
        + field("QSO_DATE", date) + "<EOR>\n";
}

void adifFields(const QTemporaryDir& dir)
{
    const QVector<QsoRecord> log = parse(dir,
        qso("G3ABC", "20m", "FT8", "io91wm", "20261207") + qso("K1ABC", "40m", "SSB")
        + qso("K2ABC", "40m", "SSB", "FN", "2026")
        + "<CALL:5>K5ABC<BAND:3>20m<MODE:4>MFSK<SUBMODE:3>ft4<EOR>\n"
        + "<CALL:5>K6ABC<BAND:3>20m<SUBMODE:3>FT8<EOR>\n"
        + "<CALL:5>K7ABC<BAND:3>20m<MODE:3>SSB<SUBMODE:3>USB<EOR>\n"
        + "<CALL:5>K8ABC<BAND:3>20m<MODE:4>mfsk<EOR>\n");
    check(log.size() == 7, "all records parse");
    if (log.size() != 7) { return; }
    check(log[0].gridsquare == "IO91" && log[0].qsoDate == QDate(2026, 12, 7), "grid (4 characters) and date");
    check(log[1].gridsquare.isEmpty() && !log[1].qsoDate.isValid(), "absent fields stay empty");
    check(log[2].gridsquare.isEmpty() && !log[2].qsoDate.isValid(), "fields too short are ignored");
    check(log[3].mode == "FT4" && log[3].modeGroup == "DATA", "MODE MFSK, SUBMODE FT4 is FT4");
    check(log[4].mode == "FT8", "SUBMODE stands in for an absent MODE");
    check(log[5].mode == "SSB", "another MODE is not replaced by its SUBMODE");
    check(log[6].mode == "MFSK" && log[6].modeGroup == "DATA", "MODE MFSK without a SUBMODE is MFSK");
}

void questions(const QTemporaryDir& dir, const CtyDatParser& cty)
{
    const QVector<QsoRecord> log = parse(dir,
        qso("K1ABC", "20m", "FT8", "FN42", "20261201") + qso("K1ABC", "40m", "SSB", "FN43", "20261208")
        + qso("G3ABC/P", "40m", "CW", "", "20261101") + qso("k5abc", "20M", "FT4") + qso("IT9ABC", "20m", "CW")
        + qso("W1XYZ/MM", "15m", "CW", "GG00") + qso("K1ABC", "20m", "FT8", "FN42", "20251201"));
    const auto entity = [&](const WorkedBefore& before, const char* call, const char* band, const char* mode, bool wae = false) {
        const DxccEntity* e = cty.entityForCallsign(call);
        return e && before.entityWorked(*e, band, mode, wae);
    };
    WorkedBefore w;
    check(w.isEmpty() && !w.callWorked("K1ABC", "", ""), "nothing is worked before a log is loaded");
    w.load(log, &cty);
    check(!w.isEmpty(), "a log is loaded");

    check(w.callWorked("K1ABC", "", "") && w.callWorked("k1abc", "20m", "") && w.callWorked("K1ABC", "40m", "PHONE"),
          "call: on any band, on one, in a mode group");
    check(!w.callWorked("K1ABC", "20m", "PHONE") && !w.callWorked("K1ABC", "15m", "") && !w.callWorked("N0CALL", "", ""),
          "call: not in a band and mode it wasn't worked in together, nor at all");
    check(!w.callWorked("K1ABC", "2m", "") && !w.callWorked("K1ABC", "", "RTTY"),
          "call: a band or mode the log never names is not worked");
    check(w.callWorked("K1ABC", "20m", "FT8") && !w.callWorked("K1ABC", "20m", "FT4")
              && w.callWorked("K1ABC", "20m", "DATA") && w.callWorked("K5ABC", "20m", "ft4"),
          "call: FT8 is not FT4, though both are DATA; case doesn't matter");
    check(w.callWorked("G3ABC/P", "40m", "CW") && !w.callWorked("G3ABC", "", "") && !w.callWorked("K1ABC/P", "", ""),
          "call: as logged, so a portable call is another call");

    check(w.gridWorked("fn42ab", "20m", "FT8") && !w.gridWorked("FN42", "40m", "") && !w.gridWorked("FN44", "", ""),
          "grid: its four characters, by band");
    check(w.gridWorked("FN44", "40m", "", true) && !w.gridWorked("JO62", "", "", true), "grid field");

    check(entity(w, "K1ABC", "20m", "FT8") && !entity(w, "G3ABC", "20m", "") && entity(w, "G3ABC", "40m", "CW"),
          "entity, by band");
    check(entity(w, "I2ABC", "20m", "CW") && entity(w, "IT9XYZ", "20m", "CW"),
          "entity: Sicily counts as Italy, as in the ARRL's DXCC list");
    check(!entity(w, "I2ABC", "", "", true) && entity(w, "IT9XYZ", "20m", "CW", true) && entity(w, "K1ABC", "20m", "", true),
          "entity: with WAE entities included, Sicily counts apart from Italy");
    check(w.continentWorked("NA", "20m", "FT8") && !w.continentWorked("EU", "15m", "") && w.continentWorked("EU", "40m", ""),
          "continent, by band");
    check(w.cqZoneWorked(5, "", "") && w.cqZoneWorked(14, "40m", "") && !w.cqZoneWorked(14, "20m", ""), "CQ zone, by band");
    check(w.ituZoneWorked(27, "40m", "") && !w.ituZoneWorked(28, "40m", "") && w.ituZoneWorked(28, "20m", ""), "ITU zone, by band");
    check(w.callWorked("W1XYZ/MM", "15m", "") && w.gridWorked("GG00", "15m", "") && !entity(w, "K1ABC", "15m", ""),
          "a maritime mobile counts for its call and grid, not for an entity");

    check(w.lastQsoDate("K1ABC") == QDate(2026, 12, 8), "last QSO: the latest, though an older one is logged after it");
    check(w.lastQsoDate("G3ABC") == QDate(2026, 11, 1) && w.lastQsoDate("EA8/K1ABC/P") == QDate(2026, 12, 8),
          "last QSO: the station, whatever it signs");
    check(!w.lastQsoDate("K5ABC").isValid() && !w.lastQsoDate("N0CALL").isValid(), "last QSO: none without a date or a QSO");

    WorkedBefore grown;
    grown.load(log.mid(0, 2), &cty);
    check(!grown.callWorked("G3ABC/P", "", "") && !entity(grown, "G3ABC", "", ""), "before a QSO is added");
    for (const QsoRecord& record : log.mid(2)) { grown.add(record, &cty); }
    check(grown.callWorked("G3ABC/P", "40m", "CW") && entity(grown, "G3ABC", "40m", "CW")
              && grown.lastQsoDate("G3ABC") == QDate(2026, 11, 1), "adding QSOs is the same as loading them");

    WorkedBefore bare;
    bare.load(log, nullptr);
    check(bare.callWorked("K1ABC", "20m", "FT8") && bare.gridWorked("FN42", "", "") && !entity(bare, "K1ABC", "", "")
              && !bare.cqZoneWorked(5, "", ""), "without cty.dat: calls and grids only");

    w.clear();
    check(w.isEmpty() && !w.callWorked("K1ABC", "", "") && !w.lastQsoDate("K1ABC").isValid(), "cleared");
}

// More distinct names than a 16-bit index can tell apart.
void tooManyNames()
{
    const auto record = [](const QString& call, const QString& band) {
        QsoRecord r;
        r.callsign = call;
        r.band = band;
        return r;
    };
    WorkedBefore w;
    for (int i = 1; i <= 65535; ++i) {
        w.add(record(QStringLiteral("K%1A").arg(i), QStringLiteral("B%1").arg(i)), nullptr);
    }
    w.add(record(QStringLiteral("W1AAA"), QStringLiteral("X1")), nullptr);
    w.add(record(QStringLiteral("W2BBB"), QStringLiteral("X2")), nullptr);
    w.add(record(QStringLiteral("W3CCC"), QStringLiteral("B1")), nullptr);
    check(w.callWorked("K65535A", "B65535", "") && !w.callWorked("K65535A", "B65534", ""),
          "names: the last one with an index is told apart");
    check(!w.callWorked("W1AAA", "X2", "") && !w.callWorked("W1AAA", "B65535", "")
              && !w.callWorked("K65535A", "X1", ""),
          "names: one too many never matches another");
    check(w.callWorked("W1AAA", "", "") && w.callWorked("W2BBB", "", "") && w.callWorked("W3CCC", "B1", ""),
          "names: such a QSO still counts on any band, and known names still work");
}

void baseCalls()
{
    check(Callsigns::baseCall("K1ABC") == "K1ABC" && Callsigns::baseCall("W1/K1ABC/P") == "K1ABC"
              && Callsigns::baseCall("K1ABC/QRP") == "K1ABC" && Callsigns::baseCall("PJ4/W1AW") == "W1AW"
              && Callsigns::baseCall("KH6/4") == "KH6" && Callsigns::baseCall("K1ABC/VE3") == "K1ABC",
          "base call: the longest part that is a call");
    check(Callsigns::baseCall("VP2E/W1AW") == "W1AW" && Callsigns::baseCall("VP2E/W1AW/P") == "W1AW",
          "base call: the call, not a prefix as long as it");
    check(Callsigns::baseCall("CQ") == "CQ" && Callsigns::baseCall("").isEmpty(), "base call: anything else as it is");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CtyDatParser cty;
    check(cty.loadFromFile(QStringLiteral(AETHER_SOURCE_DIR "/resources/cty.dat")), "cty.dat loads");
    check(cty.entityForCallsign("GM0AVR") && cty.entityForCallsign("GM0AVR")->displayPrefix == "GM/s"
              && cty.entityForCallsign("IT9ABC")->displayPrefix == "IT9" && cty.entityForCallsign("K1ABC")->displayPrefix == "K",
          "display prefix: cty.dat's case, without the '*'");
    QStringList listed;
    for (const auto& entity : cty.entities()) { listed.append(entity.primaryPrefix + ' ' + entity.displayPrefix); }
    check(listed.size() == cty.entityCount() && listed.removeDuplicates() == 0
              && listed.contains("*IT9 IT9") && listed.contains("K K"), "every entity is listed, once");
    adifFields(dir);
    questions(dir, cty);
    tooManyNames();
    baseCalls();
    return failures == 0 ? 0 : 1;
}
