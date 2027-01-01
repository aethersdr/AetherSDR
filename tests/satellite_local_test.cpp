// The pass and Doppler source: element files in, passes and frequencies out.
// Real, public element sets (24 Dec 2026) and a made-up station.
#define _USE_MATH_DEFINES
#include <cmath>
#include <limits>
#include "core/MaidenheadLocator.h"
#include "core/SatelliteElementsStore.h"
#include "core/SatelliteLocal.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTimeZone>

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;
void check(const char* what, bool ok, const QString& detail = {})
{
    if (!ok) { ++g_failed; }
    std::printf("[%s] %s %s\n", ok ? " OK " : "FAIL", what, qPrintable(detail));
}

const char* kTle = R"DATA(ISS (ZARYA)
1 25544U 98067A   26357.96178094  .00004904  00000+0  93929-4 0  9999
2 25544  51.6328  80.8067 0006726 160.5949 199.5297 15.49970573601178
RS-44 & BREEZE-KM R/B
1 44909U 19096E   26357.90450208  .00000039  00000+0  10480-3 0  9999
2 44909  82.5201 213.6341 0218356  60.9072 301.3702 12.79750981326618
OSCAR 7 (AO-7)
1 07530U 74089B   26358.05061376 -.00000039  00000+0  45986-4 0  9993
2 07530 101.9844  13.2293 0012422 128.5673 244.1115 12.53701183384315
PHASE 3B (AO-10)
1 14129U 83058B   26357.19392623  .00000012  00000+0  00000+0 0  9990
2 14129  26.0279 189.0266 5962114 167.1095 220.0101  2.05870796299385)DATA";
const char* kCsv = R"DATA(OBJECT_NAME,OBJECT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY,EPHEMERIS_TYPE,CLASSIFICATION_TYPE,NORAD_CAT_ID,ELEMENT_SET_NO,REV_AT_EPOCH,BSTAR,MEAN_MOTION_DOT,MEAN_MOTION_DDOT
ISS (ZARYA),1998-067A,2026-12-23T23:04:57.873216,15.49970573,.0006726,51.6328,80.8067,160.5949,199.5297,0,U,25544,999,60117,.93929E-4,.4904E-4,0
RS-44 & BREEZE-KM R/B,2019-096E,2026-12-23T21:42:28.979712,12.79750981,.02183567,82.5201,213.6341,60.9072,301.3702,0,U,44909,999,32661,.1047996E-3,.39E-6,0
OSCAR 7 (AO-7),1974-089B,2026-12-24T01:12:53.028864,12.53701183,.0012422,101.9844,13.2293,128.5673,244.1115,0,U,7530,999,38431,.45986E-4,-.39E-6,0
PHASE 3B (AO-10),1983-058B,2026-12-23T04:39:15.226272,2.05870796,.59621148,26.0279,189.0266,167.1095,220.0101,0,U,14129,999,29938,0,.12E-6,0
2026-195A,2026-195A,2026-12-22T19:25:00.179040,15.09290509,.00014218,97.5594,68.5901,87.7507,272.3885,0,U,100465,999,1804,.92175564E-4,.1406E-4,0)DATA";

const char* kList = R"JSON({"satellites":[
 {"key":"ISS","tle":"ISS (ZARYA)","display":"ISS","uplink_khz":145990,"downlink_khz":437800,
  "up_mode":"FM","down_mode":"FM","xpdr":"NOR","tone_hz":67.0,"note":"Cross-band repeater."},
 {"key":"RS-44","tle":"RS-44 & BREEZE-KM R/B","uplink_khz":145965,"downlink_khz":435640,
  "up_mode":"LSB","down_mode":"USB","xpdr":"REV"},
 {"key":"AO-7","tle":"OSCAR 7 (AO-7)","uplink_khz":432146,"downlink_khz":145950,
  "up_mode":"LSB","down_mode":"USB","xpdr":"REV","tone_hz":"67"},
 {"key":"AO-10","tle":"PHASE 3B (AO-10)","downlink_khz":145900,"down_mode":"USB"},
 {"key":"GONE","tle":"NOT IN ANY FILE","downlink_khz":145900},
 {"key":"WX","catalog":25544,"rx_khz":137900}
]})JSON";

const QDateTime kNow = QDateTime(QDate(2026, 12, 24), QTime(18, 0, 0), QTimeZone::UTC);
const satcore::Station kStation{40.0, -75.0, 0.0};     // made up

double unixOf(const QDateTime& t) { return t.toMSecsSinceEpoch() / 1000.0; }

SatelliteLocal ready(const char* elements = kTle)
{
    SatelliteLocal local;
    local.setList(SatelliteLocal::parseList(kList));
    local.setElements(SatelliteLocal::parseElements(elements));
    local.setStation(kStation);
    return local;
}

void testStation()
{
    const auto plain = SatelliteLocal::parseStation(QStringLiteral(" 40.75, -74.25 "));
    check("latitude, longitude is read as written", plain && plain->latDeg == 40.75 && plain->lonDeg == -74.25);
    const auto four = SatelliteLocal::parseStation(QStringLiteral("FN20"));
    check("a four-character locator gives the middle of its square",
          four && std::abs(four->latDeg - 40.5) < 1e-9 && std::abs(four->lonDeg + 75.0) < 1e-9);
    double lat = 0, lon = 0;
    MaidenheadLocator::toLatLon(QStringLiteral("FN20xq"), lat, lon);
    const auto six = SatelliteLocal::parseStation(QStringLiteral("fn20XQ"));
    check("six characters agree with the program's own locator code, in either case",
          six && std::abs(six->latDeg - lat) < 1e-9 && std::abs(six->lonDeg - lon) < 1e-9);
    const auto eight = SatelliteLocal::parseStation(QStringLiteral("FN20xq52"));
    check("eight characters land inside the six-character square, more exactly",
          eight && std::abs(eight->latDeg - lat) < 1.0 / 48.0 && std::abs(eight->lonDeg - lon) < 1.0 / 24.0
              && (eight->latDeg != lat || eight->lonDeg != lon));
    const QStringList bad{QString(), QStringLiteral("FN2"), QStringLiteral("ZZ19"), QStringLiteral("FN20zz"),
                          QStringLiteral("FN2x"), QStringLiteral("95, 10"), QStringLiteral("10, 200"),
                          QStringLiteral("10"), QStringLiteral("a, b"), QStringLiteral("1, 2, 3"),
                          QStringLiteral("FN20xq52aa99"), QStringLiteral("nan, 5"), QStringLiteral("5, nan"),
                          QStringLiteral("inf, 5"), QStringLiteral("5, -inf")};
    bool none = true;
    for (const QString& s : bad) {
        if (SatelliteLocal::parseStation(s)) { none = false; std::printf("   accepted: '%s'\n", qPrintable(s)); }
    }
    check("nonsense is refused", none);
}

