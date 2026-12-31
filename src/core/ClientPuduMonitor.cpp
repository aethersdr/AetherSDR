#include "ClientPuduMonitor.h"
#include "AudioDeviceNegotiator.h"
#include "AudioSummaryLogger.h"
#include "LocalPlaybackPcm.h"
#include "Resampler.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QMediaDevices>
#include <QStringList>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

namespace AetherSDR {

namespace {

// Standard 44-byte RIFF/WAVE header for int16 stereo 24 kHz PCM.
QByteArray makeWavHeader(quint32 payloadBytes)
{
    QByteArray h;
    h.reserve(44);
    auto u32 = [&](quint32 v) {
        h.append(char(v & 0xFF));
        h.append(char((v >> 8) & 0xFF));
        h.append(char((v >> 16) & 0xFF));
        h.append(char((v >> 24) & 0xFF));
    };
    auto u16 = [&](quint16 v) {
        h.append(char(v & 0xFF));
        h.append(char((v >> 8) & 0xFF));
    };

    h.append("RIFF", 4);
    u32(36 + payloadBytes);
    h.append("WAVE", 4);
    h.append("fmt ", 4);
    u32(16);                                                  // fmt chunk size
    u16(1);                                                    // PCM
    u16(ClientPuduMonitor::kChannels);
    u32(ClientPuduMonitor::kSampleRate);
    u32(ClientPuduMonitor::kSampleRate
        * ClientPuduMonitor::kBytesPerFrame);                  // byte rate
    u16(ClientPuduMonitor::kBytesPerFrame);                    // block align
    u16(16);                                                   // bits / sample
    h.append("data", 4);
    u32(payloadBytes);
    return h;
}

void writeWav(const QString& name, const char* pcm, qsizetype bytes)
{
    // Overwritten on each recording.  Purely for offline inspection; playback
    // uses the in-memory buffer.
    // The folder is shared with other users: a new file, for its owner only.
    const QString path = QDir::temp().filePath(name);
    QFile::remove(path);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly,
                QFileDevice::ReadOwner | QFileDevice::WriteOwner)) return;
    f.write(makeWavHeader(static_cast<quint32>(bytes)));
    f.write(pcm, bytes);
}

} // namespace

// The two versions of a recording as one source for the sink, which may read
// from its own thread: both are complete before it opens, and only the choice
// changes after that.
class SwitchedPcm final : public QIODevice {
public:
    SwitchedPcm(QByteArray chain, QByteArray onAir, bool playOnAir)
        : m_pcm{std::move(chain), std::move(onAir)}
        , m_onAir(playOnAir)
    {
        const qsizetype length = std::max(m_pcm[0].size(), m_pcm[1].size());
        for (QByteArray& pcm : m_pcm) {
            pcm.append(length - pcm.size(), '\0');   // silence in both PCM formats
        }
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    }
    void choose(bool onAir) { m_onAir.store(onAir, std::memory_order_release); }
    qint64 size() const override { return m_pcm[0].size(); }

protected:
    qint64 readData(char* data, qint64 most) override
    {
        const QByteArray& pcm = m_pcm[m_onAir.load(std::memory_order_acquire) ? 1 : 0];
        const qint64 n = std::clamp<qint64>(pcm.size() - pos(), 0, most);
        std::memcpy(data, pcm.constData() + pos(), static_cast<std::size_t>(n));
        return n;
    }
    qint64 writeData(const char*, qint64) override { return -1; }

private:
    QByteArray m_pcm[2];
    std::atomic<bool> m_onAir;
};

ClientPuduMonitor::~ClientPuduMonitor()
{
    if (m_playSink) {
        m_playSink->disconnect(this);
        delete m_playSink;   // before what it reads
    }
}

ClientPuduMonitor::ClientPuduMonitor(QObject* parent) : QObject(parent)
{
    // Pre-size the buffer so the audio thread never reallocates.  Qt's
    // QByteArray grows on demand; fill with zeros to force the
    // allocation now rather than on first write.
    m_buffer.fill('\0', kMaxBytes);
}

int ClientPuduMonitor::recordedMs() const noexcept
{
    return m_recordedMs;
}

