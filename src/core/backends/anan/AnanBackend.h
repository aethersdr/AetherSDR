#pragma once

#include "core/backends/IRadioBackend.h"
#include "core/backends/ReconnectBusyProbe.h"
#include "core/backends/anan/AnanRxDsp.h"
#include "core/backends/anan/AnanSliceAudio.h"
#include "core/ReceiverAudioMixer.h"
#include "core/Resampler.h"
#include "core/backends/anan/AnanDroopCalibrator.h"
#include "core/backends/anan/AnanReceiverRoutes.h"
#include "core/backends/anan/P2Client.h"
#include "core/dsp/WdspSMeter.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <array>
#include <memory>
#include <utility>
#include <vector>

namespace AetherSDR::anan {

class AnanBackend : public IRadioBackend {
    Q_OBJECT

public:
    [[nodiscard]] QVariantMap droopStatus() const;

    explicit AnanBackend(QObject* parent = nullptr);
    ~AnanBackend() override;

    RadioCapabilities capabilities() const override;
    bool ownsRxAudio() const override { return true; }

    void applyRestoredState(const RestoredRadioState& state) override;
    RestoredRadioState currentOperatingState() const override;
    void connectRadio(const RadioConnectRequest& request) override;
    void disconnectRadio() override;
    bool isConnected() const override { return m_connected; }

    void setSliceFrequency(int sliceId, double hz) override;
    void setSliceMode(int sliceId, const QString& requested) override;
    void setSliceFilter(int sliceId, int lowHz, int highHz) override;
    void setSliceAgc(int sliceId, const QString& mode, int thresholdDb) override;
    void requestSliceAgc(int sliceId, const SliceAgcRequest& request) override;
    void setSliceNoiseBlanker(int sliceId, AetherSDR::NoiseBlankerKind kind,
                              int level, AetherSDR::NoiseBlankerFill fill) override;
    ReceiveDispatch requestSliceDsp(int sliceId, const SliceDspRequest& request) override;
    ReceiveDispatch requestSliceControl(int sliceId, const SliceControlRequest& request) override;
    ReceiveDispatch requestRadioSpeakerAudio(bool on) override;
    void setSliceRit(int sliceId, bool on, int hz);
    ReceiveDispatch requestSliceAudio(int sliceId, const SliceAudioRequest& request) override;

    void setSliceAudioMute(int sliceId, bool mute) override;
    void setSliceAudioGain(int sliceId, int gainPercent) override;
    void setSliceAudioPan(int sliceId, int panPercent) override;

    bool createPanadapter() override;
    bool removePanadapter(const QString& panId) override;
    ReceiveDispatch requestPanLifecycle(const PanLifecycleRequest& request,
                                        const PanLifecycleCompletion& completion = {},
                                        const RadioControlFence& current = {}) override;
    void setActiveSlice(int sliceId) override;

    void setLineoutGain(int percent) override;
    void setLineoutMute(bool mute) override;
    void setPanCenter(const QString& panId, double hz, PanCenterIntent intent) override;
    void setPanBandwidth(const QString& panId, double hz) override;
    void setPanFrameRate(const QString& panId, int fps) override;
    void setPanRfGain(const QString& panId, int gainDb) override;
    void setPanAverage(const QString& panId, int average) override;
    void setPanWeightedAverage(const QString& panId, bool on) override;
    void setPanPixelWidth(const QString& panId, int pixels) override;
    void setCwPitch(int hz) override;
    void setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void invokeExtension(const QString& ns, const QString& verb,
                         quint64 requestId, const QVariant& arg = {}) override;
    [[nodiscard]] LinkStats linkStats() const override;

    [[nodiscard]] static WdspChannel::Mode modeFromString(const QString& mode) noexcept;

    [[nodiscard]] static std::pair<int, int> defaultPassbandForMode(const QString& mode) noexcept;

    [[nodiscard]] static bool isKnownModeString(const QString& mode) noexcept;

    [[nodiscard]] static const QStringList& publishedModeStrings() noexcept;
    [[nodiscard]] static bool isOfferedModeString(const QString& mode) noexcept;

    [[nodiscard]] static QString canonicalOfferedMode(const QString& mode) noexcept;

