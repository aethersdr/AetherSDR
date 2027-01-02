// The live bench for desktop AetherPD on one FLEX radio (aetherpd-desktop.md).
//
//   aetherpd_station PLAN.json OUT_DIR              receives only
//   aetherpd_station PLAN.json OUT_DIR --transmit   runs the keys of the plan
//   aetherpd_station --restore OUT_DIR/owed.json    puts station settings back
//
// Every key is listed in the plan, and a plan is good until its notAfter only:
// running an old one again, a restart or a reconnect cannot transmit. All of it
// stops at the first thing that is not as it has to be. Nothing is tried twice.
#include "BenchExposure.h"
#include "core/backends/flex/FlexPdWorker.h"
#include "core/backends/flex/FlexWaveformStream.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTcpSocket>
#include <QtEndian>

#include <bit>
#include <cmath>
#include <csignal>
#include <deque>
#include <functional>
#include <iostream>
#include <mutex>
#include <numbers>
#include <optional>

using namespace AetherSDR;

namespace {
volatile std::sig_atomic_t g_abort = 0;

qint64 nowMs()
{
    static const QElapsedTimer timer = [] { QElapsedTimer t; t.start(); return t; }();
    return timer.elapsed() + 1;
}

struct Stop {
    QString why;
};
void need(bool ok, const QString& why)
{
    if (!ok) { throw Stop{why}; }
}

using Fields = QHash<QString, QString>;
Fields fieldsOf(const QString& text)
{
    Fields out;
    for (const QString& token : text.split(' ', Qt::SkipEmptyParts)) {
        if (const auto at = token.indexOf('='); at > 0) { out[token.left(at)] = token.mid(at + 1); }
    }
    return out;
}

// One line-based control connection: the radio's, or the antenna switch's.
class Link {
public:
    std::function<void(const QString&)> onStatus;
    void open(const QString& host, quint16 port)
    {
        m_socket.connectToHost(host, port);
        need(m_socket.waitForConnected(3000), "no connection to " + host);
        m_socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
    }
    bool up() const { return m_socket.state() == QAbstractSocket::ConnectedState; }
    QString localAddress() const { return m_socket.localAddress().toString(); }
    int send(const QString& command)
    {
        m_socket.write(QStringLiteral("C%1|%2\n").arg(++m_seq).arg(command).toUtf8());
        m_socket.flush();
        return m_seq;
    }
    // Takes in what has arrived, for `ms` at most; returns early on a line.
    void pump(int ms)
    {
        if (!m_socket.bytesAvailable()) { m_socket.waitForReadyRead(ms); }
        m_buffer += m_socket.readAll();
        for (qsizetype end; (end = m_buffer.indexOf('\n')) >= 0;) {
            const QString line = QString::fromUtf8(m_buffer.first(end)).trimmed();
            m_buffer.remove(0, end + 1);
            static const QRegularExpression reply(QStringLiteral("^R(\\d+)\\|([^|]*)\\|?(.*)$"));
            if (const auto match = reply.match(line); match.hasMatch()) {
                auto& entry = m_replies[match.capturedView(1).toInt()];
                entry.first = match.captured(2);
                entry.second += match.captured(3) + '\n';
            } else if (line.startsWith('S') && onStatus) {
                onStatus(line.section('|', 1));
            }
        }
    }
    void settle(int ms)
    {
        for (const qint64 end = nowMs() + ms; nowMs() < end;) { pump(int(std::min<qint64>(20, end - nowMs()))); }
    }
    std::pair<QString, QString> ask(const QString& command, int lingerMs = 0)
    {
        const int seq = send(command);
        for (const qint64 end = nowMs() + 3000; nowMs() < end && up() && !m_replies.contains(seq);) { pump(20); }
        need(m_replies.contains(seq), "no answer to: " + command);
        if (lingerMs) { settle(lingerMs); }   // the switch answers a list line by line
        const auto reply = m_replies.take(seq);
        return {reply.first, reply.second.trimmed()};
    }
    // The answer to an earlier send(), once it is here.
    std::optional<std::pair<QString, QString>> taken(int seq)
    {
        const auto it = m_replies.find(seq);
        if (it == m_replies.end()) { return {}; }
        const auto reply = *it;
        m_replies.erase(it);
        return reply;
    }
    QString must(const QString& command)
    {
        const auto [code, body] = ask(command);
        need(code.toInt(nullptr, 16) == 0, command + " refused: " + code + ' ' + body);
        return body;
    }

private:
    QTcpSocket m_socket;
    QByteArray m_buffer;
    QHash<int, std::pair<QString, QString>> m_replies;
    int m_seq{0};
};

// What to modulate. Made in the worker's thread, one block per request.
struct Audio {
    QString kind;
    double learnSec{0};       // of speech-like noise, before the tones
    std::vector<float> wav;
    qint64 at{0};
    unsigned seed{1};
    double low{0}, env{.5};

    void fill(FlexPdWorker::Audio& out)
    {
        for (float& x : out) {
            const double t = double(at) / FlexPdWorker::kRateHz;
            if (kind == "speech") {
                x = wav.empty() ? 0 : wav[size_t(at % qint64(wav.size()))];
            } else if (kind == "noise" || (kind == "tones" && t < learnSec)) {
                seed = seed * 1664525u + 1013904223u;
                low = .7 * low + .3 * ((seed >> 8) / 16777216. - .5);
                if (at % 2400 == 0) { env = .2 + .8 * ((seed >> 8) / 16777216.); }
                x = float(std::clamp(4 * env * low, -1., 1.));
            } else if (kind == "tone") {
                x = float(.35 * std::cos(2 * std::numbers::pi * 1000 * t));
            } else {
                x = float(.35 * (std::cos(2 * std::numbers::pi * 710 * t) + std::cos(2 * std::numbers::pi * 1900 * t)));
            }
            ++at;
        }
    }
};

class Station {
public:
    Station(const QJsonObject& plan, const QDir& out, bool transmit)
        : m_plan(plan), m_out(out), m_transmit(transmit) {}

