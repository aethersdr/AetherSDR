#include "BenchExposure.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>

namespace {
using Bench = AetherSDR::BenchExposure;
using State = Bench::State;

void check(bool ok, std::source_location where = std::source_location::current())
{
    if (!ok) {
        std::cerr << "failed line " << where.line() << '\n';
        std::exit(1);
    }
}

// Synthetic thresholds only. No station limits have been verified.
constexpr Bench::Limits kLimits{10000, 500, 10000, 250, 7150000, 10, .5, 1.4};
Bench::Observation proof(qint64 time)
{
    return {time, 5, 6, 5, .01, 1.1, true, true, true, true, true, true};
}
}

int main()
{
    QTemporaryDir directory;
    check(directory.isValid());
    const QString path = directory.filePath("exposure.json");
    {
        Bench b(path, 0);
        check(!b.begin(0, kLimits, proof(0), true));
        check(!b.confirmCold(0, "bench", false));
        check(!b.confirmCold(0, " ", true));
        check(b.confirmCold(0, "bench", true));
        check(!b.begin(0, kLimits, proof(0), false));
        auto limits = kLimits;
        limits.forwardW = 16;
        check(!b.begin(0, limits, proof(0), true));
        limits = kLimits;
        limits.timeoutMs = 0;
        check(!b.begin(0, limits, proof(0), true));
        auto invalid = proof(0);
        invalid.upperBoundW = std::numeric_limits<double>::quiet_NaN();
        check(!b.begin(0, kLimits, invalid, true));
        check(b.begin(0, kLimits, proof(0), true));
        Bench contender(path, 0);
        check(!contender.confirmCold(0, "bench", true));
    }
    {
        Bench b(path, 0);
        check(b.state() == State::Unknown);
        check(!b.confirmCold(1, "bench", true));
        check(!b.confirmRecoveryStop(2, false));
        check(b.confirmRecoveryStop(3, true));
        check(!b.confirmCold(30002, "bench", true));
        check(!b.begin(100000, kLimits, proof(100000), true));
        check(b.confirmCold(100000, "bench", true));
        qint64 t = 100000;
        for (int i = 0; i < 6; ++i) {
            check(b.begin(t, kLimits, proof(t), true));
            check(!b.confirmCold(t, "bench", true));
            for (int dt = 0; dt < 9500; dt += 250) {
                check(b.poll(t + dt, proof(t + dt), false) == State::Monitoring);
                check(b.remainingMs(t + dt) == 9500 - dt);
            }
            check(b.poll(t + 9500, proof(t + 9500), false) == State::StopRequested);
            check(!b.ceased(t + 9700, false));
            check(b.ceased(t + 10000, true));
            check(!b.begin(t + 39999, kLimits, proof(t + 39999), true));
            t += 40000;
        }
        check(!b.begin(t, kLimits, proof(t), true));
    }
    QFile restored(path);
    check(restored.open(QIODevice::ReadOnly));
    const QJsonArray history = QJsonDocument::fromJson(restored.readAll()).array();
    restored.close();
    check(!history.isEmpty());
    const QJsonObject last = history.last().toObject();
    check(last.value("stop").toObject().value("atMs").toInteger() == 309500);
    check(last.value("atMs").toInteger() == 310000);
    // A syntactically valid final record cannot establish earlier exposure.
    for (bool truncated : {true, false}) {
        QJsonArray broken = truncated ? QJsonArray{last} : history;
        QJsonObject tail = last;
        tail.insert("usedMs", 10000);
        broken.replace(broken.size() - 1, tail);
        QFile file(directory.filePath(truncated ? "truncated" : "undercounted"));
        check(file.open(QIODevice::WriteOnly));
        check(file.write(QJsonDocument(broken).toJson()) > 0);
        file.close();
        Bench probe(file.fileName(), 0);
        check(probe.state() == State::Unknown);
        check(!probe.begin(30000, kLimits, proof(30000), true));
    }
    Bench b(path, 0);
    check(b.exposureMs() == 60000);
    check(!b.begin(30000, kLimits, proof(30000), true));
    check(!b.confirmCold(29999, "bench", true));
    check(b.confirmCold(30000, "bench", true));
    for (int i = 0; i < 12; ++i) {
        const qint64 t = 30000 + 31000 * i;
        check(b.begin(t, kLimits, proof(t), true));
        auto p = proof(t + 100);
        switch (i) {
        case 0: p.port = 1; break;
        case 1: p.exclusive = false; break;
        case 2: p.bypass = false; break;
        case 3: p.feedbackSafe = false; break;
        case 4: p.thermalSafe = false; break;
        case 5: p.control = false; break;
        case 6: p.watchdog = false; break;
        case 7: p.upperBoundW = 11; break;
        case 8: p.swr = 2; break;
        case 9: p.reflectedW = 1; break;
        case 10: p.stampMs = t - 1000; break;
        }
        check(b.poll(t + 100, p, i == 11) == State::StopRequested);
        check(b.poll(t + 101, proof(t + 101), false) == State::StopRequested);
        check(b.ceased(t + 500, true));
        QFile journal(path);
        check(journal.open(QIODevice::ReadOnly));
        const QJsonArray events = QJsonDocument::fromJson(journal.readAll()).array();
        check(!events.isEmpty());
        const QJsonObject stop = events.last().toObject().value("stop").toObject();
        check(stop.value("atMs").toInteger() == t + 100);
        check(stop.value("operatorAbort").toBool() == (i == 11));
        check(stop.value("port").toInt() == p.port);
        check(stop.value("stampMs").toInteger() == p.stampMs);
        check(stop.value("reflectedW").toDouble() == p.reflectedW);
    }
    check(b.exposureMs() == 6000);
}
