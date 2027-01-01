#pragma once

#include <QMetaType>

#include <atomic>
#include "core/WfmReceptionDiagnostics.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Owns one complete WDSP channel and hides WDSP's process-global numeric
// channel table. Construction, reconfiguration, and filter changes are control-
// thread operations; processIq() is the allocation-free real-time operation.
class WdspChannel final
{
public:
    enum class Direction
    {
        Receive,
        Transmit
    };

    enum class Mode
    {
        Lsb,
        Usb,
        Dsb,
        Cwl,
        Cwu,
        Fm,
        Am,
        Digu,
        Spec,
        Digl,
        Sam,
        Drm,
        Wbfm
    };

    // WHICH of WDSP's two impulse blankers runs ahead of the channel. Both are
    // created for the life of a receive channel and at most one runs; see
    // openNoiseBlanker().
    //
    // Values are the seam's (AetherSDR::NoiseBlankerKind) and are asserted equal
    // where the two meet, in core/backends/WdspNoiseBlanker.h. This enum is
    // declared here rather than included from there because core/dsp is a leaf:
    // it depends on Qt and the standard library and nothing else in this tree,
    // and an engine that had to include the seam's vocabulary to blank an
    // impulse would be the wrong dependency direction to open for two enums.
    enum class NoiseBlanker
    {
        Off = 0,
        Impulse = 1,   // ANB, nob.c — zeroes the window
        Advanced = 2,  // NOB, nobII.c — reconstructs it, per NoiseBlankerFill
    };

    // WDSP's own numbering for what fills the blanked window (nobII.c, the
    // switch on a->mode), so pushing it to SetEXTNOBMode is a cast and not a
    // table. Advanced only; Impulse always zeroes.
    enum class NoiseBlankerFill
    {
        Zero = 0,
        SampleHold = 1,
        MeanHold = 2,
        HoldSample = 3,
        Interpolate = 4,
    };

    // Opt-in receive FM recipe. Other channel owners retain their existing
    // settings. The FM limiter and unity output panel normalize demodulated
    // audio before it reaches a speaker mixer or an independent receiver tap.
    struct FmReceive
    {
        // Deviation has one owner: Config::fmDeviationHz, including runtime setters.
        bool operator==(const FmReceive&) const = default;
    };

    // Carrier-spanning RF cuts belong to the pre-detector NBP. The audio
    // bandpass removes demodulated carrier/DC at 50 Hz and keeps the wider
    // sideband's audio. SAM uses WDSP's PLL and dual-sideband detector.
    struct AmReceive
    {
        bool operator==(const AmReceive&) const = default;
    };

    // Broadcast receive recipe from WDSP Guide section 5.3.10. This opt-in
    // owns an RF FIR before WDSP's 384 -> 192 kHz conversion and normalizes
    // paired audio before any receiver tap. Other channel owners are unchanged.
    struct WbfmReceive
    {
        enum class Deemphasis { Us75, Us50 };
        Deemphasis deemphasis = Deemphasis::Us75;
        double outputGain = 0.25;
        bool forceMono = false;
        static constexpr double kRfTransitionGuardHz = 3000.0;
        bool operator==(const WbfmReceive&) const = default;
    };

    // Optional host receive stages, prepared before the channel starts. Other
    // owners retain WDSP's defaults unless they supply this recipe.
    struct ReceiveNotch
    {
        double centerHz = 0;
        double widthHz = 200;
        bool active = true;
        bool operator==(const ReceiveNotch&) const = default;
    };
    struct AnalogReceiveDsp
    {
        std::vector<ReceiveNotch> trackingNotches;
        bool nrEnabled = false;
        int nrLevel = 50;
        bool anfEnabled = false;
        int anfLevel = 50;
        bool manualNotchEnabled = false;
        double manualNotchCenterHz = 1500.0;
        double manualNotchWidthHz = 400.0;
        bool operator==(const AnalogReceiveDsp&) const = default;
    };

    // create_rxa()'s panel gain1 (RXA.c), used when rxPanelGain is unset.
    static constexpr double kWdspDefaultRxPanelGain = 4.0;

    // TXA voice stages, transmit only, in xtxa's order: phase rotator, EQ,
    // leveler, CFC, compressor (+ CESSB). All off by default, and a disabled
    // stage gets NO WDSP call, at open() or ever, so the default channel is
    // create_txa()'s. Ranges are ours (txVoiceStagesValid()); WDSP clamps less.
    // WDSP runs every stage in every mode: gating by mode and source is the caller's.
    struct TxPhaseRotator
    {
        bool enabled = false;
        double cornerHz = 338.0;   // 50..2000
        int stages = 8;            // 1..16
        bool operator==(const TxPhaseRotator&) const = default;
    };
    struct TxEqBand
    {
        double hz = 0.0;       // 0..dspRate/2, strictly ascending
        double gainDb = 0.0;   // -24..+24
        bool operator==(const TxEqBand&) const = default;
    };
    // Linear in dB between bands; at least 4, or WDSP silently keeps the old
    // design (eq.c checkSplineInputs). Minimum phase, 16384 taps.
    struct TxEq
    {
        bool enabled = false;
        double preampDb = 0.0;          // -24..+24
        std::vector<TxEqBand> bands;    // 4..64 when enabled
        bool operator==(const TxEq&) const = default;
    };
    // wcpAGC mode 5. Delays by 6 x attack (288 samples at 1 ms and 48 kHz).
    struct TxLeveler
    {
        bool enabled = false;
        double maxGainDb = 5.0;   // 0..20
        int attackMs = 1;         // 1..10
        int decayMs = 500;        // 1..5000
        bool operator==(const TxLeveler&) const = default;
    };
    struct TxCfcPoint
    {
        double hz = 0.0;           // > 0 and < dspRate/2 (fs/2 makes NaN), ascending
        double compressDb = 0.0;   // 0..16
        double postEqDb = 0.0;     // -24..+24, used only with postEqEnabled
        bool operator==(const TxCfcPoint&) const = default;
    };
    // Per-bin limiter on a 4096-point FFT (WDSP 2.2.0's create_txa): delays by
    // 4096 - dspBlockSize samples (3584 = 74.7 ms at 48 kHz, block 512).
    struct TxCfc
    {
        bool enabled = false;
        double precompDb = 0.0;     // 0..16
        bool postEqEnabled = false;
        double postEqPreDb = 0.0;   // -24..+24
        std::vector<TxCfcPoint> points;   // 1..64 when enabled
        bool operator==(const TxCfc&) const = default;
    };
    // Envelope clipper; switching it redesigns bp1 (bp2 too with CESSB) under
    // the planner lock. cessb has no effect while enabled is false.
    struct TxCompressor
    {
        bool enabled = false;
        double gainDb = 0.0;   // 0..20
        bool cessb = false;
        // Enabled but acting as at unity gain below its clip: no gain, no
        // clip (WDSP patch 25). The run flag, and so bp1, stay on, so the
        // chain's delay and level do not change. Only meaningful with `enabled`.
        bool bypassed = false;
        bool operator==(const TxCompressor&) const = default;
    };
    struct TxVoiceStages
    {
        TxPhaseRotator phaseRotator;
        TxEq eq;
        TxLeveler leveler;
        TxCfc cfc;
        TxCompressor compressor;
        [[nodiscard]] bool anyEnabled() const noexcept
        {
            return phaseRotator.enabled || eq.enabled || leveler.enabled || cfc.enabled
                || compressor.enabled;
        }
        bool operator==(const TxVoiceStages&) const = default;
    };
    // GetTXAPHROTAsymmetry: envelope peaks and their ratio before and after the
    // rotator, and the corner in use. autoStep is 0 while auto mode is off.
    struct TxPhaseRotatorState
    {
        double inPositive = 0.0;
        double inNegative = 0.0;
        double inRatio = 0.0;
        double outPositive = 0.0;
        double outNegative = 0.0;
        double outRatio = 0.0;
        double cornerHz = 0.0;
        double autoStep = 0.0;
    };
    static constexpr double kTxPhaseRotatorMinCornerHz = 50.0;
    static constexpr double kTxPhaseRotatorMaxCornerHz = 2000.0;
    static constexpr int kTxPhaseRotatorMaxStages = 16;
    static constexpr std::size_t kTxEqMinBands = 4;
    static constexpr std::size_t kTxEqMaxBands = 64;
    static constexpr double kTxEqMaxGainDb = 24.0;
    static constexpr double kTxLevelerMaxGainDb = 20.0;
    static constexpr int kTxLevelerMaxAttackMs = 10;
    static constexpr int kTxLevelerMaxDecayMs = 5000;
    static constexpr std::size_t kTxCfcMaxPoints = 64;
    static constexpr double kTxCfcMaxCompressDb = 16.0;
    static constexpr double kTxCfcMaxPrecompDb = 16.0;
    static constexpr double kTxCfcMaxPostEqDb = 24.0;
    static constexpr double kTxCompressorMaxGainDb = 20.0;

