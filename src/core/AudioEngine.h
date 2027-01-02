#pragma once

#include "core/PcmFrame.h"
#include "core/DaxTxAudioPermit.h"
#include "core/DaxTxFeedCounters.h"

#include <QObject>
#include "RxChainRunner.h"
#include "dsp/AetherAgcStage.h"
#include "dsp/StereoLevelMatch.h"
#include "dsp/NrTap.h"
#include "TxChainLayout.h"

#include <QAudioSink>
#include <QAudioSource>
#include <QAudioDevice>
#include <QAudioFormat>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QHostAddress>
#include <QTimer>
#include <QVector>
#include "NnrControls.h"
#include "AudioDevicePreferencePolicy.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <QBuffer>
#include <QByteArray>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFutureSynchronizer>
#include <QPointer>
#include <QString>
#include <QStringList>

#include "CwRecordGate.h"
#include "TxMicChannelNormalizer.h"
#include "TxCaptureHealthTracker.h"
#include "SpectralNR.h"
#include "core/backends/TxAudioOutput.h"

class QMediaDevices;
class QThread;

#include <functional>
#include <algorithm>
#include <memory>
#include <QMutex>
#include <deque>
#include <vector>
#include <cstdint>
#include "core/backends/TxAudioSource.h"
#include "core/TxStripFacts.h"

namespace AetherSDR {

struct RadioCapabilities;

class SpecbleachFilter;
class RNNoiseFilter;
class DeepFilterFilter;
class NnrFilter;
class NvidiaAfxFilter;
class Resampler;
class TxVoiceProcessor;
class ClientEq;
class ClientComp;
class ClientGate;
class ClientTube;
class ClientPudu;
class ClientPuduMonitor;
class ClientClarity;
struct ClarityLive;
class ClientReverb;
class ClientCfc;
class ClientMultiband;
class ClientFinalLimiter;
class ClientTxTestTone;
class RxClientEffects;
class ClientQuindarTone;
class WsprBeacon;
class GeneratedTxSource;
class QuindarLocalSink;
class CwSidetoneGenerator;
#ifdef __APPLE__
class MacNRFilter;
#endif

class SpeakerFrameQueue;

// AudioEngine handles audio playback (RX) and capture (TX).
// RX: typed producer PCM reaches feedPcmFrame() at its declared 24/48 kHz rate
// (legacy byte input and Kiwi routes are 24 kHz); per-source processing precedes
// stereo-preserving conversion to the sink. See docs/audio-engine-rate-domains.md.
// TX: capture and DSP stay on the audio thread. The session's output owns
// radio packetization and pacing. Host modulators consume processed PCM.

class AudioEngine : public QObject {
    Q_OBJECT

public:
    static constexpr int DEFAULT_SAMPLE_RATE = 24000;

    struct ReceivePresentationAudioQueues {
        int playbackQueuedMs{0};
        int flexRawBufferMs{0};
        int flexOutputBufferMs{0};
        int kiwiSdrRawBufferMs{0};
        int kiwiSdrOutputBufferMs{0};
        int externalKiwiRawBufferMs{0};
        int externalKiwiOutputBufferMs{0};

        int flexTotalQueuedMs() const
        {
            return flexRawBufferMs + flexOutputBufferMs + playbackQueuedMs;
        }

        int kiwiTotalQueuedMs() const
        {
            return std::max(kiwiSdrRawBufferMs + kiwiSdrOutputBufferMs,
                            externalKiwiRawBufferMs + externalKiwiOutputBufferMs)
                   + playbackQueuedMs;
        }
    };

    explicit AudioEngine(QObject* parent = nullptr);
    ~AudioEngine() override;

    // Open the QAudioSink. Must be called once when connected.
    // Q_INVOKABLE: must run on the audio worker thread (#502)
    Q_INVOKABLE bool startRxStream();
    Q_INVOKABLE void stopRxStream();

    // Dedicated low-latency sidetone sink — independent of the RX sink.
    // Started alongside the RX sink and on-demand when the user enables
    // local sidetone for the first time after connect.
    Q_INVOKABLE bool startSidetoneStream();
    Q_INVOKABLE void stopSidetoneStream();
    Q_INVOKABLE bool startQuindarLocalSink();
    Q_INVOKABLE void stopQuindarLocalSink();

    // TX (microphone) – capture audio for the active backend
    Q_INVOKABLE bool startTxStream(const QHostAddress& radioAddress, quint16 radioPort);

    // Host-modulating backend (HL2): run the TX audio chain even though no Flex
    // stream id will ever be assigned.
    //
    // onTxAudioReady() gates on a stream id because for Flex that id IS the
    // destination — no id means nowhere to send. A backend that modulates
    // locally has a destination regardless, and the gate silently disabled the
    // test tone as well, since the tone is injected inside that callback.
    Q_INVOKABLE void setHostModulation(bool on) { m_hostModulation = on; }
    bool hostModulation() const { return m_hostModulation; }
    // Called on the audio thread for connection and capability revisions.
    void applyBackendAudioCapabilities(bool connected, const RadioCapabilities& caps,
                                       bool pcAudioEnabled, const QHostAddress& address);

    Q_INVOKABLE void stopTxStream();

    void setTxAudioSession(const AetherSDR::TxAudioSession& session);
    void setDaxTxAudioRoute(quint32 streamId, const AetherSDR::DaxTxAudioPermit& permit);
    quint32 txStreamId() const { return m_txStreamId; }

    float rxVolume() const  { return m_rxVolume.load(); }
    void  setRxVolume(float v);
    void  setRxBoost(bool on) { m_rxBoost.store(on); }
    bool  rxBoost() const { return m_rxBoost.load(); }
    // Final post-DSP linear gain on the RX path (-12..+12 dB).  Applied
    // after the optional soft-knee BOOST so the strip's RX output meter
    // (which taps post-trim) reads what hits the speakers.  Mirrors
    // ClientFinalLimiter::outputTrimDb on the TX side.
    void  setRxOutputTrimDb(float db) { m_rxOutputTrimDb.store(db); }
    float rxOutputTrimDb() const { return m_rxOutputTrimDb.load(); }

    // Total of the RX chain gains that are one number regardless of what the
    // audio is doing: EQ master gain, compressor makeup and tube output gain.
    // Counts a stage only when it is BOTH present in the operator's stored
    // chain order and enabled, mirroring runRxChain()'s own walk, so a stage
    // the operator removed from the chain contributes nothing. Read from the
    // RX singletons, which RxClientEffects mirrors into each external source's
    // own instances (syncParametersFrom), so the answer holds for every source.
    //
    // Deliberately EXCLUDES everything signal-dependent — EQ band shaping, the
    // gate, compressor gain reduction, tube drive, pudu — because no single
    // number describes those. Also excludes the output pan, which IS a scalar
    // but applies only to external Kiwi sources and is held per source behind
    // the DSP lock, so reading it at this function's call rate (per audio
    // block) would contend with the audio thread; asrSpeechRmsForTapPoint()
    // records why that is safe to leave. Copy Assist's pre-DSP tap uses this to
    // keep a saved Sensitivity calibrated across the tap-point toggle
    // (RFC #4861); see asrSpeechRmsForTapPoint(), which states the boundary.
    float rxStaticChainMakeupDb() const;

    // Client-side RX pan (0=full-left, 50=centre, 100=full-right).
    // Normally the radio handles Flex panning. External single-source audio
    // still uses this as an output pan after stereo-preserving client DSP.
    void setRxPan(int panValue);
    int  rxPan() const { return m_rxPan.load(); }
    void  setRxBufferCapMs(int ms);
    int   rxBufferCapMs() const { return m_rxBufferCapMs.load(); }
    void setReceiveJitterBuffer(int prefillMs, int bufferCapMs);
    void setReceivePresentationDelays(
        int flexDelayMs,
        int kiwiDelayMs,
        const QString& externalKiwiDelaySourceId = QString());
    void resetReceivePresentationAudioBuffers();
    void resetReceivePresentationAudioBuffersForKiwiSource(
        const QString& sourceId);

    bool isMuted() const       { return m_muted.load(); }
    void setMuted(bool m);
    bool isRxStreaming() const { return m_audioSink != nullptr; }
    // True while the local RX sink can play. Safe to read from any thread.
    bool isRxOutputOpen() const { return m_rxOutputOpen.load(); }
    bool voiceProcessorRunning() const;
    bool isTxStreaming() const { return m_audioSource != nullptr; }
    // The last TX capture start found no audio input device at all (#7078).
    // Refreshed by every startTxStream(); a format failure leaves it false.
    bool txInputDeviceMissing() const { return m_txInputDeviceMissing.load(); }
    // Which producer currently owns the QSO recorder's TX slot (#2539,
    // #4281). Both the mic monitor tap and the CW record pump reach
    // QsoRecorder::feedTxAudio, so both ends ask this one question rather
    // than each keeping its own idea of who is recording. See
    // CwRecordGate.h for why mic-capture state is not an input.
    TxRecorderSource txRecorderSource() const {
        // The first input stays the RAW any-owner interlock, deliberately not
        // cwOverTxActive: the Mic-vs-None distinction only matters while the
        // recorder's MOX-gated TX gate is open, which a foreign transmission
        // never opens — so narrowing it here would change nothing and would
        // break the two-input contract the test pins (#4281).
        return AetherSDR::txRecorderSource(
            m_radioTransmitting.load(std::memory_order_acquire),
            // "our CW over is in progress" = our keyer fired AND the radio has
            // keyed during it. Not the raw latch: see m_cwOverHadTx.
            m_cwKeyedThisOver.load(std::memory_order_acquire)
                && m_cwOverHadTx.load(std::memory_order_acquire));
    }
    // Mirror of TransmitModel::cwSpeed, used only to size the CW over-hang.
    void setCwWpm(int wpm) {
        if (wpm > 0) {
            m_cwWpm.store(wpm, std::memory_order_relaxed);
        }
    }
    // Whether a Client-Side recording is open, so the CW record pump can skip
    // rendering samples nothing will store (#4281). Orthogonal to ownership:
    // that answers WHOSE audio belongs in the file, this answers whether there
    // is a file. Stored from QsoRecorder's start/stop signals.
    void setQsoRecordingActive(bool on) {
        m_qsoRecordingActive.store(on, std::memory_order_release);
    }
    // Mirror of "the TX slice's mode is a CW mode" (VoiceModeGate isCwMode),
    // pushed by MainWindow::updateKeyerAvailability() on every mode change and
    // TX-slice reassignment. Gates the over latch: RadioModel::sendCwKey has
    // no mode gate (TCI/MIDI/HID/serial key edges arrive in any mode), so
    // without this a brushed paddle during an SSB over latches the CW over
    // machinery and hands the rest of the voice over to the record pump
    // (#4281). Leaving a CW mode ends any over in flight: both latches clear,
    // and the pump's next tick sees ownership drop and closes the recorder's
    // CW gate — so a voice over begun within the old hang records the mic.
    void setTxModeCw(bool cw) {
        const bool was = m_txModeIsCw.exchange(cw, std::memory_order_acq_rel);
        if (was && !cw) {
            m_cwKeyedThisOver.store(false, std::memory_order_release);
            m_cwOverHadTx.store(false, std::memory_order_release);
            m_cwOverWpm.store(0, std::memory_order_relaxed);
        }
    }
    // Mirror of TransmitModel's tune state (optimistic-local, then status-
    // reconciled). A tune carrier raises the interlock as an owned TX but is
    // not a CW over; cwOverTxActive excludes it (#4281).
    void setTuneActive(bool tuning) {
        m_tuneActive.store(tuning, std::memory_order_release);
    }
    // A speed our keyer will send THIS over at, min-tracked into the over-hang
    // (#4281): CWX keys at CwxModel's own per-segment wpm, independent of the
    // TransmitModel::cwSpeed mirror, and a 15 WPM segment against a 30 WPM
    // mirror would age the latch inside every 560 ms word gap (hang: 320 ms).
    // All of a message's segments announce at send time, so min-tracking
    // sizes the hang from the message's slowest speed; see
    // cwOverHangMs(int, int).
    void noteCwOverSpeed(int wpm) {
        if (wpm <= 0) {
            return;
        }
        int cur = m_cwOverWpm.load(std::memory_order_relaxed);
        while ((cur == 0 || wpm < cur)
               && !m_cwOverWpm.compare_exchange_weak(
                      cur, wpm, std::memory_order_relaxed)) {
        }
    }
    bool kiwiSdrAudioTransmitMuted() const;
    bool hasKiwiSdrAudioSource(const QString& sourceId) const;
    int  txInputSampleRate() const { return m_txInputRate; }
    int  txInputChannelCount() const { return m_txInputChannels; }
    QAudioFormat::SampleFormat txInputSampleFormat() const { return m_txInputFormat; }
    // True when the mic hands us the host engine's float mix directly, so the
    // 48 kHz float voice strip is fed without an Int16 round trip on ingress.
    bool txInputIsFloat32() const { return m_txInputFormat == QAudioFormat::Float; }
    int  txInputBytesPerSample() const { return txInputIsFloat32() ? 4 : 2; }
    bool txInputNormalizationTo48k() const;
    bool txRadeResamplingTo24k() const { return m_radeTxNeedsResample; }
    bool rxRecordingFeedAvailable() const
    {
        return m_rxProcessingRunning.load(std::memory_order_acquire)
            && !m_recordingFeedHeld.load(std::memory_order_acquire);
    }
    bool rxOutputResamplingActive() const { return m_rxOutputRate.load() != m_rxProducerRate.load(); }
    QJsonArray audioEndpointDiagnostics() const;
    QJsonObject startAutomationAudioCapture(int durationMs,
                                            const QStringList& points);
    QJsonObject stopAutomationAudioCapture();
    QJsonObject automationAudioCaptureSnapshot(bool includePcm) const;
    QJsonObject automationNr2StereoProbe() const;
    QJsonObject automationDspStereoProbe(const QString& mode) const;

