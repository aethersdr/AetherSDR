#include "PropForecastClient.h"
#include "AppSettings.h"

#include <QDateTime>
#include <QLoggingCategory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <chrono>
#include <cmath>

Q_LOGGING_CATEGORY(lcPropForecast, "aether.propforecast")

namespace AetherSDR {

namespace {
// Stall timeout for every request this client issues (#4688 §6). Without one a
// half-open connection to any of the four space-weather hosts leaves its reply
// pending forever — the fetch neither completes nor errors.
constexpr int kTransferTimeoutMs = 15000;

QNetworkRequest makeRequest(const QUrl& url)
{
    QNetworkRequest req{url};
    req.setHeader(QNetworkRequest::UserAgentHeader, "AetherSDR");
    return req;
}

// Errors raised before any request could reach the server. Anything else
// (a timeout, a refused TLS handshake, an HTTP error status) may have been
// seen by HamQSL and counts against its hourly limit.
bool neverReachedServer(QNetworkReply::NetworkError error)
{
    switch (error) {
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::ProxyNotFoundError:
    case QNetworkReply::ProxyConnectionRefusedError:
    case QNetworkReply::ProxyAuthenticationRequiredError:
        return true;
    default:
        return false;
    }
}
} // namespace

PropForecastClient::PropForecastClient(QObject* parent)
    : QObject(parent)
{
    // Set on the manager rather than per request. A timeout that must be
    // remembered at every call site is one a later call site forgets — which is
    // how all five requests here ended up without one — and manager-level
    // covers any request added later for free. It is a stall timeout: the clock
    // resets on every byte received, so it bounds a dead connection without
    // capping a slow one.
    m_nam.setTransferTimeout(kTransferTimeoutMs);
    m_timer.setSingleShot(false);
    m_timer.setInterval(kIntervalMs);
    connect(&m_timer, &QTimer::timeout, this, &PropForecastClient::onTimer);
}

// ── Enable / disable ─────────────────────────────────────────────────────────

void PropForecastClient::setEnabled(bool on)
{
    if (m_enabled == on) { return; }
    m_enabled = on;

    if (on) {
        fetch();
        m_timer.start();
    } else {
        m_timer.stop();
    }
}

// ── Timer callback ───────────────────────────────────────────────────────────

void PropForecastClient::onTimer()
{
    fetch();
}

// ── Current conditions fetch (wwv.txt) ───────────────────────────────────────

void PropForecastClient::fetch()
{
    if (m_fetchInFlight) {
        qCDebug(lcPropForecast) << "fetch already in flight — skipping";
        return;
    }
    m_fetchInFlight = true;

    auto* reply = m_nam.get(makeRequest(m_endpoints.wwv));

    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        m_fetchInFlight = false;

        if (reply->error() != QNetworkReply::NoError) {
            qCWarning(lcPropForecast) << "fetch failed:" << reply->errorString();
            emit fetchError(reply->errorString());
            return;
        }

        QString text = QString::fromUtf8(reply->readAll());
        PropForecast fc;

        // K-index: fractional value from WWV (#1232, #1255, #1401)
        static const QRegularExpression reK(
            QStringLiteral("K-index.*\\bwas\\s+(\\d+\\.?\\d*)"));
        auto mK = reK.match(text);
        if (mK.hasMatch())
            fc.kIndex = mK.captured(1).toDouble();

        // A-index
        static const QRegularExpression reA(
            QStringLiteral("A-index\\s+(\\d+)"));
        auto mA = reA.match(text);
        if (mA.hasMatch())
            fc.aIndex = mA.captured(1).toInt();

        // Solar flux
        static const QRegularExpression reSFI(
            QStringLiteral("Solar flux\\s+(\\d+)"));
        auto mSFI = reSFI.match(text);
        if (mSFI.hasMatch())
            fc.sfi = mSFI.captured(1).toInt();

        if (fc.kIndex >= 0 && fc.aIndex >= 0 && fc.sfi > 0) {
            m_last = fc;
            emit forecastUpdated(m_last);
            qCDebug(lcPropForecast) << "updated — K" << fc.kIndex << "A" << fc.aIndex
                                    << "SFI" << fc.sfi;
        } else {
            qCWarning(lcPropForecast) << "failed to parse WWV bulletin — kIndex:" << fc.kIndex
                                      << "aIndex:" << fc.aIndex << "sfi:" << fc.sfi;
        }
    });
}

