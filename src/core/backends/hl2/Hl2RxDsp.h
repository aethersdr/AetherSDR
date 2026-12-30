#pragma once

#include "core/dsp/WdspSMeter.h"

#include <QElapsedTimer>
#include <QObject>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <vector>

#include "core/backends/SquelchGate.h"
#include "core/backends/hl2/Hl2AdcPairing.h"
#include "core/backends/hl2/Hl2Spectrum.h"
#include "core/dsp/WdspChannel.h"
#include "core/dsp/WdspProcessTally.h"
#include "core/dsp/WdspUnmuteFade.h"

namespace AetherSDR::hl2 {

class Hl2RxDsp : public QObject {
    Q_OBJECT

public:
    explicit Hl2RxDsp(QObject* parent = nullptr);
    ~Hl2RxDsp() override;

    static constexpr int kWdspDspSampleRateHz = 48000;

    static constexpr int kRxFilterTaps = 8192;
    static constexpr double kMinNotchWidthHz =
        1600.0 / (static_cast<double>(kRxFilterTaps) / 256.0)
        * (static_cast<double>(kWdspDspSampleRateHz) / 48000.0);
    static_assert(kMinNotchWidthHz <= 50.0,
                  "RX filter taps no longer allow a 50 Hz notch; the width "
                  "presets in the TNF menu assume one.");

    [[nodiscard]] static constexpr bool rxMinimumPhaseFor(WdspChannel::Mode mode) noexcept
    {
        return mode != WdspChannel::Mode::Cwl && mode != WdspChannel::Mode::Cwu;
    }

    static constexpr double kRxPanelGain = 1.0;

    static constexpr int kRxShortFilterTaps = 4096;
    static constexpr double kRxShortTapsMinWidthHz = 100.0;
    static constexpr double kRxTapsHysteresisHz = 20.0;
    [[nodiscard]] static constexpr int rxFilterTapsFor(WdspChannel::Mode mode, double lowHz,
                                                       double highHz, int notchCount,
                                                       int currentTaps = 0) noexcept
    {
        if (rxMinimumPhaseFor(mode) || notchCount > 0)
            return kRxFilterTaps;
        const double width = highHz >= lowHz ? highHz - lowHz : lowHz - highHz;
        const bool shortening = currentTaps <= 0 || currentTaps > kRxShortFilterTaps;
        const double needed = kRxShortTapsMinWidthHz
                              + (shortening && currentTaps > 0 ? kRxTapsHysteresisHz : 0.0);
        return width >= needed ? kRxShortFilterTaps : kRxFilterTaps;
    }

    struct Config {
        int inputSampleRateHz = 48000;
        int audioSampleRateHz = 24000;
        int dspBlockSize = 1024;
        int fftSize = 1024;
        WdspChannel::Mode mode = WdspChannel::Mode::Usb;
        double filterLowHz = 150.0;
        double filterHighHz = 3000.0;
        int agcMode = 3;
        double maximumAgcGainDb = 39.0;
        bool blockForOutput = false;
    };

    Q_INVOKABLE bool configure(const Config& config, std::string* error = nullptr);

    struct RebuildResult {
        std::unique_ptr<WdspChannel> channel;
        std::unique_ptr<Hl2Spectrum> spectrum;
        std::size_t outputBlockSize = 0;
        Config built;
        WdspChannel::NoiseBlanker builtNbKind = WdspChannel::NoiseBlanker::Off;
        int builtNbLevel = 50;
        WdspChannel::NoiseBlankerFill builtNbFill =
            WdspChannel::NoiseBlankerFill::Zero;
        std::string error;
    };

    [[nodiscard]] static RebuildResult buildChannel(
        const Config& config, WdspChannel::NoiseBlanker noiseBlanker,
        int noiseBlankerLevel, WdspChannel::NoiseBlankerFill noiseBlankerFill);

    Q_INVOKABLE void beginRebuild(const Config& config);

    Q_INVOKABLE void abandonRebuild();

    bool installRebuiltChannel(RebuildResult result);