void testList()
{
    QString error;
    const auto list = SatelliteLocal::parseList(kList, &error);
    check("the list is read", list.size() == 6 && error.isEmpty(), error);
    check("frequencies, modes and the inverting mark come through",
          list.size() == 6 && list[1].downKhz == 435640 && list[1].upKhz == 145965 && list[1].inverting
              && !list[0].inverting && list[1].upMode == "LSB");
    check("a tone counts only as a number", list.size() == 6 && list[0].toneHz == 67.0 && !list[2].toneHz
              && !list[1].toneHz);
    check("the key stands in for a missing display name", list.size() == 6 && list[1].display == "RS-44");
    check("a broken file is refused with a reason",
          SatelliteLocal::parseList("{\"satellites\":[", &error).isEmpty() && !error.isEmpty());
    check("an entry without a key is refused",
          SatelliteLocal::parseList("[{\"display\":\"x\"}]", &error).isEmpty());
    check("the same key twice is refused",
          SatelliteLocal::parseList("[{\"key\":\"A\"},{\"key\":\"a\"}]", &error).isEmpty());

    const auto user = SatelliteLocal::parseList(R"([
        {"key":"rs-44","tle":"RS-44 & BREEZE-KM R/B","uplink_khz":145950,"downlink_khz":435650},
        {"key":"AO-7","hidden":true},
        {"key":"MINE","catalog":25544,"downlink_khz":437800}])");
    const auto merged = SatelliteLocal::mergeLists(list, user);
    QStringList keys;
    for (const auto& e : merged) { keys << e.key; }
    check("the user's entry replaces the shipped one, hidden removes, new ones are added",
          keys == QStringList{"ISS", "rs-44", "AO-10", "GONE", "WX", "MINE"} && merged[1].upKhz == 145950,
          keys.join(","));
}

void testElements()
{
    const auto tle = SatelliteLocal::parseElements(kTle);
    const auto csv = SatelliteLocal::parseElements(kCsv);
    check("two-line sets are read", tle.sets.size() == 4 && tle.rejected == 0,
          QStringLiteral("%1 read, %2 rejected").arg(tle.sets.size()).arg(tle.rejected));
    check("OMM in CSV is read, with a catalogue number over 99999", csv.sets.size() == 5 && csv.rejected == 0
              && csv.sets.last().catalog > 99999,
          QStringLiteral("%1 read, %2 rejected").arg(csv.sets.size()).arg(csv.rejected));
    {
        // Numbers that are not numbers. QString::toDouble reads "nan" and
        // "inf" without complaint, and a NaN passes any "out of range" test.
        const QStringList rows = QString::fromLatin1(kCsv).split('\n');
        const auto with = [&rows](int column, const QString& value) {
            QStringList fields = rows[1].split(',');
            fields[column] = value;
            return SatelliteLocal::parseElements((rows[0] + '\n' + fields.join(',') + '\n').toLatin1());
        };
        check("the row used for this is good as it stands", with(0, "X").sets.size() == 1);
        bool refused = true;
        // MEAN_MOTION, ECCENTRICITY, INCLINATION, RA_OF_ASC_NODE, ARG_OF_PERICENTER, MEAN_ANOMALY, BSTAR
        for (int column : {3, 4, 5, 6, 7, 8, 14}) {
            for (const char* value : {"nan", "inf", "-inf"}) {
                const auto got = with(column, value);
                if (!got.sets.isEmpty() || got.rejected != 1) {
                    refused = false;
                    std::printf("   accepted: column %d = %s\n", column, value);
                }
            }
        }
        check("a set with nan or inf in any element is refused", refused);
        bool epochs = true;
        for (const char* value : {"2026-12-24T01:12:53.5e300", "2026-12-24T01:12:53.nan", "2026-12-24T01:12:53.",
                                  "2026-12-24T01:12:53.-5", "2026-12-24T01:12", "2026-12-24"}) {
            if (!with(2, value).sets.isEmpty()) {
                epochs = false;
                std::printf("   accepted epoch: %s\n", value);
            }
        }
        check("an epoch whose fraction is not plain digits is refused", epochs);
        // 2026-03-08 02:30 does not exist on a clock in the US: read as UTC it is an ordinary time.
        const auto spring = with(2, "2026-03-08T02:30:00.250000Z");
        check("an epoch is read as UTC, also in an hour that local clocks skip",
              spring.sets.size() == 1 && std::abs(spring.sets[0].epochUnix - 1772937000.25) < 1e-3,
              spring.sets.isEmpty() ? QString() : QString::number(spring.sets[0].epochUnix, 'f', 3));
    }
    bool same = tle.sets.size() == 4 && csv.sets.size() >= 4;
    for (int i = 0; same && i < 4; ++i) {
        const auto& a = tle.sets[i];
        const auto& b = csv.sets[i];
        same = a.catalog == b.catalog && std::abs(a.epochUnix - b.epochUnix) < 0.01
            && std::abs(a.inclRad - b.inclRad) < 1e-6 && std::abs(a.ecc - b.ecc) < 1e-7
            && std::abs(a.meanMotionRadMin - b.meanMotionRadMin) < 1e-9
            && std::abs(a.meanAnomRad - b.meanAnomRad) < 1e-6 && std::abs(a.bstar - b.bstar) < 1e-8;
    }
    check("both forms give the same elements for the same satellites", same);
    check("the newest epoch is reported", tle.newestEpoch.isValid()
              && tle.newestEpoch.date() >= QDate(2026, 12, 20) && tle.newestEpoch.date() <= QDate(2026, 12, 25),
          tle.newestEpoch.toString(Qt::ISODate));

    // The same as JSON, as AMSAT and CelesTrak serve it.
    const QStringList lines = QString::fromLatin1(kCsv).split('\n');
    const QStringList head = lines.first().split(',');
    QJsonArray array;
    for (int i = 1; i < lines.size(); ++i) {
        const QStringList cells = lines[i].split(',');
        QJsonObject o;
        for (int c = 0; c < head.size() && c < cells.size(); ++c) {
            bool number = false;
            const double v = cells[c].toDouble(&number);
            // Numbers arrive as numbers in some feeds and as text in others.
            o.insert(head[c], number && c % 2 == 0 ? QJsonValue(v) : QJsonValue(cells[c]));
        }
        array.append(o);
    }
    const auto json = SatelliteLocal::parseElements(QJsonDocument(array).toJson());
    bool jsonSame = json.sets.size() == csv.sets.size();
    for (int i = 0; jsonSame && i < json.sets.size(); ++i) {
        jsonSame = json.sets[i].catalog == csv.sets[i].catalog
            && std::abs(json.sets[i].epochUnix - csv.sets[i].epochUnix) < 0.01
            && std::abs(json.sets[i].meanMotionRadMin - csv.sets[i].meanMotionRadMin) < 1e-12;
    }
    check("OMM in JSON gives the same again", jsonSame, QString::number(json.sets.size()));

    QByteArray damaged = kTle;
    damaged[damaged.indexOf("\n1 ") + 20] = 'X';
    const auto bad = SatelliteLocal::parseElements(damaged);
    check("a damaged set is dropped and counted, the rest kept", bad.sets.size() == 3 && bad.rejected == 1,
          QStringLiteral("%1 read, %2 rejected").arg(bad.sets.size()).arg(bad.rejected));
    check("rubbish gives nothing", SatelliteLocal::parseElements("hello\nworld\n").sets.isEmpty()
              && SatelliteLocal::parseElements("[{\"OBJECT_NAME\":\"X\"}]").sets.isEmpty());
}