    // Client-side PC mic gain (0-100 → 0.0-1.0, applied before Opus encoding)
    void setPcMicGain(int level);
    int pcMicGain() const;


    // RADE digital voice mode
    void setRadeMode(bool on);
    bool isRadeMode() const { return m_radeMode; }

    // Deliver RADE modem output (float32 PCM) to the active stream
    void sendModemTxAudio(const QByteArray& float32pcm, const TxCoordinator::Context& context);
    // Queue behind the last modem block. The token crosses the radio seam so a
    // finite-stream backend can drain conversion state before PTT is released.
    void finishModemTxAudio(quint64 token, const TxCoordinator::Context& context);
    void setMicrophoneContext(const TxCoordinator::Context& context);
    void setHostMicrophoneContext(const TxCoordinator::Context& context);
    void setRawMicrophoneContext(const TxCoordinator::Context& context);

    // DAX TX: VirtualAudioBridge feeds float32 PCM for VITA-49 TX
    void setDaxTxMode(bool on);
    bool isDaxTxMode() const { return m_daxTxMode.load(); }
    // Counts every setDaxTxMode() call, so a borrower can tell whether anyone
    // else wrote the mode while it held it.
    quint64 daxTxModeWrites() const { return m_daxTxModeWrites.load(); }
    // true: radio DAX TX route (transmit dax=1, PCC 0x0123 int16 mono)
    // false: low-latency PC mic route (transmit dax=0, PCC 0x03E3 float32 stereo)
    void setDaxTxUseRadioRoute(bool on);
    bool daxTxUseRadioRoute() const { return m_daxTxUseRadioRoute.load(); }
    // DAX/TCI transmit audio that entered the engine, how much left it as
    // packets, and how much stopped at each gate and why. Read-only (#4640).
    // `tci` is the TCI layer's own count of frames that never got this far.
    QJsonObject daxTxFeedDiagnostics() const;
    // TciServer hands over its worker's counters so one read covers both layers.
    void setTciTxAudioCounters(std::shared_ptr<const TciTxAudioCounters> counters);
    // `byVox`: the voice itself keyed the radio, so the words before the key-down
    // belong to the over.
    void setTransmitting(bool tx, bool byVox = false);
    // Silences the mic ahead of the TX chain while still keyed (TX off delay
    // past its audio window). Quindar is generated later, so it still airs.
    void setTxMicHeld(bool held) { m_txMicHeld.store(held, std::memory_order_release); }
    // Raw interlock state plus its tx_client_handle attribution, delivered as
    // one snapshot (the parse stores ownership before emitting the signal).
    void setRadioTransmitting(bool tx, bool ownedByUs);
    // Self-marshals onto the AudioEngine thread; safe from any caller.
    Q_INVOKABLE void clearTxAccumulators();
    void discardTxMedia(const TxCoordinator::Context& context);
    void feedDaxTxAudio(const QByteArray& float32pcm, const TxCoordinator::Context& context);
    // Call at bridge delivery (Linux and macOS). Captures the gates before
    // queueing the block and its accounting onto the engine thread (#4640).
    void feedDaxBridgeTxAudio(const QByteArray& float32pcm, const TxCoordinator::Context& context);
    // A TCI client's TX audio. While it keeps arriving, other audio on the
    // DAX path (feedDaxTxAudio: the DAX bridge) is dropped as tci_active, so
    // the two never interleave on the one TX stream (#7827).
    void feedTciTxAudio(const QByteArray& float32pcm, const TxCoordinator::Context& context);

    // Plays audio decoded on this computer (C-QUAM; float32 stereo, 24 kHz)
    // mixed over the radio's receive audio.
    void feedDecodedSpeech(const QByteArray& pcm);

    // Client-side NR2 (spectral noise reduction)
    // Q_INVOKABLE: called from main thread, runs on audio worker thread (#502)
    Q_INVOKABLE void setNr2Enabled(bool on);
    bool nr2Enabled() const { return m_nr2Enabled.load(); }
    // NR2 user-adjustable parameters (thread-safe via atomic in SpectralNR)
    void setNr2GainMax(float v);
    void setNr2GainFloor(float v);
    void setNr2Qspp(float v);
    void setNr2GainSmooth(float v);
    void setNr2GainMethod(int method);
    void setNr2NpeMethod(int method);
    void setNr2AeFilter(bool on);
    // Push the post-processing controls from Nr2SettingsModel to every live
    // NR2 instance. One entry point rather than four setters: the model is
    // already where the UI writes, so this is the only direction that needs
    // plumbing (#5702).
    Q_INVOKABLE void applyNr2Post2Settings();
    QJsonObject nr2RuntimeDiagnostics() const;
    // Last value published by nrGainChanged, for a view that subscribes after
    // the fact and would otherwise draw an empty strip until the next block.
    float nrGain() const { return m_nrGain.load(std::memory_order_relaxed); }
    bool  nrGainActive() const { return m_nrGainActive.load(std::memory_order_relaxed); }
    // The received audio before and after the noise reduction, for a picture
    // of it. Kept only while watched.
    NrTap& nrTap() { return m_nrTap; }

    // Both ears equally loud, on the main receive audio only. DiversityModel
    // says when one antenna plays in each.
    void setStereoLevelMatch(bool on);
    void restartStereoLevelMatch();
    float stereoLevelMatchLeftDb() const { return m_levelMatch.leftDb(); }

    // AetherAGC, on the main receive audio only (#5704). AetherAgcController
    // decides when it runs, together with the radio's own AGC.
    void setAetherAgcEnabled(bool on);
    bool aetherAgcEnabled() const;
    void setAetherAgcSpeed(const WcpAgc::Speed& speed);
    void setAetherAgcThresholdDb(double dbfs);  // Auto AGC lets go
    void setAetherAgcVolumeDb(double db);  // the slice volume the audio comes with
    void setAetherAgcAuto(bool on, std::optional<double> startDb = std::nullopt);
    // Before or after the noise reduction, for each method; nothing: as we place it.
    void setAetherAgcPlace(NrMethod method, std::optional<AetherAgcStage::Place> place);
    AetherAgcStage::Place aetherAgcPlace(NrMethod method) const;
    NrMethod nrMethodInUse() const;
    double aetherAgcThresholdDb() const;
    std::optional<double> aetherAgcAutoThresholdDb() const;
    bool readAetherAgc(AetherAgcLive& live) const { return m_aetherAgc.readLive(live); }
    // The docked meters stay live without the much larger AetherRX pictures.
    void watchRxPictures() { m_rxPictureWatchers.fetch_add(1, std::memory_order_relaxed); }
    void unwatchRxPictures() { m_rxPictureWatchers.fetch_sub(1, std::memory_order_relaxed); }
    QJsonObject opusTxPacingDiagnostics() const;
    // Tell the engine the main RX source is (or is not) the demo, so the main NR2
    // filter uses the original 256/2 geometry the demo's tiny frames need. Rebuilds
    // the active main NR2 filter if enabled so the change takes effect immediately.
    Q_INVOKABLE void setMainSourceLegacyNr2(bool legacy);
    // Client-side RN2 (RNNoise neural noise suppression)
    Q_INVOKABLE void setRn2Enabled(bool on);
    bool rn2Enabled() const { return m_rn2Enabled.load(); }
    // RN2 dry mix — fraction of the original spectrum RN2 leaves in the RX
    // output (Rn2SettingsModel owns the value). Applies to every live RX RN2
    // instance; the TX path keeps full suppression.
    void setRn2DryMix(float value);

    // Client-side RN2 — TX path (mic pre-amp).  Runs on the voice path
    // in onTxAudioReady() AFTER the RADE/DAX early-returns, so digital
    // modes never see RN2.  A separate instance from m_rn2, with its
    // enable flag in TxVoiceProcessor, so RX and TX can be toggled
    // independently.  (#2813)
    Q_INVOKABLE void setRn2TxEnabled(bool on);
    bool rn2TxEnabled() const;

    // Client-side NR4 (libspecbleach spectral noise reduction)
    Q_INVOKABLE void setNr4Enabled(bool on);
    bool nr4Enabled() const { return m_nr4Enabled.load(); }
    void setNr4ReductionAmount(float dB);
    void setNr4SmoothingFactor(float pct);
    void setNr4WhiteningFactor(float pct);
    void setNr4AdaptiveNoise(bool on);
    void setNr4NoiseEstimationMethod(int method);
    void setNr4MaskingDepth(float v);
    void setNr4SuppressionStrength(float v);

    // Client-side MNR (macOS MMSE-Wiener spectral noise reduction)
    static bool isMnrSupported();
    Q_INVOKABLE void setMnrEnabled(bool on);
    bool mnrEnabled() const { return m_mnrEnabled.load(); }
    void setMnrStrength(float normalized);
    float mnrStrength() const;

    // Client-side DFNR (DeepFilterNet3 neural noise reduction)
    Q_INVOKABLE void setDfnrEnabled(bool on);
    bool dfnrEnabled() const { return m_dfnrEnabled.load(); }
    void setDfnrAttenLimit(float db);
    float dfnrAttenLimit() const;
    void setDfnrPostFilterBeta(float beta);

    // Client-side NNR (WDSP 2.2.0 neural noise reduction).
    // Unconditional, unlike DFNR/MNR/BNR: the models are compiled into the
    // vendored WDSP, so there is no library to find and no GPU to require.
    Q_INVOKABLE void setNnrEnabled(bool on);
    bool nnrEnabled() const { return m_nnrEnabled.load(); }
    // 0..100, mapped to WDSP's mask floor (-10..-50 dB). Higher is more
    // suppression; see src/core/NnrControls.h.
    void setNnrStrength(int strength);
    int nnrStrength() const { return m_nnrStrength.load(); }
    // 0 = Standard, 1 = Premium: the operator's choice. The main RX maps it
    // onto WDSP's CW-trained pair while rxModeCw() is set (Nnr::modelSlotFor).
    void setNnrModel(int choice);
    // Push the six undocumented tuning controls from NnrSettings to every live
    // instance. One entry point rather than six setters: NnrSettings is the
    // source of truth, so the UI writes there and calls this to make it live.
    Q_INVOKABLE void applyNnrTuning();
    // The choice (0/1) the main RX's live WDSP slot belongs to.
    int nnrModel() const { return Nnr::modelChoiceForSlot(m_nnrAppliedSlot.load()); }
    // The WDSP slot (0..3) the main RX has live, or would seed with while NNR
    // is off. Converges after the next processed RX block, like nnrModel().
    int nnrAppliedSlot() const { return m_nnrAppliedSlot.load(); }
    // Mirror of "the audible slices in the radio's mixed RX stream are all CW"
    // (AetherDspMixState::mainRxCw), pushed by
    // MainWindow::updateAetherDspModePolicy() on every change to that set.
    // Callable from any thread; a change re-targets the main RX's NNR on this
    // object's thread without rebuilding it. Managed Kiwi sources follow their
    // own slice (setKiwiSdrAudioSourceCwMode).
    void setRxModeCw(bool cw);
    bool rxModeCw() const { return m_rxModeIsCw.load(std::memory_order_acquire); }

    // Optional NVIDIA Maxine AFX GPU denoiser (runtime-loaded; NVIDIA RTX/GeForce).
    static bool isBnrAvailable();
    Q_INVOKABLE void setNvAfxEnabled(bool on);
    bool nvAfxEnabled() const { return m_nvAfxEnabled.load(); }
    void setNvAfxIntensity(float ratio);

    // Client-side parametric EQ. Two instances: one on the RX audio path
    // (post-NR, pre-write to sink), one on the TX path (post-mic, pre-
    // VITA-49 encode). Both are independent from the radio-side EQ.
    // Returns non-null pointers after first prepare()/startRxStream.
    ClientEq* clientEqRx() { return m_clientEqRx.get(); }
    ClientEq* clientEqTx() { return m_clientEqTx.get(); }

    // Client-side TX dynamics processor (Pro-XL-style compressor +
    // brickwall limiter, #1661).  Runs on the TX audio path only.
    // Execution order is controlled by the TX chain order below.
    ClientComp* clientCompTx() { return m_clientCompTx.get(); }
    ClientComp* clientCompRx() { return m_clientCompRx.get(); }

    // Client-side RX downward expander / noise gate (#1661 Phase 2); the TX
    // side is retired (RN2 replaces it).
    // Single DSP module with an Expander ↔ Gate mode toggle that
    // snaps ratio + floor to known-good presets.
    ClientGate* clientGateRx() { return m_clientGateRx.get(); }

