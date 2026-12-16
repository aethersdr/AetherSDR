#include <QLoggingCategory>
#include "core/Mfj998Connection.h"
using namespace AetherSDR;
#include <QCoreApplication>
#include <QJsonDocument>
#include <QTimer>
#include <cstdio>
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
        if (QByteArray(argv[2]) == "bypass" && o.contains("bypassSaved")) { static QByteArray lb; QByteArray k = QJsonDocument(o["bypassSaved"].toObject()).toJson(QJsonDocument::Compact); if (k != lb) { lb = k; std::printf("saved %s\n", k.constData()); } }
        if (o.contains("lastCommand"))
            std::printf("CMD %s | lc %s\n", QJsonDocument(o["lastCommand"].toObject()).toJson(QJsonDocument::Compact).constData(),
                        QJsonDocument(o["lc"].toObject()).toJson(QJsonDocument::Compact).constData());
        std::fflush(stdout);
    });
    c.open(QString::fromLocal8Bit(argv[1]));
    const QByteArray which(argv[2]);
    QTimer::singleShot(3500, [&]() {
        QString why; bool ok = true;
        if (which == "all") {
            ok = c.requestControl(C::SetC, 200, &why);
            QTimer::singleShot(1500, [&]() { QString w; c.requestControl(C::SetL, 123, &w); });
            QTimer::singleShot(3000, [&]() { QString w; c.requestControl(C::CUp, 0, &w); });
            QTimer::singleShot(4500, [&]() { QString w; c.requestControl(C::Antenna, 2, &w); });
        } else if (which == "badC") ok = c.requestControl(C::SetC, 200, &why);
        else if (which == "idle") { ok = true; }
        else if (which == "bypass") {
            ok = c.requestBypass(true, &why);
            QTimer::singleShot(4000, [&]() { QString w; bool b = c.requestBypass(true, &w); std::printf("bypass again: %s %s\n", b ? "accepted" : "refused", qPrintable(w)); });
            QTimer::singleShot(6000, [&]() { QString w; bool b = c.requestBypass(false, &w); std::printf("restore: %s %s\n", b ? "accepted" : "refused", qPrintable(w)); });
            QTimer::singleShot(8000, [&]() { QString w; bool b = c.requestBypass(false, &w); std::printf("restore again: %s %s\n", b ? "accepted" : "refused", qPrintable(w)); std::fflush(stdout); });
        }
        else if (which == "ssb") {
            c.setDiagnostic(true);
            // amp readings every 25 ms: a voice-like envelope
            static int k = 0;
            QTimer *t = new QTimer(&c); t->setInterval(25);
            QObject::connect(t, &QTimer::timeout, [&c]() { ++k; c.setLinePower((k % 8) < 3 ? 600 - 50 * (k % 3) : 40, 5); });
            t->start(); ok = true;
        }
        else if (which == "tel") { ok = c.requestTelemetry(0x1001, &why);
            QString w2; bool b2 = c.requestTelemetry(0x2002, &w2); std::printf("untested 20 02: %s %s\n", b2 ? "accepted" : "refused", qPrintable(w2)); }
        else if (which == "txstore") { c.setTransmitting(true); c.setLinePower(900); ok = c.requestControl(C::StoreMemory, 0, &why); }
        else if (which == "store") ok = c.requestControl(C::StoreMemory, 0, &why);
        else if (which == "tx") { c.setTransmitting(true); ok = c.requestControl(C::SetC, 200, &why); }
        else if (which == "busy") { ok = c.requestControl(C::CUp, 0, &why); QString w; bool b = c.requestControl(C::CUp, 0, &w);
                                    std::printf("second: %s %s\n", b ? "accepted" : "refused", qPrintable(w)); }
        else if (which == "txhot") { c.setTransmitting(true); c.setLinePower(10); ok = c.requestControl(C::CUp, 0, &why); }
        else if (which == "txhigh") { c.setTransmitting(true); c.setLinePower(900); ok = c.requestControl(C::CUp, 0, &why); }
        else if (which == "txnopow") { c.setTransmitting(true); ok = c.requestControl(C::CUp, 0, &why); }
        else if (which == "txant") { c.setTransmitting(true); c.setLinePower(5); ok = c.requestControl(C::Antenna, 2, &why); }
        else if (which == "awakeL") { c.setTransmitting(true); c.setLinePower(10); ok = c.requestControl(C::SetL, 229, &why); }
        else if (which == "setL") ok = c.requestControl(C::SetL, 229, &why);
        else ok = c.requestControl(C::SetC, 200, &why);
        std::printf("request: %s %s\n", ok ? "accepted" : "refused", qPrintable(why));
    });
    QTimer::singleShot(14000, &app, &QCoreApplication::quit);
    return app.exec();
}