    static constexpr double kFirstConnectFrequencyHz = 14'175'000.0;
    static constexpr const char* kFirstConnectMode = "USB";

    [[nodiscard]] static bool isRestorableFrequencyHz(double hz) noexcept;

    static constexpr qint64 kHeadlessTuneMinHz = 10'000;
    static constexpr qint64 kHeadlessTuneMaxHz = 61'430'000;
    static_assert(0 < kHeadlessTuneMinHz && kHeadlessTuneMinHz <= kHeadlessTuneMaxHz
                      && kHeadlessTuneMaxHz < static_cast<qint64>(kDspClockHz) / 2,
                  "headless tuning bounds must sit inside (0, Nyquist)");

    static constexpr int kMaxRitOffsetHz = 9'999;

    static constexpr int kDefaultNrLevel = 50;

    [[nodiscard]] static double cwBfoOffsetHz(const QString& mode, int pitchHz) noexcept;

    [[nodiscard]] static double detectorShiftHz(const QString& mode, int pitchHz,
                                                bool ritEnabled, int ritOffsetHz) noexcept
    {
        return (ritEnabled ? static_cast<double>(ritOffsetHz) : 0.0)
               - cwBfoOffsetHz(mode, pitchHz);
    }

    [[nodiscard]] static int nearestDdc0RateKsps(int requestedKsps) noexcept;

    static constexpr double kAgcKnobMinDb = -20.0;
    static constexpr double kAgcKnobDbPerStep = 1.4;
    [[nodiscard]] static constexpr double agcKnobDb(int level) noexcept
    {
        return kAgcKnobMinDb + kAgcKnobDbPerStep * std::clamp(level, 0, 100);
    }
    static constexpr int kDefaultAgcThreshold = 71;
    static constexpr int kDefaultAgcOffLevel = 29;

    [[nodiscard]] int agcModeForTest() const noexcept { return rx1().agcMode; }
    [[nodiscard]] double agcMaxGainDbForTest() const noexcept { return agcKnobDb(rx1().agcThreshold); }
    [[nodiscard]] double agcFixedGainDbForTest() const noexcept { return agcKnobDb(rx1().agcOffLevel); }
    [[nodiscard]] AnanRxDsp::Config liveRxConfigForTest() const
    {
        AnanRxDsp::Config config;
        applyLiveRxState(rx1(), config);
        return config;
    }
    [[nodiscard]] int attenuationDbForTest() const noexcept { return attenuationDbForAdc(rx1().adc); }
    [[nodiscard]] bool noiseBlankerOnForTest() const noexcept
    {
        return rx1().nbKind != AetherSDR::NoiseBlankerKind::Off;
    }
    [[nodiscard]] AetherSDR::NoiseBlankerKind noiseBlankerKindForTest() const noexcept
    {
        return rx1().nbKind;
    }
    [[nodiscard]] int noiseBlankerLevelForTest() const noexcept { return rx1().nbLevel; }
    [[nodiscard]] AetherSDR::NoiseBlankerFill noiseBlankerFillForTest() const noexcept
    {
        return rx1().nbFill;
    }
    [[nodiscard]] QString modeForTest() const { return rx1().mode; }
    [[nodiscard]] std::pair<bool, int> ritForTest() const noexcept
    {
        return {rx1().ritEnabled, rx1().ritOffsetHz};
    }
    [[nodiscard]] std::pair<bool, int> noiseReductionForTest() const noexcept
    {
        return {rx1().nrEnabled, rx1().nrLevel};
    }
    [[nodiscard]] std::pair<int, int> filterForTest() const noexcept
    {
        return {rx1().filterLowHz, rx1().filterHighHz};
    }
    [[nodiscard]] P2Client::Params sessionParamsForTest() const { return sessionParams(); }
    [[nodiscard]] int lineoutGainPercentForTest() const noexcept { return m_lineoutGainPercent; }
    [[nodiscard]] bool lineoutMutedForTest() const noexcept { return m_lineoutMuted; }
    [[nodiscard]] double restoredFrequencyHzForTest() const noexcept { return m_restoredFreqHz; }
    [[nodiscard]] QString restoredModeForTest() const { return m_restoredMode; }
    void feedMeterForTest(float dbfs) { onDspMeter(0, dbfs); }
    [[nodiscard]] double sMeterDbmForTest() const noexcept { return rx1().sMeter.value(); }

private:
    friend class AnanBusyProbeTestAccess;
    friend class AnanNoiseBlankerTestAccess;
    friend class AnanLinkStatsTestAccess;
    friend class AnanSupplyRailTestAccess;
    friend class AnanReceiverTestAccess;

