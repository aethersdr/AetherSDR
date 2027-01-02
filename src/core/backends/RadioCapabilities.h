#pragma once
#include "RadioSetupControl.h"
#include "SessionControlRequest.h"
#include "CwReceiveControl.h"
#include "SpotRequest.h"
#include "FileTransferRequest.h"
#include "WaveformRequest.h"
#include "DigitalVoiceControl.h"
#include "PanControlRequest.h"
#include "SlicePresetRequest.h"
#include "CwTextRequest.h"
#include "PanDisplayRequest.h"
#include "PanLifecycleRequest.h"
#include "AudioControlRequest.h"
#include "ReceiveCommand.h"

#include <QFlags>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QVariantMap>
#include <optional>

#include "core/backends/SquelchLevelScale.h"
#include "core/backends/DspParameterReset.h"
#include "core/backends/DspParameter.h"

namespace AetherSDR {

// Radio-owned TUNE RCA output suppression, independently persisted per band.
struct TuneOutputSuppressionControl {
    enum class Scope { PerBand };
    Scope scope = Scope::PerBand;
    int maximumBandId = 255;
};

struct TxPowerBand {
    double lowHz = 0.0;
    double highHz = 0.0;
    double maxWatts = 0.0;
};

// The transmit output is chosen on its own (#4954). Engaged, it moves only on an
// explicit TX antenna choice: hamlib set_ant writes the RX antenna alone and a
// band-stack recall leaves it. Absent, both write it as before.
struct IndependentTxAntenna {
    // TX antenna tokens with no forward-power detector behind them (HL2: RF1).
    // On these the TX applet labels its power and SWR gauges "not measured"
    // rather than presenting about 0 W as a reading. Empty: every output is
    // measured.
    QStringList unmeteredOutputs;
    bool operator==(const IndependentTxAntenna&) const = default;
};

// A backend-declared native band. The canonical name remains the model/UI key;
// the limits let clients present hardware-specific coverage without guessing
// from a family/model string or overloading a transmit-power capability.
struct DeclaredBandRange {
    QString name;
    double lowHz = 0.0;
    double highHz = 0.0;

    bool operator==(const DeclaredBandRange&) const = default;
};

// Frequency observations describe the state owned by the backend, not a
// promise that a queued hardware/DSP write has completed. Zero bounds mean
// this backend has not established a range for the headless control method.
struct SliceFrequencyControl {
    enum class Authority { Unknown, Radio, Engine };
    Authority authority{Authority::Unknown};
    qint64 minimumHz{0};
    qint64 maximumHz{0};
};

// Optional per-feature records (#5262 M2). Absence means no headless verb;
// neither UI ranges nor an inherited no-op establish support. Authority is
// configuration provenance, never hardware acknowledgement/DSP completion.
struct ReceiveModeControl {
    SliceFrequencyControl::Authority authority{SliceFrequencyControl::Authority::Unknown};
    QStringList modes;
};
struct ReceiveFilterMode {
    QString mode;
    int minimumLowHz{0};
    int maximumLowHz{0};
    int minimumHighHz{0};
    int maximumHighHz{0};
    int minimumWidthHz{0};
    int maximumWidthHz{0};
};
struct ReceiveFilterControl {
    SliceFrequencyControl::Authority authority{SliceFrequencyControl::Authority::Unknown};
    QList<ReceiveFilterMode> modes;
    int rttyToneMarginHz{0};
};
// Supported host receive signal controls and their qualified mode family.
// An absent record preserves existing radio-side capability semantics.
struct ReceiveDspControl {
    enum class Feature { Agc, Nb, Nr, Anf, ManualNotch, Apf, Rit };
    QStringList modes;
    QList<Feature> features;
    // An entry narrows a declared feature to a subset of the qualified modes.
    // An absent entry uses all modes; an empty entry disables that feature.
    QMap<Feature, QStringList> featureModes;
    // Headless admission provenance for slice.setAgcThreshold/NoiseBlanker/
    // NoiseReduction/Rit. Unknown keeps the record GUI-only: aetherd refuses.
    // Last, so existing positional initializers keep their meaning.
    SliceFrequencyControl::Authority authority{SliceFrequencyControl::Authority::Unknown};
    // Largest |RIT offset| slice.setRit admits; 0 = RIT is not offered headless.
    int maximumRitOffsetHz = 0;
    bool supports(Feature feature, const QString& mode) const
    {
        const auto restriction = featureModes.constFind(feature);
        return features.contains(feature) && modes.contains(mode)
            && (restriction == featureModes.cend() || restriction.value().contains(mode));
    }
};

// Session-wide receive BFO pitch, dispatched through setCwPitch and reported
// through TransmitDelta::cwPitch. Presence grants no transmit or microphone path;
// the model's pitch is bypassed only under ReceiveControlPolicy::Confirmed.
struct ReceiveCwPitchControl {
    SliceFrequencyControl::Authority authority{SliceFrequencyControl::Authority::Unknown};
    int minimumHz = 100;
    int maximumHz = 6000;
    int stepHz = 10;
};
struct ReceiveAudioControl {
    SliceFrequencyControl::Authority authority{SliceFrequencyControl::Authority::Unknown};
    // Both gain (0..100) and mute must act on the shared slice's RX audio.
};
// Desktop requestSliceAudio fields, including local monitor controls.
// Independent of the daemon's gain-and-mute receiveAudioControl contract.
struct SliceAudioControl {
    QSet<SliceAudioRequest::Field> fields;
    bool supports(SliceAudioRequest::Field field) const { return fields.contains(field); }
};
// radioSession.setRadioSpeaker: the receiver's audio played on the radio's own speaker
// (a radio with one, fed from this host), dispatched through requestRadioSpeakerAudio()
// and reported through radioSpeakerAudioReported().
struct RadioSpeakerControl {
    SliceFrequencyControl::Authority authority{SliceFrequencyControl::Authority::Unknown};
};
// panadapter.setRfGain: setPanRfGain()'s range in dB, reported back through
// panRfGainChanged. A backend whose stage is an attenuator declares it negated.
struct ReceivePanRfGainControl {
    SliceFrequencyControl::Authority authority{SliceFrequencyControl::Authority::Unknown};
    int minimumDb = 0;
    int maximumDb = 0;
    int stepDb = 1;
};
// Typed pre-monitor sliceAudioFrameReady export; grants no TX, IQ or control verb.
struct ReceiveAudioExport {
    QVector<int> sampleRatesHz;
    int maximumReceivers = 0;
};

// Host playback timing for the existing primary PCM queue. This is transport
// metadata, independent of model names, monitor controls and decoder exports.
struct ReceiveAudioPlayout {
    int prefillMs = 0;
    int bufferCapMs = 0;
};

// Broadcast FM controls are available only when their typed request is supported.
struct BroadcastFmReceive {
    QVector<int> deemphasisUs;
    bool forceMonoControl = false;
    bool receptionDiagnostics = false;
};
// Engaged when the radio keeps no transverter list and the backend is qualified
// for client-held ones. It has no fields: the support is all-or-nothing.
struct ClientTransverterSupport {};
struct ReceivePanRangeControl {
    SliceFrequencyControl::Authority authority{SliceFrequencyControl::Authority::Unknown};
    qint64 minimumHz{0};
    qint64 maximumHz{0};
    // Declaring center support promises no implicit slice retune. Declaring
    // bandwidth support promises no slice creation/removal or retune.
};

// Desktop capture-placement control. It preserves every receiver's RF and
// passband while relocating the shared capture away from converter DC. This
// record alone grants no headless-control verb or hardware acknowledgement.
struct ReceiveCapturePlacement {
    qint64 minimumDcSeparationHz = 0;
};

// What the panadapter's SPAN is made of. Absent means NO BACKEND HAS BEEN READ
// on the question — not "no". That distinction is the whole reason this is a
// record and not two bools (#5262 M2): a bool that nobody set reports a
// definite answer indistinguishable from a considered one.
struct PanSpanModel {
    // `sampleRatesHz` is the complete span set: span IS the receiver sample rate.
    // True for a direct-sampling backend that computes the spectrum from raw IQ
    // (no display-side decimation between DDC and FFT); false where span is a
    // display parameter (Flex). When true, a span request must snap to one of
    // `sampleRatesHz` and zoom must stop at the narrowest.
    bool followsSampleRate = false;

