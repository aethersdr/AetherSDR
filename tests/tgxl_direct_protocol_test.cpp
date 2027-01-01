// The TGXL's direct port-9010 protocol — TgxlConnection's parser and the
// per-port block TunerModel builds from it. The transport is injected: captured
// frames go into the same reader the socket feeds. No socket or synthetic
// tuner peer is involved.
//
// Two features, both reverse-engineered from a capture of the 4O3A
// TunerGeniusDesk application talking to a TGXL on firmware 1.2.17. Every
// frame below is verbatim from that capture.
//
// The tuner pushes an operator-facing alert when a tune cannot proceed, and
// clears it a few seconds later with an empty one. Both go to every connected
// client, not only the one that asked for the tune, so a client that merely
// watches still has to recognise them.
//
// Every frame below is verbatim from a capture of the 4O3A TunerGeniusDesk
// application talking to a TGXL on firmware 1.2.17: a tune started with ~5 W
// of drive raised "LOW RF POWER" ~40 ms in, and the tuner cleared it
// unprompted ~3 s later. `M` is its own frame type — it carries no sequence
// number, which is why it is matched before the R and S branches.

#include "core/TgxlConnection.h"
#include "models/TunerModel.h"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QStringList>

#include <cstdio>

namespace AetherSDR {
// Stands in for the socket: records the connect request, swallows command
// lines (the handshake and status polls), and hands inbound bytes to the
// reader readyRead would call.
struct PeripheralConnectionTestAccess {
    static void injectTransport(TgxlConnection& conn, QStringList& opened)
    {
        conn.m_connectTransport = [&opened](const QString& host, quint16 port) {
            opened.append(host + QLatin1Char(':') + QString::number(port));
        };
        conn.m_commandWriter = [](const QByteArray&) {};
    }
    static void tcpConnected(TgxlConnection& conn) { conn.onConnected(); }
    static void receive(TgxlConnection& conn, const QByteArray& bytes) { conn.processBytes(bytes); }
    static void tcpClosed(TgxlConnection& conn) { conn.onDisconnected(); }
};
}  // namespace AetherSDR

using namespace AetherSDR;

namespace {

int g_failures = 0;

#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    TgxlConnection conn;
    QStringList opened;
    PeripheralConnectionTestAccess::injectTransport(conn, opened);
    auto receive = [&conn](const QByteArray& bytes) {
        PeripheralConnectionTestAccess::receive(conn, bytes);
    };
    QSignalSpy alerts(&conn, &TgxlConnection::alertChanged);
    QSignalSpy connected(&conn, &TgxlConnection::connected);
    CHECK(alerts.isValid());

    conn.connectToTgxl(QStringLiteral("192.0.2.2"), 9010);
    CHECK(opened == QStringList{QStringLiteral("192.0.2.2:9010")});
    PeripheralConnectionTestAccess::tcpConnected(conn);
    CHECK(connected.count() == 0);

    // The tuner greets with its version; the client only treats the session as
    // live after that, so no alert can be recognised before it.
    receive("V1.2.17\n");
    CHECK(connected.count() == 1);
    CHECK(conn.version() == QLatin1String("1.2.17"));

    // The alert, exactly as captured.
    receive("M|LOW RF POWER\n");
    CHECK(alerts.count() == 1);
    if (alerts.count() == 1) {
        CHECK(alerts.takeFirst().at(0).toString() == QLatin1String("LOW RF POWER"));
    }

    // The clear: an empty body, which the tuner sends on its own schedule.
    // It must read as "cleared", not as an alert whose text happens to be
    // blank — a banner that never goes away is worse than one that never
    // appears.
    receive("M|\n");
    CHECK(alerts.count() == 1);
    if (alerts.count() == 1) {
        CHECK(alerts.takeFirst().at(0).toString().isEmpty());
    }

    // The completion notice: the tuner reports the solution it settled on,
    // ~50 ms after tuning clears. Verbatim from the capture, both cycles.
    receive("M|Tuned SWR: 1.13:1\n");
    CHECK(alerts.count() == 1);
    if (alerts.count() == 1) {
        CHECK(alerts.takeFirst().at(0).toString() == QLatin1String("Tuned SWR: 1.13:1"));
    }

    // Its clear is the same empty frame a failure's clear uses -- the tuner
    // has one alert channel, not one per severity.
    receive("M|\n");
    CHECK(alerts.count() == 1);
    if (alerts.count() == 1) {
        CHECK(alerts.takeFirst().at(0).toString().isEmpty());
    }

