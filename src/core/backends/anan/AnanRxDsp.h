#pragma once

#include "core/PcmFrame.h"
#include "core/dsp/WdspSMeter.h"

#include <QElapsedTimer>
#include <QObject>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <memory>
#include <numbers>
#include <vector>

#include "core/backends/anan/AnanDroopCorrection.h"
#include "core/backends/anan/P2Protocol.h"
#include "core/backends/anan/AnanPanAnalyzer.h"
#include "core/dsp/WdspChannel.h"
#include "core/dsp/WdspProcessTally.h"
#include "core/dsp/WdspUnmuteFade.h"

#include <QMap>

namespace AetherSDR::anan {

class AnanRxDsp : public QObject {
    Q_OBJECT

public:
    explicit AnanRxDsp(QObject* parent = nullptr);
    ~AnanRxDsp() override;

    static constexpr int kWdspDspSampleRateHz = 48000;
    static constexpr double kFmRxPanelGain = 1.0;

    struct Config {
        int inputSampleRateHz = 48000;
        int audioSampleRateHz = 24000;
        int dspBlockSize = 1024;
        int panPoints = 1024;
        int spectrumFps = 25;
        int spectrumAverageMs = 0;
        bool spectrumLogAverage = true;
        WdspChannel::Mode mode = WdspChannel::Mode::Usb;
        double filterLowHz = 150.0;
        double filterHighHz = 3000.0;
        int agcMode = 3;
        double maximumAgcGainDb = 39.0;
        double agcFixedGainDb = 10.0;
        bool blockForOutput = false;
        WdspChannel::NoiseBlanker noiseBlanker = WdspChannel::NoiseBlanker::Off;
        int noiseBlankerLevel = 50;
        WdspChannel::NoiseBlankerFill noiseBlankerFill =
            WdspChannel::NoiseBlankerFill::Zero;
        bool noiseReduction = false;
        int noiseReductionLevel = 50;
    };

    Q_INVOKABLE bool configure(const Config& config, std::string* error = nullptr);

    struct RebuildResult {
        std::unique_ptr<WdspChannel> channel;
        std::unique_ptr<AnanPanAnalyzer> analyzer;
        std::size_t outputBlockSize = 0;
        int inputSampleRateHz = 0;
        std::string error;
    };

    [[nodiscard]] static RebuildResult buildChannel(const Config& config);

    Q_INVOKABLE void beginInitialBuild(const Config& config);

    Q_INVOKABLE void beginRebuild();

    bool installRebuiltChannel(RebuildResult result);

    Q_INVOKABLE void setMode(WdspChannel::Mode mode);
    Q_INVOKABLE void setFilter(double lowHz, double highHz);
    Q_INVOKABLE void setAgc(int agcMode, double maximumGainDb);
    Q_INVOKABLE void setAgcFixedGain(double fixedGainDb);
    Q_INVOKABLE void setShift(double shiftHz);
    Q_INVOKABLE void setNoiseReduction(bool enabled, int level);
    Q_INVOKABLE void setNoiseBlanker(WdspChannel::NoiseBlanker kind, int level,
                                     WdspChannel::NoiseBlankerFill fill);
    struct NoiseBlankerState {
        bool hasChain = false;
        WdspChannel::NoiseBlanker kind = WdspChannel::NoiseBlanker::Off;
        int level = 0;
        WdspChannel::NoiseBlankerFill fill = WdspChannel::NoiseBlankerFill::Zero;
        [[nodiscard]] bool on() const noexcept
        {
            return kind != WdspChannel::NoiseBlanker::Off;
        }
    };
    [[nodiscard]] NoiseBlankerState noiseBlankerState() const noexcept
    {
        const int state = m_nbAppliedState.load(std::memory_order_relaxed);
        if (state < 0) {
            return {};
        }
        return {true,
                static_cast<WdspChannel::NoiseBlanker>(
                    (state / kNbLevelStride) % kNbKindStride),
                state % kNbLevelStride,
                static_cast<WdspChannel::NoiseBlankerFill>(
                    state / (kNbLevelStride * kNbKindStride))};
    }
    Q_INVOKABLE void setSpectrumRateFps(int fps);
    Q_INVOKABLE void setSpectrumAverageMs(int ms);
    Q_INVOKABLE void setSpectrumLogAverage(bool on);
    Q_INVOKABLE void setPanPoints(int points);

    Q_INVOKABLE void setDroopCorrectionTable(int rateKsps, const std::vector<float>& table);

    Q_INVOKABLE void setDroopCorrectionBypassed(bool bypassed);
    [[nodiscard]] bool droopCorrectionBypassed() const noexcept { return m_droopBypassed; }

    Q_INVOKABLE void clearDroopCorrectionTables();

    [[nodiscard]] const WdspChannel* channelForTest() const noexcept { return m_channel.get(); }

    [[nodiscard]] WdspProcessTally::Counts processTally() const noexcept
    {
        return m_processTally.snapshot();
    }

    Q_INVOKABLE void setAudioMuted(bool muted);
    [[nodiscard]] bool isConfigured() const noexcept { return m_channel != nullptr; }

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

    [[nodiscard]] quint64 spectrumGapDiscards() const noexcept
    {
        return m_spectrumGapDiscards.load(std::memory_order_relaxed);
    }

public slots:
    void processIqBlock(const std::vector<std::complex<float>>& iq);

    void onSequenceGap();

signals:
    void pcmReady(const AetherSDR::PcmFrame& frame);
    void audioReady(const std::vector<float>& stereoPcm);
    void spectrumReady(const std::vector<float>& binsDbfs);
    void meterUpdate(float dbfs);

private:
    void publishNoiseBlankerState();
    static constexpr int kNbLevelStride = 128;
    static constexpr int kNbKindStride = 8;
    std::atomic<int> m_nbAppliedState{-1};
    PcmProducer m_pcmProducer;
    bool spectrumFrameDue();

    void installChannel(RebuildResult result);

    std::atomic<quint64> m_spectrumGapDiscards {0};
    std::unique_ptr<WdspChannel> m_channel;
    std::unique_ptr<AnanPanAnalyzer> m_analyzer;
    double m_shiftHz = 0.0;
    Config m_config;
    bool m_rebuildInFlight = false;

    WdspProcessTally m_processTally;

    bool m_audioMuted = false;
    WdspUnmuteFade m_unmuteFade;
    WdspSMeterTap m_meterTap;
    void armMeterSettle() noexcept
    {
        m_meterTap.arm(m_config.inputSampleRateHz, m_config.dspBlockSize,
                       kWdspDspSampleRateHz);
    }
    int m_spectrumIntervalMs = 0;
    QElapsedTimer m_spectrumClock;
    qint64 m_lastSpectrumMs = 0;

    std::vector<std::complex<float>> m_iqBuffer;
    std::vector<float> m_i, m_q;
    std::vector<float> m_left, m_right;
    DcBlocker m_dcBlockL, m_dcBlockR;
    std::vector<float> m_stereo;
    std::vector<float> m_bins;

    QMap<int, DroopCorrectionTable> m_droopTables;
    bool m_droopBypassed = false;
    [[nodiscard]] const DroopCorrectionTable& droopTableForRate(int rateKsps) const noexcept;
};

}