    // One span register for the whole radio: every receiver shares one DDC rate, so
    // changing any pan's span changes all of them (HL2: a single two-bit sample-rate
    // field in the HPSDR config command). This is why `receivePanBandwidthControl`
    // can be absent on a radio that does change span: it is not per-panadapter.
    bool radioWide = false;
};

// The FFT frame rate of a pan whose frames this engine paces (Display, FFT
// FPS). Absent: no owner is declared for it and the client stores nothing,
// which is every family's existing behavior (a Flex stores and reports its own).
struct PanFrameRateShaping {
    // Explicit client persistence owner for the FFT frame rate. False preserves
    // a family's existing settings behavior. No default: an engaging backend
    // must state its own value.
    bool clientPersistsFrameRate;
};

// The waterfall rate of a pan whose rows this engine paces (Display, Rate).
// Absent: no owner is declared for it and the client stores nothing (a Flex
// stores and reports its own line duration).
struct PanWaterfallRateShaping {
    // Explicit client persistence owner for the waterfall rate. No default: an
    // engaging backend must state its own value.
    bool clientPersistsWaterfallRate;
};

// Engaged when the backend averages its own pan frames per the operator's FFT
// AVG (ANAN: WDSP's display analyzer, AnanPanAnalyzer). The widget then skips
// its client-side EMA (SpectrumWidget::SMOOTH_ALPHA), which would add ~90 ms of
// lag at 25 fps; see SpectrumWidget::setClientFftSmoothingEnabled(). Absent: the
// widget keeps its EMA (Flex, HL2, Icom, Sim).
struct BackendPanAveraging {
    // One FFT AVG slider step as an averaging time (ANAN: deskHPSDR's 10 ms/step,
    // 0 = off). No default: an engaging backend must state its own unit.
    int msPerAverageStep;
    // Explicit client persistence owner for these two local display controls.
    // False preserves a family's existing settings behavior. This is separate
    // from computing an average: ANAN already computes one without this owner.
    bool clientPersistsAveraging;
    // Empty preserves existing UI wording. A backend with different averaging
    // units or weighted semantics supplies the descriptions of its controls.
    QString averageDescription;
    QString weightedDescription;
};

// Meaning of the panadapter's vertical axis. Absent means no backend has been
// read, and the two fields then fall to opposite legacy answers, so consumers use
// RadioCapabilities::dbmAxisIsCalibrated() / panBinsAbsolute(), never this.
struct PanAmplitudeModel {
    // The axis is absolute dBm at the antenna from a per-unit factory calibration
    // (Flex). False means dBFS under a dBm label: relative levels hold but the zero
    // point is arbitrary, so no value may be compared across stations, published as
    // a spot level or used as an absolute threshold. The Icom scope is uncalibrated
    // (IcomScope.h) and its record is absent. The HL2 stays false even after its
    // receive level calibration: that sets the S-meter, and the spectrum draws a
    // steady carrier about 6 dB above it (Hl2Spectrum::kToneGainDb).
    bool calibratedDbm = false;

    // Spectrum bins are absolute levels computed host-side, so a bin does not move
    // when the display reference level moves. A different question from
    // RadioCapabilities::radioOwnsDbmScale (does the radio echo a commanded range).
    // Absolute bins let the noise-floor auto-adjust converge without an echo: its
    // target (baseline + frac * dynamicRange) stays fixed under its own correction,
    // so moveRefLevelToward stops on the 0.45 dB deadband. The gate is
    // noiseFloorAutoAdjustAllowed() (NoiseFloorAutoAdjustGate.h): echo OR absolute
    // bins. Declare true only after reading the backend's bin path.
    bool binsAbsolute = false;

    // Explicit client persistence owner for the pan's dBm range (the axis
    // limits the operator sets). False preserves a family's existing settings
    // behavior. Read through RadioCapabilities::clientPersistsDbmRange().
    bool clientPersistsDbmRange = false;
};

// Wideband converter view: raw ADC output before the DDC, spanning the
// converter's first Nyquist zone. A wire-protocol property, not a family; only
// openHPSDR P1 (HL2) implements it here. ANAN (P2) declares nothing because
// P2Protocol.h defines no such endpoint; a Flex has no raw converter stream at
// all. Consumers ask for this record, never for a family name.
struct WidebandConverterView {
    // The converter's own sample rate, in Hz. The view spans DC to half of it.
    double sampleRateHz{0.0};
    // Samples in one delivered record. Contiguous in CONVERTER time, which is
    // the only continuity that matters: a record's samples may be assembled
    // from several datagrams that arrived milliseconds apart.
    int blockSamples{0};
    // Extension verb that delivers ONE record, invoked with a non-zero requestId.
    // The result arrives on extensionResult as {samples: QList<float> in [-1, 1),
    // sampleRateHz, calibrated}, or on extensionError with a reason. On demand only:
    // no subscription until a continuous converter-rate consumer's cost is measured.
    QString frameNamespace;
    QString frameVerb;
};

// WHERE THIS RADIO'S FIRMWARE VERSIONS ARE PUBLISHED: declared by a backend
// whose firmware version can be compared against a vendor's published release
// list, and which can therefore be reported as out of date.
//
// Declared so that the shared chrome can tell an operator their firmware is
// behind WITHOUT naming a family. The status bar already prints whatever
// version word the connected backend reports, but those words are not on one
// scale — a Flex reports a SmartSDR version, an HL2 or ANAN a gateware number,
// an Icom nothing at all — so a consumer that measured them all against one
// published list would be wrong about every radio but one.
//
// CONSTRAINT FOR WHOEVER DECLARES THE SECOND ONE: presence of this record
// currently also means "compare me against the SmartSDR software page", because
// that is the only published list AetherSDR reads. A backend from another
// vendor must not simply declare a template — it needs its own fetch, and this
// record then needs a field naming which list it belongs to. Absence is the
// default and means "nobody has said"; it is not a claim the firmware is
// current, nor that it cannot be checked.
struct FirmwareUpdateSource {
    // Release-notes page for a given release, with "%1" standing in for the
    // release with its dots as dashes — "4.2.20" becomes "4-2-20". Verified
    // against published releases from 3.8.23 to 4.2.20. Empty means the
    // operator is shown the verdict with nowhere to click.
    QString releaseNotesUrlTemplate;

    // The newest release the vendor publishes FOR EACH MAJOR LINE, keyed by
    // major: {2: "2.10.1", 3: "3.10.15", 4: "4.2.20"}. Empty when nobody has
    // found out yet — nothing has asked, the ask failed, or the answer did not
    // parse. Empty is the honest default and yields no verdict at all; it is
    // NOT a claim that the connected radio is current.
    //
    // PER LINE, NOT ONE "LATEST", and this is the shape to keep. A vendor can
    // offer several lines for download at once, and a radio belongs to exactly
    // one of them: measuring it against the global maximum tells an operator on
    // an older line to install a release from a line they are not on, and links
    // release notes they cannot use. The consumer compares against the entry
    // whose major matches the radio's own reported version, and shows nothing
    // when the radio's line is not listed.
    //
    // DELIBERATELY NOT THE RADIO'S LICENSED VERSION. A radio's license fields
    // cannot carry this: measured on a FLEX-6500 running 4.2.20.41343, the
    // discovery broadcast and the connected `license` status both reported a
    // ceiling BELOW the firmware actually running, and disagreed with
    // FlexRadio's own SmartLink record for the same radio. The line the radio
    // is running is observable and self-consistent; what it is licensed for is
    // not.
    //
    // FILLED IN BY THE BACKEND, not by whoever displays it. Finding out is
    // family work: it means knowing which page lists this vendor's releases and
    // how to read it, which is exactly the knowledge that must not climb above
    // the radio seam (enforced by the engine-boundary gate). A consumer above
    // the seam reads this record and asks no further questions.
    QMap<int, QString> publishedReleases;
};

// A stable, radio-owned receive-filter preset. `id` is the identity used on
// the wire (for example Icom FIL1/FIL2/FIL3); widthHz is mutable content of
// that preset and must never be used as its identity.
struct RxFilterPreset {
    int id = 0;
    QString label;
    int widthHz = 0;

    bool operator==(const RxFilterPreset&) const = default;
};

struct RxFilterControl {
    QList<RxFilterPreset> presets;
    int selectedPresetId = 0;
    int minimumWidthHz = 0;
    int maximumWidthHz = 0;
    int widthStepHz = 0;
    // Set for carrier-relative FSK filters. An absent value keeps the
    // mark-relative convention, with the space tone one shift below mark.
    std::optional<int> rttyCarrierLowCutHz = std::nullopt;