    struct Config
    {
        Direction direction = Direction::Receive;
        std::size_t inputBlockSize = 1024;
        std::size_t dspBlockSize = 1024;
        int inputSampleRate = 48000;
        int dspSampleRate = 48000;
        int outputSampleRate = 48000;
        Mode mode = Mode::Usb;
        std::optional<FmReceive> fmReceive;
        std::optional<AmReceive> amReceive;
        std::optional<AnalogReceiveDsp> analogReceiveDsp;
        std::optional<WbfmReceive> wbfmReceive;
        // WDSP's FM detector limiter (fmd.c plim) without the FmReceive recipe's
        // mode lock: it runs only inside the FM detector, so it bounds FM audio
        // and leaves every other mode untouched across live mode changes (#7222).
        bool fmLimiter = false;
        // RXA output panel gain, linear, applied after the AGC. Unset keeps
        // WDSP's create_rxa() default of 4.0 (+12.04 dB, #5942). In FM,
        // fmRxPanelGain overrides this when set.
        std::optional<double> rxPanelGain;
        // RXA panel gain while the mode is FM, applied at open() and on every
        // live mode change; other modes then get rxPanelGain or WDSP's 4.0. The
        // panel runs after the FM limiter, so 4.0 would lift its ~0.9 bound
        // past full scale (#7252).
        std::optional<double> fmRxPanelGain;
        // RXA output panel copies I into Q (SetRXAPanelBinaural off), so L == R.
        // Off keeps create_rxa()'s copy 0: L = I, R = Q, a 90 degree pair in
        // SSB/CW/data and a silent R in AM/SAM under ANR or ANF. Receive-only;
        // open() pushes it, and nothing else in WDSP rebuilds the panel.
        bool rxPanelMono = false;
        double filterLowHz = 150.0;
        double filterHighHz = 3000.0;
        int agcMode = 3;
        double maximumAgcGainDb = 120.0;
        // Output level difference between very weak and very strong signals.
        // WDSP defaults this to 0, which is TOTAL compression — every signal
        // and the noise floor between them come out at the same level, so the
        // ceiling is applied to noise and the result clips. pihpsdr sets 35.
        int agcSlopeDb = 35;
        // Gain applied when the AGC is OFF. Never setting it leaves WDSP's
        // default, which is why "AGC off" was the loudest and worst-clipping
        // setting of all rather than the quietest.
        double agcFixedGainDb = 10.0;
        // Channel mute envelope, in seconds. WDSP applies these when a channel
        // starts and stops, and they are the anti-click mechanism: an abrupt DSP
        // mute clicks on every transition, which on a full-duplex radio means
        // every T/R change. Leaving them at zero disables the ramp entirely.
        // These are RECEIVE values (Thetis cmaster.c RX). Both Thetis and
        // pihpsdr open TX with no up-delay, and so does the HL2 transmit
        // channel (Hl2TxDsp::kTxMuteDelayUpSec).
        double muteDelayUpSec = 0.010;
        double muteSlewUpSec = 0.025;
        double muteDelayDownSec = 0.000;
        double muteSlewDownSec = 0.010;
        // Bandpass filter length and phase mode — the selectivity/latency
        // trade. More coefficients sharpen the skirt and add delay;
        // minimum-phase trades linear phase for lower latency. 2048 is WDSP's
        // own default (max(2048, dsp_size)), so this changes nothing on its own
        // — it makes the value explicit and tunable instead of implicit.
        // pihpsdr runs 8192 by comparison.
        // Both apply to a transmit channel too (TXASetNC/TXASetMP in open()).
        int filterTaps = 2048;
        bool minimumPhase = false;
        // FM detector deviation in Hz: the assumed incoming deviation, not a filter.
        // WDSP turns it into audio gain (again = rate / (deviation * TWOPI)); 5000 is
        // RXA.c's default. In Config, not just a setter, because reconfigure() closes
        // and reopens the channel and would revert it. Bounded because a tiny positive
        // value drives the output to inf; one pair shared by setFmDeviation(),
        // validateConfig() and RtlReceiverRegistry::boundedDsp(). Floor is below any
        // NFM service (2.5 kHz in Europe); ceiling above broadcast FM's 75 kHz.
        static constexpr double kMinFmDeviationHz = 100.0;
        static constexpr double kMaxFmDeviationHz = 100000.0;
        double fmDeviationHz = 5000.0;
        // Transmit-only: TXA's AM carrier level (ammod c_level, [0, 1]) and FM
        // peak deviation for unit audio (fmmod; bounded by kMin/kMaxFmDeviationHz).
        // Separate from fmDeviationHz above, which is the RXA detector's. open()
        // pushes both on every transmit open; each is inert outside its mode.
        // The defaults are create_txa()'s own.
        double txAmCarrierLevel = 0.5;
        double txFmDeviationHz = 5000.0;
        // Transmit only; all off on a receive channel. open() applies the
        // enabled stages after TXASetMP, before the channel starts.
        TxVoiceStages txStages;
        // true: fexchange waits for each output block. The r1/r2 buffer phase is
        // still set per channel open (flush_iobuffs() drains with a 1 ms timed
        // wait), so two opens fed the same burst can differ (#5629).
        bool blockForOutput = false;
        // Impulse noise blanker — see the setNoiseBlanker() block below. Kept
        // in Config, not just as a runtime setter, so that reconfigure() (a
        // sample-rate or block-size change) rebuilds the channel with the
        // operator's blanker rather than silently switching it off, the same
        // way the shift and the AGC are carried.
        NoiseBlanker noiseBlanker = NoiseBlanker::Off;
        // 0..100, the seam's units. Mapped to WDSP's threshold by
        // noiseBlankerThresholdForLevel(). Shared by both blankers, as it is in
        // deskHPSDR — the trigger is the same detector in both stages, so one
        // number keeps a switch between them from also changing sensitivity.
        int noiseBlankerLevel = 50;
        // What Advanced puts in the blanked window. Carried even while Impulse
        // runs, so switching between them does not reset the operator's choice.
        NoiseBlankerFill noiseBlankerFill = NoiseBlankerFill::Zero;
        // CW audio peaking filter (setApf()). In Config because reconfigure()
        // frees the peaking stages; defaults are RXA.c's own (off, 600 Hz,
        // 100 Hz, linear gain 2.0).
        bool apfEnabled = false;
        double apfCenterHz = 600.0;
        double apfBandwidthHz = 100.0;
        double apfGain = 2.0;   // LINEAR, not dB
        // Receive squelch — see setSquelch() below. In Config for the same
        // reason as the blanker and the FM deviation: reconfigure() frees all
        // three WDSP squelch stages, so a squelch held only in a runtime setter
        // would silently open on the next sample-rate change. The level is
        // the seam's 0..100 (SliceModel's), and 20 is SliceModel's default.
        bool squelchEnabled = false;
        int squelchLevel = 20;
        // Added to the amsq map; see setSquelch().
        double levelSquelchOffsetDb = 0.0;
        bool operator==(const Config&) const = default;
    };

