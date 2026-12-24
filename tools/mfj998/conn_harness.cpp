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
        } else if (which == "ljump" || which == "lpeak") {
            c.setTransmitting(true);
            c.setRadioTune(true);  // the radio's TUNE carrier (RFC #8030 condition 1)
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
        } else if (which == "tunessb") {
            // mock ssb: words of 0.4 s with 0 W reports between them. TUNE
            // in the second word: refused (not the radio's TUNE carrier).
            c.setTuneAllowed(true);
            ok = true;
            QTimer::singleShot(1550, [&]() { QString w; say("tune during SSB", c.requestTune(&w), w); });
        } else if (which == "storeafter") {
            // mock badburst: a carrier at SWR 3.5 from 7 s; STORE with no RF
            // after it is refused (manual: over 3.0 is not stored).
            ok = true;
            QTimer::singleShot(7000, [&]() { QString w; say("store after the carrier", c.requestControl(C::StoreMemory, 0, &w), w); });
        } else if (which == "blackout") {
            // The toggle is carried out, then nothing answers for 5 s: keys
            // held (C up refused), then back once the network reads again.
            ok = c.requestBypass(&why);
            QTimer::singleShot(5000, [&]() { QString w; say("C up while unknown", c.requestControl(C::CUp, 0, &w), w); });
            QTimer::singleShot(12000, [&]() { QString w; say("C up after", c.requestControl(C::CUp, 0, &w), w); });
        } else if (which == "sparsebypass" || which == "norecbypass") {
            ok = c.requestBypass(&why);  // ffsparse: 10 43 brings the report; ffnone: not sent
        } else if (which == "afterburst") {
            // mock burst: RF 7-8.6 s. ANT 2 just after it is not sent (RF in
            // the last 1.2 s); ANT 2 again 2 s later goes.
            ok = true;
            QTimer::singleShot(5000, [&]() { QString w; say("ant 2 after RF", c.requestControl(C::Antenna, 2, &w), w); });
            QTimer::singleShot(7500, [&]() { QString w; say("ant 2 later", c.requestControl(C::Antenna, 2, &w), w); });
        } else if (which == "setbypass") {
            // BYPASS, a settings write from bypass (it engages the network),
            // then RESTORE: refused, the network read engaged after the write.
            ok = c.requestBypass(&why);
            QTimer::singleShot(3000, [&]() {
                QString w;
                say("semi-auto", c.requestControl(C::TuningMode, 1, &w), w);
            });
            QTimer::singleShot(6000, [&]() {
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
            c.setRadioTune(true);  // the radio's TUNE carrier (RFC #8030 condition 1)
            ok = c.requestControl(C::LUp, 0, &why);
        } else if (which == "ldown") {
            c.setTransmitting(true);
            c.setRadioTune(true);  // the radio's TUNE carrier (RFC #8030 condition 1)
            ok = c.requestControl(C::LDown, 0, &why);
        } else if (which == "lmute") {
            c.setTransmitting(true);
            c.setRadioTune(true);  // the radio's TUNE carrier (RFC #8030 condition 1)
            ok = c.requestControl(C::LUp, 0, &why);
        } else if (which == "lhigh") {
            c.setTransmitting(true);
            c.setRadioTune(true);  // the radio's TUNE carrier (RFC #8030 condition 1)
            ok = c.requestControl(C::LUp, 0, &why);
        } else if (which == "tune" || which == "tunemute" || which == "tunelow" || which == "tunehigh"
                   || which == "tuneampoff") {
            c.setTuneAllowed(true);
            c.setRadioTune(true);  // TUNE needs the radio's own TUNE carrier
            ok = c.requestTune(&why);
        } else if (which == "ssb") {
            ok = true;
        } else if (which == "lssb") {
            c.setTransmitting(true);  // keyed, not the radio's TUNE carrier: refused
            ok = c.requestControl(C::LUp, 0, &why);
        } else if (which == "storebypass") {
            ok = c.requestBypass(&why);
            QTimer::singleShot(6000, [&]() { QString w; say("store while bypassed", c.requestControl(C::StoreMemory, 0, &w), w); });
        } else if (which == "txstore") {
            c.setTransmitting(true);
            ok = c.requestControl(C::StoreMemory, 0, &why);
        } else if (which == "store" || which == "storemute" || which == "storeswr") {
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
            c.setRadioTune(true);  // the radio's TUNE carrier (RFC #8030 condition 1)
            ok = c.requestControl(C::CUp, 0, &why);
        } else if (which == "txhigh") {
            c.setTransmitting(true);
            c.setRadioTune(true);  // the radio's TUNE carrier (RFC #8030 condition 1)
            ok = c.requestControl(C::CUp, 0, &why);
        } else if (which == "txnopow") {
            c.setTransmitting(true);
            c.setRadioTune(true);  // the radio's TUNE carrier (RFC #8030 condition 1)
            ok = c.requestControl(C::CUp, 0, &why);
        } else if (which == "txant") {
            c.setTransmitting(true);
            ok = c.requestControl(C::Antenna, 2, &why);
        } else {
            ok = c.requestControl(C::CUp, 0, &why);
        }
        say("request", ok, why);
    });
    const int secs = argc > 3 ? atoi(argv[3]) : 14;
    QTimer::singleShot(secs * 1000 - 200, [&]() {
        const QJsonObject o = c.snapshot();
        std::printf("END net=%s sticky=%s freq=%s swrRead=%s snapshot=%s tune=%s\n",
                    qPrintable(o["network"].toString("-")),
                    o.contains("stickyTune") ? (o["stickyTune"].toBool() ? "on" : "off") : "-",
                    compact(o["frequency"]).constData(), compact(o["swrRead"]).constData(),
                    compact(o["bypassSnapshot"]).constData(),
                    compact(o["lastTune"]).constData());
        std::fflush(stdout);
    });
    QTimer::singleShot(secs * 1000, &app, &QCoreApplication::quit);
    return app.exec();
}
