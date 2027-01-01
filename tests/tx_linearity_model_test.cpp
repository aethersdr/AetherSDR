// The linearity check through RadioModel, the DAX IQ path and TxController.
// Socket-free: the radio is a recorder that answers the tune command.
#include "TestSettingsProfile.h"
#include "TxLinearityReplay.h"

#include "core/AppSettings.h"
#include "core/PgxlConnection.h"
#include "core/TgxlConnection.h"
#include "core/TxLinearitySettings.h"

#include "models/TunerModel.h"
#include "models/TxController.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>

#include <cstdio>

namespace AetherSDR {
struct PeripheralConnectionTestAccess {
    static void open(auto& link, const QByteArray& version)
    {
        link.m_connectTransport = [](const QString&, quint16) {};
        link.m_commandWriter = [](const QByteArray&) {};
        link.onConnected();
        link.processBytes(version);
    }
    static void receive(auto& link, const QByteArray& bytes) { link.processBytes(bytes); }
    static void close(auto& link) { link.onDisconnected(); }
};
} // namespace AetherSDR

using namespace AetherSDR;
using namespace txlin_test;
using State = TxLinearityModel::TestState;

namespace {
int failures = 0;
void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}
void near(double got, double want, double tolerance, const char* what)
{
    const bool ok = std::abs(got - want) <= tolerance;
    std::printf("[%s] %s: %.2f, expected %.2f +/- %.2f\n", ok ? "PASS" : "FAIL", what, got, want, tolerance);
    failures += !ok;
}
using Samples = TxLinearityReplay::Samples;
constexpr double kRate = TxLinearityReplay::kRate;
constexpr double kCarrier = TxLinearityReplay::kCarrierHz;

Samples voice(double seconds, double sigma = 2e-5)
{
    Samples x = voiceLike(std::size_t(seconds * kRate), kRate, kCarrier + 300.0, kCarrier + 2700.0, 0.2, 3);
    addNoise(x, sigma, 4);
    return x;
}
Samples tones(double seconds, const MemoryPolynomialPa& pa, double amplitude = 0.4)
{
    Samples x = pa.apply(twoTone(std::size_t(seconds * kRate), kRate, kCarrier + 710.0, kCarrier + 1900.0, amplitude));
    addNoise(x, 2e-5, 5);
    return x;
}
const MemoryPolynomialPa kPa(1.0, -0.12, 0.0);

txlin::ImdProduct imd3(const txlin::LinearityResult& r)
{
    for (const txlin::ImdProduct& p : r.products) {
        if (p.order == 3 && p.upper) { return p; }
    }
    return {};
}

bool silentWire(const TxLinearityReplay& r) { return r.txCommands.isEmpty() && r.backend->writes.empty(); }

struct Shown : TxLinearityReplay {
    QObject view;
    Shown() { model.setViewVisible(&view, true); }
    ~Shown() { model.setViewVisible(&view, false); }
    bool ready()
    {
        if (!connectFeedback()) { return false; }
        play(noise(0.3));
        return model.diagnostic().state == State::Ready;
    }
};

void liveNeverKeys()
{
    Shown r;
    r.key(true);
    for (int i = 0; i < 30; ++i) { r.frame(); }
    check(r.model.live().state == txlin::LiveState::Unavailable && r.model.live().source == txlin::LiveSource::None
              && !r.model.live().reason.empty(), "without a sample from the radio nothing is measured, and it says so");
    r.key(false);
    check(silentWire(r), "and nothing was written to the radio");

    check(r.connectFeedback(), "one click sets the feedback up");
    const QStringList setup = r.backend->commands();
    check(std::none_of(setup.begin(), setup.end(), [](const QString& c) {
              return c.contains(QLatin1String("xmit")) || c.contains(QLatin1String("tune")) || c.contains(QLatin1String("full_duplex"))
                  || c.contains(QLatin1String("rxant")) || c.contains(QLatin1String("txant"));
          }) && r.txCommands.isEmpty(), "and touches no key, no full duplex and no antenna");
    r.clear();
    r.play(TxLinearityReplay::noise(2.5));
    r.key(true);
    r.play(voice(8.0));
    check(r.model.live().state == txlin::LiveState::Valid
              && r.model.live().source == txlin::LiveSource::RadioOutput, "with feedback the radio's output is measured");
    near(r.model.live().occupiedHz(), 2376.0, 60.0, "its bandwidth");
    r.key(false);
    r.play(TxLinearityReplay::noise(1.0));
    check(r.model.live().state == txlin::LiveState::Held, "the last over stays readable");
    check(silentWire(r), "a whole live over wrote nothing to the radio");
}

// Opening the check is enough: the radio's output is heard without a click.
void feedbackStartsByItself()
{
    const auto asked = [](const TxLinearityReplay& r) {
        const QStringList sent = r.backend->commands();
        return std::count_if(sent.begin(), sent.end(), [](const QString& c) {
            return c.startsWith(QLatin1String("stream create type=dax_iq"));
        });
    };
    using Feedback = TxLinearityModel::FeedbackState;
    QObject view;
    {
        TxLinearityReplay r(true, true);
        check(asked(r) == 0, "nothing is asked for while no view is open");
        r.model.setViewVisible(&view, true);
        check(asked(r) == 1 && r.model.feedbackPanId() == r.pan, "opening the check starts the feedback");
        const QStringList sent = r.backend->commands();
        check(r.txCommands.isEmpty() && std::none_of(sent.begin(), sent.end(), [](const QString& c) {
                  return c.contains(QLatin1String("xmit")) || c.contains(QLatin1String("tune"))
                      || c.contains(QLatin1String("full_duplex")) || c.contains(QLatin1String("ant"));
              }), "and touches no key, no full duplex and no antenna");
        r.answerStream(0x120);
        r.play(TxLinearityReplay::noise(0.3));
        check(r.model.feedback().state == Feedback::Connected, "and it is heard");
        // Audio only stays audio only.
        r.model.disconnectFeedback();
        r.clear();
        r.model.setViewVisible(&view, false);
        r.model.setViewVisible(&view, true);
        check(asked(r) == 0 && r.model.feedback().state == Feedback::NotSetUp,
              "the operator who chose audio only is not overruled");
        check(r.model.connectFeedback(r.pan) && asked(r) == 1, "until they ask for the radio again");
        r.model.setViewVisible(&view, false);
    }
    {
        TxLinearityReplay r(true, true);
        r.status(QStringLiteral("display pan %1").arg(r.pan), {{"rxant", "RX_A"}});
        r.clear();
        r.model.setViewVisible(&view, true);
        check(asked(r) == 0, "a panadapter on another antenna is the operator's to choose");
        r.model.setViewVisible(&view, false);
    }
    {
        TxLinearityReplay r(true, true);
        r.key(true);
        r.clear();
        r.model.setViewVisible(&view, true);
        check(asked(r) == 0, "nothing is changed in the middle of a transmission");
        r.key(false);
        check(asked(r) == 1, "it starts after it");
        r.model.setViewVisible(&view, false);
    }
    {
        // A refusal is not asked again and again.
        TxLinearityReplay r(true, true);
        r.model.setViewVisible(&view, true);
        r.answerStream(0x120);
        r.remove(r.pan);
        r.clear();
        r.publish(r.pan);
        r.status(QStringLiteral("display pan %1").arg(r.pan), {{"rxant", "ANT1"}});
        r.transmitStatus(QStringLiteral("transmit"), {{"rfpower", "40"}});
        check(asked(r) == 0, "lost feedback is not taken again by itself");
        r.model.setViewVisible(&view, false);
    }
}