    // Client-side TX de-esser (#1661 Phase 3).  Sidechain-filtered
    // dynamics: a user-tunable bandpass feeds the envelope detector,
    // broadband attenuation (capped at amountDb) is applied when
    // sibilant energy crosses threshold.

    // Client-side TX dynamic tube saturator (#1661 Phase 4).  Three
    // selectable curves, bipolar envelope-driven drive, tilt tone
    // pre-filter, parallel dry/wet mix.
    ClientTube* clientTubeTx() { return m_clientTubeTx.get(); }
    ClientTube* clientTubeRx() { return m_clientTubeRx.get(); }

    // Client-side TX exciter — PUDU (#1661 Phase 5).  Aphex-lineage
    // vs. Behringer-lineage two-band exciter, the centrepiece of the
    // PooDoo Audio™ chain.
    ClientPudu* clientPuduTx() { return m_clientPuduTx.get(); }
    ClientPudu* clientPuduRx() { return m_clientPuduRx.get(); }

    // Client-side TX reverb — Freeverb-based room/hall effect, final
    // optional stage in the PooDoo™ chain.
    ClientReverb* clientReverbTx() { return m_clientReverbTx.get(); }
    ClientCfc* clientCfcTx() { return m_clientCfcTx.get(); }
    ClientMultiband* clientMultibandTx() { return m_clientMultibandTx.get(); }

    // AetherTX's AetherVoice stage (ClientClarity), after the chain and ahead
    // of Final Output. The UI goes through these, not the stage's own header.
    ClientClarity* clientClarityTx() { return m_clientClarityTx.get(); }
    // The operator's switch, kept while the stage cannot run. Setters save.
    bool clientClarityTxEnabled() const;
    void setClientClarityTxEnabled(bool on);
    int clientClarityTxPercent() const;            // 0 natural .. 100 pile-up
    void setClientClarityTxPercent(int percent);
    // How far down it sends (ClientClarity::Mode). Each mode has its own percent.
    enum class VoiceMode { Contest, Dx, RagChew };
    VoiceMode clientClarityTxMode() const;
    void setClientClarityTxMode(VoiceMode mode);
    struct AudioBand {
        int lowHz{0};
        int highHz{0};
        bool operator==(const AudioBand&) const = default;
    };
    // The band it sends; 0, 0 while it cannot run.
    AudioBand clientClarityTxBand() const;
    // The radio's transmit filter in audio Hz (0, 0: unknown), and whether the
    // stage can send all of it. While it cannot, it stays out of the audio
    // rather than narrow it. Any change emits clientClarityStateChanged().
    void setTxAudioPassband(int lowHz, int highHz);
    AudioBand txAudioPassband() const;
    bool clientClarityTxCoversPassband() const;
    // Its delay while it runs, in ms; 0 while it cannot.
    double clientClarityTxDelayMs() const;
    // What the CFC and AetherVoice still hold when the operator stops talking:
    // the delays of those that run, summed, in whole 10 ms, while microphone
    // audio is going through them; otherwise 0 (off, standing by, held by the
    // radio, RADE, DAX, no voice mode, no capture).
    int txVoiceTailMs() const;
    // The hold that a delay of `frames48` at 48 kHz asks for.
    static int voiceTailMsFor(int frames48);
    // Whether the transmit slice is in a voice mode
    // (TxVoiceProcessor::setVoiceMode). Any thread.
    void setTxVoiceMode(bool voice);
    bool txVoiceMode() const;
    // Would it run on microphone audio, before any radio hold?
    bool clientClarityTxRuns() const;
    // Is it running, and so the one phase rotator? No while the radio holds one
    // of its functions for the rest of an over: the Compressor's runs then.
    bool clientClarityTxHoldsPhase() const;
    // What the stage is doing right now, for its page. False when there was no
    // whole reading to be had; ask again next frame.
    bool clientClarityTxLive(ClarityLive& live) const;
    // The SSB envelope's highest point since the last call, in dB against the
    // stage's ceiling. One caller: its page.
    float takeClientClarityTxEnvelopeDb();
    enum class ClarityData { Ready, Missing, Unusable };
    ClarityData clientClarityTxData() const { return m_clientClarityData; }
    // Loads the stage's data file; not on the audio thread. A failure is
    // logged, leaves the stage out of the audio and shows in
    // clientClarityTxData().
    ClarityData loadClientClarityData(const QString& path = QString::fromLatin1(kClientClarityData));
    static constexpr const char* kClientClarityData = ":/clarity/tx-clarity.bin";

    // Final brickwall limiter — sits at the very tail of the TX audio
    // path, after every user-configurable chain stage AND after PC mic
    // gain, so no sample escapes louder than the configured ceiling
    // regardless of upstream behaviour.  Always present (not in the
    // user-reorderable chain).  Enable / ceiling persisted via
    // AppSettings under ClientFinalLimiter*.
    ClientFinalLimiter* clientFinalLimiterTx() { return m_clientFinalLimiterTx.get(); }

    // Test-tone generator at the head of the TX path.  When enabled,
    // overrides mic input with a sine before the user's DSP chain
    // runs — useful for setup / calibration.
    ClientTxTestTone* clientTxTestTone() { return m_clientTxTestTone.get(); }

    // Sample-accurate WSPR source. It replaces the post-voice-chain signal
    // on its own paced DAX/VITA-49 path, so speech processing and microphone
    // callback rates cannot distort or shorten the four-tone frame.
    WsprBeacon* wsprBeacon() { return m_wsprBeacon.get(); }
    // One paced pump serves every generated source (GeneratedTxSource). A source
    // other than the one already being pumped is refused, never interleaved.
    // The WSPR names below are thin wrappers over these.
    void startGeneratedPump(GeneratedTxSource* source, const TxCoordinator::Context& context);
    Q_INVOKABLE void stopGeneratedPump();
    void stopGeneratedPumpIfCurrent(const TxCoordinator::Context& context);
    void startWsprPump(const TxCoordinator::Context& context);
    Q_INVOKABLE void stopWsprPump();
    void stopWsprPumpIfCurrent(const TxCoordinator::Context& context);

    // Quindar tone generator (#2262).  Sits AFTER the user DSP chain
    // and PC mic gain but BEFORE the final brickwall limiter, so the
    // generated tone is unprocessed by Comp/EQ but still bounded by
    // the configured ceiling.  Driven by the TransmitModel PTT
    // coordinator on phone modes; bypassed on CW / digital.
    ClientQuindarTone* clientQuindarTone() { return m_clientQuindarTone.get(); }

    // Register a monitor that taps the post-final-limiter int16
    // stream — the exact bytes that get packetised into VITA-49.
    // Mirror of setTxPostDspMonitor but at the chain tail.
    void setTxFinalMonitor(ClientPuduMonitor* m) noexcept;

    // Register/unregister a monitor that taps the post-DSP TX int16
    // stream on the audio thread.  Passed pointer must outlive the
    // registration — clear to nullptr before destroying the monitor.
    void setTxPostDspMonitor(ClientPuduMonitor* m) noexcept;

    // Generalised TX DSP chain — each stage is a separate float processing
    // block run in order by TxVoiceProcessor at 48 kHz. The values are shared
    // with TxVoiceProcessor::Stage and must fit one 4-bit slot of the packed
    // order (TxChainLayout): 1..15, with None ending the list.
    enum class TxChainStage : uint8_t {
        None   = 0,   // sentinel / end-of-list marker
        Gate   = 1,   // retired: AetherTX has no gate (RN2 replaced it); kept so
                      // orders saved before still decode, and dropped on load
        Eq     = 2,
        DeEss  = 3,   // retired, as Gate: AetherTX has no de-esser
        Comp   = 4,
        Tube   = 5,
        Enh    = 6,   // PUDU slot
        Reverb = 7,
        Cfc    = 8,   // WDSP CFC (RFC #4836)
        Multiband = 9,  // four-band compressor (RFC #4836)
    };
    static constexpr int kMaxTxChainStages = TxChainLayout::kSlots;

    // The packed order the audio thread loads each block. Tests only.
    uint64_t txChainPackedForTest() const noexcept;

    // RX chain — same packed-atomic dispatcher pattern as TX, applied
    // to playback audio after the radio's NR has run.  Phase 0 ships
    // the framework with no implemented stages; Phase 1+ slot in the
    // RX-side ClientEq, ClientGate, ClientComp, ClientTube, ClientPudu
    // instances.  See plans/poodoo-rx-chain.md.
    enum class RxChainStage : uint8_t {
        None  = 0,   // sentinel / end-of-list marker
        Eq    = 1,
        Gate  = 2,
        Comp  = 3,
        Tube  = 4,
        Pudu  = 5,
        // 6 was DeEss (there is no RX de-esser); reserved so a future stage cannot
        // reinterpret an old packed chain. Order persists by NAME
        // (saveClientRxChainOrder); a stored "DeEss" is dropped by isRetiredRxStageName().
    };
    static constexpr int kMaxRxChainStages = 8;  // packs into uint64_t

    void setRxChainStages(const QVector<RxChainStage>& stages);
    QVector<RxChainStage> rxChainStages() const;
    // Emit nrGainChanged only when the reading has moved enough to see, or
    // the active flag flipped. Audio thread.
    void publishNrGainIfChanged(float gain, bool active);
    NrMethod activeNrMethod() const;

    // Drop settings keys for stages and parameters this build no longer has,
    // so they stop riding along in every operator's settings file. Runs once
    // at load, after the modules that might still have wanted them.
    void dropRetiredSettingsKeys();

    void loadClientRxChainOrder();
    void saveClientRxChainOrder() const;

    // Set the ordered list of stages.  UI thread API; commits an
    // atomic snapshot that the audio thread picks up on its next block.
    // Repeats are dropped and every canonical stage the order lacks is
    // appended, as on load, so a stage is bypassed by its processor's
    // enable flag, never by leaving it out.  Persists what was packed.
    void setTxChainStages(const QVector<TxChainStage>& stages);
    // A chain order from stage names, as the settings file and profiles store
    // it. The retired "Gate" and "DeEss" are dropped; unknown names are
    // skipped. An order that names a retired stage and is otherwise the old
    // default (Eq, Comp, Tube, Enh, Reverb) is a pre-retirement default the
    // operator never changed, so it becomes today's default. Empty when no
    // name parses.
    static QVector<TxChainStage> txChainFromNames(const QStringList& names);
    QVector<TxChainStage> txChainStages() const;

    // ── Master TX bypass ─────────────────────────────────────────
    // Single source of truth for the chain-wide BYPASS state shared
    // between the docked Chain applet's BYPASS button and the channel
    // strip's BYPASS button.  setTxBypassed(true) snapshots the
    // currently-enabled TX stages and disables them all; calling
    // setTxBypassed(false) restores only those stages that were on
    // before bypass engaged.  Stages flipped on manually while bypass
    // was active survive the restore (they're not in the snapshot).
    // Emits txBypassChanged(bool) on transitions.
    void setTxBypassed(bool on);
    bool isTxBypassed() const;
    // The voice functions the radio's modulator holds to the end of the over
    // (bit txIndex(TxVoiceFunction)); the strip skips them meanwhile
    // (TxVoiceProcessor::setRadioHeldFunctions). Any thread.
    void setTxRadioHeldFunctions(quint8 mask);
    // Whether the radio's modulator holds the compressor now: its own
    // compressor runs and publishes TX:COMPPEAK itself.
    bool txRadioHoldsCompression() const;

    // ── Master RX bypass ─────────────────────────────────────────
    // Sibling of the TX bypass plumbing above.  Same snapshot-and-
    // restore semantics applied to the RX chain, plus the AetherNR
    // cluster: whichever noise-reduction method is running is switched
    // off with the chain and put back on release, so a bypassed RX
    // path is genuinely unprocessed.  Stages without an implemented DSP
    // class (currently DeEss) are skipped — they're already no-ops in
    // the dispatcher, so disabling them is moot.
    // Emits rxBypassChanged(bool) on transitions.
    void setRxBypassed(bool on);
    bool isRxBypassed() const;

    // Legacy two-stage API — the existing ClientCompEditor combo box
    // still drives this during the transition to the generalised chain.
    // Reads the relative position of Comp vs Eq in the current chain.
    // Set swaps those two stages in-place without disturbing the others.
    // To be removed when the CHAIN applet takes over chain editing.
    enum class TxChainOrder {
        CompThenEq = 0,
        EqThenComp = 1,
    };
    void setTxChainOrder(TxChainOrder order);
    TxChainOrder txChainOrder() const;

    void loadClientCompSettings();
    // Settings from before the Compressor's switch covered its Drive, Phase and
    // limiter keep their sound, once (ClientCompOffState.h).
    void migrateClientCompOffState();
    void loadClientCompRxSettings();
    void saveClientCompRxSettings() const;
    void saveClientCompSettings() const;

    // Client-side RX gate — persistence mirrors the compressor. AetherTX
    // has no gate (RN2 replaces it) and no de-esser; migrateRetiredTxStages()
    // carries an enabled TX gate over to RN2 once, and
    // dropRetiredSettingsKeys() removes both stages' other keys.
    void loadClientGateRxSettings();
    void saveClientGateRxSettings() const;
    void migrateRetiredTxStages();