    void note(const QString& event, QJsonObject data = {})
    {
        data["event"] = event;
        data["atMs"] = nowMs();
        data["utc"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        QFile log(m_out.filePath("log.jsonl"));
        if (log.open(QIODevice::Append)) { log.write(QJsonDocument(data).toJson(QJsonDocument::Compact) + '\n'); }
        std::cout << QJsonDocument(data).toJson(QJsonDocument::Compact).constData() << std::endl;
    }

    void connectRadio()
    {
        m_radio.onStatus = [this](const QString& line) { status(line); };
        m_radio.open(m_plan["radio"].toString(), 4992);
        for (const char* topic : {"client", "radio", "tx", "slice", "pan", "apd", "amplifier", "waveform",
                                  "usb_cable", "daxiq", "audio_stream"}) {
            m_radio.must(QStringLiteral("sub %1 all").arg(topic));
        }
        m_radio.settle(1200);
        const QString info = m_radio.must("info");
        note("radio", {{"info", info}, {"interlock", m_objects["interlock"].value("state")}});
        for (const QString& name : m_objects.keys()) {
            if (name.startsWith("amplifier ") || name == "transmit" || name == "radio" || name == "apd") {
                QJsonObject fields;
                for (auto it = m_objects[name].cbegin(); it != m_objects[name].cend(); ++it) { fields[it.key()] = it.value(); }
                note("status of " + name, fields);
            }
        }
        need(info.contains(m_plan["model"].toString()), "another radio model");
        need(m_objects["interlock"].value("state") == "RECEIVE"
                 && m_objects["interlock"].value("tx_client_handle").toUInt(nullptr, 16) == 0,
             "the radio is not idle");
        for (auto it = m_objects.cbegin(); it != m_objects.cend(); ++it) {
            need(!it.key().startsWith("slice ") || it->value("in_use") == "0", "somebody has a slice open");
            need(!it.key().startsWith("client ") || !it.key().endsWith(" connected"), "another client is connected");
        }
    }

    void openSession()
    {
        m_radio.must("client start_persistence off");
        m_radio.must("client gui");
        m_radio.must("client station AetherPD");
        m_radio.settle(500);
        m_mhz = m_plan["mhz"].toDouble();
        m_lower = m_plan["sideband"].toString() == "LSB";
        m_rate = m_plan["iqRate"].toInt(192000);
        const QHostAddress radio(m_plan["radio"].toString());
        m_worker.other = [this](auto data, qint64 at) { datagram(data, at); };
        m_worker.source = [this](FlexPdWorker::Audio& audio) { m_audio.fill(audio); };
        m_worker.sent = [this](const DesktopPd::SampleBlock& block) {
            const std::lock_guard lock(m_mutex);
            m_drive.insert(m_drive.end(), block.iq.begin(), block.iq.end());
        };
        const quint16 port = m_worker.open(radio, QHostAddress(m_radio.localAddress()),
                                           quint16(m_plan["iqPort"].toInt()));
        need(port != 0, "no UDP port");
        need(m_worker.configure({m_lower, -kOffsetHz, m_rate, m_transmit}), "worker");
        m_radio.must(QStringLiteral("client udpport %1").arg(port));
        readMeterList();
        m_radio.must("sub meter all");

        // The slice that transmits, and a second receiver on the sampler input.
        m_txPan = makePan();
        m_slice = sliceOn(m_txPan);
        m_radio.must(QStringLiteral("slice tune %1 %2 autopan=1").arg(m_slice).arg(m_mhz, 0, 'f', 6));
        m_radio.must(QStringLiteral("slice set %1 mode=%2").arg(m_slice).arg(m_lower ? "LSB" : "USB"));
        m_radio.must(QStringLiteral("slice set %1 rxant=ANT1 txant=ANT1").arg(m_slice));
        m_fbPan = makePan();
        const int spare = sliceOn(m_fbPan);
        m_radio.must(QStringLiteral("display pan set %1 rxant=%2").arg(m_fbPan, m_plan["sampler"].toString()));
        m_radio.must(QStringLiteral("display pan set %1 center=%2").arg(m_fbPan)
                         .arg(m_mhz + kOffsetHz / 1e6, 0, 'f', 6));
        m_radio.must(QStringLiteral("display pan set %1 rfgain=%2").arg(m_fbPan).arg(m_plan["rfGain"].toInt(0)));
        m_radio.must(QStringLiteral("slice remove %1").arg(spare));
        m_radio.must(QStringLiteral("display pan set %1 daxiq_channel=1").arg(m_fbPan));
        m_radio.settle(300);
        m_iq = m_radio.must("stream create type=dax_iq daxiq_channel=1").split(',').first().toUInt(nullptr, 16);
        m_radio.must(QStringLiteral("stream set 0x%1 daxiq_rate=%2").arg(m_iq.load(), 0, 16).arg(m_rate));
        m_radio.settle(1000);
        m_radio.must(QStringLiteral("display pan set %1 center=%2").arg(m_fbPan)
                         .arg(m_mhz + kOffsetHz / 1e6, 0, 'f', 6));
        m_radio.settle(200);
        // A panadapter is moved, not refused, when it does not fit. The radio tells
        // others about a new center, not the one who set it, so ask.
        m_radio.must("sub pan all");
        m_radio.settle(500);
        const Fields pan = m_objects["display pan " + m_fbPan];
        note("feedback", {{"rxant", pan.value("rxant")}, {"center", pan.value("center")},
                          {"rfgain", pan.value("rfgain")}, {"channel", pan.value("daxiq_channel")}});
        need(pan.value("rxant") == m_plan["sampler"].toString()
                 && std::abs(pan.value("center").toDouble() - m_mhz - kOffsetHz / 1e6) < 1e-6,
             "the sampler receiver is not where it was put");
    }

    void registerWaveform()
    {
        m_name = QStringLiteral("AetherPD%1").arg(QDateTime::currentSecsSinceEpoch() % 1000000);
        const Fields ids = fieldsOf(m_radio.must(QStringLiteral(
            "waveform create name=%1 mode=DPD underlying_mode=RAW version=0.0.1").arg(m_name)));
        m_worker.setStreams(ids.value("rx_stream_in_id").toUInt(nullptr, 16),
                            ids.value("tx_stream_in_id").toUInt(nullptr, 16));
        m_registered = true;
        if (m_transmit) { m_radio.must(QStringLiteral("waveform set %1 tx=1").arg(m_name)); }
        m_radio.must(QStringLiteral("waveform set %1 udpport=%2").arg(m_name).arg(m_plan["iqPort"].toInt()));
    }

    void setMode(const QString& mode)
    {
        m_radio.must(QStringLiteral("slice set %1 mode=%2").arg(m_slice).arg(mode));
        for (const qint64 end = nowMs() + 2000; nowMs() < end && sliceField("mode") != mode;) { m_radio.pump(20); }
        need(sliceField("mode") == mode, "the slice did not take mode " + mode);
    }

    void receive()
    {
        m_remote = m_radio.must("stream create type=remote_audio_rx compression=none").split(',').first()
                       .toUInt(nullptr, 16);
        const auto listen = [&](const QString& what) {
            m_radio.settle(700);
            reset();
            m_radio.settle(4000);
            const std::lock_guard lock(m_mutex);
            const auto worker = m_worker.status();
            QFile audio(m_out.filePath(QStringLiteral("audio%1.f32").arg(m_listened++)));
            if (audio.open(QIODevice::WriteOnly)) {
                audio.write(reinterpret_cast<const char*>(m_audioHeard.data()), qint64(m_audioHeard.size() * sizeof(float)));
            }
            note("receive", {{"what", what}, {"filterLo", sliceField("filter_lo")}, {"filterHi", sliceField("filter_hi")},
                             {"audioRms", std::sqrt(m_remoteSum / std::max<qint64>(1, m_remoteCount))},
                             {"audioPackets", m_remotePackets}, {"rxRequests", qint64(worker.rxPackets)},
                             {"iqPackets", m_iqPackets}, {"iqGaps", m_iqGaps}, {"iqWorstGapMs", m_iqWorstMs},
                             {"iqRms", std::sqrt(m_iqSum / std::max<qint64>(1, m_iqCount))}, {"iqPeak", m_iqPeak.load()},
                             {"sendErrors", qint64(worker.sendErrors)}});
        };
        listen("the radio's own sideband");
        registerWaveform();
        setMode("DPD");
        listen("RAW, answered here");
        for (const auto& [low, high] : {std::pair{300, 2700}, std::pair{-6000, 6000}}) {
            m_radio.must(QStringLiteral("filt %1 %2 %3").arg(m_slice).arg(low).arg(high));
            m_worker.setReceiveFilter(std::max(low, 50), high);   // the radio ignores the one above
            listen(QStringLiteral("RAW, filter set to %1 to %2").arg(low).arg(high));
        }
        // Another waveform of this client, as RADE V2 registers at connect.
        const QString second = m_name + "B";
        const auto [code, body] = m_radio.ask(
            QStringLiteral("waveform create name=%1 mode=DPDB underlying_mode=USB version=0.0.1").arg(second));
        note("second registration", {{"code", code}, {"reply", body}});
        if (code.toInt(nullptr, 16) == 0) {
            listen("with a second waveform registered");
            m_radio.must("waveform remove " + second);
            listen("after the second one was removed");
        }
        setMode(m_lower ? "LSB" : "USB");
    }

    // ── The station, before RF ─────────────────────────────────────────────
    void prepareStation()
    {
        m_switch.open(m_plan["antennaSwitch"].toString(), 9007);
        m_switch.settle(300);
        bool named = false;
        for (const QString& line : m_switch.ask("antenna list", 500).second.split('\n')) {
            named |= line.startsWith("antenna 5 ") && fieldsOf(line).value("name") == "Dummy";
        }
        need(named, "antenna 5 is not the dummy load");
        QString band;
        for (const QString& line : m_switch.ask("band list", 500).second.split('\n')) {
            const Fields f = fieldsOf(line);
            if (f.value("freq_start").toDouble() <= m_mhz && m_mhz <= f.value("freq_stop").toDouble()
                && f.value("freq_stop").toDouble() > 0) {
                band = line.section(' ', 1, 1);
            }
        }
        need(!band.isEmpty(), "the antenna switch has no such band");
        const Fields port = switchPort(1);
        need(!port.isEmpty() && port.value("tx") == "0", "antenna switch port 1");
        need(switchPort(2).value("rxant") != "5" && switchPort(2).value("txant") != "5", "port 2 has the dummy load");

        QJsonObject owed{{"radio", m_plan["radio"]}, {"antennaSwitch", m_plan["antennaSwitch"]},
            {"auto", port.value("auto")}, {"source", port.value("source")}, {"band", port.value("band")},
            {"rxant", port.value("rxant")}, {"txant", port.value("txant")},
            {"mhz", QString::number(m_mhz, 'f', 6)}, {"timeout", m_objects["interlock"].value("timeout")},
            {"rfpower", m_objects["transmit"].value("rfpower")},
            {"tunepower", m_objects["transmit"].value("tunepower")},
            {"max_power_level", m_objects["transmit"].value("max_power_level")},
            {"full_duplex", m_objects["radio"].value("full_duplex_enabled")}};
        for (const QString& name : owed.keys()) { need(!owed[name].toString().isEmpty(), "not known before: " + name); }
        QSaveFile file(m_out.filePath("owed.json"));
        need(file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(owed).toJson()) > 0 && file.commit(),
             "cannot write down what to restore");
        m_owed = true;
        note("before", owed);

        need(m_switch.ask(QStringLiteral("port set 1 auto=0 source=MANUAL band=%1 rxant=5 txant=5").arg(band)).first
                 .toInt(nullptr, 16) == 0, "the antenna switch refused");
        m_switch.settle(500);
        m_radio.must(QStringLiteral("transmit set max_power_level=%1").arg(kCeilingW));
        m_radio.must("radio set full_duplex_enabled=1");
        m_radio.must("transmit set rfpower=0");
        m_radio.must("transmit set tunepower=0");
        m_radio.must(QStringLiteral("slice set %1 tx=1").arg(m_slice));
        m_radio.settle(500);
    }