    struct Receiver {
        int index = 0;
        ReceiverRoute route;
        bool open = false;
        quint64 openBuild = 0;
        bool reopenFailed = false;
        int adc = 0;
        QString panId;
        AnanRxDsp* dsp = nullptr;
        int rateKsps = 48;
        AnanRxDsp::Config pendingDspConfig;
        int panPoints = static_cast<int>(kDroopCorrectionFftSize);
        QString mode = QStringLiteral("USB");
        int filterLowHz = 100;
        int filterHighHz = 2900;
        double freqHz = 0.0;
        bool tuneDirty = false;
        int agcMode = 3;
        int agcThreshold = kDefaultAgcThreshold;
        int agcOffLevel = kDefaultAgcOffLevel;
        AetherSDR::NoiseBlankerKind nbKind = AetherSDR::NoiseBlankerKind::Off;
        int nbLevel = 50;
        AetherSDR::NoiseBlankerFill nbFill = AetherSDR::kDefaultNoiseBlankerFill;
        bool nrEnabled = false;
        int nrLevel = kDefaultNrLevel;
        bool ritEnabled = false;
        int ritOffsetHz = 0;
        bool audioMuted = false;
        int audioGainPercent = 100;
        int audioPanPercent = 50;
        SMeterSmoother sMeter;
    };
    std::array<Receiver, kReceiverRoutes.size()> m_receivers;
    [[nodiscard]] Receiver& rx1() noexcept { return m_receivers.front(); }
    [[nodiscard]] const Receiver& rx1() const noexcept { return m_receivers.front(); }
    [[nodiscard]] Receiver* receiverForSlice(int sliceId) noexcept;
    [[nodiscard]] Receiver* receiverForPan(const QString& panId) noexcept;

    int m_activeReceiver = 0;
    int m_openingReceiver = -1;
    quint64 m_nextOpenBuild = 0;
    [[nodiscard]] bool rebuildingChain() const noexcept
    {
        return m_rateChanging || m_openingReceiver >= 0;
    }
    struct HeldPanCreate {
        RadioControlFence current;
        PanLifecycleCompletion completion;
    };
    HeldPanCreate m_heldPanCreate;
    void openHeldPanadapter();
    void resumeAfterRebuild();

    void openReceiver(Receiver& rx);
    void finishReceiverOpen(int index, quint64 build, bool ok, const QString& error);
    void closeReceiver(Receiver& rx);
    void sendActiveDdcs(const Receiver* opened = nullptr);
    void prepareDspConfig(Receiver& rx);
    using DspBuildDone = void (AnanBackend::*)(int, quint64, bool, const QString&);
    void startDspBuild(const Receiver& rx, quint64 token, DspBuildDone done);
    void emitPanLimits(const Receiver& rx);
    [[nodiscard]] static int levelMeterIndex(int receiver) noexcept
    {
        return receiver == 0 ? 1 : 2 + receiver;
    }
    [[nodiscard]] static QString levelMeterId(int receiver);
    void defineLevelMeter(const Receiver& rx);

    [[nodiscard]] static QJsonObject receiverEntryJson(const Receiver& rx);
    static void restoreRitAndNr(Receiver& rx, const QJsonObject& entry);

    static constexpr std::size_t kSpeakerMixMaxLagFrames = 2400;
    ReceiverAudioMixer m_speakerMix{kSpeakerMixMaxLagFrames};
    [[nodiscard]] int attenuationDbForAdc(int adc) const noexcept
    {
        return adc == 1 ? m_pendingParams.adc1AttenuationDb
                        : m_pendingParams.adc0AttenuationDb;
    }
    [[nodiscard]] P2Client::Params sessionParams() const;

    void connectReceiverOutputs(int index);