    bool operator==(const RxFilterControl&) const = default;
};

// A capability update reaches the two legacy/new presentation setters one at
// a time. Treat the preset metadata as usable only when it describes every
// width in the current presentation list; this keeps a disconnect or mode
// transition from indexing stale FIL metadata against a newly rebuilt list.
[[nodiscard]] inline bool hasCompleteRxFilterPresets(const RxFilterControl& control,
                                                      qsizetype widthCount)
{
    return !control.presets.isEmpty() && control.presets.size() == widthCount;
}

enum class FmTonePresentation {
    Legacy,
    Hidden,
    Ctcss,
};

[[nodiscard]] inline const QStringList& legacyFmToneModes()
{
    static const QStringList modes{
        QStringLiteral("off"),
        QStringLiteral("ctcss_tx"),
    };
    return modes;
}

// The self-declared feature set of a connected radio (aetherd RFC §4.1
// `welcome`, §5.5 Q1): a typed core profile plus a namespaced `extensions` bag.
// Clients render against what the radio reports instead of assuming a Flex.
// Distinct from models/ModelCapabilities, derived from the model name.
//
// ADDING A FIELD: feature-presence fields default to false/0/empty, so omitting
// one declares the feature absent; shape fields of an established control default
// to the legacy shape (e.g. PROC's 0..2). Set every field explicitly in every
// backend.
struct RadioCapabilities {
    // Identity
    QString family;   // backend id: "flex", "kiwi", … (stable, lowercase)
    QString model;    // radio model string as reported by the hardware

    // Vendor as an operator would say it ("Icom", "FlexRadio"). Display only; empty
    // means not reported. Separate from `family`, which is a wire-protocol id. The
    // status bar shows it above the model unless the model string already names it.
    QString manufacturer;

    // The connected board, as the backend derived it below the seam (#7311). The
    // GUI classifies a radio's support tier on this, never on display text such
    // as RadioInfo::versionLabel. Absent = the backend declares no board identity;
    // an optional cannot distinguish that from "never set", so set it explicitly
    // per ADDING A FIELD.
    struct BoardIdentity {
        QString board;                    // stable lowercase id, e.g. "hl2", "square-sdr-2"
        std::optional<int> gatewareMajor; // firmware/gateware major; nullopt = not reported
    };
    std::optional<BoardIdentity> boardIdentity;

    // Receive
    // Independent creation on an existing pan through the typed backend route.
    // Separate from maxSlices: a paired receiver/pan topology can support several
    // receivers but not independent slice creation. Transient split creation also
    // needs TX support and an answered identity, not merely this declaration.
    bool canCreateSlices = false;
    int maxSlices = 1;             // independent demod slices the radio supports
    int maxPanadapters = 1;        // simultaneous panadapters
    // Desktop requests only; these do not widen the daemon capability catalogue.
    std::optional<PanDisplayControl> panDisplayControl;
    std::optional<PanLifecycleControl> panLifecycleControl;
    QVector<int> sampleRatesHz;    // supported per-receiver sample rates (Hz)

    // What this radio's panadapter span and vertical axis are made of, as two
    // per-feature records (#5262 M2). ABSENT MEANS "no backend has been read",
    // never "no" — and for panAmplitude the two fields fall to opposite legacy
    // answers when it is absent, so read it through the accessors below rather
    // than unwrapping it at the call site.
    std::optional<PanSpanModel> panSpanModel;
    std::optional<ReceiveCapturePlacement> receiveCapturePlacement;
    std::optional<PanAmplitudeModel> panAmplitude;
    // See BackendPanAveraging. Absent = the widget averages client-side.
    std::optional<BackendPanAveraging> backendPanAveraging;
    // See PanFrameRateShaping. Absent = the client keeps no FFT frame rate.
    std::optional<PanFrameRateShaping> panFrameRateShaping;
    // See PanWaterfallRateShaping. Absent = the client keeps no waterfall rate.
    std::optional<PanWaterfallRateShaping> panWaterfallRateShaping;

    // A backend nobody has read labelled its axis dBm and was consumed as
    // though it meant it. ABSENT KEEPS THAT CLAIM, so this is the legacy shape
    // rather than the conservative one: defaulting to "uncalibrated" would
    // silently restate a claim about backends nobody has read.
    [[nodiscard]] bool dbmAxisIsCalibrated() const
    {
        return !panAmplitude || panAmplitude->calibratedDbm;
    }

    // Absent means UNDECLARED, and an undeclared backend must not be assumed to
    // have absolute bins. The opposite default to the accessor above, and it
    // costs nothing: the auto-floor gate is an OR whose other term,
    // radioOwnsDbmScale, still defaults permissive.
    [[nodiscard]] bool panBinsAbsolute() const
    {
        return panAmplitude && panAmplitude->binsAbsolute;
    }

    // The one predicate for storing and for restoring the FFT frame rate.
    // Absent is "not declared", and an undeclared backend owns nothing here.
    [[nodiscard]] bool clientPersistsPanFrameRate() const
    {
        return panFrameRateShaping && panFrameRateShaping->clientPersistsFrameRate;
    }

    // The one predicate for storing and for restoring the waterfall rate.
    // Absent is "not declared", and an undeclared backend owns nothing here.
    [[nodiscard]] bool clientPersistsPanWaterfallRate() const
    {
        return panWaterfallRateShaping
            && panWaterfallRateShaping->clientPersistsWaterfallRate;
    }

    // The one predicate for storing and for restoring the pan's dBm range. The
    // declaration counts only with absolute bins: the client writes the range
    // into the pan model, which is safe only where no bin is scaled by it.
    [[nodiscard]] bool clientPersistsDbmRange() const
    {
        return panAmplitude && panAmplitude->clientPersistsDbmRange
            && panAmplitude->binsAbsolute;
    }


    // Per-pan band/segment zoom. Flex has radio-owned mode flags; Icom scope
    // radios use native span detents. Absent refuses every surface through
    // gui/PanZoomModeGate.h.
    struct PanZoomModes {
        enum class Control { RadioFlags, NativeScopeSpan };
        QString setCommand;
        Control control = Control::RadioFlags;
        QVector<int> nativeWidthsHz;
    };
    std::optional<PanZoomModes> panZoomModes;

    // How much of the published pan span stays still while a slice tunes
    // inside it: what Lock view (gui/PanViewLockPolicy.h) can promise. Absent
    // refuses, so the lock button is dimmed with the reason instead of
    // pretending.
    struct PanViewHold {
        // Fraction (0, 1] of the published pan bandwidth, centered on the pan
        // center, inside which a tuned slice never moves the view. 1.0 = the
        // whole span. No default: an engaging backend must state its own.
        double holdableSpanFraction;
    };
    std::optional<PanViewHold> panViewHold;


    // Tunable receive range in Hz; both zero = not reported (clients keep their prior
    // assumption). Lets band controls refuse bands the receiver cannot reach.
    double tuningMinHz = 0.0;
    double tuningMaxHz = 0.0;
    SliceFrequencyControl sliceFrequencyControl;
    std::optional<ReceiveModeControl> receiveModeControl;
    std::optional<ReceiveFilterControl> receiveFilterControl;
    std::optional<ReceiveAudioControl> receiveAudioControl;
    std::optional<SliceAudioControl> sliceAudioControl;
    std::optional<ReceiveCwPitchControl> receiveCwPitchControl;
    std::optional<ReceiveDspControl> receiveDspControl;
    std::optional<ReceiveAudioExport> receiveAudioExport;
    std::optional<ReceiveAudioPlayout> receiveAudioPlayout;
    std::optional<BroadcastFmReceive> broadcastFmReceive;
    std::optional<ReceivePanRangeControl> receivePanCenterControl;
    std::optional<ReceivePanRangeControl> receivePanBandwidthControl;
    std::optional<ReceivePanRfGainControl> receivePanRfGainControl;
    std::optional<RadioSpeakerControl> radioSpeakerControl;
    // Engaged when the radio can deliver a wideband converter view; see the
    // struct above for why absence is the right default and what it means.
    std::optional<WidebandConverterView> widebandConverterView;
    // Where this radio's firmware versions are published, for the status bar's
    // out-of-date indication. See the struct above for why a consumer asks for
    // this record rather than testing the family name.
    std::optional<FirmwareUpdateSource> firmwareUpdateSource;

