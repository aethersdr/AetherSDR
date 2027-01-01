#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "core/backends/icom/IcomMeters.h"

namespace AetherSDR::icom {

struct IcomModel {
    std::uint8_t civAddress = 0;
    std::string_view name;

    int receivers = 1;
    int vfos = 2;

    bool hasNetwork = false;
    bool hasWifi = false;

    bool hasScope = false;
    int scopePoints = 0;
    int scopeMaxAmplitude = 0;
    int scopeDivisionsUsb = 11;

    std::size_t freqBytes = kFreqBytes;

    bool hasTransmit = true;
    double txPowerMaxWatts = 0.0;

    std::uint64_t tuningMinHz = 0;
    std::uint64_t tuningMaxHz = 0;

    bool verified = false;

    std::string_view bands;
    std::string_view market{};

    [[nodiscard]] bool isKnown() const noexcept { return civAddress != 0; }
};

enum ModulationSource : unsigned {
    ModSourceNone      = 0,
    ModSourceMic       = 1U << 0,
    ModSourceUsb       = 1U << 1,
    ModSourceAccessory = 1U << 2,
    ModSourceNetwork   = 1U << 3,
};

struct ModulationInputChoice {
    std::uint8_t value = 0;
    std::string_view label;
    unsigned sources = ModSourceNone;
};

struct ModulationProfile {
    int usbLevelItem = -1;
    int accessoryLevelItem = -1;
    int networkLevelItem = -1;
    int dataOffInputItem = -1;
    int dataInputItem = -1;
    std::uint8_t networkOnlyValue = 0;
    std::uint8_t micValue = 0;
    std::span<const ModulationInputChoice> choices;
    bool phoneLevelFollowsNetworkInput = false;
};

enum class FmRepeaterDialect : std::uint8_t {
    None,
    Basic,
    Extended,
};

struct FmRepeaterProfile {
    FmRepeaterDialect dialect = FmRepeaterDialect::None;
    std::span<const std::string_view> accessModes;
    bool hasDuplex = false;
    bool hasTxCtcss = false;
    bool hasRxCtcss = false;
    bool hasDtcs = false;
    bool hasXfc = false;
    bool hasTxFrequencyReadback = false;
    // With split off, the 0F read answers 0F 11 or 0F 12 while DUP is on and
    // 0F 00 once DUP is off, so 0F 00 is simplex from the first reply.
    // Captured on an IC-9700, Main CPU 1.50 (#8151). Set it only for a model
    // whose reply has been captured on a radio; any other takes 0F 00 as
    // simplex only after reporting a shift in the same session.
    bool duplexOffReadsSplitOff = false;
};

[[nodiscard]] std::optional<ModulationProfile>
modulationProfileFor(const IcomModel& model);

struct TxBandwidthProfile {
    std::span<const int> lowEdgesHz;
    std::span<const int> highEdgesHz;
    int wideItem = -1;
    int midItem = -1;
    int narrowItem = -1;
    int dataItem = -1;
};

[[nodiscard]] std::optional<TxBandwidthProfile>
txBandwidthProfileFor(const IcomModel& model);

[[nodiscard]] int nearestEdgeHz(std::span<const int> table, int hz) noexcept;
[[nodiscard]] int edgeIndexFor(std::span<const int> table, int hz) noexcept;

[[nodiscard]] const IcomModel* modelForId(std::uint8_t id, std::string_view market = {});

struct IcomTuningEnvelope {
    std::uint64_t minHz = 0;
    std::uint64_t maxHz = 0;
};
[[nodiscard]] std::optional<IcomTuningEnvelope> regionalTuningEnvelope(std::uint8_t id);

[[nodiscard]] const IcomModel* modelForName(std::string_view name);

[[nodiscard]] std::span<const IcomModel> knownModels();

[[nodiscard]] const IcomModel& unknownModel();

struct IcomBand {
    std::string_view name;
    std::uint64_t lowHz = 0;
    std::uint64_t highHz = 0;
    double maxWatts = 0.0;
};

[[nodiscard]] std::span<const IcomBand> bandsFor(const IcomModel& model) noexcept;

[[nodiscard]] std::optional<double> bandRatedPowerWatts(
    const IcomModel& model, std::uint64_t hz) noexcept;

[[nodiscard]] bool supportsFrequency(const IcomModel& model,
                                     std::uint64_t hz) noexcept;

[[nodiscard]] std::uint64_t nearestSupportedFrequency(const IcomModel& model,
                                                      std::uint64_t hz) noexcept;

[[nodiscard]] std::optional<std::uint8_t> parseModelIdReply(const CivFrame& frame);

[[nodiscard]] double s9ReferenceFor(std::uint64_t hz) noexcept;

[[nodiscard]] std::span<const CurvePoint> powerCurveFor(const IcomModel& model);

[[nodiscard]] std::span<const std::string_view> preampLabelsFor(
    const IcomModel& model, std::uint64_t frequencyHz = 0);

[[nodiscard]] std::span<const std::string_view> modeListFor(const IcomModel& model);

[[nodiscard]] bool modeIsReceiveOnly(const IcomModel& model, std::string_view neutralMode);

struct AttenStep {
    std::string_view label;
    int db;
};
[[nodiscard]] std::span<const AttenStep> attenStepsFor(const IcomModel& model);
[[nodiscard]] std::span<const AttenStep> attenStepsFor(const IcomModel& model, std::uint64_t frequencyHz);

enum class IcomFeature : std::uint8_t {
    Core,
    Scope,
    VfoMode,
    ModulationInput,
    TxBandwidth,
    CwTextKeyer,
    CwKeyerControls,
    RxAntenna,
    FmRepeaterBasic,
    FmRepeaterExtended,
    FmRepeaterExtendedReadback,
    FmRepeaterCtcssRx,
    TxFrequencyCheck,
    DialLock,
    CivDataRestart,
    GpsPosition,
    GpsTimeConfiguration,
    MemoryChannels,
    AntennaTuner,
    SelectedBandDualwatch,
    AntennaRouting,
    DigitalPredistortion,
};

enum class MemoryDialect : std::uint8_t {
    Ic705,
    Ic7300Mk2,
    Ic9700,
    Ic7851,
};

struct MemoryProfile {
    MemoryDialect dialect;
    int firstGroup = -1;
    int lastGroup = -1;
    int firstChannel = 1;
    int lastChannel = 99;
    bool requiresGroupSelection = false;
    std::string_view groupColumnTitle = "Group";
};

enum class EvidenceKind : std::uint8_t {
    None,
    CrossReferenced,
    OfficialGuide,
    LiveHardware,
    OfficialGuideAndLiveHardware,
};

struct FeatureEvidence {
    IcomFeature feature = IcomFeature::Core;
    EvidenceKind evidence = EvidenceKind::None;
    std::string_view source;
};

struct SetMenuProfile {
    int voxDelayItem = -1;
    int civTransceiveItem = -1;
};

enum class ScopeEdgeTable : std::uint8_t { None, Hf, Hf60, Ic705, Ic9700 };

struct ScopeCommandProfile {
    bool center = false;
    bool fixed = false;
    bool scrollCenter = false;
    bool scrollFixed = false;
    bool hasSweepSpeed = false;
    int dedicatedEdgeSlot = 0;
    ScopeEdgeTable edgeTable = ScopeEdgeTable::None;
    bool mainSubSelector = false;
};

struct CwTextKeyerProfile {
    int minWpm = 6;
    int maxWpm = 48;
    int maxMessageChars = 30;
    int memoryKeyerSlots = 8;
};

struct RxAntennaProfile {
    bool selectable = false;
    bool readbackAvailable = false;
};

struct AntennaRoutingProfile {
    std::uint8_t portCount;
    std::array<int, 3> connectorItems;
    int rxConnectorItem = -1;
    bool ant4ReceiveOnlyOption = false;
};

struct GpsProfile {
    int ntpEnabledItem = -1;
    int ntpServerItem = -1;
    int timeCorrectItem = -1;
    bool hasNtpAccess = false;
};

struct MeterCalibrationProfile {
    enum class PowerConversion : std::uint8_t {
        NativeWatts,
        RelativePercentOfBandRating,
    };