    // Which WDSP squelch stage a mode uses — see squelchStageFor().
    enum class SquelchStage
    {
        None,   // no squelch in this mode; every stage is held off
        Fm,     // fmsq.c — detector-noise squelch
        Level   // amsq.c — carrier/signal-level squelch (AM and SSB families)
    };

    // What the last squelch application wrote to WDSP: one run flag per stage
    // and the threshold handed to the mode's stage in that stage's units (linear
    // detector noise for Fm, dBFS for Level, 0 for None). `stage` is the mode's
    // stage even when nothing runs (squelch off, or level 0).
    struct AppliedSquelch
    {
        SquelchStage stage = SquelchStage::None;
        bool fmRun = false;
        bool amRun = false;
        double threshold = 0.0;
        // How many times the run flags have been written. Lets a caller tell
        // "re-applied, same answer" from "never applied".
        unsigned applications = 0;
        // Fm only: the filter half-width the threshold was compensated for and
        // the level it was mapped from (slider level + width offset); 0 otherwise.
        // Recorded whether or not fmRun: level 0 still writes the threshold.
        double fmHalfWidthHz = 0.0;
        double fmEffectiveLevel = 0.0;
    };

    enum class ProcessResult
    {
        Ok,
        Underrun,
        Busy,
        InvalidBuffer,
        AllocationViolation,
        EngineError
    };

    // Control-side, all-or-nothing admission against the SAME pool used by
    // create(). Unconsumed slots return automatically; no FFTW work is done.
    class Reservation final
    {
    public:
        Reservation(Reservation&& other) noexcept;
        Reservation& operator=(Reservation&& other) noexcept;
        ~Reservation();
        Reservation(const Reservation&) = delete;
        Reservation& operator=(const Reservation&) = delete;
        [[nodiscard]] std::size_t remaining() const noexcept { return m_count; }

    private:
        friend class WdspChannel;
        Reservation() = default;
        void release() noexcept;
        std::array<int, 32> m_ids {};
        std::size_t m_count = 0;
    };

    [[nodiscard]] static std::optional<Reservation> reserveChannels(std::size_t count);

    static std::unique_ptr<WdspChannel> create(const Config& config,
                                               std::string* error = nullptr) noexcept;
    static std::unique_ptr<WdspChannel> create(const Config& config,
        Reservation& reservation, std::string* error = nullptr) noexcept;

    ~WdspChannel();

    WdspChannel(const WdspChannel&) = delete;
    WdspChannel& operator=(const WdspChannel&) = delete;
    WdspChannel(WdspChannel&&) = delete;
    WdspChannel& operator=(WdspChannel&&) = delete;

    ProcessResult processIq(std::span<const float> inputI,
                            std::span<const float> inputQ,
                            std::span<float> outputLeft,
                            std::span<float> outputRight) noexcept;
    // True when the next processIq() would find a whole output block, i.e. not
    // return Underrun. A non-blocking caller handed several blocks at once must
    // ask first: an underrun leaves the two-slot output ring out of step for
    // good. Same thread and fence as processIq(); false during a control
    // operation. Local WDSP patch 15.
    [[nodiscard]] bool outputReady() noexcept;

    // Start/stop — the T/R call, not teardown. Stop runs the mute envelope down and
    // flushes, keeping FFTW plans, masks, notches, AGC/shift and the blanker; no
    // allocation (allocationSequenceForTest() is unchanged). One exception: the
    // first start after a setFilterTaps() restart rebuilds WDSP's ramp tables
    // to restore the configured turn-on ramp (see m_filterChangeSlewArmed),
    // which allocates on this control call, never in processIq(). CloseChannel
    // happens only in close().
    // Non-blocking (dmode 0): the drain happens on the feeding thread, so a
    // blocking stop would time out at 100 ms and abandon the ramp. While stopped,
    // processIq() plays out the ramp, then returns zeros.
    // With WDSP 2.2.0 and vendored patch 7 (third_party/wdsp/AETHERSDR-PATCHES.md):
    //   * stop/start at any spacing is safe (patch 7 ends a pending
    //     down-ramp at once; upstream's wait_turnoff() waits out a finished
    //     ramp's flush); start may block up to 100 ms (in practice < 3 ms).
    //   * a start before the ramp is clocked out flushes what the channel
    //     held, as WDSP's own timeout would, so no pre-stop audio plays after
    //     it. Pinned by wdsp_channel_restart_remnant_test. That flush recreates
    //     the output semaphore, which a blocking fexchange* in progress would
    //     hang on (TAPR/OpenHPSDR-wdsp #14); the control fence makes that
    //     impossible here, because no processIq() runs during a control call.
    //   * clocking a stopped channel then destroying it needs no ordering
    //     (2.2.0's pre_main_destroy waits for the worker and the flush thread).
    // Pinned by runRestartDuringRampTest and runCloseAfterStoppedClockingTest.
    // Guarded like setMode(): returns false if a control op is in flight; never
    // call from processIq(). Setting the current state is a no-op success.
    [[nodiscard]] bool setRunning(bool running) noexcept;
    // TX only: discard queued samples and filter history without clocking a fade.
    // Leaves the channel stopped, retaining its plans/configuration. Control-path
    // operation: uses existing channel locks and refreshes the output semaphore.
    // Refuses while a callback or an asynchronous fade/flush is outstanding.
    [[nodiscard]] bool discardTransmitData() noexcept;
    [[nodiscard]] bool isRunning() const noexcept
    {
        return m_running.load(std::memory_order_relaxed);
    }