    // RX-side counterpart (#2425).

    // Client-side TX dynamic tube — persistence.
    void loadClientTubeSettings();
    void loadClientTubeRxSettings();
    void saveClientTubeRxSettings() const;
    void saveClientTubeSettings() const;

    // Client-side TX PUDU exciter — persistence.
    void loadClientPuduSettings();
    void loadClientPuduRxSettings();
    void saveClientPuduRxSettings() const;
    void saveClientPuduSettings() const;

    // Client-side TX reverb (Freeverb) — persistence.
    void loadClientReverbSettings();
    // Non-const because it emits clientReverbStateChanged() at the
    // end so any UI bound to the reverb (strip panel, docked applet,
    // floating editor) can refresh from a single notification path
    // instead of polling on a timer.
    void saveClientReverbSettings();
    // The AetherVoice stage, one nested-JSON key (ClientClarityJson). Save
    // emits clientClarityStateChanged().
    void loadClientClaritySettings();
    void saveClientClaritySettings();
    // Client-side TX CFC, one nested-JSON key (ClientCfcJson). Save emits
    // clientCfcStateChanged().
    void loadClientCfcSettings();
    void saveClientCfcSettings();
    // Client-side TX Multiband, one nested-JSON key (ClientMultibandJson);
    // solo is never stored. Save emits clientMultibandStateChanged().
    void loadClientMultibandSettings();
    void saveClientMultibandSettings();
    void loadClientFinalLimiterSettings();
    void saveClientFinalLimiterSettings() const;
    // Aetherial Tube Pre-Amp TX state — nested-JSON shape under one key
    // so future mic-preamp toggles (high-pass, phase invert, etc.) can
    // land without further migration.  Today: {"rn2": bool}.  (#2813)
    void loadAetherialTubePreampTxSettings();
    void saveAetherialTubePreampTxSettings() const;
    void loadClientQuindarSettings();
    void saveClientQuindarSettings() const;

    // Post-Client-EQ audio tap for the editor's FFT analyzer.  Exposes
    // a rolling mono buffer filled on the audio thread; UI thread copies
    // the most-recent N samples for FFT without allocating or blocking.
    // `out` is filled newest-last (FIFO-style), returns true on success.
    static constexpr int kClientEqTapSize = 2048;  // ~85ms at 24 kHz
    bool copyRecentClientEqRxSamples(float* out, int count) const;
    bool copyRecentClientEqTxSamples(float* out, int count) const;
    // Of the received samples: a KiwiSDR's is not the main stage's.
    double clientEqRxTapRate() const { return m_clientEqTapRxRate.load(std::memory_order_relaxed); }

    // Load/save all EQ state (enable flag, active band count, per-band
    // params) via AppSettings. `path` is "Rx" or "Tx" — used as the key
    // prefix. Call loadClientEqSettings() once at startup (before the
    // applet wires up); saves happen live from the applet as the user
    // edits.
    void loadClientEqSettings();
    void saveClientEqSettings() const;

    // Ensure FFTW wisdom is loaded/generated. Returns true if wisdom
    // needs to be generated (slow). Call generateWisdom() in that case.
    static bool needsWisdomGeneration();
    static QString wisdomFilePath();
    // Must be called from a worker thread — blocks for several minutes.
    static SpectralNR::WisdomResult generateWisdom(
        SpectralNR::WisdomProgressCb progress = nullptr,
        SpectralNR::WisdomCancelCb shouldCancel = nullptr);

    // Shutdown join for the audio thread (#6287). Teardown on that thread
    // (NNR, NR2, NR4) waits for the FFTW planner locks, and a plan held by
    // another thread can't be interrupted. So this keeps waiting while either
    // planner lock is held, logging under `phase` every 5 s, and gives up only
    // after `idleBudgetMs` of consecutive waiting with both locks free.
    static bool joinThreadWhilePlannerBusy(QThread& thread, int idleBudgetMs,
                                           const char* phase);

    // Device selection (restarts the stream if currently running). Only an
    // operator's choice is written to AudioOutputDeviceId / AudioInputDeviceId.
    void setOutputDevice(const QAudioDevice& dev,
                         AudioDeviceSelection selection = AudioDeviceSelection::OperatorChoice);
    void setInputDevice(const QAudioDevice& dev,
                        AudioDeviceSelection selection = AudioDeviceSelection::OperatorChoice);
#ifdef Q_OS_MACOS
    void setAllowBluetoothTelephonyOutput(bool on);
#endif
    QAudioDevice outputDevice() const { return m_outputDevice; }
    QAudioDevice inputDevice()  const { return m_inputDevice; }
    // The capture device in use, safe from any thread. session changes with every
    // capture stream and device selection.
    struct MicCaptureDevice {
        QByteArray id;
        QString    name;
        quint64    session{0};
    };
    MicCaptureDevice micCaptureDevice() const;
    qsizetype rxBufferBytes() const { return m_rxBufferBytes.load(); }
    qsizetype rxBufferPeakBytes() const { return m_rxBufferPeakBytes.load(); }
    // Sum of queued durations across sources, excluding the device queue.
    // Bytes span producer and device domains; no single rate converts them.
    double rxBufferMs() const { return m_rxBufferMs.load(); }
    double rxBufferPeakMs() const { return m_rxBufferPeakMs.load(); }
    quint64 rxBufferUnderrunCount() const { return m_rxBufferUnderrunCount.load(); }
    int rxBufferSampleRate() const { return m_rxBufferSampleRate.load(); }
    // 1 on a mono-only RX output, else 2 (#7616).
    int rxDeviceChannelCount() const { return m_rxDeviceChannels.load(); }
    int rxPlaybackQueuedMs() const
    {
        return m_rxPlaybackQueuedMs.load(std::memory_order_relaxed);
    }
    ReceivePresentationAudioQueues receivePresentationAudioQueues() const;
    quint64 receivePresentationOutputSignalEmitCount() const
    {
        return m_receivePresentationOutputSignalEmitCount.load(
            std::memory_order_relaxed);
    }
    quint64 receivePresentationOutputSignalSuppressedCount() const
    {
        return m_receivePresentationOutputSignalSuppressedCount.load(
            std::memory_order_relaxed);
    }

    // Local CW sidetone generator — accessor used by RadioModel signal
    // routing and PhoneCwApplet UI bindings.
    CwSidetoneGenerator* cwSidetone() { return m_cwSidetone.get(); }

    // Key both the audible and the recorder sidetone generators from one call so
    // every local CW source drives them in lockstep (the recorder copy captures our
    // own sidetone in Client-Side QSO recordings, #2539). `when` is the edge's
    // scheduled instant (#4890); scheduled sources pass their grid deadline, others
    // take now(). Unlike RadioModel::sendCwKeyEdge, there is no epoch "unscheduled"
    // sentinel here: passing {} would stamp the epoch.
    void setCwKeyDown(bool down,
                      std::chrono::steady_clock::time_point when =
                          std::chrono::steady_clock::now());

    // Start the CW-sidetone record pump (#2539). CW has no mic-driven
    // onTxAudioReady, so a free-running timer on the audio thread feeds the
    // recorder the local sidetone while the radio is keyed for CW. Idempotent;
    // must be invoked on the audio thread (queued) after moveToThread().
    void startCwRecordPump();

    // Enable/disable the TX-side CW-decode tap (#2417).  When enabled,
    // the sidetone generator's mono signal is mirrored — downsampled
    // from 48 kHz to 24 kHz stereo float — and emitted via
    // txDecodeAudioReady() so MainWindow can hand it to CwDecoder.
    // The tap is also gated by sidetone enable; if the operator has
    // turned local sidetone off there is nothing to decode.
    void setCwDecodeTxTapEnabled(bool on)
    {
        m_cwDecodeTxTapEnabled.store(on, std::memory_order_relaxed);
    }
    bool isCwDecodeTxTapEnabled() const
    {
        return m_cwDecodeTxTapEnabled.load(std::memory_order_relaxed);
    }

    void setTncRxTapEnabled(bool on)
    {
        m_tncRxTapEnabled.store(on, std::memory_order_relaxed);
    }
    bool isTncRxTapEnabled() const
    {
        return m_tncRxTapEnabled.load(std::memory_order_relaxed);
    }

    // Thread-safe input from the model owner. Device work stays on this
    // object's thread and the delivery queue outlives a reentrant close.
    std::weak_ptr<SpeakerFrameQueue> speakerPlayback() const { return m_speakerQueue; }
    void postSpeakerFrame(const PcmFrame& frame);
    void setSpeakerPlaybackMuted(bool muted);

public slots:
    void setLineOutCaptureEnabled(bool enabled);
    // Legacy internal/playback ingress: native float32 stereo at 24 kHz.
    // Live producers use feedPcmFrame so validation survives queued delivery.
    void feedAudioData(const QByteArray& pcm);
    void feedPcmFrame(const AetherSDR::PcmFrame& frame);
    void feedKiwiPcmFrame(const QString& sourceId, const AetherSDR::PcmFrame& frame);
    // Receives decoded KiwiSDR PCM after a clean protocol decoder exists.
    // Same format as feedAudioData(): 24 kHz stereo float32.
    void feedKiwiSdrAudioData(const QByteArray& pcm24kStereoFloat);
    void feedKiwiSdrAudioData(const QString& sourceId,
                              const QByteArray& pcm24kStereoFloat);
    void setKiwiSdrAudioEnabled(bool on);
    void setKiwiSdrAudioSourceEnabled(const QString& sourceId, bool on);
    void setKiwiSdrAudioSourceGain(const QString& sourceId, float gainPercent);
    void setKiwiSdrAudioSourceMuted(const QString& sourceId, bool muted);
    void setKiwiSdrAudioSourceKeepDuringTx(const QString& sourceId, bool keep);
    void setKiwiSdrAudioSourceResumeHold(const QString& sourceId, int holdMs);
    void setKiwiSdrAudioSourcePan(const QString& sourceId, int pan);
    // Mirror of "this source's assigned slice is a CW mode" (isCwMode). A
    // change re-targets the source's NNR without rebuilding it.
    void setKiwiSdrAudioSourceCwMode(const QString& sourceId, bool cw);
    void setKiwiSdrAudioTransmitMuted(bool muted);
    void removeKiwiSdrAudioSource(const QString& sourceId);

signals:
    void lineOutPcmReady(const AetherSDR::PcmFrame& frame, bool transmitting);
    void rxStarted();
    void rxStopped();
    // The local RX sink opened or closed (PC Audio, device loss, shutdown).
    void rxOutputOpenChanged(bool open);
    void levelChanged(float rms);  // audio level for VU meter, 0.0–1.0
    // Linear post-NR / pre-NR block RMS on the main RX path (1.0 = passthrough,
    // 0.0 = fully suppressed), the same for every NR method. `active` is false when
    // no method runs or the chain is bypassed for TX. Emitted only when the reading
    // changes (publishNrGainIfChanged()).
    void nrGainChanged(float gain, bool active);
    void nr2EnabledChanged(bool on);
    void nr4EnabledChanged(bool on);
    void mnrEnabledChanged(bool on);
    void rn2EnabledChanged(bool on);
    void rn2TxEnabledChanged(bool on);   // RN2 on the TX mic pre-amp (#2813)
    void dfnrEnabledChanged(bool on);
    void nnrEnabledChanged(bool on);
    void nvAfxEnabledChanged(bool on);
    void txRawPcmReady(const QByteArray& pcm, const AetherSDR::TxCoordinator::Context& context);
    // Post-final-limiter TX monitor PCM (24 kHz stereo int16), the exact stream sent
    // to the radio; fires for all phone TX and feeds Client-Side TX recording
    // (QsoRecorder::feedTxAudio, #3556). Emitted on the audio thread. `source` is the
    // origin (contract in TxAudioSource.h):
    //   onTxAudioReady   -> Microphone (full voice TX DSP)
    //   feedTciTxAudio,
    //   feedDaxTxAudio   -> ClientLeveled (external TCI/DAX owns its level, #4796)
    //   sendModemTxAudio -> Microphone (on a host-modulating radio: AX.25, voice
    //                       keyer, TX playback; no client-side mic gain)
    //   startWsprPump    -> EngineGenerated (unattended)
    // A slot that asserts on the tag must compare the enum: QVariant::toBool() reads
    // both ClientLeveled and EngineGenerated as true.
    void txFinalMonitorPcmReady(const QByteArray& int16Stereo,
                                TxAudioSource source);
    // Same samples, separate transport authority. Recorder/monitor consumers
    // remain on the unguarded local tap above. `strip` is what the AetherTX
    // strip did to this block (only onTxAudioReady's blocks pass it), carried
    // so the modulator's owner decision is made from this block's own facts.
    void txTransportPcmReady(const QByteArray& int16Stereo, TxAudioSource source,
                             const AetherSDR::TxCoordinator::Context& context,
                             const AetherSDR::TxStripFacts& strip);
    void modemTxAudioFinished(quint64 token, const AetherSDR::TxCoordinator::Context& context);
    // Local CW/CWX sidetone for the Client-Side QSO recorder (#2539), 24 kHz
    // stereo int16 — the recorder's native WAV format. Pumped on the audio
    // thread while the radio is keyed for CW (no mic-driven onTxAudioReady in
    // CW). Connect to QsoRecorder::feedTxAudio.
    void cwSidetoneRecordPcmReady(const QByteArray& int16Stereo);
    // True while WE are sending CW (radio keyed + our keyer active), so the
    // recorder opens its TX gate for CW the same way moxChanged does for voice.
    // Ownership-correct: driven by our local keyer, not any-owner interlock.
    void cwRecordingActiveChanged(bool active);
    // Sidetone-tapped audio for the TX-side CW decoder (#2417).  Emitted
    // from the audio thread; receivers should connect via Qt::AutoConnection
    // (which becomes queued across threads) so feedAudio() lands on the
    // decoder's thread.  Format: 24 kHz stereo float32 — same as the
    // RX demodulated mix so CwDecoder::feedAudio()
    // accepts it without a separate adapter.
    void txDecodeAudioReady(const QByteArray& pcm24kStereoFloat);
    // `channels` is carried explicitly (#4489) rather than left for a consumer
    // to infer from the block's byte count — every current emit site passes 2
    // (interleaved stereo, see writeAudio()), but a consumer must not assume
    // that stays true; it must read this argument.
    void receivePresentationPostDspAudioReady(const QString& source,
                                              const QString& sourceId,
                                              const QByteArray& pcmFloat,
                                              int sampleRate,
                                              int channels);
    // The same source-tagged, unthrottled stream, taken where each block
    // ENTERS processMixedRxAudioData(): ahead of the client NR stage
    // (NR2/RN2/NR4/DFNR/BNR/MNR), the RX effects chain, output resampling,
    // boost, trim and pan. Whatever the radio or the Kiwi did to the audio is
    // still in it — this is "before AetherSDR's DSP", not "off the antenna".
    //
    // `sampleRate` is the source's PRODUCER rate (the Flex stream's rate,
    // 24 kHz for a Kiwi), not the output rate the post-DSP signal carries.
    // The two differ whenever the sink runs at another rate, so a consumer
    // that switches between them must read it rather than carry it over.
    //
    // Copy Assist listens here when the operator asks to transcribe ahead of
    // noise reduction, whose artifacts can confuse a speech model more than
    // the noise it removes.
    void receivePresentationPreDspAudioReady(const QString& source,
                                             const QString& sourceId,
                                             const QByteArray& pcmFloat,
                                             int sampleRate,
                                             int channels);
    void rxRecordingPcmReady(const AetherSDR::PcmFrame& frame);
    void receivePresentationOutputAudioReady(const QString& source,
                                             const QString& sourceId,
                                             const QByteArray& pcmStereoFloat,
                                             int sampleRate);