    // An alert arriving in the same TCP segment as other frames still parses:
    // the tuner coalesces freely, and the capture shows alerts landing
    // immediately beside state pushes.
    receive("S0|state state=1 tuning=0 bypass=0 relayC1=4 relayL=8 relayC2=4\n"
            "M|LOW RF POWER\n"
            "S0|state state=1 tuning=0 bypass=0 relayC1=0 relayL=0 relayC2=0\n");
    CHECK(alerts.count() == 1);
    if (alerts.count() == 1) {
        CHECK(alerts.takeFirst().at(0).toString() == QLatin1String("LOW RF POWER"));
    }

    // A response frame is not an alert, even though both begin with a letter
    // and a pipe. R carries a sequence number; M never does.
    receive("R42|0|\n");
    CHECK(alerts.count() == 0);

    // ── The per-port block ────────────────────────────────────────────
    //
    // The status poll reports what each RF port is hearing. `modeX` is the
    // tuner's validity flag for the port: across the whole capture modeA=1
    // accompanied a real band and frequency every time (8494 samples) and
    // modeA=0 accompanied zeroes every time (26). It does NOT identify the
    // kind of source — note flexB below reads FLEX-8600 on a port carrying
    // nothing at all, which is exactly why a dead port must not be labelled
    // from it.
    TunerModel model;
    model.setDirectConnection(&conn);
    QSignalSpy ports(&model, &TunerModel::portsChanged);

    // Consecutive identical M| completion notices (before the delayed M| clear)
    // emit alertReceived for every frame while alertChanged stays change-gated.
    {
        QSignalSpy modelAlertsChanged(&model, &TunerModel::alertChanged);
        QSignalSpy modelAlertsReceived(&model, &TunerModel::alertReceived);
        receive("M|Tuned SWR: 1.13:1\n");
        receive("M|Tuned SWR: 1.13:1\n");
        CHECK(modelAlertsChanged.count() == 1);
        CHECK(modelAlertsReceived.count() == 2);
        receive("M|\n");
        CHECK(modelAlertsChanged.count() == 2);
        CHECK(modelAlertsReceived.count() == 2);
    }

    // `max` is a running maximum the tuner latches across transmissions, not a
    // rating: a live TGXL on firmware 1.2.17 was captured reporting max=0.00
    // on a freshly-opened session and 62.43 after a transmit. Nothing here
    // asserts on it; it is carried so the frame stays the shape the device
    // sends.
    receive("S230|status fwd=21.42 peak=21.42 max=62.43 swr=-60.0000 "
            "pttA=0 bandA=6 modeA=1 flexA=FLEX-8600 freqA=14161.500 "
            "bypassA=0 bypassRxA=0 antA=0 "
            "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
            "bypassB=0 bypassRxB=0 antB=0 "
            "state=1 active=1 tuning=0 bypass=0 ag=0 "
            "relayC1=44 relayL=12 relayC2=8\n");
    CHECK(ports.count() >= 1);
    CHECK(model.hasPortInfo());

    CHECK(model.portA().live);
    CHECK(model.portA().source == QLatin1String("FLEX-8600"));
    // kHz on the wire, not MHz — 14161.500 is 20m, not an out-of-band 14 GHz.
    CHECK(qFuzzyCompare(model.portA().freqKhz, 14161.500));
    CHECK(!model.portA().ptt);

    // The dead port: not live, and reporting a radio name it must not be
    // labelled with.
    CHECK(!model.portB().live);
    CHECK(model.portB().mode == 0);
    CHECK(model.portB().source == QLatin1String("FLEX-8600"));
    CHECK(qFuzzyCompare(model.portB().freqKhz + 1.0, 1.0));

    // Non-Flex band source (e.g. CAT/CI-V from an Icom transceiver): modeA is
    // not 1, yet freqA carries a valid kHz frequency. Per-port bypass (bypassA)
    // and active channel (active) must also be parsed accurately.
    receive("S235|status fwd=21.42 peak=21.42 max=62.43 swr=-60.0000 "
            "pttA=0 bandA=4 modeA=2 flexA=FLEX-8600 freqA=7185.500 "
            "bypassA=1 bypassRxA=0 antA=0 "
            "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
            "bypassB=0 bypassRxB=0 antB=0 "
            "state=1 active=1 tuning=0 bypass=0 ag=0 "
            "relayC1=0 relayL=0 relayC2=0\n");
    CHECK(model.portA().live);
    CHECK(model.portA().mode == 2);
    CHECK(qFuzzyCompare(model.portA().freqKhz, 7185.500));
    CHECK(model.portA().bypassed);
    CHECK(model.activePort() == 1);
    CHECK(!model.portB().live);
    CHECK(!model.portB().bypassed);