    // The caller must stop feeding processIq() before a control operation.
    // Rebuilds the channel, and therefore DESTROYS what setRunning() preserves
    // (the notch database most visibly — see addNotch()'s note). It does
    // restore the running state it found, the way WDSP's own rebuilds do, so
    // reconfiguring a stopped channel does not put it back on the air.
    bool reconfigure(const Config& config, std::string* error = nullptr) noexcept;
    bool setMode(Mode mode) noexcept;
    bool setFilter(double lowHz, double highHz) noexcept;
    bool setWbfmDeemphasis(WbfmReceive::Deemphasis deemphasis) noexcept;
    // Lock-free latest completed output-mode observation, sampled by processIq().
    // Forced Mono is false independently of reception diagnostics.pilotLocked.
    // It is not an exact PCM-ring timestamp. False after stop/open; absent for
    // channels that do not own the broadcast recipe. Caller owns the lifetime.
    [[nodiscard]] std::optional<bool> wbfmStereoDetected() const noexcept;
    // Acquisition thread only, immediately after processIq; control may read
    // after joining/quiescing acquisition. Never reaches into mutable WDSP.
    [[nodiscard]] const std::optional<AetherSDR::WfmReceptionDiagnostics>&
        wbfmReceptionDiagnostics() const noexcept { return m_wbfmReception; }
    // Runtime RX AGC change. agcMode is the WDSP RXA AGC mode (0 off, 1 long,
    // 2 slow, 3 medium, 4 fast); maximumGainDb is the AGC "top", the ceiling on
    // how much gain the AGC may apply. Receive channels only — returns false on
    // a transmit channel, on a non-finite ceiling, or if a control operation is
    // already in flight. Control-path work, guarded exactly like setMode(); it
    // must not be called from the processIq() callback.
    bool setAgc(int agcMode, double maximumGainDb) noexcept;
    // The AGC's gain in mode 0 (off), in dB; xwcpagc() ignores it in every
    // other mode, so it may be set any time. Receive only; refuses a
    // non-finite value or a racing control operation.
    bool setAgcFixedGain(double fixedGainDb) noexcept;
    // CW audio peaking filter (WDSP SPCW, apfshadow.c): centerHz is audio (the
    // CW pitch), gain is linear. Receive only; refuses a non-positive or
    // non-finite parameter. While it runs both outputs come from I alone
    // (xdoublepole mode 2 copies I into Q), so any left/right difference is
    // lost. Stored in Config so open() re-applies it.
    bool setApf(bool enabled, double centerHz, double bandwidthHz, double gain) noexcept;
    [[nodiscard]] static bool apfParametersValid(double centerHz, double bandwidthHz,
                                                 double gain) noexcept;

    // Runtime filter length / phase mode without reconfigure() (which would
    // destroy the notch database).
    // setFilterTaps(): notch width floor 200 Hz at 2048 taps, 50 Hz at 8192
    // (minimumNotchWidthHz()); group delay (taps-1)/2 samples (21.3 / 85.3 ms at
    // 48 kHz). Notches and shift survive (RXASetNC -> setNc_nbp ->
    // calc_nbp_impulse). Stops the channel (outside the lock; see the .cpp),
    // re-plans six FIR cores under the FFTW lock (1.8-28.8 ms), restarts; don't
    // poll it. `taps` must be a power of two in [256, 16384] and a multiple of
    // dspBlockSize (firmin.h), as validateConfig() checks.
    // minimumNotchWidthHz() reads Config::filterTaps unlocked: fine while all
    // callers are on the control thread.
    // setMinimumPhase(): same magnitude response, collapsed group delay; RXASetMP
    // rebuilds all six masks without stopping.
    // setFilterTaps() is RX-only. setMinimumPhase() also works on TX (TXASetMP,
    // which likewise does not stop the channel). Both control-path (not from
    // processIq()), idempotent in WDSP.
    // setFilterTaps()'s restart ramps up over kFilterChangeSlewUpSec, not
    // Config::muteSlewUpSec. The start flushes the bandpass, so a strong carrier
    // just outside the passband enters an empty filter as an abrupt onset; the
    // filter's start-up transient then lands in band for about one filter
    // length. WDSP's turn-on ramp runs on the input, ahead of the bandpass, so
    // the ramp's length is what softens that onset: at 25 ms a -30 dBFS carrier
    // 100 Hz below the edge leaks at about -58 dBc, at 100 ms about -87 dBc.
    // Cost: audio returns later after a filter-length change, about 43 ms in
    // voice (minimum phase; two 1024-sample blocks at 48 kHz) and about 37 ms
    // in CW (linear phase). The next start restores the configured
    // ramp (see m_filterChangeSlewArmed). A change on a stopped channel keeps
    // the configured ramp: Hl2RxDsp, the only caller, stops its channel only
    // to destroy or replace it, and its transmit mute feeds zeros instead.
    // Pinned by hl2_rxdsp_filter_change_leak_test.
    static constexpr double kFilterChangeSlewUpSec = 0.100;
    bool setFilterTaps(int taps) noexcept;
    bool setMinimumPhase(bool on) noexcept;

    // Runtime FM detector deviation (Hz), RX only. Accepted in any mode but
    // audible only in FM (the fmd stage runs only when selected), so call order
    // with setMode() doesn't matter. Not WBFM: RXA_WBFM uses wbfm.c with a fixed
    // 75 kHz discriminator scale and no deviation setter, so this is inert there.
    // Returns false on a TX channel (TX uses SetTXAFMDeviation), outside
    // Config::kMinFmDeviationHz..kMaxFmDeviationHz, or if a control op is in
    // flight. Guarded like setMode(); never from processIq().
    bool setFmDeviation(double deviationHz) noexcept;