void ClientPuduMonitor::startRecording()
{
    // Idempotent.  Can't record while playing — caller should stop
    // playback first; we just bail to avoid trampling playback state.
    if (m_recording.load(std::memory_order_acquire)) return;
    if (m_playing) return;

    m_writeBytes.store(0, std::memory_order_release);
    m_recordedBytes = 0;
    m_recordedMs = 0;
    m_onAir = {};
    m_recElapsed.restart();
    m_recording.store(true, std::memory_order_release);
    // Disconnect live RX audio for the entire record+playback cycle
    // so we don't hear radio audio mixed with our capture/playback.
    // Restored on playback end (not on record end — auto-play starts
    // immediately after, and we want the mute to persist across the
    // transition).
    emit muteRxRequested(true);
    emit recordingStarted();
}

void ClientPuduMonitor::stopRecording()
{
    // Try to flip the recording flag from true→false atomically.
    // Whoever wins (user click, auto-stop handler, or external
    // transition like mic-source change) finishes the stop work;
    // later callers no-op.
    bool wasRecording = true;
    if (!m_recording.compare_exchange_strong(wasRecording, false,
            std::memory_order_acq_rel)) {
        return;
    }

    // Audio thread sees m_recording=false before any further writes
    // via the acquire load in feedTxPostDsp().  Safe to read the
    // write count.
    m_recordedBytes = m_writeBytes.load(std::memory_order_acquire);
    m_recordedMs    = static_cast<int>(m_recElapsed.elapsed());
    finishRecording();
}

void ClientPuduMonitor::finishRecording()
{
    if (m_onAirSource) {
        m_onAir = m_onAirSource({reinterpret_cast<const std::int16_t*>(m_buffer.constData()),
                                 static_cast<std::size_t>(m_recordedBytes) / sizeof(std::int16_t)});
    }
    writeWavFile();
    emit recordingStopped(m_recordedMs);
}

void ClientPuduMonitor::setPlayOnAir(bool on)
{
    m_playOnAir = on;
    if (m_play) m_play->choose(on && hasOnAir());
}

void ClientPuduMonitor::setPlaybackBlocked(bool blocked)
{
    m_playbackBlocked = blocked;
    if (blocked) stopPlayback();
}

void ClientPuduMonitor::skipPlayback()
{
    if (!m_playing && !isRecording()) emit muteRxRequested(false);
}

void ClientPuduMonitor::onAutoStop()
{
    // Audio thread hit the 30-s cap and flipped m_recording=false
    // itself.  Do the UI-side finalisation + emit signal.
    if (m_recordedBytes == 0) {
        m_recordedBytes = m_writeBytes.load(std::memory_order_acquire);
        m_recordedMs    = static_cast<int>(m_recElapsed.elapsed());
    }
    finishRecording();
}