    Q_INVOKABLE void setMode(WdspChannel::Mode mode);
    Q_INVOKABLE void setFilter(double lowHz, double highHz);
    Q_INVOKABLE void setAgc(int agcMode, double maximumGainDb);
    Q_INVOKABLE void setShift(double shiftHz);
    Q_INVOKABLE void setSpectrumRateFps(int fps);

    Q_INVOKABLE void setSpectrumAverageMs(int ms);
    Q_INVOKABLE void setSpectrumLogAverage(bool on);
    Q_INVOKABLE void dropSpectrumAverage();
    Q_INVOKABLE void setSpectrumTransmitting(bool on, int releaseHoldMs);
    Q_INVOKABLE void restartSpectrumDc();
    [[nodiscard]] bool spectrumTransmitting() const noexcept { return m_spectrumTransmitting; }
    [[nodiscard]] double spectrumAverageMsApplied() const noexcept
    {
        return m_spectrum ? m_spectrum->averageTimeMs() : -1.0;
    }
    [[nodiscard]] bool spectrumLogAverageApplied() const noexcept
    {
        return m_spectrum && m_spectrum->logAverage();
    }
    [[nodiscard]] bool spectrumDcKeyedApplied() const noexcept
    {
        return m_spectrum && m_spectrum->dcKeyed();
    }
    [[nodiscard]] bool spectrumDcTransmittingApplied() const noexcept
    {
        return m_spectrum && m_spectrum->dcTransmitting();
    }

    Q_INVOKABLE void setNoiseBlanker(WdspChannel::NoiseBlanker kind, int level,
                                     WdspChannel::NoiseBlankerFill fill);
    Q_INVOKABLE void setSquelch(bool on, int level, double levelOffsetDb);
    [[nodiscard]] bool squelchPending() const noexcept { return m_squelchPending; }
    [[nodiscard]] bool squelchEnabled() const noexcept { return m_squelchOn; }
    [[nodiscard]] int squelchLevel() const noexcept { return m_squelchLevel; }
    [[nodiscard]] double squelchLevelOffsetDb() const noexcept { return m_squelchOffsetDb; }
    [[nodiscard]] std::optional<WdspChannel::AppliedSquelch> appliedSquelch() const
    {
        if (!m_channel)
            return std::nullopt;
        return m_channel->appliedSquelch();
    }

    [[nodiscard]] bool noiseBlankerEnabled() const
    {
        return m_nbKind != WdspChannel::NoiseBlanker::Off;
    }
    [[nodiscard]] WdspChannel::NoiseBlanker noiseBlankerKind() const { return m_nbKind; }
    [[nodiscard]] int noiseBlankerLevel() const { return m_nbLevel; }
    [[nodiscard]] WdspChannel::NoiseBlankerFill noiseBlankerFill() const
    {
        return m_nbFill;
    }
    [[nodiscard]] bool appliedNoiseBlankerEnabled() const
    {
        return appliedNoiseBlankerKind() != WdspChannel::NoiseBlanker::Off;
    }
    [[nodiscard]] WdspChannel::NoiseBlanker appliedNoiseBlankerKind() const
    {
        return m_nbAppliedKind.load(std::memory_order_relaxed);
    }
    [[nodiscard]] int appliedNoiseBlankerLevel() const
    {
        return m_nbAppliedLevel.load(std::memory_order_relaxed);
    }
    [[nodiscard]] WdspChannel::NoiseBlankerFill appliedNoiseBlankerFill() const
    {
        return m_nbAppliedFill.load(std::memory_order_relaxed);
    }

    static constexpr double kAgcFixedGainDbPerUnit = 0.6;
    static constexpr int kDefaultAgcOffLevel = 10;
    static constexpr double kDefaultAgcFixedGainDb = 10.0;
    [[nodiscard]] static double agcFixedGainDbForOffLevel(int level) noexcept
    {
        return kDefaultAgcFixedGainDb
               + static_cast<double>(std::clamp(level, 0, 100) - kDefaultAgcOffLevel)
                     * kAgcFixedGainDbPerUnit;
    }
    Q_INVOKABLE void setAgcOffLevel(int level);
    [[nodiscard]] int agcOffLevel() const noexcept { return m_agcOffLevel; }