    Fields switchPort(int port)
    {
        const auto reply = m_switch.ask(QStringLiteral("port get %1").arg(port), 60);
        return reply.first.toInt(nullptr, 16) == 0 ? fieldsOf(reply.second) : Fields();
    }

    void pollWattmeter()
    {
        if (m_cable.isEmpty()) {
            for (auto it = m_objects.cbegin(); it != m_objects.cend(); ++it) {
                if (it.key().startsWith("usb_cable ") && it->value("name") == "LP-100A"
                    && it->value("plugged_in") == "1" && it->value("enable") == "1") {
                    m_cable = it.key().section(' ', 1, 1);
                }
            }
            need(!m_cable.isEmpty(), "no wattmeter");
        }
        m_wattBuffer.clear();
        m_wattAsked = nowMs();
        m_radio.send("usb_cable write " + m_cable + " base64 UA==");
    }

    // Everything that has to hold for RF, read now. Empty: all of it does.
    QString problem()
    {
        const Fields lock = m_objects["interlock"];
        const Fields tx = m_objects["transmit"];
        if (lock.value("timeout").toInt() != m_timeoutMs) { return "the radio's time limit is not set"; }
        if (tx.value("max_power_level").toInt() != kCeilingW) { return "the radio's power limit is not set"; }
        if (tx.value("rfpower").toInt() > kCeilingW) { return "power setting"; }
        if (m_objects["apd"].value("enable") != "0") { return "the radio's own predistortion is on"; }
        if (sliceField("txant") != "ANT1" || sliceField("tx") != "1" || sliceField("mode") != "DPD"
            || std::abs(sliceField("RF_frequency").toDouble() - m_mhz) > 1e-6) {
            return "the transmit slice changed";
        }
        bool standby = false, straight = false;
        for (auto it = m_objects.cbegin(); it != m_objects.cend(); ++it) {
            if (it.key().startsWith("amplifier ")) {
                if (it->value("model") == "PowerGeniusXL") { standby = it->value("state") == "STANDBY"; }
                if (it->value("model") == "TunerGeniusXL") {
                    straight = it->value("relayC1") == "0" && it->value("relayL") == "0"
                        && it->value("relayC2") == "0" && it->value("tuning") != "1";
                }
            }
            if (it.key().startsWith("slice ") && it->value("in_use") == "1" && it.key() != QStringLiteral("slice %1").arg(m_slice)) {
                return "another slice is open";
            }
            if (it.key().startsWith("client ") && it.key().endsWith(" connected")
                && it.key().section(' ', 1, 1).toUInt(nullptr, 16) != m_handle) {
                return "another client is connected";
            }
        }
        if (!m_handle) { return "this client's own handle is not known"; }
        if (!straight) { return "the tuner is not straight through"; }
        if (!standby) { return "the amplifier is not in standby"; }
        return {};
    }

