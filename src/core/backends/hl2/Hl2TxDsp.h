#pragma once

#include "core/backends/hl2/Hl2TxAlc.h"
#include "core/backends/hl2/Hl2TxVoiceOwners.h"
#include "core/dsp/WdspChannel.h"
#include "core/backends/hl2/Hl2TxLevelPolicy.h"
#include "core/TxCoordinator.h"

#include <QElapsedTimer>
#include <QObject>

#include <complex>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <array>
#include <cstdint>
#include <utility>
#include <vector>
#include "core/backends/TxAudioSource.h"
#include "core/TxStripFacts.h"

class QTimer;

namespace AetherSDR::hl2 {

// Transmit chain for the Hermes-Lite 2: processed TX audio in (AudioEngine
// has already applied tone, compressor, EQ), baseband IQ out for EP2. 24 kHz
// in, fixed 48 kHz out; WDSP's three-rate channel interpolates. SSB and digital
// in both builds; AM, DSB and FM in the TXA build only (the phasing modulator
// is SSB-only, and Hl2Backend declares those modes receive-only there).
//
// The modulator is chosen only at build time by AETHER_HL2_TX_TXA (no runtime
// switch): 1 (default) = WDSP TXA channel; 0 = in-tree phasing modulator, not
// built by any CI job (see CMakeLists.txt). The level chain (mic gain, ALC,
// clamp, meters) is shared by both.
//
// Handedness differs between them:
//   * Phasing emits the standard analytic signal and must be CONJUGATED for
//     the HPSDR wire, or every signal goes out on the wrong sideband.
//   * TXA must NOT be conjugated: fir_bandpass builds exp(-j*w_osc*pos), so it
//     already has the wire's handedness. The passband SIGN carries the
//     sideband, since TXASetupBPFilters treats TXA_LSB and TXA_USB identically.
// Config::filterLowHz/filterHighHz stay positive audio-domain magnitudes; the
// TXA build applies the sign in applyModeAndFilter(), from txaPassband(). Keep it
// there: Hl2Backend's table feeds the readback and stored eSSB pair, which want
// magnitudes.
// The TXA build depends on caller cadence; see processAudioBlock.
class Hl2TxDsp : public QObject {
    Q_OBJECT

public:
    explicit Hl2TxDsp(QObject* parent = nullptr);
    ~Hl2TxDsp() override;

    // Whether this build can run the TXA voice stages at all. The phasing
    // build (AETHER_HL2_TX_TXA=0) cannot: Hl2Backend then neither advertises
    // hl2.txprocessing, nor accepts a document, nor defines a stage meter.
    static constexpr bool kRunsTxVoiceStages = AETHER_HL2_TX_TXA != 0;

    struct Config {
        int inputSampleRateHz = 24000;    // AudioEngine TX audio rate
        int outputSampleRateHz = 48000;   // EP2, fixed
        // Input samples per WDSP block: 10.67 ms at 24 kHz. The start of every
        // over waits one block each for the fill, the TXA output pre-load and
        // bp0's partition delay, so the block is kept short (#6052);
        // kTxFilterTaps is independent of it.
        int dspBlockSize = 256;
        WdspChannel::Mode mode = WdspChannel::Mode::Usb;
        // SSB transmit passband. Narrower than the RX default on purpose:
        // splatter outside this is other people's problem, not ours.
        double filterLowHz = 300.0;
        double filterHighHz = 2700.0;
        // TXA's AM carrier level and FM peak deviation (Hl2TxLevelPolicy.h).
        // Inert outside AM/DSB and FM, and in the phasing build. No operator
        // control reaches either.
        double amCarrierLevel = kTxAmCarrierLevel;
        double fmDeviationHz = kTxFmDeviationHz;

        // ALC, reduction only: unity ceiling, never adds gain (as WDSP's
        // create_txa `alc`, max_gain=1.0; makeup gain is the separate leveler).
        // Speech at ~-32 dBFS is closed by the operator's mic gain
        // (Hl2TxLevelPolicy.h, +40 dB), not here. Fast attack, slow release, so
        // over-level input is limited rather than flat-topped by the clamp.
        bool alcEnabled = true;
        // 0.95 keeps the peak into TXA's own ALC (threshold 0.99742) below it in
        // every mode, so WDSP's ALC stays a safety net: TXA's AM/DSB/FM bandpass
        // (100..3000 Hz) lifts a voice peak x1.034, so 0.98 would make it act and
        // the ceiling is ~0.965. Nothing reaches the int16 clamp (max |I|,|Q| 0.953).
        double alcTargetPeak = 0.95;
        // No attack constant: each sample that needs the reduction has it
        // (Hl2TxAlc.h), so nothing overshoots into the hard clamp.
        double alcReleaseSec = 0.500;  // slow enough not to pump between words