    static constexpr double kApfWidestBandwidthHz = 200.0;
    static constexpr double kApfGain = 2.0;
    static constexpr int kDefaultApfLevel = 50;
    [[nodiscard]] static double apfBandwidthHzForLevel(int level) noexcept
    {
        const double units = static_cast<double>(std::clamp(level, 0, 100));
        return kApfWidestBandwidthHz * std::pow(2.0, -units / 50.0);
    }
    [[nodiscard]] static constexpr bool isCwMode(WdspChannel::Mode mode) noexcept
    {
        return mode == WdspChannel::Mode::Cwl || mode == WdspChannel::Mode::Cwu;
    }
    Q_INVOKABLE void setApf(bool on, int level, double centerHz);
    [[nodiscard]] bool apfRequested() const noexcept { return m_apfOn; }
    [[nodiscard]] int apfLevel() const noexcept { return m_apfLevel; }
    [[nodiscard]] double apfCenterHz() const noexcept { return m_apfCenterHz; }
    [[nodiscard]] bool apfInCircuit() const noexcept
    {
        return m_apfOn && isCwMode(m_config.mode);
    }

    static constexpr int kDefaultNrLevel = 50;
    static constexpr int kDefaultAnfLevel = 50;
    [[nodiscard]] static constexpr bool noiseReductionRunsIn(WdspChannel::Mode mode) noexcept
    {
        return mode != WdspChannel::Mode::Fm && mode != WdspChannel::Mode::Wbfm
            && mode != WdspChannel::Mode::Drm;
    }
    [[nodiscard]] static constexpr bool autoNotchRunsIn(WdspChannel::Mode mode) noexcept
    {
        return mode == WdspChannel::Mode::Lsb || mode == WdspChannel::Mode::Usb
            || mode == WdspChannel::Mode::Dsb || mode == WdspChannel::Mode::Am
            || mode == WdspChannel::Mode::Sam;
    }
    Q_INVOKABLE void setNoiseReduction(bool on, int level);
    Q_INVOKABLE void setAutoNotch(bool on, int level);
    [[nodiscard]] bool noiseReductionRequested() const noexcept { return m_nrOn; }
    [[nodiscard]] int noiseReductionLevel() const noexcept { return m_nrLevel; }
    [[nodiscard]] bool noiseReductionInCircuit() const noexcept
    {
        return m_nrOn && noiseReductionRunsIn(m_config.mode);
    }
    [[nodiscard]] bool autoNotchRequested() const noexcept { return m_anfOn; }
    [[nodiscard]] int autoNotchLevel() const noexcept { return m_anfLevel; }
    [[nodiscard]] bool autoNotchInCircuit() const noexcept
    {
        return m_anfOn && autoNotchRunsIn(m_config.mode);
    }
    [[nodiscard]] bool noiseReductionApplied() const noexcept { return m_nrApplied; }
    [[nodiscard]] bool autoNotchApplied() const noexcept { return m_anfApplied; }
    [[nodiscard]] int noiseReductionDeliveries() const noexcept { return m_nrDeliveries; }
    [[nodiscard]] int autoNotchDeliveries() const noexcept { return m_anfDeliveries; }

    [[nodiscard]] std::optional<double> adcPeakDbfs() const
    {
        const float v = m_adcPeakDbfs.load(std::memory_order_relaxed);
        if (!std::isfinite(v)) {
            return std::nullopt;
        }
        return static_cast<double>(v);
    }
    [[nodiscard]] std::int64_t adcPeakObservedAtNs() const noexcept
    {
        return m_adcPeakAtNs.load(std::memory_order_relaxed);
    }

    [[nodiscard]] WdspProcessTally::Counts processTally() const noexcept
    {
        return m_processTally.snapshot();
    }

    [[nodiscard]] quint64 spectrumGapDiscards() const noexcept
    {
        return m_spectrumGapDiscards.load(std::memory_order_relaxed);
    }