QByteArray ClientPuduMonitor::pcmAtRate(const QByteArray& recorded, int sinkRateHz)
{
    // Source payload — int16 stereo 24 kHz, exactly what we captured.
    const char* src = recorded.constData();
    const int srcBytes = static_cast<int>(recorded.size());
    if (srcBytes <= 0) return {};

    if (sinkRateHz == kSampleRate) {
        // Passthrough — sink opens at 24 kHz so int16 bytes transfer
        // 1:1.  Most PipeWire / ALSA sinks take this on Linux.
        return QByteArray(src, srcBytes);
    }

    // Sink wants a different rate — resample via r8brain.  Run L and
    // R channels independently so the stereo image is preserved
    // (Resampler::processStereoToStereo down-mixes to mono first,
    // which would collapse PUDU's Behringer-mode all-pass rotator).
    const int srcFrames = srcBytes / kBytesPerFrame;
    if (srcFrames <= 0) return {};

    std::vector<float> lIn(srcFrames);
    std::vector<float> rIn(srcFrames);
    const auto* s16 = reinterpret_cast<const int16_t*>(src);
    for (int i = 0; i < srcFrames; ++i) {
        lIn[i] = s16[i * 2]     / 32768.0f;
        rIn[i] = s16[i * 2 + 1] / 32768.0f;
    }

    // maxBlockSamples must be >= the block size we pass.  +slack so
    // r8brain's internal pipelining never truncates.
    const int blockCap = srcFrames + 16;
    Resampler lResampler(kSampleRate, sinkRateHz, blockCap);
    Resampler rResampler(kSampleRate, sinkRateHz, blockCap);
    const QByteArray lOut = lResampler.process(lIn.data(), srcFrames);
    const QByteArray rOut = rResampler.process(rIn.data(), srcFrames);

    const int lOutFrames = lOut.size() / static_cast<int>(sizeof(float));
    const int rOutFrames = rOut.size() / static_cast<int>(sizeof(float));
    const int outFrames  = std::min(lOutFrames, rOutFrames);
    if (outFrames <= 0) return {};

    QByteArray out(outFrames * kBytesPerFrame, Qt::Uninitialized);
    auto* dst = reinterpret_cast<int16_t*>(out.data());
    const auto* lf = reinterpret_cast<const float*>(lOut.constData());
    const auto* rf = reinterpret_cast<const float*>(rOut.constData());
    // A NaN passes std::clamp and its cast is undefined, so zero it first.
    for (int i = 0; i < outFrames; ++i) {
        const float l = std::isfinite(lf[i]) ? lf[i] : 0.0f;
        const float r = std::isfinite(rf[i]) ? rf[i] : 0.0f;
        dst[i * 2]     = static_cast<int16_t>(
            std::clamp(l * 32768.0f, -32768.0f, 32767.0f));
        dst[i * 2 + 1] = static_cast<int16_t>(
            std::clamp(r * 32768.0f, -32768.0f, 32767.0f));
    }
    return out;
}

