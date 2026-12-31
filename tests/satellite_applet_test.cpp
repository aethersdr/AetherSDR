// The SAT applet: which pass is shown as time moves on, the list of later
// passes, and where the station position comes from. Socket-free: no folder
// is set, so nothing is read from disk or fetched.
#include "TestSettingsProfile.h"

#include "core/AppSettings.h"
#include "core/SatelliteSettings.h"
#include "core/SettingsSanitizer.h"
#include "gui/SatelliteApplet.h"

#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTimeZone>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void check(const char* name, bool ok, const QString& detail = {})
{
    g_failed += ok ? 0 : 1;
    std::printf("%s %s %s\n", ok ? "[ OK ]" : "[FAIL]", name, qPrintable(detail));
}

QDateTime at(const char* hhmmss)
{
    return QDateTime(QDate(2026, 12, 21), QTime::fromString(QLatin1String(hhmmss), "HH:mm:ss"),
                     QTimeZone::UTC);
}

SatPass pass(const char* name, const char* aos, const char* los, double peakEl = 40.0)
{
    SatPass p;
    p.key = QLatin1String(name);
    p.name = QLatin1String(name);
    p.aos = at(aos);
    p.los = at(los);
    p.aosAz = 350.0;
    p.losAz = 30.0;
    p.peakAz = 10.0;
    p.peakEl = peakEl;
    p.downlinkMhz = 435.640;
    p.uplinkMhz = 145.965;
    p.downMode = QStringLiteral("USB");
    p.upMode = QStringLiteral("LSB");
    p.track = {QPointF(350.0, 5.0), QPointF(10.0, peakEl), QPointF(30.0, 5.0)};
    return p;
}

// RS-44 crosses north and ISS overlaps it; then two more boxes' worth and a
// tail for the list of later passes.
SatPassList list()
{
    SatPassList l;
    l.at = at("03:30:00");
    l.newestEpoch = at("03:00:00").addDays(-1);
    l.passes = {pass("RS-44", "03:50:00", "04:10:00"), pass("ISS", "04:05:00", "04:15:00"),
                pass("AO-27", "04:31:42", "04:37:08"), pass("Meteor & a long name", "05:00:00", "05:10:00"),
                pass("AO-7", "05:30:00", "05:45:00", 12.0), pass("SO-50", "06:00:00", "06:10:00", 60.0),
                pass("Far off", "11:00:00", "11:10:00", 80.0)};
    l.passes[1].note = QStringLiteral("Cross-band repeater.");
    l.passes[2].uplinkMhz = 0.0;
    return l;
}

QString text(const SatelliteApplet& a, const char* name)
{
    const auto* label = a.findChild<QLabel*>(QLatin1String(name));
    return label && label->isVisibleTo(&a) ? label->text() : QStringLiteral("<hidden>");
}

QPushButton* box(const SatelliteApplet& a, int n)
{
    return a.findChild<QPushButton*>(QStringLiteral("satellitePass%1").arg(n));
}

