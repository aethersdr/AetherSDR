// The forecast container (tools/path-forecast-agent) has no Qt and so has its own
// copy of three rules of the app. This gives both the same made-up input.
#include "../tools/path-forecast-agent/forecast.h"
#include "../tools/path-forecast-agent/history.h"
#include "core/PathForecastView.h"
#include "core/PathReportStore.h"

#include <QTemporaryDir>
#include <QtTest>

#include <random>

namespace forecast {
AetherSDR::PathForecastHistory historyFrom(const std::vector<Rec>& records, double ownLat,
                                           double ownLon, long long issueHour);
}

using namespace AetherSDR;

class PathForecastAgentTest : public QObject {
    Q_OBJECT

private slots:
    void sameHistory();
    void sameSolarValues();
};

void PathForecastAgentTest::sameHistory()
{
    constexpr qint64 kNow = 1'798'750'000;
    constexpr qint64 kIssue = kNow / 3600;
    const QStringList calls{"Q1AAA", " q1aaa ", "Q2BBB/P", "Q3_X", "Q4-1", "Q5CCC", "Q6DDD", "Q7EEE",
                            "Q0AAA", "12345", "Q", "/Q1AA", "Q8 FF", "", "Q9ABCDEFGHIJKLMNOPQRS"};
    const QStringList locators{"PM95", "pm95vq", "PM95VQ12", "FN31", "FN31pr", "JJ01", "JJ00aa", "RR99XX",
                               "AA00", "SS00", "FN3", "FN31zz", "", "FN31p", "JO50"};
    // Not "-": the container's file writes that for no mode.
    const QStringList modes{"FT8", "ft4", "", "WSPR", "A VERY LONG NAME OF A MODE"};
    const QList<int> bands{160, 80, 60, 40, 30, 20, 17, 15, 12, 10, 6, 2, 0};

    QTemporaryDir folder;
    PathReportStore app(folder.filePath("reports.db"));
    History agent(folder.filePath("history.tsv").toStdString());
    std::mt19937 random(7);
    const auto pick = [&random](const auto& list) { return list.at(random() % list.size()); };
    int accepted = 0;
    for (int i = 0; i < 20'000; ++i) {
        PathReport report;
        report.ownCall = i % 50 ? QStringLiteral("q0aaa") : QStringLiteral("Q0ZZZ");
        report.farCall = pick(calls);
        report.farLocator = pick(locators);
        report.bandMeters = pick(bands);
        // Most within the 28 days, in few hours so that they meet, and some outside.
        report.epochSeconds = kNow - 3600 * qint64(random() % 30 * 24 + random() % 3) - random() % 3600;
        report.mode = pick(modes);
        if (random() % 4) {
            report.snrDb = static_cast<int>(random() % 175) - 68;
        }
        const auto result = app.addReport(report, kNow);
        ReportKey key{report.epochSeconds / 3600, report.bandMeters, report.ownCall.toStdString(),
                      report.farCall.toStdString(), report.mode.toStdString()};
        ReportValue value{report.farLocator.toStdString(),
                          std::uint64_t{1} << (report.epochSeconds / 60 % 60), report.snrDb};
        const bool kept = agent.add(key, value, kNow);
        QVERIFY2(kept == (result != PathReportStore::AddResult::Rejected),
                 qPrintable(QStringLiteral("report %1: %2 %3").arg(i).arg(report.farCall, report.farLocator)));
        accepted += kept;
    }
    QVERIFY(accepted > 2000);
    QCOMPARE(static_cast<int>(agent.reports().size()), app.size());

    std::vector<forecast::Rec> records;
    for (const auto& [key, value] : agent.reports()) {
        if (key.own == "Q0AAA") {
            records.push_back({key.hour, key.band, key.far, value.locator, value.snr.value_or(0),
                               value.snr.has_value()});
        }
    }
    const PathForecastHistory want = app.forecastHistory("Q0AAA", 0.5, 0.5, kIssue);
    const PathForecastHistory got = forecast::historyFrom(records, 0.5, 0.5, kIssue);
    QVERIFY(want.reports.size() > 500);
    QCOMPARE(got.receivers.size(), want.receivers.size());
    for (qsizetype i = 0; i < want.receivers.size(); ++i) {
        QCOMPARE(got.receivers[i].id, want.receivers[i].id);
        QVERIFY(got.receivers[i].lat == want.receivers[i].lat && got.receivers[i].lon == want.receivers[i].lon);
    }
    QCOMPARE(got.airHours.size(), want.airHours.size());
    for (qsizetype i = 0; i < want.airHours.size(); ++i) {
        QCOMPARE(got.airHours[i].bandMeters, want.airHours[i].bandMeters);
        QCOMPARE(got.airHours[i].hour, want.airHours[i].hour);
        QCOMPARE(got.airHours[i].listeners, want.airHours[i].listeners);
    }
    QCOMPARE(got.reports.size(), want.reports.size());
    for (qsizetype i = 0; i < want.reports.size(); ++i) {
        QCOMPARE(got.reports[i].receiver, want.reports[i].receiver);
        QCOMPARE(got.reports[i].bandMeters, want.reports[i].bandMeters);
        QCOMPARE(got.reports[i].hour, want.reports[i].hour);
        QVERIFY(got.reports[i].snrDb == want.reports[i].snrDb);
    }
}

void PathForecastAgentTest::sameSolarValues()
{
    for (const int flux : {-1, 0, 1, 64, 148, 400, 1000, 1001}) {
        for (const int daily : {0, 70, 300, 1001}) {
            for (const int a : {-1, 0, 7, 400, 401}) {
                for (int k = -1; k <= 29; ++k) {
                    PropForecast current;
                    current.sfi = flux;
                    current.aIndex = a;
                    current.kIndex = k / 3.0;
                    PropForecastDetail detail;
                    detail.solarFlux10cm = daily;
                    const auto want = PathForecastConditions::from(current, true, detail);
                    const forecast::Solar got = forecast::solarFrom(flux, daily, a, k / 3.0);
                    QCOMPARE(got.f107, want.solar.f107);
                    QCOMPARE(got.dailyAp, want.solar.dailyAp);
                    QCOMPARE(got.ap3h, want.solar.ap3h);
                    QCOMPARE(got.f107Known, want.f107Known);
                    QCOMPARE(got.dailyApKnown, want.dailyApKnown);
                    QCOMPARE(got.latestK, want.latestK);
                }
            }
        }
    }
}

QTEST_GUILESS_MAIN(PathForecastAgentTest)
#include "path_forecast_agent_test.moc"