    MeterCalibration calibration = MeterCalibration::Uncalibrated;
    double currentFullScaleAmps = 4.0;
    PowerConversion powerConversion = PowerConversion::NativeWatts;
    bool scaleForwardPowerToRatedOutput = false;
    bool hasPaCurrentTelemetry = false;
    bool holdIsolatedTxMinimums = false;
    bool hasPaTemperatureTelemetry = false;
    double voltageFullScaleVolts = 16.0;
};

struct PowerOnProfile {
    std::size_t extraPreambleBytes = 0;
    std::uint8_t controllerAddress = kControllerAddress;
    int readyDelayMs = 1000;
};

struct CivRecoveryProfile {
    int retryIntervalMs = 1000;
    int maxAttempts = 3;
};

struct NetworkConfigurationProfile {
    int effectiveIpItem = -1;
    int subnetMaskItem = -1;
    int gatewayItem = -1;
    int networkNameItem = -1;
};

struct SquelchScaleProfile {
    double offsetDb;
    double dbPerStep;
    std::span<const std::string_view> modes;
};

struct DualReceiverProfile {
    int lanOutputItem = -1;
    std::array<int, 3> dataInputItems{};
    double scopeSpanDb = 100.0;
    double referenceMinDb = -30.0;
    double referenceMaxDb = 10.0;
    bool adcOverflowRead = true;
};

struct IcomModelProfile {
    bool supportedBringup = false;
    bool hasGpsHardware = false;
    int cwPitchStepHz = 1;
    bool hasModeIndependentSquelch = false;
    bool hasCwTune = true;
    bool pollCwSquelchAndTxBandwidth = false;
    int speechProcessorLevelMaximum = 2;
    std::string_view speechProcessorLabel = "PROC";
    std::string_view guideRevision{};
    std::span<const FeatureEvidence> features{};

