// PropForecastClient over file:// fixtures with injected clocks (no network):
// HamQSL is requested at most once per hour while NOAA is requested on every
// refresh; the last good HamQSL feed is reused between requests and only a
// body with band rows replaces it; a request that never reached HamQSL does
// not use up the hour; sleep counts toward the hour; the dashboard cadence
// refreshes HamQSL every second tick; detailUpdated fires without a NOAA
// forecast; GOES supplies the X-ray class with HamQSL as the fallback; a
// batch is published whole and every source keeps its last good values.

#include "core/PropForecastClient.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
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

constexpr qint64 kHour = PropForecastClient::kHamQslIntervalMs;
constexpr qint64 kWallEpoch = 1'765'800'000'000;  // any fixed UTC instant

QByteArray bandFeed(const QString& day, const QString& extra = {})
{
    return QStringLiteral(
               "<solardata><calculatedconditions>"
               "<band name=\"80m-40m\" time=\"day\">%1</band>"
               "<band name=\"80m-40m\" time=\"night\">Fair</band>"
               "</calculatedconditions>%2</solardata>\n")
        .arg(day, extra)
        .toUtf8();
}

QByteArray forecastText(const QString& firstDay, const QString& extra = {})
{
    return QStringLiteral(
               ":Product: 3-Day Forecast\n"
               "             %1       Dec 16       Dec 17\n"
               "00-03UT       2.00         2.67         1.67\n"
               "03-06UT       1.33         2.00         1.67\n"
               "%2")
        .arg(firstDay, extra)
        .toUtf8();
}

// One client wired to its own fixture directory and clocks.
struct Rig {
    QTemporaryDir dir;
    PropForecastClient client;
    qint64 monotonicMs = 0;
    qint64 wallMs = kWallEpoch;
    int updates = 0;

    Rig()
    {
        check(dir.isValid(), "the fixture directory is created");
        const auto url = [this](const char* name) {
            return QUrl::fromLocalFile(dir.filePath(QString::fromLatin1(name)));
        };
        client.setEndpointsForTest({url("wwv.txt"), url("forecast.txt"), url("indices.txt"),
                                    url("band.xml"), url("xray.json")});
        client.setClocksForTest([this] { return monotonicMs; }, [this] { return wallMs; });
        QObject::connect(&client, &PropForecastClient::detailUpdated, [this] { ++updates; });
        write("forecast.txt", forecastText(QStringLiteral("Dec 15")));
        write("indices.txt", "2026 12 15  150  100  300  5  -999  B1.0  0 0 0 0 0 0 0\n");
        write("xray.json", "[{\"energy\":\"0.1-0.8nm\",\"flux\":1.2e-6}]");
    }

    void write(const char* name, const QByteArray& body)
    {
        QFile f(dir.filePath(QString::fromLatin1(name)));
        check(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "fixture opens for writing");
        f.write(body);
    }

    void remove(const char* name) { QFile::remove(dir.filePath(QString::fromLatin1(name))); }

    void advance(qint64 ms)
    {
        monotonicMs += ms;
        wallMs += ms;
    }

    // One refresh: returns false if detailUpdated did not arrive.
    bool refresh()
    {
        const int before = updates;
        client.fetchDetail();
        return waitUntil([&] { return updates > before; });
    }

    QString band() const { return client.lastDetail().bandDay[0]; }
};

// The body's request counts: calls at 0, T/2, T-1 ms and T request HamQSL
// 1, 1, 1, 2 times, while NOAA is read on every call.
void testHourlyGate()
{
    Rig r;
    const qint64 at[] = {0, kHour / 2, kHour - 1, kHour};
    const char* expected[] = {"V1", "V1", "V1", "V4"};
    for (int i = 0; i < 4; ++i) {
        r.monotonicMs = at[i];
        r.wallMs = kWallEpoch + at[i];
        r.write("band.xml", bandFeed(QStringLiteral("V%1").arg(i + 1)));
        const QString day = QStringLiteral("Nov %1").arg(i + 1);
        r.write("forecast.txt", forecastText(day));
        check(r.refresh(), "each refresh emits detailUpdated");
        check(r.band() == QLatin1String(expected[i]),
              "HamQSL is requested at 0 and again only once an hour has passed");
        check(r.client.lastDetail().dayLabels[0] == day, "NOAA's forecast is read on every refresh");
    }
}

