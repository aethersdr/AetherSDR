#include "TestSettingsProfile.h"

#include "core/AppSettings.h"
#include "core/CtyDatParser.h"
#include "core/PathForecastSettings.h"
#include "core/PathForecastView.h"
#include "core/PathForecastWeights.h"
#include "gui/PathForecastController.h"
#include "gui/PathForecastTable.h"
#include "gui/map/PathForecastHeat.h"

#include <QApplication>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <numbers>

namespace AetherSDR {

// Hands over a table, which the real weights would be needed for.
class PathForecastControllerTestAccess {
public:
    static void deliver(PathForecastController& controller, const PathForecastTable& table)
    {
        controller.m_table = table;
        controller.showBest();
    }
};

} // namespace AetherSDR

using namespace AetherSDR;

namespace {

constexpr qint64 kNoonUtc = 24 * 20000 + 12;
constexpr int kRow20m = 4;

PathForecastTable flat(float chance)
{
    PathForecastTable table;
    table.firstHour = kNoonUtc;
    for (auto& row : table.chance) {
        row.fill(chance);
    }
    return table;
}

DxccEntity country(const char* name, double lat, double lon)
{
    DxccEntity entity;
    entity.name = QString::fromLatin1(name);
    entity.latitude = lat;
    entity.longitude = lon;
    entity.hasLatLon = true;
    return entity;
}

} // namespace

class PathForecastViewTest : public QObject {
    Q_OBJECT

private slots:
    void headlineNamesTheOpeningAroundThePeak()
    {
        PathForecastTable table = flat(0.001f);
        auto& row = table.chance[kRow20m];
        row[9] = 0.2f;    // 21 UTC, under 60 percent of the peak
        row[10] = 0.3f;   // 22 UTC
        row[11] = 0.4f;
        row[12] = 0.3f;   // 00 UTC, the next day
        row[14] = 0.35f;  // after a gap
        const auto headline = PathForecastText::headline(table, QStringLiteral("Japan"));
        QCOMPARE(headline.plain(),
                 QStringLiteral("20 m is best to Japan, 22:00–01:00 UTC, up to 40%"));
    }

    void headlineIsPlainWithoutAnOpening()
    {
        PathForecastTable table = flat(0.0f);
        table.chance[kRow20m][1] = 0.02f;
        QCOMPARE(PathForecastText::headline(table, QStringLiteral("Japan")).plain(),
                 QStringLiteral("No good opening to Japan, best is 2%, 20 m at 13:00 UTC"));
        // Just below the limit must not read as the limit.
        table.chance[kRow20m][1] = 0.029f;
        QCOMPARE(PathForecastText::headline(table, QStringLiteral("Japan")).plain(),
                 QStringLiteral("No good opening to Japan, best is under 3%, 20 m at 13:00 UTC"));
        table.chance[kRow20m][1] = 0.03f;
        QCOMPARE(PathForecastText::headline(table, QStringLiteral("Japan")).plain(),
                 QStringLiteral("20 m is best to Japan, 13:00–14:00 UTC, up to 3%"));
        QVERIFY(PathForecastText::headline(flat(0.5f), QStringLiteral("Japan"))
                    .plain()
                    .contains(QStringLiteral("all day")));
    }

    void solarValuesFallBackToQuietAndSaySo()
    {
        const auto nothing = PathForecastConditions::from({}, false, {});
        QCOMPARE(nothing.solar.f107, PathForecastConditions::kQuiet.f107);
        QCOMPARE(nothing.solar.ap3h, PathForecastConditions::kQuiet.ap3h);
        QVERIFY(PathForecastText::conditions(nothing).contains(QStringLiteral("unknown")));

        PropForecast current;
        current.kIndex = 5.33;
        current.aIndex = 40;
        current.sfi = 150;
        const auto storm = PathForecastConditions::from(current, true, {});
        QCOMPARE(storm.solar.ap3h, 56.0);  // Kp 5+
        QCOMPARE(storm.solar.dailyAp, 40.0);
        QCOMPARE(storm.solar.f107, 150.0);
        QVERIFY(PathForecastText::conditions(storm).contains(QStringLiteral("less certain")));

        // Values from before polling was turned off are stale.
        PropForecastDetail detail;
        detail.solarFlux10cm = 120;
        const auto stale = PathForecastConditions::from(current, false, detail);
        QCOMPARE(stale.solar.f107, 120.0);
        QVERIFY(!stale.storm());
        QVERIFY(!stale.dailyApKnown);
    }