    // Receive squelch: the mode picks one WDSP stage, the other is forced off;
    // level 100 is tightest, and setMode() re-applies it.
    //   level 0                  nothing runs, in every mode ("0 = open")
    //   FM                       fmsq, threshold fmSquelchThresholdFor(level, half-width)
    //   AM, SAM, DSB, LSB, USB   amsq, threshold -140 + 0.7 * level + offset dBFS
    //   CW, DIG, WBFM, other     none
    // amsq gates raw dBFS, so a front-end gain change moves its antenna-referred
    // point; `levelOffsetDb` is how the caller, which owns that gain, refers it
    // back. The channel has no gain of its own to refer to (#6092). SSB is on
    // amsq because ssql never opens at this chain's audio level (#5982).
    // Receive only; false while a control operation is in flight; not from processIq().
    bool setSquelch(bool on, int level, double levelOffsetDb) noexcept;
    [[nodiscard]] static SquelchStage squelchStageFor(Mode mode) noexcept;
    static constexpr double kLevelSquelchBaseDbfs = -140.0;
    static constexpr double kLevelSquelchDbPerStep = 0.7;
    // The two maps above, each clamping level to 0..100, so tests can pin them.
    // fmSquelchThresholdForLevel() is the FM map at the reference width, where
    // the width offset is zero.
    [[nodiscard]] static double fmSquelchThresholdForLevel(int level) noexcept;

    // FM squelch width compensation (#6552). fmsq gates on detector noise, and
    // noise alone reads higher the narrower the filter, so the level is moved
    // by the offset that puts noise-alone's 50 % point at the same slider
    // position at every width. The fit, its range and what happens outside it:
    // docs/architecture/fm-squelch-width-compensation.md.
    static constexpr double kFmSquelchFitMinHalfWidthHz = 1500.0;
    static constexpr double kFmSquelchFitMaxHalfWidthHz = 8000.0;
    // Where the offset puts noise-alone's 50 % point at every width: WDSP
    // 2.11's point at +-6000 Hz, where noise held the gate closed from level 1.
    static constexpr double kFmSquelchNoiseTargetLevel = -0.3;
    // Noise-alone 50 % level of the uncompensated map at a half-width, the
    // half-width held to the fitted range.
    [[nodiscard]] static double fmSquelchNoiseLevelForHalfWidth(double halfWidthHz) noexcept;
    // Levels added at a half-width: > 0, falling as the filter widens.
    [[nodiscard]] static double fmSquelchWidthOffsetLevels(double halfWidthHz) noexcept;
    // The threshold fmsq gets: level clamped to 0..100, plus the width offset.
    [[nodiscard]] static double fmSquelchThresholdFor(int level, double halfWidthHz) noexcept;
    // Whether fmsq's gate passed audio at the end of the last processed block;
    // nullopt unless fmsq is running (FM mode, squelch on, level > 0). Lock-free;
    // call it from the thread that calls processIq(), like meter().
    [[nodiscard]] std::optional<bool> fmSquelchGateOpen() const noexcept;
    [[nodiscard]] static double levelSquelchThresholdDbfsForLevel(int level,
                                                                  double offsetDb) noexcept;
    // A snapshot by value, safe from any thread: guarded by its own mutex, not
    // g_setupMutex (the FFTW planner lock, which can be held for a whole plan).
    [[nodiscard]] AppliedSquelch appliedSquelch() const;

    // Impulse noise blankers: WDSP ANB (nob.c) and NOB (nobII.c) on the RAW IQ
    // ahead of the channel, before the bandpass smears impulses. AT MOST ONE
    // RUNS: both watch the same detector and window, so the second would
    // reconstruct what the first zeroed. RX only; TX returns false. `level` is
    // 0..100 in seam units (larger = more aggressive), inverted for WDSP only in
    // noiseBlankerThresholdForLevel(); `fill` is Advanced's parameter and is
    // pushed whatever the kind. Guarded like setMode(); never from processIq().
    // Enabling flushes the stage being started.
    bool setNoiseBlanker(NoiseBlanker kind, int level, NoiseBlankerFill fill) noexcept;
    // Real-time-safe suspend for backends that clock the channel with silence
    // during TX. The blanker fires on magnitude > threshold * running average, so
    // zeros would decay the average and gate off the start of every RX period.
    // Held, the stage is skipped and its average frozen at the pre-TX receive
    // level; release must NOT flush (WDSP 2.2.0 would re-seed from the first RX
    // block, which a T/R transient can inflate; see processIq()). Safe from the
    // processIq() thread: it only stores an atomic.
    void setNoiseBlankerHold(bool hold) noexcept;
    // Kept as a bool question because that is what most callers ask — a meter,
    // a readback or a test that wants to know whether anything is blanking.
    [[nodiscard]] bool noiseBlankerEnabled() const noexcept
    {
        return m_config.noiseBlanker != NoiseBlanker::Off;
    }
    [[nodiscard]] NoiseBlanker noiseBlankerKind() const noexcept
    {
        return m_config.noiseBlanker;
    }
    [[nodiscard]] NoiseBlankerFill noiseBlankerFill() const noexcept
    {
        return m_config.noiseBlankerFill;
    }
    // The seam-level -> WDSP-threshold map, exposed because it is a policy
    // decision rather than an implementation detail and a test should be able
    // to pin it. Geometric, so equal steps of the slider are equal RATIOS of
    // the trigger; 100 at level 0 (so conservative it effectively never fires)
    // down to 4 at level 100, passing through 20 at the slice model's default
    // level of 50 — 20 being the fixed value pihpsdr ships with no slider at
    // all, so the default reproduces the reference client exactly.
    [[nodiscard]] static double noiseBlankerThresholdForLevel(int level) noexcept;

    // RX frequency shift in Hz, relative to the tuned (NCO) frequency. A
    // single-DDC backend uses this to move the slice inside the passband
    // without moving the NCO, which is what keeps the panadapter still while
    // the operator tunes. 0 disables the stage. Receive channels only.
    bool setShift(double shiftHz) noexcept;

    // WDSP's ANR (LMS noise reduction) on a running receive channel, level
    // 0..100 in the slice model's units. Re-applied on reopen unless the
    // Config's analogReceiveDsp recipe owns NR instead. Receive channels only.
    bool setNoiseReduction(bool enabled, int level) noexcept;
    // WDSP's ANF (LMS automatic notch) on a running receive channel; same level
    // units, same reopen rule and the same refusal under a recipe as ANR above.
    bool setAutoNotch(bool enabled, int level) noexcept;