    void pcMicLevelChanged(float peakDbfs, float avgDbfs);  // client-side PC mic metering
    // The captured microphone's mono peak over durationMs, before the AetherTX strip
    // and every gain, with the capture device that produced it. Not emitted while TCI/DAX owns TX audio; tagged
    // EngineGenerated while the test tone replaces the microphone.
    void micCapturePeakMeasured(float peakDbfs, int durationMs, AetherSDR::TxAudioSource source,
                                const QByteArray& deviceId, const QString& deviceName,
                                quint64 session);
    void txInputDeviceMissingChanged(bool missing);
    void scopeSamplesReady(const QByteArray& monoFloat32Pcm, int sampleRate, bool tx);
    // Emitted on the local TX audio that will feed the radio. For PC mic
    // voice this is after the strip, PC mic gain, and final limiter; for
    // DAX/TCI/RADE digital bypasses this is the pre-packetization waveform
    // because those paths intentionally skip the voice chain.
    void txPostChainScopeReady(const QByteArray& monoFloat32Pcm, int sampleRate);
    // RX mirror of txPostChainScopeReady (~125 Hz) for the channel strip's RX
    // waveform panel. LOSSY, DISPLAY ONLY: the 8 ms throttle discards whole blocks,
    // so with short blocks (NR2 drains 5.33 ms Flex packets back to back) about half
    // the audio is dropped (#4486). Anything needing every sample belongs on
    // receivePresentationPostDspAudioReady. Untagged: all RX sources interleave here.
    void rxPostChainScopeReady(const QByteArray& monoFloat32Pcm, int sampleRate);
    void tncRxAudioReady(const QByteArray& monoFloat32Pcm, int sampleRate);
    void radioTransmittingChanged(bool tx);
    // Emitted from the thread that changed the mode; read isDaxTxMode() on arrival.
    void daxTxModeChanged(bool on);
    void mutedChanged(bool muted);                          // local audio output mute state
    void inputDeviceChanged();
    void micCaptureDeviceChanged();
    void outputDeviceChanged();
    void txBypassChanged(bool on);                          // master TX BYPASS state
    void rxBypassChanged(bool on);                          // master RX BYPASS state
    // Fired by saveClientReverbSettings() after any reverb param
    // changes — UI surfaces (strip panel + docked applet) listen and
    // refresh from a single notification path instead of polling.
    void clientReverbStateChanged();
    // The AetherVoice stage's settings, voice mode or data changed.
    void clientClarityStateChanged();
    // Fired by saveClientCfcSettings(): the CFC panel and applet refresh.
    void clientCfcStateChanged();
    // Fired by saveClientMultibandSettings(), likewise.
    void clientMultibandStateChanged();

private slots:
    void onTxAudioReady();
    // CW-sidetone record pump tick (#2539): while the radio is keyed for CW,
    // render the local sidetone and feed it to the QSO recorder.
    void onCwRecordPump();

private:
    enum class RxAudioBuffer {
        Main,
        KiwiSdr,
    };

    enum class RxDspSource {
        Main,
        KiwiSdr,
    };

    struct ExternalRxAudioSourceState {
        QString id;
        std::optional<PcmFrame> pcmFrame;
        PcmFrameGate pcmIngress;
        std::unique_ptr<RxClientEffects> clientEffects;
        QByteArray rxBuffer;
        std::deque<QByteArray> rxPackets;
        QByteArray outputBuffer;
        QByteArray nr2Output;
        std::unique_ptr<SpectralNR> nr2;
        std::unique_ptr<RNNoiseFilter> rn2;
#ifdef HAVE_SPECBLEACH
        std::unique_ptr<SpecbleachFilter> nr4;
#endif
#ifdef __APPLE__
        std::unique_ptr<MacNRFilter> mnr;
#endif
#ifdef HAVE_DFNR
        std::unique_ptr<DeepFilterFilter> dfnr;
#endif
        std::unique_ptr<NnrFilter> nnr;
#ifdef HAVE_NVIDIA_AFX
        std::unique_ptr<NvidiaAfxFilter> nvAfx;
#endif
        std::unique_ptr<Resampler> rxResampler;
        std::unique_ptr<Resampler> rxResamplerR;
        float gain{1.0f};
        int pan{50};
        int presentationDelayMs{0};
        bool enabled{false};
        bool muted{false};
        // Whether this source's own assigned slice is a CW mode, so its NNR
        // runs the CW-trained slot (Nnr::modelSlotFor).
        bool cwMode{false};
        // Transmit gating is presentation-only for managed Kiwi sources:
        // the feed, jitter buffer, and DSP keep running through TX, and
        // only the final mix contribution is ramped to zero. With
        // keepAudioDuringTx set the source stays audible during TX.
        // txResumeHoldMs > 0 keeps the gate closed that long past unkey so
        // the resume lands on post-TX audio instead of the operator's own
        // delayed TX tail (default QDeadlineTimer is already expired, so
        // an unarmed deadline never holds the gate).
        bool keepAudioDuringTx{false};
        int txResumeHoldMs{0};
        QDeadlineTimer txResumeDeadline;
        float txGateGain{1.0f};
        bool prebuffering{false};
        bool dspInitializationPending{false};
    };

    struct AutomationAudioCaptureChunk {
        QString point;
        QString source;
        QString sourceId;
        int sampleRate{DEFAULT_SAMPLE_RATE};
        int channels{2};
        qint64 startNs{0};
        QByteArray pcm;
    };

    QAudioFormat makeFormat() const;
    float computeRMS(const QByteArray& pcm) const;
    QByteArray applyBoost(const QByteArray& pcm, float gain) const;
    void deliverDaxAudio(const QByteArray& pcm, TxAudioOutput::Format format, TxAudioSource source,
                         const TxCoordinator::Context& context);
    void deliverMicrophoneAudio(const QByteArray& pcm, const TxCoordinator::Context& context);
    void emitScopeFromFloat32Stereo(const QByteArray& pcm, int sampleRate, bool tx);
    void emitScopeFromInt16Stereo(const QByteArray& pcm, int sampleRate, bool tx);
    void emitTxPostChainScopeFromInt16Stereo(const QByteArray& pcm, int sampleRate);
    void emitTxPostChainScopeFromFloat32Stereo(const QByteArray& pcm, int sampleRate);
    void emitRxPostChainScopeFromFloat32Stereo(const QByteArray& pcm, int sampleRate);
    void emitTncRxTapFromFloat32Stereo(const QByteArray& pcm, int sampleRate);
    QByteArray resampleStereo(const QByteArray& pcm,
                              RxDspSource source = RxDspSource::Main,
                              ExternalRxAudioSourceState* externalSource = nullptr);
    void processRxAudioData(const QByteArray& pcm, bool emitTncTap,
                            RxAudioBuffer targetBuffer = RxAudioBuffer::Main);
    void trimMainRxBuffers(qsizetype targetRawBytes);
    void trimRxSourceBuffers(qsizetype targetRawBytes, RxDspSource source,
                             ExternalRxAudioSourceState* externalSource = nullptr);
    void processMixedRxAudioData(const QByteArray& pcm,
                                 RxDspSource source = RxDspSource::Main,
                                 ExternalRxAudioSourceState* externalSource = nullptr);
    void captureAutomationAudio(const QString& point,
                                const QString& source,
                                const QString& sourceId,
                                const QByteArray& pcm,
                                int sampleRate,
                                int channels);
    void processNr2(const QByteArray& stereoPcm,
                    RxDspSource source = RxDspSource::Main,
                    ExternalRxAudioSourceState* externalSource = nullptr);
    static void processNr2Stereo(SpectralNR& nr2,
                                 const float* src,
                                 int stereoFrames,
                                 QByteArray& output);
    void updateRxBufferStats();
    ExternalRxAudioSourceState* externalKiwiSource(const QString& sourceId,
                                                   bool create);
    bool kiwiSdrAudioActive() const;
    bool externalKiwiSourceProcessing(
        const ExternalRxAudioSourceState& source) const;
    bool anyExternalKiwiAudioEnabled() const;
    bool anyExternalKiwiBufferQueued() const;
    qsizetype externalKiwiOutputBufferBytes() const;
    bool ensureLegacyKiwiDspState();
    bool ensureExternalKiwiSourceDspState(const QString& sourceId);
    bool ensureAllKiwiDspState();
    void scheduleAllKiwiDspStateInitialization();
    void resetLegacyKiwiDspState();
    void clearLegacyKiwiDspState();
    void resetExternalKiwiDspState(ExternalRxAudioSourceState& source);
    void clearExternalKiwiDspState(ExternalRxAudioSourceState& source);
    std::unique_ptr<SpectralNR> createNr2Filter(
        const QString& label, bool forceLegacyGeometry = false,
        int producerRate = DEFAULT_SAMPLE_RATE) const;
    std::unique_ptr<RNNoiseFilter> createRn2Filter(const QString& label,
        int producerRate = DEFAULT_SAMPLE_RATE) const;
    RNNoiseFilter* rn2ForSource(RxDspSource source,
                                ExternalRxAudioSourceState* externalSource) const;
#ifdef HAVE_SPECBLEACH
    std::unique_ptr<SpecbleachFilter> createNr4Filter(const QString& label,
        int producerRate = DEFAULT_SAMPLE_RATE) const;
    SpecbleachFilter* nr4ForSource(
        RxDspSource source,
        ExternalRxAudioSourceState* externalSource) const;
#endif
#ifdef __APPLE__
    std::unique_ptr<MacNRFilter> createMnrFilter(const QString& label,
        int producerRate = DEFAULT_SAMPLE_RATE) const;
    MacNRFilter* mnrForSource(RxDspSource source,
                              ExternalRxAudioSourceState* externalSource) const;
#endif
#ifdef HAVE_DFNR
    std::unique_ptr<DeepFilterFilter> createDfnrFilter(const QString& label,
        int producerRate = DEFAULT_SAMPLE_RATE) const;
    DeepFilterFilter* dfnrForSource(
        RxDspSource source,
        ExternalRxAudioSourceState* externalSource) const;
#endif
    // modelSlot is a WDSP slot: nnrMainRxSlot() for the main RX, the bare
    // NnrSettings choice for the legacy Kiwi path. A managed source's slot is
    // set from its cwMode when the filter is installed.
    std::unique_ptr<NnrFilter> createNnrFilter(const QString& label, int modelSlot,
        int producerRate = DEFAULT_SAMPLE_RATE) const;
    int nnrMainRxSlot() const;
    void applyNnrMainRxSlot();
    NnrFilter* nnrForSource(
        RxDspSource source,
        ExternalRxAudioSourceState* externalSource) const;
#ifdef HAVE_NVIDIA_AFX
    std::unique_ptr<NvidiaAfxFilter> createNvAfxFilter(const QString& label,
        int producerRate = DEFAULT_SAMPLE_RATE) const;
    NvidiaAfxFilter* nvAfxForSource(
        RxDspSource source,
        ExternalRxAudioSourceState* externalSource) const;
#endif
    // RX comp operates on the post-Gate float32 stereo buffer.
    void applyClientCompRxFloat32(QByteArray& float32);
    // RX gate operates on the post-EQ float32 stereo buffer.
    void applyClientGateRxFloat32(QByteArray& float32);
    // RX de-esser operates on the post-Comp float32 stereo buffer (#2425).
    // RX tube operates on the post-Comp float32 stereo buffer.
    void applyClientTubeRxFloat32(QByteArray& float32);
    // RX pudu operates on the post-Tube float32 stereo buffer.
    void applyClientPuduRxFloat32(QByteArray& float32);
    void updateAuxiliaryClientEffectMeters(RxClientEffects& source);
    // Whose audio the RX pictures and meters show while the main source is
    // off: of several, the first, until it has been quiet for a moment.
    bool auxiliaryOwnsDisplay(const RxClientEffects* source);
    const RxClientEffects* m_shownAuxiliary{nullptr};  // only compared
    std::int64_t m_shownAuxiliaryMs{0};