// ── Detail fetch (NOAA forecast, indices and X-ray; HamQSL hourly) ──────────

bool PropForecastClient::hamQslDue(qint64 monotonicMs, qint64 wallMs) const
{
    if (m_bandRequestMonotonicMs < 0) { return true; }
    // The monotonic clock stops while the computer sleeps, and the wall clock
    // can be stepped. The hour has passed when either clock says so: sleep
    // counts, a backward step cannot bring a request forward, and only a
    // forward step larger than the time left can.
    return monotonicMs - m_bandRequestMonotonicMs >= kHamQslIntervalMs
        || wallMs - m_bandRequestWallMs >= kHamQslIntervalMs;
}

void PropForecastClient::fetchDetail()
{
    if (m_detailPending > 0) { return; }

    const qint64 monotonicNow = m_monotonicClock
        ? m_monotonicClock()
        : std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now().time_since_epoch()).count();
    const qint64 wallNow = m_wallClock ? m_wallClock() : QDateTime::currentMSecsSinceEpoch();
    const bool requestBands = hamQslDue(monotonicNow, wallNow);

    // The batch starts from the last one: each source that parses replaces its
    // own fields, and one that fails keeps its last good values.
    m_pending = m_detail;
    m_detailPending = requestBands ? 4 : 3;

    // The batch is published whole, so lastDetail() never shows a half-built one.
    auto checkDone = [this]() {
        if (--m_detailPending != 0) { return; }
        // GOES is the X-ray card's source; HamQSL's class fills in without it.
        m_pending.xrayClass = m_goesXrayClass.isEmpty() ? m_hamQslXrayClass : m_goesXrayClass;
        m_detail = m_pending;
        emit detailUpdated(m_detail);
    };

    // Fetch 3-day forecast
    auto* r1 = m_nam.get(makeRequest(m_endpoints.forecast));
    connect(r1, &QNetworkReply::finished, this, [this, r1, checkDone] {
        r1->deleteLater();
        if (r1->error() == QNetworkReply::NoError)
            parseForecast(QString::fromUtf8(r1->readAll()));
        checkDone();
    });

    // Fetch daily solar indices
    auto* r2 = m_nam.get(makeRequest(m_endpoints.indices));
    connect(r2, &QNetworkReply::finished, this, [this, r2, checkDone] {
        r2->deleteLater();
        if (r2->error() == QNetworkReply::NoError)
            parseDailyIndices(QString::fromUtf8(r2->readAll()));
        checkDone();
    });

    // HamQSL asks clients to request its XML feed at most once per hour; its
    // last good fields carry through the dashboard's other refreshes.
    if (requestBands) {
        m_bandRequestMonotonicMs = monotonicNow;
        m_bandRequestWallMs = wallNow;
        auto* reply = m_nam.get(makeRequest(m_endpoints.band));
        connect(reply, &QNetworkReply::finished, this, [this, reply, checkDone] {
            reply->deleteLater();
            onBandReply(reply->error(), reply->readAll());
            checkDone();
        });
    }

    // Fetch X-ray flux
    auto* r4 = m_nam.get(makeRequest(m_endpoints.xray));
    connect(r4, &QNetworkReply::finished, this, [this, r4, checkDone] {
        r4->deleteLater();
        if (r4->error() == QNetworkReply::NoError)
            parseXrayFlux(r4->readAll());
        checkDone();
    });
}

void PropForecastClient::onBandReply(QNetworkReply::NetworkError error, const QByteArray& body)
{
    if (error == QNetworkReply::NoError) {
        if (!parseBandConditions(QString::fromUtf8(body))) {
            qCWarning(lcPropForecast) << "HamQSL reply has no band conditions; keeping the last feed";
        }
    } else if (neverReachedServer(error)) {
        // HamQSL never saw this request, so it does not count against the hour.
        m_bandRequestMonotonicMs = -1;
        m_bandRequestWallMs = -1;
    }
}