void testReadiness()
{
    SatelliteLocal local;
    local.setList(SatelliteLocal::parseList(kList));
    local.setElements(SatelliteLocal::parseElements(kTle));
    check("without a station there are no passes, and it says why",
          !local.notReady().isEmpty() && local.passes(kNow, 5.0).passes.isEmpty(), local.notReady());
    local.setStation(kStation);
    check("with all three it is ready", local.notReady().isEmpty(), local.notReady());
    check("a high orbit and a satellite not in the file are named, not listed",
          local.withoutOrbit() == QStringList{"AO-10", "GONE"}, local.withoutOrbit().join(","));
    // Names: the beginning is enough, but an exact name is preferred.
    SatelliteLocal named;
    named.setStation(kStation);
    named.setElements(SatelliteLocal::parseElements(kTle));
    named.setList(SatelliteLocal::parseList(R"([{"key":"A","tle":"rs-44","downlink_khz":435640},
        {"key":"B","tle":"OSCAR","downlink_khz":145950},{"key":"C","tle":"44 & BREEZE","downlink_khz":1}])"));
    check("a satellite is found by the beginning of its name, in either case, not by its middle",
          named.withoutOrbit() == QStringList{"C"}, named.withoutOrbit().join(","));
    QByteArray two = kTle;
    two.replace("OSCAR 7 (AO-7)", "ISS (ZARYA) DEB ");     // a second object whose name begins the same
    SatelliteLocal exact;
    exact.setStation(kStation);
    exact.setElements(SatelliteLocal::parseElements(two));
    exact.setList(SatelliteLocal::parseList(R"J([{"key":"ISS","tle":"ISS (ZARYA)","downlink_khz":437800},
        {"key":"REAL","catalog":25544,"downlink_khz":437800}])J"));
    const auto both = exact.passes(kNow, 5.0, 24.0).passes;
    bool sameAsCatalog = !both.isEmpty();
    QDateTime firstIss, firstReal;
    for (const auto& p : both) {
        if (p.key == "ISS" && !firstIss.isValid()) { firstIss = p.aos; }
        if (p.key == "REAL" && !firstReal.isValid()) { firstReal = p.aos; }
    }
    check("an exact name beats another object that merely begins the same",
          sameAsCatalog && firstIss.isValid() && firstIss == firstReal);

    SatelliteLocal empty;
    empty.setStation(kStation);
    empty.setList(SatelliteLocal::parseList(kList));
    check("no elements: says so", empty.notReady().contains("elements"), empty.notReady());
}

