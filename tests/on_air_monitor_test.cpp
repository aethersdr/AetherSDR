// REC with ON AIR: it waits for the operator's transmission, records both
// versions, gives the receiver back and never keys or plays into an open
// microphone.
#include "TxLinearityReplay.h"

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/ClientPuduMonitor.h"
#include "core/TxLinearitySettings.h"
#include "models/OnAirMonitor.h"

#include <QObject>
#include <QTemporaryDir>
#include <QTest>

#include <cstdio>

using namespace AetherSDR;

namespace {

using State = OnAirMonitor::State;
using Feedback = TxLinearityModel::FeedbackState;
int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    failures += ok ? 0 : 1;
}

struct Rig {
    TxLinearityReplay r;
    ClientPuduMonitor monitor;
    OnAirMonitor onAir{monitor, r.model};
    int plays = 0;        // attempts; a machine without a sound card ends them at once
    bool playedWhileKeyed = false;
    bool muted = false;

    explicit Rig(bool connected = true) : r(true, true)
    {
        QObject::connect(&monitor, &ClientPuduMonitor::playbackStarted, &onAir, [this] {
            playedWhileKeyed = playedWhileKeyed || r.model.voiceKeyed();
        });
        QObject::connect(&monitor, &ClientPuduMonitor::muteRxRequested, &onAir, [this](bool on) { plays += on ? 0 : 1; muted = on; });
        if (connected) { arm(); }
    }
    void arm()
    {
        onAir.setOnAir(true);
        onAir.toggleRecord();
        r.answerStream(0x120);
        r.play(TxLinearityReplay::noise(0.2));
    }
    // A tone of 1 kHz in the operator's sideband, and the chain's audio with it.
    void talk(double seconds, double level = 0.1)
    {
        TxLinearityReplay::Samples x(std::size_t(seconds * TxLinearityReplay::kRate));
        for (std::size_t i = 0; i < x.size(); ++i) {
            x[i] = std::polar(level, 2.0 * M_PI * (TxLinearityReplay::kCarrierHz + 1000.0) * double(i) / TxLinearityReplay::kRate);
        }
        QByteArray chain(qsizetype(seconds * 24000) * 4, Qt::Uninitialized);
        auto* s = reinterpret_cast<std::int16_t*>(chain.data());
        for (qsizetype i = 0; i < chain.size() / 4; ++i) {
            s[2 * i] = s[2 * i + 1] = std::int16_t(8000.0 * std::sin(2.0 * M_PI * 1000.0 * double(i) / 24000.0));
        }
        monitor.feedTxPostDsp(chain);
        r.play(x);
    }
    void tail() { QTest::qWait(OnAirMonitor::kTailMs + 100); }
    bool removed() const
    {
        const auto all = r.backend->commands();
        return std::any_of(all.begin(), all.end(), [](const QString& c) { return c.startsWith(QLatin1String("stream remove")); });
    }
};

double toneShare(const txlin::OnAirTake& take)
{
    std::complex<double> sum;
    double power = 0.0;
    const std::size_t n = take.stereo.size() / 2;
    for (std::size_t i = 0; i < n; ++i) {
        const double v = double(take.stereo[2 * i]) / 32767.0;
        sum += v * std::polar(1.0, -2.0 * M_PI * 1000.0 * double(i) / 24000.0);
        power += v * v;
    }
    return power > 0.0 ? 2.0 * std::norm(sum) / double(n) / power : 0.0;
}

