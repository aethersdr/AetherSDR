// The application's own models against a real radio, receive only: turn desktop
// AetherPD on and off and watch what the app believes and what the radio says.
// There is no call here that can transmit, no microphone and no other device.
//
//   AETHER_SETTINGS_DIR=<empty dir> aetherpd_product <radio address> <MHz> <sampler input>
#include "core/AppSettings.h"
#include "core/RadioDiscovery.h"
#include "models/AetherPDModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TxLinearityModel.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTcpSocket>
#include <QTimer>

#include <functional>
#include <iostream>

using namespace AetherSDR;

namespace {
QElapsedTimer g_clock;
int g_wrong = 0;

void say(const QString& text)
{
    std::cout << QStringLiteral("%1  ").arg(g_clock.elapsed(), 6).toStdString() << text.toStdString() << std::endl;
}

bool waitFor(const QString& what, int ms, const std::function<bool()>& done)
{
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); }
    const bool ok = done();
    say((ok ? "ok     " : "WRONG  ") + what);
    g_wrong += !ok;
    return ok;
}

void settle(int ms)
{
    (void)[&] { QElapsedTimer t; t.start();
        while (t.elapsed() < ms) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); } }();
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (argc != 4 || qEnvironmentVariableIsEmpty("AETHER_SETTINGS_DIR")) {
        std::cerr << "AETHER_SETTINGS_DIR=<empty dir> aetherpd_product <radio> <MHz> <sampler input>\n";
        return 2;
    }
    g_clock.start();
    AppSettings::instance().load();

    // A second connection hears what the radio tells everyone else.
    QTcpSocket witness;
    QMap<QString, QString> seen;      // "slice 0/mode"
    QByteArray pending;
    QObject::connect(&witness, &QTcpSocket::readyRead, &app, [&] {
        pending += witness.readAll();
        for (qsizetype end; (end = pending.indexOf('\n')) >= 0; pending.remove(0, end + 1)) {
            const QString line = QString::fromLatin1(pending.left(end)).section('|', 1);
            const bool slice = line.startsWith("slice ");
            if (!slice && !line.startsWith("waveform") && !line.startsWith("radio ")) { continue; }
            const QString object = slice ? line.section(' ', 0, 1) : line.section(' ', 0, 0);
            for (const QString& token : line.split(' ')) {
                const QString key = token.section('=', 0, 0);
                if (!token.contains('=') || !(key == "mode" || key == "full_duplex_enabled" || key == "installed_list"
                                              || key == "filter_lo" || key == "filter_hi" || key == "rxant")) { continue; }
                QString& was = seen[object + '/' + key];
                const QString now = token.section('=', 1);
                if (was != now) { say("radio  " + object + ' ' + key + ' ' + was + " -> " + now); }
                was = now;
            }
        }
    });
    witness.connectToHost(QString::fromLatin1(argv[1]), 4992);
    if (!waitFor("the witness is connected", 4000, [&] { return witness.state() == QAbstractSocket::ConnectedState; })) { return 1; }
    witness.write("C1|sub slice all\nC2|sub radio all\n");

    RadioModel radio;
    TxLinearityModel linearity(radio);
    AetherPDModel pd(radio, linearity);
    QObject::connect(&pd, &AetherPDModel::changed, &app, [&, last = QString()]() mutable {
        const QString now = QStringLiteral("pd     on %1 state %2: %3").arg(pd.on()).arg(int(pd.status().state)).arg(pd.text());
        if (now != last) { say(now); }
        last = now;
    });
    RadioInfo info;
    info.address = QHostAddress(QString::fromLatin1(argv[1]));
    info.name = info.model = QStringLiteral("FLEX");
    radio.connectToRadio(info);
    if (!waitFor("the app is connected with a transmit slice", 15000, [&] { return radio.isConnected() && radio.txSlice(); })) { return 1; }
    settle(2500);
    SliceModel* slice = radio.txSlice();
    const int id = slice->sliceId();
    const QString object = QStringLiteral("slice %1").arg(id);
    const auto onRadio = [&](const char* key) { return seen.value(object + '/' + QLatin1String(key)); };
    const QString duplexBefore = seen.value("radio/full_duplex_enabled");
    say("model " + radio.model() + ", firmware " + radio.softwareVersion() + ", slice " + QString::number(id));
    slice->setFrequency(QString::fromLatin1(argv[2]).toDouble());
    radio.setPanCenter(QString::fromLatin1(argv[2]).toDouble() + 0.01);
    slice->setMode("USB");
    const QString microphone = radio.transmitModel().micSelection();
    say("microphone " + microphone);
    radio.transmitModel().setMicSelection("PC");
    waitFor("USB before anything", 3000, [&] { return onRadio("mode") == "USB" && slice->mode() == "USB"; });
    settle(1000);
    const int low = slice->filterLow(), high = slice->filterHigh();

    radio.transmitModel().setMicSelection("MIC");
    settle(500);
    pd.setOn(true);
    waitFor("refused with the radio's own microphone", 1000, [&] { return !pd.on() && !pd.text().isEmpty(); });
    radio.transmitModel().setMicSelection("PC");
    settle(500);
    say("about: " + pd.about());
    say("sampler " + QString::fromLatin1(argv[3]) + (linearity.chooseFeedbackInput(QString::fromLatin1(argv[3])) ? " chosen" : " refused"));
    pd.setOn(true);
    waitFor("engaged and waiting for a transmission", 20000,
            [&] { return pd.status().state == PredistortionStatus::State::Waiting; });
    waitFor("the radio has our mode", 3000, [&] { return onRadio("mode") == "AEPD"; });
    settle(1500);
    waitFor("the app still shows USB and its filter", 100,
            [&] { return slice->mode() == "USB" && slice->filterLow() == low && slice->filterHigh() == high; });
    waitFor("our mode is not offered", 100, [&] { return !slice->modeList().contains("AEPD"); });
    slice->setFilterWidth(200, 2400);
    waitFor("a new filter", 2000, [&] { return slice->filterLow() == 200 && slice->filterHigh() == 2400; });
    slice->setMode("LSB");
    settle(1500);
    waitFor("LSB, with the filter on its side", 100, [&] {
        return slice->mode() == "LSB" && slice->filterHigh() <= 0 && onRadio("mode") == "AEPD" && pd.on(); });
    slice->setFrequency(slice->frequency() + 0.002);
    settle(1000);
    waitFor("still on after a new frequency", 100, [&] { return pd.on() && pd.status().engaged(); });
    pd.setBypassed(true);
    settle(300);
    pd.setBypassed(false);
    say(pd.details());
    slice->setMode("AM");
    waitFor("AM ends it", 3000, [&] { return !pd.on() && onRadio("mode") == "AM" && slice->mode() == "AM"; });
    settle(500);
    slice->setMode("USB");
    settle(1000);
    pd.setOn(true);
    waitFor("on again", 15000, [&] { return pd.status().state == PredistortionStatus::State::Waiting; });
    pd.setOn(false);
    waitFor("off: the radio is back in USB", 3000, [&] { return onRadio("mode") == "USB" && slice->mode() == "USB"; });
    settle(3000);
    waitFor("full duplex is as it was", 3000, [&] { return seen.value("radio/full_duplex_enabled") == duplexBefore; });
    radio.transmitModel().setMicSelection(microphone);
    settle(500);
    waitFor("the microphone is as it was", 1000, [&] { return radio.transmitModel().micSelection() == microphone; });
    radio.transmitModel().setMicSelection("PC");
    pd.setOn(true);
    waitFor("on, to be disconnected", 15000, [&] { return pd.status().state == PredistortionStatus::State::Waiting; });
    radio.transmitModel().setMicSelection(microphone);
    settle(500);
    radio.disconnectFromRadio();
    waitFor("off after the connection", 5000, [&] { return !pd.on() && !pd.status().engaged(); });
    settle(1500);
    waitFor("the radio kept USB for the slice", 100, [&] { return onRadio("mode") == "USB"; });
    std::cout << (g_wrong ? "WRONG: " : "all as expected: ") << g_wrong << std::endl;
    return g_wrong ? 1 : 0;
}