void testPasses()
{
    const SatelliteLocal local = ready();
    const SatPassList state = local.passes(kNow, 5.0, 24.0);
    check("a day gives a sensible number of passes", state.passes.size() >= 8 && state.passes.size() <= 40,
          QString::number(state.passes.size()));
    bool ordered = true, shaped = true, edges = true, tracks = true, within = true;
    QStringList keys;
    const auto sets = SatelliteLocal::parseElements(kTle);
    for (int i = 0; i < state.passes.size(); ++i) {
        const SatPass& p = state.passes[i];
        keys << p.key;
        ordered = ordered && (i == 0 || state.passes[i - 1].aos <= p.aos);
        shaped = shaped && p.los > p.aos && p.aos.secsTo(p.los) < 30 * 60 && p.peakEl >= 5.0 && p.peakEl <= 90.0;
        within = within && p.aos < kNow.addSecs(24 * 3600) && p.los > kNow;
        tracks = tracks && p.track.size() == SatelliteLocal::kTrackPoints;
        // Independent look at the orbit: at rise and set it stands on the limit.
        for (const auto& el : sets.sets) {
            satcore::Orbit orbit{};
            if (QString::fromLatin1(el.name).startsWith(p.key == "ISS" || p.key == "WX" ? "ISS" : p.key == "RS-44" ? "RS-44" : "OSCAR 7")
                && satcore::initOrbit(el, orbit) == satcore::Fault::None) {
                satcore::Look a{}, b{}, mid{};
                satcore::look(orbit, kStation, unixOf(p.aos), a);
                satcore::look(orbit, kStation, unixOf(p.los), b);
                satcore::look(orbit, kStation, unixOf(p.aos.addMSecs(p.aos.msecsTo(p.los) / 2)), mid);
                const bool started = p.aos <= kNow.addSecs(1);      // already up when asked
                edges = edges && (started || std::abs(a.elDeg - 5.0) < 0.2) && std::abs(b.elDeg - 5.0) < 0.2
                    && mid.elDeg > 5.0 && std::abs(a.azDeg - p.aosAz) < 0.5;
            }
        }
    }
    check("in order of rising", ordered);
    check("each rises before it sets, lasts under half an hour and peaks above the limit", shaped);
    check("each is inside the day asked for", within);
    check("each has its path across the sky", tracks);
    check("the satellite really is on the limit at rise and set, and above it between", edges);
    check("the three workable satellites are there and the others are not",
          keys.contains("ISS") && keys.contains("RS-44") && keys.contains("AO-7")
              && !keys.contains("AO-10") && !keys.contains("GONE"), keys.join(","));

    const SatPass* iss = nullptr;
    const SatPass* wx = nullptr;
    const SatPass* rs = nullptr;
    for (const SatPass& p : state.passes) {
        if (p.key == "ISS" && !iss) { iss = &p; }
        if (p.key == "WX" && !wx) { wx = &p; }
        if (p.key == "RS-44" && !rs) { rs = &p; }
    }
    check("frequencies, modes and tone are those of the list",
          iss && iss->downlinkMhz == 437.8 && iss->uplinkMhz == 145.99 && iss->downMode == "FM"
              && iss->toneHz == 67.0 && !iss->inverting && iss->note == "Cross-band repeater."
              && rs && rs->inverting && rs->upMode == "LSB" && !rs->toneHz);
    check("a receive-only signal is marked so a tracker never transmits for it",
          wx && wx->receiveOnly && wx->downlinkMhz == 137.9 && wx->uplinkMhz == 0.0);
    check("found by catalogue number, the same satellite gives the same passes",
          iss && wx && iss->aos == wx->aos && iss->los == wx->los);

    const int high = local.passes(kNow, 30.0, 24.0).passes.size();
    check("a higher limit gives fewer passes", high > 0 && high < state.passes.size(),
          QStringLiteral("%1 of %2").arg(high).arg(state.passes.size()));
    const int shortWindow = local.passes(kNow, 5.0, 3.0).passes.size();
    check("a shorter window gives fewer passes", shortWindow < state.passes.size());

    const SatPassList fromCsv = ready(kCsv).passes(kNow, 5.0, 24.0);
    bool agree = fromCsv.passes.size() == state.passes.size();
    for (int i = 0; agree && i < state.passes.size(); ++i) {
        agree = fromCsv.passes[i].key == state.passes[i].key
            && std::abs(fromCsv.passes[i].aos.msecsTo(state.passes[i].aos)) < 2000;
    }
    check("two-line and OMM elements give the same passes to within two seconds", agree,
          QStringLiteral("%1 and %2").arg(fromCsv.passes.size()).arg(state.passes.size()));
}

// A pass asked for while the satellite is already up is still the WHOLE pass:
// the same rise, the same highest point, and a track that starts on the limit.
void testPassInProgress()
{
    const SatelliteLocal local = ready();
    const SatPassList before = local.passes(kNow, 5.0, 24.0);
    const SatPass* whole = nullptr;
    for (const SatPass& p : before.passes) {
        if (p.aos > kNow && p.peakEl >= 20.0) { whole = &p; break; }
    }
    check("there is a pass of 20 degrees or more to ask about", whole != nullptr);
    if (!whole) { return; }
    // Three quarters of the way through: past the highest point, still up.
    const QDateTime during = whole->aos.addMSecs(whole->aos.msecsTo(whole->los) * 3 / 4);
    const SatPassList state = local.passes(during, 5.0, 24.0);
    const SatPass* same = nullptr;
    for (const SatPass& p : state.passes) {
        if (p.key == whole->key && p.los > during && p.aos <= during) { same = &p; break; }
    }
    check("asked during the pass, the pass is listed as begun", same != nullptr);
    if (!same) { return; }
    check("its rise is the real rise, not the moment of asking",
          std::abs(same->aos.msecsTo(whole->aos)) < 2000,
          same->aos.toString(Qt::ISODate) + " against " + whole->aos.toString(Qt::ISODate));
    check("its highest point is the whole pass's, not what is left",
          std::abs(same->peakEl - whole->peakEl) < 0.1 && std::abs(same->peakAz - whole->peakAz) < 0.5,
          QString("%1 at %2 against %3 at %4").arg(same->peakEl).arg(same->peakAz).arg(whole->peakEl).arg(whole->peakAz));
    check("it rises in the same direction", std::abs(same->aosAz - whole->aosAz) < 0.5,
          QString("%1 against %2").arg(same->aosAz).arg(whole->aosAz));
    check("its track starts on the limit, where it rose",
          !same->track.isEmpty() && std::abs(same->track.first().y() - 5.0) < 0.5,
          same->track.isEmpty() ? QString("no track") : QString::number(same->track.first().y()));
    check("it still sets when the whole pass sets", std::abs(same->los.msecsTo(whole->los)) < 2000);
}

void testLive()
{
    const SatelliteLocal local = ready();
    const SatPassList state = local.passes(kNow, 5.0, 24.0);
    const SatPass* rs = nullptr;
    for (const SatPass& p : state.passes) {
        if (p.key == "RS-44" && p.peakEl > 20.0 && p.aos > kNow && !rs) { rs = &p; }
    }
    check("there is a good RS-44 pass to test with", rs != nullptr);
    if (!rs) { return; }
    const auto rising = local.live("RS-44", rs->aos.addSecs(30));
    const auto setting = local.live("RS-44", rs->los.addSecs(-30));
    check("approaching: heard high, so transmit low", rising && rising->downlinkHz > 435640000.0
              && rising->uplinkHz < 145965000.0 && rising->uplinkHz > 0.0);
    check("going away: heard low, so transmit high", setting && setting->downlinkHz < 435640000.0
              && setting->uplinkHz > 145965000.0);
    check("the shift is the size Doppler gives at these frequencies",
          rising && std::abs(rising->downlinkHz - 435640000.0) > 3000.0
              && std::abs(rising->downlinkHz - 435640000.0) < 11000.0
              && std::abs(rising->uplinkHz - 145965000.0) < 3700.0,
          rising ? QString::number(rising->downlinkHz - 435640000.0) : QString());
    // Up and down shifts are the same fraction, opposite ways.
    const double down = rising ? rising->downlinkHz / 435640000.0 - 1.0 : 0.0;
    const double up = rising ? 145965000.0 / rising->uplinkHz - 1.0 : 1.0;
    check("the uplink is shifted by the same fraction the other way", rising && std::abs(down - up) < 1e-9);
    check("the time of the figure is the time asked for", rising && rising->at == rs->aos.addSecs(30));
    check("a satellite with no orbit, or not in the list, gives nothing",
          !local.live("AO-10", kNow) && !local.live("NOPE", kNow));
    const auto wx = local.live("WX", kNow);
    check("a receive-only satellite has a downlink and no uplink", wx && wx->downlinkHz > 0 && wx->uplinkHz == 0.0);
    SatelliteLocal nowhere = ready();
    nowhere.setStation(std::nullopt);
    check("without a station there is no figure", !nowhere.live("RS-44", kNow));
}