    std::span<const IcomBand> bands{};
    std::optional<ModulationProfile> modulation{};
    std::optional<DualReceiverProfile> dualReceiver{};
    std::optional<TxBandwidthProfile> txBandwidth{};
    std::optional<FmRepeaterProfile> fmRepeater{};
    std::optional<CwTextKeyerProfile> cwTextKeyer{};
    std::optional<RxAntennaProfile> rxAntenna{};
    std::optional<AntennaRoutingProfile> antennaRouting{};
    std::optional<GpsProfile> gps{};
    SetMenuProfile setMenu{};
    ScopeCommandProfile scope{};
    double scopeFloorMarginDb = 0.0;
    MeterCalibrationProfile meters{};
    std::optional<SquelchScaleProfile> squelchScale{};
    std::optional<PowerOnProfile> powerOn{};
    std::optional<int> remoteStandbyItem{};
    std::optional<CivRecoveryProfile> civRecovery{};
    std::optional<MemoryProfile> memory{};
    std::optional<NetworkConfigurationProfile> networkConfiguration{};
    std::span<const std::string_view> preampLabels{};
    std::uint64_t preampTwoStageUpperExclusiveHz = 0;
    std::span<const AttenStep> attenuatorSteps{};
    std::uint64_t attenuatorUpperExclusiveHz = 0;
    std::span<const std::string_view> modes{};
    std::span<const std::string_view> receiveOnlyModes{};
    bool selectedBandDualwatch = false;
    std::optional<int> networkAfIfItem{};
    bool hasCompositeSquelch = false;
    bool useMk2CwSpeedTable = false;
    bool needsDelayedRepeaterReadback = false;
    int delayedRepeaterReadbackMs = 250;

    [[nodiscard]] const FeatureEvidence* evidenceFor(IcomFeature feature) const noexcept;
    [[nodiscard]] bool supports(IcomFeature feature) const noexcept;
};

[[nodiscard]] const IcomModelProfile& profileFor(const IcomModel& model) noexcept;
[[nodiscard]] int preferredRxChannelsForModelHint(std::uint8_t modelId) noexcept;
[[nodiscard]] std::string_view featureName(IcomFeature feature) noexcept;
[[nodiscard]] std::string_view evidenceName(EvidenceKind evidence) noexcept;

}