        // The TXA voice stages the operator wants from the radio, with their
        // parameters (all off by default). What reaches the channel is the
        // owner policy's radio share of it, per block (Hl2TxVoiceOwners.h);
        // Hl2TxAlc stays in front.
        WdspChannel::TxVoiceStages txStages;
        // A radio stage released mid-over (closed voice gate, or the strip ran
        // the function before it heard the hold) keeps running and ramps to
        // neutral over this many DSP blocks (4 x 256 input samples at 24 kHz
        // = 42.7 ms), one parameter push per block; its run flag drops at the
        // next over. 0 = neutral in one push.
        int txStageReleaseRampBlocks = 4;
    };

    Q_INVOKABLE bool configure(const Config& config, std::string* error = nullptr);
    // Applied at once. Hl2Backend refuses both while keyed: in the TXA build a
    // mid-over bandpass swap splatters.
    Q_INVOKABLE void setMode(WdspChannel::Mode mode);
    Q_INVOKABLE void setFilter(double lowHz, double highHz);
    // Linear gain applied to the audio before modulation. 1.0 = unity.
    Q_INVOKABLE void setMicGain(double linear);
    [[nodiscard]] double micGain() const noexcept { return m_micGain; }

    // Last applied configuration; check isConfigured() before publishing it.
    // In the phasing build this struct is the modulator's whole state. In the
    // TXA build it is what the channel was asked for; the channel's own
    // readbacks are wdspChannelId() and modulatorFaultBlocks().
    [[nodiscard]] const Config& config() const noexcept { return m_config; }
    [[nodiscard]] bool isConfigured() const noexcept { return m_configured; }
    // Read-back validity belongs to the session, unlike reset() on normal unkey.
    // Called on the DSP's I/O thread; does not change the signal-processing state.
    void invalidateConfiguration() noexcept { m_configured = false; }
    // Gain the ALC is currently applying, in dB. 0 means unity.
    [[nodiscard]] double alcGainDb() const noexcept;

    // Which modulator this binary was built with, for the health snapshot.
    [[nodiscard]] static const char* modulatorName() noexcept;

    // Signed TXA passband for `mode` from the positive audio pair: [+lo, +hi]
    // for USB/DIGU/CWU and unlisted modes, [-hi, -lo] for LSB/DIGL/CWL, and
    // [-hi, +hi] for AM/SAM/DSB/FM. The symmetric band is an audio low-pass:
    // bp0 runs before xammod/xfmmod, which read only I, so a one-sided band
    // would halve the modulation. Pure; only the TXA build calls it.
    [[nodiscard]] static std::pair<double, double>
    txaPassband(WdspChannel::Mode mode, double lowHz, double highHz) noexcept;