    // Manual notches: the host-side Flex TNF equivalent, and the only notch on a
    // direct-sampling radio (HL2 has no radio-side DSP).
    // Centres and the notch tune frequency are ABSOLUTE RF Hz; WDSP subtracts the
    // tune frequency, so notches stay on the carrier. Callers must update the
    // tune frequency on every NCO change.
    // No sign correction: centres share an axis with the passband bounds in
    // calc_nbp()/make_nbp(), so HL2's two flips cancel here as for the
    // demodulator (see Hl2RxDsp::onIqBlock); negating would mirror every notch.
    // `index` is positional in a dense array: addNotch() shifts later entries up,
    // removeNotch() down; callers with stable ids must remap after removal.
    // RX only; guarded like setMode(), never from processIq(). reconfigure()
    // destroys the notch database; re-add notches afterwards, like the shift.
    bool addNotch(int index, double centerHz, double widthHz, bool active) noexcept;
    bool editNotch(int index, double centerHz, double widthHz, bool active) noexcept;
    bool removeNotch(int index) noexcept;
    // Global run flag for the whole database — the equivalent of a Flex
    // tnf_enabled. Individual notches keep their own `active` flag under it.
    bool setNotchesEnabled(bool on) noexcept;
    // The tuned (NCO) frequency notch centres are measured against.
    bool setNotchTuneFrequency(double tuneHz) noexcept;
    [[nodiscard]] int notchCount() const noexcept;
    // processIq() calls whose input overwrote input WDSP's worker had not yet
    // taken (fexchange2 -1 or -3, reported since WDSP 2.2.0). The block still
    // completes, as Ok or Underrun; this is the only record. Any thread.
    [[nodiscard]] std::uint64_t inputOverrunCount() const noexcept
    {
        return m_inputOverruns.load(std::memory_order_relaxed);
    }
    // Reads back what WDSP actually stored at `index`. The width is the width
    // as REQUESTED, not as applied — WDSP keeps the request and widens it when
    // it builds the mask, so this cannot be used to discover that a notch was
    // silently widened. Compare against minimumNotchWidthHz() for that.
    [[nodiscard]] bool notchAt(int index, double* centerHz, double* widthHz,
                               bool* active) const noexcept;
    // The narrowest notch this channel can actually produce, in Hz.
    //
    // Worth checking before offering a width to the operator, because WDSP
    // enforces this floor SILENTLY: the stage runs with auto-increment on, so a
    // narrower request is widened rather than refused, and the only evidence is
    // that the notch eats more of the band than the UI is drawing. The floor is
    // a function of filter length — 200 Hz at 2048 taps, 50 Hz at 8192 — so it
    // moves when Config::filterTaps does.
    [[nodiscard]] double minimumNotchWidthHz() const noexcept;
    // WDSP meter readout in dBFS-relative units. Meter is the RXA meter type
    // (0 = S peak, 1 = S average, 2 = ADC peak, 3 = ADC average, 4 = AGC gain).
    // Read-only and cheap — safe to call from a timer. Returns a large negative
    // value on a transmit channel, which has no RXA meters.
    enum class Meter { SignalPeak = 0, SignalAverage = 1,
                       AdcPeak = 2, AdcAverage = 3, AgcGain = 4 };
    [[nodiscard]] double meter(Meter which) const noexcept;

    // WDSP TXA meter readout for the last block the worker completed, which can
    // be later than processIq()'s return. AlcGain is the WDSP ALC's reduction at
    // that block's end in POSITIVE dB (TX:ALCGAIN is negative). The rest are dB
    // re full scale; AlcPeak/AlcAverage follow the ALC and the modulator.
    // The stage meters read -400 (PK/AV) and 0 (gain) while their stage is
    // off; a running CFC reads CfcGain -800 before its first frame. LevelerGain
    // is NEGATIVE for gain; CfcGain > 0 means bins over the limit, not reduction.
    enum class TxMeter { MicPeak, AlcPeak, AlcAverage, AlcGain, OutputPeak,
                         MicAverage, EqPeak, EqAverage, LevelerPeak, LevelerAverage,
                         LevelerGain, CfcPeak, CfcAverage, CfcGain, CompPeak, CompAverage };
    // What every TxMeter reads before the first block and after
    // discardTransmitData(), which is what an unkey does.
    static constexpr double kTxMeterFlushedDb = -400.0;
    // -infinity on a receive channel, which has no TXA meters. Cheap; like
    // meter(), not to be called concurrently with reconfigure().
    [[nodiscard]] double txMeter(TxMeter which) const noexcept;

    // The TXA voice stages (see TxVoiceStages). One entry: diffs against
    // config().txStages and returns true at once when equal, before the fence
    // and the planner lock. Parameters first, run flags last; CESSB only after
    // the compressor runs, and off before it. Never rebuilds the channel, so a
    // PureSignal correction survives. Refuses a receive channel, an invalid set
    // (txVoiceStagesValid()) and a racing control operation; config() is then
    // unchanged. Control path. Unkeyed only, except the changes listed next: a
    // compressor or CESSB run-flag toggle redesigns bp1/bp2 under csDSP (the
    // worker waits) and steps the sound, the CFC's toggle moves the delay
    // 75 ms, an EQ profile change redesigns its filter on the calling thread
    // (7..16 ms measured), and a phase-rotator corner reallocates its state.
    // Allowed keyed (each a csDSP assignment or a per-bin recompute, no FFTW,
    // no allocation): EQ, leveler and phase-rotator run flags; compressor
    // gain and `bypassed`; leveler maximum gain; CFC precompression, profile
    // gains and post-EQ preamp with the same frequencies. Hl2TxDsp's mid-over
    // release uses only these.
    // A stage once enabled and then disabled keeps state a fresh channel lacks
    // (leveler volts, CESSB max_env, phase-rotator corner) until a discard or rebuild.
    // flush_phrot runs under csDSP only: an async flush after setRunning(false)
    // racing a phase-rotator corner change would touch freed memory (not the HL2's path).
    bool setTxVoiceStages(const TxVoiceStages& stages) noexcept;
    bool setTxPhaseRotator(const TxPhaseRotator& stage) noexcept;
    bool setTxEq(const TxEq& stage) noexcept;
    bool setTxLeveler(const TxLeveler& stage) noexcept;
    bool setTxCfc(const TxCfc& stage) noexcept;
    bool setTxCompressor(const TxCompressor& stage) noexcept;
    // The ranges in TxVoiceStages' comments; scalars are checked whether or not
    // a stage is enabled, band and point counts only when it is.
    [[nodiscard]] static bool txVoiceStagesValid(const TxVoiceStages& stages, int dspRate,
                                                 std::string* error = nullptr) noexcept;
    // nullopt on a receive channel. Takes phrot's own lock; any thread.
    [[nodiscard]] std::optional<TxPhaseRotatorState> txPhaseRotatorState() const noexcept;

    [[nodiscard]] const Config& config() const noexcept { return m_config; }
    [[nodiscard]] std::size_t outputBlockSize() const noexcept;
    // The WDSP channel number this object owns.
    //
    // A PRODUCTION ACCESSOR, despite the alias below. Two log lines read it --
    // Hl2RxDsp::stop and AnanRxDsp's equivalent, both naming the channel in a
    // warning an operator is expected to act on -- and a name ending in
    // ForTest is precisely what a cleanup strips or wraps in an ifdef, which
    // would take those log lines with it. Renamed on #5738 after
    // aethersdr-agent noticed the two non-test callers.
    [[nodiscard]] int channelId() const noexcept { return m_channelId; }

    // Retained so the existing test call sites keep compiling. New code wants
    // channelId(); this spelling says only "a test wrote it first".
    [[nodiscard]] int channelIdForTest() const noexcept { return channelId(); }

