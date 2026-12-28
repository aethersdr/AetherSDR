#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/TciProtocol.h"
#include "models/RadioModel.h"
#include "models/SpotModel.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QMap>
#include <QString>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) {
        ++g_failed;
    }
}

SpotData addTciSpot(TciProtocol& tci, const SpotModel& spots, const QString& callsign)
{
    const QString reply = tci.handleCommand(
        QStringLiteral("spot:%1,cw,14025000,16711680,test").arg(callsign));
    check(reply.isEmpty(), "a TCI spot is accepted without a reply");
    QCoreApplication::processEvents();
    for (const SpotData& spot : spots.spots()) {
        if (spot.callsign == callsign) {
            return spot;
        }
    }
    check(false, "the TCI spot reaches the model");
    return {};
}

}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("tci-spot-lifetime"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings& settings = AppSettings::instance();
    settings.load();

    RadioModel radio;
    TciProtocol tci(&radio);
    SpotModel& spots = radio.spotModel();

    settings.setValue("DxClusterSpotLifetimeSec", "10");
    const SpotData brief = addTciSpot(tci, spots, QStringLiteral("TEST1"));
    check(brief.lifetimeSeconds == 10, "a TCI spot takes the Spot Lifetime setting");

    QMap<QString, QString> cluster;
    cluster["callsign"] = QStringLiteral("TEST2");
    cluster["rx_freq"] = QStringLiteral("14.030000");
    cluster["source"] = QStringLiteral("DXCluster");
    cluster["lifetime_seconds"] = QStringLiteral("10");
    spots.applySpotStatus(42, cluster);

    spots.removeExpiredTciSpots(brief.addedMs + 9999);
    check(spots.spots().contains(brief.index), "a TCI spot stays until its lifetime ends");
    spots.removeExpiredTciSpots(brief.addedMs + 10000);
    check(!spots.spots().contains(brief.index), "a TCI spot is removed when its lifetime ends");
    spots.removeExpiredTciSpots(brief.addedMs + 86400000);
    check(spots.spots().contains(42), "the TCI expiry leaves other spot sources alone");

    settings.setValue("DxClusterSpotLifetimeSec", "0");
    settings.setValue("DxClusterSpotLifetime", "15");
    const SpotData legacy = addTciSpot(tci, spots, QStringLiteral("TEST3"));
    check(legacy.lifetimeSeconds == 900, "a TCI spot falls back to the older minutes setting");

    settings.setValue("DxClusterSpotLifetime", "0");
    const SpotData endless = addTciSpot(tci, spots, QStringLiteral("TEST4"));
    check(endless.lifetimeSeconds == 0, "a zero lifetime reaches the model as zero");
    spots.removeExpiredTciSpots(endless.addedMs + Q_INT64_C(864000000));
    check(spots.spots().contains(endless.index), "a zero lifetime never expires");

    QFile wiring(QStringLiteral(AETHER_SOURCE_DIR "/src/gui/MainWindow_Spots.cpp"));
    check(wiring.open(QIODevice::ReadOnly), "the MainWindow spot wiring can be read");
    check(wiring.readAll().contains("spotModel().removeExpiredTciSpots("),
          "MainWindow, which no test can construct, runs the TCI expiry");

    return g_failed == 0 ? 0 : 1;
}