    void accumulatePcMicMeterInt16Stereo(const QByteArray& int16stereo);
    void logTxInputChannelDiagnostics(const TxMicChannelNormalizer::Diagnostics& diagnostics,
                                      const char* route);
    static TxCaptureHealthTracker::CaptureState txCaptureState(QAudio::State state);
    qint64 txCaptureBufferedBytes() const;
    qint64 txCaptureBufferCapacityBytes() const;
    qint64 txCaptureNowMs() const;
    bool tciAudioFresh() const;
    void pumpGeneratedSource();
    // `markExternalSource` arms the TCI active-audio timer (it means "a TCI/DAX
    // client is feeding"); `source` is the origin tag forwarded to the backend.
    // They are SEPARATE because they stopped agreeing: the AX.25 modem and the
    // generated pump both feed with markExternalSource false, and only one of them is
    // EngineGenerated. Deriving the tag from the flag is what put AX.25 in the
    // beacon's bucket, and a beacon's bucket has no mic slider in it.
    void feedExternalTxAudio(const QByteArray& float32pcm, const TxCoordinator::Context& context);
    void feedDaxTxAudioInternal(const QByteArray& float32pcm,
                                bool markExternalSource,
                                bool forceRadioDaxRoute,
                                TxAudioSource source,
                                const TxCoordinator::Context& context);
    bool selectTxContext(const TxCoordinator::Context& context);
    TxCoordinator::Context m_microphoneContext;
    TxCoordinator::Context m_hostMicrophoneContext;
    TxCoordinator::Context m_rawMicrophoneContext;
    TxCoordinator::Context m_accumulatorContext;
    TxCoordinator::Context m_generatedContext;
    void observeTxCaptureState(QAudio::State state);
    // Overload for callers that must sample the unread depth before draining it.
    void observeTxCaptureState(QAudio::State state, qint64 bufferedBytes);
    void recordTxCaptureLocalTxAttempt();
    void noteTxCaptureBacklogDiscard(qint64 discardedBytes);
    void logTxCaptureHealthEvent(TxCaptureHealthTracker::Event event);
    void logTxCaptureHealthSummary(const QString& reason, bool anomaly);


    // RX
    QAudioSink*   m_audioSink{nullptr};
    QPointer<QIODevice> m_audioDevice;   // sink-owned device, may vanish on hot-unplug
    // A negotiated fallback still satisfies one producer-domain attempt. Keep
    // this separate from m_rxOutputRate so a 48 -> 24 fallback cannot reopen on
    // every packet or same-rate epoch. Zero means no managed speaker is open.
    int m_rxSinkProducerRate{0};
    quint64 m_rxSinkGeneration{0};
    struct RxSinkRateRequest {
        int producerRate{DEFAULT_SAMPLE_RATE};
        quint64 sinkGeneration{0};
        std::optional<PcmEpochLease> lease;
    };
    std::optional<RxSinkRateRequest> m_pendingRxSinkRate;
    bool m_rxSinkRateChangeQueued{false};
    // The existing friend fixture injects just the external device-open
    // boundary. An empty callback uses the real QAudioSink opener below.
    std::function<bool(int)> m_rxSinkOpener;
    // Channels of the open RX device: 1 on a mono-only output such as a
    // Bluetooth hands-free link, else 2. The mix stays stereo; only the final
    // write and the device byte budget use this (#7616). Atomic: the bridge's
    // endpoint snapshot reads it.
    std::atomic<int> m_rxDeviceChannels{2};
    std::atomic<bool> m_rxOutputOpen{false};
    void setRxOutputOpen(bool open);
    bool m_rxSinkReopening{false};
    // RX was asked for and not deliberately stopped, so a device change
    // retries an open that failed (#7616).
    bool m_rxStreamWanted{false};
    bool openRxSink(int producerRate);
    bool openRxSinkDevice(int producerRate);
    void closeRxSink();
    void requestRxSinkRate();
    void applyPendingRxSinkRate();

    // Dedicated low-latency sink for the local CW sidetone — kept separate
    // from the RX sink so the RX path keeps its 100 ms jitter cushion.
    // Backend chosen at start time: PortAudio when HAVE_PORTAUDIO and not
    // disabled by AppSettings["CwSidetoneBackend"]=="QAudioSink"; QAudioSink
    // (push mode, 2 ms timer, 50 ms buffer) otherwise.  See CwSidetoneSinkBackend.h.
    std::unique_ptr<class CwSidetoneSinkBackend> m_sidetoneSink;
    std::unique_ptr<QuindarLocalSink>            m_quindarLocalSink;

    // TX
    TxAudioSession m_txAudioSession;
    // Audio thread only. The GUI observes the same routes on RadioModel.
    bool hasAnyTxStream() const
    {
        return m_txStreamId != 0 || (m_txAudioSession.output && m_txAudioSession.microphone.current());
    }
    TxPacingStats m_retiredPacing;
    QAudioSource* m_audioSource{nullptr};
    QPointer<QIODevice> m_micDevice;
#ifdef Q_OS_MACOS
    QTimer*       m_txPollTimer{nullptr};
    QBuffer*      m_micBuffer{nullptr};
#endif
    QHostAddress  m_txAddress;
    quint16       m_txPort{0};
    std::atomic<quint32> m_txStreamId{0};  // confirmed DAX TX route
    DaxTxAudioPermit m_daxTxAudioPermit{DaxTxAudioPermit::blocked()};
    // Host-modulating backend (HL2): no Flex stream id will ever be assigned,
    // so the TX gate keys off this instead. setHostModulation() is the single
    // write path.
    bool          m_hostModulation{false};
    std::atomic<bool> m_radeMode{false}; // RADE digital voice mode active (atomic: cross-thread)
    std::atomic<quint64> m_daxTxModeWrites{0};
    std::atomic<bool>  m_daxTxMode{false};    // DAX TX mode: VirtualAudioBridge handles TX
    QElapsedTimer      m_txSourceStartTime;
    std::atomic<bool>  m_txInputDeviceMissing{false};
    quint64            m_txLifecycleGeneration{0};
    QElapsedTimer      m_txCaptureHealthClock;
    TxCaptureHealthTracker m_txCaptureHealth;
    // WASAPI silent-open watchdog (#2929): some endpoints accept an open they
    // cannot honour — Qt returns a non-null QIODevice that then delivers no
    // bytes. The watchdog reopens along AudioFormatNegotiator::silentOpenLadder()
    // if nothing arrives within ~1.5 s.
    //
    // The ladder walks channel count AND sample format. One bool could express
    // "mono retry used up" while mono was the only recovery; it cannot express a
    // position in a multi-rung ladder, which is why a Float-first capture could
    // strand an Int16-capable mic (review of PR #5017).
    bool               m_txReceivedAnyBytes{false};
    // Set by the watchdog, consumed by the next startTxStream(): distinguishes a
    // recovery reopen (advance the ladder) from a fresh start (reset to stage 0).
    bool               m_txSilentOpenRetryArmed{false};
    // Position in AudioFormatNegotiator::txOpenLadder(m_txSilentOpenInitialChannels),
    // the ONE ordered rate x format x channels sequence. 0 == the initial,
    // non-recovery open. Advanced by BOTH failure shapes — a null open moves
    // it inline, a non-null/no-data open moves it from the watchdog — so the
    // two can no longer disagree about which rung is open (round-3 review of
    // PR #5017). Forward-only, which is what makes a tuple already observed
    // silent unreachable rather than merely unlikely.
    int                m_txOpenStage{0};
    // Channel count of the stage-0 open, so the ladder stays stable across
    // reopens even though fmt.channelCount() changes underneath it.
    int                m_txSilentOpenInitialChannels{2};
#ifdef Q_OS_MACOS
    std::atomic<bool>  m_allowBluetoothTelephonyOutput{false};
#endif
    std::atomic<bool>  m_daxTxUseRadioRoute{false}; // false = low-latency route (dax=0)
    DaxTxFeedCounters  m_daxTxFeed;
    void noteDaxTxFeedDrop(DaxTxFeedDrop drop, const TxMicChannelNormalizer::Diagnostics* input = nullptr,
                           quint64 sequence = nextTxAudioSequence());
    mutable QMutex     m_tciTxAudioCountersMutex;
    std::shared_ptr<const TciTxAudioCounters> m_tciTxAudioCounters;
    std::atomic<bool>  m_transmitting{false}; // true when radio is in TX AND we own TX
    std::atomic<bool>  m_txMicHeld{false};
    std::atomic<bool>  m_keyedByVox{false};
    quint32 m_voiceTxEdgeSeen{0};  // audio thread: m_micCaptureTxEdge at the last voice block
    std::atomic<bool>  m_radioTransmitting{false}; // true when radio is in TX (any owner)
    // Client-side PC mic metering (accumulated over ~50ms window)
    float         m_pcMicPeak{0.0f};
    double        m_pcMicSumSq{0.0};
    int           m_pcMicSampleCount{0};
    static constexpr int kMicMeterWindowSamples = 24000 / 20;  // ~50ms at 24kHz

    // Canonical mono capture peak, over a ~50 ms window at the device rate (audio thread)
    void accumulateMicCapturePeak(const QByteArray& canonical, bool float32,
                                  const TxMicChannelNormalizer::Diagnostics& diagnostics);
    void publishMicCaptureDevice(const QAudioDevice& dev);
    float         m_micCapturePeak{0.0f};
    double        m_micCaptureMs{0.0};
    std::atomic<quint32> m_micCaptureTxEdge{0};
    quint32       m_micCaptureTxEdgeSeen{0};
    mutable QMutex   m_micCaptureDeviceMutex;
    MicCaptureDevice m_micCaptureDevice;
    static constexpr double kMicCaptureWindowMs = 50.0;

    QElapsedTimer m_lastRxScopeEmit;
    QElapsedTimer m_lastTxScopeEmit;
    QElapsedTimer m_lastTxPostChainScopeEmit;
    QElapsedTimer m_lastRxPostChainScopeEmit;
    QByteArray    m_scopeRxScratch;
    QByteArray    m_scopeTxScratch;
    QByteArray    m_scopeTxPostChainScratch;
    QByteArray    m_scopeRxPostChainScratch;
    QByteArray    m_tncRxTapScratch;