    BenchExposure::Observation observe()
    {
        BenchExposure::Observation o;
        o.stampMs = std::min(m_wattStamp, m_switchStamp);
        o.port = m_switchOnDummy ? 5 : 0;
        o.exclusive = m_switchOnDummy;
        o.upperBoundW = kCeilingW;
        o.forwardW = std::max(m_watts, 0.);
        // Of what the meter cannot resolve there is nothing to say.
        o.swr = o.forwardW < .5 ? 1 : std::max(1., m_swr);
        const double rho = (o.swr - 1) / (o.swr + 1);
        o.reflectedW = o.forwardW * rho * rho;
        const QString wrong = problem();
        if (!wrong.isEmpty()) { m_wrong = wrong; }
        o.bypass = wrong.isEmpty();
        o.feedbackSafe = m_iqPeak.load() < .7;
        o.thermalSafe = m_paC.load() < 60;
        o.control = m_radio.up() && m_switch.up();
        o.watchdog = m_objects["interlock"].value("timeout").toInt() == m_timeoutMs;
        return o;
    }

    // Without waiting: while keyed, the radio's own words come first.
    void followSwitch(qint64 now)
    {
        m_switch.pump(0);
        if (!m_switchSeq[0] && now >= m_switchNext) {
            m_switchSeq[0] = m_switch.send("port get 1");
            m_switchSeq[1] = m_switch.send("port get 2");
            m_switchNext = now + 200;
            m_switchGot[0].reset();
            m_switchGot[1].reset();
        }
        for (int i = 0; i < 2; ++i) {
            if (m_switchSeq[i] && !m_switchGot[i]) { m_switchGot[i] = m_switch.taken(m_switchSeq[i]); }
        }
        if (m_switchGot[0] && m_switchGot[1]) {
            judgeSwitch(fieldsOf(m_switchGot[0]->second), fieldsOf(m_switchGot[1]->second));
            m_switchSeq = {};
        }
    }

    // The radio tells everybody but the one who set it.
    static QString duplexSeen(const QString& radio)
    {
        QString seen;
        Link other;
        other.onStatus = [&](const QString& line) {
            if (const Fields f = fieldsOf(line); line.startsWith("radio ") && f.contains("full_duplex_enabled")) {
                seen = f.value("full_duplex_enabled");
            }
        };
        other.open(radio, 4992);
        other.must("sub radio all");
        for (const qint64 end = nowMs() + 1500; nowMs() < end && seen.isEmpty();) { other.pump(20); }
        return seen;
    }

    void askSwitch()
    {
        const Fields one = switchPort(1);
        judgeSwitch(one, switchPort(2));
    }

    void judgeSwitch(const Fields& one, const Fields& two)
    {
        m_switchOnDummy = one.value("rxant") == "5" && one.value("txant") == "5" && one.value("auto") == "0"
            && one.value("inhibit") == "0" && !two.isEmpty() && two.value("rxant") != "5" && two.value("txant") != "5";
        m_switchTx = one.value("tx") == "1";
        m_switchStamp = nowMs();
    }

    void freshTelemetry()
    {
        pollWattmeter();
        for (const qint64 end = nowMs() + 600; nowMs() < end && m_wattStamp < m_wattAsked;) { m_radio.pump(10); }
        need(m_wattStamp >= m_wattAsked, "the wattmeter does not answer");
        askSwitch();
    }