    void beginDspSetup();
    void startConnect(const RadioConnectRequest& request);
    void finishBusyProbe(std::optional<bool> streaming);
    ReconnectBusyProbe* m_busyProbe = nullptr;
    RadioConnectRequest m_busyProbeRequest;
    bool m_busyWarned = false;
    void finishDspSetup(int index, quint64 generation, bool ok, const QString& error);
    int m_dspSetupPending = 0;
    QString m_dspSetupError;
    void startP2ClientSession(quint64 generation);
    P2Client::Params m_pendingParams;
    void emitSliceState(const Receiver& rx);
    void emitPanState(const Receiver& rx);
    void emitSliceState();
    void emitPanState();

    void sendSpeakerAudioToRadio(const QByteArray& stereoFloat);
    void resetSpeakerResamplers();
    void defineMeters();
    void onLinkCounters(const P2Client::LinkCounters& counters);
    P2Client::LinkCounters m_linkCounters;
    bool m_linkCountersSeen = false;
    quint64 m_lastSnapshotRxBytes = 0;
    void onDspMeter(int receiver, float dbfs);
    void onSupplyRailCounts(int counts);
    void onSupplyRailCountsAt(int counts, qint64 nowMs);
    static constexpr qint64 kSupplyRailWindowMs = 1000;
    void resetSupplyRailWindow();
    QElapsedTimer m_supplyRailClock;
    qint64 m_supplyRailWindowStartMs = -1;
    qint64 m_supplyRailCountSum = 0;
    int m_supplyRailSamples = 0;
    void scheduleTuneApply();
    void applyTuneToRadioAndPan();
    void beginRateChange(int receiverIndex, int newRateKsps);
    void finishRateChange(int receiverIndex, quint64 generation, bool ok,
                          const QString& error);

    [[nodiscard]] QString persistDroopTables(
        const QMap<int, anan::DroopCorrectionTable>& tables);
    void retryPendingRateChange();
    [[nodiscard]] double cwBfoHz(const Receiver& rx) const noexcept
    {
        return cwBfoOffsetHz(rx.mode, m_cwPitchHz);
    }
    void applyLiveRxState(const Receiver& rx, AnanRxDsp::Config& config) const;
    void pushModeFilterShift(const Receiver& rx);

    QThread* m_ioThread = nullptr;
    P2Client* m_client = nullptr;
    QThread* m_dspBuildThread = nullptr;
    QObject* m_dspBuildContext = nullptr;
    bool m_connected = false;
    quint64 m_connectGeneration = 0;

    bool m_discoveryInfoReceived = false;
    quint8 m_discoveredBoardId = 0;
    quint8 m_discoveredFirmwareVer = 0;
    quint8 m_discoveredNumDdc = 0;

    static constexpr int kTuneThrottleMs = 33;
    QTimer* m_tuneThrottleTimer = nullptr;
    bool m_tunePendingApply = false;

    int m_pendingBandwidthKsps = 0;
    int m_pendingBandwidthReceiver = 0;
    bool m_rateChanging = false;
    static constexpr int kRateChangeAudioSettleMs = 300;
    static constexpr int kRateChangeConnectTimeoutMs = 6000;
    static constexpr int kRateChangeLiveSettleMs = 250;

    static constexpr int kRateChangeResendMs[] = {60, 140};

    int m_cwPitchHz = 600;
    double m_restoredFreqHz = 0.0;
    QString m_restoredMode;

    bool m_speakerAudioEnabled = false;
    static constexpr int kDefaultLineoutGainPercent = 50;
    int m_lineoutGainPercent = kDefaultLineoutGainPercent;
    bool m_lineoutMuted = false;
    std::unique_ptr<Resampler> m_speakerResampleL;
    std::unique_ptr<Resampler> m_speakerResampleR;
    std::vector<float> m_speakerSrcL;
    std::vector<float> m_speakerSrcR;
    QByteArray m_speakerOutL;
    QByteArray m_speakerOutR;
    std::vector<qint16> m_speakerInterleaved;

    QString m_radioSerial;
    AnanDroopCalibrator m_droopCalibrator;
    QString m_droopMessage;
    int m_droopPercent = 0;
    void publishDroopStatus();
    QString applyDroopTables(const QMap<int, DroopCorrectionTable>& tables);

    int m_preRateChangeKsps = 0;
};

}