    // TXA voice stages the operator wants from the radio (WdspChannel::
    // TxVoiceStages; `enabled` = wanted). Per function the radio runs a stage
    // only where TxProcessingPolicy.h gives it to the radio: not where the
    // AetherTX strip ran it on the block, only in a voice mode, and only for
    // audio that is voice (strip-processed microphone audio, or TCI/DAX). A
    // start or a parameter change waits for the next over; a stop can happen
    // mid-over (closed gate, or the strip took the function). Never a rebuild
    // (modulatorGeneration() does not move). False for an invalid set, or one
    // with a stage on in the phasing build, which has no channel; a refused
    // apply is logged and counted in txVoiceStageFailures(), not retried.
    bool setTxVoiceStages(const WdspChannel::TxVoiceStages& stages);
    // The radio's share of `requested` for an over that starts now with this
    // source and these strip facts. Pure. Without facts: TxStripFacts::assumedFor.
    [[nodiscard]] static WdspChannel::TxVoiceStages effectiveTxVoiceStages(
        const WdspChannel::TxVoiceStages& requested, WdspChannel::Mode mode,
        TxAudioSource source);
    [[nodiscard]] static WdspChannel::TxVoiceStages effectiveTxVoiceStages(
        const WdspChannel::TxVoiceStages& requested, WdspChannel::Mode mode,
        TxAudioSource source, const TxStripFacts& strip);
    // The owner decision of the last block (or setter), for status and tests.
    [[nodiscard]] const TxProcessingDecision& txVoiceDecision() const noexcept { return m_txVoiceDecision; }
    // Whether this transmission's stages are latched: from its first block to
    // reset(). A source change inside it re-asserts nothing.
    [[nodiscard]] bool txVoiceLatched() const noexcept { return m_overLatched; }
    // What the channel runs now, or null without a channel (phasing build,
    // before configure()).
    [[nodiscard]] const WdspChannel::TxVoiceStages* appliedTxVoiceStages() const noexcept;
    [[nodiscard]] unsigned long long txVoiceStageFailures() const noexcept { return m_txStageFailures; }
    // What the owner policy gives the radio now (released stages off), or
    // null without a channel. appliedTxVoiceStages() is what the channel runs:
    // it also has a released leveler or CFC at its ramped parameters and a
    // released compressor bypassed (Hl2TxVoiceOwners.h).
    [[nodiscard]] const WdspChannel::TxVoiceStages* radioOwnedTxVoiceStages() const noexcept;

    // What the radio's voice stages report for one block, from WDSP's TXA
    // meters. Empty for a stage the channel does not run (a bypassed
    // compressor included), and for a meter
    // still at its flushed value (WdspChannel::kTxMeterFlushedDb or below,
    // which a running CFC reads before its first frame). The phase rotator has
    // no meter: an all-pass filter changes no level. CESSB is read at the
    // compressor's meter.
    struct TxStageMeterReadings
    {
        std::optional<float> eqPeakDbfs;     // TXA_EQ_PK, the EQ's output peak
        std::optional<float> levelerGainDb;  // gain the leveler applies, + = boost
        std::optional<float> cfcGainDb;      // TXA_CFC_GAIN as WDSP reports it
        // Compression, positive dB, 0..25 (TX:COMPPEAK's convention): how far
        // the compressor's input peak, raised by its gain, goes over its clip
        // level (envelope 1.0, compress.c). TXA has no compressor gain meter;
        // the input is the last running stage's meter in front of it (CFC,
        // leveler, EQ, else the microphone meter). bp0 sits between that meter
        // and the compressor, so audio outside the passband counts too.
        std::optional<float> compressionDb;
    };
    using TxMeterReader = std::function<double(WdspChannel::TxMeter)>;
    [[nodiscard]] static TxStageMeterReadings txStageMeterReadings(
        const WdspChannel::TxVoiceStages& running, const TxMeterReader& read);
    // The leveler and CFC released mid-over, which the channel still runs while
    // they ramp to neutral or sit there (bit txIndex(f)); 0 between overs. A
    // released compressor is bypassed instead (txVoiceCompressorBypassed()).
    [[nodiscard]] bool txVoiceCompressorBypassed() const noexcept { return m_compressorBypassed; }
    [[nodiscard]] std::uint8_t txVoiceReleasingFunctions() const noexcept { return m_releaseMask; }
    // Functions the radio has held in this over, which the strip must skip
    // until the next one (radioHeldFunctionsChanged). 0 between overs.
    [[nodiscard]] std::uint8_t radioHeldFunctions() const noexcept { return m_radioHeld; }

    // The WDSP-allocated channel id, or -1 when this build has none.
    [[nodiscard]] int wdspChannelId() const noexcept;
    [[nodiscard]] const WdspChannel::Config* channelConfig() const noexcept;
    // The TXA channel PureSignal calibrates and corrects (Hl2PureSignal), or
    // null in the phasing build and before the first configure(). Same thread
    // as this object only; configure() may replace it, which bumps
    // modulatorGeneration() so the controller can re-seed the new one.
    [[nodiscard]] WdspChannel* pureSignalChannel() noexcept;
    [[nodiscard]] unsigned long long modulatorGeneration() const noexcept { return m_modulatorGeneration; }

#if AETHER_HL2_TX_TXA
    // The TXA channel config buildModulator() opens, as a pure function of
    // Config, so tests/hl2_tx_latency_test.cpp opens the same channel offline.
    [[nodiscard]] static WdspChannel::Config modulatorChannelConfig(const Config& config);