    QAudioDevice m_outputDevice;
    QAudioDevice m_inputDevice;
    std::atomic<float> m_rxVolume{1.0f};
    std::atomic<bool>  m_rxBoost{false};  // 50% software gain boost (#1445)
    std::atomic<float> m_rxOutputTrimDb{0.0f};  // ±12 dB linear trim, post-boost
    std::atomic<int>   m_rxPan{50};       // 0=left, 50=centre, 100=right (#1460)
    std::atomic<int>   m_rxBufferCapMs{100}; // RX buffer cap in ms (#1505; default lowered 200->100 for #3193)
    std::atomic<bool>  m_muted{false};
    // RX sink device rate (negotiated via AudioFormatNegotiator). Audio is
    // resampled from the 24k canonical rate up to this when they differ (#3306).
    // Atomic: written from startRxStream() (GUI thread) and read from the RX
    // drain timer lambda plus several status/scope read paths — matches the
    // surrounding std::atomic<int> neighbours (m_rxPan, m_rxBufferCapMs).
    std::atomic<int> m_rxOutputRate{DEFAULT_SAMPLE_RATE};
    std::unique_ptr<Resampler> m_rxResampler;       // 24k→device rate, L channel (lazy init)
    std::unique_ptr<Resampler> m_rxResamplerR;      // 24k→device rate, R channel — kept in sync with m_rxResampler
    std::unique_ptr<Resampler> m_decodedRxResampler;   // decoded-overlay 24k→device rate, left
    std::unique_ptr<Resampler> m_decodedRxResamplerR;  // ... right (C-QUAM stereo)
    std::unique_ptr<CwSidetoneGenerator> m_cwSidetone;  // local CW sidetone, mixed into RX drain
    // Second, recorder-only CW sidetone generator at the 24 kHz recorder rate.
    // Keyed in lockstep with m_cwSidetone via setCwKeyDown(); the CW record pump
    // (onCwRecordPump) renders it to the QSO recorder while the radio is keyed
    // for CW, so a Client-Side recording carries the operator's sent CW/CWX
    // (#2539). Always enabled at a fixed level so it records even when the
    // audible sidetone is off/low (operator monitoring CW via the radio).
    std::unique_ptr<CwSidetoneGenerator> m_cwRecordSidetone;
    std::vector<float> m_cwRecordSidetoneScratch;       // int16<->float render scratch
    // CW record pump state (#2539). The pump free-runs on the audio thread;
    // m_cwKeyedThisOver latches when our keyer fires in a CW mode (set in
    // setCwKeyDown, aged out by the pump via cwLatchShouldAge — NOT reset on
    // the radio TX→RX edge, which break-in drops in every inter-element gap,
    // #4281) so the pump excludes voice/DAX/tune overs that never key the
    // sidetone. m_cwPumpElapsed drives wall-clock-accurate frame counts so
    // morse timing in the recording matches real time.
    QTimer*            m_cwRecordPump{nullptr};
    QElapsedTimer      m_cwPumpElapsed;
    bool               m_cwPumpActive{false};            // audio-thread only
    std::atomic<bool>  m_cwKeyedThisOver{false};
    // Our keyer fired AND the radio actually keyed at some point in this over.
    // The pump is free-running (startCwRecordPump is invoked once and never
    // stopped), and ownership deliberately ignores the interlock so break-in
    // gaps do not end the over — which together meant a key-down that never
    // transmitted (TX-inhibited radio, disconnected, CWX local sidetone
    // feedback) took the recorder's TX slot and could auto-start a recording.
    // Latching the interlock rather than sampling it keeps gaps covered while
    // requiring that a transmission happened at all (#4281).
    std::atomic<bool>  m_cwOverHadTx{false};
    // steady_clock ns of our last CW key EDGE — down or up. Written by every
    // keyer path, read by the pump to age the latch out. 0 = never keyed.
    // Both edges are stamped deliberately: stamping only key-down measured the
    // element's own duration as part of the gap, so the over ran long by up to
    // 3 units. See cwOverHangMs() and onCwRecordPump (#4281).
    std::atomic<int64_t> m_cwLastKeyEdgeNs{0};
    // The inputs cwOverTxActive() composes so the over machinery tracks OUR
    // transmission, not the whole radio's (#4281): the interlock's
    // tx_client_handle attribution (radios that report no handle parse as
    // ours — RadioModel's permissive default, so the composite degrades to
    // any-owner rather than dropping our own over), the TX slice's CW-mode
    // mirror, and the tune-carrier mirror.
    std::atomic<bool>  m_radioTxOwnedByUs{true};
    std::atomic<bool>  m_txModeIsCw{false};
    std::atomic<bool>  m_tuneActive{false};
    // Local keyer speed, mirrored from TransmitModel::cwSpeed so the pump can
    // size the over-hang in dit units rather than wall-clock milliseconds.
    std::atomic<int>   m_cwWpm{20};
    // How long after the last key edge the CW over is finished. Must outlast the
    // 7-unit inter-word gap and no more: while it runs the recorder holds RX audio off
    // (QsoRecorder::feedRxAudio), and QSK replies come within 200-400 ms. 8 units =
    // word gap + one unit of jitter margin (480 ms at 20 WPM, 320 ms at 30 WPM).
    // Farnsworth word gaps exceed this and may split an over at a word boundary.
    // Arithmetic in CwRecordGate.h, pinned by its test.
    int64_t cwOverHangMs() const {
        return AetherSDR::cwOverHangMs(
            m_cwWpm.load(std::memory_order_relaxed),
            m_cwOverWpm.load(std::memory_order_relaxed));
    }
    // Slowest speed announced for the CURRENT over, 0 = none (a paddle over).
    // Min-tracked by noteCwOverSpeed as CWX segments announce at send time;
    // cleared by the pump when the over's latch ages out and on the CW-mode
    // exit edge, so the next paddle over is back on the mirror alone (#4281).
    std::atomic<int>   m_cwOverWpm{0};
    std::atomic<bool>  m_qsoRecordingActive{false};   // a recording file is open
    // Atomic gate for the TX-side CW decode tap (#2417).  Flipped from
    // MainWindow on MOX / CwDecodeTxEnabled changes; checked on the
    // sidetone audio thread so the mirror lambda can return cheaply
    // when TX-decode is off.
    std::atomic<bool> m_cwDecodeTxTapEnabled{false};
    std::atomic<bool> m_tncRxTapEnabled{false};
    bool  m_radeTxNeedsResample{false};  // RADE: input rate != 24 kHz
    bool  m_txInputMono{false};          // TX: legacy convenience mirror of m_txInputChannels == 1
    int   m_txInputChannels{2};          // TX: actual negotiated input channel count
    int   m_txInputRate{24000};          // TX: actual input sample rate
    // TX: actual negotiated input sample format. Float32 now leads the mic
    // ladder on Windows and Linux, so the 48 kHz float voice strip is fed
    // without an Int16 round trip; Int16 remains the next rung there, and stays
    // the macOS default — the macOS preferred-RATE rung leads with the per-OS
    // format order rather than the device's preferred format, so CoreAudio
    // reporting Float does not silently reorder it (AudioFormatNegotiator.cpp).
    // A Float32-only virtual driver still lands on Float via the preferredFormat
    // catch-all rung (#1090). The support snapshot must report what was
    // negotiated rather than assume either case.
    QAudioFormat::SampleFormat m_txInputFormat{QAudioFormat::Int16};
    TxMicChannelNormalizer::ChannelMode m_txMicChannelMode{
        TxMicChannelNormalizer::ChannelMode::Auto};
    TxMicChannelNormalizer::AutoState m_txMicChannelState;
    TxMicChannelNormalizer::ChannelMode m_daxRadioTxChannelMode{
        TxMicChannelNormalizer::ChannelMode::Auto};
    TxMicChannelNormalizer::AutoState m_daxRadioTxChannelState;
    QElapsedTimer m_lastTxMicChannelLog;
    QElapsedTimer m_lastDaxRadioChannelLog;
    std::unique_ptr<Resampler> m_txResampler;  // RADE e.g. 48k -> 24k (lazy init)

    friend class RadeMicTestAccess;
    friend class AudioEngineRatesTestAccess;
    friend class FlexTxAudioTestAccess;
    friend class AudioEngineTxInputMissingTestAccess;  // #7078
    friend class AudioEngineMicCapturePeakTestAccess;
    void captureLineOutAudio(const QByteArray& pcm, int sampleRate);
    void resetLineOutCapture();
    PcmProducer m_lineOutProducer;
    PcmProducer m_recordingProducer;
    std::atomic<bool> m_rxProcessingRunning{false};
    std::atomic<bool> m_recordingFeedHeld{false};
    bool m_lineOutCaptureEnabled{false};
    bool m_lineOutProducerStarted{false};
    int m_lineOutDeviceRate{0};
    bool m_lineOutCaptureTransmitting{false};
    std::unique_ptr<Resampler> m_lineOutLeftResampler;
    std::unique_ptr<Resampler> m_lineOutRightResampler;
    void drainRxAudio(qsizetype freeBytes);
    void drainRxAudio(qsizetype freeBytes, qsizetype playbackQueuedBytes);
    bool retireInvalidPcmSources();
    void queueLegacyKiwiAudioData(const QByteArray& pcm24kStereoFloat);
    void queueKiwiAudioData(const QString& sourceId, const QByteArray& pcm24kStereoFloat);
    bool mainPcmSourceOwnsDisplay() const;
    // rebuildDsp=false keeps the optional NR chain: it is built for the
    // producer domain, so a device-rate change must not pay to recreate it.
    int mainRxBufferCapMs() const;
    int receiveJitterPrefillMs() const;
    void updateSpeakerBudget();
    void clearMainPcmQueues();
    void resetMainPcmState(int producerRate);
    void resetMainPcmDspHistory();
    bool m_mainPcmResetPending{};
    void flushRxDevice();
    void setRxDeviceRate(int rate);
    bool prepareMainPcmDsp();
    std::optional<PcmFrame> m_mainPcmFrame;
    std::optional<PcmFrame> m_legacyKiwiPcmFrame;
    std::atomic<int> m_rxProducerRate{DEFAULT_SAMPLE_RATE};
    std::unique_ptr<RxClientEffects> m_legacyKiwiClientEffects;

    // DSP lifecycle mutex: held during feedAudioData() DSP section AND
    // during enable/disable to prevent use-after-free (#502)
    mutable std::recursive_mutex m_dspMutex;
    quint64 m_dspConfigurationGeneration{0};

    // Client-side NR2 (spectral)
    std::unique_ptr<SpectralNR> m_nr2;
    std::unique_ptr<SpectralNR> m_kiwiSdrNr2;
    std::atomic<bool> m_nr2Enabled{false};
    // Set true while the connected MAIN source is the demo (SimBackend), whose
    // 128-sample frames need the original 256/2 NR2 geometry (see createNr2Filter).
    // This is scoped to the main filter only — real radios and Kiwi keep the
    // 1024/4 geometry.
    std::atomic<bool> m_mainSourceLegacyNr2{false};
    // Client-side NR4 (libspecbleach)
#ifdef HAVE_SPECBLEACH
    std::unique_ptr<SpecbleachFilter> m_nr4;
    std::unique_ptr<SpecbleachFilter> m_kiwiSdrNr4;
#endif
    std::atomic<bool> m_nr4Enabled{false};

    // Client-side MNR (macOS MMSE-Wiener)
#ifdef __APPLE__
    std::unique_ptr<MacNRFilter> m_mnr;
    std::unique_ptr<MacNRFilter> m_kiwiSdrMnr;
#endif
    std::atomic<bool>  m_mnrEnabled{false};
    std::atomic<float> m_mnrStrength{1.0f};

    // Client-side RN2 (RNNoise)
    std::unique_ptr<RNNoiseFilter> m_rn2;
    std::unique_ptr<RNNoiseFilter> m_kiwiSdrRn2;
    std::atomic<bool> m_rn2Enabled{false};

    // Client-side RN2 — TX path (mic pre-amp).  Constructed under
    // m_dspMutex on the first enable and kept for the engine's lifetime,
    // because a block may still hold the pointer after a disable.  (#2813)
    std::unique_ptr<RNNoiseFilter> m_rn2Tx;

    // Client-side DFNR (DeepFilterNet3)
#ifdef HAVE_DFNR
    std::unique_ptr<DeepFilterFilter> m_dfnr;
    std::unique_ptr<DeepFilterFilter> m_kiwiSdrDfnr;
#endif
    std::atomic<bool> m_dfnrEnabled{false};

    // Client-side NNR (WDSP 2.2.0). No build guard: the models ship in-tree.
    std::unique_ptr<NnrFilter> m_nnr;
    std::unique_ptr<NnrFilter> m_kiwiSdrNnr;
    std::atomic<bool> m_nnrEnabled{false};
    std::atomic<int>  m_nnrStrength{Nnr::kMaskFloorDefaultStrength};
    std::atomic<int>  m_nnrAppliedSlot{0};
    std::atomic<bool> m_rxModeIsCw{false};
    // Last published NR gain, so nrGain()/nrGainActive() can answer between
    // blocks. Written on the audio path, read from the GUI thread.
    std::atomic<float> m_nrGain{1.0f};
    std::atomic<bool>  m_nrGainActive{false};
    NrTap              m_nrTap;
    AetherAgcStage     m_aetherAgc;  // under m_dspMutex
    StereoLevelMatch   m_levelMatch;  // the same
    std::atomic<int>   m_rxPictureWatchers{0};
    // Last values actually emitted, so a block that reports the same reading
    // costs nothing. Audio thread only.
    float              m_lastPublishedNrGain{-1.0f};
    bool               m_lastPublishedNrActive{false};
    bool               m_nrGainEverPublished{false};

    // Optional NVIDIA AFX GPU denoiser (runtime-loaded; flag always present so
    // mutual-exclusion in the other NR setters compiles regardless of the build).
#ifdef HAVE_NVIDIA_AFX
    std::unique_ptr<NvidiaAfxFilter> m_nvAfx;
    std::unique_ptr<NvidiaAfxFilter> m_kiwiSdrNvAfx;
#endif
    std::atomic<bool> m_nvAfxEnabled{false};