// The published check values for SGP4: Vallado, Crawford, Hujsak and Kelso,
// "Revisiting Spacetrack Report #3", AIAA 2006-6753, file SGP4-VER.TLE and its
// results. Two near-earth cases: 00005 (eccentricity 0.19) and 06251 (perigee
// 377 km, so drag matters). Position in km and velocity in km/s, TEME frame.
void testPublishedVectors()
{
    struct Row { double minutes, x, y, z, vx, vy, vz; };
    struct Case { const char* name; const char* l1; const char* l2; QVector<Row> rows; };
    const QVector<Case> cases{
        {"00005",
         "1 00005U 58002B   00179.78495062  .00000023  00000-0  28098-4 0  4753",
         "2 00005  34.2682 348.7242 1859667 331.7664  19.3264 10.82419157413667",
         {{0.0, 7022.46529266, -1400.08296755, 0.03995155, 1.893841015, 6.405893759, 4.534807250},
          {360.0, -7154.03120202, -3783.17682504, -3536.19412294, 4.741887409, -4.151817765, -2.093935425},
          {1440.0, -938.55923943, -6268.18748831, -4294.02924751, 7.536105209, -0.427127707, 0.989878080},
          {4320.0, -9060.47373569, 4658.70952502, 813.68673153, -2.232832783, -4.110453490, -3.157345433}}},
        {"06251",
         "1 06251U 62025E   06176.82412014  .00008885  00000-0  12808-3 0  3985",
         "2 06251  58.0579  54.0425 0030035 139.1568 221.1854 15.56387291  6774",
         {{0.0, 3988.31022699, 5498.96657235, 0.90055879, -3.290032738, 2.357652820, 6.496623475},
          {120.0, -3935.69800083, 409.10980837, 5471.33577327, -3.374784183, -6.635211043, -1.942056221},
          {1440.0, -2777.14682335, -5663.16031708, -2462.54889123, 4.915493146, 0.123328992, -5.896495091},
          {2880.0, 1159.27802897, 5056.60175495, 4353.49418579, -5.968060341, -2.314790406, 4.230722669}}},
        // Perigee 127 km: the only one of the three to reach the low-perigee
        // branches (under 220 km, and under 156 km).
        {"28350",
         "1 28350U 04020A   06167.21788666  .16154492  76267-5  18678-3 0  8894",
         "2 28350  64.9977 345.6130 0024870 260.7578  99.9590 16.47856722116490",
         {{0.0, 6333.08123128, -1580.82852326, 90.69355720, 0.714634423, 3.224246550, 7.083128132},
          {120.0, -3990.93845855, 3052.98341907, 4155.32700629, -5.909006188, -0.876307966, -5.039131404},
          {720.0, -446.42460916, 2932.28872588, 5759.19389757, -7.561000245, 1.550975493, -1.374970885},
          {1440.0, -4527.90871828, -723.29199041, -4527.44608319, 5.121674217, -3.909895427, -4.500218556}}},
    };
    for (const Case& c : cases) {
        satcore::Elements el{};
        satcore::Orbit orbit{};
        const bool read = satcore::parseTle(c.name, c.l1, c.l2, el) == satcore::Fault::None
            && satcore::initOrbit(el, orbit) == satcore::Fault::None;
        double worstKm = 0.0;
        double worstKmS = 0.0;
        bool ran = read;
        for (const Row& r : c.rows) {
            satcore::Vec3 p{}, v{};
            if (!read || satcore::propagate(orbit, el.epochUnix + r.minutes * 60.0, p, v) != satcore::Fault::None) {
                ran = false;
                break;
            }
            worstKm = std::max({worstKm, std::abs(p.x - r.x), std::abs(p.y - r.y), std::abs(p.z - r.z)});
            worstKmS = std::max({worstKmS, std::abs(v.x - r.vx), std::abs(v.y - r.vy), std::abs(v.z - r.vz)});
        }
        // The published figures carry 8 decimals of km. The epoch passes through
        // Unix seconds as a double here, which costs under a microsecond.
        check(qPrintable(QStringLiteral("published SGP4 check values for %1 are reproduced to a centimetre").arg(c.name)),
              ran && worstKm < 1e-5 && worstKmS < 1e-8,
              QStringLiteral("worst %1 km, %2 km/s").arg(worstKm, 0, 'g', 3).arg(worstKmS, 0, 'g', 3));
    }
}