    // Optional per-band native coverage. Empty means "not reported" and keeps
    // canonical band labels. This is distinct from txPowerBands: receive-only
    // radios and bands still need honest presentation even when no PA rating
    // exists.
    QVector<DeclaredBandRange> declaredBandRanges;

    // The radio keeps no transverter list and this backend is qualified for
    // client-held ones: RadioModel translates RF<->IF at the seam, so the
    // backend only ever sees its native IF.
    std::optional<ClientTransverterSupport> clientTransverters;

    // The radio keeps its own band stack, keyed by band and transverter name, and preselects it on a band change
    // (Flex: `display pan band=`). Absent: a tune is admitted on the declared tuning range alone
    // (XvtrPolicy::evaluateBandTune). A record, not a family check.
    struct RadioBandStack {};
    std::optional<RadioBandStack> radioBandStack;

    // Manual notch filters (Flex TNF) the radio can hold. 0 = cannot notch, and the
    // UI omits +TNF and the panadapter's notch menu entries.
    int maxNotchFilters = 0;

    // Whether a notch has a depth control (Flex TNF: three depths). A WDSP host notch
    // is a full null with no depth. Meaningless when maxNotchFilters is 0.
    bool notchHasDepth = false;

    // Notch width limits in Hz; 0 = not reported (UI defaults). On host DSP the
    // minimum is real: WDSP widens a narrower request to its filter-length floor
    // instead of refusing it.
    double notchMinWidthHz = 0.0;
    double notchMaxWidthHz = 0.0;

    // Transmit — the load-bearing capability for TX safety (RFC §6). A backend
    // that cannot key sets canTransmit=false; the engine guard then denies any
    // keying intent regardless of client requests.
    bool canTransmit = false;
    double txPowerMaxWatts = 0.0;  // 0 when RX-only

    // Optional per-frequency ceilings for radios whose PA rating changes by
    // band. Empty means txPowerMaxWatts applies everywhere. The ranges are
    // inclusive and expressed in Hz, matching the tuning fields above.
    QVector<TxPowerBand> txPowerBands;

    // See IndependentTxAntenna. Read by RigctlProtocol::cmdSetAnt() and
    // RadioModel::recallBandStack().
    std::optional<IndependentTxAntenna> independentTxAntenna;

    // Who owns the drive value TransmitModel::rfPower() carries (#5518). Absent: no
    // drive at all (Sim, RTL). Radio: parsed back off the wire (Flex `transmit
    // rfpower=`, Icom CI-V level::kRfPower). Engine: the host owns the register and
    // rfPower() is intent, not applied power (HL2 pins the register at 0 while TX is
    // blocked). Exported on MQTT `aethersdr/radio/state` as `drive_confirmed`, ANDed
    // with TransmitModel::rfPowerIsFromRadio().
    struct TransmitDriveControl {
        SliceFrequencyControl::Authority authority{
            SliceFrequencyControl::Authority::Unknown};
        // IRadioBackend::setTunePower() re-applies drive to a TUNE carrier in
        // progress. False: tune power reaches the backend only at key-down.
        bool tunePowerAppliesLive = false;
    };
    std::optional<TransmitDriveControl> transmitDriveControl;
    // IRadioBackend::setTransmitDriveCeiling() is honored: the backend turns
    // watts into its own drive control and holds every drive it writes at or
    // under the ceiling. Absent: no watts-to-drive mapping, nothing is held.
    // The TUNE carrier is held under the same ceiling as RF power.
    struct TransmitDriveCeilingControl {
        // For display: output at full drive, and the lowest drive step. 0: unknown.
        double fullDriveOutputWatts = 0.0;
        double lowestStepWatts = 0.0;
    };
    std::optional<TransmitDriveCeilingControl> transmitDriveCeiling;
    std::optional<TuneOutputSuppressionControl> tuneOutputSuppression;

    // "Show TX in Waterfall" on a radio that neither stores nor echoes it.
    // Absent: `transmit set show_tx_in_waterfall=` and its status echo own the
    // flag (Flex), or no owner is declared and the client sets and stores
    // nothing, which is every other family's existing behavior.
    struct TxWaterfallClientFlag {
        // Explicit client persistence owner for the flag: RadioModel applies
        // it with no radio echo, stores it per radio and restores it on
        // connect. False preserves a family's existing settings behavior. No
        // default: an engaging backend must state its own value.
        bool clientPersistsFlag;
    };
    std::optional<TxWaterfallClientFlag> txWaterfallClientFlag;

    // The one predicate for the request, its store and the connect-time
    // restore. Absent is "not declared", and an undeclared backend owns nothing.
    [[nodiscard]] bool clientPersistsShowTxInWaterfall() const
    {
        return txWaterfallClientFlag && txWaterfallClientFlag->clientPersistsFlag;
    }

    // Whether forward-power telemetry needs client-side attack/decay
    // ballistics. True preserves the established Flex presentation. A backend
    // whose telemetry already carries a stable indicated value can disable the
    // second response layer so consumers reflect each authoritative sample.
    bool forwardPowerRequiresSmoothing = false;

    [[nodiscard]] double txPowerMaxWattsAt(double frequencyHz) const noexcept
    {
        for (const TxPowerBand& band : txPowerBands) {
            if (frequencyHz >= band.lowHz && frequencyHz <= band.highHz) {
                return band.maxWatts;
            }
        }
        return txPowerMaxWatts;
    }

    // Modes the radio demodulates but will not transmit in, in SliceModel's neutral
    // vocabulary (IC-705 WFM). Not canTransmit=false: the radio keys one mode away.
    // Empty = transmits in everything it receives. RadioModel's key-on guards read
    // this and own the refusal, interlock notification and transmit-state rollback
    // (a backend cannot reach TransmitModel).
    QStringList receiveOnlyModes;

    // FM tone presentation is explicit so a vendor-specific model can expose
    // its proven CTCSS/DTCS registers without changing another radio family's
    // controls. fmToneModes is the authoritative per-model mode vocabulary.
    // Hidden is the safe default; established backends opt into Legacy.
    // Existing backends retain their offset controls; model-profile backends
    // explicitly decline this when their protocol has no repeater duplex verb.
    bool hasFmRepeaterOffset = true;
    // Repeater duplex is a VFO-wide radio setting rather than a property of an
    // FM slice: the radio keeps DUP+/DUP- after a change to SSB, data or CW and
    // shifts the transmit frequency there too (Icom CI-V 0F on the IC-705, #7702).
    // The GUI then shows a lingering duplex outside FM and amplifier/tuner
    // follow adds the offset in every mode. Absent = the Flex shape, where the
    // offset applies only in FM. A record, not a bool (#5262 M2): an absent
    // optional is "not declared", never a considered "no".
    struct VfoWideRepeaterDuplex {
        // The command that reads and sets that duplex (Icom "CI-V 0F").
        // Diagnostic: nothing branches on the string.
        QString command;
    };
    std::optional<VfoWideRepeaterDuplex> vfoWideRepeaterDuplex;
    // Some audio-tone tune implementations cannot key a CW carrier.
    bool hasCwTune = true;

    // The radio generates a genuine two-tone test signal, not a tune carrier (Flex
    // `transmit set tune_mode=two_tone`; other backends key a single carrier).
    // Absent makes `txtest twotone` refuse, so no IMD/ALC report cites a waveform
    // that was never on the air (#5516). An optional cannot distinguish "declared
    // absent" from "never set", so set it explicitly per ADDING A FIELD.
    struct TwoToneGenerator {
        // The command that SELECTS the waveform, recorded because that route —
        // not the act of keying — is what separates a real two-tone from a tune
        // carrier. Diagnostic: nothing branches on the string.
        QString selectionCommand;
    };
    std::optional<TwoToneGenerator> twoToneGenerator;
    FmTonePresentation fmTonePresentation = FmTonePresentation::Hidden;
    QStringList fmToneModes;
    QList<int> fmDtcsCodes;

    // TX audio is modulated on THIS host rather than inside the radio. True for
    // direct-sampling backends (HL2) where the PC runs the modulator and streams
    // baseband to the radio; false for a Flex, which modulates on-radio from its
    // own mic/line jacks. Drives the mic-source list and the PC-audio lock — so
    // it must be a capability, not a family-name special case: an RX-only
    // non-Flex backend must NOT open the mic on connect. (#4449)
    bool hostModulates = false;