    void key(int number, const QJsonObject& k, BenchExposure& exposure)
    {
        m_timeoutMs = k["timeoutMs"].toInt(9500);
        const bool provesTimeout = k["provesTimeout"].toBool();
        const double seconds = k["seconds"].toDouble();
        need(seconds > 0 && (provesTimeout || seconds * 1000 <= m_timeoutMs - kReserveMs), "key length");
        need(k["watts"].toInt() > 0 && k["watts"].toInt() <= kCeilingW, "key power");
        m_radio.must(QStringLiteral("interlock timeout=%1").arg(m_timeoutMs));
        m_radio.must(QStringLiteral("transmit set rfpower=%1").arg(k["watts"].toInt()));
        m_radio.must("sub amplifier all");
        m_radio.settle(400);
        need(m_objects["transmit"].value("rfpower").toInt() == k["watts"].toInt(), "the power setting did not take");
        if (k["relearn"].toBool()) { m_worker.forget(); }
        if (m_learn != k["learn"].toBool(true)) {
            m_learn = !m_learn;
            need(m_worker.configure({m_lower, -kOffsetHz, m_rate, m_learn}), "worker");
            m_radio.settle(100);
        }
        m_audio = {k["audio"].toString("tones"), k["learnSec"].toDouble(), {}, 0, unsigned(7 + number), 0, .5};
        if (m_audio.kind == "speech") { m_audio.wav = readWav(k["wav"].toString()); }
        // A new process gets no credit for the time before it.
        if (number > 1 || m_plan["coldEvidence"].toString().isEmpty()) { waitMs(30000 - (nowMs() - m_lastEnd) + 200); }
        need(duplexSeen(m_plan["radio"].toString()) == "1", "no full duplex");
        need(m_objects["interlock"].value("state") == "READY", "the interlock is not ready");
        reset();
        freshTelemetry();
        m_wrong.clear();
        const auto proof = observe();
        need(m_wrong.isEmpty(), m_wrong);
        need(m_watts < .1, "there is RF already");
        // Last of all: a journal without a key after it cannot be taken up again.
        if (const QString evidence = m_plan["coldEvidence"].toString(); number == 1 && !evidence.isEmpty()) {
            need(exposure.confirmCold(nowMs(), evidence, true), "the exposure journal does not start");
        }
        const BenchExposure::Limits limits{.durationMs = std::min(m_timeoutMs + 1500, 10000), .reserveMs = kReserveMs,
            .timeoutMs = m_timeoutMs, .maxAgeMs = kReserveMs, .frequencyHz = m_mhz * 1e6, .forwardW = kCeilingW,
            .reflectedW = 1, .swr = 1.5};
        need(!g_abort && exposure.begin(nowMs(), limits, proof, m_transmit), "the exposure journal refuses this key");

        m_states.clear();
        m_peakW = 0;
        m_worstSwr = 1;
        bool switchTx = false;
        FlexPdWorker::Status during;
        const qint64 start = nowMs();
        m_worker.key(quint64(++m_session));
        m_radio.send("xmit 1");
        qint64 onAt = 0, askedOff = 0, nextWatt = 0;
        bool unkeyed = false, clean = false;
        QString why;
        QJsonArray trace;
        while (true) {
            m_radio.pump(3);
            const qint64 now = nowMs();
            const QString state = m_objects["interlock"].value("state");
            if (state == "TRANSMITTING" && !onAt) { onAt = now; }
            // The radio wants the air back. Answering on holds it there.
            if (!unkeyed && (state == "UNKEY_REQUESTED" || (onAt && state != "TRANSMITTING"))) {
                clean = why.isEmpty() && state == "UNKEY_REQUESTED";
                m_worker.unkey(clean);
                unkeyed = true;
            }
            if (unkeyed && (state == "READY" || state == "RECEIVE")) { break; }
            if (now >= nextWatt && (m_wattStamp >= m_wattAsked || now - m_wattAsked > 300)) {
                pollWattmeter();
                nextWatt = now + 60;
                trace.append(QJsonArray{now - start, m_watts, m_swr, m_fwdW.load(), m_radioSwr.load(), m_paC.load()});
            }
            followSwitch(now);
            switchTx |= m_switchTx;
            if (!unkeyed) { during = m_worker.status(); }
            m_peakW = std::max(m_peakW, m_watts);
            if (m_watts >= .5) { m_worstSwr = std::max(m_worstSwr, m_swr); }
            if (!askedOff) {
                const bool over = exposure.poll(now, observe(), g_abort) == BenchExposure::State::StopRequested;
                const bool limit = exposure.remainingMs(now) == 0 && m_wrong.isEmpty() && !g_abort;
                const bool done = !provesTimeout && onAt && now - onAt >= seconds * 1000;
                const bool notOn = !onAt && now - start > 1500;
                // The journal stops looking once the time is up. This goes on.
                const auto seen = observe();
                const bool hazard = seen.forwardW > kCeilingW || seen.swr > 1.5 || !seen.exclusive || !seen.bypass
                    || !seen.feedbackSafe || !seen.thermalSafe || !seen.control || now - seen.stampMs > kReserveMs;
                const bool fault = g_abort || hazard || (over && !limit);
                if (fault) {
                    why = !m_wrong.isEmpty() ? m_wrong
                        : QStringLiteral("%1 W, SWR %2, route %3, feedback %4, PA %5 C, readings %6 ms old%7")
                              .arg(seen.forwardW).arg(seen.swr).arg(seen.port).arg(m_iqPeak.load()).arg(m_paC.load())
                              .arg(now - seen.stampMs).arg(g_abort ? ", aborted" : "");
                }
                if (notOn) { why = "the radio did not transmit"; }
                if (done || fault || notOn || (over && !provesTimeout)
                    || (provesTimeout && now - start > m_timeoutMs + 400)) {
                    if (provesTimeout && why.isEmpty()) { why = "the radio's time limit did not work"; }
                    if (!why.isEmpty()) { m_worker.unkey(false); unkeyed = true; }
                    m_radio.send("xmit 0");
                    askedOff = now;
                }
            } else {
                if (!unkeyed && now - askedOff > 150) { m_worker.unkey(false); unkeyed = true; }
                if (now - askedOff > 1000 && now - askedOff < 1010) {
                    m_radio.send("xmit 0");
                    m_radio.send(QStringLiteral("slice set %1 mode=USB").arg(m_slice));
                }
                if (now - askedOff > 4000) { why += " / the radio did not go back to receive"; break; }
            }
        }
        const qint64 ended = nowMs();
        // No more power at the wattmeter: that is what ends the exposure.
        bool silent = false;
        for (int i = 0; i < 20 && !silent; ++i) { freshTelemetry(); silent = m_watts < .1; }
        if (exposure.state() == BenchExposure::State::Monitoring) { exposure.poll(nowMs(), observe(), true); }
        const bool counted = exposure.ceased(nowMs(), silent);
        m_lastEnd = nowMs();
        m_radio.settle(200);
        const auto w = m_worker.status();
        const QString stem = QStringLiteral("key%1").arg(number, 2, 10, QLatin1Char('0'));
        save(stem);
        QJsonArray states;
        for (const auto& [at, text] : m_states) { states.append(QJsonArray{at - start, text}); }
        note("key", {{"number", number}, {"plan", k}, {"onMs", onAt ? ended - onAt : 0}, {"counted", counted},
            {"clean", clean}, {"why", why}, {"peakW", m_peakW}, {"worstSwr", m_worstSwr}, {"paC", m_paC.load()},
            {"switchTx", switchTx}, {"exposureMs", exposure.exposureMs()}, {"states", states}, {"trace", trace},
            {"pd", QJsonObject{{"state", int(during.pd.state)}, {"delay", during.pd.delay},
                {"coherence", during.pd.coherence}, {"residual", during.pd.residual}, {"fits", int(during.pd.fits)},
                {"rejected", int(during.pd.rejected)}, {"held", during.pd.held}, {"relearned", during.pd.relearned},
                {"peakFeedback", during.pd.peakFeedback}}},
            {"answered", qint64(w.txPackets)}, {"empty", qint64(w.emptyBlocks)}, {"sendErrors", qint64(w.sendErrors)},
            {"worstAnswerMs", w.worstAnswerMs}, {"worstRequestGapMs", w.worstGapMs}, {"peakDrive", w.peakDrive},
            {"iqGaps", m_iqGaps}, {"iqPeak", m_iqPeak.load()}});
        need(why.isEmpty() && counted && silent, why.isEmpty() ? QStringLiteral("the key did not end as planned") : why);
    }