// Transmitting on one antenna and listening on another, as with an amplifier's
// sample: one receiver in full duplex, given back afterwards.
void anotherInput()
{
    using Feedback = TxLinearityModel::FeedbackState;
    QObject view;
    TxLinearityReplay r(true, true);
    // The radio answers the stream requests in the order they came.
    std::size_t answered = 0;
    quint32 nextStream = 0x200;
    const auto streams = [&] {
        for (; answered < r.backend->writes.size(); ++answered) {
            const QString command = r.backend->writes[answered].command;
            if (command.startsWith(QLatin1String("stream create type=dax_iq"))) {
                const quint32 id = ++nextStream;
                r.channel = command.section(QStringLiteral("daxiq_channel="), 1).section(QLatin1Char(' '), 0, 0).toInt();
                r.streamId = id;
                r.backend->answer(answered, {RadioControlReply::Kind::Accepted, 0, QStringLiteral("0x%1").arg(id, 0, 16)});
                r.report(r.pan, int(kRate));
            } else if (command.startsWith(QLatin1String("stream remove"))) {
                r.radio.daxIqModel().handleStreamRemoved(command.section(QLatin1Char(' '), 2, 2).toUInt(nullptr, 0));
            }
            QCoreApplication::sendPostedEvents();
        }
    };
    const auto next = [&] { streams(); r.clear(); answered = 0; };
    const auto antenna = [&](const QString& a) {
        r.status(QStringLiteral("display pan %1").arg(r.pan), {{"rxant", a}});
        QCoreApplication::sendPostedEvents();
        streams();
    };
    const auto sent = [&](const QString& part) {
        const QStringList all = r.backend->commands();
        return std::any_of(all.begin(), all.end(), [&](const QString& c) { return c.contains(part); });
    };
    const auto duplexAnswered = [&](bool on) {
        for (std::size_t i = r.backend->writes.size(); i-- > 0;) {
            if (r.backend->writes[i].command == QStringLiteral("radio set full_duplex_enabled=%1").arg(int(on))) {
                r.backend->answer(i);
                QCoreApplication::sendPostedEvents();
                return true;
            }
        }
        return false;
    };
    const auto overdue = [&](const char* name) {   // its time passes, if it runs
        auto* timer = r.model.findChild<QTimer*>(QLatin1String(name));
        if (!timer || !timer->isActive()) { return false; }
        timer->stop();
        QMetaObject::invokeMethod(timer, "timeout");
        QCoreApplication::sendPostedEvents();
        return true;
    };
    const auto stored = [&] { return TxLinearitySettings::owedReceiver(r.radio.settingsScope()); };
    SliceModel* slice = r.radio.txSlice();
    const auto back = [&](const char* what) {
        const bool asked = sent(QStringLiteral("rxant=ANT1")) && duplexAnswered(false) && !slice->audioMute();
        antenna(QStringLiteral("ANT1"));
        check(asked && stored().isEmpty(), what);
    };
    const auto borrow = [&] {
        next();
        const bool ok = r.model.chooseFeedbackInput(QStringLiteral("RX_A")) && duplexAnswered(true);
        antenna(QStringLiteral("RX_A"));
        return ok && r.model.feedbackPanId() == r.pan && r.model.feedbackInput() == QLatin1String("RX_A");
    };

    r.status(QStringLiteral("display pan %1").arg(r.pan), {{"ant_list", "ANT1,ANT2,RX_A,RX_B"}});
    r.status(QStringLiteral("slice 0"), {{"tx_ant_list", "ANT1,ANT2"}});
    r.model.setViewVisible(&view, true);
    streams();
    QStringList inputs;
    for (const auto& c : r.model.feedbackChoices()) { inputs << c.antenna; }
    check(inputs == QStringList({"ANT1", "ANT2", "RX_A", "RX_B"}), "every receive input of the radio can be chosen");
    check(!r.radio.fullDuplexEnabled() && !slice->audioMute(), "the transmit antenna needs no full duplex");

    next();
    check(r.model.chooseFeedbackInput(QStringLiteral("RX_A")), "another input");
    check(sent(QStringLiteral("%1 rxant=RX_A").arg(r.pan)) && duplexAnswered(true) && r.radio.fullDuplexEnabled(),
          "moves the operator's own receiver there, in full duplex");
    check(!sent(QStringLiteral("create type=dax_iq")) && r.model.feedback().state == Feedback::Connecting, "and waits for it to arrive");
    antenna(QStringLiteral("RX_A"));
    check(!sent(QStringLiteral("panafall create")) && !sent(QStringLiteral("panadapter create")), "without a second panadapter");
    check(slice->audioMute() && !stored().isEmpty(), "the operator does not hear themselves, and what is owed is on disk");
    check(!sent(QStringLiteral("txant")) && r.txCommands.isEmpty() && slice->txAntenna() == QLatin1String("ANT1"),
          "transmitting stays on ANT1, and nothing is keyed");
    check(r.model.feedbackPanId() == r.pan && r.model.feedbackInput() == QLatin1String("RX_A"), "it becomes the feedback");

    next();
    r.model.chooseFeedbackInput(QStringLiteral("RX_B"));
    check(sent(QStringLiteral("rxant=RX_B")) && !sent(QStringLiteral("rxant=ANT1")) && !sent(QStringLiteral("full_duplex")),
          "from one input to the next directly");
    antenna(QStringLiteral("RX_B"));
    next();
    r.model.disconnectFeedback();
    back("None gives antenna, full duplex and audio back");

    check(borrow(), "chosen again");
    next();
    r.model.chooseFeedbackInput(QStringLiteral("ANT1"));
    back("so does the transmit antenna");
    check(r.model.feedbackInput() == QLatin1String("ANT1") && r.model.feedbackPanId() == r.pan, "which is then heard");

    check(borrow(), "chosen again");
    r.key(true);
    next();
    r.model.setViewVisible(&view, false);
    check(!sent(QStringLiteral("rxant")) && !sent(QStringLiteral("full_duplex")), "closing the tab on the air changes nothing yet");
    r.key(false);
    back("the end of the transmission gives it back");
    next();
    r.model.setViewVisible(&view, true);
    check(sent(QStringLiteral("rxant=RX_A")), "opening the tab takes the choice up again");
    duplexAnswered(true);
    antenna(QStringLiteral("RX_A"));

    next();
    antenna(QStringLiteral("ANT2"));
    check(r.model.feedback().state == Feedback::NotSetUp && !sent(QStringLiteral("rxant=")) && duplexAnswered(false)
              && !slice->audioMute(), "an antenna the operator picks elsewhere is kept");
    antenna(QStringLiteral("ANT1"));

    // A refusal, or no answer: nothing stays behind.
    next();
    r.model.chooseFeedbackInput(QStringLiteral("RX_A"));
    duplexAnswered(true);
    r.model.disconnectFeedback();
    antenna(QStringLiteral("RX_A"));   // the answers come one after the other
    back("a change of mind before the radio answers");

    // The radio needs a moment to free the channel of the input before.
    const auto channel = [&](int n) {
        r.status(QStringLiteral("display pan %1").arg(r.pan), {{"daxiq_channel", QString::number(n)}});
        QCoreApplication::sendPostedEvents();
        streams();
    };
    // It also says "free", then the old channel once more, then "free", because
    // each change of the stream repeats the panadapter's channel.
    const QList<QStringList> orders{{"free", "again", "free", "gone", "RX_A"}, {"RX_A", "free", "again", "free", "gone"},
        {"free", "RX_A", "again", "gone", "free"}, {"free", "again", "RX_A", "gone", "free"}, {"gone", "RX_A", "free"},
        {"free", "again", "RX_A", "gone", "asked", "free"}};   // it stays on the channel until asked once more
    for (const QStringList& order : orders) {
        next();
        check(r.model.chooseFeedbackInput(QStringLiteral("ANT1")), "the transmit antenna is heard");
        streams();
        const int ours = r.channel;
        const quint32 stream = r.streamId;
        channel(ours);
        next();
        const auto say = [&](int n) {
            r.status(QStringLiteral("display pan %1").arg(r.pan), {{"daxiq_channel", QString::number(n)}});
        };
        check(r.model.chooseFeedbackInput(QStringLiteral("RX_A")) && r.model.feedback().state == Feedback::Connecting
                  && r.model.feedbackInput() == QLatin1String("RX_A"), "another input is taken at the first try");
        duplexAnswered(true);
        const QStringList given = r.backend->commands();
        const auto place = [&](const QString& part) {
            return given.indexOf(QRegularExpression(QStringLiteral(".*") + part + QStringLiteral(".*")));
        };
        check(place(QStringLiteral("stream remove")) >= 0
                  && place(QStringLiteral("daxiq_channel=0")) > place(QStringLiteral("stream remove"))
                  && place(QStringLiteral("daxiq_channel=0")) > place(QStringLiteral("daxiq_rate=")),
              "the channel is freed after the stream");
        r.backend->writes.clear();
        answered = 0;
        bool early = false;
        for (const QString& step : order) {
            early = early || !r.model.feedbackPanId().isEmpty()
                || r.model.feedbackInput() != QLatin1String("RX_A");
            if (step == QLatin1String("free")) { say(0); }
            else if (step == QLatin1String("again")) { say(ours); }
            else if (step == QLatin1String("asked")) {
                check(sent(QStringLiteral("daxiq_channel=0")), "a channel that stays is asked for again");
            }
            else if (step == QLatin1String("gone")) { r.radio.daxIqModel().handleStreamRemoved(stream); }
            else { r.status(QStringLiteral("display pan %1").arg(r.pan), {{"rxant", step}}); }
            QCoreApplication::sendPostedEvents();
        }
        check(!early && r.model.feedbackPanId() == r.pan && r.model.feedbackInput() == QLatin1String("RX_A"),
              qPrintable(QStringLiteral("connected after ") + order.join(QStringLiteral(", "))));
        streams();
        channel(r.channel);
        r.model.disconnectFeedback();
        duplexAnswered(false);
        antenna(QStringLiteral("ANT1"));
        channel(0);
    }
    channel(2);
    check(!r.model.chooseFeedbackInput(QStringLiteral("RX_A")) && r.model.feedback().state == Feedback::NotSetUp,
          "a channel somebody else uses is left alone");
    channel(0);

    // Left on the panadapter by an earlier session, without a stream.
    QElapsedTimer settled;
    for (settled.start(); settled.elapsed() < 3300;) { QCoreApplication::processEvents(QEventLoop::AllEvents, 50); QThread::msleep(5); }
    next();
    channel(4);
    const bool taken = r.model.chooseFeedbackInput(QStringLiteral("RX_A"));
    check(taken && r.model.feedbackInput() == QLatin1String("RX_A"), "a leftover channel is no refusal");
    check(sent(QStringLiteral("daxiq_channel=0")), "a leftover channel is cleared");
    duplexAnswered(true);
    antenna(QStringLiteral("RX_A"));
    check(r.model.feedbackPanId().isEmpty(), "once the radio says so");
    channel(0);
    check(r.model.feedbackPanId() == r.pan, "and the first try connects");
    r.model.disconnectFeedback();
    duplexAnswered(false);
    antenna(QStringLiteral("ANT1"));
    channel(0);

    // Nothing makes the operator audible to themselves while it listens there.
    next();
    r.model.chooseFeedbackInput(QStringLiteral("RX_A"));
    duplexAnswered(true);
    antenna(QStringLiteral("RX_A"));
    slice->setAudioMute(false);
    QCoreApplication::sendPostedEvents();
    check(slice->audioMute(), "a receiver that is unmuted is muted again");
    r.status(QStringLiteral("slice 0"), {{"audio_mute", "0"}});
    QCoreApplication::sendPostedEvents();
    check(slice->audioMute(), "also when the radio does it");
    r.status(QStringLiteral("slice 1"), {{"in_use", "1"}, {"pan", r.pan}, {"RF_frequency", "14.120000"},
        {"mode", "USB"}, {"tx", "0"}, {"audio_mute", "0"}, {"client_handle", "0x71"}});
    QCoreApplication::sendPostedEvents();
    const SliceModel* second = r.radio.slice(1);
    check(second && second->audioMute(), "and a new receiver is muted too");
    r.model.disconnectFeedback();
    duplexAnswered(false);
    antenna(QStringLiteral("ANT1"));
    QCoreApplication::sendPostedEvents();
    check(!slice->audioMute() && second && !second->audioMute(), "all of them are heard again afterwards");
    r.status(QStringLiteral("slice 1"), {{"in_use", "0"}});

    // An input that delivers nothing does not keep the receiver either.
    next();
    r.model.chooseFeedbackInput(QStringLiteral("RX_A"));
    duplexAnswered(true);
    antenna(QStringLiteral("RX_A"));
    overdue("noiseDeadline");
    check(sent(QStringLiteral("rxant=ANT1")) && !slice->audioMute(), "without samples the band is back after three seconds");
    antenna(QStringLiteral("ANT1"));
    r.model.disconnectFeedback();
    duplexAnswered(false);

    // The band is heard between transmissions: the receiver goes to the input
    // for its noise, and then only on the air.
    next();
    r.model.chooseFeedbackInput(QStringLiteral("RX_A"));
    duplexAnswered(true);
    antenna(QStringLiteral("RX_A"));
    streams();
    r.play(TxLinearityReplay::noise(1.2));
    check(sent(QStringLiteral("rxant=ANT1")) && !slice->audioMute() && !sent(QStringLiteral("full_duplex_enabled=0")),
          "after a second the receiver is back on the operator's antenna, and audible");
    antenna(QStringLiteral("ANT1"));
    check(r.model.feedback().state == Feedback::Connected && r.model.feedbackInput() == QLatin1String("RX_A"),
          "the choice stays");
    for (const QString& own : {QStringLiteral("ANT1"), QStringLiteral("ANT2")}) {
        antenna(own);   // also one picked in the meantime
        next();
        r.status(QStringLiteral("interlock"), {{"tx_client_handle", "0x71"}, {"source", "MIC"}, {"state", "PTT_REQUESTED"}});
        check(sent(QStringLiteral("rxant=RX_A")) && slice->audioMute(), "a key-on takes it to the input, silent, ahead of the RF");
        r.key(true);
        r.play(voice(0.3));
        if (own == QLatin1String("ANT1")) {   // the second time there is an average from the first
            check(r.model.live().state != txlin::LiveState::Valid, "what the operator's antenna hears is not measured");
        }
        antenna(QStringLiteral("RX_A"));
        r.play(voice(8.0));
        check(r.model.live().state == txlin::LiveState::Valid, "the input is");
        next();
        r.status(QStringLiteral("interlock"), {{"state", "UNKEY_REQUESTED"}});
        check(slice->audioMute() && !sent(QStringLiteral("rxant=")), "it stays until the RF is down");
        r.key(false);
        check(sent(QStringLiteral("rxant=") + own) && !slice->audioMute(), "and then the band is heard again");
        antenna(own);
    }
    // Another measurement keeps the noise: there is no more of it between overs.
    antenna(QStringLiteral("ANT1"));
    const auto over = [&](const TxLinearityReplay::Samples& iq) {
        r.key(true);
        antenna(QStringLiteral("RX_A"));
        r.play(iq);
        const auto state = r.model.live().state;
        r.key(false);
        overdue("restTimer");
        antenna(QStringLiteral("ANT1"));
        return state;
    };
    const auto steady = tones(4.0, kPa);   // no pauses
    r.model.recordRun(TxLinearityModel::RunSlot::A);
    check(over(steady) == txlin::LiveState::Valid, "a new run is measured without a pause");
    r.model.finishRun();
    r.transmitStatus(QStringLiteral("transmit"), {{"rfpower", "40"}});
    check(over(steady) == txlin::LiveState::Valid, "so is another power");

    // The way back is reported, or asked for again; the input never becomes the
    // operator's own antenna.
    r.key(true);
    antenna(QStringLiteral("RX_A"));
    r.key(false);
    next();
    check(overdue("askedDeadline") && sent(QStringLiteral("rxant=ANT1")), "a way back the radio did not report is asked for again");
    r.key(true);
    next();
    r.key(false);
    check(sent(QStringLiteral("rxant=ANT1")) && !sent(QStringLiteral("rxant=RX_A")), "also after another transmission");
    next();
    r.model.disconnectFeedback();
    duplexAnswered(false);
    check(sent(QStringLiteral("rxant=ANT1")) && stored()[QStringLiteral("antenna")].toString() == QLatin1String("ANT1"),
          "and after the input is given up, where it stays owed");
    int asks = 0;
    while (asks < 20 && overdue("askedDeadline")) { ++asks; }
    check(asks > 1 && asks < 20 && !stored().isEmpty() && r.model.feedback().text.contains(QLatin1String("ANT1")),
          "not for ever: then it says so, and it is still owed");
    next();
    r.model.chooseFeedbackInput(QStringLiteral("RX_A"));
    duplexAnswered(true);
    check(stored()[QStringLiteral("antenna")].toString() == QLatin1String("ANT1"), "the next choice still knows the operator's antenna");
    streams();
    r.play(TxLinearityReplay::noise(1.2));
    antenna(QStringLiteral("ANT1"));

    // The radio confirms late, and the key comes again or goes early.
    r.key(true);
    next();
    r.key(false);
    check(sent(QStringLiteral("rxant=ANT1")), "a key-off before the input was reported goes back too");
    next();
    r.key(true);
    check(sent(QStringLiteral("rxant=RX_A")) && slice->audioMute(), "and a key-on before the way back was reported");
    antenna(QStringLiteral("RX_A"));
    r.key(false);
    antenna(QStringLiteral("ANT1"));

    // CW waits between characters, a digital mode for the noise.
    for (const QString& mode : {QStringLiteral("CW"), QStringLiteral("DIGU")}) {
        r.status(QStringLiteral("slice 0"), {{"mode", mode}});
        r.key(true);
        antenna(QStringLiteral("RX_A"));
        next();
        r.key(false);
        check(!sent(QStringLiteral("rxant=")) && slice->audioMute(), qPrintable(mode + QStringLiteral(" does not go back at once")));
        r.key(true);
        check(!overdue("restTimer"), "nor when the key comes again");
        r.key(false);
        check(overdue("restTimer") && sent(QStringLiteral("rxant=ANT1")) && !slice->audioMute(), "but then it does");
        antenna(QStringLiteral("ANT1"));
    }
    r.status(QStringLiteral("slice 0"), {{"mode", "USB"}});

    // The noise of another place of the panadapter is taken after the next
    // transmission, not while the operator listens.
    next();
    r.status(QStringLiteral("display pan %1").arg(r.pan), {{"center", "14.110000"}});
    QCoreApplication::sendPostedEvents();
    check(!sent(QStringLiteral("rxant=")) && !slice->audioMute(), "moving the panadapter interrupts nothing");
    r.key(true);
    antenna(QStringLiteral("RX_A"));
    next();
    r.key(false);
    check(!sent(QStringLiteral("rxant=")), "after the next transmission the receiver stays for the noise");
    r.play(TxLinearityReplay::noise(1.0));
    check(overdue("restTimer") && sent(QStringLiteral("rxant=ANT1")), "for a second");
    antenna(QStringLiteral("ANT1"));
    r.key(true);
    antenna(QStringLiteral("RX_A"));
    r.key(false);
    check(!slice->audioMute(), "and only once");
    antenna(QStringLiteral("ANT1"));
    r.status(QStringLiteral("display pan %1").arg(r.pan), {{"center", "14.100000"}});
    r.key(true);
    antenna(QStringLiteral("RX_A"));
    r.key(false);
    r.play(TxLinearityReplay::noise(1.0));
    overdue("restTimer");
    antenna(QStringLiteral("ANT1"));

    // The two-tone test switches first and keys when the input is heard.
    r.txCommands.clear();
    QObject page;
    r.model.setViewVisible(&page, true);
    const auto click = [&] { next(); return r.model.startTwoToneTest(&page) && sent(QStringLiteral("rxant=RX_A")) && slice->audioMute()
                                 && r.model.diagnostic().state == State::Running; };
    check(click(), "the click takes the receiver to the input, with Stop in reach");
    r.play(TxLinearityReplay::noise(0.3));
    check(r.txCommands.isEmpty(), "and keys nothing while it is elsewhere");
    check(overdue("startDeadline") && r.model.diagnostic().state != State::Running && !r.model.diagnostic().reason.isEmpty(), "nor ever without it");
    antenna(QStringLiteral("RX_A"));
    r.play(TxLinearityReplay::noise(0.3));
    antenna(QStringLiteral("ANT1"));
    for (const char* why : {"Stop", "a hidden view", "another frequency", "a transmission of the operator"}) {
        check(click(), "clicked again");
        if (QLatin1String(why) == QLatin1String("Stop")) { r.model.stopTwoToneTest(); }
        else if (QLatin1String(why) == QLatin1String("a hidden view")) { r.model.setViewVisible(&page, false); }
        else if (QLatin1String(why) == QLatin1String("another frequency")) { r.status(QStringLiteral("slice 0"), {{"RF_frequency", "14.113"}}); }
        else { r.key(true); }
        antenna(QStringLiteral("RX_A"));
        r.play(TxLinearityReplay::noise(0.3));
        check(r.txCommands.isEmpty() && r.model.diagnostic().state != State::Running, qPrintable(QStringLiteral("%1 ends the wait without a key").arg(QLatin1String(why))));
        r.key(false);
        antenna(QStringLiteral("ANT1"));
        r.status(QStringLiteral("slice 0"), {{"RF_frequency", "14.112"}});
        r.model.setViewVisible(&page, true);
    }
    check(click(), "clicked again");
    antenna(QStringLiteral("RX_A"));
    r.play(TxLinearityReplay::noise(0.3));
    check(r.txCommands == QStringList{QStringLiteral("transmit tune 1")}, "with samples from the input it keys, once");
    r.model.stopTwoToneTest();
    QCoreApplication::sendPostedEvents();
    check(r.txCommands.last() == QLatin1String("transmit tune 0"), "and Stop unkeys");
    for (int i = 0; i < 5; ++i) { r.frame(); }
    antenna(QStringLiteral("ANT1"));
    check(!slice->audioMute(), "then the band is heard again");
    r.model.setViewVisible(&page, false);
    r.txCommands.clear();

    // Another station on this radio: silent, and the receiver stays.
    next();
    const auto other = [&](const char* state) {
        r.status(QStringLiteral("interlock"), {{"tx_client_handle", "0x99"}, {"source", "MIC"}, {"state", state}});
        QCoreApplication::sendPostedEvents();
    };
    other("TRANSMITTING");
    check(slice->audioMute() && !sent(QStringLiteral("rxant=")), "another station's transmission is not heard in full duplex");
    other("READY");
    check(!slice->audioMute(), "and the band is heard after it");
    r.key(false);

    // The transmit antenna becomes the input, and another one again.
    r.status(QStringLiteral("slice 0"), {{"tx_ant_list", "ANT1,ANT2,RX_A"}});
    next();
    r.status(QStringLiteral("slice 0"), {{"txant", "RX_A"}});
    QCoreApplication::sendPostedEvents();
    check(sent(QStringLiteral("rxant=RX_A")) && duplexAnswered(false) && !slice->audioMute(),
          "transmitting on the input itself needs no full duplex, and is listened to");
    antenna(QStringLiteral("RX_A"));
    next();
    r.status(QStringLiteral("slice 0"), {{"txant", "ANT1"}});
    QCoreApplication::sendPostedEvents();
    check(duplexAnswered(true) && slice->audioMute(), "and on another one it does again");
    r.play(TxLinearityReplay::noise(1.2));
    check(sent(QStringLiteral("rxant=ANT1")) && !slice->audioMute(), "until its noise is taken");
    antenna(QStringLiteral("ANT1"));

    slice->setAudioMute(true);
    r.key(true);
    antenna(QStringLiteral("RX_A"));
    r.key(false);
    check(slice->audioMute(), "a slice the operator muted stays muted");
    slice->setAudioMute(false);
    antenna(QStringLiteral("ANT2"));
    antenna(QStringLiteral("ANT1"));
    next();
    r.model.disconnectFeedback();
    check(duplexAnswered(false) && !sent(QStringLiteral("rxant=")) && stored().isEmpty(), "giving the input up ends full duplex");

    // Full duplex that was on already, and audio that was muted already, stay.
    r.radio.setFullDuplex(true);
    slice->setAudioMute(true);
    next();
    r.model.chooseFeedbackInput(QStringLiteral("RX_A"));
    antenna(QStringLiteral("RX_A"));
    r.model.disconnectFeedback();
    check(!sent(QStringLiteral("full_duplex")) && slice->audioMute() && sent(QStringLiteral("rxant=ANT1")), "the operator's own full duplex and mute stay");
    antenna(QStringLiteral("ANT1"));
    r.radio.setFullDuplex(false);
    slice->setAudioMute(false);

    // A crash while it was borrowed: the next start finds the debt on disk.
    TxLinearitySettings::setOwedReceiver(r.radio.settingsScope(), {{"pan", r.pan}, {"input", "ANT1"}, {"antenna", "ANT2"},
        {"fullDuplex", true}, {"muted", QJsonArray{}}});
    {
        TxLinearityReplay next(true, true);
        const QStringList all = next.backend->commands();
        check(all.contains(QStringLiteral("display pan set %1 rxant=ANT2").arg(next.pan))
                  && all.contains(QStringLiteral("radio set full_duplex_enabled=0")) && !stored().isEmpty(),
              "the next start asks for the operator's receiver back");
        for (std::size_t i = next.backend->writes.size(); i-- > 0;) {
            if (next.backend->writes[i].command == QLatin1String("radio set full_duplex_enabled=0")) { next.backend->answer(i); }
        }
        next.status(QStringLiteral("display pan %1").arg(next.pan), {{"rxant", "ANT2"}});
        QCoreApplication::sendPostedEvents();
        check(stored().isEmpty() && next.txCommands.isEmpty(), "and the radio's report settles it");
    }

    const auto has = [](const TxLinearityReplay& on, const QString& part) {
        const QStringList all = on.backend->commands();
        return std::any_of(all.begin(), all.end(), [&](const QString& c) { return c.contains(part); });
    };
    {
        Shown lost;   // the connection ends during a transmission
        const auto on = [&](const QString& a) {
            lost.status(QStringLiteral("display pan %1").arg(lost.pan), {{"ant_list", "ANT1,RX_A"}, {"rxant", a}});
            QCoreApplication::sendPostedEvents();
        };
        on(QStringLiteral("ANT1"));
        lost.model.chooseFeedbackInput(QStringLiteral("RX_A"));
        on(QStringLiteral("RX_A"));
        lost.key(true);
        lost.dropConnection();
        check(stored()[QStringLiteral("antenna")].toString() == QLatin1String("ANT1"), "a connection lost on the air leaves the antenna owed");
        TxLinearitySettings::setOwedReceiver(lost.radio.settingsScope(), {});
    }
    for (const QString& left : {QStringLiteral("RX_A"), QStringLiteral("ANT1")}) {
        // The app starts again after it ended on the air, or between two
        // transmissions. The radio reports the slice last.
        Shown late;
        late.radio.setFullDuplex(true);
        late.status(QStringLiteral("display pan %1").arg(late.pan), {{"rxant", left}});
        late.status(QStringLiteral("slice 0"), {{"in_use", "0"}});
        QCoreApplication::sendPostedEvents();
        TxLinearitySettings::setOwedReceiver(late.radio.settingsScope(), {{"pan", late.pan}, {"input", "RX_A"}, {"antenna", "ANT1"},
            {"fullDuplex", true}, {"muted", QJsonArray{}}});
        TxLinearityModel restarted(late.radio);
        late.clear();
        late.status(QStringLiteral("slice 0"), {{"in_use", "1"}, {"client_handle", "0x71"}, {"RF_frequency", "14.112"}, {"mode", "USB"},
            {"pan", late.pan}, {"tx", "1"}, {"txant", "ANT1"}, {"rxant", "ANT1"}});
        QCoreApplication::sendPostedEvents();
        check(has(late, QStringLiteral("full_duplex_enabled=0")) && has(late, QStringLiteral("rxant=ANT1")) == (left == QLatin1String("RX_A"))
                  && !stored().isEmpty(), "full duplex left on is turned off, and an antenna left on the input comes back");
        for (std::size_t i = late.backend->writes.size(); i-- > 0;) {
            if (late.backend->writes[i].command == QLatin1String("radio set full_duplex_enabled=0")) { late.backend->answer(i); }
        }
        late.status(QStringLiteral("display pan %1").arg(late.pan), {{"rxant", "ANT1"}});
        QCoreApplication::sendPostedEvents();
        check(stored().isEmpty(), "owed until the radio has confirmed it");
    }

    // The transmit side: a setting of the slice, never while transmitting.
    antenna(QStringLiteral("ANT1"));
    r.status(QStringLiteral("slice 0"), {{"tx_ant_list", "ANT1,ANT2"}, {"rxant", "ANT1"}});
    check(r.model.transmitOutputs() == QStringList({"ANT1", "ANT2"}) && r.model.transmitOutput() == QLatin1String("ANT1"),
          "the transmit antennas can be chosen");
    r.key(true);
    check(!r.model.chooseTransmitOutput(QStringLiteral("ANT2")) && r.model.transmitOutput() == QLatin1String("ANT1"), "but not on the air");
    r.key(false);
    check(!r.model.chooseTransmitOutput(QStringLiteral("RX_A")), "nor to a port that cannot transmit");
    check(r.model.chooseTransmitOutput(QStringLiteral("ANT2")) && slice->txAntenna() == QLatin1String("ANT2")
              && slice->rxAntenna() == QLatin1String("ANT1"), "another one leaves the receive antenna alone");
    check(r.txCommands.isEmpty(), "and keys nothing");
}