    // Client-side parametric EQ, independent instances for RX and TX.
    std::unique_ptr<ClientEq> m_clientEqRx;
    std::unique_ptr<ClientEq> m_clientEqTx;
    // Client-side TX compressor (Pro-XL-style).
    std::unique_ptr<ClientComp> m_clientCompTx;
    std::unique_ptr<ClientComp> m_clientCompRx;
    // Client-side TX downward expander / noise gate.
    std::unique_ptr<ClientGate> m_clientGateRx;
    // Client-side TX de-esser.
    // Client-side TX tube saturator.
    std::unique_ptr<ClientTube> m_clientTubeTx;
    std::unique_ptr<ClientTube> m_clientTubeRx;
    // Client-side TX PUDU exciter.
    std::unique_ptr<ClientPudu> m_clientPuduTx;
    std::unique_ptr<ClientPudu> m_clientPuduRx;
    // Client-side TX reverb.
    std::unique_ptr<ClientReverb> m_clientReverbTx;
    std::unique_ptr<ClientClarity> m_clientClarityTx;
    ClarityData m_clientClarityData{ClarityData::Missing};
    std::unique_ptr<ClientCfc> m_clientCfcTx;
    std::unique_ptr<ClientMultiband> m_clientMultibandTx;
    // Solo stays off the air (ClientMultiband::setOnAir).
    void refreshMultibandOnAir();
    std::unique_ptr<ClientFinalLimiter> m_clientFinalLimiterTx;
    std::unique_ptr<ClientTxTestTone>   m_clientTxTestTone;
    std::unique_ptr<WsprBeacon>         m_wsprBeacon;
    std::unique_ptr<ClientQuindarTone>  m_clientQuindarTone;
    std::unique_ptr<TxVoiceProcessor>   m_txVoiceProcessor;
    // Audio-thread-loaded pointer for the post-final-limiter monitor
    // (final-output recording).  Same lock-free atomic pointer pattern
    // as m_txPostDspMonitor.
    std::atomic<ClientPuduMonitor*> m_txFinalMonitor{nullptr};
    // Post-DSP TX monitor — owned by MainWindow; we just hold a
    // pointer the audio thread can load lock-free per block.
    std::atomic<ClientPuduMonitor*> m_txPostDspMonitor{nullptr};
    // Master-bypass snapshot — the stages that were enabled at the
    // moment setTxBypassed(true) was called.  Used solely to restore
    // exactly that set when bypass is released; m_txBypassActive is
    // the source of truth for "currently bypassed" (see issue #2892:
    // clicking BYPASS when all stages are already disabled yields an
    // empty snapshot, so the snapshot alone cannot represent state).
    QVector<TxChainStage> m_txBypassSnapshot;
    // RN2 TX is functionally a chain member but lives outside the
    // user-orderable TxChainStage enum (it runs ahead of the chain in
    // onTxAudioReady — see #2813), so BYPASS has to snapshot/restore it
    // alongside the stages or RN2 keeps processing while every visible
    // stage is bypassed (#3054).
    bool m_txBypassSnapshotRn2{false};
    // AetherVoice runs after the chain, outside TxChainStage, so BYPASS
    // snapshots it beside RN2.
    bool m_txBypassSnapshotClarity{false};
    bool m_txBypassActive{false};
    // RX chain — same packing convention.  RxChainStage::None terminates
    // the list.  Phase 0 dispatcher iterates this but every stage is a
    // no-op until its DSP class lands in a later phase.
    std::atomic<uint64_t> m_rxChainPacked{0};
    // RX bypass snapshot — sibling of m_txBypassSnapshot.  Used solely
    // to restore the stages that were enabled when bypass engaged;
    // m_rxBypassActive is the source of truth for "currently bypassed".
    QVector<RxChainStage> m_rxBypassSnapshot;
    // RX RN2 lives in the NR cluster, not the RxChainStage enum, but
    // BYPASS must still suppress it so the post-bypass RX path is truly
    // transparent (#3054).  Same parallel-bool pattern as TX above.
    // Which NR methods RX BYPASS switched off, to put back on release.
    enum class RxBypassNr : unsigned {
        Nr2 = 1, Nr4 = 2, Mnr = 4, Dfnr = 8, Rn2 = 16, NvAfx = 32, Nnr = 64
    };
    unsigned m_rxBypassSnapshotNr{0};
    bool m_rxBypassActive{false};
    // Scratch buffer for in-place EQ on the RX path (avoids per-call alloc).
    // One scratch buffer per RX stage, reused block after block. Grouped
    // because runRxChain() takes them together — the stages run in the
    // operator's order, so no one buffer belongs to a fixed position.
    RxChainScratch m_rxChainScratch;
    // Post-EQ analyzer tap. One ring per path, mono (L+R averaged).
    // Audio thread writes via tapClientEqRxStereo() / tapClientEqTxFloat32();
    // UI thread snapshots via the public
    // copyRecent*() accessors. Mutex is held for microseconds only.
    mutable std::mutex m_clientEqTapMutex;
    float              m_clientEqTapRx[kClientEqTapSize]{};
    float              m_clientEqTapTx[kClientEqTapSize]{};
    int                m_clientEqTapRxWrite{0};
    std::atomic<double> m_clientEqTapRxRate{24000.0};
    int                m_clientEqTapTxWrite{0};
    void tapClientEqRxStereo(const float* stereoInterleaved, int frames);
    void tapClientEqTxFloat32(const float* f32, int samples, int channels);

    // Pre-allocated NR2 output buffers (avoid per-call heap allocation)
    QByteArray m_nr2Output;
    QByteArray m_kiwiSdrNr2Output;

    // Zombie sink watchdog: tracks consecutive RX timer ticks where we have
    // data to write but bytesFree() == 0, indicating a stale WASAPI handle.
    // After ~2 seconds (200 ticks × 10ms), force a restart. (#1361)
    int m_rxZombieTickCount{0};
    static constexpr int kZombieTickThreshold = 200;  // 200 × 10ms = 2s

    // Audio liveness watchdog: detects when audio data stops arriving while
    // the RX stream is still active (e.g. CoreAudio silently discarding
    // data after extended idle, or radio stops sending VITA-49 packets).
    // Restarts the RX stream after ~15 seconds of silence. (#1411)
    QElapsedTimer m_lastAudioFeedTime;
    static constexpr qint64 kAudioLivenessTimeoutMs = 15000;

    // External TX-audio gate: started by a feedTciTxAudio() or feedDaxTxAudio()
    // frame that passes the stream permit and that its over admits (a bridge
    // block dropped as tci_active never gets that far), so onTxAudioReady()
    // can step the local mic capture aside while TCI or DAX audio is feeding.
    // Otherwise both paths submit transmit audio concurrently and the higher-rate
    // mic stream drowns out the TCI tone
    // — most visible on macOS, where the default CoreAudio input is a real
    // webcam mic that produces continuous ambient packets.
    std::atomic<qint64> m_voiceActiveUntil{0};
    QElapsedTimer m_tciAudioTimer;
    static constexpr qint64 kTciAudioActiveWindowMs = 200;
    // Started only by TCI frames (feedTciTxAudio), unlike m_tciAudioTimer,
    // which the DAX bridge starts too. Same window: TCI frames arrive in
    // clumps up to ~55 ms apart, so 200 ms does not reopen the stream to the
    // bridge between clumps of one over. (#7827)
    QElapsedTimer m_tciTxSourceTimer;
    QTimer* m_generatedPumpTimer{nullptr};
    QElapsedTimer m_generatedPumpClock;
    qint64 m_generatedPumpedFrames{0};
    QByteArray m_generatedFloatScratch;
    // The source the pump is feeding; null when idle.
    GeneratedTxSource* m_generatedSource{nullptr};
    // DAX TX mode borrowed for the duration of a generated frame so the mic path
    // cannot produce a second packet stream against the same transport sequence.
    // m_generatedSavedDaxTxMode makes start/stop idempotent — stopGeneratedPump()
    // has several early-return callers.
    bool m_generatedPreviousDaxTxMode{false};
    bool m_generatedSavedDaxTxMode{false};

    // Stale session watchdog: detects when audio data is being written but
    // processedUSecs() hasn't advanced, indicating the WASAPI session is
    // silently discarding audio (e.g. after Teams/Zoom reconfigures the
    // audio endpoint). Restarts after ~3 seconds of stale output. (#1569)
    qint64 m_lastProcessedUSecs{0};
    int    m_rxStaleTickCount{0};
    static constexpr int kStaleTickThreshold = 300;  // 300 × 10ms = 3s

    // RX audio buffer handling
    QTimer*       m_rxTimer{nullptr};
    QElapsedTimer m_lineOutDrainClock;
    QByteArray    m_rxBuffer;  // normal Flex RX source audio at 24 kHz, pre-DSP
    std::deque<QByteArray> m_rxPackets;  // whole Flex packets for NR2 packet-mode
    QByteArray    m_kiwiSdrRxBuffer;  // decoded Kiwi source audio at 24 kHz, pre-DSP
    std::deque<QByteArray> m_kiwiSdrRxPackets;  // whole Kiwi packets for NR2 packet-mode
    QByteArray    m_rxOutputBuffer;  // post-DSP speaker audio at output device rate
    QByteArray    m_kiwiSdrOutputBuffer;  // post-DSP Kiwi speaker audio at output device rate
    QByteArray    m_decodedRxBuffer;  // decoded overlay audio at output device rate
    std::atomic<bool> m_kiwiSdrAudioEnabled{false};
    bool m_legacyKiwiDspInitializationPending{false};
    QFutureSynchronizer<void> m_dspInitializationTasks;
    std::mutex m_dspInitializationTasksMutex;
    bool m_dspInitializationStopping{false};
    std::atomic<bool> m_kiwiSdrAudioTransmitMuted{false};
    // Audio-thread-only. TX mix gate for the delayed-Flex presentation path
    // (mirrors ExternalRxAudioSourceState::txGateGain): with a Receive Sync
    // delay applied, the presentation buffer holds pre-key-down RX audio
    // that must ramp out of the mix at key-down instead of playing through
    // the start of the transmission.
    float             m_flexTxGateGain{1.0f};
    std::atomic<int>  m_flexReceivePresentationDelayMs{0};
    std::atomic<int>  m_kiwiReceivePresentationDelayMs{0};
    QString           m_externalKiwiReceivePresentationDelaySourceId;
    int               m_externalKiwiReceivePresentationDelayMs{0};
    std::atomic<bool> m_rxPresentationPrebuffering{false};
    std::atomic<int> m_rxJitterPrefillMs{0};
    std::atomic<int> m_rxJitterCapMs{0};
    std::atomic<bool> m_rxJitterPrebuffering{false};
    std::atomic<bool> m_kiwiSdrPrebuffering{false};
    std::vector<std::unique_ptr<ExternalRxAudioSourceState>> m_externalKiwiSources;
    std::atomic<qsizetype> m_rxBufferBytes{0};
    std::atomic<qsizetype> m_rxBufferPeakBytes{0};
    std::atomic<double>    m_rxBufferMs{0.0};
    std::atomic<double>    m_rxBufferPeakMs{0.0};
    // An empty speaker counts once, after playback and before the next write.
    std::atomic<bool>      m_rxUnderrunArmed{false};
    std::atomic<quint64>   m_rxBufferUnderrunCount{0};
    std::atomic<int>       m_rxBufferSampleRate{DEFAULT_SAMPLE_RATE};
    std::atomic<int>       m_rxPlaybackQueuedMs{0};
    // Cached on the audio thread; diagnostics may read from GUI/automation.
    std::atomic<int>       m_receivePresentationPlaybackQueuedMs{0};
    std::atomic<int>       m_receivePresentationFlexRawBufferMs{0};
    std::atomic<int>       m_receivePresentationFlexOutputBufferMs{0};
    std::atomic<int>       m_receivePresentationKiwiSdrRawBufferMs{0};
    std::atomic<int>       m_receivePresentationKiwiSdrOutputBufferMs{0};
    std::atomic<int>       m_receivePresentationExternalKiwiRawBufferMs{0};
    std::atomic<int>       m_receivePresentationExternalKiwiOutputBufferMs{0};
    std::atomic<quint64>   m_receivePresentationOutputSignalEmitCount{0};
    std::atomic<quint64>   m_receivePresentationOutputSignalSuppressedCount{0};
    mutable std::mutex     m_automationAudioCaptureMutex;
    std::atomic<bool>      m_automationAudioCaptureActive{false};
    bool                   m_automationCaptureRaw{false};
    bool                   m_automationCapturePost{false};
    bool                   m_automationCaptureOutput{false};
    bool                   m_automationCaptureFinal{false};
    qint64                 m_automationCaptureStartNs{0};
    qint64                 m_automationCaptureEndNs{0};
    qsizetype              m_automationCaptureBytes{0};
    qsizetype              m_automationCaptureMaxBytes{0};
    QVector<AutomationAudioCaptureChunk> m_automationCaptureChunks;
    static constexpr int   kKiwiSdrJitterTargetMs = 360;
    static constexpr int   kKiwiSdrBufferCapMs = 1000;
    static constexpr int   kKiwiSdrTxGateRampMs = 8;
    void resetRxChainStateForSourceSwitch();
    std::unique_ptr<Resampler> m_kiwiSdrRxResampler;
    std::unique_ptr<Resampler> m_kiwiSdrRxResamplerR;

private:
    // Per-consumer replay cursors for the two typed PCM ingress slots. Data,
    // not slots — kept out of the `private slots:` block above deliberately.
    std::shared_ptr<SpeakerFrameQueue> m_speakerQueue;
    PcmFrameGate m_pcmIngress;
    PcmFrameGate m_kiwiPcmIngress;
};

} // namespace AetherSDR