    // Input blocks discarded unexchanged because the WDSP worker stayed behind
    // for longer than kMaxHeldInputMs of input (#8057).
    [[nodiscard]] quint64 heldInputDrops() const noexcept
    {
        return m_heldInputDrops.load(std::memory_order_relaxed);
    }
    // Input samples received but not yet handed to the channel.
    [[nodiscard]] std::size_t pendingInputSamples() const noexcept { return m_iqBuffer.size(); }

    Q_INVOKABLE void addNotch(int index, double centerHz, double widthHz, bool active);
    Q_INVOKABLE void editNotch(int index, double centerHz, double widthHz, bool active);
    Q_INVOKABLE void removeNotch(int index);
    Q_INVOKABLE void clearNotches();
    Q_INVOKABLE void setNotchesEnabled(bool on);
    Q_INVOKABLE void setNotchTuneFrequency(double tuneHz);

    [[nodiscard]] int notchCount() const;
    [[nodiscard]] int wdspNotchCount() const;
    [[nodiscard]] int rxFilterTapsInForce() const;
    [[nodiscard]] double minimumNotchWidthInForceHz() const;
    void setRefuseFilterTapsChangesForTest(bool on) noexcept { m_refuseFilterTapsForTest = on; }

    Q_INVOKABLE void setAudioMuted(bool muted);
    [[nodiscard]] bool isAudioMuted() const noexcept { return m_audioMuted; }
    [[nodiscard]] bool isConfigured() const noexcept { return m_channel != nullptr; }

    [[nodiscard]] const WdspChannel::Config* channelConfig() const noexcept
    {
        return m_channel ? &m_channel->config() : nullptr;
    }
    void refuseChannelControlForTest(unsigned count) noexcept
    {
        if (m_channel)
            m_channel->refuseControlOperationsForTest(count);
    }
    [[nodiscard]] std::size_t channelOutputBlockSize() const noexcept
    {
        return m_channel ? m_channel->outputBlockSize() : 0;
    }

    [[nodiscard]] int wdspChannelId() const noexcept
    {
        return m_channel ? m_channel->channelId() : -1;
    }

    struct DcBlocker {
        float r = 0.0f;
        float x1 = 0.0f;
        float y1 = 0.0f;

        [[nodiscard]] float process(float x) noexcept
        {
            if (!(r > 0.0f))
                return x;
            float y = x - x1 + r * y1;
            if (!(std::fabs(y) > 1e-20f))
                y = 0.0f;
            x1 = x;
            y1 = y;
            return y;
        }

        void reset() noexcept { x1 = 0.0f; y1 = 0.0f; }
    };

    static constexpr double kDcBlockerCornerHz = 20.0;

    [[nodiscard]] static float dcBlockerPole(double cornerHz,
                                             double sampleRateHz) noexcept
    {
        return static_cast<float>(
            std::exp(-2.0 * std::numbers::pi * cornerHz / sampleRateHz));
    }

public slots:
    void processIqBlock(const std::vector<std::complex<float>>& iq);

    void onSequenceGap();

public:
    void setIqTap(bool on) { m_iqTap.store(on, std::memory_order_relaxed); }
    static constexpr std::size_t kIqTapPairs = 2048;
    // A non-blocking channel exchanges a block only when its output is ready;
    // the rest waits, at most this much input, oldest discarded beyond it.
    static constexpr int kMaxHeldInputMs = 50;

signals:
    void audioReady(const std::vector<float>& stereoPcm);
    void spectrumReady(const std::vector<float>& binsDbfs);
    void meterUpdate(float dbfs);
    void squelchGateChanged(AetherSDR::SquelchGateState state);
    void iqReady(const std::vector<float>& interleavedIq);

private:
    friend struct Hl2SpectrumRateTestAccess;

    void applyMinimumPhaseForMode();
    bool applyFilterTaps(int notchCount, int hysteresisFromTaps = 0);
    void pushSquelchToChannel();
    void applyApf();
    void applyNoiseReduction();
    void applyAutoNotch();
    void applyAgcOffLevel();
    bool processSpectrumBlock(const std::vector<std::complex<float>>& iq,
                              std::optional<qint64> pacedTimeMs);