void nothingWhenHidden()
{
    Shown r;
    r.connectFeedback();
    r.play(TxLinearityReplay::noise(2.5));
    r.key(true);
    r.play(voice(1.0));
    const auto before = r.model.monitor().transforms();
    check(before > 0, "a visible view computes");
    QObject second;
    r.model.setViewVisible(&second, true);
    r.model.setViewVisible(&r.view, false);
    r.play(voice(0.5));
    const auto during = r.model.monitor().transforms();
    check(during > before, "one remaining view is enough");
    r.clear();
    r.model.setViewVisible(&second, false);
    check(std::any_of(r.backend->writes.begin(), r.backend->writes.end(),
                      [](const auto& w) { return w.command.startsWith(QLatin1String("stream remove")); }),
          "and gives the DAX IQ stream back");
    for (int i = 0; i < 30; ++i) { r.frame(); }
    check(r.model.monitor().transforms() == during, "and nothing is computed any more");
    r.model.setViewVisible(&r.view, true);
}

// Shown again, the feedback set up once comes back without another click,
// whether or not the radio has confirmed the removal of the old stream.
void feedbackSurvivesHiding()
{
    for (const int kind : {0, 1, 2}) {   // removal unconfirmed, confirmed, channel taken meanwhile
        Shown r;
        r.connectFeedback();
        r.play(TxLinearityReplay::noise(0.2));
        const int before = r.channel;
        r.clear();
        r.model.setViewVisible(&r.view, false);
        const auto removed = [&r] { r.radio.daxIqModel().handleStreamRemoved(0x120); };
        if (kind > 0) { removed(); }
        if (kind == 2) { r.radio.daxIqModel().createStream(before); }
        r.clear();
        r.model.setViewVisible(&r.view, true);
        if (kind == 0) { removed(); }
        const bool back = r.answerStream(0x130 + quint32(kind));
        r.play(TxLinearityReplay::noise(0.2));
        check(back && r.model.feedback().state == TxLinearityModel::FeedbackState::Connected,
              kind == 0 ? "feedback resumes while the old stream is still being removed"
                  : kind == 1 ? "feedback resumes after the old stream is gone"
                              : "feedback resumes on another channel when its own was taken");
        check(kind == 2 ? r.channel != before : r.channel == before, "on the expected channel");
        r.key(true);
        r.play(voice(4.0));
        check(r.model.live().figuresValid || r.model.live().state == txlin::LiveState::Collecting
                  || r.model.live().state == txlin::LiveState::NoBaseline, "and is measured again");
    }
}