    // The radio owns its display dBm scale and echoes back a commanded range (Flex
    // `display pan set min_dbm=…`). False for a fixed-calibration scope (Icom CI-V,
    // ScopeCalibration). The noise-floor auto-adjust waits for that echo before
    // stepping again; with neither an echo nor PanAmplitudeModel::binsAbsolute it
    // ratchets ~24 dB/s off the bottom of the scale. Gate:
    // noiseFloorAutoAdjustAllowed().
    bool radioOwnsDbmScale = true;

    // WHETHER THOSE NUMBERS MEAN ANYTHING is a SEPARATE question from who owns
    // the scale, and it lives in PanAmplitudeModel::calibratedDbm above, read
    // through dbmAxisIsCalibrated(). A radio can own its scale and still label
    // dBFS as dBm; a radio that owns nothing can still be calibrated.

    // Memory channels live in the radio and are re-dumped on connect (Flex). False
    // (default) gives the client-side memory bank; set true only when the radio
    // provably returns the slots.
    bool persistsMemories = false;

    // Whether the active memory store accepts mutations/native recalls, and
    // whether the radio can be read as an explicit import source. Refresh is
    // deliberately independent of persistsMemories: Icom keeps AetherSDR's
    // shared client database as the working store while model-specific codecs
    // ingest snapshots from the radio into it.
    bool canWriteMemories = false;
    bool canApplyMemories = false;
    bool canRefreshMemories = false;
    QStringList memoryGroups;
    QString memoryGroupColumnTitle = QStringLiteral("Group");
    bool memoryRefreshRequiresGroup = false;

    // Operating-state domains this client persists and restores because the radio
    // cannot (RFC #4603 proposal B); persistence authority is per value, not per
    // family. Empty (default) restores nothing, so a radio that keeps its own state
    // (Flex) never has radio-owned values re-asserted (#2465/#4126/#4261). Restore
    // never keys transmit: TxSetpoints covers drive setpoints only.
    enum class ClientSettingsDomain : quint32 {
        Tuning      = 1u << 0,  // RF frequency + demod mode (+ step, no command plane)
        Passband    = 1u << 1,  // filter low/high edges
        SpanRate    = 1u << 2,  // span / IQ sample rate
        RfGain      = 1u << 3,  // LNA/preamp gain (per band — see RFC PR 3)
        TxSetpoints = 1u << 4,  // TX drive setpoints (per band); never keying
        Memories    = 1u << 5,  // host-side memory bank documents (#4590 fold-in)
        Agc         = 1u << 6,  // AGC mode + threshold (client-side WDSP AGC)
        Cw          = 1u << 7,  // client-side keyer/sidetone setpoints; never keying
        RtlSlices   = 1u << 8,  // accepted RTL capture and stable receiver documents
        // The radio's own receive output level. Not the PC sink's, which is
        // app-global and stays the flat MasterVolume key.
        ReceiveOutputLevel = 1u << 9,
        // Each receiver's own setpoints (blanker, APF, squelch, RIT/XIT, audio,
        // pan centre) and how many receivers run; the backend replays the set.
        Receivers   = 1u << 10,
        Notches     = 1u << 11,  // host-side manual notches (centre, width, active)
    };
    Q_DECLARE_FLAGS(ClientSettingsDomains, ClientSettingsDomain)
    ClientSettingsDomains clientSettingsDomains;   // default: empty — restore nothing

    // The client owns frequency-error correction because the radio cannot be told
    // its reference error (HL2: the 76.8 MHz NCO scale is a gateware localparam with
    // no HPSDR register). False for a radio with its own calibration command (Flex
    // `radio set cal_freq` / `freq_error_ppb`).
    bool hostFrequencyCalibration = false;

    // The client corrects the DDC0 CIC/decimation droop on panadapter samples
    // (AnanDroopCorrection.h) because the wire protocol cannot. ANAN-G2 only. Gates
    // the Droop Correction settings tab and the `droopcal` bridge verb.
    bool hostDroopCalibration = false;

    // Peripherals / features every family may or may not have
    bool canReboot = false;        // supports a client-triggered radio reboot
    // The radio exposes an authoritative, client-settable dial lock. This is
    // distinct from AetherSDR's local per-slice tuning guard: a radio-side
    // lock may be global and may also follow front-panel changes.
    bool hasRadioDialLock = false;
    bool hasRemoteOnControl = false; // client can configure wake-on-network
    std::optional<FileTransferControl> fileTransferControl;
    std::optional<WaveformControl> waveformControl;
    std::optional<DigitalVoiceControl> digitalVoiceControl;
    bool canUpgradeFirmware = false; // client can upload radio firmware
    bool hasSmartLink = false;       // client has the SmartLink/WAN service and pin store
    bool hasLicenseInfo = false;     // radio exposes SmartSDR entitlement details
    bool hasClientNetworkConfig = false; // client may write the radio's IP configuration
    bool hasFlexControlIntegration = false; // FlexControl/AetherControl verbs are supported
    bool hasAudioCompression = false; // selectable compressed radio-audio transport
    bool hasSharpFilters = false;    // radio implements the sharp-filter settings page
    std::optional<RadioSetupControl> radioSetupControl;
    // Desktop session bootstrap; does not advertise daemon methods or TX rights.
    std::optional<SessionControl> sessionControl;
    std::optional<CwReceiveControl> cwReceiveControl;
    // Desktop utility verbs only; neither record adds daemon permissions.
    std::optional<SpotControl> spotControl;
    std::optional<PanControl> panControl;
    // PanControlField::NoiseFloorRange, separate from panControl because it
    // needs a license the radio reports. Absent refuses the field.
    struct NoiseFloorRangeControl {
        QString requiredLicenseFeature;
    };
    std::optional<NoiseFloorRangeControl> noiseFloorRangeControl;
    std::optional<SlicePresetControl> slicePresetControl;
    // The radio's streaming data plane uses VITA-49. This currently gates the
    // receive-socket buffer and network MTU controls; it describes the transport,
    // not the vendor or only one stream direction.
    bool usesVita49Transport = false;
    // The backend can read the radio's own IP configuration rather than only
    // knowing the address selected by the client.
    bool hasNetworkConfigurationReadback = false;
    bool hasPrivateIpConnectionPolicy = false; // SmartSDR private-IP enforcement setting
    bool hasTuner = false;         // antenna tuner / ATU matching control
    bool hasTunerMemories = false; // radio-side ATU memory recall/database
    bool hasAmplifier = false;     // integrated or controllable PA
    // Shape of the existing desktop NRS level verb. Absent preserves the
    // legacy 0..100 request range; this grants no additional daemon method.
    struct NrsLevelControl {
        int levelMaximum = 100;
    };
    std::optional<NrsLevelControl> nrsLevelControl;

    std::optional<DspParameterResetControl> dspParameterReset;
    std::optional<DspParameterControl> dspParameters;
    bool hasExtendedDsp = false;   // extended firmware DSP filters (NRS/RNN/NRF)

    // The noise filters this radio runs, each with the license feature it
    // refuses the filter without (empty: runs unlicensed). A filter left out is
    // one the radio does not have. Absent record: no per-filter declaration.
    struct RadioNoiseFilterControl {
        enum class Filter { Nrl, Nrs, Rnn, Nrf, Anfl, Anft };
        QMap<Filter, QString> requiredLicenseFeature;
    };
    std::optional<RadioNoiseFilterControl> radioNoiseFilterControl;

    // WDSP LMS/FFT filter family: NRL, ANFL, ANFT. Narrower than hasRadioSideDsp and
    // orthogonal to hasExtendedDsp: an Icom has radio-side NR/NB/notch but no LMS
    // filters, so these buttons would reach no register. Flex only today; named
    // for the concept.
    bool hasLmsNoiseFilters = false;

    // CW audio peaking filter in radio firmware (Flex `slice set <n> apf=` /
    // `apf_level=`). Separate from hasRadioSideDsp because an Icom has radio DSP but
    // no APF register. Gates the P/CW CW-face APF row.
    bool hasAudioPeakingFilter = false;

    // This host runs an impulse noise blanker (WDSP) on the radio's IQ, so NB works
    // without radio-side DSP; OR'd with hasRadioSideDsp at the NB button. Requires
    // an IQ path this host demodulates: a backend receiving finished audio must
    // leave this false.
    bool hasHostNoiseBlanker = false;

