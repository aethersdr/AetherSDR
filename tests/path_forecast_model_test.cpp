#include "core/PathForecast.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <QtTest>

#include <algorithm>
#include <cmath>
#include <limits>

using namespace AetherSDR;

namespace {

// Another folder made by make_test_fixture.py can be checked with the
// environment variable, for example one with the trained weights.
QByteArray fixture(const char* name)
{
    const QString dir = qEnvironmentVariable("PATH_FORECAST_FIXTURE_DIR",
                                             QStringLiteral(PATH_FORECAST_FIXTURE_DIR));
    QFile file(dir + QLatin1Char('/') + QLatin1String(name));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

struct Case {
    PathForecastStation station;
    PathForecastHistory history;
    PathForecastSolar solar;
    qint64 issue{0};
};

Case caseFrom(const QJsonObject& in)
{
    const QJsonArray station = in.value("station").toArray();
    const QJsonArray solar = in.value("solar").toArray();
    Case c{{station.at(0).toDouble(), station.at(1).toDouble(), station.at(2).toDouble()},
           {},
           {solar.at(0).toDouble(), solar.at(1).toDouble(), solar.at(2).toDouble()},
           in.value("issue").toInteger()};
    for (const QJsonValue& value : in.value("receivers").toArray()) {
        const QJsonArray r = value.toArray();
        c.history.receivers.append({QStringLiteral("Q%1").arg(c.history.receivers.size()),
                                    r.at(0).toDouble(), r.at(1).toDouble()});
    }
    for (const QJsonValue& value : in.value("air").toArray()) {
        const QJsonArray a = value.toArray();
        c.history.airHours.append(
            {a.at(0).toInt(), c.issue + a.at(1).toInteger(), a.at(2).toInt()});
    }
    for (const QJsonValue& value : in.value("reports").toArray()) {
        const QJsonArray r = value.toArray();
        c.history.reports.append({r.at(0).toInt(), r.at(1).toInt(),
                                  c.issue + r.at(2).toInteger(), r.at(3).toDouble()});
    }
    return c;
}

} // namespace

class PathForecastModelTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QString error;
        m_model = PathForecastModel::fromBytes(fixture("weights.bin"), &error);
        QVERIFY2(m_model, qPrintable(error));
        const QJsonObject root = QJsonDocument::fromJson(fixture("forecast.json")).object();
        m_names = root.value("names").toArray();
        m_cases = root.value("cases").toArray();
        QVERIFY(m_cases.size() >= 5);
    }

    void matchesPython()
    {
        double worstChance = 0.0;
        double worstSnr = 0.0;
        double worstInput = 0.0;
        QString worstName;
        int queries = 0;
        int undecided = 0;
        for (const QJsonValue& value : std::as_const(m_cases)) {
            const QJsonObject in = value.toObject();
            const Case c = caseFrom(in);
            QString error;
            const auto forecast =
                PathForecast::prepare(m_model, c.station, c.history, c.issue, c.solar,
                                      nullptr, &error);
            QVERIFY2(forecast, qPrintable(error));
            const QByteArray wanted =
                QByteArray::fromBase64(in.value("inputs").toString().toLatin1());
            const QJsonArray list = in.value("queries").toArray();
            QCOMPARE(wanted.size(), list.size() * m_names.size() * 4);
            for (int i = 0; i < list.size(); ++i) {
                const QJsonArray q = list.at(i).toArray();
                const int receiver = q.at(0).toInt();
                const PathForecastPlace place{
                    q.at(1).toDouble(), q.at(2).toDouble(),
                    receiver < 0 ? QString() : QStringLiteral("Q%1").arg(receiver)};
                const int band = q.at(3).toInt();
                const qint64 hour = c.issue + q.at(4).toInteger();

                const QVector<float> actual = forecast->inputs(place, band, hour);
                QCOMPARE(actual.size(), m_names.size());
                for (int k = 0; k < actual.size(); ++k) {
                    QCOMPARE(m_names.at(k).toString(),
                             QLatin1String(PathForecastModel::inputName(k)));
                    const float want = qFromLittleEndian<float>(
                        wanted.constData() + (i * m_names.size() + k) * 4);
                    const double off =
                        std::abs(double{actual[k]} - want) / std::max(1.0, std::abs(double{want}));
                    QVERIFY2(off < 1e-5, qPrintable(QStringLiteral("%1, query %2, %3: %4, not %5")
                                 .arg(in.value("name").toString()).arg(i)
                                 .arg(m_names.at(k).toString()).arg(actual[k]).arg(want)));
                    if (off > worstInput) {
                        worstInput = off;
                        worstName = m_names.at(k).toString();
                    }
                }
                const QVector<PathForecastValue> table = forecast->pathTable(place, hour, 1);
                QCOMPARE(table.size(), PathForecast::kBandCount);
                ++queries;
                // After a day off the band, k_day is x - x: 0 or rounding noise
                // of either sign, and a trained tree may split exactly at 0.
                constexpr int kDay = PathForecastInput::KDay;
                if (std::abs(actual[kDay]) < 1e-12f
                    && actual[kDay] != qFromLittleEndian<float>(
                           wanted.constData() + (i * m_names.size() + kDay) * 4)) {
                    ++undecided;
                    continue;
                }
                const PathForecastValue v = table[PathForecast::bandIndex(band)];
                worstChance = std::max(
                    worstChance, std::abs(v.chance - in.value("chance").toArray().at(i).toDouble()));
                worstSnr = std::max(
                    worstSnr, std::abs(v.snrDb - in.value("snr").toArray().at(i).toDouble()));
            }
        }
        qInfo("%d queries (%d on inputs only), largest difference: "
              "chance %.2g, SNR %.2g dB, input %.2g (%s)",
              queries, undecided, worstChance, worstSnr, worstInput, qPrintable(worstName));
        QVERIFY(undecided < queries / 2);
        QVERIFY(worstChance < 1e-6);
        QVERIFY(worstSnr < 1e-5);
    }

    void gridMatchesSinglePathsAndCancels()
    {
        const Case c = caseFrom(m_cases.at(2).toObject());
        const auto forecast =
            PathForecast::prepare(m_model, c.station, c.history, c.issue, c.solar);
        const auto grid = PathForecastGrid::prepare(forecast, 12, 6);
        QVERIFY(grid);
        const QVector<PathForecastValue> cells = grid->values(20, c.issue + 5);
        QCOMPARE(cells.size(), 72);
        for (int i = 0; i < cells.size(); ++i) {
            const QVector<PathForecastValue> path = forecast->pathTable(
                {75.0 - 30.0 * (i / 12), -165.0 + 30.0 * (i % 12), {}}, c.issue);
            QCOMPARE(path.size(), 9 * 24);
            QCOMPARE(cells[i].chance, path[4 * 24 + 5].chance);
            QCOMPARE(cells[i].snrDb, path[4 * 24 + 5].snrDb);
        }

        const std::atomic_bool canceled{true};
        QVERIFY(!PathForecast::prepare(m_model, c.station, c.history, c.issue, c.solar, &canceled));
        QVERIFY(!PathForecastGrid::prepare(forecast, 12, 6, &canceled));
        QVERIFY(grid->values(20, c.issue, &canceled).isEmpty());
        QVERIFY(forecast->pathTable({0, 0, {}}, c.issue, 24, &canceled).isEmpty());
    }

    void refusesBadInput()
    {
        const Case good = caseFrom(m_cases.at(2).toObject());
        const auto accepts = [this](const Case& c) {
            return PathForecast::prepare(m_model, c.station, c.history, c.issue, c.solar)
                != nullptr;
        };
        QVERIFY(accepts(good));
        QVector<Case> bad(9, good);
        bad[0].station.lat = qQNaN();
        bad[1].station.powerDbm = qInf();
        bad[2].solar.f107 = qQNaN();
        bad[3].issue = std::numeric_limits<qint64>::max();
        bad[4].history.reports[0].snrDb = qQNaN();
        bad[5].history.reports[0].receiver = 9999;
        bad[6].history.airHours[0].bandMeters = 160;
        bad[7].history.receivers[0].lon = qQNaN();
        bad[8].history.airHours.clear();  // reports without an hour on the air
        for (const Case& c : bad) {
            QVERIFY(!accepts(c));
        }

        // A report without a signal level still counts as a report.
        Case silent = good;
        for (PathForecastHistory::Report& report : silent.history.reports) {
            report.snrDb.reset();
        }
        const auto forecast = PathForecast::prepare(m_model, silent.station, silent.history,
                                                    silent.issue, silent.solar);
        QVERIFY(forecast);
        const QVector<float> in = forecast->inputs({0, 0, QStringLiteral("Q0")}, 20, silent.issue);
        QVERIFY(std::ranges::all_of(in, [](float v) { return std::isfinite(v); }));
        QCOMPARE(in[PathForecastInput::GSt], 0.0f);
        QVERIFY(in[PathForecastInput::OPath] > 0.0f);

        QVERIFY(forecast->pathTable({qQNaN(), 0, {}}, silent.issue).isEmpty());
        QVERIFY(forecast->pathTable({0, 0, {}}, silent.issue - 1).isEmpty());
        QVERIFY(forecast->inputs({0, 0, {}}, 160, silent.issue).isEmpty());
        QVERIFY(!PathForecastGrid::prepare(forecast, 1 << 20, 1 << 20));
    }

    void refusesDamagedWeights()
    {
        if (qEnvironmentVariableIsSet("PATH_FORECAST_FIXTURE_DIR")) {
            QSKIP("the offsets below are those of the small fixture");
        }
        const QByteArray good = fixture("weights.bin");
        const auto refused = [](const QByteArray& bytes) {
            QString error;
            return !PathForecastModel::fromBytes(bytes, &error) && !error.isEmpty();
        };
        const qsizetype body = 8 + qsizetype{qFromLittleEndian<quint32>(good.constData() + 4)};
        for (qsizetype size = 0; size < good.size(); size += size < body ? 97 : 13) {
            QVERIFY(refused(good.first(size)));
        }
        QVERIFY(refused(good.chopped(1)));
        QVERIFY(refused(good + '\0'));

        const auto replaced = [&good, body](const char* from, const char* to) {
            QByteArray header = good.sliced(8, body - 8);
            const qsizetype at = header.indexOf(from);
            header.replace(at, qstrlen(from), to);
            QByteArray size(4, '\0');
            qToLittleEndian<quint32>(static_cast<quint32>(header.size()), size.data());
            return QByteArray("PFT1") + size + header + good.sliced(body);
        };
        QVERIFY(!refused(replaced("\"models\"", "\"models\" ")));
        QVERIFY(refused(replaced("\"sun_sine\"", "\"sun_cosine\"")));
        QVERIFY(refused(replaced("\"hops\"", "\"dist\"")));
        QVERIFY(refused(replaced("\"one_open\"", "\"two_open\"")));
        QVERIFY(refused(replaced("\"<f4\"", "\"<f8\"")));
        QVERIFY(refused(replaced("\"root\", \"<i4\", ", "\"root\", \"<i4\", -")));
        QVERIFY(refused(replaced("\"root\", \"<i4\", ", "\"root\", \"<i4\", 9999999999999")));

        // The first model is "ch": 10 trees of 8 leaves.
        constexpr qsizetype trees = 10;
        constexpr qsizetype nodes = trees * 7;
        const qsizetype features = body + trees * 8;
        const qsizetype thresholds = features + nodes;
        const qsizetype left = thresholds + nodes * 4;
        const qsizetype leaves = left + nodes * 4;
        const auto patched = [&good](qsizetype at, auto value) {
            QByteArray bytes = good;
            qToLittleEndian(value, bytes.data() + at);
            return bytes;
        };
        QVERIFY(!refused(patched(thresholds, 1.0f)));
        QVERIFY(refused(patched(body, qint32{1})));               // first tree
        QVERIFY(refused(patched(body + 4, qint32{-7})));          // second tree
        QVERIFY(refused(patched(body + 4, qint32{1 << 30})));
        QVERIFY(refused(patched(features, quint8{30})));          // no such input
        QVERIFY(refused(patched(thresholds, std::numeric_limits<float>::quiet_NaN())));
        QVERIFY(refused(patched(left, qint16{0})));               // a loop
        QVERIFY(refused(patched(left, qint16{7})));               // the next tree
        QVERIFY(refused(patched(left, qint16{-9})));              // no such leaf
        QVERIFY(refused(patched(leaves, std::numeric_limits<float>::quiet_NaN())));
        QVERIFY(refused(patched(leaves, std::numeric_limits<float>::infinity())));
    }

private:
    std::shared_ptr<const PathForecastModel> m_model;
    QJsonArray m_names;
    QJsonArray m_cases;
};

QTEST_GUILESS_MAIN(PathForecastModelTest)
#include "path_forecast_model_test.moc"
