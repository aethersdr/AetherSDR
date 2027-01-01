#pragma once

// AetherClock engine: binds an RX slice, owns that slice's DAX-hold lifecycle
// (acquire on start, follow reassignment, release on stop/slice loss), feeds the
// WWV/WWVB decoders and emits decode + alignment signals. Never touches vendor
// stream classes: the host injects a DAX-hold provider wrapping
// DaxReceive::acquireDaxChannel/releaseDaxChannel(ch, DaxConsumer::Clock)
// and subscribes via DaxReceive::subscribePcm to feedRxAudio(); native slice PCM uses
// feedRxSliceAudio(). Detectors run at a fixed 24 kHz. RX-only; only READS the
// host clock (injectable hook). Thread-agnostic QObject; wiring is queued.

#include "ClockAlignmentFrame.h"
#include "ClockDiagnostics.h"
#include "TimeFrameVoter.h"
#include "PcmFrame.h"

#include <QByteArray>
#include <QDateTime>
#include <QObject>
#include <QVector>

#include <functional>
#include <memory>

namespace AetherSDR {

class SliceModel;

class AetherClockEngine : public QObject {
    Q_OBJECT
public:
    explicit AetherClockEngine(QObject* parent = nullptr);
    ~AetherClockEngine() override;

    // Fixed decoder sample rate, independent of producer and sound-device rates.
    static constexpr int kSampleRateHz = 24000;

    // Station presets. Listening dial = carrier − 1 kHz, USB.
    static QVector<double> wwvCarrierFrequenciesMHz();  // 2.5, 5, 10, 15, 20
    static double wwvbCarrierFrequencyMHz();            // 0.060
    static double listeningDialMHz(double carrierMHz);  // carrier − 0.001

    // DAX-hold provider — set before start() whenever the audio source is
    // DAX (a missing provider warns and skips hold acquisition, so non-DAX
    // sources can drive feedRxAudio directly). The callbacks wrap the
    // central DAX ownership registry
    // (DaxReceive::acquireDaxChannel/releaseDaxChannel with
    // DaxConsumer::Clock); the engine drives them with the bound slice's
    // channel and never registers a stream privately.
    void setDaxChannelProvider(std::function<void(int)> acquire,
                               std::function<void(int)> release);

    // Radio DAX-availability hook — reports whether the connected radio
    // exposes a DAX plane at all (RadioCapabilities::hasDaxStreams, routed in
    // by the wiring layer). A backend that demodulates in-process has none and
    // drives feedRxSliceAudio() instead, so start() must not warn there about
    // an unassigned DAX channel. Unset defaults to "DAX exists", which keeps
    // the Flex path and existing callers byte-unchanged.
    void setDaxAvailabilityProvider(std::function<bool()> hasDaxStreams);

    // Host-clock READ hook (UTC ms since epoch). Defaults to
    // QDateTime::currentMSecsSinceEpoch. Tests inject a fake clock. The
    // engine never writes the OS clock.
    void setHostClock(std::function<qint64()> nowUtcMs);

    // Lock-decay watchdog timeout (ms). Decoder state only advances inside
    // process(); if audio stops arriving (or no second classifies) a
    // Locked/Acquiring state would stick forever. When this window elapses with
    // no classified second while running, the engine demotes the state one step
    // (Locked -> Acquiring -> NoSignal). Test seam; default 10000 ms, values
    // < 50 clamped to 50.
    void setLockDecayTimeoutMs(int ms);

    bool isRunning() const;
    int boundSliceId() const;               // -1 when not bound
    ClockStation configuredStation() const; // station selected at start()
    ClockLockState lockState() const;

    // Capture when binding a queued producer callback. Start/stop and selected
    // DAX changes invalidate earlier bindings, including already queued events
    // whose producer epoch is still live and was never admitted by this engine.
    quint64 inputGeneration() const;

    // WS-7 acquisition telemetry: the current diagnostics snapshot, assembled
    // on call from the decoder's read-only accessors plus the engine's
    // classified-seconds ring. The same snapshot is emitted at ~1 Hz via
    // diagnosticsUpdated() while running; this accessor is the test/bridge
    // seam (no event loop required). Default-constructed when not running.
    ClockDiagnostics currentDiagnostics() const;

public slots:
    // Bind `slice` and start decoding. `station` selects the decoder:
    // Wwv (auto-tags Wwvh by tick band) or Wwvb. Acquires the DAX hold on
    // the slice's live daxChannel() through the injected provider, follows
    // daxChannelChanged (acquire-new-before-release-old), and stops
    // gracefully (state → NoSignal, hold released) if the slice is
    // destroyed. Calling start() while running stops first.
    void start(SliceModel* slice, ClockStation station);
    void stop();

    // Convenience tune to listeningDialMHz(carrierMHz) USB; for Wwvb also sets
    // AGC off on that slice. Radio-authoritative state — applied to the live
    // slice only, never persisted; neither binds the slice nor starts the
    // engine. A locked slice refuses the whole preset (all-or-nothing).
    // The two-arg form acts on the BOUND slice (no-op when not bound); the
    // three-arg form acts on any given slice — the applet's Tune-while-stopped
    // path, acting on the strip's selected slice.
    void applyStationPreset(ClockStation station, double carrierMHz);
    void applyStationPreset(SliceModel* slice, ClockStation station,
                            double carrierMHz);

    // Legacy local/test PCM ingest (float32 interleaved stereo, native-endian,
    // 24 kHz). Production uses the typed overload below. Samples whose channel
    // differs from the bound slice's live daxChannel() are ignored.
    void feedRxAudio(int channel, const QByteArray& pcm);

    // Per-slice PCM ingest — the seam-native counterpart of feedRxAudio(),
    // with the identical payload contract (float32 interleaved stereo,
    // native-endian, 24 kHz). For backends that demodulate in-process and so
    // have no DAX channel to key on: the sender names the slice directly, so
    // this filters on the bound slice id and carries no channel semantics.
    // Payload for any other slice is ignored.
    void feedRxSliceAudio(int sliceId, const QByteArray& pcm);

    // Production typed ingress. Mono passes through; stereo averages L/2+R/2.
    // A private continuous converter preserves the detectors' fixed 24 kHz
    // domain. Source epochs, forward gaps and explicit discontinuities reset
    // conversion, acquisition, frame votes and sample-time mapping together.
    void feedRxAudio(int channel, const AetherSDR::PcmFrame& frame,
                     quint64 generation);
    void feedRxSliceAudio(int sliceId, const AetherSDR::PcmFrame& frame,
                          quint64 generation);

signals:
    void runningChanged(bool running);
    void sourceGenerationChanged(quint64 generation);
    void lockStateChanged(AetherSDR::ClockLockState state);
    void lockedChanged(bool locked);
    void stationDetected(AetherSDR::ClockStation station);
    // quality 0-100. offsetMs = decodedUtc − hostUtc at the decoded second
    // edge — POSITIVE means the host clock is BEHIND the broadcast.
    void timeDecoded(const QDateTime& utc, double offsetMs, int quality);
    void alignmentFrame(const AetherSDR::ClockAlignmentFrame& frame);
    // WS-7 telemetry (both additive, read-only w.r.t. decode behavior):
    // ~1 Hz diagnostics while running, and the raw per-frame decode re-emitted
    // instead of dying at the engine boundary (frameConfidence, DUT1/DST/leap
    // feed the debug pane).
    void diagnosticsUpdated(const AetherSDR::ClockDiagnostics& diag);
    void frameDecoded(const AetherSDR::ClockFrameInfo& frame);

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

} // namespace AetherSDR