void PropForecastClient::parseForecast(const QString& text)
{
    // Parse 3-day Kp forecast table from 3-day-forecast.txt
    // Format:
    //              Apr 14       Apr 15       Apr 16
    // 00-03UT       2.00         2.67         1.67
    // ...
    // Parsed whole and accepted only with a Kp table, so a bad reply keeps the
    // last good forecast and a good one leaves nothing of the previous one.
    PropForecastDetail parsed;

    // Extract day labels from the header line
    static const QRegularExpression reDayHeader(
        QStringLiteral("^\\s+(\\w+\\s+\\d+)\\s+(\\w+\\s+\\d+)\\s+(\\w+\\s+\\d+)"),
        QRegularExpression::MultilineOption);
    auto mDays = reDayHeader.match(text);
    if (mDays.hasMatch()) {
        parsed.dayLabels[0] = mDays.captured(1).trimmed();
        parsed.dayLabels[1] = mDays.captured(2).trimmed();
        parsed.dayLabels[2] = mDays.captured(3).trimmed();
    }

    // Parse Kp rows: "HH-HHUT  val  val  val"
    static const QRegularExpression reKpRow(
        QStringLiteral("^(\\d{2}-\\d{2}UT)\\s+(\\d+\\.\\d+)\\s+(\\d+\\.\\d+)\\s+(\\d+\\.\\d+)"),
        QRegularExpression::MultilineOption);
    auto it = reKpRow.globalMatch(text);
    int row = 0;
    while (it.hasNext() && row < 8) {
        auto m = it.next();
        parsed.kpForecast[0][row] = m.captured(2).toDouble();
        parsed.kpForecast[1][row] = m.captured(3).toDouble();
        parsed.kpForecast[2][row] = m.captured(4).toDouble();
        ++row;
    }

    // Compute max Kp per day
    for (int d = 0; d < 3; ++d) {
        double mx = 0;
        for (int p = 0; p < 8; ++p)
            mx = std::max(mx, parsed.kpForecast[d][p]);
        parsed.maxKp[d] = mx;
    }

    // Parse radio blackout forecast
    // R1-R2           10%           10%           10%
    // R3 or greater    1%            1%            1%
    static const QRegularExpression reR1R2(
        QStringLiteral("R1-R2\\s+(\\d+)%\\s+(\\d+)%\\s+(\\d+)%"),
        QRegularExpression::MultilineOption);
    auto mR1 = reR1R2.match(text);
    if (mR1.hasMatch()) {
        parsed.blackoutR1R2[0] = mR1.captured(1).toInt();
        parsed.blackoutR1R2[1] = mR1.captured(2).toInt();
        parsed.blackoutR1R2[2] = mR1.captured(3).toInt();
    }

    static const QRegularExpression reR3(
        QStringLiteral("R3 or greater\\s+(\\d+)%\\s+(\\d+)%\\s+(\\d+)%"),
        QRegularExpression::MultilineOption);
    auto mR3 = reR3.match(text);
    if (mR3.hasMatch()) {
        parsed.blackoutR3[0] = mR3.captured(1).toInt();
        parsed.blackoutR3[1] = mR3.captured(2).toInt();
        parsed.blackoutR3[2] = mR3.captured(3).toInt();
    }

    // Parse solar radiation forecast
    // S1 or greater    1%      1%      1%
    static const QRegularExpression reS1(
        QStringLiteral("S1 or greater\\s+(\\d+)%\\s+(\\d+)%\\s+(\\d+)%"),
        QRegularExpression::MultilineOption);
    auto mS1 = reS1.match(text);
    if (mS1.hasMatch()) {
        parsed.radiationS1[0] = mS1.captured(1).toInt();
        parsed.radiationS1[1] = mS1.captured(2).toInt();
        parsed.radiationS1[2] = mS1.captured(3).toInt();
    }

    // Extract rationale texts
    static const QRegularExpression reGeoRat(
        QStringLiteral("Rationale: (No G1.*?(?:\\.|$))"),
        QRegularExpression::MultilineOption | QRegularExpression::DotMatchesEverythingOption);
    auto mGR = reGeoRat.match(text);
    if (mGR.hasMatch())
        parsed.geomagRationale = mGR.captured(1).simplified();

    // Blackout rationale is the last "Rationale:" in the text
    static const QRegularExpression reBlkRat(
        QStringLiteral("Rationale: (There is.*?(?:\\.|$))"),
        QRegularExpression::MultilineOption | QRegularExpression::DotMatchesEverythingOption);
    auto mBR = reBlkRat.match(text);
    if (mBR.hasMatch())
        parsed.blackoutRationale = mBR.captured(1).simplified();

    if (row == 0) {
        qCWarning(lcPropForecast) << "3-day forecast has no Kp table; keeping the last forecast";
        return;
    }

    for (int d = 0; d < 3; ++d) {
        m_pending.dayLabels[d] = parsed.dayLabels[d];
        for (int p = 0; p < 8; ++p) { m_pending.kpForecast[d][p] = parsed.kpForecast[d][p]; }
        m_pending.maxKp[d] = parsed.maxKp[d];
        m_pending.blackoutR1R2[d] = parsed.blackoutR1R2[d];
        m_pending.blackoutR3[d] = parsed.blackoutR3[d];
        m_pending.radiationS1[d] = parsed.radiationS1[d];
    }
    m_pending.geomagRationale = parsed.geomagRationale;
    m_pending.blackoutRationale = parsed.blackoutRationale;
    m_pending.valid = true;

    qCDebug(lcPropForecast) << "parsed 3-day forecast:" << row << "Kp rows,"
                            << "days:" << parsed.dayLabels[0] << parsed.dayLabels[1] << parsed.dayLabels[2];
}