    void run()
    {
        connectRadio();
        openSession();
        if (!m_transmit) {
            receive();
            return;
        }
        const QJsonArray keys = m_plan["keys"].toArray();
        need(!keys.isEmpty() && keys.size() <= 12, "no keys in the plan");
        need(QDateTime::fromString(m_plan["notAfter"].toString(), Qt::ISODate) > QDateTime::currentDateTimeUtc(),
             "the plan has run out");
        BenchExposure exposure(m_plan["journal"].toString(), nowMs());
        m_lastEnd = nowMs();
        prepareStation();
        registerWaveform();
        setMode("DPD");
        freshTelemetry();
        note("plan", {{"keys", keys}, {"usedMs", exposure.exposureMs()}});
        for (int i = 0; i < keys.size(); ++i) { key(i + 1, keys[i].toObject(), exposure); }
    }

    void finish()
    {
        m_worker.unkey(false);
        try {
            if (m_slice >= 0 && m_radio.up()) { m_radio.ask("xmit 0"); }
            if (m_registered) {
                m_radio.ask(QStringLiteral("slice set %1 mode=%2").arg(m_slice).arg(m_lower ? "LSB" : "USB"));
                m_radio.ask("waveform remove " + m_name);
            }
            for (const quint32 id : {m_remote.load(), m_iq.load()}) {
                if (id) { m_radio.ask(QStringLiteral("stream remove 0x%1").arg(id, 0, 16)); }
            }
        } catch (const Stop& stop) { note("cleanup", {{"why", stop.why}}); }
        m_worker.close();
        if (m_owed) {
            try {
                for (const qint64 end = nowMs() + 3000; nowMs() < end && m_objects["interlock"].value("state") != "READY"
                     && m_objects["interlock"].value("state") != "RECEIVE";) { m_radio.pump(20); }
                freshTelemetry();
                need(m_watts < .1, "RF is still there");
                restore(m_out.filePath("owed.json"), &m_radio);
            } catch (const Stop& stop) { note("NOT RESTORED", {{"why", stop.why}}); }
        }
        try {
            for (const QString& pan : {m_fbPan, m_txPan}) {
                if (!pan.isEmpty()) { m_radio.ask("display pan remove " + pan); }
            }
            m_radio.settle(500);
        } catch (const Stop& stop) { note("cleanup", {{"why", stop.why}}); }
    }

    void restore(const QString& path, Link* radio)
    {
        QFile file(path);
        need(file.open(QIODevice::ReadOnly), "no record of what to restore");
        const QJsonObject owed = QJsonDocument::fromJson(file.readAll()).object();
        Link own;
        if (!radio) {
            radio = &own;
            radio->onStatus = [this](const QString& line) { status(line); };
            radio->open(owed["radio"].toString(), 4992);
            radio->must("sub tx all");
            radio->settle(500);
            const QString state = m_objects["interlock"].value("state");
            need(state == "RECEIVE" || state == "READY", "the radio is transmitting");
        }
        if (radio == &own) {
            // The power settings belong to a band, and take a slice on it to set.
            radio->must("client start_persistence off");
            radio->must("client gui");
            radio->must("sub slice all");
            const QString pan = radio->must("display panafall create x=100 y=100").split(',').first();
            radio->settle(700);
            m_slice = sliceOn(pan.startsWith("0x") ? pan : "0x" + pan);
            radio->must(QStringLiteral("slice tune %1 %2").arg(m_slice).arg(owed["mhz"].toString()));
            radio->must(QStringLiteral("slice set %1 tx=1").arg(m_slice));
            radio->settle(500);
        }
        QStringList failed;
        const auto put = [&](Link& link, const QString& command) {
            try {
                const auto [code, body] = link.ask(command);
                if (code.toInt(nullptr, 16) != 0) { failed += command + ' ' + code; }
            } catch (const Stop& stop) { failed += stop.why; }
        };
        put(*radio, "interlock timeout=" + owed["timeout"].toString());
        // The limit before the powers under it.
        put(*radio, "transmit set max_power_level=" + owed["max_power_level"].toString());
        put(*radio, "transmit set rfpower=" + owed["rfpower"].toString());
        put(*radio, "transmit set tunepower=" + owed["tunepower"].toString());
        put(*radio, "radio set full_duplex_enabled=" + owed["full_duplex"].toString());
        Link ag;
        ag.open(owed["antennaSwitch"].toString(), 9007);
        ag.settle(300);
        // The antennas first: taking up a source does not change them back.
        put(ag, QStringLiteral("port set 1 auto=0 source=MANUAL band=%1 rxant=%2 txant=%3").arg(
            owed["band"].toString(), owed["rxant"].toString(), owed["txant"].toString()));
        put(ag, owed["auto"].toString() == "1" ? QStringLiteral("port set 1 auto=1 source=AUTO")
                                               : "port set 1 auto=0 source=" + owed["source"].toString());
        ag.settle(300);
        radio->settle(400);
        const QString duplex = duplexSeen(owed["radio"].toString());
        if (duplex != owed["full_duplex"].toString()) { failed += "full duplex is " + duplex; }
        const QString port = ag.ask("port get 1", 60).second;
        note("restored", {{"port", port}, {"timeout", m_objects["interlock"].value("timeout")},
            {"rfpower", m_objects["transmit"].value("rfpower")},
            {"max_power_level", m_objects["transmit"].value("max_power_level")},
            {"full_duplex", duplex}, {"failed", failed.join("; ")}});
        need(failed.isEmpty(), "not all of it was restored");
    }

private:
    static constexpr double kOffsetHz = 5000;   // the sampler receiver's center above the carrier
    static constexpr int kCeilingW = 10;
    static constexpr int kReserveMs = 700;