void ClientPuduMonitor::startPlayback()
{
    // Emit on every failure path so the RX mute installed at record-start
    // (or a prior manual-playback attempt) is always lifted.  The m_playing
    // guard below is the one exception — if we are already playing the mute
    // is legitimately held and must not be dropped.
    auto bail = [this]() {
        emit muteRxRequested(false);
        emit playbackStopped();
    };

    if (m_playing) return;
    if (!hasRecording() || m_playbackBlocked) { bail(); return; }

    // Output device: the user's Radio Settings > Audio choice (m_outputDevice) only
    // if still present in audioOutputs() (hotplug), else the system default. Mirrors
    // AudioEngine::startSidetoneStream().
    QAudioDevice dev = QMediaDevices::defaultAudioOutput();
    if (!m_outputDevice.isNull()) {
        const auto outputs = QMediaDevices::audioOutputs();
        for (const auto& d : outputs) {
            if (d.id() == m_outputDevice.id()) { dev = d; break; }
        }
    }
    if (dev.isNull()) {
        AudioSummaryLogger::OpenFailureSummary failure;
        failure.path = QStringLiteral("Aetherial monitor playback");
        failure.backend = QStringLiteral("QAudioSink");
        failure.deviceDescription = QStringLiteral("Unavailable");
        failure.attemptedFormats = QStringLiteral("system default output");
        failure.failureReason = QStringLiteral("no audio output device");
        AudioSummaryLogger::logOpenFailure(failure);
        bail(); return;
    }

    // Negotiate via the shared factory (#3306): prefer Int16 (the buffer is Int16),
    // fall back to Float for Float-only WASAPI mixers (#3231); per-OS preferred rate
    // (Win/Mac 48k to avoid WASAPI 24k resampler artifacts #2120, Linux 24k) plus
    // 44.1k and preferredFormat fallbacks. Each rung is tried with a real
    // QAudioSink::start(): isFormatSupported() false-negatives on WASAPI
    // multichannel USB interfaces (#4641; see AudioDeviceNegotiator::probe()).
    QAudioFormat fmt;
    int sinkRate = kSampleRate;
    bool fallbackOccurred = false;
    QStringList fallbackReasons;
    QStringList attemptedFormats;
    QString lastOpenError;
    const QList<QAudioFormat> ladder = AudioDeviceNegotiator::formatLadder(
        dev, AudioFormatNegotiator::Direction::Output,
        AudioFormatNegotiator::ResamplerPolicy::PreservePan,
        AudioFormatNegotiator::hostTargetOs(),
        AudioFormatNegotiator::kInternalRate,
        /*bluetoothHfp=*/false, /*preferredRateOverride=*/0,
        AudioFormatNegotiator::FormatPreference::Int16First);
    const int channels = AudioDeviceNegotiator::localPlaybackChannels(dev);
    for (const QAudioFormat& cand : ladder) {
        QAudioFormat c = cand;
        c.setChannelCount(channels);
        attemptedFormats << QStringLiteral("%1Hz %2ch %3")
            .arg(c.sampleRate()).arg(c.channelCount())
            .arg(AudioSummaryLogger::sampleFormatName(c.sampleFormat()));

        // Resampled from the recorded 24 kHz to this rung's rate; must run
        // per-rung since the rate varies across the ladder and the sink is
        // opened in pull mode against the result.
        const auto forSink = [&](const QByteArray& recorded) {
            QByteArray pcm = pcmAtRate(recorded, c.sampleRate());
            if (channels == 1) {
                LocalPlaybackPcm::foldInt16StereoToMono(pcm);
            }
            if (c.sampleFormat() == QAudioFormat::Float) {
                const qsizetype samples = pcm.size() / qsizetype(sizeof(int16_t));
                QByteArray floatPcm(samples * qsizetype(sizeof(float)), '\0');
                const auto* src16 = reinterpret_cast<const int16_t*>(pcm.constData());
                auto*       dstF  = reinterpret_cast<float*>(floatPcm.data());
                for (qsizetype i = 0; i < samples; ++i) {
                    dstF[i] = src16[i] / 32768.0f;
                }
                return floatPcm;
            }
            return pcm;
        };
        QByteArray chainPcm = forSink(m_buffer.first(m_recordedBytes));
        QByteArray onAirPcm = forSink(QByteArray(reinterpret_cast<const char*>(m_onAir.stereo.data()),
            static_cast<qsizetype>(m_onAir.stereo.size() * sizeof(std::int16_t))));
        if ((m_playOnAir ? onAirPcm : chainPcm).isEmpty()) continue;

        // ── SwitchedPcm → QAudioSink (pull mode) ───────────────────
        // Sink pulls from it at its own cadence.  No timer, no
        // RX-buffer routing — the sink's internal
        // ring buffer absorbs scheduler jitter so the audio comes out
        // cleanly on every platform.  When it hits end-of-data the
        // sink transitions to IdleState and we stop cleanly.
        m_play = std::make_unique<SwitchedPcm>(std::move(chainPcm), std::move(onAirPcm), m_playOnAir);

        auto* sink = new QAudioSink(dev, c, this);
        // Ask for a generous 300 ms internal ring buffer before start().
        // Qt's defaults are ~40-80 ms which is fine on Linux/macOS but
        // chops on Windows when the main event loop hiccups (painting,
        // UI events, GC) — WASAPI shared-mode pulls on a tight 10 ms
        // schedule and if we miss a refill the device inserts silence.
        // 300 ms gives ~30 pulls of margin.  Backend may clamp to the
        // device's period granularity; not an error if the effective
        // size is slightly smaller.
        sink->setBufferSize(c.bytesForDuration(300'000));
        sink->start(m_play.get());
        if (sink->state() == QAudio::StoppedState && sink->error() != QAudio::NoError) {
            lastOpenError = QString::number(static_cast<int>(sink->error()));
            delete sink;
            m_play.reset();
            continue;
        }

        fmt = c;
        sinkRate = c.sampleRate();
        m_playSink = sink;
        if (c.sampleRate() != kSampleRate || c.sampleFormat() != QAudioFormat::Int16) {
            fallbackOccurred = true;
            fallbackReasons << QStringLiteral("negotiated %1Hz %2")
                .arg(sinkRate)
                .arg(AudioSummaryLogger::sampleFormatName(c.sampleFormat()));
        }
        break;
    }
    if (!m_playSink) {
        AudioSummaryLogger::OpenFailureSummary failure;
        failure.path = QStringLiteral("Aetherial monitor playback");
        failure.backend = QStringLiteral("QAudioSink");
        failure.deviceDescription = dev.description();
        failure.attemptedFormats = attemptedFormats.join(QStringLiteral("; "));
        failure.failureReason = lastOpenError.isEmpty()
            ? QStringLiteral("device supports no rung in the negotiation ladder")
            : QStringLiteral("QAudioSink stopped immediately after start (error %1)").arg(lastOpenError);
        failure.fallbackReason = fallbackReasons.join(QStringLiteral("; "));
        AudioSummaryLogger::logOpenFailure(failure);
        bail(); return;
    }
    connect(m_playSink, &QAudioSink::stateChanged,
            this, &ClientPuduMonitor::onPlaybackSinkState);
    AudioSummaryLogger::AuxiliarySinkSummary summary;
    summary.sinkName = QStringLiteral("Aetherial monitor playback");
    summary.deviceDescription = dev.description();
    summary.sampleRate = fmt.sampleRate();
    summary.channelCount = fmt.channelCount();
    summary.sampleFormat = fmt.sampleFormat();
    summary.resamplingActive = sinkRate != kSampleRate;
    summary.fallbackOccurred = fallbackOccurred;
    summary.fallbackReason = fallbackReasons.join(QStringLiteral("; "));
    AudioSummaryLogger::logAuxiliarySink(summary);

    m_playing = true;
    // When playback is triggered as part of auto-play after a
    // record, muteRxRequested was already fired at record start and
    // the mute is still held, so this is a no-op.  When the user
    // triggers playback manually from idle, this is the one that
    // installs the mute.  Either way it's safe — MainWindow's
    // handler is idempotent.
    emit muteRxRequested(true);
    emit playbackStarted();
}

void ClientPuduMonitor::stopPlayback()
{
    endPlayback(false);
}

void ClientPuduMonitor::endPlayback(bool playedToEnd)
{
    if (!m_playing) return;
    m_playing = false;

    if (m_playSink) {
        // A capture that played to its end stops normally. Any other stop
        // discards the queue: stop() keeps the backend stream until it drains,
        // which a stalled output never does.
        if (playedToEnd)
            m_playSink->stop();
        else
            m_playSink->reset();
        m_playSink->disconnect(this);
        // It may read until it is gone, so what it reads goes with it.
        if (m_play) m_play.release()->setParent(m_playSink);
        m_playSink->deleteLater();
        m_playSink = nullptr;
    }
    m_play.reset();

    // End of the record+playback cycle — restore live RX audio.
    emit muteRxRequested(false);
    emit playbackStopped();
}

void ClientPuduMonitor::onPlaybackSinkState(QAudio::State state)
{
    // QAudioSink transitions to IdleState when its source (QBuffer)
    // stops returning data — i.e. the full capture has been drained.
    // StoppedState also arrives on explicit stop() or device error.
    if (state == QAudio::IdleState || state == QAudio::StoppedState) {
        endPlayback(state == QAudio::IdleState);
    }
}

void ClientPuduMonitor::feedTxPostDsp(const QByteArray& pcm) noexcept
{
    // Fast-path skip when not recording — acquire load so writes that
    // happened before we started recording are visible too.
    if (!m_recording.load(std::memory_order_acquire)) return;
    if (pcm.isEmpty()) return;

    const int writeAt = m_writeBytes.load(std::memory_order_relaxed);
    const int avail   = kMaxBytes - writeAt;
    if (avail <= 0) return;
    const int take = std::min(static_cast<int>(pcm.size()), avail);
    std::memcpy(m_buffer.data() + writeAt, pcm.constData(), take);
    const int newTotal = writeAt + take;
    m_writeBytes.store(newTotal, std::memory_order_release);

    if (newTotal >= kMaxBytes) {
        // Cap hit — stop accepting further feeds and tell the UI
        // thread to finalise + auto-start playback.
        m_recording.store(false, std::memory_order_release);
        QMetaObject::invokeMethod(this, "onAutoStop", Qt::QueuedConnection);
    }
}

void ClientPuduMonitor::writeWavFile()
{
    writeWav(QStringLiteral("pudu_monitor.wav"), m_buffer.constData(), m_recordedBytes);
    if (!m_onAir.empty()) {
        writeWav(QStringLiteral("pudu_monitor_on_air.wav"), reinterpret_cast<const char*>(m_onAir.stereo.data()),
                 static_cast<qsizetype>(m_onAir.stereo.size() * sizeof(std::int16_t)));
    }
}

} // namespace AetherSDR