void testPasses()
{
    SatelliteApplet a;
    check("with nothing to go on it asks where the station is",
          text(a, "satelliteStatus").contains("where the station is"), text(a, "satelliteStatus"));
    check("and opens on its settings", a.findChild<QLineEdit*>("satelliteStation")->isVisibleTo(&a));

    a.resize(700, 900);     // room for a whole name in each box
    a.show();
    a.applyList(list(), at("03:40:00"));
    check("the next pass is shown, counting down to its rise",
          text(a, "satelliteName") == "RS-44" && text(a, "satelliteCountdown") == "Rises in 10:00",
          text(a, "satelliteCountdown"));
    check("before it rises the direction is where it rises and sets",
          text(a, "satellitePosition") == "N to NE", text(a, "satellitePosition"));
    check("the published frequencies are shown as they are",
          text(a, "satelliteDownlink") == "435.640 USB" && text(a, "satelliteUplink") == "145.965 LSB",
          text(a, "satelliteDownlink"));
    check("three boxes, the first chosen", box(a, 1)->isChecked() && !box(a, 3)->isHidden()
              && box(a, 3)->text().startsWith("AO-27"));
    const QString mark = QString::fromUtf8("●");
    check("the chosen box carries a mark, not a colour alone",
          box(a, 1)->text().contains(mark) && !box(a, 2)->text().contains(mark) && !box(a, 3)->text().contains(mark),
          box(a, 1)->text());
    check("and says so to a screen reader",
          box(a, 1)->accessibleName().endsWith("Shown above.") && !box(a, 2)->accessibleName().contains("Shown"),
          box(a, 1)->accessibleName());
    check("a box says when its pass rises, sets and how high it goes",
          box(a, 2)->accessibleName().startsWith("ISS: rises") && box(a, 2)->accessibleName().contains("40°"),
          box(a, 2)->accessibleName());
    const QString later = text(a, "satelliteLater");
    check("the later list starts after the boxes, and stops six hours out",
          later.contains("Meteor & a long name") && later.contains("SO-50") && !later.contains("AO-27")
              && !later.contains("Far off"), later);

    a.updateDisplay(at("03:55:00"));
    check("while it is up the count is to its set, and the direction is where it is now",
          text(a, "satelliteCountdown") == "Sets in 15:00" && text(a, "satellitePosition").endsWith("up"),
          text(a, "satellitePosition"));
    check("the first box says so", box(a, 1)->text().endsWith("Up now"), box(a, 1)->text());

    box(a, 2)->click();
    a.updateDisplay(at("03:56:00"));
    check("a chosen pass stays chosen", text(a, "satelliteName") == "ISS" && box(a, 2)->isChecked());
    check("the mark moves with the choice",
          box(a, 2)->text().contains(mark) && !box(a, 1)->text().contains(mark), box(a, 2)->text());
    {
        // Worked out again, a pass's times move by a second or two.
        SatPassList moved = list();
        moved.passes[1].aos = moved.passes[1].aos.addSecs(2);
        moved.passes[1].los = moved.passes[1].los.addSecs(-1);
        a.applyList(moved, at("03:56:30"));
        check("the chosen pass is still chosen after the list is worked out again",
              text(a, "satelliteName") == "ISS" && box(a, 2)->isChecked(), text(a, "satelliteName"));
        a.applyList(list(), at("03:56:30"));
    }
    check("its note is shown", text(a, "satelliteNote") == "Cross-band repeater.");
    a.updateDisplay(at("04:11:00"));
    check("when the pass before it has set it is still the one shown",
          text(a, "satelliteName") == "ISS" && text(a, "satelliteCountdown") == "Sets in 4:00",
          text(a, "satelliteCountdown"));
    a.updateDisplay(at("04:16:00"));
    check("once the chosen pass is over the next one takes its place",
          text(a, "satelliteName") == "AO-27" && box(a, 1)->isChecked());
    check("a frequency the list does not give is a dash", text(a, "satelliteUplink") == QString::fromUtf8("—"),
          text(a, "satelliteUplink"));
    check("an ampersand in a name is not taken for a shortcut",
          box(a, 2)->text().contains("&&") && !box(a, 2)->accessibleName().contains("&&"), box(a, 2)->text());

    auto* low = a.findChild<QSpinBox*>("satelliteMinElevation");
    check("the lowest setting is the height passes start at, since lower would do nothing",
          low->minimum() == static_cast<int>(SatelliteApplet::kHorizonDeg) && low->value() == low->minimum(),
          QString::number(low->minimum()));
    a.updateDisplay(at("03:40:00"));
    low->setValue(20);
    a.updateDisplay(at("03:40:00"));
    check("the later list leaves out passes that stay low",
          !text(a, "satelliteLater").contains("AO-7") && text(a, "satelliteLater").contains("SO-50"),
          text(a, "satelliteLater"));
    check("that choice is kept in the feature's own settings object", SatelliteSettings::minElevation() == 20);

    a.updateDisplay(at("12:00:00"));
    check("after the last pass there is nothing to show, and it says so",
          text(a, "satelliteName") == "<hidden>" && text(a, "satelliteStatus") == "No passes to show",
          text(a, "satelliteStatus"));

    SatPassList old = list();
    old.newestEpoch = at("03:00:00").addDays(-9);
    a.applyList(old, at("03:40:00"));
    {
        // Satellites whose elements are too old to use are not in the list.
        // The applet must say so, or they look like "no pass today".
        SatPassList some = list();
        some.outOfDate = QStringList{"AO-7", "FO-29"};
        a.applyList(some, at("03:40:00"));
        check("satellites left out for old orbit data are named",
              text(a, "satelliteStatus") == "Not shown, orbit data out of date: AO-7, FO-29"
                  && text(a, "satelliteName") == "RS-44", text(a, "satelliteStatus"));
        some.outOfDate = QStringList{"A", "B", "C", "D", "E", "F"};
        a.applyList(some, at("03:40:00"));
        check("past four names the rest are counted",
              text(a, "satelliteStatus") == "Not shown, orbit data out of date: A, B, C, D, 2 more",
              text(a, "satelliteStatus"));
        SatPassList none;
        none.at = at("03:40:00");
        none.outOfDate = QStringList{"RS-44", "ISS"};
        a.applyList(none, at("03:40:00"));
        check("when every satellite's data is out of date it says that, not that there are no passes",
              text(a, "satelliteName") == "<hidden>" && text(a, "satelliteStatus").startsWith("Orbit data is out of date")
                  && !text(a, "satelliteStatus").contains("No passes"), text(a, "satelliteStatus"));
        SatPassList old = list();
        old.newestEpoch = at("03:40:00").addDays(-9);
        old.outOfDate = QStringList{"AO-7"};
        a.applyList(old, at("03:40:00"));
        check("with ageing data as well, both are said",
              text(a, "satelliteStatus") == "Orbit data is 9 days old\nNot shown, orbit data out of date: AO-7",
              text(a, "satelliteStatus"));
    }
    a.applyList(old, at("03:40:00"));
    check("old orbit data is called out", text(a, "satelliteStatus") == "Orbit data is 9 days old",
          text(a, "satelliteStatus"));

    // The applet shows; it has nothing to do with keying (RFC #8282 ruling).
    bool warns = false;
    for (const QWidget* w : a.findChildren<QWidget*>()) {
        const QString all = w->toolTip() + w->accessibleName() + w->accessibleDescription()
            + w->property("text").toString();
        warns = warns || all.contains("transmit", Qt::CaseInsensitive);
    }
    check("nothing in the applet tells the operator not to transmit", !warns);
}

