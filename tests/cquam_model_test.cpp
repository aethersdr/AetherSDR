// CquamModel: the radio is muted only while decoded stereo can actually be
// heard, and nothing is emitted while the station is keyed.
#include "PanControlTestFixture.h"
#include "IqStatusFixture.h"
#include "models/CquamModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSignalSpy>

#include <cmath>
#include <cstdio>
#include <numbers>

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool passed, const char* message)
{
    std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", message);
    failures += !passed;
}

// A C-QUAM stereo composite centred in the IQ window: two tones and the pilot.
QVector<float> stereoIq(double seconds)
{
    constexpr double rate = 48000.0;
    constexpr double twoPi = 2.0 * std::numbers::pi;
    const int frames = static_cast<int>(rate * seconds);
    QVector<float> iq(2 * frames);
    for (int n = 0; n < frames; ++n) {
        const double t = n / rate;
        const double l = 0.3 * std::sin(twoPi * 400.0 * t);
        const double r = 0.2 * std::sin(twoPi * 1000.0 * t);
        const double phase = std::atan2((l - r) + 0.04 * std::sin(twoPi * 25.0 * t), 1.0 + l + r);
        const double a = 0.3 * (1.0 + l + r);
        iq[2 * n] = static_cast<float>(a * std::cos(phase));
        iq[2 * n + 1] = static_cast<float>(a * std::sin(phase));
    }
    return iq;
}

void spin(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}

struct Fixture : PanControlFixture {
    const QString pan = QStringLiteral("0x40000001");
    CquamModel cquam{radio};
    quint32 nextStreamId{0x100};
    quint32 streamId{0};

    Fixture()
    {
        backend->setAudioCommandSinkForTest([this](const QString& command, FlexBackend::CommandReply reply,
                                                   const AudioControlGuard& guard) {
            if (!backend->admit || !guard.permits()) { return false; }
            backend->writes.push_back({command, [reply](const RadioControlReply& result) {
                if (reply) { reply(result.code, result.message); }
            }});
            return true;
        });
        publish(pan);
        addSlice(0);
    }
    void addSlice(int id)
    {
        status(QStringLiteral("slice %1").arg(id),
               {{"in_use", "1"}, {"client_handle", "0x71"}, {"RF_frequency", "14.1"},
                {"mode", "AM"}, {"pan", pan}, {"audio_mute", "0"}});
    }
    SliceModel* slice(int id = 0) { return radio.slice(id); }
    // Answers the newest IQ stream create and reports the stream.
    bool confirmStream()
    {
        for (size_t i = backend->writes.size(); i-- > 0;) {
            if (backend->writes[i].command.startsWith(QStringLiteral("stream create type=dax_iq"))) {
                streamId = nextStreamId++;
                backend->answer(i, {RadioControlReply::Kind::Accepted, 0,
                                    QStringLiteral("0x%1").arg(streamId, 0, 16)});
                report(QStringLiteral("0x00000000"));
                report(pan);
                return true;
            }
        }
        return false;
    }
    void report(const QString& boundPan)
    {
        radio.daxIqModel().applyStreamDelta(
            iqStatus(streamId, {{"daxiq_channel", "1"}, {"daxiq_rate", "48000"}, {"pan", boundPan}}));
    }
    void feed(double seconds)
    {
        const QVector<float> iq = stereoIq(seconds);
        for (int at = 0; at < iq.size(); at += 2048) {
            emit radio.daxIqModel().iqSamplesReady(1, iq.mid(at, 2048), 48000);
        }
    }
};

void testOutputLoss()
{
    Fixture f;
    f.cquam.setForSlice(0, true);
    check(f.confirmStream(), "stream requested for slice 0");
    f.feed(3.0);
    check(f.slice()->flexAudioMute() && f.slice()->cquamPilotLocked(), "stereo replaces the radio audio");

    f.cquam.setOutputAvailable(false);
    check(!f.slice()->flexAudioMute() && !f.slice()->audioMute(), "PC Audio off gives the radio its audio back");
    check(!f.slice()->cquamPilotLocked(), "and clears ST");
    f.feed(1.0);
    check(!f.slice()->flexAudioMute(), "IQ that keeps arriving does not mute it again");

    f.cquam.setOutputAvailable(true);
    f.feed(1.0);
    check(f.slice()->flexAudioMute(), "PC Audio on resumes stereo");
}

