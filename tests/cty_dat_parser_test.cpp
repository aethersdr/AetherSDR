// Callsign -> DXCC entity lookups against the bundled resources/cty.dat, and the
// spot worked-status that depends on them (#8064).

#include "core/CtyDatParser.h"
#include "core/DxccColorProvider.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>

#include <cmath>
#include <cstdio>

using namespace AetherSDR;

namespace {

const QString kCtyDat = QStringLiteral(AETHER_SOURCE_DIR "/resources/cty.dat");
int failures = 0;

void check(bool ok, const QString& name)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", qPrintable(name));
    failures += !ok;
}

struct Expected {
    const char* call;
    const char* entity;   // "" = no entity
    const char* dxcc;     // the DXCC entity it counts for
    const char* rule;
};

void lookups(const CtyDatParser& cty)
{
    static const Expected cases[] = {
        {"4U1VIC", "Vienna Intl Ctr", "OE", "the first entity listing a call keeps it"},
        {"OE1ABC", "Austria", "OE", "a plain call"},
        {"GB3LER", "Scotland", "GM", "...here Scotland, before Shetland"},
        {"GB3LER/B", "Scotland", "GM", "an exact call listed with its suffix"},
        {"GM0AVR", "Shetland Islands", "GM", "an exact call, WAE-only"},
        {"IT9ABC", "Sicily", "I", "a WAE-only prefix"},
        {"I2ABC", "Italy", "I", "its DXCC entity"},
        {"BS7H", "Scarborough Reef", "BS7", "a listed exact call"},
        {"BS7XYZ", "", "", "a primary prefix that isn't listed doesn't match"},
        {"KG4AB", "Guantanamo Bay", "KG4", "KG4 2x2"},
        {"KG4AB/P", "Guantanamo Bay", "KG4", "KG4 2x2, portable"},
        {"KG4/W1ABC", "Guantanamo Bay", "KG4", "a visitor signing KG4/"},
        {"KG4ABC", "United States", "K", "KG4 2x3"},
        {"KG4A", "United States", "K", "KG4 2x1"},
        {"KG4ABC/KH6", "Hawaii", "KH6", "KG4 2x3 signing from elsewhere"},
        {"W1XX/R", "United States", "K", "/R is not Russia"},
        {"W1XX/LH", "United States", "K", "/LH is not Norway"},
        {"W1ABC/4", "United States", "K", "a call area"},
        {"W1ABC/P", "United States", "K", "portable"},
        {"W1ABC/4/P", "United States", "K", "two suffixes"},
        {"W1ABC/QRP", "United States", "K", "/QRP"},
        {"PJ4/W1XX", "Bonaire", "PJ4", "the shorter side decides, before the call"},
        {"PJ4/W1ABC", "Bonaire", "PJ4", "...whatever the call's length"},
        {"W1XX/PJ4", "Bonaire", "PJ4", "...and after it"},
        {"W1ABC/KH6", "Hawaii", "KH6", "a visitor in Hawaii"},
        {"W1ABC/KH6/P", "Hawaii", "KH6", "a third part changes nothing"},
        {"WA1ABC/KH6/P", "Hawaii", "KH6", "...whatever the call's length"},
        {"W1AW/B", "United States", "K", "a beacon: B is no prefix, so the call decides"},
        {"W1ABC/BCN", "United States", "K", "/BCN"},
        {"W1ABC/P/B", "United States", "K", "a beacon after another suffix"},
        {"DL1ABC/50", "Fed. Rep. of Germany", "DL", "a band"},
        {"W1ABC/QRPP", "United States", "K", "/QRPP"},
        {"1S/W1ABC", "", "", "a visitor to an entity whose own prefix isn't listed is not at home"},
        {"W1ABC/BS7", "", "", "...nor after the call"},
        {"W1ABC/MM", "", "", "maritime mobile"},
        {"W1ABC/AM", "", "", "aeronautical mobile"},
        {"w1abc", "United States", "K", "lower case"},
        {"", "", "", "an empty call"},
    };
    for (const Expected& c : cases) {
        const DxccEntity* entity = cty.entityForCallsign(c.call);
        const QString name = entity ? entity->name : QString();
        const QString dxcc = cty.resolveDxccPrefix(c.call);
        check(name == QLatin1String(c.entity) && dxcc == QLatin1String(c.dxcc),
              QStringLiteral("%1: %2 [%3], DXCC [%4]").arg(c.call, c.rule, name, dxcc));
    }

    // Spots arrive from the network: a hostile call must not stall the GUI thread. The work
    // is linear in its length; rescanning the call for each suffix took 33 s.
    QElapsedTimer timer;
    timer.start();
    const QString hostile = QStringLiteral("W1ABC") + QStringLiteral("/P").repeated(30000);
    const bool found = cty.resolveDxccPrefix(hostile) == QLatin1String("K");
    const qint64 took = timer.elapsed();
    check(found && took < 500, QStringLiteral("60,000 characters of suffixes take %1 ms").arg(took));
}