const char* kTle = R"DATA(ISS (ZARYA)
1 25544U 98067A   26357.96178094  .00004904  00000+0  93929-4 0  9999
2 25544  51.6328  80.8067 0006726 160.5949 199.5297 15.49970573601178
RS-44 & BREEZE-KM R/B
1 44909U 19096E   26357.90450208  .00000039  00000+0  10480-3 0  9999
2 44909  82.5201 213.6341 0218356  60.9072 301.3702 12.79750981326618)DATA";
const char* kList = R"JSON({"satellites":[
 {"key":"ISS","tle":"ISS (ZARYA)","uplink_khz":145990,"downlink_khz":437800,"up_mode":"FM","down_mode":"FM"},
 {"key":"RS-44","tle":"RS-44 & BREEZE-KM R/B","uplink_khz":145965,"downlink_khz":435640,
  "up_mode":"LSB","down_mode":"USB","xpdr":"REV"}]})JSON";

void testStation()
{
    const QDateTime now(QDate(2026, 12, 24), QTime(18, 0, 0), QTimeZone::UTC);
    SatelliteApplet a;
    a.setElements(SatelliteLocal::parseElements(kTle), SatelliteLocal::parseList(kList));
    a.refresh(now);
    check("orbit elements alone are not enough: it still asks for the station",
          text(a, "satelliteName") == "<hidden>" && text(a, "satelliteStatus").contains("where the station is"));

    auto* edit = a.findChild<QLineEdit*>("satelliteStation");
    edit->setText("nowhere");
    emit edit->editingFinished();
    check("a position that cannot be read is refused, with a reason",
          text(a, "satelliteStatus").contains("not a locator") && SatelliteSettings::station().isEmpty(),
          text(a, "satelliteStatus"));

    a.refresh(now);
    check("and the reason stays until the position is put right",
          text(a, "satelliteStatus").contains("not a locator"), text(a, "satelliteStatus"));

    edit->setText("FN20");
    emit edit->editingFinished();
    a.refresh(now);
    check("then it goes", !text(a, "satelliteStatus").contains("not a locator"), text(a, "satelliteStatus"));
    const QString typedFirst = text(a, "satelliteName") + " " + text(a, "satelliteCountdown");
    check("a four-character locator is enough for a pass list", text(a, "satelliteName") != "<hidden>", typedFirst);
    check("it is kept in the feature's own settings object, not a loose key",
          SatelliteSettings::station() == "FN20"
              && AppSettings::instance().value("Satellite", QString()).toString().contains("\"locator\":\"FN20\"")
              && AppSettings::instance().value("Satellite", QString()).toString().contains("\"version\":1"),
          AppSettings::instance().value("Satellite", QString()).toString());

    // The far side of the world: the passes cannot be the same ones.
    a.setRadioPosition(true, -33.9, 151.2);
    a.refresh(now);
    const QString radioFirst = text(a, "satelliteName") + " " + text(a, "satelliteCountdown");
    check("a radio with a GPS fix is used in place of the typed position", radioFirst != typedFirst, radioFirst);
    check("and the applet says so", text(a, "satelliteStationSource").contains("GPS"));
    check("the typed position is left as it was", SatelliteSettings::station() == "FN20" && edit->text() == "FN20");

    a.setRadioPosition(false, 0.0, 0.0);
    a.refresh(now);
    check("when the fix goes, the typed position is used again",
          text(a, "satelliteName") + " " + text(a, "satelliteCountdown") == typedFirst
              && text(a, "satelliteStationSource") == "<hidden>");
    a.setRadioPosition(true, 0.0, 0.0);
    a.refresh(now);
    check("a fix at 0, 0 is not a position",
          text(a, "satelliteName") + " " + text(a, "satelliteCountdown") == typedFirst);

    // A clock set back by a time sync must not hold the list for as long.
    a.refresh(now);
    a.onTick(now.addSecs(SatelliteApplet::kRefreshS - 1));
    check("inside five minutes the list is not worked out again", a.workedOutAt() == now);
    a.onTick(now.addSecs(-3600));
    check("a clock set back works the list out again at once", a.workedOutAt() == now.addSecs(-3600),
          a.workedOutAt().toString(Qt::ISODate));
    check("due: not before the time, at the time, and when the clock went back",
          !SatelliteApplet::due(now, now.addSecs(59), 60) && SatelliteApplet::due(now, now.addSecs(60), 60)
              && SatelliteApplet::due(now, now.addSecs(-1), 60) && SatelliteApplet::due(QDateTime(), now, 60));

    {
        // A listed satellite that no element file has.
        SatelliteApplet b;
        QByteArray longer(kList);
        longer.replace("]}", R"(,{"key":"XX-1","display":"Example One","tle":"NOT IN ANY FILE"}]})");
        b.setElements(SatelliteLocal::parseElements(kTle), SatelliteLocal::parseList(longer));
        b.refresh(now);
        check("a satellite with no orbit data is named, by the name the boxes use",
              text(b, "satelliteStatus") == "Not shown, no orbit data: Example One", text(b, "satelliteStatus"));

        // A source that answered 403 is not asked again, so "it is fetched
        // again" would not be true.
        for (const auto& source : SatelliteElementsStore::defaultSources()) {
            if (source.url.host().contains("celestrak")) {
                b.store().noteRefused(source, 403);
            }
        }
        b.refresh(now);
        check("a source that refused is named, once",
              text(b, "satelliteStatus").count("celestrak.org refused the request") == 1
                  && text(b, "satelliteStatus").contains("not asked again"), text(b, "satelliteStatus"));
        SatPassList none;
        none.at = now;
        none.outOfDate = QStringList{"RS-44", "ISS"};
        b.applyList(none, now);
        check("and out-of-date data is then not promised a fetch",
              text(b, "satelliteStatus").startsWith("Orbit data is out of date, so no passes are shown.")
                  && !text(b, "satelliteStatus").contains("fetched again"), text(b, "satelliteStatus"));
        SatPassList some;
        some.at = now;
        some.newestEpoch = now;
        some.outOfDate = QStringList{"XX-1"};
        some.passes = {pass("RS-44", "03:50:00", "04:10:00")};
        some.passes[0].aos = now.addSecs(600);
        some.passes[0].los = now.addSecs(1200);
        b.applyList(some, now);
        check("the out-of-date list uses the names the boxes use",
              text(b, "satelliteStatus").contains("orbit data out of date: Example One"), text(b, "satelliteStatus"));
    }

    {
        // The settings dump goes into a support bundle that is attached to a
        // public issue. The position must not be readable in it.
        const QString withLocator = SettingsSanitizer::dump();
        SatelliteSettings::setStation("40.6892, -74.0445");
        const QString withPair = SettingsSanitizer::dump();
        SatelliteSettings::setStation("FN20");
        check("the settings dump keeps the Satellite row but not the locator",
              withLocator.contains("Satellite") && !withLocator.contains("FN20"));
        check("nor a latitude and longitude",
              withPair.contains("Satellite") && !withPair.contains("40.6892") && !withPair.contains("74.0445"));

        a.setListError("line 3: a comma is missing");
        check("a mistake in the user's satellites.json is shown, since the file is ignored whole",
              text(a, "satelliteStatus").contains("Your satellites.json was not used: line 3: a comma is missing"),
              text(a, "satelliteStatus"));
        a.setListError(QString());
        check("and goes when the file is right", !text(a, "satelliteStatus").contains("satellites.json"));
    }

    {
        // Two entries in the list may share a name: the chosen pass is told
        // from the others by its key, or the wrong downlink is shown.
        SatPassList same;
        same.at = now;
        same.newestEpoch = now;
        const double downlinks[] = {145.800, 145.825, 437.800};
        for (int i = 0; i < 3; ++i) {
            SatPass p = pass("ISS", "03:50:00", "04:10:00");
            p.key = QStringLiteral("ISS-%1").arg(i + 1);
            p.aos = now.addSecs(600 + i * 60);
            p.los = now.addSecs(1200 + i * 60);
            p.downlinkMhz = downlinks[i];
            p.downMode = QStringLiteral("FM");
            same.passes.append(p);
        }
        SatelliteApplet c;
        c.resize(700, 900);
        c.show();
        c.applyList(same, now);
        box(c, 2)->click();
        c.updateDisplay(now);
        check("of passes that share a name, the one chosen is the one shown",
              box(c, 2)->isChecked() && !box(c, 3)->isChecked() && text(c, "satelliteDownlink") == "145.825 FM",
              text(c, "satelliteDownlink"));
    }

    // Read back from disk, as a restart would: the same settings object in
    // memory would pass this without anything having been saved.
    AppSettings::instance().load();
    SatelliteApplet again;
    again.setElements(SatelliteLocal::parseElements(kTle), SatelliteLocal::parseList(kList));
    again.refresh(now);
    check("a new applet starts from the saved position, with its settings closed",
          text(again, "satelliteName") + " " + text(again, "satelliteCountdown") == typedFirst
              && !again.findChild<QLineEdit*>("satelliteStation")->isVisibleTo(&again));
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("satellite_applet_test"));
    QApplication app(argc, argv);
    AppSettings::instance().load();     // nothing is saved before a load
    testPasses();
    SatelliteSettings::setMinElevation(0);
    testStation();
    std::printf("\n%s (%d failed)\n", g_failed == 0 ? "all checks passed" : "CHECKS FAILED", g_failed);
    return g_failed == 0 ? 0 : 1;
}