void PropForecastClient::parseDailyIndices(const QString& text)
{
    // Parse the last non-empty data line from daily-solar-indices.txt
    // Format: YYYY MM DD  flux  sunspot  area  regions  field  bkgd  C M X S 1 2 3
    const QStringList lines = text.split('\n', Qt::SkipEmptyParts);
    for (int i = lines.size() - 1; i >= 0; --i) {
        const QString& line = lines[i];
        if (line.startsWith('#') || line.startsWith(':'))
            continue;

        const QStringList fields = line.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
        if (fields.size() >= 5) {
            // fields[3] = flux, fields[4] = sunspot number
            m_pending.solarFlux10cm = fields[3].toInt();
            m_pending.sunspotNumber = fields[4].toInt();
            qCDebug(lcPropForecast) << "parsed daily indices — SFI:" << m_pending.solarFlux10cm
                                    << "SSN:" << m_pending.sunspotNumber;
            break;
        }
    }
}

bool PropForecastClient::parseBandConditions(const QString& xml)
{
    // Parse N0NBH solarxml.php — simple XML with <band> and <phenomenon> elements.
    // Using regex since we don't need a full XML parser for this. The feed is
    // parsed whole and accepted only when it carries band rows, so a non-feed
    // body (a maintenance page) never replaces good data.
    PropForecastDetail parsed;
    int bandRows = 0;

    // Band conditions: <band name="80m-40m" time="day">Good</band>
    static const QRegularExpression reBand(
        QStringLiteral("<band name=\"([^\"]+)\" time=\"([^\"]+)\">([^<]+)</band>"));
    static const char* bandNames[] = {"80m-40m", "30m-20m", "17m-15m", "12m-10m"};

    auto it = reBand.globalMatch(xml);
    while (it.hasNext()) {
        auto m = it.next();
        ++bandRows;
        QString name = m.captured(1);
        QString time = m.captured(2);
        QString cond = m.captured(3).trimmed();

        for (int i = 0; i < 4; ++i) {
            if (name == bandNames[i]) {
                if (time == "day")
                    parsed.bandDay[i] = cond;
                else
                    parsed.bandNight[i] = cond;
                break;
            }
        }
    }

    if (bandRows == 0) { return false; }

    // VHF conditions: <phenomenon name="..." location="...">Band Closed</phenomenon>
    static const QRegularExpression reVhf(
        QStringLiteral("<phenomenon name=\"([^\"]+)\" location=\"([^\"]+)\">([^<]+)</phenomenon>"));
    auto vit = reVhf.globalMatch(xml);
    while (vit.hasNext()) {
        auto m = vit.next();
        QString name = m.captured(1);
        QString loc = m.captured(2);
        QString cond = m.captured(3).trimmed();

        if (name == "vhf-aurora")
            parsed.vhfAurora = cond;
        else if (name == "E-Skip" && loc == "north_america")
            parsed.esNorthAmerica = cond;
        else if (name == "E-Skip" && loc == "europe")
            parsed.esEurope = cond;
    }

    // Extra solar data from N0NBH
    static const QRegularExpression reField(
        QStringLiteral("<geomagfield>([^<]+)</geomagfield>"));
    auto mf = reField.match(xml);
    if (mf.hasMatch())
        parsed.geomagField = mf.captured(1).trimmed();

    static const QRegularExpression reNoise(
        QStringLiteral("<signalnoise>([^<]+)</signalnoise>"));
    auto mn = reNoise.match(xml);
    if (mn.hasMatch())
        parsed.signalNoise = mn.captured(1).trimmed();

    static const QRegularExpression reWind(
        QStringLiteral("<solarwind>([^<]+)</solarwind>"));
    auto mw = reWind.match(xml);
    if (mw.hasMatch())
        parsed.solarWind = mw.captured(1).trimmed().toDouble();

    static const QRegularExpression reXray(
        QStringLiteral("<xray>([^<]+)</xray>"));
    auto mx = reXray.match(xml);
    if (mx.hasMatch())
        parsed.xrayClass = mx.captured(1).trimmed();

    // Every HamQSL field is replaced, so nothing from an older feed survives.
    for (int i = 0; i < 4; ++i) {
        m_pending.bandDay[i] = parsed.bandDay[i];
        m_pending.bandNight[i] = parsed.bandNight[i];
    }
    m_pending.geomagField = parsed.geomagField;
    m_pending.signalNoise = parsed.signalNoise;
    m_pending.solarWind = parsed.solarWind;
    m_pending.vhfAurora = parsed.vhfAurora;
    m_pending.esNorthAmerica = parsed.esNorthAmerica;
    m_pending.esEurope = parsed.esEurope;
    m_hamQslXrayClass = parsed.xrayClass;

    qCDebug(lcPropForecast) << "parsed N0NBH — bands:"
                            << parsed.bandDay[0] << "/" << parsed.bandNight[0]
                            << "geomag:" << parsed.geomagField
                            << "xray:" << parsed.xrayClass;
    return true;
}