void aTransmission()
{
    Rig t;
    check(t.r.model.feedback().state == Feedback::Connected, "REC gets the sampler with no Linearity page open");
    check(t.onAir.state() == State::Waiting && !t.monitor.isRecording(), "and waits: nothing is recorded yet");
    check(t.r.txCommands.isEmpty() && !t.r.radio.isRadioTransmitting(), "it does not key the radio");
    t.r.clear();
    t.r.key(true);
    check(t.onAir.state() == State::Recording && t.monitor.isRecording(), "the operator's PTT starts it");
    t.talk(2.0);
    t.r.key(false);
    check(t.monitor.isRecording(), "the last words are waited for");
    t.tail();
    check(!t.monitor.isRecording() && t.onAir.state() == State::Idle, "the unkey ends it");
    check(t.monitor.hasOnAir() && toneShare(t.monitor.onAir()) > 0.95, "what went out is there, at its pitch");
    check(!t.monitor.onAir().overloaded && t.onAir.notice().isEmpty(), "with nothing to complain about");
    t.onAir.setOnAir(false);
    check(t.monitor.hasRecording(), "and so is what AetherTX sent");
    check(t.removed() && t.r.model.feedback().state == Feedback::NotSetUp, "the receiver is given back");
    check(t.r.txCommands.isEmpty(), "and still nothing was keyed");
    t.onAir.toggleRecord();
    check(t.monitor.isRecording() && !t.monitor.hasOnAir(), "with ON AIR off REC records at once, as before");
    t.talk(0.5);
    t.onAir.toggleRecord();
    check(!t.monitor.isRecording() && t.monitor.hasRecording() && !t.monitor.hasOnAir(), "and until it is clicked again");
}

void cancelled()
{
    Rig t;
    t.r.clear();
    t.onAir.toggleRecord();
    check(t.onAir.state() == State::Idle && t.removed(), "a second click ends the wait and frees the receiver");
    t.r.key(true);
    check(!t.monitor.isRecording(), "a transmission after that is not recorded");
    t.r.key(false);
    Rig u;
    u.onAir.setOnAir(false);
    check(u.onAir.state() == State::Idle, "so does switching ON AIR off");
    Rig v;
    v.onAir.setSending(true);
    v.r.key(true);
    v.onAir.toggleRecord();
    check(v.onAir.state() == State::Idle && !v.monitor.isRecording(), "SEND's own transmission is never recorded as the operator's");
    v.r.key(false);
    v.onAir.setSending(false);
}

void tuneIsNotVoice()
{
    Rig t;
    t.r.radioTuning(true);
    QCoreApplication::sendPostedEvents();
    check(!t.monitor.isRecording(), "a tune carrier starts nothing");
    t.r.radioTuning(false);
    QCoreApplication::sendPostedEvents();
    check(t.onAir.state() == State::Waiting, "and the wait goes on");
}

void fullWhileKeyed()
{
    Rig t;
    t.r.key(true);
    t.talk(1.0);
    t.monitor.feedTxPostDsp(QByteArray(ClientPuduMonitor::kMaxBytes, '\1'));
    QCoreApplication::processEvents();
    check(!t.monitor.isRecording(), "a full buffer ends the recording");
    check(t.onAir.playbackPending() && t.plays == 0, "nothing plays while the operator still transmits");
    t.onAir.togglePlay();
    check(!t.monitor.isPlaying() && !t.playedWhileKeyed, "not even when PLAY is clicked");
    const int before = t.plays;
    t.r.key(false);
    check(!t.onAir.playbackPending() && (t.monitor.isPlaying() || t.plays > before), "it plays after the unkey");
    t.r.key(true);
    check(!t.monitor.isPlaying(), "and keying ends a playback");
}

void tooStrong()
{
    Rig t;
    t.r.key(true);
    t.talk(1.0, 60.0);
    t.r.key(false);
    t.tail();
    check(t.monitor.onAir().overloaded && !t.onAir.notice().isEmpty(), "an overdriven sampler is said so");
}

void nothingArrives()
{
    Rig t;
    t.r.key(true);
    t.monitor.feedTxPostDsp(QByteArray(48000, '\1'));
    t.r.key(false);
    t.tail();
    check(!t.monitor.hasOnAir() && !t.onAir.notice().isEmpty(), "a silent sampler is said so");
    t.onAir.setOnAir(false);
    check(t.monitor.hasRecording(), "and AetherTX's version is still there");
    // The folder is shared: the voice is for its owner only, also over an old file.
    const QString file = QDir::temp().filePath(QStringLiteral("pudu_monitor.wav"));
    QFile::setPermissions(file, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadOther);
    t.monitor.startRecording();
    t.monitor.feedTxPostDsp(QByteArray(48000, '\1'));
    t.monitor.stopRecording();
#ifndef Q_OS_WIN
    check(QFile::exists(file) && !(QFile::permissions(file) & (QFileDevice::ReadGroup | QFileDevice::ReadOther)),
          "nobody else can read the recording");
#endif
}