    void waitMs(qint64 ms)
    {
        for (const qint64 end = nowMs() + ms; nowMs() < end;) {
            need(!g_abort && m_radio.up(), "stopped while waiting");
            m_radio.pump(50);
        }
    }

    QString sliceField(const QString& name) { return m_objects[QStringLiteral("slice %1").arg(m_slice)].value(name); }

    QString makePan()
    {
        const QString id = m_radio.must("display panafall create x=100 y=100").split(',').first();
        m_radio.settle(700);
        return QStringLiteral("0x%1").arg(id.toUInt(nullptr, 16), 8, 16, QLatin1Char('0')).toUpper().replace("0X", "0x");
    }

    int sliceOn(const QString& pan)
    {
        for (auto it = m_objects.cbegin(); it != m_objects.cend(); ++it) {
            if (it.key().startsWith("slice ") && it->value("in_use") == "1"
                && it->value("pan").compare(pan, Qt::CaseInsensitive) == 0) {
                return it.key().section(' ', 1, 1).toInt();
            }
        }
        throw Stop{"no slice on the new panadapter"};
    }

    void status(const QString& line)
    {
        QStringList words = line.split(' ', Qt::SkipEmptyParts);
        QStringList object;
        while (!words.isEmpty() && !words.first().contains('=')) { object += words.takeFirst(); }
        QString name = object.join(' ');
        // "interlock band 5 ..." and "apd sampler ..." stay objects of their own.
        if (name.startsWith("usb_cable ") && line.contains("data:base64=")) {
            m_wattBuffer += QByteArray::fromBase64(line.section("data:base64=", 1).section(' ', 0, 0).toLatin1());
            const auto row = m_wattBuffer.split(',');
            if (m_wattBuffer.startsWith(';') && row.size() == 9 && m_wattBuffer.size() >= 43) {
                bool ok = false, ok2 = false;
                const double watts = row[0].mid(1).toDouble(&ok);
                const double swr = row[8].trimmed().toDouble(&ok2);
                if (ok && ok2) { m_watts = watts; m_swr = swr; m_wattStamp = nowMs(); }
            }
            return;
        }
        if (name.startsWith("client ") && name.contains("disconnected")) {
            m_objects.remove(name.section(' ', 0, 1) + " connected");
            return;
        }
        Fields& fields = m_objects[name];
        const Fields news = fieldsOf(words.join(' '));
        for (auto it = news.cbegin(); it != news.cend(); ++it) { fields[it.key()] = it.value(); }
        if (name == "interlock" && news.contains("state")) {
            m_states.emplace_back(nowMs(), news.value("state") + ' ' + news.value("reason") + ' ' + news.value("source"));
        }
        if (name.startsWith("client ") && name.endsWith(" connected") && news.value("station") == "AetherPD") {
            m_handle = name.section(' ', 1, 1).toUInt(nullptr, 16);
        }
    }

    void readMeterList()
    {
        QHash<int, QString> names;
        for (const QString& item : m_radio.must("meter list").split('#')) {
            if (item.contains(".nam=")) { names[item.section('.', 0, 0).toInt()] = item.section('=', 1); }
        }
        for (auto it = names.cbegin(); it != names.cend(); ++it) {
            if (*it == "FWDPWR") { m_fwdId = it.key(); }
            if (*it == "SWR") { m_swrId = it.key(); }
            if (*it == "PATEMP") { m_paId = it.key(); }
        }
    }

    // ── The worker's thread ────────────────────────────────────────────────
    void datagram(std::span<const unsigned char> data, qint64 arrivalNs)
    {
        FlexWaveformStream::VitaHeader h;
        if (!FlexWaveformStream::parseHeader(reinterpret_cast<const char*>(data.data()), int(data.size()), h)) { return; }
        const unsigned char* p = data.data() + h.payloadOffset;
        if (h.packetClass == 0x8002) {
            for (int i = 0; i + 4 <= h.payloadBytes; i += 4) {
                const int id = qFromBigEndian<quint16>(p + i);
                const int raw = qFromBigEndian<qint16>(p + i + 2);
                if (id == m_fwdId) { m_fwdW = std::pow(10, (raw / 128. - 30) / 10); }
                if (id == m_swrId) { m_radioSwr = raw / 128.; }
                if (id == m_paId) { m_paC = raw / 64.; }
            }
            return;
        }
        if (m_iq && h.streamId == m_iq) {
            const int pairs = h.payloadBytes / 8;
            std::vector<float> iq(size_t(pairs) * 2);
            for (size_t i = 0; i < iq.size(); ++i) { iq[i] = std::bit_cast<float>(qFromLittleEndian<quint32>(p + i * 4)); }
            const bool gap = m_iqLast >= 0 && h.packetCount != ((m_iqLast + 1) & 15);
            m_iqLast = h.packetCount;
            m_worker.submitFeedback(iq, kFullScale, gap);
            const std::lock_guard lock(m_mutex);
            ++m_iqPackets;
            m_iqGaps += gap;
            if (m_iqAt) { m_iqWorstMs = std::max(m_iqWorstMs, double(arrivalNs - m_iqAt) / 1e6); }
            m_iqAt = arrivalNs;
            double peak = m_iqPeak;
            for (size_t i = 0; i < iq.size(); i += 2) {
                const double power = (double(iq[i]) * iq[i] + double(iq[i + 1]) * iq[i + 1]) / (kFullScale * kFullScale);
                m_iqSum += power;
                peak = std::max(peak, std::sqrt(power));
            }
            m_iqPeak = peak;
            m_iqCount += pairs;
            if (m_transmit && m_heard.size() < size_t(m_rate) * 2 * 14) { m_heard.insert(m_heard.end(), iq.begin(), iq.end()); }
        } else if (m_remote && h.streamId == m_remote) {
            const std::lock_guard lock(m_mutex);
            ++m_remotePackets;
            for (int i = 0; i + 4 <= h.payloadBytes; i += 4) {
                const double x = std::bit_cast<float>(qFromBigEndian<quint32>(p + i));
                m_remoteSum += x * x;
                if (!m_transmit && i % 8 == 0) { m_audioHeard.push_back(float(x)); }
                ++m_remoteCount;
            }
        }
    }

