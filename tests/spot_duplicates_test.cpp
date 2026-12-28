#include "models/SpotModel.h"

#include <QCoreApplication>
#include <QHash>
#include <QList>

#include <algorithm>
#include <cstdio>

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool condition, const char* message)
{
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
    if (!condition) {
        ++failures;
    }
}

void addSpot(SpotModel& model, int index, const char* call, const char* freqMhz,
             const char* source, qint64 timestamp)
{
    QMap<QString, QString> kvs{{"callsign", call}, {"rx_freq", freqMhz}, {"source", source}};
    if (timestamp > 0) {
        kvs.insert("timestamp", QString::number(timestamp));
    }
    model.applySpotStatus(index, kvs);
}

QList<int> shown(const SpotModel& model)
{
    const QHash<int, int> duplicates = model.duplicateSpots();
    QList<int> indexes;
    for (int index : model.spots().keys()) {
        if (!duplicates.contains(index)) {
            indexes.append(index);
        }
    }
    return indexes;
}

void testRepeatsCollapseToNewest()
{
    SpotModel model;
    addSpot(model, 10, "K1ABC", "14.015000", "", 1000);
    addSpot(model, 11, "K1ABC", "14.015030", "", 1200);
    addSpot(model, 12, "K1ABC", "14.015100", "", 1100);
    check(shown(model) == QList<int>{11}, "three radio spots of one station show once, newest first");
    check(model.spots().size() == 3, "the model keeps every spot");

    QList<int> covered = model.duplicateSpots().keys(11);
    std::sort(covered.begin(), covered.end());
    check(covered == QList<int>{10, 12}, "the shown spot knows which spots it covers");

    addSpot(model, 10, "K1ABC", "14.015000", "", 1300);
    check(shown(model) == QList<int>{10}, "a refreshed spot becomes the newest");

    model.removeSpot(10);
    model.removeSpot(11);
    check(shown(model) == QList<int>{12}, "a covered spot shows once the newer ones expire");
}

void testSourcesCollapseTogether()
{
    SpotModel model;
    addSpot(model, 5, "K1ABC", "14.015000", "DXCluster", 1000);
    addSpot(model, -2000000, "k1abc", "14.015100", "RBN", 1100);
    addSpot(model, 10000, "K1ABC", "14.015050", "TCI", 0);
    check(shown(model) == QList<int>{10000}, "cluster, RBN and TCI spots of one station show once");
}

void testDistinctSpotsStay()
{
    SpotModel model;
    addSpot(model, 1, "K1ABC", "14.015000", "RBN", 1000);
    addSpot(model, 2, "K1ABC", "14.016000", "RBN", 1001);
    addSpot(model, 3, "K1ABC", "7.015000", "RBN", 1002);
    addSpot(model, 4, "K1ABD", "14.015000", "RBN", 1003);
    addSpot(model, 5, "K1ABC/P", "14.015000", "RBN", 1004);
    check(shown(model) == QList<int>({1, 2, 3, 4, 5}),
          "other callsigns and the same callsign 1 kHz away all stay");
}

void testMemoriesAndManualSpotsStay()
{
    SpotModel model;
    addSpot(model, -1000000, "K1ABC", "14.015000", "Memory", 0);
    addSpot(model, -1000001, "K1ABC", "14.015000", "Memory", 0);
    addSpot(model, 1, "K1ABC", "14.015000", "RBN", 1000);
    check(shown(model) == QList<int>({-1000001, -1000000, 1}),
          "a memory neither hides nor is hidden");

    addSpot(model, 2, "K1ABC", "14.015030", "Manual", 900);
    addSpot(model, 3, "K1ABC", "14.015040", "Manual", 910);
    check(shown(model) == QList<int>({-1000001, -1000000, 2, 3}),
          "manual spots stay and cover a newer feed spot");
}

void testContestLoggerSpotStays()
{
    SpotModel model;
    addSpot(model, -2000000, "K1ABC", "14.015000", "N1MM-RUN1", 100);
    addSpot(model, 1, "K1ABC", "14.015100", "DXCluster", 1000);
    check(shown(model) == QList<int>{-2000000}, "a contest logger spot keeps its status color");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testRepeatsCollapseToNewest();
    testSourcesCollapseTogether();
    testDistinctSpotsStay();
    testMemoriesAndManualSpotsStay();
    testContestLoggerSpotStays();
    return failures == 0 ? 0 : 1;
}