// A receiver that delivers nothing is said so.
void keyedWithoutSamples()
{
    Shown f;
    f.connectFeedback();
    f.play(TxLinearityReplay::noise(0.5));
    f.key(true);
    f.play(voice(4.0));
    for (int i = 0; i < 60; ++i) { f.frame(); }
    check(f.model.live().state == txlin::LiveState::NoSignal, "feedback that stops arriving says so");
}

// Only a test touches the tune generator, and it gives back what it found.
void tuneModeIsTheOperators()
{
    Shown r;
    r.connectFeedback();
    r.key(true);
    r.play(voice(3.0));
    r.key(false);
    r.model.setViewVisible(&r.view, false);
    r.model.setViewVisible(&r.view, true);
    r.model.stopTwoToneTest();
    check(r.tuneMode.isEmpty(), "live, hiding and showing never set the tune generator");
    Shown two;
    two.ready();
    two.status(QStringLiteral("transmit"), {{"tune_mode", "two_tone"}});
    check(two.radio.transmitModel().tuneMode() == QLatin1String("two_tone"), "the operator had chosen two tones for TUNE");
    two.model.startTwoToneTest();
    two.play(tones(3.0, kPa));
    check(two.model.diagnostic().latest.has_value() && two.tuneMode == QLatin1String("two_tone"),
          "and the test leaves that choice alone");
}