    // No delay before the TX mute up-ramp (WdspChannel::Config's default is
    // 10 ms). WDSP's upslew0 zeroes delay x rate samples of real audio after
    // the first non-zero input, i.e. the start of every over (#6052). Thetis
    // and pihpsdr both open TX with 0; the 25 ms up-slew (de-click) is kept.
    static constexpr double kTxMuteDelayUpSec = 0.0;

    // TX bandpass length: create_txa's own 2048, made explicit. 1024 would save
    // 10.7 ms but drops the DIGU 150 Hz opposite-sideband image from 174.6 to
    // 135.6 dB, below hl2_txdsp_test's 140 dB floor (#6052).
    static constexpr int kTxFilterTaps = 2048;

    // Minimum phase in USB and LSB only: same |H|, impulse peak 19.2 ms earlier
    // on {300, 2700}, but group delay varies 4.78 ms across the passband. Data
    // modes, CW (#5498 ruling), AM, DSB and FM keep linear phase.
    [[nodiscard]] static constexpr bool txMinimumPhaseFor(WdspChannel::Mode mode) noexcept
    {
        return mode == WdspChannel::Mode::Usb || mode == WdspChannel::Mode::Lsb;
    }
#endif

    // TXA build: longest wait for the worker before the head block is dropped,
    // 21.33 ms at 24 kHz or one block period if longer. Set in time, not in
    // blocks: the prime margin (42.67 ms) covers the wire while the block waits.
    static constexpr std::size_t kExchangeStallSamples = 512;

    // Blocks the modulator could not place on the wire since configure(): each
    // non-Ok WdspChannel::processIq in the TXA build, always 0 in the phasing
    // build. Surfaced in the log and health snapshot. Read on the I/O thread,
    // where processAudioBlock also runs, so no atomic.
    [[nodiscard]] unsigned long long modulatorFaultBlocks() const noexcept;
    [[nodiscard]] unsigned long long modulatorBlocks() const noexcept;
    // The part of modulatorFaultBlocks() dropped unexchanged because the worker
    // had not produced the previous block's output within exchangeStallNs() (TXA
    // build; 0 in the phasing build). A drop means the worker was starved; any
    // other fault means the exchange gate failed.
    [[nodiscard]] unsigned long long modulatorStallDrops() const noexcept;