    // Tests reach WDSP only through this class: under AETHER_SHARED_CORE
    // libaethercore.so exports none of WDSP's symbols, and a test that links
    // aether_wdsp itself gets a second WDSP copy the core never touches.
    static uint64_t allocationSequenceForTest() noexcept;
    static uint64_t outstandingAllocationsForTest() noexcept;
    // This thread's WDSP allocation count (wdspPortThreadAllocationSequence).
    static uint64_t threadAllocationSequenceForTest() noexcept;
    // Test only, a refusal probe: WDSP's OpenChannelWithExchangeDepth with the
    // prepared-WBFM geometry, under the same lock and setup as open(). A call
    // WDSP would accept (id 0..31 with depth 2..8) would open a channel nothing
    // owns or rebuild a live one, so it returns kOpenProbeWouldOpen without
    // reaching WDSP. Otherwise returns WDSP's result, 0 for its refusal.
    static constexpr int kOpenProbeWouldOpen = -1;
    [[nodiscard]] static int openWithExchangeDepthForTest(int channelId, int exchangeDepth) noexcept;
    // Test only: SetRXAPanelBinaural on an open receive channel (1 = copy 0, L = I, R = Q).
    // An id outside 0..kWdspChannelCount-1 is ignored.
    static void setRxPanelBinauralForTest(int channelId, int binaural) noexcept;
    // Process-global, test only (#5734, hook kept by AetherSDR WDSP patch 20):
    // the DSP worker sleeps this long right after it has released a blocked
    // processIq(). That is the window in which, on WDSP 2.11, the host
    // overwrote the input block the worker had not yet copied out. 0 restores
    // the shipping path.
    static void setWorkerHandoffPauseForTest(unsigned microseconds) noexcept;
    // Process-global, test only: the next open() treats its RXASetNC/TXASetNC
    // as refused, once. validateConfig() admits only lengths WDSP accepts, so
    // nothing else reaches that failure path.
    static void refuseNextFilterLengthForTest() noexcept;
    // Test-only deterministic counterpart: arm the next worker handoff, then
    // acknowledge that one worker is held until explicitly released. Fixtures
    // serialize use, keep other channels idle, and release BEFORE destruction
    // or reconfiguration. The default is inactive; this never holds acquisition.
    static void setWorkerHandoffHoldForTest(bool enabled) noexcept;
    [[nodiscard]] static bool workerHandoffHeldForTest() noexcept;
    // Same serialized-fixture lifetime contract, before output bytes/credit.
    static void setWorkerOutputCopyHoldForTest(bool enabled) noexcept;
    [[nodiscard]] static bool workerOutputCopyHeldForTest() noexcept;
    // Test/control thread only: locks existing exchange/output-count sections. The
    // caller owns this open channel and excludes control/destruction.
    [[nodiscard]] int outputSamplesReadyForTest() const noexcept;
    // After output-count readiness, wait for the last hook and DSP body before
    // arming another hold. Test/control only; NEVER call while a hold is armed.
    void synchronizeWorkerForTest() const noexcept;
    // TXA's own ALC reduction in dB at the last block's end (0 = not acting);
    // NaN on a receive channel.
    [[nodiscard]] double txAlcReductionDbForTest() const noexcept;
    // GetTXACFCOMPDisplayCompression: the TXA CFC's gain reduction in dB at
    // 1025 points from 0 Hz to Nyquist. False (and `out` untouched) on a
    // receive channel or until a new analysis frame is ready.
    [[nodiscard]] bool txCfcDisplayCompressionForTest(std::vector<double>& out) const;
    // ---- PureSignal (TX channels; calcc.c) ---------------------------------
    // Thin wrappers over WDSP's PS API for the Hermes-Lite 2 controller
    // (Hl2PureSignal). None takes the control fence: calcc guards its own state
    // with cs_update, and its API is meant to be called from a GUI thread against a
    // running channel. The caller keeps every call on one thread with the
    // channel's lifetime (the HL2 I/O thread) so none can outlive the channel.
    // All return false on a receive channel.
    struct PureSignalInfo {
        int feedbackLevel = 0;    // info[4]: feedback peak, 256 = hardware peak
        bool feedbackFresh = false; // info[0] bit 0 clear: info[4] measured last attempt
        int calibrationCount = 0; // info[5]: successful calculations
        int attempts = 0;         // info[7]: finished calculations, good or not
        int fileError = 0;        // info[12]: save (bit 0) or restore (bit 1) failed
        bool correcting = false;  // info[14]
        int state = 0;            // info[15]: LRESET .. LTURNON
        double maxTx = 0.0;       // GetPSMaxTX
    };
    // One block of time-aligned pairs: `tx` the TX DAC reference, `rx` the
    // feedback, both interleaved I/Q doubles of `size` complex samples.
    bool pureSignalFeed(int size, double* tx, double* rx) noexcept;
    bool pureSignalControl(bool reset, bool mancal, bool automode, bool turnon) noexcept;
    bool pureSignalMox(bool mox) noexcept;
    bool pureSignalRunCal(bool run) noexcept;
    bool pureSignalConfigure(double hwPeak, int feedbackRateHz, double moxDelaySec,
                             double loopDelaySec, double txDelaySec) noexcept;
    bool pureSignalInfo(PureSignalInfo* out) const noexcept;
    bool pureSignalSave(const char* path) noexcept;
    bool pureSignalRestore(const char* path) noexcept;

    // Test only (#6179, WDSP patch 22): queue PSRestoreCorr(path) on this TX
    // channel's PureSignal correction thread, on the WDSP the core drives.
    void restorePureSignalCorrectionForTest(const char* path) const noexcept;
    // Test only: the next `count` control operations on THIS channel are
    // refused exactly as a racing processIq() callback would refuse them, so
    // a caller's refused-then-converges path can be driven deterministically.
    // 0 (the default) costs one relaxed load per control operation.
    void refuseControlOperationsForTest(unsigned count) noexcept
    {
        m_refuseControlForTest.store(count, std::memory_order_relaxed);
    }

    // Forwards to AetherSDR::fftwPlannerLock() (core/dsp/FftwPlannerLock.h), which
    // owns the mutex and lists its users. Code outside this class should call
    // fftwPlannerLock() directly. Scope width is per call site; allocations belong
    // inside it (#5424).
    [[nodiscard]] static std::unique_lock<std::mutex> fftwSetupLock();

private:
    explicit WdspChannel(int channelId, const Config& config) noexcept;

    static bool validateConfig(const Config& config, std::string* error) noexcept;
    static int wdspMode(Mode mode) noexcept;
    // The panel gain fmRxPanelGain asks for in `mode`.
    static double rxPanelGainFor(const Config& config, Mode mode) noexcept;
    // Pushes the difference between two valid stage sets. Caller holds
    // g_setupMutex and the control fence; transmit channels only.
    void applyTxVoiceStagesLocked(const TxVoiceStages& from, const TxVoiceStages& to) noexcept;
    // CFC's overlap-add needs a power-of-two block well inside its FFT.
    [[nodiscard]] static bool txVoiceStagesFitBlock(const TxVoiceStages& stages,
                                                    std::size_t dspBlockSize) noexcept;
    // Pushes the NBP stage's copy of the shift. WDSP keeps the shift stage and
    // the notch database's idea of the shift as two unrelated values, so a
    // caller that sets one without the other gets notches that sit exactly one
    // shift away from where they were placed.
    void applyNotchShift() noexcept;
    // Writes all three squelch run flags (and the running stage's threshold)
    // for `mode` from m_config's squelch pair. Caller holds g_setupMutex and
    // has checked the channel is a receive channel.
    void applySquelchLocked(Mode mode) noexcept;
    static std::size_t computeOutputBlockSize(const Config& config) noexcept;