void overrides(const CtyDatParser& cty)
{
    const auto zones = [&cty](const char* call, int cq, int itu) {
        const DxccEntity* e = cty.entityForCallsign(call);
        return e && e->cqZone == cq && e->ituZone == itu;
    };
    check(zones("UA9XA", 17, 20), QStringLiteral("UA9X(17)[20] applies to UA9XA"));
    check(zones("R0TA", 18, 32), QStringLiteral("R0T(18)[32] applies to R0TA"));
    check(zones("KG4BIG", 4, 8), QStringLiteral("=KG4BIG(4)[8] keeps its zones"));
    check(zones("UA1ABC", 16, 29), QStringLiteral("the entity's own zones are untouched"));

    // The bundled file has no {continent} or <lat/lon> override; the format does.
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("cty.dat")));
    if (!file.open(QIODevice::WriteOnly)) { check(false, QStringLiteral("fixture opens")); return; }
    file.write("United States:  05:  08:  NA:  37.53:  91.67:  5.0:  K:\n"
               "    K,=K1XYZ<50.0/-10.0>{EU},=K2XYZ(x)[]<1>;\n");
    file.close();
    CtyDatParser small;
    check(small.loadFromFile(file.fileName()), QStringLiteral("fixture loads"));
    const DxccEntity* moved = small.entityForCallsign("K1XYZ");
    check(moved && moved->continent == "EU" && std::abs(moved->latitude - 50.0) < 1e-9
              && std::abs(moved->longitude - 10.0) < 1e-9,
          QStringLiteral("{continent} and <lat/lon>, with longitude flipped east-positive"));
    const DxccEntity* bad = small.entityForCallsign("K2XYZ");
    check(bad && bad->cqZone == 5 && bad->ituZone == 8 && std::abs(bad->latitude - 37.53) < 1e-9,
          QStringLiteral("malformed overrides are ignored"));
}

// The parser names the parent of each '*' entity itself. This fails if an updated
// cty.dat adds one it doesn't know.
void everyWaeEntityHasADxccParent(const CtyDatParser& cty)
{
    QFile file(kCtyDat);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) { check(false, QStringLiteral("cty.dat opens")); return; }
    int found = 0;
    for (const QByteArray& line : file.readAll().split('\n')) {
        const QList<QByteArray> fields = line.split(':');
        if (line.isEmpty() || line[0] == ' ' || fields.size() < 9) continue;
        const QString primary = QString::fromLatin1(fields[7]).trimmed();
        if (!primary.startsWith('*')) continue;
        ++found;
        const DxccEntity* entity = cty.entityByPrefix(primary);
        const DxccEntity* parent = entity ? cty.entityByPrefix(entity->dxccPrefix) : nullptr;
        check(parent && !parent->primaryPrefix.startsWith('*'),
              QStringLiteral("%1 counts for %2").arg(QString::fromLatin1(fields[0]),
                                                     parent ? parent->name : QStringLiteral("(none)")));
    }
    check(found == 6, QStringLiteral("the bundled file has 6 WAE-only entities"));
}

// Spot colouring: a WAE-only entity is not a new DXCC one.
void spotStatus()
{
    QTemporaryDir dir;
    QFile log(dir.filePath(QStringLiteral("log.adi")));
    if (!log.open(QIODevice::WriteOnly)) { check(false, QStringLiteral("log opens")); return; }
    log.write("<eoh>\n"
              "<call:6>OE1ABC<band:3>20m<mode:2>CW<eor>\n"
              "<call:6>IT9ABC<band:3>20m<mode:2>CW<eor>\n"
              "<call:8>W1ABC/MM<band:3>20m<mode:2>CW<eor>\n");
    log.close();
    DxccColorProvider provider;
    check(provider.loadCtyDat(kCtyDat), QStringLiteral("the provider loads cty.dat"));
    QEventLoop loop;
    bool finished = false;
    QObject::connect(&provider, &DxccColorProvider::importFinished, &loop, [&] { finished = true; loop.quit(); });
    QTimer::singleShot(10000, &loop, &QEventLoop::quit);
    provider.importAdifFile(log.fileName());
    if (!finished) { loop.exec(); }
    check(finished && provider.entityCount() == 2, QStringLiteral("Austria and Italy are worked; /MM counts for nothing"));
    const auto status = [&provider](const char* call) { return provider.statusForSpot(call, 14.02, "CW"); };
    check(status("4U1VIC") == DxccStatus::Worked, QStringLiteral("4U1VIC is not new: Austria is worked"));
    check(status("I2ABC") == DxccStatus::Worked, QStringLiteral("Italy is not new: Sicily is worked"));
    check(status("PJ4/W1XX") == DxccStatus::NewDxcc, QStringLiteral("PJ4/W1XX is new"));
    check(status("W1ABC/MM") == DxccStatus::Unknown, QStringLiteral("a maritime mobile has no DXCC status"));
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    CtyDatParser cty;
    check(cty.loadFromFile(kCtyDat), QStringLiteral("resources/cty.dat loads"));
    lookups(cty);
    overrides(cty);
    everyWaeEntityHasADxccParent(cty);
    spotStatus();
    return failures == 0 ? 0 : 1;
}
