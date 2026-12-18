#include <QLoggingCategory>
#include "core/Mfj998Connection.h"
using namespace AetherSDR;
#include <QCoreApplication>
#include <QJsonDocument>
#include <QTimer>
#include <cstdio>
#include <cstdlib>
using C = Mfj998::Control;
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    Mfj998Connection c;
    c.setControlAllowed(QByteArray(argv[2]) != "off");
    static QByteArray lastSsb;
    QObject::connect(&c, &Mfj998Connection::statusChanged, [&](const QJsonObject &o) {
        if (QByteArray(argv[2]) == "ssb") {
            const QByteArray k = QByteArray("awake=") + (o["awake"].toBool() ? "1" : "0") + " rfHeld=" + (o["rfHeld"].toBool() ? "1" : "0")
                + " over=" + QJsonDocument(o["over"].toObject()).toJson(QJsonDocument::Compact) + " done=" + QJsonDocument(o["overDone"].toObject()).toJson(QJsonDocument::Compact)
                + " live=" + (o.contains("live") ? QJsonDocument(o["live"].toObject()).toJson(QJsonDocument::Compact) : "-");
            if (k != lastSsb) { lastSsb = k; std::printf("%s\n", k.constData()); std::fflush(stdout); }
        }
        if (o.contains("lastCommand"))
            std::printf("CMD %s | lc %s\n", QJsonDocument(o["lastCommand"].toObject()).toJson(QJsonDocument::Compact).constData(),
                        QJsonDocument(o["lc"].toObject()).toJson(QJsonDocument::Compact).constData());
        std::fflush(stdout);
    });
    QObject::connect(&c, &Mfj998Connection::savedMatchChanged, [](int cs, int ls, int side) {
        std::printf("SAVED C %d steps, L %d steps, side %d\n", cs, ls, side);
        std::fflush(stdout);
    });
    c.open(QString::fromLocal8Bit(argv[1]));
    const QByteArray which(argv[2]);
    QTimer::singleShot(3500, [&]() {
        QString why; bool ok = true;
        if (which == "all") {
            ok = c.requestControl(C::CUp, 0, &why);
            QTimer::singleShot(1500, [&]() { QString w; c.requestControl(C::LUp, 0, &w); });
            QTimer::singleShot(3000, [&]() { QString w; c.requestControl(C::CDown, 0, &w); });
            QTimer::singleShot(4500, [&]() { QString w; c.requestControl(C::Antenna, 2, &w); });
        }
        else if (which == "idle") { ok = true; }
        else if (which == "lidle") ok = c.requestControl(C::LUp, 0, &why);            // no RF: 03 00 00 01
        else if (which == "mutestep") ok = c.requestControl(C::LUp, 0, &why);         // reply lost: not sent again
        else if (which == "bypass") ok = c.requestBypass(&why);
        else if (which == "bypassrestore") {
            ok = c.requestBypass(&why);
            QTimer::singleShot(5000, [&]() { QString w; bool b = c.requestRestore(&w);
                std::printf("restore: %s %s\n", b ? "accepted" : "refused", qPrintable(w)); std::fflush(stdout); });
        }
        else if (which == "bypassed") {                                               // nothing to save; restore with the side toggle
            QString w; bool b = c.requestBypass(&w);
            std::printf("bypass: %s %s\n", b ? "accepted" : "refused", qPrintable(w));
            c.setSavedMatch(41, 5, 0);
            ok = c.requestRestore(&why);
        }
        else if (which == "restorein") { c.setSavedMatch(41, 5, 0); ok = c.requestRestore(&why); }   // not bypassed
        else if (which == "restorenone") ok = c.requestRestore(&why);
        else if (which == "bypasstx") { c.setTransmitting(true); ok = c.requestBypass(&why); }
        else if (which == "side") ok = c.requestControl(C::CSideToggle, 0, &why);    // C TX / C ANT key: 04 00
        else if (which == "sidetx") { c.setTransmitting(true); ok = c.requestControl(C::CSideToggle, 0, &why); } // receive only
        else if (which == "chainmiss") ok = c.requestBypass(&why);                   // one chained read resent
        else if (which == "tuneforget") { c.setSavedMatch(41, 5, 0); c.setTuneAllowed(true); ok = c.requestTune(&why); }
        else if (which == "lup") { c.setTransmitting(true); c.setLinePower(10); ok = c.requestControl(C::LUp, 0, &why); }
        else if (which == "ldown") { c.setTransmitting(true); c.setLinePower(10); ok = c.requestControl(C::LDown, 0, &why); }
        else if (which == "lmute") { c.setTransmitting(true); c.setLinePower(10); ok = c.requestControl(C::LUp, 0, &why); }
        else if (which == "lhigh") { c.setTransmitting(true); c.setLinePower(900); ok = c.requestControl(C::LUp, 0, &why); }
        else if (which == "tune") { c.setTuneAllowed(true); ok = c.requestTune(&why); }
        else if (which == "ssb") {
            c.setDiagnostic(true);
            // amp readings every 25 ms: a voice-like envelope
            static int k = 0;
            QTimer *t = new QTimer(&c); t->setInterval(25);
            QObject::connect(t, &QTimer::timeout, [&c]() { ++k; c.setLinePower((k % 8) < 3 ? 600 - 50 * (k % 3) : 40, 5); });
            t->start(); ok = true;
        }
        else if (which == "txstore") { c.setTransmitting(true); c.setLinePower(900); ok = c.requestControl(C::StoreMemory, 0, &why); }
        else if (which == "store") ok = c.requestControl(C::StoreMemory, 0, &why);
        else if (which == "tx") { c.setTransmitting(true); ok = c.requestControl(C::Antenna, 2, &why); }
        else if (which == "busy") { ok = c.requestControl(C::CUp, 0, &why); QString w; bool b = c.requestControl(C::CUp, 0, &w);
                                    std::printf("second: %s %s\n", b ? "accepted" : "refused", qPrintable(w)); }
        else if (which == "txhot") { c.setTransmitting(true); c.setLinePower(10); ok = c.requestControl(C::CUp, 0, &why); }
        else if (which == "txhigh") { c.setTransmitting(true); c.setLinePower(900); ok = c.requestControl(C::CUp, 0, &why); }
        else if (which == "txnopow") { c.setTransmitting(true); ok = c.requestControl(C::CUp, 0, &why); }
        else if (which == "txant") { c.setTransmitting(true); c.setLinePower(5); ok = c.requestControl(C::Antenna, 2, &why); }
        else ok = c.requestControl(C::CUp, 0, &why);
        std::printf("request: %s %s\n", ok ? "accepted" : "refused", qPrintable(why));
    });
    QTimer::singleShot(argc > 3 ? atoi(argv[3]) * 1000 : 14000, &app, &QCoreApplication::quit);
    return app.exec();
}
