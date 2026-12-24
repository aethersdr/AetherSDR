// Shared generated-audio transmitter (RFC #4214): the key → send → drain →
// unkey sequence against a scripted route — Flex (stream first), HL2 (no
// stream, command-edge PTT) and Icom (radio PTT readback) answers, plus every
// fail-closed path. No radio, no audio device.
// Run: ./build/generated_audio_transmitter_test

#include "FakeTxAudioRoute.h"
#include "core/GeneratedAudioTransmitter.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>

using namespace AetherSDR;
using Outcome = GeneratedAudioTransmitter::Outcome;
using Phase = GeneratedAudioTransmitter::Phase;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-60s %s\n", ok ? "[ OK ]" : "[FAIL]", name, detail.c_str());
    if (!ok) ++g_failed;
}

GeneratedAudioTiming fastTiming()
{
    GeneratedAudioTiming t;
    t.streamWaitMs = 150;
    t.settleMs = 5;
    t.pttConfirmMs = 150;
    t.leadMs = 5;
    t.chunkMs = 5;
    t.leadBufferMs = 20;
    t.finishWaitMs = 200;
    t.tailMs = 10;
    return t;
}

// ms of 24 kHz stereo float32, a ramp so order and content are checkable.
QByteArray audio(int ms)
{
    const int frames = 24 * ms;
    QByteArray pcm(frames * GeneratedAudioTransmitter::kFrameBytes, Qt::Uninitialized);
    auto* f = reinterpret_cast<float*>(pcm.data());
    for (int i = 0; i < frames; ++i)
        f[2 * i] = f[2 * i + 1] = float(i % 1000) / 1000.0f;
    return pcm;
}

struct Result {
    bool done = false;
    Outcome outcome = Outcome::Completed;
    QString reason;
    qint64 atMs = -1;
};

struct Harness {
    FakeTxAudioRoute route;
    GeneratedAudioTransmitter tx;
    Result result;

    explicit Harness(GeneratedAudioTiming timing = fastTiming())
        : tx(&route, nullptr, timing)
    {
        route.tx = &tx;
        QObject::connect(&tx, &GeneratedAudioTransmitter::finished,
                         [this](Outcome o, const QString& r) {
                             result = {true, o, r, route.clock.elapsed()};
                         });
    }

    // Spin the event loop until finished or ms pass; true if finished.
    bool waitDone(int ms = 2000)
    {
        QElapsedTimer t;
        t.start();
        while (!result.done && t.elapsed() < ms)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        return result.done;
    }
    void spin(int ms)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
    }
    std::string trace() const { return route.calls.join(",").toStdString(); }
};

// CONSTRUCTED: a keyboard source in the shape of RTTY, without its tones. Every
// character lasts kCharFrames and carries its own code in every frame, so what
// was sent reads back as text. With nothing typed it idles on '_', as RTTY does
// on LTRS; endOver() is the operator's Stop.
struct KeyboardSource : GeneratedAudioSource {
    // 20.8 ms: not a whole number of pacer ticks, so the end of the audio falls
    // inside a read.
    static constexpr int kCharFrames = 500;
    std::string queue;
    bool dry = false;                    // give less than asked, without an end
    std::function<void()> onRead;
    int reads = 0;
    int readsAfterEnd = 0;
    qint64 given = 0;
    qint64 firstReadMs = -1;
    qint64 maxAheadFrames = 0;           // beyond real time since the first read
    QElapsedTimer clock;

    KeyboardSource() { clock.start(); }
    void endOver() { m_stop = true; }

    int readFrames(float* out, int frames) override
    {
        ++reads;
        if (atEnd()) ++readsAfterEnd;
        if (firstReadMs < 0) firstReadMs = clock.elapsed();
        if (onRead) onRead();
        const int want = dry ? frames / 2 : frames;
        int n = 0;
        for (; n < want; ++n) {
            if (m_left == 0) {
                if (queue.empty() && m_stop) break;
                m_char = queue.empty() ? '_' : queue.front();
                if (!queue.empty()) queue.erase(0, 1);
                m_left = kCharFrames;
            }
            out[2 * n] = out[2 * n + 1] = float(m_char);
            --m_left;
        }
        given += n;
        maxAheadFrames = std::max(maxAheadFrames, given - 24 * (clock.elapsed() - firstReadMs));
        return n;
    }
    bool atEnd() const override { return m_stop && queue.empty() && m_left == 0; }

