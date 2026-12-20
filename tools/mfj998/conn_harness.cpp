// Drives Mfj998Connection against tools/mfj998/mock_tuner.py on a pty.
//   mfj998_harness <pty> <case> [seconds]
// Prints every command result (CMD), refusals (request: ...) and, at the
// end, a summary of the snapshot (END).
#include <QLoggingCategory>
#include "core/Mfj998Connection.h"
using namespace AetherSDR;
#include <QCoreApplication>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <QTimer>
#include <cstdio>
#include <cstdlib>
using C = Mfj998::Control;

namespace {
QByteArray compact(const QJsonValue& v)
{
    return v.isObject() ? QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact) : QJsonDocument::fromVariant(v.toVariant()).toJson(QJsonDocument::Compact);
}
void say(const char* what, bool ok, const QString& why)
{
    std::printf("%s: %s %s\n", what, ok ? "accepted" : "refused", qPrintable(why));
    std::fflush(stdout);
}
}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    static QElapsedTimer clock;
    clock.start();
    Mfj998Connection c;
    const QByteArray which(argv[2]);
    c.setControlAllowed(which != "off");
    if (which == "tel200") {
        c.setTelemetryPreference(Mfj998::kTelemetry200);
    }
    if (which == "baud") {
        c.setBaudRate(9600);
    }
    if (which == "baud57") {
        c.setBaudRate(57600);
    }
    if (which.startsWith("abaud")) {
        c.setBaudRate(0);  // automatic
    }
    static QByteArray lastSsb, lastCmd;
    QObject::connect(&c, &Mfj998Connection::statusChanged, [&](const QJsonObject& o) {
        if (which == "ssb") {
            const QByteArray k = QByteArray("awake=") + (o["awake"].toBool() ? "1" : "0") + " rfHeld=" + (o["rfHeld"].toBool() ? "1" : "0")
                + " over=" + compact(o["over"]) + " done=" + compact(o["overDone"])
                + " live=" + (o.contains("live") ? compact(o["live"]) : QByteArray("-"));
            if (k != lastSsb) {
                lastSsb = k;
                std::printf("%s\n", k.constData());
            }
        }
        if (o.contains("lastCommand")) {
            QJsonObject cmd = o["lastCommand"].toObject();
            cmd.remove("agoMs");
            const QByteArray k = compact(cmd);
            if (k != lastCmd) {
                lastCmd = k;
                std::printf("CMD %s | t %lld net %s lc %s\n", k.constData(), static_cast<long long>(clock.elapsed()), qPrintable(o["network"].toString("-")),
                            compact(o["lc"]).constData());
            }
        }
        std::fflush(stdout);
    });
    c.open(QString::fromLocal8Bit(argv[1]));
    std::printf("PORT %s\n", qPrintable(c.description()));
    if (which == "abaudchange") {
        // The tuner's speed changes at 7 s (mock speedchange): a C step at
        // 9 s finds no FA, and the speed is found again.
        QTimer::singleShot(9000, [&]() { QString w; say("C up at 9 s", c.requestControl(C::CUp, 0, &w), w); });
        QTimer::singleShot(12000, [&]() { QString w; say("C up at 12 s", c.requestControl(C::CUp, 0, &w), w); });
    }
    QTimer::singleShot(3500, [&]() {
        QString why;
        bool ok = true;
        if (which == "all") {
            ok = c.requestControl(C::CUp, 0, &why);
            QTimer::singleShot(1500, [&]() { QString w; c.requestControl(C::LUp, 0, &w); });
            QTimer::singleShot(3000, [&]() { QString w; c.requestControl(C::CDown, 0, &w); });
            QTimer::singleShot(4500, [&]() { QString w; c.requestControl(C::Antenna, 2, &w); });
        } else if (which == "idle" || which == "freq" || which == "tel200" || which == "baud" || which == "baud57" || which == "swr"
                   || which.startsWith("abaud")) {
            ok = true;
        } else if (which == "nofa" || which == "fbwake" || which == "tuneduring") {
            ok = c.requestControl(C::CUp, 0, &why);  // receive: 02 00 00 01
        } else if (which == "ljump") {
            c.setTransmitting(true);
            c.setLinePower(10);
            ok = c.requestControl(C::LUp, 0, &why);  // a 50 W report in the 30 ms before the frame
        } else if (which == "lidle") {
            ok = c.requestControl(C::LUp, 0, &why);  // no RF: 03 00 00 01
        } else if (which == "mutestep") {
            ok = c.requestControl(C::LUp, 0, &why);  // reply lost: not sent again
        } else if (which == "bypass" || which == "chainmiss" || which == "sleepafter" || which == "togglemute") {
            ok = c.requestBypass(&why);
        } else if (which == "bypassrestore" || which == "recall" || which == "antchange" || which == "burst"
                   || which == "autotune") {
            // BYPASS now; RESTORE at 10 s (the mock's event is at 7 s).
            ok = c.requestBypass(&why);
            QTimer::singleShot(which == "bypassrestore" ? 4000 : 6500, [&]() {
                QString w;
                say("restore", c.requestRestore(&w), w);
            });
        } else if (which == "bypasstwice") {
            ok = c.requestBypass(&why);
            QTimer::singleShot(3000, [&]() {
                QString w;
                say("bypass again", c.requestBypass(&w), w);
            });
        } else if (which == "bypassed") {
            ok = c.requestBypass(&why);  // already bypassed: nothing sent
            QTimer::singleShot(500, [&]() {
                QString w;
                say("restore", c.requestRestore(&w), w);
            });
        } else if (which == "restorenone") {
            ok = c.requestRestore(&why);
        } else if (which == "bypasstx") {
            c.setTransmitting(true);
            ok = c.requestBypass(&why);
        } else if (which == "side") {
            ok = c.requestControl(C::CSideToggle, 0, &why);  // C TX / C ANT key: 04 00
        } else if (which == "sidetx") {
            c.setTransmitting(true);
            ok = c.requestControl(C::CSideToggle, 0, &why);  // receive only
        } else if (which == "toggledirect") {
            ok = c.requestControl(C::BypassToggle, 0, &why);  // only through BYPASS / RESTORE
        } else if (which == "lup") {
            c.setTransmitting(true);
            c.setLinePower(10);
            ok = c.requestControl(C::LUp, 0, &why);
        } else if (which == "ldown") {
            c.setTransmitting(true);
            c.setLinePower(10);
            ok = c.requestControl(C::LDown, 0, &why);
        } else if (which == "lmute") {
            c.setTransmitting(true);
            c.setLinePower(10);
            ok = c.requestControl(C::LUp, 0, &why);
        } else if (which == "lhigh") {
            c.setTransmitting(true);
            c.setLinePower(900);
            ok = c.requestControl(C::LUp, 0, &why);
        } else if (which == "tune" || which == "tunemute") {
            c.setTuneAllowed(true);
            ok = c.requestTune(&why);
        } else if (which == "ssb") {
            c.setDiagnostic(true);
            // amp readings every 25 ms: a voice-like envelope
            static int k = 0;
            QTimer* t = new QTimer(&c);
            t->setInterval(25);
            QObject::connect(t, &QTimer::timeout, [&c]() { ++k; c.setLinePower((k % 8) < 3 ? 600 - 50 * (k % 3) : 40, 5); });
            t->start();
            ok = true;
        } else if (which == "txstore") {
            c.setTransmitting(true);
            c.setLinePower(900);
            ok = c.requestControl(C::StoreMemory, 0, &why);
        } else if (which == "store" || which == "storemute") {
            ok = c.requestControl(C::StoreMemory, 0, &why);
        } else if (which == "tx") {
            c.setTransmitting(true);
            ok = c.requestControl(C::Antenna, 2, &why);
        } else if (which == "busy") {
            ok = c.requestControl(C::CUp, 0, &why);
            QString w;
            say("second", c.requestControl(C::CUp, 0, &w), w);
        } else if (which == "txhot") {
            c.setTransmitting(true);
            c.setLinePower(10);
            ok = c.requestControl(C::CUp, 0, &why);
        } else if (which == "txhigh") {
            c.setTransmitting(true);
            c.setLinePower(900);
            ok = c.requestControl(C::CUp, 0, &why);
        } else if (which == "txnopow") {
            c.setTransmitting(true);
            ok = c.requestControl(C::CUp, 0, &why);
        } else if (which == "txant") {
            c.setTransmitting(true);
            c.setLinePower(5);
            ok = c.requestControl(C::Antenna, 2, &why);
        } else {
            ok = c.requestControl(C::CUp, 0, &why);
        }
        say("request", ok, why);
    });
    const int secs = argc > 3 ? atoi(argv[3]) : 14;
    QTimer::singleShot(secs * 1000 - 200, [&]() {
        const QJsonObject o = c.snapshot();
        std::printf("END net=%s sticky=%s freq=%s swrRead=%s snapshot=%s tel=%d tune=%s\n",
                    qPrintable(o["network"].toString("-")),
                    o.contains("stickyTune") ? (o["stickyTune"].toBool() ? "on" : "off") : "-",
                    compact(o["frequency"]).constData(), compact(o["swrRead"]).constData(),
                    compact(o["bypassSnapshot"]).constData(), o["telemetrySetting"].toInt(),
                    compact(o["lastTune"]).constData());
        std::fflush(stdout);
    });
    QTimer::singleShot(secs * 1000, &app, &QCoreApplication::quit);
    return app.exec();
}