    // Malformed or non-positive frequencies with modeA=0 must fail closed and
    // never mark an inactive port live (Principle VII).
    receive("S236|status fwd=21.42 peak=21.42 max=62.43 swr=-60.0000 "
            "pttA=0 bandA=0 modeA=0 flexA=FLEX-8600 freqA=-14074.000 "
            "bypassA=0 bypassRxA=0 antA=0 "
            "pttB=0 bandB=0 modeB=0 flexB= freqB=nan "
            "bypassB=0 bypassRxB=0 antB=0 "
            "state=1 active=1 tuning=0 bypass=0 ag=0 "
            "relayC1=0 relayL=0 relayC2=0\n");
    CHECK(!model.portA().live);
    CHECK(qFuzzyCompare(model.portA().freqKhz + 1.0, 1.0));
    CHECK(!model.portB().live);
    CHECK(qFuzzyCompare(model.portB().freqKhz + 1.0, 1.0));

    // Restore the Flex capture frame for the poll-rate and meter checks below.
    receive("S237|status fwd=21.42 peak=21.42 max=62.43 swr=-60.0000 "
            "pttA=0 bandA=6 modeA=1 flexA=FLEX-8600 freqA=14161.500 "
            "bypassA=0 bypassRxA=0 antA=0 "
            "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
            "bypassB=0 bypassRxB=0 antB=0 "
            "state=1 active=1 tuning=0 bypass=0 ag=0 "
            "relayC1=44 relayL=12 relayC2=8\n");
    CHECK(model.portA().live);
    CHECK(model.portA().mode == 1);

    // ── Poll rate follows the key ────────────────────────────────────
    //
    // The poll rate IS the meter's data rate: the device pushes nothing of
    // its own. Fast enough to see a speech envelope is ~60 Hz (the reported
    // value changes every 17 ms median on live hardware), but there is
    // nothing to watch while receiving, so the rate follows ptt.
    {
        CHECK(!conn.isTransmitting());
        CHECK(conn.pollIntervalMs() == TgxlConnection::kPollRxMs);

        // Either port keyed is enough -- power is passing through the tuner.
        receive("S240|status fwd=46.19 peak=49.15 max=62.43 swr=-29.1009 "
                "pttA=1 bandA=6 modeA=1 flexA=FLEX-8600 freqA=14161.500 "
                "bypassA=0 bypassRxA=0 antA=0 "
                "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
                "bypassB=0 bypassRxB=0 antB=0 "
                "state=1 active=1 tuning=0 bypass=0 ag=0 "
                "relayC1=44 relayL=12 relayC2=8\n");
        CHECK(conn.isTransmitting());
        CHECK(conn.pollIntervalMs() == TgxlConnection::kPollTxMs);

        // Unkeying drops it back, so an idle station is not polled 60 times
        // a second forever.
        receive("S241|status fwd=21.42 peak=21.42 max=62.43 swr=-60.0000 "
                "pttA=0 bandA=6 modeA=1 flexA=FLEX-8600 freqA=14161.500 "
                "bypassA=0 bypassRxA=0 antA=0 "
                "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
                "bypassB=0 bypassRxB=0 antB=0 "
                "state=1 active=1 tuning=0 bypass=0 ag=0 "
                "relayC1=44 relayL=12 relayC2=8\n");
        CHECK(!conn.isTransmitting());
        CHECK(conn.pollIntervalMs() == TgxlConnection::kPollRxMs);

        // The radio can raise it without waiting for a frame -- that 250 ms
        // is most of the first syllable.
        conn.setTransmitting(true);
        CHECK(conn.pollIntervalMs() == TgxlConnection::kPollTxMs);
        conn.setTransmitting(false);
    }

    // ── `peak`, and why the gauge cannot be driven from `fwd` ────────
    //
    // `fwd` is a single instant, sampled well below the speech envelope rate.
    // Measured against a live voice transmission at 4 Hz, roughly three
    // samples in four read 21.4 dBm -- 0.14 W, the idle noise floor -- while
    // the same frames' `peak` reached 49.15 dBm (82 W) and the operator's
    // exciter drive showed 60 W+. Peaking `fwd` therefore holds the loudest
    // silence. These are real frames from that capture.
    {
        QSignalSpy meters(&model, &TunerModel::metersChanged);

        // Mid-syllable: fwd is near the floor, peak is carrying the envelope.
        receive("S231|status fwd=21.83 peak=49.15 max=62.43 swr=-60.0000 "
                "pttA=1 bandA=6 modeA=1 flexA=FLEX-8600 freqA=14161.500 "
                "bypassA=0 bypassRxA=0 antA=0 "
                "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
                "bypassB=0 bypassRxB=0 antB=0 "
                "state=1 active=1 tuning=0 bypass=0 ag=0 "
                "relayC1=44 relayL=12 relayC2=8\n");
        CHECK(meters.count() >= 1);

        const auto args = meters.takeLast();
        const double fwdW  = args.at(0).toDouble();
        const double peakW = args.at(2).toDouble();

        // 21.83 dBm is 0.15 W; 49.15 dBm is 82 W. The gauge reading the first
        // of these while the operator is speaking is the reported fault.
        CHECK(fwdW < 1.0);
        CHECK(peakW > 70.0 && peakW < 95.0);
        // The whole point: they are not the same number, and the peak is the
        // one that corresponds to what the radio's PEP meter shows.
        CHECK(peakW > fwdW * 100.0);
    }