// The pass search must end whatever it is handed, and elements are only
// good near their date.
void testLimits()
{
    satcore::Orbit iss{};
    const QVector<satcore::Elements> real = SatelliteLocal::parseElements(kTle).sets;
    const bool ready = !real.isEmpty() && satcore::initOrbit(real[0], iss) == satcore::Fault::None;
    const satcore::Station pole{89.0, 0.0, 0.0};        // an ISS-like orbit never rises here
    const double from = ready ? real[0].epochUnix : 0.0;
    const double nan = std::nan("");
    const double inf = std::numeric_limits<double>::infinity();
    satcore::Pass pass{};
    bool refused = ready;
    for (double hours : {nan, inf, -inf, 0.0, -5.0}) {
        refused = refused && !satcore::nextPass(iss, pole, from, 5.0, hours, pass);
    }
    refused = refused && !satcore::nextPass(iss, pole, nan, 5.0, 24.0, pass)
        && !satcore::nextPass(iss, pole, inf, 5.0, 24.0, pass) && !satcore::nextPass(iss, pole, from, nan, 24.0, pass);
    check("a pass search with a NaN, infinite, zero or negative span ends, with no pass", refused);
    check("and a search of a million hours is cut to ten days", ready && !satcore::nextPass(iss, pole, from, 5.0, 1.0e6, pass));

    SatelliteLocal local;
    local.setList(SatelliteLocal::parseList(kList));
    local.setElements(SatelliteLocal::parseElements(kTle));
    local.setStation(SatelliteLocal::parseStation(QStringLiteral("FN20xa")));
    const int day = static_cast<int>(local.passes(kNow, 5.0, 24.0).passes.size());
    check("a pass list for a NaN, infinite or negative number of hours is empty",
          day > 0 && local.passes(kNow, 5.0, nan).passes.isEmpty() && local.passes(kNow, 5.0, inf).passes.isEmpty()
              && local.passes(kNow, 5.0, -1.0).passes.isEmpty() && local.passes(kNow, nan, 24.0).passes.isEmpty());

    // Element age. The sets are dated 24 December 2026.
    const double epoch = real.isEmpty() ? 0.0 : real[0].epochUnix;
    check("elements are used up to 30 days old and a day ahead, no further",
          SatelliteLocal::elementsUsableAt(epoch, epoch + 29 * 86400.0) && !SatelliteLocal::elementsUsableAt(epoch, epoch + 31 * 86400.0)
              && SatelliteLocal::elementsUsableAt(epoch, epoch - 0.5 * 86400.0) && !SatelliteLocal::elementsUsableAt(epoch, epoch - 2 * 86400.0)
              && !SatelliteLocal::elementsUsableAt(nan, epoch));
    const SatPassList late = local.passes(kNow.addDays(40), 5.0, 24.0);
    check("forty days on there are no passes, and the list says which satellites are out of date",
          late.passes.isEmpty() && !late.outOfDate.isEmpty() && local.passes(kNow, 5.0, 24.0).outOfDate.isEmpty(),
          late.outOfDate.join(' '));
    const QString key = local.passes(kNow, 5.0, 24.0).passes.value(0).key;
    check("nor a Doppler figure", local.live(key, kNow).has_value() && !local.live(key, kNow.addDays(40)).has_value());
    check("a satellite is found whatever the case of its key", local.live(key.toLower(), kNow).has_value());

    // The same satellite twice: a good set, and one dated ten years ahead.
    SatelliteLocal::ElementFile two;
    two.sets = real;
    for (satcore::Elements future : real) {
        future.epochUnix += 3650 * 86400.0;
        two.sets.append(future);
    }
    local.setElements(two);
    const SatPassList both = local.passes(kNow, 5.0, 24.0);
    check("a set dated years ahead does not displace a good one",
          both.passes.size() == day && both.outOfDate.isEmpty() && both.newestEpoch.isValid()
              && std::abs(both.newestEpoch.secsTo(kNow)) < 30 * 86400,
          QStringLiteral("%1 passes, was %2").arg(both.passes.size()).arg(day));

    const QStringList rows = QString::fromLatin1(kCsv).split('\n');
    QString head = rows[0];
    head.replace(QStringLiteral("BSTAR"), QStringLiteral("B_STAR"));
    const auto broken = SatelliteLocal::parseElements((head + '\n' + rows.mid(1).join('\n')).toLatin1());
    check("a CSV file with a column missing reports its rows as not read",
          broken.sets.isEmpty() && broken.rejected == 5, QString::number(broken.rejected));
}

// The pass list is worked out on the GUI thread, so a user's list is capped.
void testListCap()
{
    QVector<SatListEntry> many;
    for (int i = 0; i < SatelliteLocal::kMaxSatellites + 5; ++i) {
        SatListEntry e;
        e.key = QStringLiteral("K%1").arg(i);
        e.display = QStringLiteral("Sat %1").arg(i);
        e.elementsName = QStringLiteral("ISS (ZARYA)");
        e.hidden = i == 1;      // a hidden entry takes no place
        many.append(e);
    }
    SatelliteLocal local;
    local.setList(many);
    local.setElements(SatelliteLocal::parseElements(kTle));
    local.setStation(kStation);
    QSet<QString> keys;
    for (const SatPass& p : local.passes(kNow, 5.0).passes) {
        keys.insert(p.key);
    }
    check("a list longer than the cap is worked out only as far as the cap",
          keys.size() == SatelliteLocal::kMaxSatellites && local.overLimit() == 4
              && keys.contains("K50") && !keys.contains("K51") && !keys.contains("K1"),
          QStringLiteral("%1 satellites, %2 over").arg(keys.size()).arg(local.overLimit()));
    check("a key is shown by its display name, and an unknown key as itself",
          local.displayName("K7") == "Sat 7" && local.displayName("nope") == "nope");
    local.setList(many.mid(0, 10));
    check("a list inside the cap has none left out", local.overLimit() == 0);
}

// What the applet draws from: the passes still to come, and where the
// satellite is along the one in progress.
void testListHelpers()
{
    const SatelliteLocal local = ready();
    const SatPassList list = local.passes(kNow, 5.0, 24.0);
    check("there are passes to work with", list.passes.size() >= 4);
    if (list.passes.size() < 4) { return; }
    const SatPass& first = list.passes.first();
    const QDateTime during = first.aos.addMSecs(first.aos.msecsTo(first.los) / 2);
    const auto next = SatelliteLocal::passesFrom(list, during, 3);
    check("a pass in progress is still listed, and the count is kept",
          next.size() == 3 && next.first().key == first.key && next.first().aos == first.aos);
    const auto after = SatelliteLocal::passesFrom(list, first.los.addSecs(1), 3);
    check("a pass that has set is not", !after.isEmpty() && after.first().aos != first.aos);
    check("up between rise and set, not before or at the set",
          SatelliteLocal::isUp(first, during) && !SatelliteLocal::isUp(first, first.aos.addSecs(-1))
              && !SatelliteLocal::isUp(first, first.los));
    const auto mid = SatelliteLocal::positionAt(first, during);
    satcore::Look look{};
    bool near = false;
    for (const auto& el : SatelliteLocal::parseElements(kTle).sets) {
        satcore::Orbit orbit{};
        if (satcore::initOrbit(el, orbit) != satcore::Fault::None) { continue; }
        if (satcore::look(orbit, kStation, unixOf(during), look) == satcore::Fault::None
            && mid && std::abs(look.elDeg - mid->y()) < 1.0
            && std::abs(std::remainder(look.azDeg - mid->x(), 360.0)) < 3.0) {
            near = true;
        }
    }
    check("the drawn position is where the orbit puts the satellite", near,
          mid ? QStringLiteral("%1, %2").arg(mid->x()).arg(mid->y()) : QStringLiteral("none"));
    check("there is no position outside the pass",
          !SatelliteLocal::positionAt(first, first.aos.addSecs(-5)) && !SatelliteLocal::positionAt(first, first.los.addSecs(5)));
    // Across north: 350 to 10 degrees goes through 0, not round by the south.
    SatPass north;
    north.aos = kNow;
    north.los = kNow.addSecs(100);
    north.track = {QPointF(350.0, 10.0), QPointF(10.0, 20.0)};
    const auto half = SatelliteLocal::positionAt(north, kNow.addSecs(50));
    check("a pass across north goes through north", half && (half->x() < 1.0 || half->x() > 359.0),
          half ? QString::number(half->x()) : QString());
}