    // Test seam: filters the readiness answer the exchange gate acts on. It can
    // only narrow the channel's own answer (make the worker look stalled),
    // never exchange into a channel that is not ready. Empty = unfiltered.
    // TXA build only; a no-op in the phasing build.
    void setOutputReadyProbeForTest(std::function<bool(bool channelReady)> probe);

public slots:
    // Mono TX audio at inputSampleRateHz. `source` decides whether m_micGain
    // applies:
    //   Microphone / ClientLeveled  yes: the mic level, and a proportional
    //                               attenuator on TCI/DAX audio (#4796). The
    //                               AX.25 modem (fixed 0.35, -9.12 dBFS) is
    //                               Microphone. RADE never reaches here.
    //   EngineGenerated             no: the WSPR pump keys unattended and the
    //                               mic slider must not move or mute it.
    // The ALC applies to all. m_inBuffer carries up to dspBlockSize-1 samples
    // between calls; a source change mid-transmission drops that carry.
    //
    // TXA build: the channel is non-blocking, and one underrun leaves its output
    // ring out of step for the rest of the over (fexchange2 advances r2_outidx
    // anyway). So each exchange waits for the channel's output
    // (exchangeDueBlocks()); a caller faster than real time on average grows a
    // warned queue instead. Failed blocks count in modulatorFaultBlocks().
    void processAudioBlock(const std::vector<float>& mono,
                           TxAudioSource source,
                           const TxCoordinator::Context& context);
    // The same, with what the AetherTX strip did to this block
    // (AudioEngine::txTransportPcmReady). The overload above assumes
    // TxStripFacts::assumedFor(source).
    void processAudioBlock(const std::vector<float>& mono,
                           TxAudioSource source,
                           const TxCoordinator::Context& context,
                           const TxStripFacts& strip);
    // Ends the over: drops anything buffered and stops the channel, so the next
    // transmission does not start with the tail of this one. Hl2Backend posts it
    // at unkey, and at a re-key whose unkey cleanup was skipped (#7216);
    // processAudioBlock() runs it on a new context.
    void reset();

signals:
    void iqReady(const std::vector<std::complex<float>>& iq,
                  const AetherSDR::TxCoordinator::Context& context); // at outputSampleRateHz
    void micPeak(float dbfs);                                   // post-gain, pre-modulation
    void alcGain(float db);                                     // ALC gain applied
    // Post-ALC, post-limit peak in dBFS — the level actually handed to the
    // modulator. A LEVEL, not a gain: this is what an ALC meter shows, and it
    // moves opposite to alcGain (the harder the ALC works on a quiet mic, the
    // closer to full scale this sits).
    void alcPeak(float dbfs);
    // Peak levels either side of the TX passband, in dBFS, once per ~100 ms of
    // input: the post-ALC audio handed to the modulator, and the modulated IQ
    // it produced. Published as TX:SC_FILT_1/SC_FILT_2, the taps RadioModel's
    // TX-filter-loss check reads (#4651, #6605). In FM the IQ envelope is
    // constant, so the pair cannot show a loss there. Not emitted for a window
    // in which the modulator dropped a block.
    void filterLevels(float inDbfs, float outDbfs);
    // Echoed from setMicGain so a readout reports the gain this object holds,
    // not the caller's copy of the request.
    void micGainChanged(double linear);
    // radioHeldFunctions() changed: set at an over's first block, cleared at
    // reset(). For TxVoiceProcessor::setRadioHeldFunctions.
    void radioHeldFunctionsChanged(quint8 mask);
    // The radio's voice stages, published beside micPeak after each block
    // for every stage the channel runs (a stage ramping out after a mid-over
    // release included), from txStageMeterReadings(). Nothing for a stage that
    // is off, and nothing in the phasing build, which has no stages.
    void eqPeak(float dbfs);
    void levelerGain(float db);
    void cfcGain(float db);
    void compression(float db);

private:
    // Build (or rebuild) whatever modulator this build compiled in. Both
    // implementations are total: on a false return nothing is configured.
    bool buildModulator(std::string* error);
    // Push m_config's mode and passband at the modulator. A no-op in the
    // phasing build, where the mode is read per block and the passband change
    // is designFilters(); the real work in the TXA build, where BOTH have to
    // reach the channel and the sideband rides on the passband's sign.
    void applyModeAndFilter();
    // The one modulation step. Takes LEVELLED audio at inputSampleRateHz --
    // post mic gain, post ALC, post clamp -- and appends wire-order IQ at
    // outputSampleRateHz to m_iq. Everything above it is shared between builds.
    void modulate(std::span<const float> audio);
    void resetModulatorState();
    // Runs the owner step for m_lastSource / m_lastStrip and pushes its stages
    // to the channel; resets first at an over boundary. TXA build; a no-op in
    // the phasing build.
    void decideTxVoiceStages();
    unsigned long long m_txStageFailures = 0;
    bool m_stagePushRefused = false;   // the last push was refused: retried per exchange
    TxProcessingState m_txOwners;
    TxProcessingDecision m_txVoiceDecision{};
    TxStripFacts m_lastStrip = TxStripFacts::assumedFor(TxAudioSource::Microphone);
    bool m_deciding = false;
    bool m_overLatched = false;          // see txVoiceLatched()
    // The radio's owned set (the policy's stages); the channel runs it plus
    // the releasing leveler and CFC (m_releaseMask, parameters from
    // m_releaseBase moved m_releaseStep[f] / txStageReleaseRampBlocks of the way
    // to neutral) and a released compressor, bypassed at m_releaseBase's
    // parameters (m_compressorBypassed).
    WdspChannel::TxVoiceStages m_ownedStages;
    WdspChannel::TxVoiceStages m_releaseBase;
    std::uint8_t m_releaseMask = 0;
    bool m_compressorBypassed = false;
    std::array<int, kTxVoiceFunctionCount> m_releaseStep{};
    std::uint8_t m_radioHeld = 0;
    [[nodiscard]] WdspChannel::TxVoiceStages channelTxVoiceStages() const;
    void pushChannelTxVoiceStages();
    void advanceReleaseRamp();
    void publishRadioHeld(std::uint8_t mask);
    void publishTxStageMeters();