    // What was sent, one letter per character; '?' where one is cut short or
    // the two channels differ.
    static std::string text(const QByteArray& sent)
    {
        const auto* f = reinterpret_cast<const float*>(sent.constData());
        const qsizetype frames = sent.size() / GeneratedAudioTransmitter::kFrameBytes;
        std::string out;
        for (qsizetype at = 0; at < frames; at += kCharFrames) {
            bool whole = at + kCharFrames <= frames;
            for (qsizetype i = at; whole && i < at + kCharFrames; ++i)
                whole = f[2 * i] == f[2 * at] && f[2 * i + 1] == f[2 * at];
            out += whole ? char(f[2 * at]) : '?';
        }
        return out;
    }

private:
    char m_char = '_';
    int m_left = 0;
    bool m_stop = false;
};

bool ordered(const QStringList& calls, const QStringList& expected)
{
    int from = 0;
    for (const QString& c : expected) {
        const int i = calls.indexOf(c, from);
        if (i < 0) return false;
        from = i + 1;
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // Flex: no stream yet → request it, touch nothing else until it arrives,
    // then claim → key → send every byte → barrier → drain + tail → unkey.
    {
        Harness h;
        h.route.needs = true;
        h.route.drainMs = 40;
        const QByteArray pcm = audio(100);
        QString err;
        const bool started = h.tx.start(pcm, err);
        h.spin(30);
        // The request is admitted before the wait, so it is held across it; the
        // path is still unclaimed and the radio unkeyed.
        const bool waited = h.tx.phase() == Phase::WaitingForStream
                            && h.route.calls == QStringList{"requestStream", "admit"};
        h.route.ready = true;
        h.tx.onStreamReady();
        const bool done = h.waitDone();
        const qint64 finishAt = h.route.timeOf("finish");
        const qint64 offAt = h.route.timeOf("keyOff");
        report("flex_waits_for_stream_then_sends_all_and_unkeys_after_drain",
               started && waited && done && h.result.outcome == Outcome::Completed
                   && ordered(h.route.calls, {"requestStream", "admit", "claim", "keyOn",
                                              "send", "finish", "keyOff", "release", "clear"})
                   && h.route.sent == pcm && offAt - finishAt >= 40 + 10 && !h.tx.isActive(),
               h.trace() + " drainHold=" + std::to_string(offAt - finishAt));
    }

    // The stream never arrives: fail closed without keying or claiming.
    {
        Harness h;
        h.route.needs = true;
        QString err;
        h.tx.start(audio(50), err);
        const bool done = h.waitDone();
        report("stream_that_never_arrives_fails_without_keying",
               done && h.result.outcome == Outcome::Failed
                   && h.result.reason.contains("did not arrive")
                   && !h.route.calls.contains("keyOn") && !h.route.calls.contains("claim"),
               h.trace());
    }

    // A refused stream request, and a route refusal, stop start() itself.
    {
        Harness h;
        h.route.needs = true;
        h.route.requestAccepted = false;
        QString err1;
        const bool s1 = h.tx.start(audio(50), err1);
        h.route.requestAccepted = true;
        h.route.refusal = QStringLiteral("Not a voice mode.");
        QString err2;
        const bool s2 = h.tx.start(audio(50), err2);
        QString err3;
        const bool s3 = h.tx.start(QByteArray(), err3);
        h.spin(20);
        report("refusals_return_false_with_reason_and_do_nothing",
               !s1 && !err1.isEmpty() && !s2 && err2 == QLatin1String("Not a voice mode.")
                   && !s3 && !err3.isEmpty() && !h.result.done && !h.tx.isActive()
                   && h.route.calls == QStringList{"requestStream"},
               h.trace());
    }

    // A route that cannot carry an outside input's authority (every route but
    // the voice keyer's) refuses an originated start before anything keys.
    {
        Harness h;
        h.route.needs = false;
        QString err;
        const bool started = h.tx.start(audio(50), err, TxCoordinator::Request{});
        h.spin(20);
        report("route_without_origin_support_refuses_originated_start",
               !started && !err.isEmpty() && !h.tx.isActive() && !h.route.calls.contains("keyOn")
                   && !h.route.calls.contains("admit"),
               h.trace());
    }

    // HL2-shaped route: no stream, command-edge PTT.
    {
        Harness h;
        const QByteArray pcm = audio(60);
        QString err;
        h.tx.start(pcm, err);
        const bool done = h.waitDone();
        report("seam_route_needs_no_stream_and_completes",
               done && h.result.outcome == Outcome::Completed && h.route.sent == pcm
                   && !h.route.calls.contains("requestStream")
                   && ordered(h.route.calls, {"claim", "keyOn", "send", "finish", "keyOff", "release"}),
               h.trace());
    }

    // Icom-shaped route: sample zero waits for the radio's own PTT readback.
    {
        Harness h;
        h.route.waitsRadio = true;
        const QByteArray pcm = audio(60);
        QString err;
        h.tx.start(pcm, err);
        h.spin(60);
        const bool heldBack = h.route.calls.contains("keyOn") && h.route.sendCalls == 0
                              && h.tx.phase() == Phase::WaitingForPtt;
        h.tx.onRadioKeyed(false);   // not a confirmation
        h.spin(20);
        const bool stillHeld = h.route.sendCalls == 0;
        h.route.radioKeyed = true;
        h.tx.onRadioKeyed(true);
        const bool done = h.waitDone();
        report("radio_ptt_readback_route_holds_audio_until_confirmed",
               heldBack && stillHeld && done && h.result.outcome == Outcome::Completed
                   && h.route.sent == pcm,
               h.trace());
    }
    {
        Harness h;
        h.route.waitsRadio = true;
        QString err;
        h.tx.start(audio(60), err);
        const bool done = h.waitDone();
        report("unconfirmed_radio_ptt_fails_closed_and_unkeys",
               done && h.result.outcome == Outcome::Failed
                   && h.result.reason.contains("did not confirm") && h.route.sendCalls == 0
                   && ordered(h.route.calls, {"claim", "keyOn", "keyOff", "release", "clear"}),
               h.trace());
    }

    // PTT refused synchronously (an interlock): no audio, and the request taken
    // at the boundary is handed back even though the radio never showed keyed.
    {
        Harness h;
        h.route.keyEngages = false;
        h.route.onKeyOn = [&] { h.tx.onPttBlocked(QStringLiteral("TX inhibited")); };
        QString err;
        h.tx.start(audio(60), err);
        const bool done = h.waitDone();
        report("ptt_blocked_aborts_before_any_audio",
               done && h.result.outcome == Outcome::Failed && h.result.reason == "TX inhibited"
                   && h.route.sendCalls == 0 && h.route.calls.contains("keyOff")
                   && h.route.calls.contains("release"),
               h.trace());
    }
    {
        Harness h;
        h.route.keyEngages = false;
        QString err;
        h.tx.start(audio(60), err);
        const bool done = h.waitDone();
        report("ptt_that_does_not_engage_aborts",
               done && h.result.outcome == Outcome::Failed
                   && h.result.reason.contains("did not engage") && h.route.sendCalls == 0
                   // The key never engaged, so the old release test (isKeyed())
                   // skipped keyOff and the request stayed admitted.
                   && h.route.calls.contains("keyOff"),
               h.trace());
    }

    // No transmit authority at all: the route cannot even REQUEST the key
    // (#5659 — no admitted operation, so nothing it sent would be licensed to
    // reach the transport). Keying anyway would put a silent carrier on the
    // air, which is the failure the operator cannot hear.
    {
        Harness h;
        h.route.keyAccepted = false;
        QString err;
        const bool started = h.tx.start(audio(60), err);
        const bool done = h.waitDone();
        report("refused_key_request_fails_closed_without_keying_or_audio",
               started && done && h.result.outcome == Outcome::Failed
                   && h.result.reason.contains("refused")
                   && h.route.sendCalls == 0 && !h.route.keyed
                   && !h.route.calls.contains("send")
                   && h.route.calls.contains("release"),
               h.trace());
    }

    // A PTT refusal for someone else (a TUNE) mid-message is not ours.
    {
        Harness h;
        const QByteArray pcm = audio(200);
        QString err;
        h.tx.start(pcm, err);
        h.spin(60);
        h.tx.onPttBlocked(QStringLiteral("TUNE not started"));
        const bool done = h.waitDone();
        report("unrelated_ptt_refusal_mid_message_is_ignored",
               done && h.result.outcome == Outcome::Completed && h.route.sent == pcm, h.trace());
    }

    // Audio is paced to real time, not dumped: sending 400 ms must take a
    // good part of 400 ms (the cushion is 20 ms here).
    {
        Harness h;
        QString err;
        h.tx.start(audio(400), err);
        const bool done = h.waitDone();
        const qint64 sendSpan = h.route.timeOf("finish") - h.route.firstSendMs;
        report("audio_is_paced_to_real_time",
               done && h.result.outcome == Outcome::Completed && sendSpan >= 300
                   && h.route.sendCalls > 10,
               "span=" + std::to_string(sendSpan) + " calls=" + std::to_string(h.route.sendCalls));
    }

    // Operator stop mid-message: unkey at once, no barrier, no tail.
    {
        Harness h;
        const QByteArray pcm = audio(500);
        QString err;
        h.tx.start(pcm, err);
        h.spin(80);
        const bool sending = h.tx.phase() == Phase::Sending;
        h.tx.stop();
        report("operator_stop_unkeys_immediately",
               sending && h.result.done && h.result.outcome == Outcome::Stopped
                   && h.route.sent.size() < pcm.size() && !h.route.calls.contains("finish")
                   && ordered(h.route.calls, {"keyOn", "send", "keyOff", "release", "clear"})
                   && !h.route.keyed,
               h.trace());
        // Nothing left over fires later.
        const int callsAfter = h.route.calls.size();
        h.spin(100);
        report("nothing_fires_after_stop", h.route.calls.size() == callsAfter, h.trace());
    }

    // Key released under us (MOX off): stop; but not before we asked to key.
    {
        Harness h(fastTiming());
        GeneratedAudioTiming slow = fastTiming();
        slow.settleMs = 40;
        Harness hs(slow);
        QString err;
        hs.tx.start(audio(100), err);
        hs.tx.onKeyReleased();   // during Settling: someone else's release
        const bool ignored = hs.tx.isActive();
        const bool completed = hs.waitDone() && hs.result.outcome == Outcome::Completed;

        h.tx.start(audio(500), err);
        h.spin(80);
        h.route.keyed = false;   // the operator released MOX
        h.tx.onKeyReleased();
        report("key_released_under_us_stops_but_only_once_keyed",
               ignored && completed && h.result.done && h.result.outcome == Outcome::Stopped
                   && h.route.calls.contains("release"),
               hs.trace() + " | " + h.trace());
    }

    // The end-of-audio barrier never comes back: unkey anyway.
    {
        Harness h;
        h.route.drainMs = -1;
        QString err;
        h.tx.start(audio(40), err);
        const bool done = h.waitDone();
        report("lost_end_of_audio_barrier_fails_closed",
               done && h.result.outcome == Outcome::Failed
                   && ordered(h.route.calls, {"finish", "keyOff", "release"}),
               h.trace());
    }
    {
        Harness h;
        h.route.finishQueued = false;
        QString err;
        h.tx.start(audio(40), err);
        const bool done = h.waitDone();
        report("unqueueable_barrier_fails_closed",
               done && h.result.outcome == Outcome::Failed && h.route.calls.contains("keyOff"),
               h.trace());
    }

    // A barrier carrying another transmission's token is not ours.
    {
        Harness h;
        h.route.drainMs = -1;
        QString err;
        h.tx.start(audio(40), err);
        QElapsedTimer t;
        t.start();
        while (h.tx.phase() != Phase::Draining && t.elapsed() < 1000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
        h.tx.onAudioFinished(0xDEAD, 0);
        h.spin(40);
        const bool stillDraining = h.tx.phase() == Phase::Draining;
        report("stale_barrier_token_is_ignored", stillDraining && !h.result.done, h.trace());
        h.tx.stop();
    }

    // Busy: a second start while one runs is refused, the first unharmed.
    {
        Harness h;
        const QByteArray pcm = audio(80);
        QString err1, err2;
        h.tx.start(pcm, err1);
        const bool second = h.tx.start(audio(80), err2);
        const bool done = h.waitDone();
        report("second_start_while_active_is_refused",
               !second && err2.contains("already") && done
                   && h.result.outcome == Outcome::Completed && h.route.sent == pcm,
               h.trace());
    }

    // A timer left over from a stopped transmission must not key the next one
    // early.
    {
        GeneratedAudioTiming t = fastTiming();
        t.settleMs = 60;
        Harness h(t);
        QString err;
        h.tx.start(audio(40), err);
        h.spin(30);
        h.tx.stop();
        h.result = {};
        h.route.calls.clear();
        h.route.at.clear();
        const qint64 restartAt = h.route.clock.elapsed();
        h.tx.start(audio(40), err);
        const bool done = h.waitDone();
        const qint64 keyedAfter = h.route.timeOf("keyOn") - restartAt;
        report("stale_timer_does_not_key_the_next_transmission_early",
               done && keyedAfter >= 55, "keyedAfter=" + std::to_string(keyedAfter));
    }

    // ── Live source ─────────────────────────────────────────────────────

    // First asked at sample zero, after the key and the lead-in; at its end the
    // same barrier, drain and unkey as a block.
    {
        Harness h;
        KeyboardSource src;
        src.queue = "RYRYRYRYRY";
        src.endOver();
        QString err;
        const bool started = h.tx.start(src, err);
        const bool notAskedYet = src.reads == 0;
        qint64 keyedMs = -1;
        h.route.onKeyOn = [&] { keyedMs = src.clock.elapsed(); };
        const bool done = h.waitDone();
        report("live_source_is_asked_from_sample_zero_and_sent_to_its_end",
               started && notAskedYet && done && h.result.outcome == Outcome::Completed
                   && KeyboardSource::text(h.route.sent) == "RYRYRYRYRY" && src.readsAfterEnd == 0
                   && keyedMs >= 0 && src.firstReadMs >= keyedMs + 4   // leadMs is 5
                   && ordered(h.route.calls, {"admit", "claim", "keyOn", "send", "finish", "keyOff",
                                              "release", "clear"}),
               KeyboardSource::text(h.route.sent) + " " + h.trace());
    }

    // Nothing typed: the radio stays keyed on the idle character, with no gap,
    // and text typed later joins at the next character.
    {
        Harness h;
        KeyboardSource src;
        QString err;
        h.tx.start(src, err);
        h.spin(200);
        const qint64 sentMs = h.route.sent.size() / GeneratedAudioTransmitter::kFrameBytes / 24;
        const qint64 dueMs = h.route.clock.elapsed() - h.route.firstSendMs;
        const bool idling = h.tx.phase() == Phase::Sending && h.route.keyed && sentMs >= dueMs - 20;
        src.queue = "CQ";
        h.spin(120);
        src.endOver();
        const bool done = h.waitDone();
        const std::string text = KeyboardSource::text(h.route.sent);
        const size_t cq = text.find("CQ");
        std::string rest = text;
        if (cq != std::string::npos) rest.erase(cq, 2);
        report("live_source_idles_keyed_without_a_gap_until_text_comes",
               idling && done && h.result.outcome == Outcome::Completed && cq != std::string::npos
                   && cq >= 5 && rest.find_first_not_of('_') == std::string::npos,
               text + " sentMs=" + std::to_string(sentMs) + " dueMs=" + std::to_string(dueMs));
    }

    // Stop: the waiting text still goes out, and the radio is unkeyed only
    // after the drain and the tail.
    {
        Harness h;
        h.route.drainMs = 40;
        KeyboardSource src;
        src.queue = "THE QUICK BROWN FOX";
        QString err;
        h.tx.start(src, err);
        h.spin(80);
        const bool waiting = src.queue.size() > 5;
        src.endOver();
        h.spin(30);
        const bool stillKeyed = h.route.keyed && h.tx.phase() == Phase::Sending;
        const bool done = h.waitDone();
        const qint64 hold = h.route.timeOf("keyOff") - h.route.timeOf("finish");
        report("stop_sends_the_waiting_text_then_drains_and_unkeys",
               waiting && stillKeyed && done && h.result.outcome == Outcome::Completed
                   && KeyboardSource::text(h.route.sent) == "THE QUICK BROWN FOX" && hold >= 48,
               KeyboardSource::text(h.route.sent) + " drainHold=" + std::to_string(hold));
    }

    // Stop before the key goes down, with nothing typed: there is nothing to key
    // for. From the settle time, and from the wait for a transmit stream.
    for (const bool waitForStream : {false, true}) {
        GeneratedAudioTiming slow = fastTiming();
        slow.settleMs = 40;
        Harness h(slow);
        h.route.needs = waitForStream;
        KeyboardSource src;
        QString err;
        const bool started = h.tx.start(src, err);
        const bool notKeyedYet =
            h.tx.phase() == (waitForStream ? Phase::WaitingForStream : Phase::Settling);
        src.endOver();
        if (waitForStream) {
            h.spin(20);
            h.tx.onStreamReady();
        }
        const bool done = h.waitDone();
        report(waitForStream ? "stop_with_nothing_typed_while_waiting_for_a_stream_never_keys"
                             : "stop_with_nothing_typed_before_the_key_never_keys",
               started && notKeyedYet && done && h.result.outcome == Outcome::Stopped
                   && h.result.reason.isEmpty() && !h.route.calls.contains("keyOn")
                   && src.reads == 0 && h.route.sendCalls == 0
                   && ordered(h.route.calls, {"admit", "claim", "keyOff", "release", "clear"}),
               h.trace());
    }

    // Abort in the middle of a character: unkeyed at once, and neither the rest
    // of the character nor the waiting text is sent.
    {
        Harness h;
        KeyboardSource src;
        src.queue = "RYRYRYRYRYRYRYRYRYRY";
        QString err;
        h.tx.start(src, err);
        const auto sentFrames = [&] {
            return h.route.sent.size() / GeneratedAudioTransmitter::kFrameBytes;
        };
        QElapsedTimer t;
        t.start();
        while ((sentFrames() < 3 * KeyboardSource::kCharFrames
                || sentFrames() % KeyboardSource::kCharFrames == 0)
               && t.elapsed() < 1000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        const bool sending = h.tx.phase() == Phase::Sending;
        const qsizetype sentAtAbort = sentFrames();
        const int readsAtAbort = src.reads;
        h.tx.stop();
        const bool unkeyedAtOnce = !h.route.keyed && h.result.done;
        h.spin(60);
        const std::string text = KeyboardSource::text(h.route.sent);
        report("abort_in_the_middle_of_a_character_unkeys_at_once",
               sending && unkeyedAtOnce && h.result.outcome == Outcome::Stopped
                   && !text.empty() && text.back() == '?' && !src.queue.empty()
                   && sentFrames() == sentAtAbort && src.reads == readsAtAbort
                   && !h.route.calls.contains("finish"),
               text + " " + h.trace());
    }

    // Abort after Stop, while the end of the audio is still on its way out:
    // before the barrier returns, and in the drain after it.
    for (const int drainMs : {-1, 500}) {
        Harness h;
        h.route.drainMs = drainMs;
        KeyboardSource src;
        src.queue = "73";
        QString err;
        h.tx.start(src, err);
        src.endOver();
        const Phase wanted = drainMs < 0 ? Phase::Draining : Phase::Tail;
        QElapsedTimer t;
        t.start();
        while (h.tx.phase() != wanted && t.elapsed() < 1000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
        const bool ending = h.tx.phase() == wanted && h.route.keyed;
        h.tx.stop();
        report(drainMs < 0 ? "abort_while_stop_waits_for_the_barrier_unkeys_at_once"
                           : "abort_while_stop_drains_unkeys_at_once",
               ending && !h.route.keyed && h.result.done && h.result.outcome == Outcome::Stopped,
               h.trace());
    }

    // The source runs dry: it gives less than asked and has not ended. Unkeyed
    // at once and reported; the short read is not sent.
    {
        Harness h;
        KeyboardSource src;
        src.queue = "RYRYRYRYRY";
        QString err;
        h.tx.start(src, err);
        h.spin(80);
        const bool sending = h.tx.phase() == Phase::Sending;
        const qsizetype sentBefore = h.route.sent.size();
        src.dry = true;
        const bool done = h.waitDone(150);
        report("source_that_runs_dry_fails_closed",
               sending && done && h.result.outcome == Outcome::Failed
                   && h.result.reason.contains("ran dry") && !h.route.keyed
                   && h.route.sent.size() == sentBefore && !h.route.calls.contains("finish"),
               h.result.reason.toStdString() + " " + h.trace());
    }

    // Paced like a block, and never asked for more than the cushion (20 ms
    // here) ahead of real time: typing ahead must not be sent ahead.
    {
        Harness h;
        KeyboardSource src;
        src.queue = "RYRYRYRYRYRYRYRYRYRY";
        src.endOver();
        QString err;
        h.tx.start(src, err);
        const bool done = h.waitDone();
        const qint64 sendSpan = h.route.timeOf("finish") - h.route.firstSendMs;
        report("live_source_is_asked_at_most_the_cushion_ahead",
               done && h.result.outcome == Outcome::Completed && sendSpan >= 300 && src.reads > 10
                   && src.maxAheadFrames <= 24 * (20 + 2),
               "span=" + std::to_string(sendSpan) + " reads=" + std::to_string(src.reads)
                   + " maxAheadFrames=" + std::to_string(src.maxAheadFrames));
    }

    // The source ends the transmission while it is being asked: what it returns
    // from that read is not sent.
    {
        Harness h;
        KeyboardSource src;
        qint64 givenAtAbort = -1;
        src.onRead = [&] {
            if (src.reads == 3) {
                givenAtAbort = src.given;
                h.tx.abort(QStringLiteral("aborted from the source"));
            }
        };
        QString err;
        h.tx.start(src, err);
        const bool done = h.waitDone();
        const qint64 sentFrames = h.route.sent.size() / GeneratedAudioTransmitter::kFrameBytes;
        report("source_that_ends_the_transmission_while_asked_sends_nothing_more",
               done && h.result.outcome == Outcome::Failed && givenAtAbort > 0
                   && sentFrames == givenAtAbort && !h.route.calls.contains("finish"),
               h.trace() + " sent=" + std::to_string(sentFrames) + " given="
                   + std::to_string(givenAtAbort));
    }

    // The end-of-audio barrier follows the last chunk by one tick, for a block
    // and for a live source alike: the same hold before the unkey.
    for (const bool live : {false, true}) {
        GeneratedAudioTiming slow = fastTiming();
        slow.chunkMs = 40;
        slow.leadBufferMs = 80;
        Harness h(slow);
        KeyboardSource src;
        src.queue = "RYRYRYRYRY";
        src.endOver();
        const QByteArray pcm = audio(200);
        const qsizetype total = live ? 10 * KeyboardSource::kCharFrames
                                             * GeneratedAudioTransmitter::kFrameBytes
                                     : pcm.size();
        // A posted event runs before the next tick's timer.
        bool checked = false;
        bool sameTick = false;
        h.route.onSend = [&] {
            if (h.route.sent.size() == total)
                QMetaObject::invokeMethod(&h.tx, [&] {
                    checked = true;
                    sameTick = h.route.calls.contains("finish");
                }, Qt::QueuedConnection);
        };
        QString err;
        live ? h.tx.start(src, err) : h.tx.start(pcm, err);
        const bool done = h.waitDone();
        report(live ? "live_source_ends_a_tick_after_its_last_chunk_like_a_block"
                    : "block_ends_a_tick_after_its_last_chunk",
               done && h.result.outcome == Outcome::Completed && checked && !sameTick, h.trace());
    }

    // The route ends the transmission while it takes the last chunk: finished
    // once, and no drain on a transmitter that has already unkeyed.
    {
        Harness h;
        KeyboardSource src;
        src.queue = "73";
        src.endOver();
        int finishedCount = 0;
        QObject::connect(&h.tx, &GeneratedAudioTransmitter::finished, [&] { ++finishedCount; });
        h.route.onSend = [&] {
            if (src.atEnd()) h.tx.abort(QStringLiteral("the route ended it"));
        };
        QString err;
        h.tx.start(src, err);
        h.spin(250);
        report("route_that_ends_the_transmission_on_the_last_chunk_finishes_once",
               finishedCount == 1 && h.result.outcome == Outcome::Failed && !h.tx.isActive()
                   && !h.route.calls.contains("finish"),
               h.trace() + " finished=" + std::to_string(finishedCount));
    }

    // Admission is the route's, as for a block: refused, the source is never
    // asked, and the next transmission is unaffected by it. A source with
    // nothing to send is refused like an empty block.
    {
        Harness h;
        KeyboardSource src;
        KeyboardSource nothing;
        nothing.endOver();
        QString err;
        const bool empty = h.tx.start(nothing, err) || !err.contains("no audio")
                           || !h.route.calls.isEmpty();
        const bool originated = h.tx.start(src, err, TxCoordinator::Request{});
        h.route.admitAccepted = false;
        const bool admitted = h.tx.start(src, err);
        h.route.admitAccepted = true;
        const QByteArray pcm = audio(40);
        const bool block = h.tx.start(pcm, err);
        const bool done = h.waitDone();
        report("refused_live_source_is_never_asked_and_leaves_nothing_behind",
               !empty && !originated && !admitted && block && done && src.reads == 0
                   && h.result.outcome == Outcome::Completed && h.route.sent == pcm,
               h.trace());
    }

    std::printf("\n%s (%d failed)\n", g_failed ? "FAILED" : "PASSED", g_failed);
    return g_failed ? 1 : 0;
}
