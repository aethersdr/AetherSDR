// Drives Mfj998Link (the GUI side) with its engine on a worker thread, as
// AetherSDR runs it on ExtControllers, while the main thread is made busy:
// a stall of <stall> ms every <every> ms (2026-12-20 Windows logs: frames
// 90-209 ms late with the engine on the main thread). "main" keeps the
// engine on the main thread, for comparison.
//   mfj998_thread_harness <pty> <case> <thread|main> <stall ms> <every ms> [seconds]
// Cases: reads (startup reads), antswap (ANT 2 at 4 s, ANT 1 at 7 s),
// bypassrestore (BYPASS at 4 s, RESTORE at 8 s).
#include "core/Mfj998Link.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QThread>
#include <QTimer>
#include <cstdio>

using namespace AetherSDR;

int main(int argc, char** argv)
{
    if (argc < 6) {
        std::fprintf(stderr, "usage: %s <pty> <case> <thread|main> <stall> <every> [seconds]\n", argv[0]);
        return 2;
    }
    QCoreApplication app(argc, argv);
    QElapsedTimer clock;
    clock.start();
    const QByteArray which(argv[2]);
    const bool threaded = QByteArray(argv[3]) == "thread";
    const int stall = atoi(argv[4]), every = atoi(argv[5]);
    const int secs = argc > 6 ? atoi(argv[6]) : 12;

    QThread worker;
    worker.setObjectName("ExtControllers");
    worker.start();
    Mfj998Link link;
    if (threaded) {
        link.moveEngineTo(&worker);
    }
    link.setControlAllowed(true);
    link.setTuneAllowed(true);

    QByteArray last;
    int okCount = 0, badCount = 0;
    QObject::connect(&link, &Mfj998Link::statusChanged, [&](const QJsonObject& o) {
        const QJsonObject cmd = o.value("lastCommand").toObject();
        const QByteArray line = QJsonDocument(cmd).toJson(QJsonDocument::Compact);
        if (!cmd.isEmpty() && line != last && cmd.value("result").toString() != "sending") {
            last = line;
            (cmd.value("ok").toBool() ? okCount : badCount)++;
            std::printf("CMD %s | t %lld\n", line.constData(), clock.elapsed());
            std::fflush(stdout);
        }
    });
    QObject::connect(&link, &Mfj998Link::refused, [&](const QString& r) {
        std::printf("REFUSED %s | t %lld\n", qPrintable(r), clock.elapsed());
    });

    // The busy GUI: the main thread does nothing else for <stall> ms.
    QTimer busy;
    QObject::connect(&busy, &QTimer::timeout, [stall]() {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < stall) {
        }
    });
    if (stall > 0) {
        busy.start(every);
    }

    link.open(QString::fromLocal8Bit(argv[1]));
    if (which == "antswap") {
        QTimer::singleShot(4000, [&]() { link.requestControl(Mfj998::Control::Antenna, 2); });
        QTimer::singleShot(7000, [&]() { link.requestControl(Mfj998::Control::Antenna, 1); });
    } else if (which == "bypassrestore") {
        QTimer::singleShot(4000, [&]() { link.requestBypass(); });
        QTimer::singleShot(8000, [&]() { link.requestRestore(); });
    }
    QTimer::singleShot(secs * 1000, [&]() {
        const QJsonObject s = link.snapshot();
        const QJsonObject lc = s.value("lc").toObject();
        std::printf("END ok=%d bad=%d lc=%s freq=%s engineThread=%s\n", okCount, badCount,
            QJsonDocument(lc).toJson(QJsonDocument::Compact).constData(),
            QJsonDocument(s.value("frequency").toObject()).toJson(QJsonDocument::Compact).constData(),
            threaded ? "worker" : "main");
        link.shutdown();
        worker.quit();
        worker.wait();
        app.quit();
    });
    return app.exec();
}