    Config m_config;
    TxCoordinator::Context m_txContext;
    bool m_configured = false;
    double m_micGain = 1.0;
    // The source of the last block processed, so carried m_inBuffer residue is
    // never levelled as a different source. See processAudioBlock().
    TxAudioSource m_lastSource = TxAudioSource::Microphone;
    bool m_sourceChangeWarned = false;   // one warning per transmission
    int m_upsample = 2;
    Hl2TxAlc m_alc;              // level chain; its gain carries across blocks
    unsigned long long m_modulatorGeneration = 0;

    std::vector<float> m_inBuffer;      // pending input audio
    // Levelled audio for one call: the hand-off point between the shared level
    // chain and whichever modulator is compiled in. Sized on demand, reused
    // across calls so the real-time path does not allocate per block.
    std::vector<float> m_levelled;
    std::vector<std::complex<float>> m_iq;

    // filterLevels(): peaks held over one reporting window. Not emitted for a
    // window in which any voice stage ran on any block, nor for the window
    // after it (TXA's output lag): EQ, leveler, CFC and compressor change the
    // in/out ratio it checks.
    void noteFilterOutput(const std::vector<std::complex<float>>& iq);
    float m_filterInPeak = 0.0f;
    float m_filterOutPeak = 0.0f;
    std::size_t m_filterWindowSamples = 0;
    unsigned long long m_filterWindowFaultMark = 0;   // modulatorFaultBlocks() at window start
    bool m_filterWindowStagesRan = false;
    bool m_filterPrevWindowStagesRan = false;   // its output lags into the next window

#if AETHER_HL2_TX_TXA
    std::unique_ptr<WdspChannel> m_channel;
    // Whether the TXA channel is started; reset() stops it and the next block
    // restarts it. Tracked because setRunning() is a control call.
    bool m_modulatorRunning = false;
    // Permanent zero Q plane: audio is mono, and xpanel's inselect = 2
    // (create_txa) zeroes Q anyway (measured).
    std::vector<float> m_zeroQ;
    std::vector<float> m_outI;
    std::vector<float> m_outQ;
    unsigned long long m_txBlocks = 0;
    unsigned long long m_txFaultBlocks = 0;

    // Exchange pacing. One capture delivery can carry several blocks (four per
    // Qt delivery from a 24 kHz device), and a back-to-back exchange underruns. Levelled
    // audio waits here; a block is exchanged only when outputReady() says the
    // previous block's output is out, and a 1 ms timer retries the rest. A head
    // block still not ready after exchangeStallNs() is dropped, not exchanged.
    void exchangeDueBlocks();
    void onExchangeTimer();
    void noteFault(const char* why);
    bool channelOutputReady();
    qint64 exchangeStallNs() const noexcept;
    std::vector<float> m_exchangePending;
    QTimer* m_exchangeTimer = nullptr;
    // When the block now at the head of m_exchangePending got there. Invalid
    // while no whole block waits and after every over boundary, so an over
    // never inherits a deadline from the previous one.
    QElapsedTimer m_headWait;
    unsigned long long m_txStallDrops = 0;
    // Queue depth, in input samples, above which the stage warns that it is
    // being fed faster than the channel drains: 85.33 ms at 24 kHz, set in time
    // so it does not follow the block. Warned once per excursion.
    static constexpr std::size_t kPendingWarnSamples = 2048;
    bool m_pendingWarned = false;
    std::function<bool(bool)> m_outputReadyProbe;
#else
    // 255 taps at 48 kHz with a Blackman window: enough opposite-sideband
    // suppression for voice at a 300 Hz low edge, not at the digital modes'
    // 150 Hz (measured 22.06 dB on {150, 3000}), which is why TXA is the default.
    static constexpr std::size_t kTaps = 255;

    // The phasing modulator's only reading of the mode: LSB, CWL and DIGL.
    bool isLowerSideband() const;

    std::vector<float> m_bandpass;      // real bandpass
    std::vector<float> m_hilbert;       // quadrature half of the analytic bandpass
    std::vector<float> m_hist;          // shared delay line
    std::size_t m_histPos = 0;
#endif
};

}  // namespace AetherSDR::hl2