// Between requests the cached feed is what lastDetail() shows, including the
// synchronous read AetherMap makes right after fetchDetail().
void testCacheBetweenRequests()
{
    Rig r;
    r.write("band.xml", bandFeed(QStringLiteral("V1")));
    r.refresh();
    r.write("band.xml", bandFeed(QStringLiteral("V2")));
    r.advance(10 * 60 * 1000);
    r.client.fetchDetail();
    check(r.band() == QLatin1String("V1"), "the cached feed is readable as soon as fetchDetail() returns");
    waitUntil([&] { return r.updates == 2; });
    check(r.band() == QLatin1String("V1"), "the cached feed survives the refresh");
}

// A second call while a batch is outstanding is ignored: the batch emits once,
// after all four of its replies, so the emitted detail is complete.
void testInFlightGuard()
{
    PropForecastDetail emitted;
    Rig r;
    r.write("band.xml", bandFeed(QStringLiteral("V1")));
    QObject::connect(&r.client, &PropForecastClient::detailUpdated,
                     [&](const PropForecastDetail& d) { emitted = d; });
    r.client.fetchDetail();
    r.client.fetchDetail();
    waitUntil([&] { return r.updates >= 1; });
    QElapsedTimer settle;
    settle.start();
    waitUntil([&] { return settle.elapsed() >= 200; }, 300);
    check(r.updates == 1, "overlapping fetchDetail() calls emit detailUpdated once");
    check(emitted.valid && emitted.bandDay[0] == QLatin1String("V1")
              && emitted.solarFlux10cm == 150 && emitted.xrayClass == QLatin1String("C1.2"),
          "the one emission carries every source of the batch");
    r.advance(1000);
    check(r.refresh(), "the next refresh runs after the batch finished");
}

// A 200 without band rows never replaces the last good feed.
void testNonFeedBodyKeepsCache()
{
    Rig r;
    r.write("band.xml", bandFeed(QStringLiteral("V1")));
    r.refresh();
    r.advance(kHour);
    r.write("band.xml", "<html><body>Down for maintenance</body></html>\n");
    r.refresh();
    check(r.band() == QLatin1String("V1"), "a maintenance page leaves the band conditions in place");
    r.advance(1000);
    r.write("band.xml", bandFeed(QStringLiteral("V2")));
    r.refresh();
    check(r.band() == QLatin1String("V1"),
          "the rejected reply still counted, and the cached feed is still the good one");

    r.advance(kHour);
    r.write("band.xml", "<band name=\"80m-40m\">no time attribute</band>\n");
    r.refresh();
    r.advance(1000);
    r.refresh();
    check(r.band() == QLatin1String("V1"), "a body that mentions <band but has no band row is refused");

    r.advance(kHour);
    r.write("band.xml", bandFeed(QStringLiteral("V3")));
    r.refresh();
    check(r.band() == QLatin1String("V3"), "the next good feed replaces the cache");
}

// A fresh feed replaces every HamQSL field: what it omits is cleared.
void testFreshFeedReplacesEveryField()
{
    Rig r;
    r.write("band.xml", bandFeed(QStringLiteral("V1"),
                                 QStringLiteral("<geomagfield>QUIET</geomagfield>"
                                                "<signalnoise>S1-S2</signalnoise>"
                                                "<solarwind>420.0</solarwind>")));
    r.refresh();
    check(r.client.lastDetail().geomagField == QLatin1String("QUIET"), "the first feed's fields are shown");
    r.advance(kHour);
    r.write("band.xml", bandFeed(QStringLiteral("V2")));
    r.refresh();
    const PropForecastDetail det = r.client.lastDetail();
    check(det.bandDay[0] == QLatin1String("V2"), "the fresh feed is shown");
    check(det.geomagField.isEmpty() && det.signalNoise.isEmpty() && det.solarWind < 0,
          "fields the fresh feed omits are cleared, not carried over from the last hour");
}