    // ── `tuning`, off the direct wire ─────────────────────────────────
    //
    // Both direct frames carry it, and abortTune() is gated on it — on this
    // transport that guard is the only thing between a STOP press and
    // `autotune`, which on an idle tuner starts one and keys the transmitter.
    // Sourced only from the radio's relayed status, it never moves on a
    // direct-only station: the key never becomes STOP, and pressing it aborts
    // while still reading TUNE.
    CHECK(!model.isTuning());
    {
        QSignalSpy tuning(&model, &TunerModel::tuningChanged);
        receive("S0|state bypassA=0 bypassRxA=0 antA=0 bypassB=0 bypassRxB=0 "
                "antB=0 state=1 tuning=1 bypass=0 relayC1=44 relayL=12 relayC2=8\n");
        CHECK(model.isTuning());
        CHECK(tuning.count() == 1);

        // The status frame carries it too, and ends the tune.
        receive("S233|status fwd=21.42 peak=21.42 max=62.43 swr=-60.0000 "
                "pttA=0 bandA=6 modeA=1 flexA=FLEX-8600 freqA=14161.500 "
                "bypassA=0 bypassRxA=0 antA=0 "
                "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
                "bypassB=0 bypassRxB=0 antB=0 "
                "state=1 active=1 tuning=0 bypass=0 ag=0 "
                "relayC1=44 relayL=12 relayC2=8\n");
        CHECK(!model.isTuning());
        CHECK(tuning.count() == 2);
    }

    // Keying on the direct path drives the lamps without the radio relaying it.
    QSignalSpy ptt(&model, &TunerModel::pttChanged);
    receive("S231|status fwd=36.88 peak=36.88 max=62.43 swr=-60.0000 "
            "pttA=1 bandA=6 modeA=1 flexA=FLEX-8600 freqA=14161.500 "
            "bypassA=0 bypassRxA=0 antA=0 "
            "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
            "bypassB=0 bypassRxB=0 antB=0 "
            "state=1 active=1 tuning=0 bypass=0 ag=0 "
            "relayC1=44 relayL=12 relayC2=8\n");
    CHECK(ptt.count() >= 1);
    CHECK(model.pttA() && !model.pttB());
    CHECK(model.portA().ptt);

    // An unchanged status does not re-announce: the tuner polls ~20x a second
    // and a repaint per poll is a repaint per poll forever.
    const int settled = ports.count();
    receive("S232|status fwd=36.88 peak=36.88 max=62.43 swr=-60.0000 "
            "pttA=1 bandA=6 modeA=1 flexA=FLEX-8600 freqA=14161.500 "
            "bypassA=0 bypassRxA=0 antA=0 "
            "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
            "bypassB=0 bypassRxB=0 antB=0 "
            "state=1 active=1 tuning=0 bypass=0 ag=0 "
            "relayC1=44 relayL=12 relayC2=8\n");
    CHECK(ports.count() == settled);

    // A tune we will not see the end of is dropped on disconnect. Latched, it
    // would pass abortTune()'s guard and command a tuner this client can no
    // longer see.
    receive("S0|state bypassA=0 bypassRxA=0 antA=0 bypassB=0 bypassRxB=0 "
            "antB=0 state=1 tuning=1 bypass=0 relayC1=44 relayL=12 relayC2=8\n");
    CHECK(model.isTuning());

    // Losing the tuner drops the readings rather than freezing them: they
    // stop being refreshed, and a stale frequency claims a radio is there. The
    // transport reports the peer's close the way the socket's disconnected
    // signal does.
    PeripheralConnectionTestAccess::tcpClosed(conn);
    CHECK(!model.hasPortInfo());
    CHECK(!model.portA().live);
    CHECK(!model.isTuning());

    conn.disconnect();

    if (g_failures == 0) {
        std::printf("tgxl_direct_protocol_test: all checks passed\n");
        return 0;
    }
    std::printf("tgxl_direct_protocol_test: %d failure(s)\n", g_failures);
    return 1;
}