const QString kSingle = QStringLiteral("single_tone");
const QString kTwo = QStringLiteral("two_tone");
QString owed(const TxLinearityReplay& r) { return TxLinearitySettings::owedTuneMode(r.radio.settingsScope()); }
// The desktop's own TUNE button, as TxApplet presses it.
void pressTune(TxLinearityReplay& r, bool on)
{
    const auto input = r.radio.localTxController()->capture(TxController::Activity::Tune);
    if (on) { (void)input.start(); } else { input.stop(); }
    QCoreApplication::sendPostedEvents();
}

// The next plain TUNE after a test is one carrier, however the test ended.
void tuneModeComesBack()
{
    for (const bool quit : {false, true}) {
        Shown r;
        r.ready();
        r.model.startTwoToneTest();
        r.play(tones(0.2, kPa));
        check(owed(r) == kSingle, "during a test the tune setting is owed, on disk");
        r.wire.clear();
        if (quit) { r.radio.disconnectFromRadio(); } else { r.radio.disconnectFromRadio(true); }
        check(r.wire.value(0) == QLatin1String("transmit tune 0") && r.radioTuneMode == kSingle,
              "disconnecting during a test unkeys and then gives one carrier back");
        check(r.model.diagnostic().state != State::Running, "and the test is over");
    }
    {
        Shown r;   // the connection is lost: nothing can be sent any more
        r.ready();
        r.model.startTwoToneTest();
        r.play(tones(0.2, kPa));
        r.dropConnection();
        check(r.radioTuneMode == kTwo && owed(r) == kSingle, "after a lost connection it stays owed");
        r.wire.clear();
        r.reconnect();
        check(r.radioTuneMode == kSingle && r.wire == QStringList{kSingle}, "and the next connection gives it back");
        QCoreApplication::sendPostedEvents();
        check(owed(r).isEmpty(), "until the radio reports it");
    }
    {
        Shown r;   // a crash: the next run of the app finds the debt on disk
        r.dropConnection();
        TxLinearitySettings::setOwedTuneMode(r.radio.settingsScope(), kSingle);
        r.reconnect();
        check(r.radioTuneMode == kSingle && !r.wire.isEmpty() && r.wire.value(0) == kSingle, "a debt left by a crash is paid at once");
        TxLinearitySettings::setOwedTuneMode(r.radio.settingsScope(), {});
        Shown late;   // TUNE is pressed before the radio has reported anything
        late.echoTuneMode = false;
        late.ready();
        late.model.startTwoToneTest();
        late.model.stopTwoToneTest();
        QCoreApplication::sendPostedEvents();
        check(owed(late) == kSingle, "without the radio's report it stays owed");
        late.wire.clear();
        pressTune(late, true);
        check(late.wire == QStringList({kSingle, QStringLiteral("transmit tune 1")}), "and goes out ahead of a plain TUNE");
        pressTune(late, false);
        late.radio.transmitModel().setTuneMode(kTwo);
        check(owed(late).isEmpty(), "two tones chosen elsewhere in the app end the debt");
        late.wire.clear();
        pressTune(late, true);
        check(late.wire == QStringList{QStringLiteral("transmit tune 1")}, "and stay as chosen");
        pressTune(late, false);
    }
    {
        // Refused after the two tones were already asked for.
        Shown r;
        r.ready();
        const auto c = QObject::connect(&r.radio.transmitModel(), &TransmitModel::controlRequested, &r.view, [&r](const TransmitControlRequest& q) {
            if (q.field == TransmitControlRequest::Field::TuneMode && std::get<QString>(q.value) == kTwo) {
                r.radio.transmitModel().stopTune();
            }
        });
        const bool started = r.model.startTwoToneTest();
        QObject::disconnect(c);
        check(!started && r.model.diagnostic().state != State::Running, "a start withdrawn half way is refused");
        check(r.wire.contains(kTwo) && r.radioTuneMode == kSingle, "and one carrier is given back");
    }
}

void overloadedRun()
{
    Shown r;
    r.transmitStatus(QStringLiteral("apd"), {{"enable", "0"}, {"configurable", "1"}});
    r.ready();
    r.model.startTwoToneTest();
    Samples hot = tones(2.0, MemoryPolynomialPa(1.0, 0.0, 0.0), 150.0);
    const double rail = std::pow(10.0, txlin::kFeedbackOverloadDbfs / 20.0);
    for (auto& s : hot) { s = {std::clamp(s.real(), -rail, rail), std::clamp(s.imag(), -rail, rail)}; }
    r.play(hot);
    const auto& d = r.model.diagnostic();
    check(d.latest && d.latest->measurement.clipped, "an overloaded run says so");
    check(d.latest && !d.latest->measurement.valid && d.latest->measurement.products.empty()
              && !d.latest->measurement.invalidReason.empty(), "and gives no distortion figures");
    check(!d.correctionOff && !d.correctionOn && !d.comparison.valid, "and never enters the comparison");
}

void changesDuringATest()
{
    const auto ends = [](const char* what, const char* key, const char* value) {
        Shown r;
        r.ready();
        r.model.startTwoToneTest();
        r.play(tones(0.1, kPa));
        r.status(QStringLiteral("slice 0"), {{key, value}});   // no picture in between
        check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"})
                  && r.model.diagnostic().state != State::Running, what);
        check(!r.model.diagnostic().reason.isEmpty(), "  and says why");
    };
    ends("retuning ends the test at once", "RF_frequency", "14.1125");
    ends("another mode ends it", "mode", "DIGU");
    ends("another transmit antenna ends it", "txant", "ANT2");
    ends("losing the transmit slice ends it", "tx", "0");
    Shown r;
    r.ready();
    r.model.startTwoToneTest();
    r.status(QStringLiteral("slice 0"), {{"xit_on", "1"}, {"xit_freq", "500"}});
    r.play(tones(0.1, kPa));
    check(r.model.diagnostic().state != State::Running, "and so does XIT");
}

void stopInReach()
{
    for (const bool starter : {true, false}) {
        Shown r;
        QObject other;
        r.model.setViewVisible(&other, true);
        r.ready();
        r.model.startTwoToneTest(&r.view);
        r.play(tones(0.1, kPa));
        r.model.setViewVisible(starter ? &r.view : &other, false);
        check((r.model.diagnostic().state == State::Running) != starter && r.txCommands.size() == (starter ? 2 : 1),
              starter ? "closing the view that started the test stops it, with another still open"
                      : "closing the other view does not");
        r.model.stopTwoToneTest();
        r.model.setViewVisible(&other, false);
        r.model.setViewVisible(&r.view, true);
    }
    Shown r;
    r.ready();
    r.model.startTwoToneTest(&r.view);
    r.play(tones(0.1, kPa));
    pressTune(r, false);
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"})
              && r.model.diagnostic().state != State::Running, "the lit TUNE button stops the test");
    check(r.radioTuneMode == kSingle, "and the next TUNE is one carrier");
    // Another producer still cannot end it: that is the transmit gate's rule.
    Shown s;
    s.ready();
    s.model.startTwoToneTest(&s.view);
    TxController remote(&s.radio);
    remote.capture(TxController::Activity::Tune).stop();
    check(s.model.diagnostic().state == State::Running, "another producer's stop releases only its own");
}