    // One operator-placed notch in radio DSP: enable plus position in the passband
    // (IC-705: 16 48 enable, 14 0D position 0000..0255, 16 57 one of three widths).
    // Not a TNF (absolute frequency, several, survive tuning) and not the auto notch
    // (hasRadioSideDsp's ANF).
    bool hasManualNotch = false;

    // The radio's own speech processor (Flex by its command plane; otherwise
    // IRadioBackend::setSpeechProcessor must apply it). Absent: the P/CW face
    // keeps PROC 0..2, and a host-modulating transmitter's ClientComp is the
    // processor instead (#6086). levelMaximum: inclusive top of the level, 2 for
    // NOR/DX/DX+, larger for an evidenced continuous control; minimum is zero.
    struct SpeechProcessorControl {
        int levelMaximum = 2;
        QString label{QStringLiteral("PROC")};
    };
    std::optional<SpeechProcessorControl> speechProcessorControl;

    // Radio-native transmitter predistortion declared by capability (Icom DPD).
    // Absent preserves the existing dynamic Flex APD status path (apdConfigurable).
    struct PredistortionControl {
        QString label{QStringLiteral("APD")};
        QString accessibleName{QStringLiteral("APD pre-distortion")};
        QString description{QStringLiteral("Toggle adaptive pre-distortion")};
        bool hasDiagnostics = true;
        bool confirmedReadback = false;
    };
    std::optional<PredistortionControl> predistortionControl;

    // The radio can temporarily monitor the transmit frequency while the
    // operator holds a control. This is Icom's XFC (CI-V 1C 02), not a
    // persistent repeater-reverse setting: releasing it returns reception to
    // the normal frequency. The UI therefore renders a momentary button and
    // follows the radio's reported state in both directions.
    bool hasTransmitFrequencyCheck = false;

    // The radio reports the PA supply-voltage rail (the status-bar readout under PA
    // temperature); false removes the readout. Named for the telemetry: an HL2 has a
    // PA but reports no rail. Not hasAmplifier, which nothing reads.
    bool hasSupplyVoltageTelemetry = false;

    // The radio reports PA temperature as live telemetry. False means the
    // Radio Vitals applet omits the temperature gauge and its unit selector
    // instead of presenting an instrument that can never receive a sample.
    // This is independent of supply voltage: a backend may support either,
    // both, or neither telemetry source.
    bool hasPaTemperatureTelemetry = false;

    // The radio reports PA drain current as calibrated live telemetry. The
    // Radio Vitals applet may reuse its PA-instrument row for this only when
    // PA temperature is unavailable; the capability is deliberately separate
    // because some radios define PACURRENT with an unusable/clipped range.
    bool hasPaCurrentTelemetry = false;

    // A PROTOCOL audit of the PA telemetry the radio's wire format can carry at
    // all, as distinct from the three flags above, which report what a session
    // has so far RECEIVED. Engaged means the payload was read field by field and
    // the absence is a property of the protocol rather than of a radio that has
    // simply not sent one yet -- so a readout may be WITHDRAWN instead of left
    // printing a placeholder that can never resolve.
    //
    // std::nullopt (the default) means NOT AUDITED, and every consumer keeps its
    // historical presentation. That is deliberate: it holds a family that has
    // made no such claim at its existing behaviour instead of quietly
    // reclassifying a default `false` above as "proven absent" -- the
    // all-defaults-false trap check_capability_records.py was written to stop.
    //
    // A record rather than another bool because RadioCapabilities is AT its
    // frozen boolean count and shrink-only (#5262 M2); per-feature records are
    // the sanctioned shape for a new capability.
    struct PaTelemetryAudit {
        // The protocol defines no PA temperature field anywhere in its payload.
        bool temperatureAbsent = false;
    };
    std::optional<PaTelemetryAudit> paTelemetryAudit;

    // Engaged means this radio's session takes its receive front-end options
    // (sample rate, ADC, dither, randomization, filter-bank bypass, the
    // radio-speaker stream) from the settings the "ANAN Front End" setup page
    // edits, so that page applies to it. std::nullopt (the default) means NO
    // SUCH PAGE for this radio, which is what every family that has not made
    // the claim keeps.
    //
    // NO FIELDS, ON PURPOSE: the page offers all of its controls or none, so a
    // per-control field would be a claim nothing reads (#5554). A field arrives
    // together with the consumer that leaves a control out for some radio.
    //
    // A record rather than a bool for the same reason as PaTelemetryAudit
    // above: RadioCapabilities is at its frozen boolean count (#5262 M2).
    struct AdcFrontEnd {};
    std::optional<AdcFrontEnd> adcFrontEnd;

    // Engaged: the backend observes its own converter and emits
    // frontEndOverloadChanged, so aetherd publishes the frontEndOverload
    // resource. Absent: no reading exists and none is offered. A record, not a
    // bool, because the boolean count is frozen (#5262 M2).
    struct FrontEndOverloadObservation {};
    std::optional<FrontEndOverloadObservation> frontEndOverloadObservation;

    // The radio reports main-fan speed as live telemetry. False means the
    // Radio Vitals applet omits the fan gauge instead of presenting an
    // instrument that can never receive a sample. This is independent of PA
    // temperature and supply voltage: each telemetry source is declared on
    // its own evidence.
    bool hasMainFanTelemetry = false;

    // Selectable hardware mic inputs (Flex MIC/BAL/LINE/ACC). False means the client
    // cannot pick an input and the dropdown collapses to PC: an Icom selects its own
    // (MOD Input > DATA MOD), an HL2 modulates on the host. Offering MIC there would
    // key a transmission with no modulation.
    bool hasSelectableMicInputs = false;
    // With hasSelectableMicInputs, the inputs when they are not the Flex connectors:
    // exactly these names, in order, with no accessory mix (an HL2 with the AK4951
    // codec: PC and the codec's MIC jack). Absent: MIC/BAL/LINE/ACC/PC.
    // hasMicBoost: those inputs have a +20 dB mic boost (the Flex connectors do).
    struct MicInputSet {
        QStringList inputs;
        bool hasMicBoost = false;
    };
    std::optional<MicInputSet> micInputSet;

    // Whether the radio implements the downward-expander control surfaced as
    // DEXP in the Phone applet. This is deliberately narrower than
    // hasRadioSideDsp: receive-side DSP does not imply a TX compander command.
    // False hides the complete row rather than leaving an optimistic control
    // with no authoritative command path.
    bool hasDownwardExpander = false;
    // Compression amount in physical dB; preserve the existing Flex face by default.
    float compressionMaximumDb = 25.0f;
    QString alcMeterUnit{QStringLiteral("dBFS")};

    // Independent controls require an implemented command or host DSP path.
    // AGC mode selection alone does not imply a writable threshold/off level.
    bool hasAgcThreshold = false;
    struct AutoAgcThresholdControl {
        QString requiredLicenseFeature;
    };
    std::optional<AutoAgcThresholdControl> autoAgcThresholdControl;
    // The radio receives one frequency on two antennas and adds them itself,
    // the second turned by a phase and scaled by a gain (a FLEX's ESC, #8354).
    struct DiversityControl {
        // The combining needs it; without a name, no license is asked for.
        QString requiredLicenseFeature;
    };
    std::optional<DiversityControl> diversityControl;
    // The gain the AGC-T knob (0..100) sets: offsetDb + dbPerStep * knob, both
    // as the AGC's maximum gain and, with AGC off, as its fixed gain. The AGC-T
    // tooltips show it. Absent: no mapping declared, and the tooltips show the
    // knob position as before.
    struct AgcGainScale {
        double offsetDb = 0.0;
        double dbPerStep = 1.0;
    };
    std::optional<AgcGainScale> agcGainScale;
    // AetherAGC may take the place of this radio's AGC (#5704): the radio levels
    // the audio itself and sends it here. Absent where the AGC runs on this
    // computer already.
    struct ClientAgc {
        // What the slice volume (0..100) does to the audio before it arrives:
        // gain = (volume / 100) ^ exponent. 1 is in proportion.
        double sliceVolumeExponent = 1.0;
    };
    std::optional<ClientAgc> clientAgc;
    // Modes the implemented selector can honor. A native OFF time-constant
    // editor is a different contract from selecting a fast/medium/slow bank.
    QStringList agcModes{QStringLiteral("off"), QStringLiteral("slow"),
                         QStringLiteral("med"), QStringLiteral("fast")};
    // The radio accepts manual SQL in CW/data modes and owns its persistence.
    // False preserves the existing mode-specific client squelch policy.
    bool hasModeIndependentSquelch = false;
    // The squelch level's place on the pan axis. Absent: no SQL line, no Auto SQL.
    std::optional<SquelchLevelScale> squelchLevelScale;
    // Modes in which the backend reports whether its squelch gate is open, by
    // IRadioBackend::sliceChanged with SliceDelta::squelchGate. The SQL slider
    // shows the gate in these modes only. Empty: no gate is reported.
    QStringList squelchGateModes;
    bool hasAmCarrierLevel = false;

