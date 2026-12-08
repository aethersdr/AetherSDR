#pragma once

#include "core/backends/hl2/Hl2TxAlc.h"
#include "core/dsp/WdspChannel.h"
#include "core/backends/hl2/Hl2TxLevelPolicy.h"
#include "core/TxCoordinator.h"

#include <QElapsedTimer>
#include <QObject>

#include <complex>
#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include "core/backends/TxAudioSource.h"

class QTimer;

namespace AetherSDR::hl2 {

class Hl2TxDsp : public QObject {
    Q_OBJECT

public:
    explicit Hl2TxDsp(QObject* parent = nullptr);
    ~Hl2TxDsp() override;

    struct Config {
        int inputSampleRateHz = 24000;
        int outputSampleRateHz = 48000;
        int dspBlockSize = 256;
        WdspChannel::Mode mode = WdspChannel::Mode::Usb;
        double filterLowHz = 300.0;
        double filterHighHz = 2700.0;
        double amCarrierLevel = kTxAmCarrierLevel;
        double fmDeviationHz = kTxFmDeviationHz;

        bool alcEnabled = true;
        double alcTargetPeak = 0.95;
        double alcReleaseSec = 0.500;
    };

    Q_INVOKABLE bool configure(const Config& config, std::string* error = nullptr);
    Q_INVOKABLE void setMode(WdspChannel::Mode mode);
    Q_INVOKABLE void setFilter(double lowHz, double highHz);
    Q_INVOKABLE void setMicGain(double linear);
    [[nodiscard]] double micGain() const noexcept { return m_micGain; }

    [[nodiscard]] const Config& config() const noexcept { return m_config; }
    [[nodiscard]] bool isConfigured() const noexcept { return m_configured; }
    void invalidateConfiguration() noexcept { m_configured = false; }
    [[nodiscard]] double alcGainDb() const noexcept;

    [[nodiscard]] static const char* modulatorName() noexcept;

    [[nodiscard]] static std::pair<double, double>
    txaPassband(WdspChannel::Mode mode, double lowHz, double highHz) noexcept;

    [[nodiscard]] int wdspChannelId() const noexcept;
    [[nodiscard]] const WdspChannel::Config* channelConfig() const noexcept;
    [[nodiscard]] WdspChannel* pureSignalChannel() noexcept;
    [[nodiscard]] unsigned long long modulatorGeneration() const noexcept { return m_modulatorGeneration; }

#if AETHER_HL2_TX_TXA
    [[nodiscard]] static WdspChannel::Config modulatorChannelConfig(const Config& config);

    static constexpr double kTxMuteDelayUpSec = 0.0;

    static constexpr int kTxFilterTaps = 2048;

    [[nodiscard]] static constexpr bool txMinimumPhaseFor(WdspChannel::Mode mode) noexcept
    {
        return mode == WdspChannel::Mode::Usb || mode == WdspChannel::Mode::Lsb;
    }
#endif

    static constexpr std::size_t kExchangeStallSamples = 512;

    [[nodiscard]] unsigned long long modulatorFaultBlocks() const noexcept;
    [[nodiscard]] unsigned long long modulatorBlocks() const noexcept;
    [[nodiscard]] unsigned long long modulatorStallDrops() const noexcept;

    void setOutputReadyProbeForTest(std::function<bool(bool channelReady)> probe);

public slots:
    void processAudioBlock(const std::vector<float>& mono,
                           TxAudioSource source,
                           const TxCoordinator::Context& context);
    void reset();

signals:
    void iqReady(const std::vector<std::complex<float>>& iq,
                  const AetherSDR::TxCoordinator::Context& context);
    void micPeak(float dbfs);
    void alcGain(float db);
    void alcPeak(float dbfs);
    void filterLevels(float inDbfs, float outDbfs);
    void micGainChanged(double linear);

private:
    bool buildModulator(std::string* error);
    void applyModeAndFilter();
    void modulate(std::span<const float> audio);
    void resetModulatorState();

    Config m_config;
    TxCoordinator::Context m_txContext;
    bool m_configured = false;
    double m_micGain = 1.0;
    TxAudioSource m_lastSource = TxAudioSource::Microphone;
    bool m_sourceChangeWarned = false;
    int m_upsample = 2;
    Hl2TxAlc m_alc;
    unsigned long long m_modulatorGeneration = 0;

    std::vector<float> m_inBuffer;
    std::vector<float> m_levelled;
    std::vector<std::complex<float>> m_iq;

    void noteFilterOutput(const std::vector<std::complex<float>>& iq);
    float m_filterInPeak = 0.0f;
    float m_filterOutPeak = 0.0f;
    std::size_t m_filterWindowSamples = 0;
    unsigned long long m_filterWindowFaultMark = 0;

#if AETHER_HL2_TX_TXA
    std::unique_ptr<WdspChannel> m_channel;
    bool m_modulatorRunning = false;
    std::vector<float> m_zeroQ;
    std::vector<float> m_outI;
    std::vector<float> m_outQ;
    unsigned long long m_txBlocks = 0;
    unsigned long long m_txFaultBlocks = 0;

    void exchangeDueBlocks();
    void onExchangeTimer();
    void noteFault(const char* why);
    bool channelOutputReady();
    qint64 exchangeStallNs() const noexcept;
    std::vector<float> m_exchangePending;
    QTimer* m_exchangeTimer = nullptr;
    QElapsedTimer m_headWait;
    unsigned long long m_txStallDrops = 0;
    static constexpr std::size_t kPendingWarnSamples = 2048;
    bool m_pendingWarned = false;
    std::function<bool(bool)> m_outputReadyProbe;
#else
    static constexpr std::size_t kTaps = 255;

    bool isLowerSideband() const;

    std::vector<float> m_bandpass;
    std::vector<float> m_hilbert;
    std::vector<float> m_hist;
    std::size_t m_histPos = 0;
#endif
};

}