// The radio's answers come in while the key is still being asked for.
void withdrawnWhileKeying()
{
    for (const bool last : {true, false}) {
        Shown r;
        QObject other;
        if (!last) { r.model.setViewVisible(&other, true); }
        r.ready();
        const auto c = QObject::connect(&r.radio.transmitModel(), &TransmitModel::tuneChanged, &r.radio, [&r](bool on) {
            if (on) { r.model.setViewVisible(&r.view, false); }
        });
        const bool started = r.model.startTwoToneTest(&r.view);
        QObject::disconnect(c);
        QCoreApplication::sendPostedEvents();
        check(!started && r.model.diagnostic().state != State::Running,
              last ? "the last view closes inside the key request: no test" : "so does the one with the Stop button");
        std::printf("[INFO] keying: %s\n", qPrintable(r.txCommands.join(QStringLiteral(", "))));
        check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"}) && !r.radio.transmitModel().isTuning(),
              "  and what was keyed is released, once");
        if (last) { r.radio.daxIqModel().handleStreamRemoved(0x120); }
        r.clear();
        r.model.setViewVisible(&r.view, true);
        r.txCommands.clear();
        if (last && !r.answerStream(0x130)) {
            check(false, "  and the feedback comes back");
            continue;
        }
        r.play(TxLinearityReplay::noise(0.3));
        check(r.model.startTwoToneTest(&r.view), "  and the next test runs");
        r.model.stopTwoToneTest();
        r.model.setViewVisible(&other, false);
    }
    // The controller alone: whatever its owner does in there.
    for (const bool drop : {true, false}) {
        qint64 now = 0;
        QStringList keys;
        auto capture = std::make_unique<txlin::IqStreamCapture>(1.0, "test");
        txlin::TxLinearityController controller;
        controller.setStepped([&now] { return now; });
        controller.setCaptureSource(capture.get());
        controller.setTelemetryProvider([] { return txlin::TxLinearityController::TelemetrySnapshot{}; });
        controller.setKeyRequest([&](bool on) {
            keys << (on ? QStringLiteral("on") : QStringLiteral("off"));
            if (on && drop) {
                controller.setCaptureSource(nullptr);
                capture.reset();
            } else if (on) {
                controller.stopRun();
            }
            return txlin::TxLinearityController::KeyResult{true, {}};
        });
        controller.safety().confirmDummyLoad();
        txlin::RunRequest request;
        request.tone1Hz = 14.1e6;
        request.tone2Hz = 14.101e6;
        request.captureReady = true;
        request.allocations = {{14.0e6, 14.35e6}};
        check(!controller.startRun(request, {}) && !controller.running() && keys == QStringList({"on", "off"}),
              drop ? "the capture goes away inside the key request: released once" : "a stop inside it: released once");
    }
}

void bandEdge()
{
    Shown r;
    r.bandPlan.setSegmentsForTest({{14.0, 14.120, {}, {}, {}}});
    r.ready();
    check(r.model.diagnostic().bandEdge.isEmpty(), "2.5 kHz inside the band: nothing to say");
    r.status(QStringLiteral("slice 0"), {{"RF_frequency", "14.115"}});
    const QStringList near = r.model.diagnostic().bandEdge;
    check(r.model.diagnostic().state == State::Ready && near.size() == 1 && r.txCommands.isEmpty(),
          "its products would cross the edge: it says so before the test");
    r.model.startTwoToneTest();
    r.play(tones(3.0, kPa));
    check(r.model.diagnostic().bandEdge == near, "and during it");
    r.model.stopTwoToneTest();
    r.status(QStringLiteral("slice 0"), {{"RF_frequency", "14.112"}});
    check(r.model.diagnostic().bandEdge.isEmpty(), "away from the edge it is gone");
    check(r.model.diagnostic().latest && r.model.diagnostic().latest->bandEdge == near, "and stays with the result");
    r.status(QStringLiteral("slice 0"), {{"xit_on", "1"}, {"xit_freq", "3000"}});
    check(r.model.diagnostic().bandEdge.size() == 1, "XIT counts");
    r.status(QStringLiteral("slice 0"), {{"xit_on", "0"}});
    r.bandPlan.setSegmentsForTest({{14.0, 14.116, {}, {}, {}}});
    emit r.bandPlan.planChanged();
    check(r.model.diagnostic().bandEdge.size() == 1, "and so does another band plan");
}

void iqRateComesBack()
{
    for (const bool lost : {false, true}) {
        Shown r;
        DaxIqModel& iq = r.radio.daxIqModel();
        iq.setSampleRate(4, 48000);
        r.connectFeedback();
        check(r.channel == 4 && iq.requestedSampleRate(4) == 192000, "feedback uses the widest rate");
        if (lost) { iq.handleStreamRemoved(r.streamId); QCoreApplication::sendPostedEvents(); } else { r.dropConnection(); r.reconnect(); }
        check(iq.requestedSampleRate(4) == 48000, lost ? "a lost stream gives the operator's rate back"
                                                       : "and so does a lost connection");
    }
}

void packetGap()
{
    Shown r;
    r.ready();
    r.model.startTwoToneTest();
    const auto signal = tones(6.0, kPa);
    for (std::size_t at = 0; at + TxLinearityReplay::kFrameSamples <= signal.size(); at += TxLinearityReplay::kFrameSamples) {
        // Half a frame is lost five times a second, as PanadapterStream reports it.
        const bool lost = (at / TxLinearityReplay::kFrameSamples) % 6 == 5;
        if (lost) { r.packetsLost = true; }
        const std::size_t skip = lost ? 3111 : 0;
        r.feedIq(signal.data() + at + skip, TxLinearityReplay::kFrameSamples - skip);
        r.frame();
    }
    const auto& latest = r.model.diagnostic().latest;
    check(latest && latest->measurement.valid, "a test with lost packets still finishes");
    if (latest) {
        near(imd3(latest->measurement).dbcPerTone, kPa.analytic(0.4)->imd3DbcPerTone(), 0.3, "IMD3");
        bool clean = true;
        for (const auto& p : latest->measurement.products) { clean = clean && (p.order == 3 || p.limitedByNoiseFloor); }
        check(clean, "and the gaps are not measured as distortion");
    }
}

void knownDistortion()
{
    Shown r;
    check(r.ready(), "feedback is all the test needs");
    check(r.model.startTwoToneTest() && r.model.diagnostic().state == State::Running, "the click starts it");
    check(r.txCommands == QStringList({"transmit tune 1"}), "through the tune path, once");
    check(r.tuneMode == QLatin1String("two_tone"), "with the radio's two-tone generator");
    check(!r.model.monitor().running(), "live pauses");
    const auto rejected = r.model.startTwoToneTest();
    check(!rejected && r.txCommands.size() == 1 && r.model.diagnostic().state == State::Running, "a second run is refused while one runs");
    r.play(tones(3.0, kPa));
    const auto& d = r.model.diagnostic();
    check(d.latest && d.latest->measurement.valid && d.measured, "a result comes while it transmits");
    check(d.state == State::Running && r.txCommands.size() == 1, "and it goes on transmitting");
    const qint64 first = d.latest ? d.latest->measuredAtMs : 0;
    r.play(tones(3.0, kPa));
    check(d.state == State::Running && d.latest && d.latest->measuredAtMs > first, "with newer results");
    r.play(tones(5.0, kPa));
    check(d.state == State::Ready && d.reason.isEmpty(), "the time limit is its normal end");
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"}), "and has unkeyed");
    check(r.tuneMode == QLatin1String("single_tone"), "and the next TUNE is one carrier again");
    check(!r.radio.transmitModel().isTuning() && r.model.monitor().running(), "live resumes");
    if (d.latest) {
        const auto truth = kPa.analytic(0.4);
        near(imd3(d.latest->measurement).dbcPerTone, truth->imd3DbcPerTone(), 0.3, "IMD3 from one tone");
        near(imd3(d.latest->measurement).dbcPep, truth->imd3DbcPerTone() - 6.02, 0.3, "IMD3 from PEP");
        check(d.latest->measurement.envelope.valid, "the drive curve is there");
    }
    check(r.model.startTwoToneTest() && r.txCommands.size() == 3 && !d.measured, "the next test can start at once");
    r.model.stopTwoToneTest();
    check(r.txCommands.size() == 4 && d.state == State::Ready && d.latest && d.latest->measurement.valid,
          "Stop ends it, and the last result stays");
}

void refusals()
{
    Shown r;
    check(!r.model.startTwoToneTest() && r.txCommands.isEmpty() && !r.model.diagnostic().reason.isEmpty(), "no feedback: refused, with a reason");
    r.ready();
    r.status(QStringLiteral("slice 0"), {{"mode", "CW"}});
    check(!r.model.startTwoToneTest() && r.model.diagnostic().state == State::Unavailable, "CW: refused");
    r.status(QStringLiteral("slice 0"), {{"mode", "USB"}});
    r.transmitStatus(QStringLiteral("transmit"), {{"hi", "1500"}});
    check(!r.model.startTwoToneTest(), "a filter that cuts a tone: refused");
    r.transmitStatus(QStringLiteral("transmit"), {{"hi", "2900"}});
    r.key(true);
    check(!r.model.startTwoToneTest() && r.txCommands.isEmpty(), "already transmitting: refused");
    r.key(false);
    r.bandPlan.setSegmentsForTest({{14.0, 14.10, {}, {}, {}}});
    check(!r.model.startTwoToneTest() && r.txCommands.isEmpty(), "outside the band plan: refused");
    r.bandPlan.setSegmentsForTest({{14.0, 14.35, {}, {}, {}}});
    r.radio.setPanTransmitInhibited(r.pan, true, QStringLiteral("Test inhibit"));
    const bool started = r.model.startTwoToneTest();
    check(!started && r.txCommands.isEmpty(), "the transmit gate's refusal keys nothing");
    check(r.model.diagnostic().state != State::Running && r.model.diagnostic().remainingMs == 0
              && r.model.diagnostic().state != State::Running, "and starts no timer");
    check(!r.model.diagnostic().reason.isEmpty(), "and is shown");
    std::printf("[INFO] gate refusal: %s\n", qPrintable(r.model.diagnostic().reason));
}

