#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "core/backends/icom/IcomMeters.h"

// Model identity and per-model capability. CI-V 19 00 returns a model ID
// independent of the configurable bus address; the table's civAddress is the
// factory default (equal to the model ID), never the current destination.
// Network Radio Name is display text and cannot select a profile.
// Everything here is a hardware fact. Rows not checked against their own CI-V
// guide say so in `verified`; treat that as a reason for caution, not licence to
// stream. Qt-free; icom_models_test drives it.

namespace AetherSDR::icom {

struct IcomModel {
    std::uint8_t civAddress = 0;
    std::string_view name;

    int receivers = 1;
    int vfos = 2;

    // Speaks the RS-BA1 UDP transport. False means CI-V only — reachable over
    // a local serial port, or over the network via Icom's own RS-BA1 server
    // acting as a front end.
    bool hasNetwork = false;
    bool hasWifi = false;

    bool hasScope = false;
    int scopePoints = 0;
    int scopeMaxAmplitude = 0;
    // Divisions the sweep is split into over USB. Over WLAN it is always 1 —
    // the whole sweep arrives in one packet.
    int scopeDivisionsUsb = 11;

    // 5 on every current model; the IC-905 uses 6 above 10 GHz. A frequency
    // codec written against a hardcoded 5 misaligns by two bytes there and
    // decodes a plausible-looking wrong frequency.
    std::size_t freqBytes = kFreqBytes;

    bool hasTransmit = true;
    double txPowerMaxWatts = 0.0;

    std::uint64_t tuningMinHz = 0;
    std::uint64_t tuningMaxHz = 0;

    // False when the numbers above are cross-referenced but NOT confirmed
    // against this model's own CI-V Reference Guide. Load-bearing: a backend
    // should decline to advertise capabilities it cannot stand behind.
    bool verified = false;