    // The radio's own VOX and SSB transmit monitor (Flex by its command plane;
    // otherwise IRadioBackend::setVox / setTxMonitor must apply them). Absent:
    // their wire text reaches nothing, and the drop notice says so (#6086).
    // hasDelay: the VOX hang time is applied too, not just enable and level.
    struct VoxControl {
        bool hasDelay = false;
    };
    std::optional<VoxControl> voxControl;
    struct TxMonitorControl {};
    std::optional<TxMonitorControl> txMonitorControl;
    // The radio's own line-out mixer (Flex by its command plane; otherwise
    // IRadioBackend::setLineoutGain / setLineoutMute must apply it). Absent: the
    // radio has no line out, so `mixer lineout` text reaches nothing (#4665).
    struct LineoutControl {};
    std::optional<LineoutControl> lineoutControl;
    // Automatic session selection and disconnect restore of the radio's
    // network modulation inputs (LAN/WLAN), with a per-radio opt-out (#7658).
    struct NetworkModulationRoutingControl {
        QString networkSourceLabel;
        bool operator==(const NetworkModulationRoutingControl&) const = default;
    };
    std::optional<NetworkModulationRoutingControl> networkModulationRouting;


    // TX audio reaches this backend through IRadioBackend::submitTxAudio rather than
    // a Flex DAX/VITA-49 stream. Separate from hostModulates:
    //   Flex   modulates on the radio, audio via DAX      → false
    //   HL2    modulates on the host,  audio via the seam → true
    //   Icom   modulates on the radio, audio via the seam → true
    bool takesTxAudioOverSeam = false;

    // The backend publishes transmitChanged / keyingStateConfirmed from the radio's
    // own PTT readback; setKeying() is intent only. Consumers that must wait for a
    // real key use RadioModel::radioTransmittingChanged / radioTransmitConfirmed, and
    // RadioModel synthesises no command-edge fallback. False for HL2 (no readback)
    // and Flex (interlock decoded by RadioModel). Icom: CI-V `1C 00`.
    bool hasRadioPttReadback = false;

    // The backend also publishes on transmitChanged the keying the radio did by
    // itself (its PTT or key input), which setKeying() never commanded: ORed into
    // mox, and on its own as TransmitDelta::radioPtt. The backend keys nothing
    // from it. setKeying() stays the authority for host keying, so RadioModel
    // keeps the command-edge fallback and ORs the two. A host-modulated radio
    // sends silence unless the host keys too, so RadioModel follows a radioPtt
    // edge with a host key through the gated producer path (followRadioPtt).
    // HL2: EP6 ptt_resp, which host MOX never raises.
    struct RadioPttObservation {};
    std::optional<RadioPttObservation> radioPttObservation;

    // How requestTxSlice() treats a move of transmit to another slice while the
    // radio is keyed. Refused: the backend refuses it (#7553; reply code
    // RadioControlReply::kRefusedWhileKeyed), and
    // RadioModel::keyedTxSliceChangeRefused() lets a caller ask first. Absent =
    // nothing declared, read as Allowed. HL2: Refused.
    struct TxSliceControl {
        enum class ChangeWhileKeyed { Allowed, Refused };
        ChangeWhileKeyed changeWhileKeyed{ChangeWhileKeyed::Allowed};
    };
    std::optional<TxSliceControl> txSliceControl;

    // Reachable RX filter widths in Hz; empty = continuous or unknown (the UI keeps
    // its configurable list). Set by radios with a short fixed IF set (IC-705
    // FIL1/FIL2/FIL3).
    QList<int> rxFilterWidthsHz;

    // Stable preset identity and continuous-width limits for radios where a
    // preset selects a mutable hardware slot. Empty preserves the legacy
    // width-only button contract above (Flex/HL2/ANAN/Sim).
    RxFilterControl rxFilterControl;
    QMap<int, RxFilterControl> sliceFilterControls;

    RxFilterControl filterControlForSlice(int sliceId) const
    {
        return sliceFilterControls.value(sliceId, rxFilterControl);
    }

    // Whether the radio implements the independent TX low/high cutoff controls
    // presented by PhoneApplet. False hides the complete control row rather
    // than offering controls whose writes the backend cannot honour.
    bool hasTxFilterControls = false;

    // Reachable TX passband edges in Hz, ascending; empty = continuous (the Phone
    // applet steps 50 Hz). Non-empty is a hard list: the radio has only these edges
    // (IC-7300MK2: six low, four high), and the two lists are independent.
    QList<int> txFilterLowEdgesHz;
    QList<int> txFilterHighEdgesHz;

    // The RADIO stores named configuration profiles (global / TX / mic) that a
    // client can list, load and save. The seam already carries ProfileDelta and
    // profileChanged in both directions; this is the flag that says whether the
    // radio has any such thing to carry. A backend whose hardware has no
    // on-radio profile store reports false and every profile surface — the PROF
    // applet, the Profile Manager, import/export, the Profiles menu — goes away,
    // rather than offering an empty list the operator cannot populate.
    bool hasProfiles = false;
    // The radio also stores named CW profiles (Flex `profile cw …`, SmartSDR
    // 4.3.16+) that a client can list, load, create, delete and reset. Engaged
    // gates ProfileRequest::Kind::Cw and the Profile Manager CW tab; meaningless
    // unless hasProfiles is also true.
    struct CwProfileControl {};
    std::optional<CwProfileControl> cwProfileControl;

    // Per-slice RX audio and per-pan IQ as separate streams routed to virtual audio
    // devices for external decoders (Flex DAX). Gates the DAX UI and, with the
    // radio modulating, TransmitInhibitPolicy::moxKeysRadioDax(). The crash guard
    // is the separate panStream() null-check in MainWindow::startDax().
    bool hasDaxStreams = false;
    // Discrete DAX IQ request rates in Hz. Empty means unsupported or unknown.
    // Applied by the existing DaxIqModel command path, including stream restore.
    QList<int> daxIqSampleRates;
    std::optional<AudioStreamControl> audioStreamControl;
    std::optional<GraphicEqControl> radioGraphicEqControl;
    bool ownsGraphicEq(GraphicEqRequest::Path path) const
    {
        return radioGraphicEqControl && radioGraphicEqControl->paths.contains(path);
    }

    // Station controls that remain in the digital audio path during a WSPR
    // frame. Merely providing a voice control does not imply it needs bypass.
    struct WsprProcessingControl {
        enum class Field { Processor, Expander, Vox, TxEq };
        QSet<Field> bypass;
    };
    std::optional<WsprProcessingControl> wsprProcessingControl;

    // Audio DSP runs inside the radio via command-plane verbs (Flex: NR/NB/ANF/NRL/
    // ANFL/ANFT, APD, wideband NB, 8-band hardware EQ `eq RXsc`/`eq TXsc`). False for
    // direct-sampling backends. Never gate client-side DSP (AetherDSP NR modules,
    // Aetherial EQ) on this: on a false radio it is the only DSP there is. Broader
    // than hasExtendedDsp (8000-series NRS/RNN/NRF).
    bool hasRadioSideDsp = false;

    // The radio computes the waterfall black level per tile and embeds it in the
    // stream (Flex `display panafall set <id> auto_black=1`). Enables the HW step of
    // the Display panel's Black Level cycle (Off -> SW -> HW); without it the cycle
    // is Off <-> SW. Never gate the client-side SW estimate on this.
    bool hasRadioSideWaterfallAutoBlack = false;

    // The DDC decimation chain attenuates the extreme pan edges in the sampled data
    // itself (ANAN-G2). Drives SpectrumWidget::setPanEdgeTaperEnabled() from
    // MainWindow::onConnectionStateChanged(), a display-only edge crop.
    bool hasDdcPanEdgeRolloff = false;

    // No hasTrackingNotchFilters: TNF surfaces are gated by maxNotchFilters, which
    // host-DSP backends also declare (HL2), not by a Flex command-plane flag.