// Only a request that provably never reached HamQSL re-arms the hour.
void testFailedRequestRearm()
{
    {
        Rig r;
        r.remove("band.xml");
        r.refresh();
        check(r.band().isEmpty(), "no band conditions without a feed");
        r.write("band.xml", bandFeed(QStringLiteral("V1")));
        r.advance(1000);
        r.refresh();
        check(r.band().isEmpty(), "a failure HamQSL may have seen still uses up the hour");
        r.advance(kHour);
        r.refresh();
        check(r.band() == QLatin1String("V1"), "the next hour requests again");
    }

    const QNetworkReply::NetworkError neverReached[] = {
        QNetworkReply::HostNotFoundError, QNetworkReply::ConnectionRefusedError,
        QNetworkReply::NetworkSessionFailedError, QNetworkReply::TemporaryNetworkFailureError,
        QNetworkReply::ProxyNotFoundError, QNetworkReply::ProxyConnectionRefusedError,
        QNetworkReply::ProxyAuthenticationRequiredError};
    for (const auto error : neverReached) {
        Rig r;
        r.write("band.xml", bandFeed(QStringLiteral("V1")));
        r.refresh();
        r.client.bandReplyForTest(error, {});
        r.write("band.xml", bandFeed(QStringLiteral("V2")));
        r.advance(1000);
        r.refresh();
        check(r.band() == QLatin1String("V2"),
              "a request that never reached HamQSL does not count against the hour");
    }

    const QNetworkReply::NetworkError reached[] = {
        QNetworkReply::OperationCanceledError, QNetworkReply::SslHandshakeFailedError,
        QNetworkReply::InternalServerError, QNetworkReply::ServiceUnavailableError,
        QNetworkReply::ProxyConnectionClosedError, QNetworkReply::ProxyTimeoutError,
        QNetworkReply::UnknownNetworkError};
    for (const auto error : reached) {
        Rig r;
        r.write("band.xml", bandFeed(QStringLiteral("V1")));
        r.refresh();
        r.client.bandReplyForTest(error, {});
        r.write("band.xml", bandFeed(QStringLiteral("V2")));
        r.advance(1000);
        r.refresh();
        check(r.band() == QLatin1String("V1"), "a failure HamQSL may have seen counts against the hour");
    }
}

// The monotonic clock stops during sleep; the wall clock counts it. A backward
// wall-clock step cannot bring a request forward.
void testSleepAndClockSteps()
{
    Rig r;
    r.write("band.xml", bandFeed(QStringLiteral("V1")));
    r.refresh();
    r.monotonicMs += 10 * 60 * 1000;
    r.wallMs += 8 * kHour;  // an overnight sleep
    r.write("band.xml", bandFeed(QStringLiteral("V2")));
    r.refresh();
    check(r.band() == QLatin1String("V2"), "time asleep counts toward the hour");

    r.monotonicMs += 10 * 60 * 1000;
    r.wallMs -= 5 * kHour;  // clock stepped back
    r.write("band.xml", bandFeed(QStringLiteral("V3")));
    r.refresh();
    check(r.band() == QLatin1String("V2"), "a backward clock step does not request early");
}

// The dashboard's cadence: with kDetailRefreshMs, every second tick requests
// HamQSL even when that tick runs with less latency than the one that made
// the previous request.
void testDetailCadence()
{
    Rig r;
    r.write("band.xml", bandFeed(QStringLiteral("T0")));
    r.refresh();  // the dashboard constructor's fetch
    const qint64 start = r.monotonicMs;
    for (int tick = 1; tick <= 12; ++tick) {
        const qint64 latency = (tick % 4 == 2) ? 900 : 0;
        r.monotonicMs = start + tick * qint64(PropForecastClient::kDetailRefreshMs) + latency;
        r.wallMs = kWallEpoch + (r.monotonicMs - start);
        const QString tag = QStringLiteral("T%1").arg(tick);
        r.write("band.xml", bandFeed(tag));
        r.refresh();
        const bool requested = r.band() == tag;
        check(requested == (tick % 2 == 0), "HamQSL is requested on every second dashboard tick");
    }
}

// detailUpdated still fires when NOAA's forecast is unavailable, so the band
// conditions reach the windows; the forecast is flagged invalid.
void testUpdateWithoutForecast()
{
    Rig r;
    r.remove("forecast.txt");
    r.write("band.xml", bandFeed(QStringLiteral("V1")));
    check(r.refresh(), "detailUpdated fires without the NOAA forecast");
    check(!r.client.lastDetail().valid, "the forecast is marked unavailable");
    check(r.band() == QLatin1String("V1"), "the band conditions arrive anyway");
}