    // Amateur bands as comma-separated BandDefs names (the gateway "bands="
    // vocabulary, validated by parseDeclaredBands()); drives the band BUTTONS (#5041).
    // EMPTY means the built-in HF grid is already right, not "unknown". Declare only
    // where the grid can't express the radio (VHF/UHF), and only within
    // tuningMinHz/tuningMaxHz — icom_family_test pins that containment. Unknown names
    // are dropped at the boundary, so a typo costs a button, never a bogus one.
    std::string_view bands;
    std::string_view market{};  // Explicit regional variant for IC-7110 receive coverage.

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

// Model-specific 1A 05 SET-menu map. Icom does not keep these item numbers or
// enum values stable between radios: the IC-705 calls its network source WLAN
// at value 03, while the IC-7300MK2 calls it LAN at value 05.
struct ModulationProfile {
    int usbLevelItem = -1;
    int accessoryLevelItem = -1;
    int networkLevelItem = -1;
    int dataOffInputItem = -1;
    int dataInputItem = -1;
    std::uint8_t networkOnlyValue = 0;
    // What PC Audio "off" falls back to when there is no captured selection to
    // put back — the hand microphone, which every Icom has. It lives in the
    // table rather than at the call site for the same reason networkOnlyValue
    // does: the enum is model-specific, and a future radio whose MIC is not
    // 0x00 must not silently inherit this one's.
    std::uint8_t micValue = 0;
    std::span<const ModulationInputChoice> choices;
    // Some network radios expose the level of the selected LAN modulation
    // path separately from 14 0B (the physical microphone gain).  When true,
    // the shared Phone level control follows that radio-owned LAN register
    // while LAN is the active modulation source.
    bool phoneLevelFollowsNetworkInput = false;
};

// The two PRs that motivated RFC #4984 expose different UI depths over a
// largely shared CI-V register family. Keep that distinction in the model
// profile: Basic is the IC-705 tone/offset/XFC surface from #5140; Extended is
// the access-selector, separate TX/RX tones and DTCS surface from #5149.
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
};

// Empty when this model's own official CI-V guide has not been checked. A
// caller must not borrow another model's SET-menu map as a fallback.
[[nodiscard]] std::optional<ModulationProfile>
modulationProfileFor(const IcomModel& model);

// SSB TX passband. The seam's setTxFilter(lowHz, highHz) is continuous; an Icom
// has a short list of low edges and of high edges, four stored (low, high) slots
// (WIDE, MID, NAR for voice SSB, one for SSB-DATA), and 16 58 to pick the live
// voice slot (the radio also swaps slots with the speech compressor). Requests
// SNAP both edges and write the slot in circuit; the UI must show the snapped
// pair read back. Per-model: the IC-7300MK2 adds 120/150 Hz low edges and stores
// the slots at different SET-menu items than the IC-705.
struct TxBandwidthProfile {
    // Ascending. Snapping assumes it.
    std::span<const int> lowEdgesHz;
    std::span<const int> highEdgesHz;
    // 1A 05 item numbers, decimal as the guide prints them.
    int wideItem = -1;
    int midItem = -1;
    int narrowItem = -1;
    int dataItem = -1;
};

// Empty for a model whose own guide has not been read. The caller must then
// leave setTxFilter() unimplemented and say so through capabilities rather than
// borrowing another radio's item numbers — writing a TX bandwidth into whatever
// SET item happens to live at that number on an unread model is a silent
// misconfiguration of the transmitter.
[[nodiscard]] std::optional<TxBandwidthProfile>
txBandwidthProfileFor(const IcomModel& model);

// The nearest value in an ascending table. Ties take the LOWER index, which for
// a low edge is the wider passband and for a high edge is the narrower one —
// both the conservative direction for a transmitter.
[[nodiscard]] int nearestEdgeHz(std::span<const int> table, int hz) noexcept;
[[nodiscard]] int edgeIndexFor(std::span<const int> table, int hz) noexcept;

// Look up the model ID payload returned by CI-V 19 00. Unknown IDs return
// nullptr; a configured command address is never an input to this lookup.
[[nodiscard]] const IcomModel* modelForId(std::uint8_t id, std::string_view market = {});

// The hull of every receive envelope modelForId() can return for this ID: the
// base row and each regional variant. A readback is plausible whichever region
// the operator chose, so this, not the selected market, bounds it. It walks
// the same market list as modelForId(), not a named "widest" region.
struct IcomTuningEnvelope {
    std::uint64_t minHz = 0;
    std::uint64_t maxHz = 0;
};
[[nodiscard]] std::optional<IcomTuningEnvelope> regionalTuningEnvelope(std::uint8_t id);

// Canonical profile-name lookup for tools/tests. Never use operator-defined
// RS-BA1 names to identify connected hardware.
[[nodiscard]] const IcomModel* modelForName(std::string_view name);

// Every model in the table.
[[nodiscard]] std::span<const IcomModel> knownModels();

// The safe fallback for a radio we do not recognise.
//
// Deliberately CONSERVATIVE rather than optimistic: no scope, no transmit, one
// receiver. An unknown radio that gets advertised as scope-capable produces a
// panadapter wired to a command the radio may not implement; an unknown radio
// advertised as transmit-capable produces a TX button on something we cannot
// characterise. Both are worse than a reduced feature set, and the operator can
// still tune and listen.
[[nodiscard]] const IcomModel& unknownModel();

// One continuous tuning range. A name identifies an amateur band only if the
// range belongs to that band. A positive power is a documented PA rating.
struct IcomBand {
    std::string_view name;
    std::uint64_t lowHz = 0;
    std::uint64_t highHz = 0;
    double maxWatts = 0.0;
};

// This model's discontinuous band table, or an EMPTY span when tuning is the
// single tuningMinHz..tuningMaxHz interval. Single source of truth for the tune
// guard (supportsFrequency/nearestSupportedFrequency) and the capability
// ceilings (IcomCivBackend::capabilities). Empty also tells the tune path there
// are no holes to refuse.
[[nodiscard]] std::span<const IcomBand> bandsFor(const IcomModel& model) noexcept;

// Rated PA ceiling for the RF deck containing hz. Empty when the model has no
// per-band ratings or hz is outside every documented deck.
[[nodiscard]] std::optional<double> bandRatedPowerWatts(
    const IcomModel& model, std::uint64_t hz) noexcept;

// True when hz lies in a band this model can tune. Unknown models remain
// permissive because they have no verified range to enforce.
[[nodiscard]] bool supportsFrequency(const IcomModel& model,
                                     std::uint64_t hz) noexcept;

// Resolve an arbitrary request to the nearest frequency this model supports.
// Continuous-range and unknown models preserve their existing min/max policy;
// the IC-9700 snaps across the two holes between its three RF decks.
[[nodiscard]] std::uint64_t nearestSupportedFrequency(const IcomModel& model,
                                                      std::uint64_t hz) noexcept;

// Decode the reply to CI-V 0x19 0x00. Returns the model ID, or nullopt
// if this is not that reply.
[[nodiscard]] std::optional<std::uint8_t> parseModelIdReply(const CivFrame& frame);

// The S9 reference this model+frequency combination should use. Band-dependent,
// not model-dependent — see sMeterDbm().
[[nodiscard]] double s9ReferenceFor(std::uint64_t hz) noexcept;

// Model-owned curve for the Po meter. The output domain is declared by the
// profile's MeterCalibrationProfile::powerConversion: normally native watts;
// IC-9700 uniquely supplies relative percent for a below-seam derived estimate.
//
// EMPTY means no evidence-backed curve exists and the caller must report the
// generic relative indication rather than borrowing another radio's curve.
[[nodiscard]] std::span<const CurvePoint> powerCurveFor(const IcomModel& model);

// The front-end stages at the radio-reported frequency, in register order
// (index 0 is OFF). Zero frequency uses the shared stages of a ranged ladder.
// EMPTY means no verified ladder: publish NOTHING rather than borrow another
// radio's (stages are genuinely per-model), so the operator gets no button
// instead of a mislabelled one.
[[nodiscard]] std::span<const std::string_view> preampLabelsFor(
    const IcomModel& model, std::uint64_t frequencyHz = 0);

// The demodulator modes this model offers, in AetherSDR's NEUTRAL vocabulary
// (SliceModel / mode combo strings). EMPTY means no verified table: publish
// NOTHING, leaving the UI on its FlexRadio default. Every entry must ROUND-TRIP
// through modeFromNeutral/modeToNeutral, or the combo jumps on the confirmation
// read (RTTY comes back as DIGL) or silently reverts (SAM is refused).
[[nodiscard]] std::span<const std::string_view> modeListFor(const IcomModel& model);

// True when this model's `mode` is RECEIVE-ONLY — the radio will not transmit in
// it whatever the client asks. Keyed on the neutral name, so it answers the same
// question the mode combo poses.
[[nodiscard]] bool modeIsReceiveOnly(const IcomModel& model, std::string_view neutralMode);

// Attenuator positions. The label is what the operator reads; the dB is what
// goes on the wire (BCD — see cmdSetAttenuator), so the two must not drift.
struct AttenStep {
    std::string_view label;
    int db;
};
[[nodiscard]] std::span<const AttenStep> attenStepsFor(const IcomModel& model);
[[nodiscard]] std::span<const AttenStep> attenStepsFor(const IcomModel& model, std::uint64_t frequencyHz);

// A control family, not a UI capability. ControlSpec rows name one of these so
// the automation registry can report the EFFECTIVE model-specific surface
// rather than claiming every CI-V constant on every Icom.
enum class IcomFeature : std::uint8_t {
    Core,
    Scope,
    VfoMode,
    ModulationInput,
    TxBandwidth,
    CwTextKeyer,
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

// Which Fixed Edges range table (CivCodec.h) a model uses.
enum class ScopeEdgeTable : std::uint8_t { None, Hf, Hf60, Ic705, Ic9700 };

struct ScopeCommandProfile {
    bool center = false;
    bool fixed = false;
    bool scrollCenter = false;
    bool scrollFixed = false;
    bool hasSweepSpeed = false;
    // The Fixed Edges slot (27 16 / 27 1E) AetherSDR owns in Fixed and
    // SCROLL-F; the operator's other slots are never written. 0 = SCROLL-F is
    // not offered. Slot 4 exists from IC-705 firmware 1.20 / IC-9700 1.30;
    // older firmware answers FA to SCROLL-F and keeps Center.
    int dedicatedEdgeSlot = 0;
    ScopeEdgeTable edgeTable = ScopeEdgeTable::None;
    // 27 12/14/15/16/17/19/1A and 27 00 carry 00 MAIN / 01 SUB (IC-9700).
    bool mainSubSelector = false;
};

struct CwTextKeyerProfile {
    int minWpm = 6;
    int maxWpm = 48;
    int maxMessageChars = 30;
};

struct RxAntennaProfile {
    bool selectable = false;
    bool readbackAvailable = false;
};

// Command 29 <receiver> 12 <port> <RX-ANT flag>. A negative SET item
// denotes a fixed connector. An RX-only ANT4 is selected with the flag.
struct AntennaRoutingProfile {
    std::uint8_t portCount;
    std::array<int, 3> connectorItems;
    int rxConnectorItem = -1;
    bool ant4ReceiveOnlyOption = false;
};

// Model-specific GPS and clock command shape. SET-menu item numbers are not
// stable across Icom models, so they belong in the profile rather than in an
// IC-705 address branch at the call site. Feature evidence independently gates
// position and clock support: a future radio may implement only one half.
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
    // Opt into a forward-power face derived from this model's published
    // txPowerMaxWatts even when it has one continuous tuning range. Keep this
    // model-specific: a low-power face must not leak to sibling Icom profiles.
    bool scaleForwardPowerToRatedOutput = false;
    // UI exposure is narrower than wire decoding. Several Icom profiles have
    // an Id calibration, but each model must be approved independently before
    // Radio Vitals offers that instrument.
    bool hasPaCurrentTelemetry = false;
    // Live IC-705 and IC-7300MK2 evidence: SWR/ALC can return an isolated
    // minimum between real keyed samples. Never lend that interpretation to a
    // model whose own meter stream has not demonstrated it.
    bool holdIsolatedTxMinimums = false;
    // True only after this model profile both documents and implements a PA
    // temperature meter. Kept model-specific so one Icom cannot lend an
    // unverified instrument to another merely because they share CI-V.
    bool hasPaTemperatureTelemetry = false;
    double voltageFullScaleVolts = 16.0;
};

// Explicit native-network wake framing. This never grants a model identity or TX.
struct PowerOnProfile {
    std::size_t extraPreambleBytes = 0;
    std::uint8_t controllerAddress = kControllerAddress;
    int readyDelayMs = 1000;
};

// Recovery policy is model capability, not shared Icom scheduler policy.
// RS-BA1 data-start recovery is enabled only with model-specific evidence.
struct CivRecoveryProfile {
    int retryIntervalMs = 1000;
    int maxAttempts = 3;
};

// Model-owned 1A 05 register addresses for radio-authoritative network state.
// These differ across Icom command tables and are absent from the IC-705 guide.
struct NetworkConfigurationProfile {
    int effectiveIpItem = -1;
    int subnetMaskItem = -1;
    int gatewayItem = -1;
    int networkNameItem = -1;
};

// A measured squelch threshold on the model's pan axis, independent of its
// meter calibration. An absent facet keeps the unmeasured legacy mapping.
struct SquelchScaleProfile {
    double offsetDb;
    double dbPerStep;
    std::span<const std::string_view> modes;
};

// The immutable, backend-private capability profile from RFC #4984. IcomModel
// remains transport/identity geometry; every command-table difference lives
// here. Adding a radio is intentionally metadata-first and conservative: code
// migrated to a facet must treat its absence as unsupported and must never
// borrow another model's command shape or calibration.
// Absolute MAIN/SUB addressing (25/26/29), two simultaneous 689-bin scopes.
// SET-menu items are decimal numbers encoded as two BCD bytes on the wire.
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
    // Physical pitch detent; 1 preserves legacy decoding on unverified models.
    int cwPitchStepHz = 1;
    bool hasModeIndependentSquelch = false;
    bool hasCwTune = true;
    // Additional native control readbacks verified for this model.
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
    MeterCalibrationProfile meters{};
    std::optional<SquelchScaleProfile> squelchScale{};
    std::optional<PowerOnProfile> powerOn{};
    // SET > Network item for the native radio's remote power-off policy.
    // Only a live Standby/Shutdown readback permits the power-off command.
    std::optional<int> remoteStandbyItem{};
    std::optional<CivRecoveryProfile> civRecovery{};
    std::optional<MemoryProfile> memory{};
    std::optional<NetworkConfigurationProfile> networkConfiguration{};
    std::span<const std::string_view> preampLabels{};
    // Zero means no frequency restriction on the model ladder.
    std::uint64_t preampTwoStageUpperExclusiveHz = 0;
    std::span<const AttenStep> attenuatorSteps{};
    std::uint64_t attenuatorUpperExclusiveHz = 0;
    std::span<const std::string_view> modes{};
    std::span<const std::string_view> receiveOnlyModes{};
    // 07 D2 operating-band selection, 16 59 SUB on/off and one selectable
    // scope. 25/26 address MAIN's selected/unselected VFOs.
    bool selectedBandDualwatch = false;
    // Decimal 1A 05 item used to distinguish AF speaker audio from a 12 kHz IF.
    std::optional<int> networkAfIfItem{};
    bool hasCompositeSquelch = false;
    bool useMk2CwSpeedTable = false;
    bool needsDelayedRepeaterReadback = false;
    int delayedRepeaterReadbackMs = 250;

    [[nodiscard]] const FeatureEvidence* evidenceFor(IcomFeature feature) const noexcept;
    [[nodiscard]] bool supports(IcomFeature feature) const noexcept;
};

[[nodiscard]] const IcomModelProfile& profileFor(const IcomModel& model) noexcept;
// Negotiation hint only; CI-V identity remains the capability authority.
[[nodiscard]] int preferredRxChannelsForModelHint(std::uint8_t modelId) noexcept;
[[nodiscard]] std::string_view featureName(IcomFeature feature) noexcept;
[[nodiscard]] std::string_view evidenceName(EvidenceKind evidence) noexcept;

}  // namespace AetherSDR::icom