    // The radio buffers CW text and sends it on its own keyer (Flex `cwx`, progress
    // via `sub cwx all`). Gates the CWX indicator, panel and F1-F12 macros. Every
    // other entry point (FlexControl/Ulanzi, MQTT, TCI, rigctl, SmartCAT KY, the
    // bridge `cwx` verb) asks RadioModel::hasRadioSideCwKeyer(), never this field, so
    // the permissive disconnected rule applies; bridge/rigctl/SmartCAT return an
    // error. False means no text buffer, not no CW.
    bool hasRadioSideCwKeyer = false;

    // Engaged when a host text keyer may send client-timed elements through
    // requestCwControl(Kind::Carrier). A backend with a native text buffer may
    // accept carrier edges for a paddle and leave this fallback absent.
    // Asked via RadioModel::hasHostCwTextKeyer() / hasCwTextKeyer() (#7146).
    struct HostCwKeyingControl {};
    std::optional<HostCwKeyingControl> hostCwKeyingControl;

    // Physical keyer settings carried by requestTransmitControl. A receiver
    // can declare receiveCwPitchControl independently of speed and break-in.
    struct CwKeyerControl {
        int minimumWpm = 5;
        int maximumWpm = 100;
        int minimumPitchHz = 100;
        int maximumPitchHz = 6000;
        int pitchStepHz = 10;
    };
    std::optional<CwKeyerControl> cwKeyerControl;

    // Control ranges for backends that still own these settings separately.
    int cwSpeedMinWpm = 5;
    int cwSpeedMaxWpm = 100;
    int cwPitchMinHz = 100;
    int cwPitchMaxHz = 6000;
    int cwPitchStepHz = 10;

    CwKeyerControl cwControlLimits() const
    {
        return cwKeyerControl.value_or(CwKeyerControl{
            cwSpeedMinWpm, cwSpeedMaxWpm, cwPitchMinHz, cwPitchMaxHz, cwPitchStepHz});
    }

    // Flex CWX provides progress, stored macros, live typing, and speed
    // modifiers. The CI-V text keyer sends a whole message at a time.
    QString cwTextKeyerName{QStringLiteral("CWX")};
    std::optional<CwTextControl> cwTextControl;
    std::optional<CwStoredMacrosControl> cwStoredMacrosControl;
    int cwTextMinWpm = 5;
    int cwTextMaxWpm = 100;
    int cwTextMaxMessageChars = 0;  // 0 = backend has no fixed whole-message limit
    // Empty means the backend accepts its existing command-plane character
    // contract. Non-empty lets protocol adapters reject text synchronously
    // instead of reporting success for a message the radio will alter/refuse.
    QString cwTextAllowedCharacters;
    bool cwTextHasProgress = true;
    bool cwTextHasStoredMacros = true;
    bool cwTextSupportsLive = true;
    bool cwTextSupportsSpeedModifiers = true;

    // The radio records and plays voice-keyer messages (Flex `dvk`). Evaluated before
    // DvkAvailabilityGate's SmartSDR+ entitlement check, whose fail-open rule for an
    // unknown entitlement (#4210) only makes sense on a Flex.
    bool hasVoiceKeyer = false;

    // Full duplex via `radio set full_duplex_enabled=` (Flex). Gates the status-bar
    // FDX indicator.
    bool hasFullDuplex = false;

    // The radio accepts installable waveform/mode plugins (SmartSDR waveforms),
    // so a client can offer to manage them. Also gates the AetherModem D-STAR
    // tab: that page drives the local ThumbDV helper against a SmartSDR D-STAR
    // waveform, which is empty on every family that cannot load waveforms.
    bool hasWaveforms = false;
    // The radio keeps an environment per Docker waveform container and can
    // recreate a container with a new one (Flex `waveform env …` / `waveform
    // recreate`, SmartSDR 4.3.16+, on a platform with a Waveform Processor).
    // Engaged gates WaveformEnvRequest and the Waveforms dialog's Environment…
    // action; meaningless unless hasWaveforms is also true.
    struct WaveformEnvControl {};
    std::optional<WaveformEnvControl> waveformEnvControl;
    // The radio lets this client host a waveform in-process: it offers the
    // waveform's mode in each slice's mode list and exchanges the slice's
    // passband with the client (Flex Waveform API, `waveform create` from this
    // connection). Engaged gates WaveformSessionRequest; maxSessions is how many
    // the backend will hold open at once. Flex engages it on a LAN session only
    // (a VPN to the radio's network counts): over SmartLink the radio sends no
    // waveform data to the client, so LAN-only is by design (RADE V2 design doc
    // §6 decision 11, §16 Q12).
    struct WaveformHost { int maxSessions{1}; };
    std::optional<WaveformHost> waveformHost;
    // Predistortion computed on this computer can take over a slice's transmit
    // audio (PredistortionRequest). built: this build of the app contains it.
    // measured: it was shown to work on this model with a power meter and a
    // dummy load; on any other model the app says that it was not.
    struct DesktopPredistortion {
        bool built{false};
        bool measured{false};
    };
    std::optional<DesktopPredistortion> desktopPredistortion;
    // The radio keeps its own list of NTP time sources that a client can list,
    // add, remove, enable and disable (Flex `ntp_sources …`, SmartSDR 4.3.16+ on
    // every platform, FLEX-6000 included). Engaged gates NtpSourceRequest and the
    // Radio Setup Time page; maxSources is the radio's ceiling.
    struct NtpSourceControl { int maxSources{10}; };
    std::optional<NtpSourceControl> ntpSourceControl;

    // Several GUI clients can hold independent sessions on the radio at once,
    // each with its own slices and audio streams (SmartSDR multiFLEX). A backend
    // that serves exactly one client reports false and the multi-client
    // configuration UI goes away.
    bool hasMultiClientSessions = false;

    // SpotHub spots must stay in the client's SpotModel rather than being
    // published through the radio's command plane. True for a backend whose
    // radio protocol has no compatible spot service and which explicitly
    // chooses the existing passive-local fallback. False preserves the
    // operator's Passive toggle and every existing radio-publication path.
    //
    // This is intentionally a backend policy, not a `family == "icom"` check
    // above the seam. Icom declares its CI-V limitation with it, and HL2 its
    // missing command plane, without changing Flex or Sim spot behavior.
    bool alwaysUseClientSideSpots = false;

    // The radio reports position/time from an on-board GNSS receiver (live GPS
    // readout and location dashboard). Not the operator's configured grid square,
    // which must never be gated on this.
    bool hasGpsLocation = false;

    // Optional detail planes within the location dashboard. Keeping them
    // separate prevents a radio that reports coordinates from being presented
    // as a GPSDO or as a source of satellite-count telemetry.
    bool hasGpsSatelliteTelemetry = false;
    bool hasGpsFrequencyReference = false;

    // The radio owns configurable GPS/NTP clock settings and reports their
    // read-back state. This is an NTP CLIENT capability; hasNtpServer in the
    // legacy Flex model table describes the distinct server role.
    bool hasGpsTimeConfiguration = false;
    // The radio contains GPS/GNSS hardware and therefore has a meaningful GPS
    // setup surface. This is deliberately separate from hasGpsLocation: an
    // IC-705 has an internal GPS receiver (this flag drives its Radio Setup
    // page) and also reports live position/time through 23 00 (hasGpsLocation
    // drives the dashboard). A future model may truthfully declare only the
    // hardware half, so the two claims stay independent.
    bool hasGpsHardware = false;
    bool gpsHardwareRequiresPresence = false; // family declaration is conditional per unit

    // Vendor-specific capabilities, keyed by extension namespace. Clients that
    // don't understand a namespace ignore it; a backend never puts core-profile
    // fields here. Example: {"flex": {"multiFlex": true, "guiClientId": "…"}}.
    QVariantMap extensions;

    // The vendor-extension namespaces this backend implements (for the
    // capability handshake). A client can pre-check before issuing
    // invokeExtension(ns, …).
    QVector<QString> extensionNamespaces;
};

Q_DECLARE_OPERATORS_FOR_FLAGS(RadioCapabilities::ClientSettingsDomains)


// Whether `mode` is receive-only on this radio. An empty mode (no slice) is not;
// case-insensitive because the automation bridge upper-cases its input.
inline bool modeIsReceiveOnly(const RadioCapabilities& caps, const QString& mode)
{
    return !mode.isEmpty() && caps.receiveOnlyModes.contains(mode, Qt::CaseInsensitive);
}
}  // namespace AetherSDR