// Runs a started test for up to `seconds` with `between` before each picture,
// and returns the reason it ended.
template<class F>
QString abortedBy(Shown& r, double seconds, const Samples& signal, F between)
{
    if (!r.ready() || !r.model.startTwoToneTest()) { return QStringLiteral("not started"); }
    const std::size_t frames = std::size_t(seconds * 30.0);
    for (std::size_t i = 0; i < frames && r.model.diagnostic().state == State::Running; ++i) {
        between(int(i));
        if (!signal.empty()) {
            r.feedIq(signal.data() + (i * TxLinearityReplay::kFrameSamples) % (signal.size() - TxLinearityReplay::kFrameSamples),
                     TxLinearityReplay::kFrameSamples);
        }
        r.frame();
    }
    if (r.model.diagnostic().state == State::Running) { return QStringLiteral("still running"); }
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"}), "  keyed once and unkeyed once");
    check(!r.model.diagnostic().latest, "  without a result");
    check(r.tuneMode == QLatin1String("single_tone"), "  and TUNE is one carrier again");
    return r.model.diagnostic().reason;
}

void aborts()
{
    const auto carrierless = tones(1.0, kPa);
    const auto say = [](const char* what, const QString& why, const char* want) {
        std::printf("[INFO] %s: %s\n", what, qPrintable(why));
        check(why.contains(QLatin1String(want), Qt::CaseInsensitive), what);
    };
    {
        Shown r;
        say("zeros end the test", abortedBy(r, 5.0, Samples(std::size_t(kRate)), [](int) {}), "zeros");
    }
    {
        Shown r;
        say("lost feedback ends the test", abortedBy(r, 5.0, {}, [](int) {}), "feedback stopped");
    }
    {
        Shown r;
        say("high SWR ends the test", abortedBy(r, 5.0, carrierless, [&r](int) { r.swr = 3.0; }), "SWR");
    }
    {
        Shown r;
        say("the radio leaving transmit ends the test",
            abortedBy(r, 5.0, carrierless, [&r](int i) { if (i == 2) { r.radioTuning(false); } }), "transmission");
    }
    {
        // One stale stamp per picture: the production meter model has stopped.
        Shown r;
        r.metersAlive = false;
        TxLinearitySettings slow = TxLinearitySettings::load();
        const TxLinearitySettings normal = slow;
        slow.averages = 64;
        slow.save();
        say("missing transmit meters end the test", abortedBy(r, 9.0, carrierless, [](int) {}), "meters");
        Shown late;
        // They arrive for a third of a second, then only the radio's stamp ages.
        const qint64 start = late.nowMs;
        say("meters that stop end the test", abortedBy(late, 9.0, carrierless, [&late](int i) {
            if (i >= 10) {
                late.metersAlive = false;
                late.radio.meterModel().setLastSwrUpdateMsForTest(
                    QDateTime::currentMSecsSinceEpoch() - (i - 9) * 1000 / 30);
            }
        }), "meters");
        near(double(late.nowMs - start), 2650.0, 200.0, "two seconds after the last one, ms");
        normal.save();
    }
    {
        Shown r;
        TxLinearitySettings slow = TxLinearitySettings::load();
        const TxLinearitySettings normal = slow;
        slow.averages = 64;
        slow.timeoutSec = 2;
        slow.save();
        const qint64 start = r.nowMs;
        say("the time limit ends the test", abortedBy(r, 9.0, carrierless, [](int) {}), "time limit");
        near(double(r.nowMs - start), 2300.0 , 150.0, "at the time limit, ms after the 0.3 s of setup");
        normal.save();
    }
    const auto vital = [](Shown& r, const char* name, const char* unit, qint16 raw) {
        MeterDef def;
        def.index = 3;
        def.source = QStringLiteral("RAD");
        def.name = QString::fromLatin1(name);
        def.unit = QString::fromLatin1(unit);
        r.radio.meterModel().defineMeter(def);
        return [&r, raw](int) { r.radio.meterModel().updateValues({3}, {raw}); };
    };
    {
        Shown r;
        say("a hot PA ends the test", abortedBy(r, 5.0, carrierless, vital(r, "PATEMP", "degC", 80 * 64)), "PA too hot");
    }
    {
        Shown r;
        say("a sagging supply ends the test", abortedBy(r, 5.0, carrierless, vital(r, "+13.8A", "Volts", 10 * 256)), "supply");
    }
    for (const bool pa : {true, false}) {
        // Known before the click: nothing is keyed at all.
        Shown r;
        r.ready();
        (pa ? vital(r, "PATEMP", "degC", 80 * 64) : vital(r, "+13.8A", "Volts", 10 * 256))(0);
        const bool started = r.model.startTwoToneTest();
        check(!started && r.txCommands.isEmpty() && r.wire.isEmpty(), pa ? "a hot PA: no key request" : "a low supply: no key request");
        say("  and why", r.model.diagnostic().reason, pa ? "PA too hot" : "supply");
    }
    {
        // As a FLEX-8600 sends them: up to 2.4 s apart.
        Shown r;
        const auto temperature = vital(r, "PATEMP", "degC", 13 * 64);
        temperature(0);
        r.ready();
        check(r.model.startTwoToneTest(), "a test starts");
        r.play(tones(1.0, kPa));
        QThread::msleep(2450);
        r.play(tones(1.0, kPa));
        check(r.model.diagnostic().state == State::Running, "vitals that come every 2.4 s do not end it");
    }
    for (const bool pa : {true, false}) {
        Shown r;
        TxLinearitySettings slow = TxLinearitySettings::load();
        const TxLinearitySettings normal = slow;
        slow.averages = 64;
        slow.save();
        const auto feed = pa ? vital(r, "PATEMP", "degC", 40 * 64) : vital(r, "+13.8A", "Volts", 13 * 256);
        feed(0);
        say(pa ? "a PA temperature that stops reporting ends the test" : "and so does the supply voltage",
            abortedBy(r, 9.0, carrierless, [&](int i) {
                if (i < 20) { feed(i); } else if (i == 20) { QThread::msleep(TxLinearityModel::kTestVitalsMs + 50); }   // stamped in real time
            }), "stopped reporting");
        normal.save();
    }
    {
        TxLinearityReplay r;
        QObject view;
        r.model.setViewVisible(&view, true);
        r.connectFeedback();
        r.play(TxLinearityReplay::noise(0.3));
        r.model.startTwoToneTest();
        emit r.radio.connectionStateChanged(false);
        check(r.txCommands.value(1) == QLatin1String("transmit tune 0"), "losing the radio stops the test");
    }
    {
        PanControlFixture bare;
        bool keyed = false;
        {
            txlin::IqStreamCapture capture(1.0, "test");
            txlin::TxLinearityController controller;
            controller.setCaptureSource(&capture);
            controller.setKeyRequest([&keyed](bool on) { keyed = on; return txlin::TxLinearityController::KeyResult{true, {}}; });
            controller.setTelemetryProvider([] { return txlin::TxLinearityController::TelemetrySnapshot{}; });
            controller.safety().confirmDummyLoad();
            txlin::RunRequest request;
            request.tone1Hz = 14.1e6;
            request.tone2Hz = 14.101e6;
            request.captureReady = true;
            request.allocations = {{14.0e6, 14.35e6}};
            check(controller.startRun(request, {}) && keyed, "a controller keys");
        }
        check(!keyed, "and its destruction unkeys");
    }
    {
        Shown r;
        r.ready();
        r.model.startTwoToneTest();
        r.model.setViewVisible(&r.view, false);
        check(r.txCommands.value(1) == QLatin1String("transmit tune 0"), "hiding the Stop button stops the test");
        check(r.model.diagnostic().reason == Shown().model.diagnostic().reason, "as the operator's own stop, not as a fault");
        check(r.tuneMode == QLatin1String("single_tone"), "and TUNE is one carrier again");
        r.model.setViewVisible(&r.view, true);
    }
    {
        Shown r;
        r.ready();
        r.model.startTwoToneTest();
        r.model.disconnectFeedback();
        check(r.txCommands.value(1) == QLatin1String("transmit tune 0"), "dropping the feedback stops the test");
    }
    {
        Shown r;
        r.ready();
        r.model.startTwoToneTest();
        r.remove(r.pan);
        check(r.txCommands.value(1) == QLatin1String("transmit tune 0")
                  && r.model.feedback().state == TxLinearityModel::FeedbackState::NotSetUp, "closing the feedback panadapter stops the test");
    }
    {
        Shown r;
        r.ready();
        r.model.startTwoToneTest();
        r.status(QStringLiteral("display pan %1").arg(r.pan), {{"rxant", "RX_A"}});
        check(r.txCommands.value(1) == QLatin1String("transmit tune 0")
                  && r.model.feedback().state == TxLinearityModel::FeedbackState::NotSetUp, "and so does another antenna");
    }
}

void correction()
{
    Shown r;
    check(!r.model.diagnostic().correction.available && !r.model.diagnostic().correction.text.isEmpty(), "no predistortion: said so");
    r.transmitStatus(QStringLiteral("apd"), {{"enable", "0"}, {"configurable", "1"}});
    r.ready();
    const auto run = [&](const MemoryPolynomialPa& pa) {
        if (!r.model.startTwoToneTest()) { return false; }
        r.play(tones(2.0, pa));
        r.model.stopTwoToneTest();
        r.play(TxLinearityReplay::noise(0.5));
        return r.model.diagnostic().latest.has_value();
    };
    check(run(kPa) && !r.model.diagnostic().comparison.valid, "off alone is no comparison");
    const auto sent = r.txCommands.size();
    check(r.model.setCorrectionEnabled(true) && r.txCommands.size() == sent, "switching it on does not key");
    r.transmitStatus(QStringLiteral("apd"), {{"enable", "1"}, {"configurable", "1"}, {"equalizer_active", "0"}});
    run(kPa);
    check(!r.model.diagnostic().comparison.valid, "on but not correcting is no comparison");
    r.transmitStatus(QStringLiteral("apd"), {{"enable", "1"}, {"configurable", "1"}, {"equalizer_active", "1"}});
    const MemoryPolynomialPa better(1.0, -0.03, 0.0);
    run(better);
    const auto& c = r.model.diagnostic().comparison;
    check(c.valid && c.imd3Db.has_value(), "off and on give a comparison");
    if (c.imd3Db) {
        near(*c.imd3Db, better.analytic(0.4)->imd3DbcPerTone() - kPa.analytic(0.4)->imd3DbcPerTone(), 0.3, "IMD3 change");
    }
    check(!c.imd7Db.has_value(), "a product under the noise is not quoted");
}