void testShippedList()
{
    QFile file(QStringLiteral(SATELLITES_JSON));
    const bool open = file.open(QIODevice::ReadOnly);
    QString error;
    const auto list = open ? SatelliteLocal::parseList(file.readAll(), &error) : QVector<SatListEntry>{};
    check("the list shipped with the program is read", open && list.size() >= 15 && error.isEmpty(), error);
    bool sound = true;
    for (const auto& e : list) {
        const bool findable = e.catalog > 0 || !e.elementsName.isEmpty();
        const bool usable = e.downKhz > 0 || e.rxKhz > 0;
        const bool modes = e.downKhz <= 0 || !e.downMode.isEmpty();
        if (!findable || !usable || !modes) { sound = false; std::printf("   unsound: %s\n", qPrintable(e.key)); }
    }
    check("every shipped entry can be found in the elements and has a frequency and mode", sound);
    // The list is reviewed entry by entry, so each says where its figures are from.
    file.seek(0);
    bool cited = open;
    for (const QJsonValue& v : QJsonDocument::fromJson(file.readAll()).object().value("satellites").toArray()) {
        if (v.toObject().value("source").toString().trimmed().isEmpty()) {
            cited = false;
            std::printf("   no source: %s\n", qPrintable(v.toObject().value("key").toString()));
        }
    }
    check("every shipped entry names its source", cited);
}

void write(const QString& path, const QByteArray& body)
{
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) { f.write(body); }
}