void PropForecastClient::parseXrayFlux(const QByteArray& json)
{
    // Parse GOES X-ray flux JSON — array of objects with energy "0.1-0.8nm"
    // We want the latest reading for the long-wavelength channel.
    QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isArray()) return;

    const QJsonArray arr = doc.array();
    for (int i = arr.size() - 1; i >= 0; --i) {
        QJsonObject obj = arr[i].toObject();
        if (obj["energy"].toString() == "0.1-0.8nm") {
            double flux = obj["flux"].toDouble();
            if (flux > 0) {
                // Convert to flare class: A=1e-8, B=1e-7, C=1e-6, M=1e-5, X=1e-4
                int exp = static_cast<int>(std::floor(std::log10(flux)));
                double mantissa = flux / std::pow(10.0, exp);
                static const char classes[] = {'?','?','?','?','X','M','C','B','A'};
                int idx = -exp;
                char cls = (idx >= 0 && idx < 9) ? classes[idx] : '?';
                m_goesXrayClass = QString("%1%2").arg(cls).arg(mantissa, 0, 'f', 1);
                qCDebug(lcPropForecast) << "parsed GOES X-ray:" << m_goesXrayClass
                                        << "flux:" << flux;
            }
            break;
        }
    }
}

} // namespace AetherSDR
