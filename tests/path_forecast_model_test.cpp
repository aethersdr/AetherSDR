#include "core/PathForecastModel.h"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <QtTest>

#include <algorithm>
#include <cmath>

using namespace AetherSDR;

namespace {

QByteArray fixture(const char* name)
{
    QFile file(QStringLiteral(PATH_FORECAST_FIXTURE_DIR "/") + QLatin1String(name));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Recomputes the checksum, so the structural checks behind it are reached.
QByteArray resealed(QByteArray bytes)
{
    const QByteArray hash =
        QCryptographicHash::hash(bytes.sliced(44), QCryptographicHash::Sha256);
    return bytes.replace(12, 32, hash);
}

PathForecastQuery queryFor(const QJsonObject& c)
{
    const QJsonObject in = c.value("inputs").toObject();
    PathForecastQuery q;
    q.fromLat = c.value("from_").toArray().at(0).toDouble();
    q.fromLon = c.value("from_").toArray().at(1).toDouble();
    q.toLat = c.value("to").toArray().at(0).toDouble();
    q.toLon = c.value("to").toArray().at(1).toDouble();
    q.conditions.bandMeters = c.value("meters").toInt();
    q.conditions.epochSeconds = c.value("epoch").toInteger() + 1234;
    q.conditions.powerDbm = in.value("pwr").toDouble();
    q.conditions.solar = {in.value("f107").toDouble(), in.value("ap24").toDouble(),
                          in.value("ap3").toDouble()};
    q.conditions.extraInputs.insert(QStringLiteral("L"), in.value("L").toDouble());
    return q;
}

} // namespace

class PathForecastModelTest : public QObject {
    Q_OBJECT

private slots:
    void matchesPython()
    {
        const auto model = PathForecastModel::fromBytes(fixture("tiny.apfm"));
        QVERIFY(model);
        QCOMPARE(model->requiredExtraInputs(), QStringList{QStringLiteral("L")});
        const QJsonArray cases = QJsonDocument::fromJson(fixture("forecast.json")).array();
        QVERIFY(cases.size() >= 50);
        for (const QJsonValue& value : cases) {
            const QJsonObject c = value.toObject();
            const PathForecastQuery q = queryFor(c);
            const QHash<QString, double> actual = PathForecastModel::computedInputs(q);
            const QJsonObject expected = c.value("inputs").toObject();
            QCOMPARE(actual.size(), expected.size() - 1);  // all but L
            for (auto it = actual.cbegin(); it != actual.cend(); ++it) {
                const double want = expected.value(it.key()).toDouble(qQNaN());
                QVERIFY2(std::abs(it.value() - want) <= 1e-9 * std::max(1.0, std::abs(want)),
                         qPrintable(it.key()));
            }
            const std::optional<double> p = model->probability(q);
            QVERIFY(p);
            QVERIFY(std::abs(*p - c.value("p").toDouble()) < 1e-12);
        }
    }

    void gridMatchesSinglePaths()
    {
        const auto model = PathForecastModel::fromBytes(fixture("tiny.apfm"));
        QVERIFY(model);
        const QJsonArray cases = QJsonDocument::fromJson(fixture("forecast.json")).array();
        const PathForecastQuery base = queryFor(cases.at(0).toObject());
        for (const bool transmits : {true, false}) {
            PathForecastGridQuery g;
            g.stationLat = base.fromLat;
            g.stationLon = base.fromLon;
            g.stationTransmits = transmits;
            g.columns = 12;
            g.rows = 6;
            g.conditions = base.conditions;
            const QVector<float> grid = model->probabilityGrid(g);
            QCOMPARE(grid.size(), 72);
            for (int i = 0; i < grid.size(); ++i) {
                PathForecastQuery q = base;
                (transmits ? q.toLat : q.fromLat) = 75.0 - 30.0 * (i / 12);
                (transmits ? q.toLon : q.fromLon) = -165.0 + 30.0 * (i % 12);
                (transmits ? q.fromLat : q.toLat) = base.fromLat;
                (transmits ? q.fromLon : q.toLon) = base.fromLon;
                QCOMPARE(grid[i], static_cast<float>(*model->probability(q)));
            }
            const std::atomic_bool cancelled{true};
            QVERIFY(model->probabilityGrid(g, &cancelled).isEmpty());
        }
    }

    void refusesWhatItCannotAnswer()
    {
        const auto model = PathForecastModel::fromBytes(fixture("tiny.apfm"));
        QVERIFY(model);
        const QJsonArray cases = QJsonDocument::fromJson(fixture("forecast.json")).array();
        const PathForecastQuery good = queryFor(cases.at(0).toObject());
        QVERIFY(model->probability(good));
        PathForecastQuery q = good;
        q.conditions.extraInputs.clear();
        QVERIFY(!model->probability(q));
        q = good;
        q.conditions.bandMeters = 160;
        QVERIFY(!model->probability(q));
        q = good;
        q.toLat = qQNaN();
        QVERIFY(!model->probability(q));
    }

    void rejectsDamagedWeights()
    {
        const QByteArray good = fixture("tiny.apfm");
        QVERIFY(PathForecastModel::fromBytes(resealed(good)));
        QVERIFY(!PathForecastModel::fromBytes({}));
        QVERIFY(!PathForecastModel::fromBytes(good.chopped(1)));
        QVERIFY(!PathForecastModel::fromBytes(good + '\0'));

        QByteArray bad = good;
        bad[bad.size() - 30] = static_cast<char>(bad[bad.size() - 30] ^ 1);
        QVERIFY(!PathForecastModel::fromBytes(bad));

        bad = good;
        bad[4] = 2;  // version
        QVERIFY(!PathForecastModel::fromBytes(bad));

        bad = good;
        qToLittleEndian<quint32>(0xffffffffu, bad.data() + 52);  // node count
        QVERIFY(!PathForecastModel::fromBytes(resealed(bad)));

        // A branch of node 0 that points back at node 0 would loop forever.
        const qsizetype firstNode =
            good.size() - qsizetype{qFromLittleEndian<quint32>(good.constData() + 52)} * 20;
        for (const int branch : {12, 16}) {
            bad = good;
            qToLittleEndian<quint32>(0, bad.data() + firstNode + branch);
            QVERIFY(!PathForecastModel::fromBytes(resealed(bad)));
        }
    }
};

QTEST_GUILESS_MAIN(PathForecastModelTest)
#include "path_forecast_model_test.moc"
