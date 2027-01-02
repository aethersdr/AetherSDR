#pragma once

#include "core/txlinearity/OnAirRecorder.h"

#include <QAudio>
#include <QAudioDevice>
#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

class QAudioSink;

namespace AetherSDR {

class SwitchedPcm;

// PUDU monitor: records up to 30 s of post-DSP TX audio in memory and plays it
// back through the RX sink, so the operator hears the chain without keying. On
// stop a WAV snapshot goes to /tmp; playback reads the buffer, not the file.
// feedTxPostDsp() runs on the audio thread (single writer, atomics, early-out
// when not recording); everything else is UI thread, with a queued hand-off at
// the 30 s cap.
//
// A recording may have a second version, what the radio really sent
// (OnAirMonitor). Both start together and playback can go from one to the
// other at the same word.
class ClientPuduMonitor : public QObject {
    Q_OBJECT

public:
    explicit ClientPuduMonitor(QObject* parent = nullptr);
    ~ClientPuduMonitor() override;

    // UI-thread transitions.  All idempotent — calling start while
    // already started, or stop while already stopped, is a no-op.
    void startRecording();
    void stopRecording();
    void startPlayback();
    void stopPlayback();

    bool isRecording()  const noexcept { return m_recording.load(std::memory_order_acquire); }
    bool isPlaying()    const noexcept { return m_playing; }
    // The version that PLAY would play.
    bool hasRecording() const noexcept { return m_playOnAir ? !m_onAir.empty() : m_recordedBytes > 0; }
    // AetherTX's version, whichever of the two PLAY would play: what SEND
    // transmits. A copy, int16 stereo at kSampleRate.
    bool hasChainRecording() const noexcept { return m_recordedBytes > 0 && !isRecording(); }
    QByteArray chainRecording() const { return m_buffer.first(m_recordedBytes); }
    bool hasOnAir() const noexcept { return !m_onAir.empty(); }
    const txlin::OnAirTake& onAir() const noexcept { return m_onAir; }

    // Called when a recording ends, before recordingStopped(), with what
    // AetherTX sent; returns the other version, or an empty one.
    using OnAirSource = std::function<txlin::OnAirTake(std::span<const std::int16_t>)>;
    void setOnAirSource(OnAirSource source) { m_onAirSource = std::move(source); }
    // Which version plays, also while one is playing.
    void setPlayOnAir(bool on);
    // While the operator transmits nothing plays: an open microphone would put
    // it on the air. Ends a playback.
    void setPlaybackBlocked(bool blocked);
    // No playback follows the recording: the receive audio comes back.
    void skipPlayback();
    int  recordedMs()   const noexcept;

    // Audio output device the playback sink opens.  When null, falls back to
    // QMediaDevices::defaultAudioOutput().  MainWindow's AudioOutputRouter seeds
    // this from AudioEngine::outputDevice() at registration and refreshes it on
    // AudioEngine::outputDeviceChanged so monitor playback follows the
    // user's selection in Radio Settings > Audio rather than going to the
    // system default (#3361 / #3306).
    void setOutputDevice(const QAudioDevice& dev) { m_outputDevice = dev; }

    // Audio thread — appends int16 stereo 24 kHz PCM into the buffer
    // while recording.  No-op otherwise.  Stops itself and queues the
    // UI-thread auto-stop handler once the 30-s cap is reached.
    void feedTxPostDsp(const QByteArray& int16stereo) noexcept;

    // Layout of the recorded buffer and the WAV file.  Playback converts it
    // to the sink's rate, channel count and sample format.
    static constexpr int kSampleRate  = 24000;
    static constexpr int kChannels    = 2;
    static constexpr int kBytesPerFrame = kChannels * 2;
    static constexpr int kMaxSeconds  = 30;
    static constexpr int kMaxBytes    = kMaxSeconds * kSampleRate * kBytesPerFrame;

signals:
    // State transitions for the UI.
    void recordingStarted();
    void recordingStopped(int durationMs);
    void playbackStarted();
    void playbackStopped();
    // Ask MainWindow to toggle the live RX audio feed off/on.  True
    // = disconnect live RX (so we don't hear over our capture or
    // playback), false = restore.  Held from recordingStarted
    // through playbackStopped as one continuous mute window.
    void muteRxRequested(bool mute);

private slots:
    // Posted from the audio thread when the 30-s buffer fills.
    void onAutoStop();
    // Fires when the dedicated playback sink finishes draining.
    void onPlaybackSinkState(QAudio::State state);

private:
    void finishRecording();
    void endPlayback(bool playedToEnd);
    void writeWavFile();
    // A recording at the sink's native rate, int16 stereo, so that
    // QAudioSink's pull-mode can consume it directly; empty on failure.
    static QByteArray pcmAtRate(const QByteArray& recorded, int sinkRateHz);

    // ── Audio-thread-visible state ──────────────────────────────────
    std::atomic<bool>     m_recording{false};
    std::atomic<int>      m_writeBytes{0};
    // Buffer is pre-sized to kMaxBytes at construction; the audio
    // thread memcpys into it at m_writeBytes.  Data ownership stays
    // with this object — never reassigned.
    QByteArray            m_buffer;

    // ── UI-thread-only state ────────────────────────────────────────
    int                   m_recordedBytes{0};     // snapshot of m_writeBytes after stop
    int                   m_recordedMs{0};
    txlin::OnAirTake      m_onAir;
    OnAirSource           m_onAirSource;
    bool                  m_playOnAir{false};
    bool                  m_playbackBlocked{false};
    bool                  m_playing{false};
    QElapsedTimer         m_recElapsed;

    // Dedicated playback pipeline.  Owns its own QAudioSink so the
    // monitor is fully decoupled from the RX sink's resample path and
    // timer cadence — sink's pull-mode consumes at its native rate,
    // which means macOS/Windows CoreAudio/WASAPI glitches from
    // timer jitter go away.  m_play holds the full
    // recording pre-converted to the sink's rate, channels and format.
    QAudioSink*            m_playSink{nullptr};
    QPointer<QIODevice>    m_playSource;
    std::unique_ptr<SwitchedPcm> m_play;
    QAudioDevice           m_outputDevice;
};

} // namespace AetherSDR