    void historyTextSaysWhatWasLearned()
    {
        PathForecastHistory history;
        QVERIFY(PathForecastText::learning(PathForecastLearning::from(history, {}, kNoonUtc, false), kNoonUtc)
                    .contains(QStringLiteral("not yet learned")));
        history.airHours = {{20, kNoonUtc - 30, 3}, {40, kNoonUtc - 5, 1}, {20, kNoonUtc - 6, 2}};
        const auto learned = PathForecastLearning::from(history, {}, kNoonUtc, true);
        QCOMPARE(learned.days, 2);
        QVERIFY(PathForecastText::learning(learned, kNoonUtc).contains(QStringLiteral("5 hours ago")));
        QCOMPARE(PathForecastText::learning({true, 1, 1, kNoonUtc - 1, true}, kNoonUtc),
                 QStringLiteral("Learned from 1 report over 1 day, the latest in the last hour."));
        // Kept reports count, and say their age, also while nothing is added.
        const QString old = PathForecastText::learning({false, 9, 2, kNoonUtc - 24 * 6, true}, kNoonUtc);
        QVERIFY(old.contains(QStringLiteral("6 days ago")));
        QVERIFY(old.contains(QStringLiteral("is off")));

        // Four weeks that begin at noon touch 29 dates.
        history.airHours.clear();
        for (int hour = 1; hour <= PathForecastHistory::kHours; ++hour) {
            history.airHours.append({20, kNoonUtc - hour, 1});
        }
        QCOMPARE(PathForecastLearning::from(history, {}, kNoonUtc, true).days, 28);
    }

    void historyTextSaysWhenTheFileIsNotUsed()
    {
        using State = PathReportFile::State;
        const auto text = [](const PathReportFile& file, int days) {
            return PathForecastText::learning({true, days, days, kNoonUtc - 1, true, file},
                                              kNoonUtc);
        };
        for (const auto& [state, word] : {std::pair{State::Damaged, "damaged"},
                                          {State::TooLarge, "too large"},
                                          {State::Unreadable, "could not be read"},
                                          {State::Newer, "newer version"}}) {
            const QString none = text({state, {}, false}, 0);
            QVERIFY2(none.contains(QLatin1String(word)), qPrintable(none));
            QVERIFY2(!none.contains(QStringLiteral("no reports")), qPrintable(none));
            QVERIFY(text({state, {}, false}, 1).contains(QLatin1String(word)));
        }
        QVERIFY(text({State::Damaged, QStringLiteral("old.json"), false}, 1)
                    .contains(QStringLiteral("old.json")));
        QVERIFY(text({State::Good, {}, true}, 1).contains(QStringLiteral("could not be saved")));
        // Nothing is claimed before the file was read.
        QVERIFY(PathForecastText::learning({}, kNoonUtc).isEmpty());
    }

    void aNewDestinationShowsItsBestOpeningOnce()
    {
        PathForecastController controller;
        QSignalSpy shown(&controller, &PathForecastController::bestShown);
        PathForecastTable table = flat(0.0f);
        table.firstHour = controller.firstHour();
        const auto deliver = [&](int band, int hour, float chance) {
            table.chance = flat(0.0f).chance;
            table.chance[band][hour] = chance;
            PathForecastControllerTestAccess::deliver(controller, table);
        };
        controller.setDestination(PathForecastPosition{35.0, 139.0}, true);
        deliver(kRow20m, 7, 0.4f);
        QCOMPARE(controller.band(), kRow20m);
        QCOMPARE(controller.hour(), controller.firstHour() + 7);
        QCOMPARE(shown.size(), 1);
        deliver(1, 2, 0.5f);  // the next hour's forecast for the same place
        QCOMPARE(controller.band(), kRow20m);

        controller.setDestination(PathForecastPosition{-30.0, 20.0}, true);
        deliver(1, 2, 0.02f);  // not worth moving for
        QCOMPARE(controller.band(), kRow20m);

        controller.setDestination(PathForecastPosition{50.0, 10.0}, true);
        controller.setBand(3);  // the operator was faster
        deliver(1, 2, 0.5f);
        QCOMPARE(controller.band(), 3);

        controller.setDestination(PathForecastPosition{40.0, -4.0}, false);  // the saved one
        deliver(1, 2, 0.5f);
        QCOMPARE(controller.band(), 3);
        QCOMPARE(shown.size(), 1);
    }

