// PropDashboardDialog driven by a PropForecastClient over file:// fixtures,
// built with FetchOnOpen::No so nothing touches the network: the refresh timer
// is precise at kDetailRefreshMs; without a NOAA forecast the forecast tables
// are not drawn as zeros; NOAA's last good values stay on the cards and tables
// when a refresh fails; a HamQSL field the current feed omits shows the
// placeholder instead of an older value.

#include "gui/PropDashboardDialog.h"
#include "core/PropForecastClient.h"
#include "TestSettingsProfile.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QTemporaryDir>
#include <QThread>

#include <cstdio>
#include <functional>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

bool waitUntil(const std::function<bool()>& predicate, int timeoutMs = 5000)
{
    QElapsedTimer t;
    t.start();
    while (!predicate() && t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::usleep(200);
    }
    return predicate();
}

int labelsShowing(QWidget& w, const QString& text)
{
    int n = 0;
    for (QLabel* label : w.findChildren<QLabel*>()) {
        if (label->text() == text) { ++n; }
    }
    return n;
}

static_assert(2 * PropForecastClient::kDetailRefreshMs > PropForecastClient::kHamQslIntervalMs,
              "two dashboard refreshes must clear the HamQSL limit");

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("prop_dashboard_refresh_test"));
    QApplication app(argc, argv);

    QTemporaryDir dir;
    check(dir.isValid(), "the fixture directory is created");
    const auto write = [&](const char* name, const QByteArray& body) {
        QFile f(dir.filePath(QString::fromLatin1(name)));
        check(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "fixture opens for writing");
        f.write(body);
    };
    const auto remove = [&](const char* name) { QFile::remove(dir.filePath(QString::fromLatin1(name))); };
    const auto url = [&](const char* name) { return QUrl::fromLocalFile(dir.filePath(QString::fromLatin1(name))); };

    write("band.xml", "<solardata><band name=\"80m-40m\" time=\"day\">Good</band>"
                      "<geomagfield>QUIET</geomagfield></solardata>\n");
    write("indices.txt", "2026 12 15  150  100  300  5  -999  B1.0  0 0 0 0 0 0 0\n");
    write("xray.json", "[{\"energy\":\"0.1-0.8nm\",\"flux\":1.2e-6}]");

    PropForecastClient client;
    client.setEndpointsForTest({url("wwv.txt"), url("forecast.txt"), url("indices.txt"),
                                url("band.xml"), url("xray.json")});
    qint64 monotonicMs = 0;
    qint64 wallMs = 1'765'800'000'000;
    client.setClocksForTest([&] { return monotonicMs; }, [&] { return wallMs; });
    int updates = 0;
    QObject::connect(&client, &PropForecastClient::detailUpdated, [&] { ++updates; });
    const auto refresh = [&] {
        const int before = updates;
        client.fetchDetail();
        return waitUntil([&] { return updates > before; });
    };

    PropDashboardDialog dlg(&client, nullptr, PropDashboardDialog::FetchOnOpen::No);

    const QTimer& timer = dlg.refreshTimerForTest();
    check(timer.interval() == PropForecastClient::kDetailRefreshMs,
          "an open dashboard refreshes every kDetailRefreshMs");
    check(timer.timerType() == Qt::PreciseTimer, "the refresh timer is precise, so it never fires early");

    // No NOAA forecast yet: the band conditions arrive, the forecast tables are
    // not drawn as zeros.
    check(refresh(), "detailUpdated fires without the NOAA forecast");
    check(labelsShowing(dlg, QStringLiteral("0.00")) == 0, "no Kp cell shows 0.00 without a forecast");
    check(labelsShowing(dlg, QStringLiteral("0%")) == 0, "no probability shows 0% without a forecast");
    check(labelsShowing(dlg, QStringLiteral("Good")) == 1, "the band conditions are shown");
    check(labelsShowing(dlg, QStringLiteral("QUIET")) == 1, "the geomagnetic field is shown");

    // The forecast arrives and is drawn.
    write("forecast.txt", ":Product: 3-Day Forecast\n"
                          "             Dec 15       Dec 16       Dec 17\n"
                          "00-03UT       2.00         2.67         1.67\n");
    monotonicMs += 1000;
    wallMs += 1000;
    check(refresh(), "the forecast refresh completes");
    check(labelsShowing(dlg, QStringLiteral("2.67")) >= 1, "the Kp table is drawn");
    check(labelsShowing(dlg, QStringLiteral("Dec 15")) == 1, "the day headers are drawn");
    check(labelsShowing(dlg, QStringLiteral("100")) == 1, "the sunspot card shows the daily indices");

    // NOAA unreachable for a refresh: cards and tables keep their last good values.
    remove("forecast.txt");
    remove("indices.txt");
    monotonicMs += 1000;
    wallMs += 1000;
    check(refresh(), "a refresh with NOAA unavailable completes");
    check(labelsShowing(dlg, QStringLiteral("2.67")) >= 1, "the Kp table keeps the last good forecast");
    check(labelsShowing(dlg, QStringLiteral("100")) == 1, "the sunspot card keeps the last good value");
    check(labelsShowing(dlg, QStringLiteral("C1.2")) >= 1, "the X-ray card keeps GOES's class");

    // An hour later HamQSL's feed omits the geomagnetic field: its pill shows the
    // placeholder rather than last hour's value.
    write("band.xml", "<solardata><band name=\"80m-40m\" time=\"day\">Fair</band></solardata>\n");
    monotonicMs += PropForecastClient::kHamQslIntervalMs;
    wallMs += PropForecastClient::kHamQslIntervalMs;
    check(refresh(), "the hourly HamQSL refresh completes");
    check(labelsShowing(dlg, QStringLiteral("Fair")) == 1, "the new band conditions are shown");
    check(labelsShowing(dlg, QStringLiteral("QUIET")) == 0, "an omitted HamQSL field is not carried over");

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("prop_dashboard_refresh_test: all checks passed\n");
    return 0;
}