// The folder of fetched elements. Nothing here touches the network.
void testStore()
{
    check("a body of element sets is kept", SatelliteElementsStore::acceptable(kCsv));
    check("an error page, or a handful of sets, is not",
          !SatelliteElementsStore::acceptable("<html>Invalid query: \"GROUP=amatuer\"</html>")
              && !SatelliteElementsStore::acceptable(kTle) && !SatelliteElementsStore::acceptable(QByteArray()));

    QTemporaryDir dir;
    SatelliteElementsStore store;
    store.setFolder(dir.path());
    check("an empty folder has nothing, and a fetch is due", !store.load() && !store.fetchedAt().isValid());
    const auto sources = SatelliteElementsStore::defaultSources();
    check("every source is fetched over https", sources.size() >= 2 && std::all_of(sources.begin(), sources.end(),
              [](const auto& s) { return s.url.scheme() == "https" && !s.url.host().isEmpty(); }));
    write(store.pathFor(sources[0]), kCsv);
    check("one source on disk: its sets are used, and a fetch is still due",
          store.load() && store.elements().sets.size() == 5 && !store.fetchedAt().isValid()
              && store.elements().newestEpoch.isValid());
    for (int i = 1; i < sources.size(); ++i) {
        write(store.pathFor(sources[i]), kTle);
    }
    check("all on disk: everything is read and the age is known",
          store.load() && store.elements().sets.size() == 5 + 4 * (sources.size() - 1)
              && store.fetchedAt().isValid() && std::abs(store.fetchedAt().secsTo(QDateTime::currentDateTimeUtc())) < 120);
    store.refreshIfDue(QDateTime::currentDateTimeUtc());
    check("fresh copies are not fetched again", !store.busy());

    // An address that answers 403 or 404 is not asked again, now or after a restart.
    using Outcome = SatelliteElementsStore::Outcome;
    check("403 and 404 are refusals whatever else the reply holds",
          SatelliteElementsStore::outcomeOf(true, 403, {}) == Outcome::Refused
              && SatelliteElementsStore::outcomeOf(true, 404, {}) == Outcome::Refused
              && SatelliteElementsStore::outcomeOf(false, 404, kCsv) == Outcome::Refused);
    check("no answer, a server fault and an error page are tried again later; elements are kept",
          SatelliteElementsStore::outcomeOf(true, 0, {}) == Outcome::TryLater
              && SatelliteElementsStore::outcomeOf(true, 503, {}) == Outcome::TryLater
              && SatelliteElementsStore::outcomeOf(false, 200, "<html>down</html>") == Outcome::TryLater
              && SatelliteElementsStore::outcomeOf(false, 200, kCsv) == Outcome::Keep);
    {
        QTemporaryDir refusals;
        SatelliteElementsStore first;
        first.setFolder(refusals.path());
        const auto& celestrak = sources.last();
        check("nothing is refused to begin with", !first.refused(celestrak));
        first.noteRefused(celestrak, 403);
        SatelliteElementsStore restarted;
        restarted.setFolder(refusals.path());
        check("a refusal is remembered across a restart, for that source only",
              restarted.refused(celestrak) && !restarted.refused(sources.first()));
        auto moved = celestrak;
        moved.url = QUrl(QStringLiteral("https://celestrak.org/NORAD/elements/gp.php?GROUP=other&FORMAT=csv"));
        check("a different address for the same source is a new request", !restarted.refused(moved));
        for (const auto& s : sources) {
            if (s.name != celestrak.name) { write(restarted.pathFor(s), kCsv); }
        }
        check("a refused source's missing copy does not make a fetch due",
              restarted.load() && restarted.fetchedAt().isValid());
        restarted.refreshIfDue(QDateTime::currentDateTimeUtc());
        check("and nothing is requested", !restarted.busy());
        QFile::remove(restarted.refusalPathFor(celestrak));
        check("deleting the record lets it be asked once more", !restarted.refused(celestrak));
    }
    {
        // Each source is asked for by its own copy's age: a fresh copy is
        // never downloaded again because another source is missing or old.
        const QDateTime now = QDateTime::currentDateTimeUtc();
        const QDateTime none;
        using Store = SatelliteElementsStore;
        check("a source with no copy, or an old one, is due",
              Store::fetchDue(false, none, none, now) && Store::fetchDue(false, now.addSecs(-13 * 3600), none, now));
        check("a fresh copy is not due, nor a refused source",
              !Store::fetchDue(false, now.addSecs(-11 * 3600), none, now) && !Store::fetchDue(true, none, none, now));
        check("a source that failed is left alone for 30 minutes",
              !Store::fetchDue(false, none, now.addSecs(-29 * 60), now) && Store::fetchDue(false, none, now.addSecs(-31 * 60), now));

        QTemporaryDir folder;
        Store down;
        down.setFolder(folder.path());
        check("an empty folder: every source is due", down.dueSources(now).size() == sources.size());
        for (int i = 1; i < sources.size(); ++i) {
            write(down.pathFor(sources[i]), kCsv);
        }
        const auto due = down.dueSources(now);
        check("one source missing: only that one is asked, the fresh copies are left alone",
              due.size() == 1 && due.value(0).name == sources[0].name && down.load() && !down.fetchedAt().isValid(),
              QString::number(due.size()));
        down.noteTried(sources[0], now);
        check("after it fails nothing is due for half an hour", down.dueSources(now.addSecs(600)).isEmpty()
                  && down.dueSources(now.addSecs(31 * 60)).size() == 1);
        Store restarted;
        restarted.setFolder(folder.path());
        check("and a restart does not get round that", restarted.dueSources(now.addSecs(600)).isEmpty()
                  && restarted.dueSources(now.addSecs(31 * 60)).size() == 1);
        check("twelve hours on, all are due again", restarted.dueSources(now.addSecs(13 * 3600)).size() == sources.size());
        write(restarted.triedPathFor(sources[0]), "2999-01-01T00:00:00Z\n");
        check("a record of a try in the future is not believed", restarted.dueSources(now.addSecs(600)).size() == 1);
    }
    {
        // A folder that cannot be written must not make the store forget a
        // refusal, or download a good file again every half hour.
        const QDateTime now = QDateTime::currentDateTimeUtc();
        SatelliteElementsStore nowhere;
        nowhere.setFolder(QStringLiteral("Z:/no/such/folder/\\?*|"));
        nowhere.noteRefused(sources.last(), 403);
        check("a refusal that cannot be written is still remembered for this run",
              nowhere.refused(sources.last()) && !nowhere.refused(sources.first()));
        QTemporaryDir empty;
        SatelliteElementsStore unsaved;
        unsaved.setFolder(empty.path());
        unsaved.noteReceived(sources[0], now);
        const auto due = unsaved.dueSources(now.addSecs(3600));
        check("elements that arrived but could not be saved are not asked for again an hour later",
              due.size() == sources.size() - 1 && due.value(0).name != sources[0].name);
        check("but are after twelve hours", unsaved.dueSources(now.addSecs(13 * 3600)).size() == sources.size());
    }
    check("CelesTrak is asked for CSV", std::all_of(sources.begin(), sources.end(), [](const auto& s) {
              return !s.url.host().contains("celestrak") || (s.url.query().contains("FORMAT=csv") && s.suffix == "csv");
          }));

    // The same satellite in two files: the newer set is the one used.
    QByteArray older = kTle;
    const QVector<satcore::Elements> real = SatelliteLocal::parseElements(kTle).sets;
    SatelliteLocal::ElementFile two;
    two.sets = real;
    satcore::Elements stale = real[0];
    stale.epochUnix -= 20 * 86400.0;
    stale.meanAnomRad += 1.0;       // a different place in its orbit
    two.sets.prepend(stale);
    two.sets.append(stale);
    SatelliteLocal a, b;
    for (SatelliteLocal* l : {&a, &b}) {
        l->setList(SatelliteLocal::parseList(kList));
        l->setStation(kStation);
    }
    a.setElements(two);
    SatelliteLocal::ElementFile one;
    one.sets = real;
    b.setElements(one);
    const auto pa = a.passes(kNow, 5.0, 12.0).passes;
    const auto pb = b.passes(kNow, 5.0, 12.0).passes;
    bool sameIss = !pa.isEmpty() && pa.size() == pb.size();
    for (int i = 0; sameIss && i < pa.size(); ++i) { sameIss = pa[i].aos == pb[i].aos; }
    check("of two sets for one satellite, the newer is used wherever it sits in the files", sameIss);

    QString error;
    write(store.userListPath(), R"J([{"key":"MINE","catalog":25544,"downlink_khz":437800,"down_mode":"FM"}])J");
    const auto list = store.list(&error);
    check("the user's own satellites.json adds to the list", error.isEmpty() && std::any_of(list.begin(), list.end(),
              [](const SatListEntry& e) { return e.key == "MINE"; }));
    write(store.userListPath(), "[{\"key\":");
    const auto after = store.list(&error);
    check("a broken one is reported and adds nothing", !error.isEmpty() && after.size() == list.size() - 1, error);
    error.clear();
    const auto kept = SatelliteElementsStore::listFrom(kList, "[{\"key\":", &error);
    check("a broken user file does not take the shipped list away", kept.size() == 6 && !error.isEmpty());
    const auto both = SatelliteElementsStore::listFrom(kList, R"J([{"key":"ISS","hidden":true},{"key":"NEW","catalog":7530}])J", &error);
    check("a good one is merged over the shipped list", both.size() == 6 && both.last().key == "NEW" && both.first().key == "RS-44");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testStation();
    testList();
    testElements();
    testReadiness();
    testPasses();
    testPassInProgress();
    testLive();
    testListHelpers();
    testPublishedVectors();
    testLimits();
    testListCap();
    testShippedList();
    testStore();
    std::printf("satellite_local_test: %s (%d failed)\n", g_failed ? "FAILED" : "all checks passed", g_failed);
    return g_failed ? 1 : 0;
}
