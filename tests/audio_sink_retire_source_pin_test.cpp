// Audio sinks that end mid-stream discard their queue instead of draining it
// (#7617). QAudioSink::stop() keeps the backend stream alive until its queue
// drains and Pa_StopStream() blocks until it does; a stalled output never
// drains, so a draining stop leaks a stream on every RX watchdog restart or
// blocks the audio thread.
//
// The claim pinned here: AudioEngine's RX sink, the Quindar and QAudioSink
// sidetone sinks and the WFM output retire with reset(); the PortAudio
// sidetone aborts; the WAV player and Pudu monitor drain only after playback
// ran to its end. None of these owners has a seam that replaces its real
// QAudioSink or PortAudio stream, and showing the leak needs a live audio
// graph, so the code tokens are pinned instead. QsoRecorder has such a seam;
// qso_recorder_playback_lifecycle_test covers it. No audio device, no sockets.

#include <QByteArray>
#include <QFile>
#include <QString>

#include <cctype>
#include <cstdio>

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    failures += ok ? 0 : 1;
}

QByteArray readSource(const char* path)
{
    QFile file(QStringLiteral(AETHER_SOURCE_DIR) + QLatin1Char('/') + QLatin1String(path));
    if (!file.open(QIODevice::ReadOnly)) {
        std::printf("[FAIL] cannot read %s\n", path);
        ++failures;
        return {};
    }
    return file.readAll();
}

// Comments are not code: a commented-out reset() must not satisfy a pin.
// String and character literals are kept whole, so a "//" or "/*" inside one
// does not start a comment. A ' after a digit is a separator (50'000).
QByteArray codeOnly(const QByteArray& src)
{
    QByteArray out;
    out.reserve(src.size());
    enum { Code, Line, Block, String, Char } st = Code;
    for (qsizetype i = 0; i < src.size(); ++i) {
        const char c = src[i];
        const char n = (i + 1 < src.size()) ? src[i + 1] : '\0';
        const char p = i > 0 ? src[i - 1] : '\0';
        if (st == Code && c == '/' && n == '/') { st = Line; ++i; continue; }
        if (st == Code && c == '/' && n == '*') { st = Block; ++i; continue; }
        if (st == Line && c == '\n') { st = Code; out.append(c); continue; }
        if (st == Block && c == '*' && n == '/') { st = Code; ++i; continue; }
        if (st == Line || st == Block)
            continue;
        out.append(c);
        if (st == Code && c == '"') { st = String; continue; }
        if (st == Code && c == '\'' && !std::isxdigit(static_cast<unsigned char>(p))) {
            st = Char;
            continue;
        }
        if ((st == String || st == Char) && c == '\\' && i + 1 < src.size()) {
            out.append(n);
            ++i;
            continue;
        }
        if ((st == String && c == '"') || (st == Char && c == '\''))
            st = Code;
    }
    return out;
}

// From the signature to the brace that closes the function.
QByteArray body(const QByteArray& code, const QByteArray& signature)
{
    const qsizetype at = code.indexOf(signature);
    if (at < 0)
        return {};
    const qsizetype end = code.indexOf("\n}\n", at);
    return end < 0 ? QByteArray() : code.mid(at, end - at);
}

QByteArray function(const char* path, const char* signature)
{
    const QByteArray b = body(codeOnly(readSource(path)), signature);
    if (b.isEmpty()) {
        std::printf("[FAIL] %s not found in %s\n", signature, path);
        ++failures;
    }
    return b;
}

// Sinks retired by RX stop, device change or the RX watchdog: always discard.
void checkDiscardOnly(const char* path, const char* signature, const QByteArray& sink)
{
    const QByteArray b = function(path, signature);
    const QByteArray what = QByteArray(signature) + " discards via " + sink + "reset()";
    check(b.contains(sink + "reset()"), what.constData());
    const QByteArray never = QByteArray(signature) + " never drains via " + sink + "stop()";
    check(!b.contains(sink + "stop()"), never.constData());
}

// Players: an explicit stop discards; only playback that ran to its end
// (IdleState) stops normally.
void checkPlayer(const char* path, const char* stopSignature, const char* endSignature,
                 const char* stateSignature, const QByteArray& sink, const char* playedToEndGuard)
{
    const QByteArray explicitStop = function(path, stopSignature);
    QByteArray what = QByteArray(stopSignature) + " ends playback as not played to the end";
    check(explicitStop.contains("endPlayback(false)"), what.constData());

    const QByteArray state = function(path, stateSignature);
    what = QByteArray(stateSignature) + " drains only on IdleState";
    check(state.contains("endPlayback(state == QAudio::IdleState)"), what.constData());

    const QByteArray end = function(path, endSignature);
    const qsizetype guard = end.indexOf(playedToEndGuard);
    const qsizetype drain = end.indexOf(sink + "stop()");
    const qsizetype discard = end.indexOf(sink + "reset()");
    what = QByteArray(endSignature) + " discards via " + sink + "reset() unless played to the end";
    check(guard >= 0 && drain > guard && discard > drain
              && end.indexOf(sink + "stop()", drain + 1) < 0,
          what.constData());
}

} // namespace

int main()
{
    check(codeOnly("a(); // b();\nc(); /* d(); */ e();").simplified() == "a(); c(); e();",
          "codeOnly drops // and /* */ but keeps the code");
    check(codeOnly("u(\"http://x/*\"); v('\\''); w(); // x();").simplified()
              == "u(\"http://x/*\"); v('\\''); w();",
          "codeOnly keeps string and character literals whole");
    check(codeOnly("x(50'000); y(); // z();").simplified() == "x(50'000); y();",
          "codeOnly reads a digit separator as code");

    checkDiscardOnly("src/core/AudioEngine.cpp", "void AudioEngine::closeRxSink()", "sink->");
    checkDiscardOnly("src/core/QuindarLocalSink.cpp", "void QuindarLocalSink::stop()", "sink->");
    checkDiscardOnly("src/core/CwSidetoneQAudioSink.cpp", "void CwSidetoneQAudioSink::stop()",
                     "sink->");
    checkDiscardOnly("src/core/WaveOutWriter.cpp", "void WaveOutWriter::close()", "m_sink->");

    const QByteArray portAudio = codeOnly(readSource("src/core/CwSidetonePortAudioSink.cpp"));
    check(body(portAudio, "void CwSidetonePortAudioSink::stop()").contains("Pa_AbortStream(m_stream)"),
          "CwSidetonePortAudioSink::stop() aborts the stream");
    check(!portAudio.contains("Pa_StopStream("),
          "CwSidetonePortAudioSink never waits on Pa_StopStream()");

    checkPlayer("src/core/LocalWavPlayer.cpp", "void LocalWavPlayer::stop()",
                "void LocalWavPlayer::endPlayback(bool playedToEnd)",
                "void LocalWavPlayer::onSinkState(QAudio::State state)", "m_sink->",
                "if (playedToEnd)");
    checkPlayer("src/core/ClientPuduMonitor.cpp", "void ClientPuduMonitor::stopPlayback()",
                "void ClientPuduMonitor::endPlayback(bool playedToEnd)",
                "void ClientPuduMonitor::onPlaybackSinkState(QAudio::State state)",
                "m_playSink->", "if (playedToEnd)");

    if (failures)
        std::printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
