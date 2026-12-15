#pragma once

#include <QObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>
#include <QString>
#include <QUrl>
#include <array>
#include <functional>

namespace AetherSDR {

struct PropForecast {
    double kIndex{-1.0};  // Planetary K-index 0-9; -1 = not yet fetched
    int aIndex{-1};       // Planetary A-index; -1 = not yet fetched
    int sfi{-1};          // Solar Flux Index (SFU); -1 = not yet fetched
};

// Detailed propagation forecast for the dashboard dialog.
struct PropForecastDetail {
    // 3-day Kp forecast: [day][period], 8 periods per day (00-03UT .. 21-00UT)
    double kpForecast[3][8]{};
    double maxKp[3]{};                // max Kp per day
    QString dayLabels[3];             // e.g. "Apr 14", "Apr 15", "Apr 16"

    // Radio blackout probabilities (%)
    int blackoutR1R2[3]{};            // R1-R2 Minor-Moderate
    int blackoutR3[3]{};              // R3+ Major

    // Solar radiation probabilities (%)
    int radiationS1[3]{};             // S1+

    // Daily solar indices (latest day)
    int sunspotNumber{-1};
    int solarFlux10cm{-1};            // 10.7cm radio flux

    // Rationale text
    QString geomagRationale;
    QString blackoutRationale;

    // Band conditions from N0NBH (day/night × 4 band groups)
    // Indices: 0=80m-40m, 1=30m-20m, 2=17m-15m, 3=12m-10m
    QString bandDay[4];       // "Good", "Fair", "Poor"
    QString bandNight[4];
    QString geomagField;      // "QUIET", "UNSETTLED", "ACTIVE", "STORM"
    QString signalNoise;      // "S0-S1", "S2-S3", etc.
    double solarWind{-1.0};   // km/s
    QString xrayClass;        // "B4.9", "C1.2", "M2.3", etc.

    // VHF conditions
    QString vhfAurora;        // "Band Closed", "Band Open"
    QString esNorthAmerica;
    QString esEurope;

    // Lunar phase from NASA Dial-A-Moon
    QString lunarPhaseName;   // "Waning Crescent", "Full Moon", etc.
    int lunarIllumination{-1}; // % illuminated

    bool valid{false};
};

// Fetches HF propagation conditions.
// Primary: NOAA wwv.txt (current K/A/SFI) once per hour.
// Detail, on demand: NOAA's 3-day forecast, daily indices and GOES X-ray on
// every call; HamQSL band conditions at most once per hour (HamQSL's limit).
// Each source keeps its last good values until it parses again.
//
// Hardening:
//   - Guards against overlapping in-flight requests.
class PropForecastClient : public QObject {
    Q_OBJECT

public:
    using Clock = std::function<qint64()>;

    struct Endpoints {
        QUrl wwv;
        QUrl forecast;
        QUrl indices;
        QUrl band;
        QUrl xray;
    };

    static constexpr int kHamQslIntervalMs = 60 * 60 * 1000;
    // Detail refresh cadence for a window that stays open: two ticks clear the
    // HamQSL limit even when the second tick runs with less latency.
    static constexpr int kDetailRefreshMs = kHamQslIntervalMs / 2 + 1000;

    explicit PropForecastClient(QObject* parent = nullptr);

    void setEnabled(bool on);
    bool isEnabled() const { return m_enabled; }

    PropForecast lastForecast() const { return m_last; }
    PropForecastDetail lastDetail() const { return m_detail; }

    // Fetch the detailed forecast for the dashboard and AetherMap.
    // Emits detailUpdated() when every request of the batch has finished.
    void fetchDetail();

    // prop_forecast_client_test seams.
    void setEndpointsForTest(const Endpoints& endpoints) { m_endpoints = endpoints; }
    void setClocksForTest(Clock monotonicMs, Clock wallMs)
    {
        m_monotonicClock = std::move(monotonicMs);
        m_wallClock = std::move(wallMs);
    }
    // Feeds a HamQSL reply outcome straight to its handler, for the network
    // errors a file:// fixture cannot produce.
    void bandReplyForTest(QNetworkReply::NetworkError error, const QByteArray& body)
    {
        onBandReply(error, body);
    }

signals:
    void forecastUpdated(const PropForecast& forecast);
    void detailUpdated(const PropForecastDetail& detail);
    void fetchError(const QString& error);

private slots:
    void onTimer();

private:
    void fetch();
    bool hamQslDue(qint64 monotonicMs, qint64 wallMs) const;
    void onBandReply(QNetworkReply::NetworkError error, const QByteArray& body);
    void parseForecast(const QString& text);
    void parseDailyIndices(const QString& text);
    bool parseBandConditions(const QString& xml);
    void parseXrayFlux(const QByteArray& json);

    QNetworkAccessManager m_nam;
    QTimer               m_timer;
    PropForecast         m_last;
    PropForecastDetail   m_detail;
    bool                 m_enabled{false};
    bool                 m_fetchInFlight{false};
    int                  m_detailPending{0};  // count of outstanding detail fetches
    PropForecastDetail   m_pending;           // batch being built; published whole when it completes
    QString              m_goesXrayClass;     // last good GOES class; it wins over HamQSL's
    QString              m_hamQslXrayClass;   // last good HamQSL class
    Endpoints            m_endpoints{
        QUrl(QStringLiteral("https://services.swpc.noaa.gov/text/wwv.txt")),
        QUrl(QStringLiteral("https://services.swpc.noaa.gov/text/3-day-forecast.txt")),
        QUrl(QStringLiteral("https://services.swpc.noaa.gov/text/daily-solar-indices.txt")),
        QUrl(QStringLiteral("https://www.hamqsl.com/solarxml.php")),
        QUrl(QStringLiteral("https://services.swpc.noaa.gov/json/goes/primary/xrays-6-hour.json")),
    };
    Clock                m_monotonicClock;
    Clock                m_wallClock;
    // -1: never requested, or the last request never reached HamQSL.
    qint64               m_bandRequestMonotonicMs{-1};
    qint64               m_bandRequestWallMs{-1};

    static constexpr int kIntervalMs  = 60 * 60 * 1000;  // 1 hour
};

} // namespace AetherSDR