    void reset()
    {
        const std::lock_guard lock(m_mutex);
        m_iqPackets = m_iqGaps = m_iqCount = m_remotePackets = m_remoteCount = 0;
        m_iqWorstMs = m_iqSum = m_remoteSum = 0;
        m_iqPeak = 0;
        m_iqAt = 0;
        m_heard.clear();
        m_drive.clear();
        m_audioHeard.clear();
        if (m_transmit) {   // not while the radio waits for an answer
            m_heard.reserve(size_t(m_rate) * 2 * 14);
            m_drive.reserve(FlexPdWorker::kRateHz * 14);
        }
    }

    void save(const QString& stem)
    {
        const std::lock_guard lock(m_mutex);
        const auto write = [&](const QString& name, const void* data, size_t bytes) {
            QFile file(m_out.filePath(name));
            if (file.open(QIODevice::WriteOnly)) { file.write(static_cast<const char*>(data), qint64(bytes)); }
        };
        write(stem + "-heard.cf32", m_heard.data(), m_heard.size() * sizeof(float));
        write(stem + "-drive.cf32", m_drive.data(), m_drive.size() * sizeof(m_drive[0]));
    }

    static std::vector<float> readWav(const QString& path)
    {
        QFile file(path);
        need(file.open(QIODevice::ReadOnly), "no speech file");
        const QByteArray data = file.readAll();
        need(data.size() > 44 && data.startsWith("RIFF") && qFromLittleEndian<quint16>(data.constData() + 22) == 1
                 && qFromLittleEndian<quint32>(data.constData() + 24) == 24000
                 && qFromLittleEndian<quint16>(data.constData() + 34) == 16, "speech has to be 24 kHz mono, 16 bit");
        std::vector<float> out;
        for (qsizetype i = 44; i + 2 <= data.size(); i += 2) {
            out.push_back(float(qFromLittleEndian<qint16>(data.constData() + i) / 32768.));
        }
        return out;
    }

    static constexpr double kFullScale = 32768;

    QJsonObject m_plan;
    QDir m_out;
    bool m_transmit;
    Link m_radio, m_switch;
    QHash<QString, Fields> m_objects;
    std::deque<std::pair<qint64, QString>> m_states;
    quint32 m_handle{0};
    QString m_txPan, m_fbPan, m_name, m_cable, m_wrong;
    int m_slice{-1};
    double m_mhz{0};
    bool m_lower{false}, m_registered{false}, m_owed{false}, m_learn{true};
    int m_rate{192000}, m_timeoutMs{0}, m_session{0};
    qint64 m_lastEnd{0};

    QByteArray m_wattBuffer;
    double m_watts{-1}, m_swr{1}, m_peakW{0}, m_worstSwr{1};
    qint64 m_wattAsked{0}, m_wattStamp{0}, m_switchStamp{0};
    bool m_switchOnDummy{false}, m_switchTx{false};
    std::array<int, 2> m_switchSeq{};
    std::array<std::optional<std::pair<QString, QString>>, 2> m_switchGot;
    qint64 m_switchNext{0};

    std::mutex m_mutex;
    std::atomic<quint32> m_iq{0}, m_remote{0};
    std::atomic<double> m_fwdW{0}, m_radioSwr{1}, m_paC{100}, m_iqPeak{0};
    int m_fwdId{-1}, m_swrId{-1}, m_paId{-1}, m_iqLast{-1};
    qint64 m_iqPackets{0}, m_iqGaps{0}, m_iqCount{0}, m_remotePackets{0}, m_remoteCount{0}, m_iqAt{0};
    double m_iqWorstMs{0}, m_iqSum{0}, m_remoteSum{0};
    std::vector<float> m_heard, m_audioHeard;
    int m_listened{0};
    std::vector<std::complex<float>> m_drive;
    Audio m_audio;
    FlexPdWorker m_worker;   // last: its thread uses the rest
};
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();
    for (const int signal : {SIGINT, SIGTERM, SIGHUP}) { std::signal(signal, [](int) { g_abort = 1; }); }
    if (args.size() == 3 && args[1] == "--restore") {
        Station station({}, QFileInfo(args[2]).absoluteDir(), false);
        try {
            station.restore(args[2], nullptr);
        } catch (const Stop& stop) {
            std::cerr << stop.why.toStdString() << std::endl;
            return 1;
        }
        return 0;
    }
    if (args.size() < 3 || args.size() > 4 || (args.size() == 4 && args[3] != "--transmit")) {
        std::cerr << "aetherpd_station PLAN.json OUT_DIR [--transmit] | --restore owed.json" << std::endl;
        return 2;
    }
    QFile file(args[1]);
    if (!file.open(QIODevice::ReadOnly) || !QDir().mkpath(args[2])) { return 2; }
    Station station(QJsonDocument::fromJson(file.readAll()).object(), QDir(args[2]), args.size() == 4);
    int result = 0;
    try {
        station.run();
    } catch (const Stop& stop) {
        station.note("STOPPED", {{"why", stop.why}});
        result = 1;
    }
    station.finish();
    return result;
}