void refused()
{
    Rig t(false);
    t.r.status(QStringLiteral("slice 0"), {{"mode", "CW"}});
    t.onAir.setOnAir(true);
    t.onAir.toggleRecord();
    check(t.onAir.state() == State::Idle && !t.onAir.notice().isEmpty(), "CW is refused with a reason");
    Rig u(false);
    u.r.key(true);
    u.onAir.setOnAir(true);
    u.onAir.toggleRecord();
    check(u.onAir.state() == State::Idle && !u.onAir.notice().isEmpty(), "and so is REC in the middle of a transmission");
    u.r.key(false);
    u.onAir.toggleRecord();
    u.r.answerStream(0x121);
    u.r.play(TxLinearityReplay::noise(0.2));
    check(u.onAir.state() == State::Waiting && u.onAir.notice().isEmpty(), "it works after it");
    u.r.backend->connected = false;
    u.r.dropConnection();
    QCoreApplication::sendPostedEvents();
    check(u.onAir.state() == State::Idle, "a lost radio ends the wait");
    check(!u.onAir.available() && !u.onAir.onAir(), "and without one ON AIR is off");
    u.onAir.toggleRecord();
    check(u.monitor.isRecording(), "so REC records AetherTX");
    u.monitor.feedTxPostDsp(QByteArray(48000, '\1'));
    u.onAir.toggleRecord();
    check(u.monitor.hasRecording(), "and PLAY has it");
}

// Another REC before the unkey, refused: receive audio must come back.
void pendingPlaybackDropped()
{
    Rig t;
    t.r.key(true);
    t.talk(1.0);
    t.onAir.toggleRecord();
    check(t.onAir.playbackPending() && t.muted, "stopped while keyed, the playback waits");
    t.r.status(QStringLiteral("slice 0"), {{"mode", "CW"}});
    t.onAir.toggleRecord();
    check(t.onAir.state() == State::Idle && !t.onAir.notice().isEmpty(), "another REC is refused");
    check(!t.muted && !t.onAir.playbackPending(), "and leaves receive audio on");
    t.r.key(false);
    check(!t.muted, "also after it");
}