void testStartWithoutOutput()
{
    Fixture f;
    f.cquam.setOutputAvailable(false);
    QSignalSpy messages(&f.cquam, &CquamModel::statusMessage);
    f.cquam.setForSlice(0, true);
    f.confirmStream();
    f.feed(1.0);
    check(!f.slice()->flexAudioMute(), "starting with PC Audio off never mutes the radio");
    check(messages.count() == 1, "and says why");
}

void testTransmit()
{
    Fixture f;
    f.cquam.setForSlice(0, true);
    f.confirmStream();
    f.feed(2.0);
    QSignalSpy audio(&f.cquam, &CquamModel::audioReady);
    f.status(QStringLiteral("interlock"), {{"state", "TRANSMITTING"}, {"source", "SW"}, {"tx_client_handle", "0x71"}});
    check(f.radio.isRadioTransmitting(), "radio reports transmit");
    f.feed(0.5);
    check(audio.count() == 0, "nothing is played while keyed");
    spin(900);
    check(f.slice()->flexAudioMute(), "a quiet IQ stream during transmit is not a stall");
    f.status(QStringLiteral("interlock"), {{"state", "UNKEY_REQUESTED"}, {"tx_client_handle", "0x71"}});
    spin(300);
    f.feed(0.5);
    check(audio.count() == 0, "nothing is played until the unkey settles");
    f.status(QStringLiteral("interlock"), {{"state", "READY"}, {"tx_client_handle", "0x00000000"}});
    spin(50);
    f.feed(0.5);
    check(audio.count() == 0, "the hold keeps it silent just after the radio settles");
    spin(300);   // past the unkey hold
    f.feed(0.5);
    check(audio.count() > 0, "audio resumes on unkey");

    f.radio.setFullDuplex(true);
    audio.clear();
    f.status(QStringLiteral("interlock"), {{"state", "TRANSMITTING"}, {"source", "SW"}, {"tx_client_handle", "0x71"}});
    f.feed(0.5);
    check(audio.count() > 0, "full duplex keeps playing while keyed");
}

void testStall()
{
    Fixture f;
    f.cquam.setForSlice(0, true);
    f.confirmStream();
    f.feed(3.0);
    spin(1200);
    check(!f.slice()->flexAudioMute() && !f.slice()->cquamPilotLocked(), "a stalled stream restores mono and clears ST");
}
void testMoveBetweenSlices()
{
    Fixture f;
    f.addSlice(1);
    f.cquam.setForSlice(0, true);
    f.confirmStream();
    f.feed(1.0);
    const quint32 first = f.streamId;
    f.cquam.setForSlice(1, true);
    check(f.cquam.sliceId() == 1 && f.slice(1)->cquamEnabled(), "Stereo moves to another slice at the first request");
    f.radio.daxIqModel().handleStreamRemoved(first);
    check(f.confirmStream() && f.streamId != first, "the new stream is requested once the old one is gone");
    f.feed(1.0);
    check(f.slice(1)->flexAudioMute() && !f.slice(0)->flexAudioMute(), "and plays on the new slice");
}

void testRefused()
{
    Fixture f;
    f.cquam.setForSlice(0, true);
    for (size_t i = f.backend->writes.size(); i-- > 0;) {
        if (f.backend->writes[i].command.startsWith(QStringLiteral("stream create type=dax_iq"))) {
            f.backend->answer(i, {RadioControlReply::Kind::Refused, 0x50000000, {}});
            break;
        }
    }
    spin(50);
    check(f.cquam.sliceId() == -1 && !f.slice()->cquamEnabled(), "a refused stream turns Stereo off");
}

void testMovedToAnotherPan()
{
    Fixture f;
    f.cquam.setForSlice(0, true);
    f.confirmStream();
    f.feed(1.0);
    f.report(QStringLiteral("0x40000009"));
    check(!f.radio.daxIqModel().stream(1).panId.isEmpty(), "another pan takes the channel");
    spin(50);
    check(f.cquam.sliceId() == -1 && !f.slice()->flexAudioMute(), "Stereo stops and mono returns");
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });
    testOutputLoss();
    testStartWithoutOutput();
    testTransmit();
    testStall();
    testMoveBetweenSlices();
    testRefused();
    testMovedToAnotherPan();
    std::printf("%s\n", failures ? "FAILED" : "ALL PASSED");
    return failures ? 1 : 0;
}