void realThreads()
{
    TxLinearityReplay r(/*stepped=*/false);
    QObject view;
    r.model.setViewVisible(&view, true);
    int pictures = 0;
    QObject::connect(&r.model, &TxLinearityModel::liveChanged, &view, [&pictures] { ++pictures; });
    r.connectFeedback();
    r.play(TxLinearityReplay::noise(1.0));
    r.key(true);
    r.play(voice(4.0));
    check(r.model.live().state == txlin::LiveState::Valid, "the analysis thread delivers a live result");
    near(r.model.live().occupiedHz(), 2376.0, 60.0, "its bandwidth");
    check(pictures > 60 && pictures < 220, "at no more than 30 pictures a second");
    r.key(false);
    check(r.model.startTwoToneTest(), "a test starts on the real timer");
    const auto signal = tones(1.0, kPa);
    for (int i = 0; i < 4 && r.model.diagnostic().state == State::Running; ++i) { r.play(signal); }
    check(r.model.diagnostic().latest && r.model.diagnostic().latest->measurement.valid, "and its thread delivers the result");
    r.model.stopTwoToneTest();
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"}), "after one key-down");
    r.model.setViewVisible(&view, false);
}

// The 4O3A devices: their own connection comes first, the radio's relay after it.
void geniusPower()
{
    const QString kTuner = QStringLiteral("tgxl");
    const QString kAmp = QStringLiteral("pgxl");
    using Access = PeripheralConnectionTestAccess;
    TxLinearityReplay r;
    MeterModel& meters = r.radio.meterModel();
    const auto near = [](std::optional<double> watts, double wanted) { return watts && std::abs(*watts - wanted) < 0.01 * wanted; };
    const auto relay = [&](int index, quint32 handle) {
        MeterDef forward;
        forward.index = index;
        forward.source = QStringLiteral("AMP");
        forward.sourceIndex = int(handle);
        forward.name = QStringLiteral("FWD");
        forward.unit = QStringLiteral("dBm");
        meters.defineMeter(forward);
    };
    meters.setTgxlHandle(0x43000001u);
    meters.setAmpHandle(0x42000001u);
    relay(77, 0x43000001u);
    relay(78, 0x42000001u);
    const auto relayed = [&](int index) { meters.updateValues({quint16(index)}, {qint16(50 * 128)}); };   // 100 W

    TgxlConnection tunerLink;
    TunerModel& tuner = r.radio.tunerModel();
    tuner.setDirectConnection(&tunerLink);
    relayed(77);
    check(!r.model.power(kTuner).connected, "no tuner, no reading");
    tuner.setHandle(QStringLiteral("0x43000001"));
    relayed(77);
    auto now = r.model.power(kTuner);
    check(near(now.watts, 100.0) && now.fullScaleWatts == 200.0, "without its own connection the relay is read, on the barefoot scale");

    Access::open(tunerLink, "V1.2.17\n");
    check(tuner.hasDirectConnection(), "the tuner is connected");
    relayed(77);
    check(near(r.model.power(kTuner).watts, 100.0), "the relay goes on until it speaks");
    QThread::msleep(MeterModel::kTxMeterStaleMs + 50);
    Access::receive(tunerLink, "S0|status fwd=40.0 peak=43.0 swr=-60.0\n");   // 10 W, 20 W
    relayed(77);
    now = r.model.power(kTuner);
    check(near(now.watts, 10.0) && near(now.peakWatts, 19.95), "then its own reading and peak count");
    Access::receive(tunerLink, "S0|status fwd=0.0 peak=43.0 swr=-60.0\n");    // between two syllables
    now = r.model.power(kTuner);
    check(now.watts && *now.watts > 5.0 && now.nowWatts < 0.01 && near(now.peakWatts, 19.95),
          "the bar follows the sample, the watts are averaged");
    QThread::msleep(1050);
    relayed(77);
    check(near(r.model.power(kTuner).watts, 100.0), "silent for a second, the relay is back");

    PgxlConnection ampLink;
    AmpModel& amp = r.radio.amplifier();
    amp.setDirectConnection(&ampLink);
    AmpDelta delta;
    delta.handle = QStringLiteral("0x42000001");
    delta.detectedModel = QStringLiteral("PowerGeniusXL");
    amp.applyChanges(delta);
    meters.setAmpHandle(0x42000001u);
    relayed(78);
    check(near(r.model.power(kAmp).watts, 100.0), "the amplifier's relay");
    Access::open(ampLink, "V3.8.9\n");
    QThread::msleep(MeterModel::kTxMeterStaleMs + 50);
    Access::receive(ampLink, "R1|0|state=TRANSMIT_A fwd=42.2 peakfwd=43.6 swr=-60.0\n");
    relayed(78);
    now = r.model.power(kAmp);
    check(near(now.watts, 16.6) && near(now.peakWatts, 22.9), "gives way to its own connection as well");
    Access::close(ampLink);
    check(near(r.model.power(kAmp).watts, 16.6), "the zero of a lost connection is no reading");
    relayed(78);
    check(near(r.model.power(kAmp).watts, 100.0), "and the relay takes over at once");

    const auto listed = r.model.powerSources();
    check(listed.size() == 3 && listed[1].name == QLatin1String("PGXL") && listed[2].name == QLatin1String("TGXL"),
          "both are listed by name");
    amp.setDirectConnection(nullptr);
    tuner.setDirectConnection(nullptr);
}

// The bar's sources: each only while it is there and current.
void outputPower()
{
    using Kind = TxLinearityModel::PowerKind;
    const QString kRadio = TxLinearityModel::kRadioPower;
    const QString kMeter = QStringLiteral("lp100a");
    TxLinearityReplay r;
    const auto names = [&] {
        QStringList out;
        for (const auto& s : r.model.powerSources()) { out << s.name; }
        return out;
    };
    check(r.model.powerSource() == kRadio && names() == QStringList{QStringLiteral("Radio")}, "the radio, and nothing that is not there");
    r.radio.meterModel().updateValues({1, 2}, {qint16(40 * 128), qint16(128)});
    const auto own = r.model.power(kRadio);
    check(own.connected && own.watts && *own.watts > 0.1 && own.peakWatts >= *own.watts && own.fullScaleWatts == 100.0,
          "the radio's power, on its scale");

    r.model.reportPower(kMeter, 82.5, 100.0);
    check(!r.model.power(kMeter).connected, "a reading alone lists nothing");
    r.model.setPowerDevice({kMeter, QStringLiteral("LP-100A"), Kind::Wattmeter});
    check(r.model.power(kMeter).connected && !r.model.power(kMeter).watts, "there, and silent so far");
    r.model.setPowerDevice({QStringLiteral("spe"), QStringLiteral("SPE 1.5K-FA"), Kind::Amplifier});
    r.model.setPowerDevice({QStringLiteral("acom"), QStringLiteral("ACOM"), Kind::Amplifier});
    check(names() == QStringList({QStringLiteral("Radio"), QStringLiteral("ACOM"), QStringLiteral("SPE 1.5K-FA"), QStringLiteral("LP-100A")}),
          "each device by its name: radio, amplifiers, wattmeters");
    r.model.reportPower(kMeter, 82.5, 100.0);
    r.model.reportPower(QStringLiteral("acom"), 640.0);
    r.model.setPowerDevice({kMeter, QStringLiteral("LP-100A"), Kind::Wattmeter});
    check(r.model.power(kMeter).watts == 82.5 && r.model.power(QStringLiteral("acom")).watts == 640.0
              && !r.model.power(QStringLiteral("spe")).watts, "each with its own reading");
    QThread::msleep(MeterModel::kTxMeterStaleMs + 50);
    check(r.model.power(kMeter).connected && !r.model.power(kMeter).watts && !r.model.power(kRadio).watts,
          "an old reading is no reading");

    r.model.setPowerSource(kMeter);
    r.model.removePowerDevice(kMeter);
    check(!r.model.power(kMeter).connected && !names().contains(QStringLiteral("LP-100A"))
              && r.model.powerSource() == kRadio, "gone, it leaves the list and the radio stands in");
    r.model.setPowerDevice({kMeter, QStringLiteral("LP-100A"), Kind::Wattmeter});
    check(r.model.powerSource() == kMeter, "and back, it is the choice again");
    TxLinearityReplay again;
    check(again.model.powerSource() == kRadio, "after a restart the radio, until the meter answers");
    again.model.setPowerDevice({kMeter, QStringLiteral("LP-100A"), Kind::Wattmeter});
    check(again.model.powerSource() == kMeter, "then the choice that was kept");
    r.model.setPowerSource(kRadio);
    check(r.txCommands.isEmpty(), "and none of it keys");
}

void unsupported()
{
    RadioModel radio;
    TxLinearityModel model(radio);
    check(model.diagnostic().state == State::Unavailable && !model.diagnostic().reason.isEmpty(), "no radio: explained");
    check(!model.startTwoToneTest() && !model.connectFeedback(QStringLiteral("0x40000001")), "and nothing starts");
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-tx-linearity-model"));
    QCoreApplication app(argc, argv);
    DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });
    AppSettings::instance().load();
    liveNeverKeys();
    feedbackStartsByItself();
    anotherInput();
    nothingWhenHidden();
    feedbackSurvivesHiding();
    keyedWithoutSamples();
    tuneModeIsTheOperators();
    tuneModeComesBack();
    overloadedRun();
    outputPower();
    geniusPower();
    changesDuringATest();
    stopInReach();
    withdrawnWhileKeying();
    bandEdge();
    iqRateComesBack();
    packetGap();
    knownDistortion();
    refusals();
    aborts();
    correction();
    realThreads();
    unsupported();
    // No event loop runs here, so whatever was handed to deleteLater() on this
    // thread is still waiting.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    std::printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