// The coupler behind the amplifier: another antenna, full duplex, muted slices.
enum class Ending { Unkey, Cancel, StopWhileKeyed };
void samplerInput(Ending ending)
{
    Rig t(false);
    TxLinearityReplay& r = t.r;
    std::size_t answered = 0;
    quint32 nextStream = 0x200;
    const auto answer = [&] {
        for (int pass = 0; pass < 4; ++pass) {
            for (; answered < r.backend->writes.size(); ++answered) {
                const QString command = r.backend->writes[answered].command;
                if (command.startsWith(QLatin1String("stream create type=dax_iq"))) {
                    const quint32 id = ++nextStream;
                    r.channel = command.section(QStringLiteral("daxiq_channel="), 1).section(QLatin1Char(' '), 0, 0).toInt();
                    r.streamId = id;
                    r.backend->answer(answered, {RadioControlReply::Kind::Accepted, 0, QStringLiteral("0x%1").arg(id, 0, 16)});
                    r.report(r.pan, int(TxLinearityReplay::kRate));
                } else if (command.startsWith(QLatin1String("stream remove"))) {
                    r.radio.daxIqModel().handleStreamRemoved(command.section(QLatin1Char(' '), 2, 2).toUInt(nullptr, 0));
                } else if (command.startsWith(QLatin1String("radio set full_duplex_enabled="))) {
                    r.backend->answer(answered);
                } else if (command.contains(QLatin1String("rxant="))) {
                    r.status(QStringLiteral("display pan %1").arg(r.pan),
                             {{"rxant", command.section(QStringLiteral("rxant="), 1).section(QLatin1Char(' '), 0, 0)}});
                }
                QCoreApplication::sendPostedEvents();
            }
        }
    };
    r.status(QStringLiteral("display pan %1").arg(r.pan), {{"ant_list", "ANT1,ANT2,RX_A,RX_B"}});
    r.status(QStringLiteral("slice 0"), {{"tx_ant_list", "ANT1,ANT2"}});
    {
        QObject page;   // the operator chooses it once on the Linearity page
        r.model.setViewVisible(&page, true);
        answer();
        r.model.chooseFeedbackInput(QStringLiteral("RX_A"));
        answer();
        r.model.setViewVisible(&page, false);
        answer();
    }
    const auto home = [&] {
        return r.radio.panadapter(r.pan)->rxAntenna() == QLatin1String("ANT1") && !r.radio.fullDuplexEnabled()
            && !r.radio.txSlice()->audioMute() && TxLinearitySettings::owedReceiver(r.radio.settingsScope()).isEmpty();
    };
    check(home(), "RX_A is chosen, and with the page closed the receiver is at home");
    t.onAir.setOnAir(true);
    t.onAir.toggleRecord();
    check(t.onAir.state() == State::Preparing, "REC is not ready before the receiver is");
    answer();
    r.play(TxLinearityReplay::noise(1.2));
    answer();
    check(t.onAir.state() == State::Waiting && t.onAir.input() == QLatin1String("RX_A"), "then it waits, for RX_A");
    check(r.radio.panadapter(r.pan)->rxAntenna() == QLatin1String("ANT1") && r.radio.fullDuplexEnabled()
              && !r.radio.txSlice()->audioMute(), "while the operator hears the band");
    if (ending == Ending::Cancel) {
        t.onAir.toggleRecord();
    } else {
        r.key(true);
        answer();
        check(r.radio.panadapter(r.pan)->rxAntenna() == QLatin1String("RX_A") && r.radio.txSlice()->audioMute(),
              "on the air it listens to RX_A, with the slice muted");
        t.talk(1.0);
        if (ending == Ending::StopWhileKeyed) {
            t.onAir.toggleRecord();
            answer();
            check(r.radio.panadapter(r.pan)->rxAntenna() == QLatin1String("RX_A"), "the receiver stays put on the air");
            r.key(false);
        } else {
            r.key(false);
            t.tail();
        }
        check(t.monitor.hasOnAir(), "RX_A was recorded");
    }
    answer();
    check(home(), ending == Ending::Cancel ? "cancelled, it is all back"
              : ending == Ending::Unkey ? "after the unkey it is all back" : "stopped on the air, it is all back after the unkey");
}

// The page closes while REC waits: the run must not go on behind it.
void besideARun()
{
    Rig t(false);
    QObject view;
    t.r.model.setViewVisible(&view, true);
    t.r.answerStream(0x120);
    t.r.play(TxLinearityReplay::noise(0.2));
    t.onAir.setOnAir(true);
    t.onAir.toggleRecord();
    check(t.onAir.state() == State::Waiting, "REC joins a running feedback");
    t.r.model.recordRun(TxLinearityModel::RunSlot::A);
    t.r.clear();
    t.r.model.setViewVisible(&view, false);
    check(!t.r.model.recordingRun(), "closing the page finishes its run");
    check(!t.removed() && t.r.model.feedback().state == Feedback::Connected, "while REC keeps the sampler");
    t.onAir.cancelWaiting();
    check(t.removed(), "until it is done");
}

}  // namespace

int main(int argc, char** argv)
{
    QTemporaryDir temp;
    qputenv("TMPDIR", temp.path().toUtf8());   // the monitor writes its WAV files there
    TestSettingsProfile profile(QStringLiteral("aether-on-air-monitor"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });
    aTransmission();
    cancelled();
    tuneIsNotVoice();
    fullWhileKeyed();
    tooStrong();
    nothingArrives();
    refused();
    pendingPlaybackDropped();
    for (const Ending e : {Ending::Unkey, Ending::Cancel, Ending::StopWhileKeyed}) { samplerInput(e); }
    besideARun();
    std::printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
