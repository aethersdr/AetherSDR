#include "TestSettingsProfile.h"
#include "gui/map/MapHoverPathSelection.h"
#include "gui/map/MapMarkerBatchItem.h"
#include "gui/map/MapPathBatchItem.h"
#include "gui/map/MapTerminatorItem.h"

#include <QGeoView/QGVCamera.h>
#include <QGeoView/QGVMap.h>
#include <QGeoView/QGVProjection.h>

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QEvent>
#include <QFutureWatcher>
#include <QLayout>
#include <QTimeZone>
#include <QtTest>

#include <atomic>
#include <memory>

namespace AetherSDR {
class MapBatchItemTestAccess
{
public:
    static qint64 key(const MapMarkerBatchItem& item) { return item.m_cache.cacheKey(); }
    static qint64 key(const MapPathBatchItem& item) { return item.m_cache.cacheKey(); }
    static qint64 key(const MapTerminatorItem& item) { return item.m_image.cacheKey(); }
    static double scale(const MapMarkerBatchItem& item) { return item.m_cacheScale; }
    static double scale(const MapPathBatchItem& item) { return item.m_cacheScale; }
    static qsizetype pathCount(const MapPathBatchItem& item) { return item.m_paths.size(); }
    static bool overviewPending(const MapMarkerBatchItem& item) { return item.m_overviewRefreshTimer.isActive(); }
    static bool overviewPending(const MapPathBatchItem& item) { return item.m_overviewRefreshTimer.isActive(); }
    static std::shared_ptr<std::atomic_bool> cancellation(const MapMarkerBatchItem& item) { return item.m_cacheCancelled; }
    static std::shared_ptr<std::atomic_bool> cancellation(const MapPathBatchItem& item) { return item.m_projectionCancelled; }
    static std::shared_ptr<std::atomic_bool> cancellation(const MapTerminatorItem& item) { return item.m_renderCancelled; }
    static std::shared_ptr<std::atomic_bool> pathDetailCancellation(const MapPathBatchItem& item)
    {
        return item.m_cacheCancelled;
    }
    static void rebuildPathDetail(MapPathBatchItem& item) { item.rebuildCache(); }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {
using Access = MapBatchItemTestAccess;

void deliver(QFutureWatcherBase& watcher)
{
    // Only deliver completion to this watcher. A GUI event-loop tick can also
    // fire camera and overview timers, which would replace the work under test.
    watcher.waitForFinished();
    QCoreApplication::sendPostedEvents(&watcher, QEvent::FutureCallOut);
    QCoreApplication::sendPostedEvents(&watcher, QEvent::DeferredDelete);
}

QList<QFutureWatcherBase*> jobs(QObject& owner)
{
    return owner.findChildren<QFutureWatcherBase*>(Qt::FindDirectChildrenOnly);
}

void finishRenders(QObject& owner)
{
    // Projection completion can start one detail and one overview render.
    for (int stage = 0; stage < 2; ++stage) {
        for (QFutureWatcherBase* watcher : jobs(owner)) {
            deliver(*watcher);
        }
    }
}

MapView::Marker marker(double latitude, double longitude)
{
    MapView::Marker result;
    result.lat = latitude;
    result.lon = longitude;
    result.color = Qt::red;
    result.pathEnabled = true;
    return result;
}
} // namespace

class MapLiveUpdateTest : public QObject
{
    Q_OBJECT

private slots:
    void lateResultsKeepLastFrameUntilLatestIsReady();
    void hoverShowsRequestedPaths();
};

void MapLiveUpdateTest::lateResultsKeepLastFrameUntilLatestIsReady()
{
    QGVMap map;
    map.resize(480, 320);
    map.layout()->activate();
    map.cameraTo(QGVCameraActions(&map).scaleTo(map.getProjection()->boundaryProjRect()), false);

    QVector<MapView::Marker> spots{marker(51.5, -0.1), marker(-33.9, 151.2)};
    auto markerItem = std::make_unique<MapMarkerBatchItem>(spots, Qt::white, Qt::black);
    auto pathItem = std::make_unique<MapPathBatchItem>(spots, true, 35.0, -78.0);
    auto terminatorItem = std::make_unique<MapTerminatorItem>();
    MapMarkerBatchItem& markers = *markerItem;
    MapPathBatchItem& paths = *pathItem;
    MapTerminatorItem& terminator = *terminatorItem;
    const QDateTime start(QDate(2026, 1, 1), QTime(0, 0), QTimeZone::utc());
    terminator.setDateTime(start);
    map.addItem(markerItem.release());
    map.addItem(pathItem.release());
    map.addItem(terminatorItem.release());
    finishRenders(markers);
    finishRenders(paths);
    finishRenders(terminator);
    QVERIFY(jobs(markers).isEmpty() && jobs(paths).isEmpty() && jobs(terminator).isEmpty());

    const qint64 markerFrame = Access::key(markers);
    const qint64 pathFrame = Access::key(paths);
    const qint64 nightFrame = Access::key(terminator);
    QVERIFY(markerFrame != 0 && pathFrame != 0 && nightFrame != 0);
    const double markerScale = Access::scale(markers);
    const double pathScale = Access::scale(paths);
    QVERIFY(markerScale > 0 && pathScale > 0);
    QCOMPARE(Access::pathCount(paths), qsizetype{2});
    const int itemCount = map.countItems();

    spots.append(marker(40.7, -74.0));
    markers.setMarkers(spots);
    paths.setMarkers(spots, true, 35.0, -78.0);
    terminator.setDateTime(start.addSecs(3600));
    QCOMPARE(jobs(markers).size(), qsizetype{1});
    QCOMPARE(jobs(paths).size(), qsizetype{1});
    QCOMPARE(jobs(terminator).size(), qsizetype{1});
    QFutureWatcherBase* oldMarkerJob = jobs(markers).first();
    QFutureWatcherBase* oldPathJob = jobs(paths).first();
    QFutureWatcherBase* oldNightJob = jobs(terminator).first();
    const auto markerCancelled = Access::cancellation(markers);
    const auto pathCancelled = Access::cancellation(paths);
    const auto nightCancelled = Access::cancellation(terminator);
    QVERIFY(markerCancelled && pathCancelled && nightCancelled);
    oldMarkerJob->waitForFinished();
    oldPathJob->waitForFinished();
    oldNightJob->waitForFinished();

    spots.append(marker(35.7, 139.7));
    markers.setMarkers(spots);
    paths.setMarkers(spots, true, 35.0, -78.0);
    terminator.setDateTime(start.addSecs(7200));
    QVERIFY(markerCancelled->load() && pathCancelled->load() && nightCancelled->load());
    deliver(*oldMarkerJob);
    deliver(*oldPathJob);
    deliver(*oldNightJob);
    QCOMPARE(Access::key(markers), markerFrame);
    QCOMPARE(Access::key(paths), pathFrame);
    QCOMPARE(Access::key(terminator), nightFrame);
    QCOMPARE(Access::pathCount(paths), qsizetype{2});

    finishRenders(markers);
    finishRenders(paths);
    finishRenders(terminator);
    QVERIFY(jobs(markers).isEmpty() && jobs(paths).isEmpty() && jobs(terminator).isEmpty());
    QVERIFY(Access::key(markers) != 0 && Access::key(markers) != markerFrame);
    QVERIFY(Access::key(paths) != 0 && Access::key(paths) != pathFrame);
    QVERIFY(Access::key(terminator) != 0 && Access::key(terminator) != nightFrame);
    QCOMPARE(Access::scale(markers), markerScale);
    QCOMPARE(Access::scale(paths), pathScale);
    QCOMPARE(Access::pathCount(paths), spots.size());
    QCOMPARE(map.countItems(), itemCount);
    QVERIFY(Access::overviewPending(markers) && Access::overviewPending(paths));

    const qint64 latestPathFrame = Access::key(paths);
    Access::rebuildPathDetail(paths);
    QCOMPARE(jobs(paths).size(), qsizetype{1});
    QFutureWatcherBase* oldPathDetail = jobs(paths).first();
    const auto detailCancelled = Access::pathDetailCancellation(paths);
    QVERIFY(detailCancelled);
    oldPathDetail->waitForFinished();
    Access::rebuildPathDetail(paths);
    QVERIFY(detailCancelled->load());
    deliver(*oldPathDetail);
    QCOMPARE(Access::key(paths), latestPathFrame);
    finishRenders(paths);
    QVERIFY(jobs(paths).isEmpty());
    QVERIFY(Access::key(paths) != 0 && Access::key(paths) != latestPathFrame);
}

void MapLiveUpdateTest::hoverShowsRequestedPaths()
{
    QVector<MapView::Marker> spots{marker(51.5, -0.1), marker(40.7, -74.0), marker(-33.9, 151.2)};
    spots[0].pathGroup = QStringLiteral("VE2AO");
    spots[1].pathGroup = spots[0].pathGroup;
    spots[2].pathGroup = QStringLiteral("OTHER");
    MapView::Marker station;
    station.pathEnabled = false;
    station.pathGroup = spots[0].pathGroup;
    station.hoverShowsPathGroup = true;
    spots.append(station);
    MapView::Marker withoutPath;
    withoutPath.pathEnabled = false;
    spots.append(withoutPath);

    const auto group = MapHoverPathSelection::pathsForMarker(spots, 3);
    QCOMPARE(group.size(), qsizetype{2});
    QCOMPARE(group[0].lon, spots[0].lon);
    QCOMPARE(group[1].lon, spots[1].lon);
    const auto receiver = MapHoverPathSelection::pathsForMarker(spots, 0);
    QCOMPARE(receiver.size(), qsizetype{1});
    QCOMPARE(receiver.first().lon, spots.first().lon);
    QVERIFY(MapHoverPathSelection::pathsForMarker(spots, 4).isEmpty());
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("map-live-update"));
    if (!profile.isValid()) { return 1; }
    QApplication app(argc, argv);
    MapLiveUpdateTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "map_live_update_test.moc"