    void theTableFoldsForLackOfRoomUntilTheOperatorChooses()
    {
        constexpr int kTall = PathForecastFold::kRoomForTable;
        QWidget room;
        PathForecastFold fold(&room);
        room.resize(800, kTall - 1);
        room.show();
        fold.setRoom(&room);
        QVERIFY(!fold.isOpen());
        QSignalSpy changed(&fold, &PathForecastFold::openChanged);
        room.resize(800, kTall);
        QVERIFY(fold.isOpen());
        QCOMPARE(fold.accessibleName(), QStringLiteral("Hide the forecast table"));
        QCOMPARE(changed.size(), 1);

        fold.click();
        QVERIFY(!fold.isOpen());
        room.resize(800, kTall + 200);
        QVERIFY(!fold.isOpen());
        fold.click();
        room.resize(800, kTall - 100);
        QVERIFY(fold.isOpen());
    }

    void areaTextSaysWhetherAnybodyIsKnown()
    {
        PathForecastTable table = flat(0.1f);
        QVERIFY(PathForecastText::area(table).startsWith(QStringLiteral("No station within 500 km")));
        table.receivers = 1;
        QVERIFY(PathForecastText::area(table).contains(QStringLiteral("the only one")));
        table.receivers = 12;
        QVERIFY(PathForecastText::area(table).contains(QStringLiteral("best of the 12 that did")));
        QVERIFY(PathForecastText::area(table).contains(QStringLiteral("if someone there is listening")));
        QCOMPARE(PathForecastText::watts(23), QStringLiteral("0.2 W"));
        QCOMPARE(PathForecastText::watts(50), QStringLiteral("100 W"));
    }