// GOES supplies the X-ray class, decided when the batch is published rather
// than by which reply lands last. HamQSL's class fills in only until GOES has
// answered; after that GOES's last good class is kept through its failures.
void testXrayPrecedence()
{
    Rig r;
    r.remove("xray.json");
    r.write("band.xml", bandFeed(QStringLiteral("V1"), QStringLiteral("<xray>M1.0</xray>")));
    r.refresh();
    check(r.client.lastDetail().xrayClass == QLatin1String("M1.0"),
          "before GOES answers, HamQSL's class is shown");

    r.write("xray.json", "[{\"energy\":\"0.1-0.8nm\",\"flux\":1.2e-6}]");
    r.advance(1000);
    r.refresh();
    check(r.client.lastDetail().xrayClass == QLatin1String("C1.2"),
          "GOES supplies the X-ray class on a batch that reuses HamQSL's last feed");
    r.advance(kHour);
    r.refresh();
    check(r.client.lastDetail().xrayClass == QLatin1String("C1.2"),
          "GOES supplies the X-ray class on a batch that requests HamQSL");

    r.remove("xray.json");
    r.advance(1000);
    r.refresh();
    check(r.client.lastDetail().xrayClass == QLatin1String("C1.2"),
          "with GOES unavailable, its last good class is kept");
}

// NOAA's sources keep their last good values when a refresh fails or returns
// something unusable, and a good forecast replaces every forecast field.
void testNoaaKeepsLastGood()
{
    Rig r;
    r.write("band.xml", bandFeed(QStringLiteral("V1")));
    r.write("forecast.txt", forecastText(QStringLiteral("Dec 15"),
                                         QStringLiteral("R3 or greater    5%     5%     5%\n")));
    r.refresh();
    check(r.client.lastDetail().blackoutR3[0] == 5, "the first forecast is shown");

    r.remove("forecast.txt");
    r.remove("indices.txt");
    r.remove("xray.json");
    r.advance(1000);
    check(r.refresh(), "a refresh with NOAA unavailable completes");
    PropForecastDetail det = r.client.lastDetail();
    check(det.valid && det.dayLabels[0] == QLatin1String("Dec 15") && det.blackoutR3[0] == 5,
          "the forecast keeps its last good values");
    check(det.sunspotNumber == 100 && det.solarFlux10cm == 150, "the daily indices keep their last good values");
    check(det.xrayClass == QLatin1String("C1.2"), "the X-ray class keeps its last good value");

    r.write("forecast.txt", "R1-R2           50%           50%           50%\n");
    r.write("indices.txt", ":Product: Daily Solar Data\n# no data yet\n");
    r.advance(1000);
    r.refresh();
    det = r.client.lastDetail();
    check(det.dayLabels[0] == QLatin1String("Dec 15") && det.blackoutR1R2[0] == 0,
          "a forecast without a Kp table changes nothing");
    check(det.sunspotNumber == 100, "indices without a data line change nothing");

    r.write("forecast.txt", forecastText(QStringLiteral("Dec 16")));
    r.advance(1000);
    r.refresh();
    det = r.client.lastDetail();
    check(det.dayLabels[0] == QLatin1String("Dec 16") && det.blackoutR3[0] == 0,
          "a new forecast replaces every forecast field, clearing what it omits");
}

// lastDetail() is the last whole batch until the next one completes, so a read
// mid-batch never sees NOAA fields reset.
void testLastDetailIsWholeBatch()
{
    Rig r;
    r.write("band.xml", bandFeed(QStringLiteral("V1")));
    r.refresh();
    r.write("forecast.txt", forecastText(QStringLiteral("Nov 9")));
    r.advance(1000);
    r.client.fetchDetail();
    const PropForecastDetail during = r.client.lastDetail();
    check(during.valid && during.dayLabels[0] == QLatin1String("Dec 15") && during.sunspotNumber == 100
              && during.xrayClass == QLatin1String("C1.2") && during.bandDay[0] == QLatin1String("V1"),
          "mid-batch, lastDetail() is the previous whole batch");
    waitUntil([&] { return r.updates == 2; });
    check(r.client.lastDetail().dayLabels[0] == QLatin1String("Nov 9"), "the new batch is published when it completes");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testHourlyGate();
    testCacheBetweenRequests();
    testInFlightGuard();
    testNonFeedBodyKeepsCache();
    testFreshFeedReplacesEveryField();
    testFailedRequestRearm();
    testSleepAndClockSteps();
    testDetailCadence();
    testUpdateWithoutForecast();
    testXrayPrecedence();
    testNoaaKeepsLastGood();
    testLastDetailIsWholeBatch();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("prop_forecast_client_test: all checks passed\n");
    return 0;
}