    [[nodiscard]] bool open() noexcept;
    void abandonOpenLocked(const char* reason) noexcept;
    void close() noexcept;
    // Create/destroy BOTH blanker stages alongside the channel. Each blanker's
    // id IS the channel id: nob.c and nobII.c each keep their own table of 32,
    // WDSP's channel table is also 32, and this class already owns the
    // allocation and release of that number — so borrowing it gives the objects
    // one lifetime instead of three that can fall out of step. Nothing else in
    // this process may create an ANB or a NOB without going through here.
    //
    // Both are created even though at most one runs, and even when the operator
    // has no blanker on at all: create_nobEXT allocates, and a channel that
    // built its stages lazily would be allocating on a live real-time path the
    // first time someone clicked NB2.
    void openNoiseBlanker() noexcept;
    void closeNoiseBlanker() noexcept;
    bool beginControlOperation() noexcept;
    void endControlOperation() noexcept;

    struct WbfmState;
    std::unique_ptr<WbfmState> m_wbfm;
    std::atomic<int> m_wbfmStereo {-1};
    std::optional<AetherSDR::WfmReceptionDiagnostics> m_wbfmReception;
    int m_channelId = -1;
    Config m_config;
    // Fixed for a given Config; cached at open()/reconfigure() so the real-time
    // processIq() buffer-size check does not repeat a divide every block.
    std::size_t m_outputBlockSize = 0;
    double m_shiftHz = 0.0;
    // setNoiseReduction()'s request; set = a live caller owns NR.
    bool m_liveNrSet = false;
    bool m_liveNrEnabled = false;
    int m_liveNrLevel = 50;
    // setAutoNotch()'s request, held the same way.
    bool m_liveAnfSet = false;
    bool m_liveAnfEnabled = false;
    int m_liveAnfLevel = 50;
    // These two coordinate the real-time processIq() against control-thread
    // operations. The handshake is Dekker-style — each side stores its own flag
    // then reads the other's — which is only correct under sequential
    // consistency, so every access below uses memory_order_seq_cst. Do NOT relax
    // these to acquire/release: acq_rel does not order a store then a load of a
    // different atomic across threads, and both sides could then proceed at once.
    std::atomic<unsigned> m_callbacksInFlight {0};
    std::atomic<bool> m_controlOperation {false};
    bool m_open = false;
    std::atomic<std::uint64_t> m_inputOverruns {0};
    // Why the last open() failed; a static string. create() and reconfigure()
    // report it.
    const char* m_openFailure = "WDSP refused to open the channel";
    // WDSP's channel state, mirrored. Atomic because processIq() consults it on
    // the real-time path to decide whether it owns the output buffer this
    // block, the same way it consults m_nbActive — the control handshake
    // already orders the write, this keeps the read from being a data race.
    std::atomic<bool> m_running {false};
    // Written under m_appliedSquelchMutex (with g_setupMutex already held,
    // always in that order); read under it alone — see appliedSquelch().
    mutable std::mutex m_appliedSquelchMutex;
    AppliedSquelch m_appliedSquelch;
    // m_appliedSquelch.fmRun, readable without the mutex; see fmSquelchGateOpen().
    std::atomic<bool> m_fmSquelchRunning {false};
    std::atomic<unsigned> m_refuseControlForTest {0};
    // setFilterTaps() left WDSP's turn-on ramp at kFilterChangeSlewUpSec; the
    // next setRunning(true) puts Config::muteSlewUpSec back before it starts the
    // channel. Read and written only inside the control fence. The restore is
    // deliberately at the next start, not at the moment the long ramp ends: WDSP reads tslewup only when it arms a
    // ramp, and SetChannelTSlewUp (update_slews) both allocates and rescales
    // a ramp in progress. From processIq() it would allocate on the audio
    // path; from another control call it could land mid-ramp and cut it short.
    // At the next start the channel is stopped, so the long ramp has either
    // finished or been ended by that stop, and the start's flush (patch 7, or
    // the completed turn-off's) resets the slew state before the new ramp.
    // open() builds the channel from Config, so it clears this.
    bool m_filterChangeSlewArmed = false;

    // ── Noise blanker state ───────────────────────────────────────────────
    //
    // m_nbOpen tracks the WDSP-side stages (created for the life of a receive
    // channel whether or not either is running); m_nbActive is what processIq()
    // reads to decide whether to pay for the interleave at all, and m_nbKind
    // which of the two to feed. Separate from m_config, because the stages exist
    // while switched off and the real-time path must not consult m_config across
    // a control-thread write.
    //
    // TWO atomics rather than one enum atomic the real-time path compares
    // against Off: the gate is read every block and the kind only inside it, and
    // keeping the gate a bool leaves the hot check exactly what it was before
    // NB2 existed.
    bool m_nbOpen = false;
    std::atomic<bool> m_nbActive {false};
    std::atomic<NoiseBlanker> m_nbKind {NoiseBlanker::Off};
    // Set on a transmit edge; processIq() skips the stage while it is true so
    // the running average is FROZEN rather than dragged into the mute path's
    // silence. No companion "flush on release" flag: re-seeding the stage on
    // every T->R edge is what this hold exists to avoid, not part of it.
    std::atomic<bool> m_nbHold {false};
    // Both blankers work on WDSP's interleaved-double buffer, in place; processIq()
    // takes separate float planes. These three are the staging buffers for
    // that conversion, sized once in open() so the real-time path never
    // allocates. Blanking has to happen before the channel sees the samples,
    // so there is no way to reuse the caller's buffers — they are const.
    std::vector<double> m_nbInterleaved;
    std::vector<float> m_nbI;
    std::vector<float> m_nbQ;
};

// Mode crosses a thread boundary as a queued Q_ARG (Hl2Backend marshals control
// verbs onto its I/O thread). An unregistered type there does not fail loudly --
// invokeMethod just warns and DROPS the call, which would silently break mode
// switching.
Q_DECLARE_METATYPE(WdspChannel::Mode)
// Same reason, for the same reason it matters: both backends marshal the blanker
// verb onto the thread that owns the DSP object, so an unregistered enum here
// would silently drop every NB and NB2 click instead of failing.
Q_DECLARE_METATYPE(WdspChannel::NoiseBlanker)
Q_DECLARE_METATYPE(WdspChannel::NoiseBlankerFill)