    void destinationTextIsReadOrRejected_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<bool>("valid");
        QTest::addColumn<double>("lat");
        QTest::addColumn<double>("lon");
        QTest::newRow("grid") << " pm95 " << true << 35.5 << 139.0;
        QTest::newRow("comma") << "-33.9, 151.2" << true << -33.9 << 151.2;
        QTest::newRow("space") << "35 -120.5" << true << 35.0 << -120.5;
        QTest::newRow("empty") << "" << false << 0.0 << 0.0;
        QTest::newRow("one number") << "35.7" << false << 0.0 << 0.0;
        QTest::newRow("latitude") << "91, 0" << false << 0.0 << 0.0;
        QTest::newRow("longitude") << "0, 181" << false << 0.0 << 0.0;
        QTest::newRow("bad grid") << "ZZ99" << false << 0.0 << 0.0;
    }

    void destinationTextIsReadOrRejected()
    {
        QFETCH(QString, text);
        QFETCH(bool, valid);
        const auto place = PathForecastPlaces::parse(text);
        QCOMPARE(place.has_value(), valid);
        if (valid) {
            QTEST(place->lat, "lat");
            QTEST(place->lon, "lon");
        }
    }

    void placeHasACountryNameOnlyWhenClear()
    {
        const QList<DxccEntity> countries{country("Japan", 36.4, 138.4),
                                          country("Belgium", 50.7, 4.9),
                                          country("Netherlands", 52.3, 5.5)};
        QCOMPARE(PathForecastPlaces::name({35.7, 139.7}, countries), QStringLiteral("Japan"));
        QCOMPARE(PathForecastPlaces::name({51.5, 5.2}, countries), QStringLiteral("JO21"));
        QCOMPARE(PathForecastPlaces::name({30.0, -160.0}, countries), QStringLiteral("BM00"));
    }

    void onlyTheExpectedWeightsAreAccepted()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("weights.bin"));
        QCOMPARE(PathForecastWeights::load(path).status, PathForecastWeights::Status::Missing);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("not the forecast");
        file.close();
        const PathForecastWeights loaded = PathForecastWeights::load(path);
        QCOMPARE(loaded.status, PathForecastWeights::Status::Rejected);
        QVERIFY(!loaded.model);
    }

    void settingsShareOneObject()
    {
        QVERIFY(!PathForecastSettings::layerShown());
        PathForecastSettings::setCollectReports(true);
        PathForecastSettings::setBandMeters(40);
        PathForecastSettings::setDestination(PathForecastPosition{35.7, 139.7});
        QVERIFY(PathForecastSettings::collectReports());
        QVERIFY(!PathForecastSettings::layerShown());
        QCOMPARE(PathForecastSettings::bandMeters(), 40);
        QCOMPARE(PathForecastSettings::destination(), (PathForecastPosition{35.7, 139.7}));
        QVERIFY(!PathForecastSettings::powerDbm());
        PathForecastSettings::setPowerDbm(0);
        QCOMPARE(PathForecastSettings::powerDbm(), std::optional(0));
        PathForecastSettings::setPowerDbm(std::nullopt);
        QVERIFY(!PathForecastSettings::powerDbm());
        PathForecastSettings::setDestination(std::nullopt);
        QVERIFY(!PathForecastSettings::destination());
        QVERIFY(PathForecastSettings::collectReports());
    }

    // The grid runs north to south from 180 W; the picture is Web Mercator.
    void heatIsWhereItsCellIs()
    {
        constexpr int kColumns = 90;
        constexpr int kRows = 36;
        constexpr int kSize = 512;
        QVector<float> chances(kColumns * kRows, 0.0f);
        const auto fill = [&](double lat, double lon) {
            const int row = static_cast<int>((90.0 - lat) / 5.0);
            const int column = static_cast<int>((lon + 180.0) / 4.0);
            for (int r = row - 2; r <= row + 2; ++r) {
                for (int c = column - 2; c <= column + 2; ++c) {
                    chances[r * kColumns + c] = 0.6f;
                }
            }
        };
        fill(36.0, 138.0);
        fill(-30.0, -60.0);
        const QVector<PathForecastHeat::Stop> stops{{0.0, Qt::black}, {1.0, Qt::white}};
        const QImage image = PathForecastHeat::render(chances, kColumns, kRows, {-30.0, -60.0},
                                                      stops, nullptr, kSize);
        const auto at = [&](double lat, double lon) {
            const double y = std::log(std::tan(std::numbers::pi / 4.0
                                               + lat * std::numbers::pi / 360.0));
            return image.pixelColor(static_cast<int>((lon + 180.0) / 360.0 * kSize),
                                    static_cast<int>((0.5 - y / (2.0 * std::numbers::pi)) * kSize));
        };
        QVERIFY(at(36.0, 138.0).lightnessF() > 0.9);
        QVERIFY(at(-36.0, 138.0).lightnessF() < 0.1);
        QVERIFY(at(36.0, -138.0).lightnessF() < 0.1);
        QCOMPARE(at(-30.0, -60.0).alpha(), 0);  // too close to the station
        QCOMPARE(at(0.0, 0.0).alpha(), 255);

        const std::atomic_bool canceled{true};
        QVERIFY(PathForecastHeat::render(chances, kColumns, kRows, {}, stops, &canceled).isNull());
    }

    void tableIsUsableWithoutAMouseOrColors()
    {
        PathForecastTableView view;
        PathForecastTable table = flat(0.0f);
        table.chance[kRow20m][10] = 0.4f;
        view.setTable(table);
        view.resize(700, 300);
        view.show();
        QSignalSpy chosen(&view, &PathForecastTableView::cellChosen);
        view.showCell(kRow20m, 9);
        QVERIFY(chosen.isEmpty());
        QTest::keyClick(&view, Qt::Key_Right);
        QCOMPARE(chosen.takeLast(), (QVariantList{kRow20m, 10}));
        QCOMPARE(view.currentIndex().data(Qt::AccessibleTextRole).toString(),
                 QStringLiteral("20 m, 22:00 UTC, 40%"));
        QTest::keyClick(&view, Qt::Key_Down);
        QCOMPARE(chosen.takeLast(), (QVariantList{kRow20m + 1, 10}));
        QCOMPARE(view.currentIndex().data(Qt::AccessibleTextRole).toString(),
                 QStringLiteral("17 m, 22:00 UTC, under 1%"));
        // New numbers must not move the operator's cell.
        view.setTable(flat(0.1f));
        QCOMPARE(view.currentIndex().column(), 10);
        QVERIFY(chosen.isEmpty());
    }
};

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    TestSettingsProfile profile(QStringLiteral("path-forecast-view-test"));
    QApplication app(argc, argv);
    AppSettings::instance().load();
    PathForecastViewTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "path_forecast_view_test.moc"