    // Clock is m_spectrumClock in production; tests pass a virtual clock with
    // the same isValid()/start()/elapsed() shape.
    template <typename Clock>
    void paceSpectrum(const std::vector<std::complex<float>>& iq, Clock& clock)
    {
        std::optional<qint64> pacedTimeMs;
        if (m_spectrumIntervalMs > 0) {
            if (clock.isValid()) {
                pacedTimeMs = clock.elapsed();
            } else {
                clock.start();
                m_lastSpectrumMs = 0;
            }
        }
        if (processSpectrumBlock(iq, pacedTimeMs) && clock.isValid()) {
            m_lastSpectrumMs = clock.elapsed();
        }
    }

    void installChannel(RebuildResult result);
    void armMeterSettle();

    [[nodiscard]] bool canPushToChannel() const noexcept
    {
        return m_channel && (m_installing || m_rebuildsInFlight == 0);
    }
    int m_rebuildsInFlight = 0;
    bool m_installing = false;

    std::unique_ptr<WdspChannel> m_channel;
    std::unique_ptr<Hl2Spectrum> m_spectrum;
    double m_shiftHz = 0.0;
    int m_spectrumAverageMs = 0;
    bool m_spectrumLogAverage = false;
    WdspChannel::NoiseBlanker m_nbKind = WdspChannel::NoiseBlanker::Off;
    int  m_nbLevel = 50;
    bool m_squelchOn = false;
    int  m_squelchLevel = 20;
    double m_squelchOffsetDb = 0.0;
    bool m_squelchPending = false;
    SquelchGateReporter m_gateReporter;
    WdspChannel::NoiseBlankerFill m_nbFill = WdspChannel::NoiseBlankerFill::Zero;
    std::atomic<WdspChannel::NoiseBlanker> m_nbAppliedKind
        {WdspChannel::NoiseBlanker::Off};
    std::atomic<int>  m_nbAppliedLevel {50};
    std::atomic<WdspChannel::NoiseBlankerFill> m_nbAppliedFill
        {WdspChannel::NoiseBlankerFill::Zero};
    int m_agcOffLevel = kDefaultAgcOffLevel;
    bool m_apfOn = false;
    int m_apfLevel = kDefaultApfLevel;
    double m_apfCenterHz = 600.0;
    bool m_nrOn = false;
    int m_nrLevel = kDefaultNrLevel;
    bool m_anfOn = false;
    int m_anfLevel = kDefaultAnfLevel;
    bool m_nrApplied = false;
    bool m_anfApplied = false;
    int m_nrDeliveries = 0;
    int m_anfDeliveries = 0;
    std::atomic<float> m_adcPeakDbfs {std::numeric_limits<float>::quiet_NaN()};
    std::atomic<std::int64_t> m_adcPeakAtNs {0};
    std::atomic<quint64> m_spectrumGapDiscards {0};
    std::atomic<quint64> m_heldInputDrops {0};
    Config m_config;

    struct Notch {
        double centerHz = 0.0;
        double widthHz = 0.0;
        bool active = true;
    };
    std::vector<Notch> m_notches;
    bool m_refuseFilterTapsForTest = false;
    bool m_notchesEnabled = true;
    double m_notchTuneHz = 0.0;

    WdspProcessTally m_processTally;

    bool m_audioMuted = false;
    WdspUnmuteFade m_unmuteFade;
    bool m_spectrumTransmitting = false;
    WdspSMeterTap m_meterTap;
    int m_spectrumIntervalMs = 0;
    QElapsedTimer m_spectrumClock;
    qint64 m_lastSpectrumMs = 0;
    std::vector<std::complex<float>> m_iqBuffer;
    std::vector<std::complex<float>> m_conjugated;
    std::atomic<bool> m_iqTap{false};
    std::vector<float> m_iqTapOut;
    std::vector<float> m_i, m_q;
    std::vector<float> m_left, m_right;
    DcBlocker m_dcBlockL, m_dcBlockR;
    std::vector<float> m_stereo;
    std::vector<float> m_bins;
};

}
