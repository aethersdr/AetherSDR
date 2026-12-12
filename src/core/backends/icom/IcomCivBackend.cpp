#include "core/backends/icom/IcomCivBackend.h"

#include <QPointer>

#include <QDateTime>
#include <QHash>
#include <QHostInfo>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <QVariant>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <optional>
#include <utility>
#include <span>

#include "core/AppActivity.h"
#include "core/backends/icom/IcomControls.h"
#include "core/backends/icom/IcomSettings.h"
#include "core/CtcssTones.h"
#include "core/DtcsCodes.h"
#include "core/aprs/AprsPacket.h"
#include "core/Resampler.h"
#include "core/TxVoiceProcessor.h"
#include "core/tnc/Ax25AudioCapture.h"

namespace AetherSDR::icom {
namespace {

struct TrackedStateField {
    const char* key;
    const char* label;
    // Whether a stale value here should drop trackedStateReady. Squelch does
    // not: it is re-polled only on profiles with pollCwSquelchAndTxBandwidth
    // (IC-7300MK2), so elsewhere it goes stale after connect on a healthy
    // radio (#5516). Its field and accurate `stale` are still reported.
    bool gatesReadiness;
};

constexpr TrackedStateField kTrackedStateFields[] = {
    {"frequency", "frequencyHz", true}, {"mode", "modeDataFilter", true},
    {"civ.20.3", "squelchPercent", false}, {"civ.22.18", "agcCode", true},
    {"civ.20.10", "rfPowerPercent", true}, {"ptt", "ptt", true}};

// The pan intents are the two that most need to say what they DECIDED rather
// than what they were asked, because both of them deliberately do something
// other than the literal request: one refuses, the other quantises.
Q_LOGGING_CATEGORY(lcIcomPan, "aether.icom.pan")

// Link health. Separate from the pan category because the one thing anyone
// wants to switch on after a hang is the stall warning, and nothing else.
Q_LOGGING_CATEGORY(lcIcomLink, "aether.icom.link")
Q_LOGGING_CATEGORY(lcIcomScheduler, "aether.icom.scheduler")
Q_LOGGING_CATEGORY(lcIcomIncident, "aether.icom.incident")

constexpr int kStandbyDisconnectTimeoutMs = 1500;

// Which CI-V address we ended up talking to, and why. Its own category because
// a wrong address is SILENT — the radio simply never answers — so when the
// symptom is "connected but nothing works", this is the one trace that
// distinguishes a wrong address from a dead command plane, and nobody wants the
// meter traffic alongside it.
Q_LOGGING_CATEGORY(lcIcomAddr, "aether.icom.address")

// Why a key request did NOT reach the radio. Its own category for the same
// reason the address has one: a refusal is silent from the operator's side —
// PTT, and nothing happens — and the trace that names the reason is the
// difference between a deliberate gate and a dead command plane.
Q_LOGGING_CATEGORY(lcIcomTx, "aether.icom.tx")

// Every CI-V frame, both directions, as hex. Unlike the `civ trace` ring, the
// log survives disconnect, and it separates "never sent", "never answered" and
// "answer rejected by our decode".
Q_LOGGING_CATEGORY(lcIcomCiv, "aether.icom.civ")

// Metering is examined this often; the MeterPoller decides what is actually
// due. This is ALSO the scheduler's pump, which is why it is 10 ms and not the
// 40 ms the meter intervals alone would justify: IcomCivScheduler releases at
// most one frame per kSlotMs (25 ms), and a tick slower than the slot would
// stretch the effective dispatch interval to tick + slot. At 10 ms the pump
// costs a `due()` scan and one takeNext() on an empty queue, and the slot —
// not this timer — remains what paces the wire.
constexpr int kMeterTickMs = 10;
constexpr std::array<std::uint8_t, 5> kTxOnlyMeterSubs{{
    meter::kPower,
    meter::kSwr,
    meter::kAlc,
    meter::kComp,
    meter::kId,
}};
// Transport counters publish on a FIXED cadence, not on receive: "nothing
// arrived this second" is the observation the heartbeat's alarm path waits for,
// and a backend that emits only on receive can never report its own silence.
constexpr int kLinkTickMs = 1000;
// How far the operator may drag before it counts as a tune, as a fraction of
// the scope's HALF-span (m_scopeSpanHz). See setPanCenter for why a dead
// zone is needed at all: a click with a pixel of hand movement arrives as a
// centre request, and without this every stray click moved the dial.
constexpr double kPanDragDeadZoneFraction = 0.01;
// Fixed / SCROLL-F windows are stored presets (27 1E), so gestures write at
// most this often; the latest target always wins.
// How long the view holds a written window, from the moment the write goes on
// the wire, before believing sweeps again; and the bound while it is queued.
constexpr int kScopeEdgeHoldMs = 1000;
constexpr int kScopeEdgeQueuedHoldMs = 8000;
// A sweep within this of the written edges has arrived (whole-kHz edges).
constexpr std::int64_t kScopeEdgeMatchHz = 1000;
// The all-zero sweep that answers a 27 1E arrives within this.
constexpr int kScopeBlankSweepMs = 300;
// Sweeps still carry the old mode this long after the operator picks one.
constexpr int kScopeModeRequestGraceMs = 1500;
// IC-9700 Dual scope interleaves MAIN and SUB sweeps; the other scope's selector
// is a MAIN/SUB switch only once ours has been silent this long.
constexpr int kScopeSelectorSwitchMs = 1000;
// The menu's choices, by index: the order is the contract with the menu.
constexpr int kScopeModeIndexCenter = 0;
constexpr int kScopeModeIndexScrollF = 1;
constexpr int kScopeModeIndexFixed = 2;
// Follow for VFO moves AetherSDR did not command: entering the outer zone pans
// so the VFO sits the inset inside that edge. SCROLL-F itself waits until the
// VFO is off screen and then jumps a whole width.
constexpr double kScopeFollowZoneFraction = 0.10;
constexpr double kScopeFollowInsetFraction = 0.25;
// In SCROLL-F the radio pages straight back when a drag leaves the VFO off
// screen, so a drag stops with the VFO this far inside the window.
// A frequency echo matching one of our tunes this recent is ours, not the dial.
constexpr qint64 kScopeCommandedTuneMs = 2000;
// The newest tune's echo can trail a fast spin by seconds on the 03 poll.
constexpr qint64 kScopeCommandedTuneEchoMs = 10000;
// A Drag centre this soon after one of our tunes is an edge-pan tracking the VFO.
constexpr qint64 kScopeEdgePanTrackMs = 500;
constexpr std::size_t kScopeCommandedTuneRing = 32;

AetherSDR::icom::ScopeMode scopeWireModeFor(AetherSDR::icom::IcomCivBackend::ScopeView view)
{
        using AetherSDR::icom::ScopeMode;
    switch (view) {
    case IcomCivBackend::ScopeView::Center:  return ScopeMode::Centre;
    case IcomCivBackend::ScopeView::Fixed:   return ScopeMode::Fixed;
    case IcomCivBackend::ScopeView::ScrollF: break;
    }
    return ScopeMode::ScrollF;
}

int scopeModeIndexFor(AetherSDR::icom::IcomCivBackend::ScopeView view)
{
        switch (view) {
    case IcomCivBackend::ScopeView::Center:  return kScopeModeIndexCenter;
    case IcomCivBackend::ScopeView::Fixed:   return kScopeModeIndexFixed;
    case IcomCivBackend::ScopeView::ScrollF: break;
    }
    return kScopeModeIndexScrollF;
}

const char* scopeViewName(AetherSDR::icom::IcomCivBackend::ScopeView view)
{
        switch (view) {
    case IcomCivBackend::ScopeView::Center:  return "Center";
    case IcomCivBackend::ScopeView::Fixed:   return "Fixed";
    case IcomCivBackend::ScopeView::ScrollF: break;
    }
    return "SCROLL-F";
}

QString priorityName(IcomCivScheduler::Priority priority)
{
    switch (priority) {
    case IcomCivScheduler::Priority::Emergency:   return QStringLiteral("emergency");
    case IcomCivScheduler::Priority::Operator:    return QStringLiteral("operator");
    case IcomCivScheduler::Priority::Maintenance: return QStringLiteral("maintenance");
    case IcomCivScheduler::Priority::Control:     return QStringLiteral("control");
    case IcomCivScheduler::Priority::Ptt:         return QStringLiteral("ptt");
    case IcomCivScheduler::Priority::ActiveMeter: return QStringLiteral("active-meter");
    }
    return QStringLiteral("unknown");
}

QString completionName(IcomCivScheduler::Completion completion)
{
    switch (completion) {
    case IcomCivScheduler::Completion::Reply:          return QStringLiteral("reply");
    case IcomCivScheduler::Completion::StaleReply:     return QStringLiteral("stale-reply");
    case IcomCivScheduler::Completion::LateReply:      return QStringLiteral("late-reply");
    case IcomCivScheduler::Completion::LateStaleReply: return QStringLiteral("late-stale-reply");
    case IcomCivScheduler::Completion::Timeout:        return QStringLiteral("timeout");
    case IcomCivScheduler::Completion::Displaced:      return QStringLiteral("displaced");
    case IcomCivScheduler::Completion::NoReply:        return QStringLiteral("no-reply");
    }
    return QStringLiteral("unknown");
}

QString formatNetworkAddress(const std::array<std::uint8_t, 4>& octets)
{
    return QStringLiteral("%1.%2.%3.%4")
        .arg(static_cast<int>(octets[0]))
        .arg(static_cast<int>(octets[1]))
        .arg(static_cast<int>(octets[2]))
        .arg(static_cast<int>(octets[3]));
}

QByteArray floatBytes(const std::vector<float>& v)
{
    return {reinterpret_cast<const char*>(v.data()),
            static_cast<qsizetype>(v.size() * sizeof(float))};
}

const FmRepeaterProfile* basicFmProfileFor(const IcomModel* model) noexcept
{
    if (!model) {
        return nullptr;
    }
    const IcomModelProfile& profile = profileFor(*model);
    if (!profile.supports(IcomFeature::FmRepeaterBasic) || !profile.fmRepeater) {
        return nullptr;
    }
    return &*profile.fmRepeater;
}

const FmRepeaterProfile* extendedFmReadbackProfileFor(
    const IcomModel* model) noexcept
{
    if (!model) {
        return nullptr;
    }
    const IcomModelProfile& profile = profileFor(*model);
    if (!profile.supports(IcomFeature::FmRepeaterExtendedReadback)
        || !profile.fmRepeater) {
        return nullptr;
    }
    return &*profile.fmRepeater;
}

const FmRepeaterProfile* ctcssRxProfileFor(const IcomModel* model) noexcept
{
    if (!model) {
        return nullptr;
    }
    const IcomModelProfile& profile = profileFor(*model);
    if (!profile.supports(IcomFeature::FmRepeaterCtcssRx) || !profile.fmRepeater
        || !profile.fmRepeater->hasTxCtcss || !profile.fmRepeater->hasRxCtcss) {
        return nullptr;
    }
    return &*profile.fmRepeater;
}

bool supportsTransmitFrequencyCheck(const IcomModel* model) noexcept
{
    if (!model) {
        return false;
    }
    const IcomModelProfile& profile = profileFor(*model);
    const FmRepeaterProfile* fm = basicFmProfileFor(model);
    return profile.supports(IcomFeature::TxFrequencyCheck) && fm && fm->hasXfc;
}

bool isCanonicalCtcssTone(double hz)
{
    return std::isfinite(hz) && isCtcssFrequency(hz);
}

QString gpsCoordinateText(double value, bool longitude)
{
    const QChar hemisphere = longitude
        ? (value < 0.0 ? QLatin1Char('W') : QLatin1Char('E'))
        : (value < 0.0 ? QLatin1Char('S') : QLatin1Char('N'));
    const double absolute = std::abs(value);
    const int degrees = static_cast<int>(absolute);
    const double minutes = (absolute - degrees) * 60.0;
    return QStringLiteral("%1 %2 %3")
        .arg(hemisphere)
        .arg(degrees)
        .arg(minutes, 0, 'f', 3);
}

// Every position readout goes blank together: a stale coordinate surviving
// "GPS off" would keep the dashboard, APRS beacon and status bar on the last
// fix. One writer so a new GpsDelta field cannot be cleared on one path only.
void clearGpsPosition(GpsDelta& d)
{
    d.positionValid = false;
    d.grid = QString();
    d.altitude = QString();
    d.lat = QString();
    d.lon = QString();
    d.time = QString();
    d.date = QString();
    d.speed = QString();
    d.track = QString();
}

bool validNtpServer(const QString& address)
{
    if (address.isEmpty() || address.size() > 64) {
        return false;
    }
    for (const QChar ch : address) {
        if (!(ch.isLetterOrNumber() && ch.unicode() < 128)
            && ch != QLatin1Char('.') && ch != QLatin1Char('-')) {
            return false;
        }
    }
    return true;
}

SquelchLevelScale measuredSquelchScale(const SquelchScaleProfile& profile)
{
    SquelchLevelScale sql;
    sql.offsetDb = profile.offsetDb;
    sql.dbPerStep = profile.dbPerStep;
    for (const std::string_view mode : profile.modes) {
        sql.modes.append(QString::fromUtf8(mode.data(), static_cast<qsizetype>(mode.size())));
    }
    sql.autoSquelch = false;
    return sql;
}

}  // namespace

IcomCivBackend::IcomCivBackend(QObject* parent)
    : IRadioBackend(parent), m_model(&unknownModel())
{
    // Monotonic clock: every timestamp here is an interval (dispatch slot,
    // timeout, poll period, stall threshold). A backward wall-clock step would
    // make every `now - then` negative and freeze the whole CI-V scheduler.
    m_clock.start();
    m_diagnosticInstanceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_civScheduler.setMaxReadInFlight(1);

    m_civPaceTimer = new QTimer(this);
    m_civPaceTimer->setSingleShot(true);
    m_civPaceTimer->setTimerType(Qt::PreciseTimer);
    connect(m_civPaceTimer, &QTimer::timeout, this, [this]() { pumpCiv(nowMs()); });

    // TUNE is its own audio source. In particular it must keep producing when
    // PC Audio is disabled and AudioEngine has no capture callback to deliver.
    // One 20 ms callback maps to one complete 48 kHz radio audio frame.
    m_tuneTimer = new QTimer(this);
    m_tuneTimer->setTimerType(Qt::PreciseTimer);
    m_tuneTimer->setInterval(kTuneToneFrameMs);
    connect(m_tuneTimer, &QTimer::timeout, this, &IcomCivBackend::onTuneAudioTick);

    m_txTripletFlushTimer = new QTimer(this);
    m_txTripletFlushTimer->setSingleShot(true);
    m_txTripletFlushTimer->setTimerType(Qt::PreciseTimer);
    connect(m_txTripletFlushTimer, &QTimer::timeout, this, &IcomCivBackend::flushTxTripletBatch);
}

qint64 IcomCivBackend::nowMs() const
{
    return m_clock.elapsed();
}

IcomCivBackend::~IcomCivBackend()
{
    discardTxTripletBatch();
    resetReceiveMeterLeases(false);
    if (m_civPaceTimer) {
        m_civPaceTimer->stop();
    }
    cancelPendingHostLookup();
    stopAndDestroySession();
    finishAx25PostResampleCapture();
    // QObject direct connections may run while this destructor body is still
    // active, so terminate before member destruction begins. The scheduler is
    // reset before results are emitted (terminateScheduler), which makes a
    // re-entrant observer unable to have newly queued work erased afterward.
    terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                       SchedulerWaiterOutcome::Cancelled);
}

// ---------------------------------------------------------------------------
// Capability
// ---------------------------------------------------------------------------

RadioCapabilities IcomCivBackend::capabilities() const
{
    const IcomModel& m = *m_model;
    const IcomModelProfile& profile = profileFor(m);
    RadioCapabilities c;
    c.broadcastFmReceive = std::nullopt;
    c.fmDtcsCodes = {};
    c.family = QStringLiteral("icom");
    c.cwReceiveControl = std::nullopt;
    c.panDisplayControl = PanDisplayControl{{PanDisplayField::Geometry, PanDisplayField::RfGain},
        {PanGeometryComponent::Center, PanGeometryComponent::Bandwidth}};
    if (profile.selectedBandDualwatch) {
        c.panDisplayControl->fields.remove(PanDisplayField::RfGain);
    }
    c.sessionControl = std::nullopt;  // no SmartSDR client session to bootstrap
    c.panLifecycleControl = hasDualReceivers()
        ? std::optional{PanLifecycleControl{PanLifecycleControl::Creation::Native,
            {PanLifecycleAction::Create, PanLifecycleAction::Remove}}} : std::nullopt;
    // No Flex stream plane: receive audio is native and graphic EQ is host-side.
    c.audioStreamControl = std::nullopt;
    c.radioGraphicEqControl = std::nullopt;
    c.manufacturer = QStringLiteral("Icom");
    c.model = QString::fromUtf8(m.name.data(), static_cast<int>(m.name.size()));

    c.canCreateSlices = false;
    c.maxSlices = profile.selectedBandDualwatch ? 1 : m.receivers;
    // Capacity follows implemented simultaneous scopes, independently of
    // hardware receiver count (the IC-9700 still has one selectable scope).
    c.maxPanadapters = m.hasScope ? (hasDualReceivers() ? 2 : 1) : 0;
    c.tuningMinHz = static_cast<double>(m.tuningMinHz);
    c.tuningMaxHz = static_cast<double>(m.tuningMaxHz);
    c.sliceFrequencyControl = {SliceFrequencyControl::Authority::Radio,
                               static_cast<qint64>(m.tuningMinHz),
                               static_cast<qint64>(m.tuningMaxHz)};
    // CI-V mode/filter presets and scope geometry need profile-specific
    // contracts before the daemon can safely offer these generic intents.
    c.receiveModeControl = std::nullopt;
    c.receiveFilterControl = std::nullopt;
    c.receiveAudioControl = std::nullopt;
    c.receiveAudioExport = std::nullopt; // native DAX export not qualified for this backend
    // RS-BA1 UDP audio traverses Wi-Fi/LAN links with periodic burst stalls;
    // prefill and cap the host playout queue for both mono and stereo sessions.
    c.receiveAudioPlayout = m_session && m_session->rxChannels() > 0
        ? std::optional{ReceiveAudioPlayout{200, 400}} : std::nullopt;
    c.dspParameterReset = std::nullopt;
    c.receivePanCenterControl = std::nullopt;
    c.receivePanBandwidthControl = std::nullopt;
    // One active transverter is model-wide state, so only a model that shows
    // one receiver is qualified: a second receiver's report would clear it.
    // The IC-9700 has two receivers but no dual-receiver profile, so the slice
    // count is checked here too, not only in RadioModel (#7660).
    if (!hasDualReceivers() && c.maxSlices <= 1) {
        c.clientTransverters = ClientTransverterSupport{};
    }

    const std::span<const IcomBand> bands = bandsFor(m);
    c.declaredBandRanges.reserve(static_cast<int>(bands.size()));
    for (const IcomBand& band : bands) {
        c.declaredBandRanges.append(DeclaredBandRange{
            QString::fromUtf8(band.name.data(), static_cast<int>(band.name.size())),
            static_cast<double>(band.lowHz),
            static_cast<double>(band.highHz)});
    }

    c.canTransmit = m.hasTransmit;
    c.txPowerMaxWatts = m.txPowerMaxWatts;
    // setKeying() is intent; the decoded CI-V `1C 00` readback is the keyed
    // state. AetherModem waits for that edge before releasing sample zero, and
    // RadioModel does not synthesise a command-edge fallback here.
    c.hasRadioPttReadback = true;
    c.radioPttObservation = std::nullopt;   // the full readback above covers it
    c.txSliceControl = std::nullopt;
    // Official CI-V guides for both network targets define command 17 text
    // keying and 17 FF abort. Keep other model profiles dark until verified.
    c.hasRadioSideCwKeyer = profile.cwTextKeyer.has_value();
    c.cwTextControl = std::nullopt;
    c.hostCwKeyingControl = std::nullopt;
    c.cwTextKeyerName = QStringLiteral("CWK");
    c.cwTextMinWpm = profile.cwTextKeyer ? profile.cwTextKeyer->minWpm : 6;
    c.cwTextMaxWpm = profile.cwTextKeyer ? profile.cwTextKeyer->maxWpm : 48;
    // CI-V 14 0C and 14 09 use these physical endpoints; the UI must
    // advertise the same limits as setCwSpeed()/setCwPitch().
    c.cwSpeedMinWpm = 6;
    c.cwSpeedMaxWpm = 48;
    c.cwPitchMinHz = 300;
    c.cwPitchMaxHz = 900;
    c.cwPitchStepHz = profile.cwPitchStepHz > 1 ? profile.cwPitchStepHz : 10;
    c.cwTextMaxMessageChars = profile.cwTextKeyer
        ? profile.cwTextKeyer->maxMessageChars : 30;
    c.cwTextAllowedCharacters =
        QStringLiteral("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz/'()?=+.\"-@^, :");
    c.cwTextHasProgress = false;
    c.cwTextHasStoredMacros = false;
    c.cwTextSupportsLive = false;
    c.cwTextSupportsSpeedModifiers = false;

    // Published from the model's own band table rather than a second hand-kept
    // list, so the ceilings and the tune guard can never describe different
    // hardware. IC-705 additionally opts into one continuous rated-output
    // range so its verified 10 W ceiling drives the low-power face. Other
    // continuous-range models keep an empty vector and their prior UI path.
    c.txPowerBands = {};
    c.txPowerBands.reserve(static_cast<int>(bands.size()));
    if (m.hasTransmit) {
        for (const IcomBand& band : bands) {
            c.txPowerBands.append(TxPowerBand{static_cast<double>(band.lowHz),
                                              static_cast<double>(band.highHz),
                                              band.maxWatts});
        }
    }
    if (bands.empty() && profile.meters.scaleForwardPowerToRatedOutput
        && m.hasTransmit && m.txPowerMaxWatts > 0.0) {
        c.txPowerBands.append(TxPowerBand{c.tuningMinHz, c.tuningMaxHz,
                                          m.txPowerMaxWatts});
    }
    c.forwardPowerRequiresSmoothing = profile.meters.powerConversion
        != MeterCalibrationProfile::PowerConversion::RelativePercentOfBandRating;
    // rfPower() is filled from a CI-V RF-power level READ (level::kRfPower), not
    // from what this client asked for, so it is confirmed radio state (#5518).
    if (m.hasTransmit) {
        c.transmitDriveControl = RadioCapabilities::TransmitDriveControl{
            SliceFrequencyControl::Authority::Radio, /*tunePowerAppliesLive=*/true};
    }

    // Modes this radio receives but cannot transmit in (e.g. IC-705 WFM,
    // #5040), derived from the same functions as the mode list. RadioModel's
    // key guards read this and own the operator-visible refusal;
    // refuseKeyingInReceiveOnlyMode() is the wire backstop. Empty for the
    // unknown model, which already reports canTransmit=false.
    for (const std::string_view mode : modeListFor(m))
        if (icom::modeIsReceiveOnly(m, mode))
            c.receiveOnlyModes << QString::fromUtf8(mode.data(),
                                                    static_cast<int>(mode.size()));

    if (basicFmProfileFor(m_model)) {
        c.fmTonePresentation = FmTonePresentation::Legacy;
    }
    const FmRepeaterProfile* repeaterProfile = basicFmProfileFor(m_model);
    c.hasFmRepeaterOffset = repeaterProfile && repeaterProfile->hasDuplex;
    if (ctcssRxProfileFor(m_model)) {
        c.fmTonePresentation = FmTonePresentation::Ctcss;
        const FmRepeaterProfile* fm = extendedFmReadbackProfileFor(m_model);
        if (fm && fm->hasDtcs) {
            for (const std::string_view mode : fm->accessModes) {
                c.fmToneModes << QString::fromUtf8(
                    mode.data(), static_cast<int>(mode.size()));
            }
            for (const int code : kDtcsCodes) {
                c.fmDtcsCodes << code;
            }
        } else {
            c.fmToneModes = {QStringLiteral("off"), QStringLiteral("ctcss_tx"),
                             QStringLiteral("ctcss_rx"), QStringLiteral("ctcss_txrx")};
        }
    }

    // The scope scale is OURS, not the radio's: it comes from ScopeCalibration
    // (floor/span, shifted by the radio's own reference level), and there is no
    // CI-V command to set a display dBm range — this backend has no consumer for
    // one. Leaving this true made the noise-floor auto-adjust chase an echo that
    // can never arrive; see RadioCapabilities::radioOwnsDbmScale.
    c.radioOwnsDbmScale = false;

    // The RADIO modulates. Contrast the HL2, where the host does — this drives
    // the mic-source list and the PC-audio lock, so getting it wrong opens the
    // host microphone on a radio that will never use it.
    c.hostModulates = false;

    // ...but the host still SHIPS the audio. The radio modulates from PCM we
    // send over its own UDP stream, so the transmit capture and DSP chain must
    // run here even though no modulator does.
    c.takesTxAudioOverSeam = m.hasTransmit;

    // NR / NB / notch are 0x16 commands executed in the radio's own firmware.
    c.hasRadioSideDsp = !profile.selectedBandDualwatch;

    // ...but NOT FlexRadio's particular set of it. NRL, ANFL and ANFT are WDSP
    // LMS/FFT filters with no register anywhere on this radio, so before this
    // flag existed hasRadioSideDsp lit up three buttons that reached nothing —
    // the operator toggles them, the setting persists, the audio is unchanged.
    c.hasLmsNoiseFilters = false;
    // Same split: APF is Flex `slice set <n> apf=`. No CI-V register for it.
    c.hasAudioPeakingFilter = false;

    // The radio's own single in-passband notch: 16 48 enables it, 14 0D places
    // it, 16 57 picks one of three widths. Not a TNF and not the auto notch —
    // see the capability's own note.
    c.hasManualNotch = !profile.selectedBandDualwatch;
    if (m.hasTransmit) {
        c.speechProcessorControl = RadioCapabilities::SpeechProcessorControl{
            profile.speechProcessorLevelMaximum,
            QString::fromUtf8(
                profile.speechProcessorLabel.data(),
                static_cast<qsizetype>(profile.speechProcessorLabel.size()))};
    } else {
        c.speechProcessorControl = std::nullopt;
    }
    // Publish the momentary UI only when the active model profile attests both
    // the XFC command family and the FM facet's release contract. An address is
    // identity, not evidence that a command shape is supported.
    c.hasTransmitFrequencyCheck = supportsTransmitFrequencyCheck(&m);

    // The radio's own blanker, reached over CI-V and already covered by
    // hasRadioSideDsp. A networked Icom ships finished audio, not IQ (see
    // hasDaxStreams below), so there is nothing here for a host stage to blank
    // even if we wanted one.
    c.hasHostNoiseBlanker = false;
    // No DDC in any networked Icom's receive chain — CI-V ships finished audio
    // (see hasDaxStreams below), not a decimated IQ stream with an edge to taper.
    c.hasDdcPanEdgeRolloff = false;
    // A scope-capable model can fulfill band/segment zoom by setting its native
    // span; the radio still owns the center. The widths come from the same
    // detent table used by setPanBandwidth() and the limits status.
    if (m.hasScope) {
        const auto widths = availableBandwidthsHz();
        c.panZoomModes = RadioCapabilities::PanZoomModes{
            QStringLiteral("setPanBandwidth"),
            RadioCapabilities::PanZoomModes::Control::NativeScopeSpan,
            QVector<int>(widths.begin(), widths.end())};
    }
    // A scope with SCROLL-F and Fixed keeps its window still under a tuned VFO
    // in those modes (SCROLL-F pages only once the VFO is off screen); which
    // mode each pan is in travels on panViewHoldChanged. Center-only radios
    // follow every tune.
    c.panViewHold = scopeModesOffered()
        ? std::optional(RadioCapabilities::PanViewHold{1.0}) : std::nullopt;
    c.panFrameRateShaping = std::nullopt;  // no client owner is declared for FFT FPS
    // CI-V carries no waterfall rate: the client is the only memory it has.
    c.panWaterfallRateShaping =
        PanWaterfallRateShaping{/*clientPersistsWaterfallRate*/ true};

    // NO IQ, on any networked Icom. Not deferred — absent. See icom-oracle §8.1.
    c.hasDaxStreams = false;

    // Model-specific and source-backed. The IC-705 exposes its current
    // position/time through 23 00, but no satellite count or GPSDO/reference
    // lock. Do not lend this claim to another Icom row until its own guide has
    // been checked. hasGpsHardware is the separate Radio Setup presentation
    // claim (#5299): the IC-705 declares both, and a future Icom whose guide
    // documents a receiver but no 23 00 readout would declare only the first.
    c.hasGpsLocation = profile.supports(IcomFeature::GpsPosition);
    c.hasGpsSatelliteTelemetry = false;
    c.hasGpsFrequencyReference = false;
    c.hasGpsTimeConfiguration = profile.supports(IcomFeature::GpsTimeConfiguration);
    c.hasGpsHardware = profile.hasGpsHardware;
    c.gpsHardwareRequiresPresence = false;
    c.hasNetworkConfigurationReadback = profile.networkConfiguration.has_value();
    c.hasPrivateIpConnectionPolicy = false;

    c.hasSupplyVoltageTelemetry =
        hasVoltageCalibration(profile.meters.calibration);
    c.hasPaTemperatureTelemetry = profile.meters.hasPaTemperatureTelemetry;
    c.hasPaCurrentTelemetry = profile.meters.hasPaCurrentTelemetry
        && hasCurrentCalibration(profile.meters.calibration);
    // No supported Icom model currently publishes fan-speed telemetry. Keep
    // this family-wide and fail closed until the backend implements a real
    // CI-V fan meter; do not add speculative per-model profile surface.
    c.hasMainFanTelemetry = false;
    // CI-V 16 50 is model-profiled even though the wire shape is shared. The
    // capability stays dark for every radio whose own guide has not attested
    // the command; family membership alone is not protocol evidence.
    c.hasRadioDialLock = profile.supports(IcomFeature::DialLock);

    // ATU matching is per profile (IC-705, IC-7300/MK2, IC-7610, IC-785x, whose
    // guides document the tuner path); IC-9700 and unprofiled radios fail
    // closed. On the IC-705, `1C 01` drives an external AH-705 whose presence
    // cannot be queried, but the 1C 01 read reports tuner state truthfully.
    c.hasTuner = m.hasTransmit && profile.supports(IcomFeature::AntennaTuner);
    // The shared MEM control is a separate capability. CI-V 1C 01 exposes
    // matching state, not Flex's client-selectable memory recall/database.
    c.hasTunerMemories = false;

    // The radio chooses its own modulation input from its own menu (MOD Input
    // > DATA MOD, which must be WLAN for us to be heard at all). A client
    // cannot pick MIC / BAL / LINE / ACC, so the Phone applet collapses to PC.
    c.hasSelectableMicInputs = false;

    // No active Icom profile has a complete, evidenced DEXP SET/read-back
    // path. In particular, the IC-9700 must not inherit Flex's compander
    // surface merely because both radios perform other DSP on-radio.
    c.hasDownwardExpander = false;
    c.alcMeterUnit = QStringLiteral("Percent");
    c.compressionMaximumDb = (profile.meters.calibration == MeterCalibration::Ic7300Mk2
                              || profile.meters.calibration == MeterCalibration::Ic7851)
        ? 30.0f : 25.0f;
    c.hasAgcThreshold = false; // 16 12 selects AGC mode, not Flex AGC-T.
    c.agcModes = profile.selectedBandDualwatch ? QStringList{}
        : QStringList{QStringLiteral("slow"), QStringLiteral("med"), QStringLiteral("fast")};
    c.hasModeIndependentSquelch = profile.hasModeIndependentSquelch;
    // The 0..255 register has no published dB mapping. The IC-7300MK2's is
    // measured; the others keep Flex's scale until theirs are.
    c.squelchLevelScale = profile.squelchScale
        ? measuredSquelchScale(*profile.squelchScale)
        : legacyDbmSquelchScale();
    c.hasCwTune = profile.hasCwTune;
    // setTune() drives the ordinary TUNE producer: one sine wave. There is no
    // CI-V route for a two-tone selection on any profiled model.
    c.twoToneGenerator = std::nullopt;
    // The model name from CI-V 19 00 is this family's identity; no board record.
    c.boardIdentity = std::nullopt;
    c.firmwareUpdateSource = std::nullopt;  // reports no firmware version to compare.
    c.hasAmCarrierLevel = false; // RF power is separate; no AM carrier setter.
    // setVox implements enable/gain only; setTxMonitor writes MON and its level.
    c.voxControl = m.hasTransmit
        ? std::optional(RadioCapabilities::VoxControl{/*hasDelay*/ profile.setMenu.voxDelayItem >= 0})
        : std::nullopt;
    c.txMonitorControl = m.hasTransmit
        ? std::optional(RadioCapabilities::TxMonitorControl{})
        : std::nullopt;
    c.lineoutControl = std::nullopt;
    // No client owner is declared for "Show TX in Waterfall" on an Icom.
    c.txWaterfallClientFlag = std::nullopt;

    // THREE, and only three — and WHICH three depends on the mode. FIL1 is
    // 3.0 kHz in SSB, 1.2 kHz in CW, 9 kHz in AM and 15 kHz in FM, so a single
    // fixed list is wrong in every mode but one. This is republished on every
    // mode change (see setSliceMode / the mode decode), which is what stops the
    // filter buttons offering widths that all land on the same slot.
    //
    // 1A 03 reports only the SELECTED slot's actual width. Replace that slot's
    // factory value once the reply is current, while retaining the documented
    // defaults for the two unselected slots that the protocol cannot expose.
    if (m_model->hasScope || m_model->isKnown()) {
        const auto makeControl = [](const std::string& mode, int slot, int width) {
            RxFilterControl control;
            const auto limits = filterWidthLimitsFor(mode);
            control.minimumWidthHz = limits.minHz;
            control.maximumWidthHz = limits.maxHz;
            control.widthStepHz = limits.minHz == 200 ? 200 : 50;
            control.selectedPresetId = slot;
            for (const auto& preset : filterPresetsForMode(mode, slot, width)) {
                control.presets.append({preset.id, QStringLiteral("FIL%1").arg(preset.id), preset.widthHz});
            }
            return control;
        };
        if (hasDualReceivers()) {
            for (int receiver = 0; receiver < 2; ++receiver) {
                const ReceiverState& state = m_receivers[receiver];
                RxFilterControl control;
                if (state.modeKnown) {
                    control = makeControl(filterMode(state.mode, state.data != 0), state.filter, state.widthHz);
                    for (RxFilterPreset& preset : control.presets) {
                        const int saved = state.slotWidths[preset.id - 1];
                        if (saved > 0) { preset.widthHz = saved; }
                    }
                }
                c.sliceFilterControls.insert(receiver, control);
            }
            c.rxFilterControl = c.sliceFilterControls.value(m_dualFocus);
        } else {
            c.rxFilterControl = makeControl(currentLadderMode().toStdString(), m_filter,
                                            passbandWidthIsCurrent() ? m_ifWidthHz : 0);
        }
        if (!hasDualReceivers()) {
            auto widths = filterWidthsForMode(currentLadderMode().toStdString());
            if (widths.size() == 3 && passbandWidthIsCurrent() && m_ifWidthHz > 0 && m_filter >= 1 && m_filter <= 3) {
                widths[3 - m_filter] = m_ifWidthHz;
                std::sort(widths.begin(), widths.end());
            }
            c.rxFilterWidthsHz = QList<int>(widths.begin(), widths.end());
        } else {
            for (const auto& preset : c.rxFilterControl.presets) { c.rxFilterWidthsHz.append(preset.widthHz); }
            std::sort(c.rxFilterWidthsHz.begin(), c.rxFilterWidthsHz.end());
        }
    }

    // THE TRANSMIT PASSBAND IS A SHORT LIST, NOT A SLIDER. Published so the
    // Phone applet's low/high cut steppers walk the edges the radio HAS —
    // without this they stepped 50 Hz at a time through values it rounds away,
    // and eleven clicks out of twelve moved the label and nothing else.
    //
    // EMPTY FOR AN UNREAD MODEL, which is what leaves the control continuous
    // and, correctly, unwired: setTxFilter() declines there too, so the two
    // agree rather than the UI promising what the backend refuses.
    if (const auto tbw = txBandwidthProfileFor(*m_model)) {
        c.hasTxFilterControls = true;
        c.txFilterLowEdgesHz  = QList<int>(tbw->lowEdgesHz.begin(), tbw->lowEdgesHz.end());
        c.txFilterHighEdgesHz = QList<int>(tbw->highEdgesHz.begin(), tbw->highEdgesHz.end());
    } else {
        c.hasTxFilterControls = false;
    }

    c.hasProfiles = false;
    c.hasWaveforms = false;
    c.hasMultiClientSessions = false;
    // CI-V has no radio-side spot publication/status service. Keep SpotHub
    // entries in AetherSDR's existing passive SpotModel so they remain visible
    // without sending Flex `spot add` commands into this backend.
    c.alwaysUseClientSideSpots = true;
    c.hasRadioSideWaterfallAutoBlack = false;
    const MemoryProfile* memory = m_model && profileFor(*m_model).memory
        ? &*profileFor(*m_model).memory : nullptr;
    // The AetherSDR memory model is always the shared client database for
    // Icom. A model-specific codec only adds an explicit radio-to-database
    // Sync source; it does not hand ownership of the working store to the
    // radio.
    c.persistsMemories = false;
    c.canWriteMemories = false;
    c.canApplyMemories = false;
    c.canRefreshMemories = memory != nullptr;
    if (memory) {
        c.memoryGroupColumnTitle = QString::fromLatin1(memory->groupColumnTitle.data(),
            static_cast<qsizetype>(memory->groupColumnTitle.size()));
        c.memoryRefreshRequiresGroup = memory->requiresGroupSelection;
        if (memory->firstGroup >= 0) {
            for (int group = memory->firstGroup; group <= memory->lastGroup; ++group) {
                c.memoryGroups << QString::fromStdString(memoryGroupName(memory->dialect, group));
            }
        }
    }

    // Standby is available only through the checked disconnect sequence.
    c.canReboot = false;
    c.hasRemoteOnControl = false;
    c.canUpgradeFirmware = false;
    c.hasSmartLink = false;
    c.hasLicenseInfo = false;
    c.hasClientNetworkConfig = false;
    c.hasFlexControlIntegration = false;
    c.hasAudioCompression = false;
    c.hasSharpFilters = false;
    c.usesVita49Transport = false;

    // EMPTY, and load-bearing. An Icom remembers its own frequency, mode and
    // filter across power cycles and reports them on request, so Constitution
    // II/III says the client must not re-assert them. This backend READS state
    // at connect; it never pushes a restored one.
    c.clientSettingsDomains = {};
    c.extensionNamespaces << QStringLiteral("icom");

    return c;
}

void IcomCivBackend::publishCapabilities()
{
    // A model correction can withdraw XFC while an ON write is in flight.
    // Capability gates future presses, not the release obligation created by
    // an earlier one, so queue OFF before publishing the narrower profile.
    if (m_connected && m_xfcReleaseRequired
        && !supportsTransmitFrequencyCheck(m_model)) {
        setTransmitFrequencyCheck(false);
    }
    if (!extendedFmReadbackProfileFor(m_model)) {
        m_repeaterAccess.reset();
        m_repeaterRxToneHz.reset();
        m_repeaterDtcsCode.reset();
        m_repeaterDtcsTxReverse.reset();
        m_repeaterDtcsRxReverse.reset();
        m_repeaterTxFrequencyHz.reset();
    }
    emit capabilitiesChanged();
}

void IcomCivBackend::publishIdentity()
{
    RadioDelta r;
    const QString modelName = QString::fromUtf8(m_model->name.data(),
                                                static_cast<int>(m_model->name.size()));
    r.model = modelName;
    // The RS-BA1 handshake carries the radio's operator-configured Network
    // Radio Name. It is the Icom equivalent of the nickname this neutral delta
    // exposes, and is distinct from both the network hostname and the station
    // callsign. Fall back to the CI-V-resolved model only when the radio leaves
    // that field blank; never retain ConnectionPanel's generic "Icom" seed.
    r.nickname = m_deviceName.isEmpty() ? modelName : m_deviceName;
    // ALWAYS SET, even when the row declares nothing. bandsRaw is a present-only
    // field, so omitting it leaves whatever the last radio declared standing —
    // and an empty declaration is a real answer here: it means "use the built-in
    // HF grid", which is right for every HF-only row in the table.
    r.bandsRaw = QString::fromUtf8(m_model->bands.data(),
                                   static_cast<int>(m_model->bands.size()));
    emit radioChanged(r);
}

void IcomCivBackend::publishScopeDbmRange()
{
    // kUnknown has hasScope=false, so this is a quiet no-op on a backend whose
    // radio has not identified itself yet — which is correct: there is no scope
    // to draw an axis for, and the connect path publishes once the model is
    // known. (m_model is never null; the constructor seeds it with
    // unknownModel().)
    if (!m_model->hasScope)
        return;

    // Must match ScopeCalibration::toDbm(), sign included: it maps a sample to
    // `floorDbm + (v/max)*spanDb - referenceDb`, so the axis subtracts
    // referenceDb too.
    if (hasDualReceivers()) {
        for (int receiver = 0; receiver < 2; ++receiver) {
            if (!m_receivers[receiver].visible) { continue; }
            const ScopeCalibration& calibration = m_receivers[receiver].calibration;
            const double floor = calibration.floorDbm - calibration.referenceDb;
            emit panRangeChanged(QString::number(receiver), floor, floor + calibration.spanDb);
        }
        return;
    }
    const double floorDbm = m_scopeCal.floorDbm - m_scopeCal.referenceDb;
    emit panRangeChanged(panId(), floorDbm, floorDbm + m_scopeCal.spanDb);
}

QString IcomCivBackend::currentNeutralMode() const
{
    return QString::fromStdString(modeToNeutral(m_mode, m_dataMode));
}

// The mode the filter ladder is keyed on. modeToNeutral collapses RTTY/RTTY-R
// to DIGL/DIGU (no neutral RTTY), but the IC-705's RTTY ladder is
// 2.4k/500/250 versus SSB's 3.0k/2.4k/1.8k, so the ladder needs "RTTY".
std::string IcomCivBackend::filterMode(CivMode mode, bool data)
{
    if (mode == CivMode::Rtty) { return "RTTY"; }
    if (mode == CivMode::RttyR) { return "RTTYR"; }
    return modeToNeutral(mode, data);
}

QString IcomCivBackend::currentLadderMode() const
{
    return QString::fromStdString(filterMode(m_mode, m_dataMode));
}

void IcomCivBackend::publishModeState()
{
    const QString neutral = currentNeutralMode();
    if (neutral.isEmpty())
        return;   // D-STAR: a waveform, not a demodulator setting
    SliceDelta s;
    s.mode = neutral;
    // The passband travels in the same delta as the mode (SliceModel applies
    // it after the mode); the radio never sends one unprompted. The radio's
    // own width (1A 03) and PBT (14 07 / 14 08) win; the factory-default slot
    // ladder is the fallback until they answer, and for FM/DV/WFM.
    const auto [low, high] = currentPassbandHz();
    s.filterLow  = low;
    s.filterHigh = high;
    emit sliceChanged(sliceId(), s);
    // The filter LADDER changes with the mode, so the buttons have to be
    // rebuilt from the new one. Change-gated inside the models, so the repeat
    // this produces on an unchanged mode costs nothing.
    publishCapabilities();
}

bool IcomCivBackend::passbandWidthIsCurrent() const
{
    if (m_ifWidthMode != m_mode || m_ifWidthData != m_dataMode || m_ifWidthSlot != m_filter)
        return false;
    // FM, DV AND WFM ARE FULLY DESCRIBED BY A STAMPED ZERO. Their slots are
    // fixed and 1A 03 does not apply, so "no width" is the complete answer
    // there rather than a missing one — without this the request test would
    // never be satisfied in FM and would re-ask on every frame that touched it.
    if (filterWidthLimitsFor(currentLadderMode().toStdString()).maxHz <= 0)
        return true;
    return m_ifWidthHz > 0;
}

std::pair<int, int> IcomCivBackend::currentPassbandHz() const
{
    const std::string ladder = currentLadderMode().toStdString();
    // A WIDTH FROM ANOTHER CONTEXT IS WORSE THAN NO WIDTH. Falling back to the
    // slot ladder for the few hundred ms until 1A 03 answers draws a plausible
    // window; carrying the previous mode's width across draws a confident wrong
    // one — live, that was AM's 9 kHz painted over every SSB filter.
    // BOTH CONDITIONS, and they are different questions: passbandWidthIsCurrent()
    // answers "should we ask again", which FM satisfies with a zero. Drawing
    // needs an actual width, so it tests that separately — a zero here means the
    // slot ladder, not a passband collapsed to nothing.
    if (m_ifWidthHz > 0 && passbandWidthIsCurrent()) {
        const auto edges = passbandFromWidthAndPbt(passbandCentreHz(ladder, m_ifWidthHz),
                                                    m_ifWidthHz, m_pbtInner, m_pbtOuter);
        return {edges.lowHz, edges.highHz};
    }
    return passbandForModeAndFilter(ladder, m_filter);
}

// Publishes the passband without the mode. A width/PBT reply says nothing about
// mode, and during a front-panel mode change m_mode and m_dataMode are briefly
// out of step until 26 answers, so republishing the mode here could show a
// stale DATA mode.
void IcomCivBackend::publishPassband()
{
    const auto [low, high] = currentPassbandHz();
    SliceDelta s;
    s.filterLow  = low;
    s.filterHigh = high;
    emit sliceChanged(sliceId(), s);
}

void IcomCivBackend::requestPassbandState()
{
    if (!m_session)
        return;
    const std::uint8_t addr = m_session->civAddress();
    // ONLY WHERE THERE IS A WIDTH TO READ. 1A 03 does not apply in FM, DV or
    // WFM — those modes have three fixed slots and no width command — so asking
    // there spends a round trip to be told nothing, or worse, is answered with
    // the width of whatever mode the radio was in last.
    if (filterWidthLimitsFor(currentLadderMode().toStdString()).maxHz > 0) {
        const auto width = cmdReadFilterWidth(addr);
        queueRead(width, semanticKey(width), IcomCivScheduler::Priority::Maintenance);
    } else {
        // No settable width here. Drop any width carried over from the previous
        // mode rather than drawing this mode's passband with it — a 250 Hz CW
        // window left standing in FM is a worse answer than the slot ladder —
        // and STAMP the context, because "this mode has no width" is a complete
        // answer that must not be re-asked on every frame.
        m_ifWidthHz = 0;
        m_ifWidthMode = m_mode;
        m_ifWidthData = m_dataMode;
        m_ifWidthSlot = m_filter;
    }
    for (std::uint8_t which : {level::kPbtInner, level::kPbtOuter}) {
        const auto pbt = cmdReadLevel(addr, which);
        queueRead(pbt, semanticKey(pbt), IcomCivScheduler::Priority::Maintenance);
    }
    pumpCiv(nowMs());
}

int IcomCivBackend::activeTxBandwidthItem() const
{
    const auto profile = txBandwidthProfileFor(*m_model);
    if (!profile)
        return -1;
    // A DATA MODE USES ITS OWN SLOT, and 16 58 has nothing to say about it —
    // that command selects among the three VOICE slots only. Reshaping a voice
    // slot while the radio is transmitting FT8 would change a passband the
    // operator cannot hear and leave the one in circuit untouched.
    if (m_dataMode)
        return profile->dataItem;
    switch (m_txBandwidthSlot) {
    case 0:  return profile->wideItem;
    case 1:  return profile->midItem;
    case 2:  return profile->narrowItem;
    default: return -1;   // 16 58 has not answered; guessing would reshape the wrong slot
    }
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void IcomCivBackend::cancelPendingHostLookup()
{
    if (m_pendingHostLookupId >= 0) {
        QHostInfo::abortHostLookup(m_pendingHostLookupId);
        m_pendingHostLookupId = -1;
    }
}

void IcomCivBackend::startSession(const IcomSession::Params& params,
                                  std::uint64_t sessionGeneration)
{
    if (sessionGeneration != m_sessionGeneration) {
        return;
    }
    stopAndDestroySession();
    m_session = std::make_unique<IcomSession>();
    m_sessionThread = std::make_unique<QThread>();
    m_sessionThread->setObjectName(QStringLiteral("IcomSessionThread"));
    m_session->moveToThread(m_sessionThread.get());

    connect(m_session.get(), &IcomSession::connected, this,
            [this, sessionGeneration](const QString& deviceName) {
                if (sessionGeneration == m_sessionGeneration) {
                    onSessionConnected(deviceName);
                }
            }, Qt::QueuedConnection);
    connect(m_session.get(), &IcomSession::disconnected, this,
            [this, sessionGeneration](const QString& reason) {
                if (sessionGeneration == m_sessionGeneration) {
                    onSessionDisconnected(reason);
                }
            }, Qt::QueuedConnection);
    connect(m_session.get(), &IcomSession::civFrameReady, this,
            [this, sessionGeneration](const CivFrame& frame) {
                onCivFrame(frame, sessionGeneration);
            }, Qt::QueuedConnection);
    connect(m_session.get(), &IcomSession::audioReady, this,
            [this, sessionGeneration](const std::vector<float>& pcm) {
                if (sessionGeneration == m_sessionGeneration) {
                    onAudio(pcm);
                }
            }, Qt::QueuedConnection);

    AetherSDR::startStreamThread(m_sessionThread.get());
    IcomSession* sessionPtr = m_session.get();
    QPointer<IcomCivBackend> self(this);
    QMetaObject::invokeMethod(sessionPtr, [self, sessionPtr, params, sessionGeneration]() {
        const bool ok = sessionPtr->start(params);
        if (!ok && self) {
            QMetaObject::invokeMethod(self.data(), [self, sessionGeneration]() {
                if (self && sessionGeneration == self->m_sessionGeneration && !self->m_connected) {
                    emit self->connectionError(QStringLiteral("could not open the Icom session"));
                }
            }, Qt::QueuedConnection);
        }
    }, Qt::QueuedConnection);
}

void IcomCivBackend::stopAndDestroySession()
{
    for (auto& entry : m_antennaReplayPermits) {
        if (entry.allowed) {
            entry.allowed->store(false, std::memory_order_release);
        }
    }
    m_antennaReplayPermits.clear();

    if (m_session) {
        disconnect(m_session.get(), nullptr, this, nullptr);
        if (m_sessionThread && m_sessionThread->isRunning()
            && m_session->thread() == m_sessionThread.get()) {
            IcomSession* raw = m_session.release();
            QMetaObject::invokeMethod(raw, [raw]() {
                raw->stop();
                delete raw;
            }, Qt::BlockingQueuedConnection);
        } else {
            m_session->stop();
            m_session.release()->deleteLater();
        }
    }
    if (m_sessionThread) {
        if (m_sessionThread->isRunning()) {
            m_sessionThread->quit();
            m_sessionThread->wait(3000);
        }
        m_sessionThread.reset();
    }
}

void IcomCivBackend::connectRadio(const RadioConnectRequest& request)
{
    if (m_dualRestoring) {
        emit connectionError(QStringLiteral("Scope restoration is still completing; connect again after disconnect."));
        return;
    }
    disconnectRadio();

    // The stable import identity arrives in the authenticated RS-BA1
    // capabilities record. An endpoint is deliberately not used here: DHCP,
    // mDNS and NAT changes must not turn one radio into a second import source.
    m_memoryImportSource.clear();

    const QString normalizedHost = IcomSettings::normalizeHost(request.host);
    if (normalizedHost.isEmpty()) {
        emit connectionError(QStringLiteral("Invalid or empty Icom host address."));
        return;
    }

    IcomSession::Params p;
    m_ic7110Market = request.params.value(QStringLiteral("icom.ic7110Market")).toString().toStdString();
    p.controlPort = request.port ? request.port : kControlPort;
    p.serialPort  = static_cast<quint16>(
        request.params.value(QStringLiteral("icom.serialPort"), kSerialPort).toUInt());
    p.audioPort   = static_cast<quint16>(
        request.params.value(QStringLiteral("icom.audioPort"), kAudioPort).toUInt());
    p.username = request.params.value(QStringLiteral("icom.username")).toString();
    p.password = request.params.value(QStringLiteral("icom.password")).toString();
    if (request.requireExplicitLocalBind) {
        p.localBindAddress = request.explicitLocalBindAddress;
        p.requireExplicitLocalBind = true;
    } else if (!request.localBindAddress.isNull()) {
        p.localBindAddress = request.localBindAddress;
        p.requireExplicitLocalBind = false;
    }
    // An absent/invalid address means Auto, kept distinct from an explicit
    // 0xA4: CI-V never errors on a wrong address, the radio just stays silent.
    // Auto learns the destination from the source of the CI-V ID reply; the
    // seed cannot authorize ordinary polling before identification.
    const bool haveCiv = request.params.contains(QStringLiteral("icom.civAddress"));
    const uint civParam = request.params.value(QStringLiteral("icom.civAddress"), 0).toUInt();
    const bool civValid = haveCiv && civParam > 0 && civParam <= 0xFF;
    p.civAddress = civValid ? static_cast<std::uint8_t>(civParam)
                            : IcomSettings::kDefaultCivAddress;
    // Only a TYPED address pins the destination. See IcomSettings::CivSelection.
    m_civAddressPinned =
        civValid && request.params.value(QStringLiteral("icom.civAddressPinned")).toBool();
    m_civSeedAddress = p.civAddress;
    m_civReported = 0;
    m_civModelId = 0;
    m_civAmbiguous = false;
    m_civUnexpectedResponderWarned = false;
    m_civDetectAttempts = 0;
    m_waitingForWake = request.params.value(QStringLiteral("icom.waitingForWake")).toBool();
    m_wakeOnConnect = request.params.value(QStringLiteral("icom.wakeOnConnect")).toBool();
    m_wakeModelId = request.params.value(QStringLiteral("icom.wakeModelId")).toUInt();
    // Fixed 48 kHz LPCM 1ch 16-bit, as kappanhang (byte-exact for this radio).
    // The 1364/556 packet split is sized for 20 ms frames at 48 kHz; another
    // rate yields wrong-duration frames the radio's jitter buffer discards (TX
    // with zero output). Opus/ADPCM are unavailable: wfview downgrades them to
    // LPCM16 unless the peer is a wfview server.
    m_audioRateHz = kRadioAudioRateHz;
    p.sampleRateHz = static_cast<quint32>(m_audioRateHz);
    p.rxChannels = request.params.value(QStringLiteral("icom.rxChannels"),
        preferredRxChannelsForModelHint(m_wakeModelId) == 2 ? 2 : 0).toInt();
    p.modelHint = m_wakeModelId;

    const std::uint64_t sessionGeneration = ++m_sessionGeneration;
    const QHostAddress parsedHost(normalizedHost);
    if (!parsedHost.isNull()) {
        if (parsedHost.protocol() != QAbstractSocket::IPv4Protocol) {
            emit connectionError(QStringLiteral(
                "Icom RS-BA1 requires an IPv4 address (IPv6 address %1 is not supported).")
                .arg(normalizedHost));
            return;
        }
        p.host = parsedHost;
        startSession(p, sessionGeneration);
        return;
    }

    m_pendingHostLookupId = QHostInfo::lookupHost(
        normalizedHost, this,
        [this, sessionGeneration, normalizedHost, params = p](const QHostInfo& info) mutable {
            if (sessionGeneration != m_sessionGeneration) {
                return;
            }
            m_pendingHostLookupId = -1;
            if (info.error() != QHostInfo::NoError) {
                emit connectionError(QStringLiteral("Could not resolve Icom host %1: %2")
                                         .arg(normalizedHost, info.errorString()));
                return;
            }
            QHostAddress ipv4;
            for (const QHostAddress& candidate : info.addresses()) {
                if (candidate.protocol() == QAbstractSocket::IPv4Protocol) {
                    ipv4 = candidate;
                    break;
                }
            }
            if (ipv4.isNull()) {
                emit connectionError(QStringLiteral(
                    "Icom host %1 resolved only to IPv6; RS-BA1 requires an IPv4 address.")
                    .arg(normalizedHost));
                return;
            }
            params.host = ipv4;
            startSession(params, sessionGeneration);
        });
}

void IcomCivBackend::disconnectRadio(const RadioDisconnectRequest& request)
{
    const auto standbyItem = profileFor(*m_model).remoteStandbyItem;
    if (!request.requestStandby || !m_connected || !standbyItem) {
        disconnectRadio();
        return;
    }
    if (m_standbyPhase != StandbyPhase::Idle) {
        return; // repeated explicit disconnect while the same request is pending
    }
    if (m_keyed || m_tuning || m_pendingPttIntent) {
        emit disconnectStatus(tr("Icom standby skipped because transmit was active or pending."));
        disconnectRadio();
        return;
    }
    if (!m_session || !m_session->ownsCivStream() || m_civAmbiguous || !m_civReported
        || m_civReported != m_session->advertisedCivAddress()) {
        emit disconnectStatus(tr("Icom standby skipped because the radio's control session could not be verified."));
        disconnectRadio();
        return;
    }

    m_standbyPhase = StandbyPhase::ReadSetting;
    retirePcmStreams();
    for (QTimer* timer : {m_meterTimer, m_linkTimer, m_civDetectTimer}) {
        if (timer) { timer->stop(); }
    }
    m_session->flushTxAudio();
    terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                       SchedulerWaiterOutcome::Cancelled);
    const auto generation = m_sessionGeneration;
    QTimer::singleShot(kStandbyDisconnectTimeoutMs, this, [this, generation] {
        if (generation == m_sessionGeneration && m_standbyPhase != StandbyPhase::Idle) {
            finishStandbyDisconnect(m_standbyPowerSent
                ? tr("Icom standby unconfirmed. The radio did not acknowledge the request.")
                : tr("Icom standby skipped because the radio's settings or receive state could not be verified."));
        }
    });
    // Queue the RX query ahead of CW abort so clearing text cannot mask TX.
    // The keyer can hold text while in RX; abort without waiting for either reply.
    sendStandbyCiv(cmdReadSetting(m_civReported, *standbyItem));
    sendStandbyCiv(buildFrameSub(m_civReported, cmd::kControl, control::kPtt));
    sendStandbyCiv(cmdAbortCwMessage(m_civReported));
    emit disconnectStatus(tr("Checking Icom standby…"));
}

void IcomCivBackend::sendStandbyCiv(const std::vector<std::uint8_t>& frame)
{
    traceCiv(true, frame);
    m_session->sendCiv(frame);
}

void IcomCivBackend::handleStandbyCivFrame(const CivFrame& frame)
{
    if (frame.from != m_civReported || m_standbyPhase == StandbyPhase::Finishing) {
        return;
    }
    const bool ptt = frame.cmd == cmd::kControl && frame.hasSub
        && frame.sub == control::kPtt && frame.data.size() == 1;
    if (ptt && frame.data[0] == 1 && !m_standbyPowerSent
        && (frame.to == kControllerAddress || frame.to == kBroadcastAddress)) {
        finishStandbyDisconnect(tr("Icom standby skipped because the radio is transmitting."));
        return;
    }
    if (frame.to != kControllerAddress) {
        return;
    }
    switch (m_standbyPhase) {
    case StandbyPhase::ReadSetting: {
        const int item = *profileFor(*m_model).remoteStandbyItem;
        if (frame.cmd != cmd::kSetting || !frame.hasSub || frame.sub != settingSub::kMenu
            || frame.data.size() != 3 || frame.data[0] != encodeBcdByte(item / 100)
            || frame.data[1] != encodeBcdByte(item % 100)) {
            return;
        }
        if (frame.data[2] != 1) {
            finishStandbyDisconnect(tr("Icom standby skipped. Set Power OFF Setting (for Remote Control) to Standby/Shutdown on the radio."));
            return;
        }
        m_standbyPhase = StandbyPhase::CheckReceive;
        return;
    }
    case StandbyPhase::CheckReceive:
        if (ptt && frame.data[0] == 0) {
            sendDisconnectSafetyWrites(false);
            // These response-free safety writes can still yield generic ACKs.
            // Require a directed, typed RX reply on the ordered serial stream
            // after them before any generic reply can complete the power request.
            m_standbyPhase = StandbyPhase::ConfirmReceive;
            sendStandbyCiv(buildFrameSub(m_civReported, cmd::kControl, control::kPtt));
        }
        return;
    case StandbyPhase::ConfirmReceive:
        if (ptt && frame.data[0] == 0) {
            if (!m_session->ownsCivStream()) {
                finishStandbyDisconnect(tr("Icom standby skipped because the control session ended."));
                return;
            }
            m_standbyPhase = StandbyPhase::AwaitAck;
            m_standbyPowerSent = true;
            sendStandbyCiv(cmdPowerOff(m_civReported));
        }
        return;
    case StandbyPhase::AwaitAck:
        if (frame.data.empty() && (frame.isOk() || frame.isNg())) {
            finishStandbyDisconnect(frame.isOk()
                ? tr("Icom standby request accepted.")
                : tr("Icom standby request rejected by the radio."));
        }
        return;
    case StandbyPhase::Idle:
    case StandbyPhase::Finishing:
        return;
    }
}

void IcomCivBackend::finishStandbyDisconnect(const QString& message)
{
    if (m_standbyPhase == StandbyPhase::Finishing) {
        return;
    }
    m_standbyPhase = StandbyPhase::Finishing;
    m_standbyOutcome = message;
    const auto generation = m_sessionGeneration;
    // A reply or link failure can arrive inside the transport's own signal.
    // Let that stack unwind before disconnectRadio destroys the session.
    QTimer::singleShot(0, this, [this, generation] {
        if (generation == m_sessionGeneration) {
            disconnectRadio();
        }
    });
}

void IcomCivBackend::sendDisconnectSafetyWrites(bool abortCw)
{
    if (!m_model->isKnown() || m_model->hasTransmit) {
        if (abortCw) {
            queueEmergencyWriteNoReply(cmdAbortCwMessage(m_session->civAddress()), "cw.message");
        }
        queueEmergencyWriteNoReply(cmdSetPtt(m_session->civAddress(), false), "ptt");
    }
    if (capabilities().hasTransmitFrequencyCheck || m_xfcReleaseRequired || m_transmitFrequencyCheck) {
        queueEmergencyWriteNoReply(cmdSetTransmitFrequencyCheck(m_session->civAddress(), false), "xfc");
    }
    if (m_tuning && m_preTuneTxPowerPercent >= 0) {
        queueEmergencyWriteNoReply(
            cmdSetLevel(m_session->civAddress(), level::kRfPower,
                        percentToLevelRaw(m_preTuneTxPowerPercent)), "level.rfPower");
    }
    const qint64 now = nowMs();
    // No-reply writes retire synchronously, one per pump.
    for (int i = 0; i < 64 && !m_civScheduler.idle(); ++i) {
        pumpCiv(now);
    }
}

void IcomCivBackend::disconnectRadio()
{
    if (m_dualRestoring) { return; }
    cancelPendingHostLookup();
    const bool standbyPending = std::exchange(m_standbyPhase, StandbyPhase::Idle) != StandbyPhase::Idle;
    const bool standbyPowerSent = std::exchange(m_standbyPowerSent, false);
    QString standbyOutcome = std::exchange(m_standbyOutcome, {});
    if (standbyPending && standbyOutcome.isEmpty()) {
        standbyOutcome = standbyPowerSent
            ? tr("Icom standby unconfirmed. Disconnected before the radio acknowledged the request.")
            : tr("Icom standby cancelled before sending the power request.");
    }
    const QPointer<IcomCivBackend> alive(this);
    if (hasDualReceivers() && m_session && m_session->isConnected() && m_session->isLinkHealthy()
        && m_connected && !m_keyed
        && (!m_dualWrittenPresets.empty() || m_dualWatchOwned)) {
        if (!restoreDualScopePresetsConfirmed() && alive) {
            qCWarning(lcIcomPan) << "scope preset restoration did not confirm before disconnect";
        }
        // A session lost during restoration still needs the teardown below.
        if (!alive) { return; }
    }
    retirePcmStreams();
    finishAx25PostResampleCapture();
    finishMemoryRefresh(false);
    m_tuneTimer->stop();
    ++m_sessionGeneration;
    cancelPendingHostLookup();
    m_civRecoveryStartedAtMs = 0;
    m_lastCivRecoveryAttemptAtMs = 0;
    m_civRecoveryAttempts = 0;
    m_civStallReported = false;
    // Teardown is not allowed to wait for an ordinary outstanding read.  Drop
    // all background work, fail-safe unkey on every connected disconnect, and
    // restore the operator's RF-power setpoint if TUNE had borrowed it.  These
    // are response-free emergency dispatches so every datagram reaches the
    // session before its sockets close; no state is optimistically adopted.
    if (m_session && m_connected && !standbyPowerSent) {
        terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                           SchedulerWaiterOutcome::Cancelled);
        sendDisconnectSafetyWrites(!standbyPending);
    }

    for (QTimer** t : {&m_meterTimer, &m_linkTimer, &m_civDetectTimer}) {
        if (*t) {
            (*t)->stop();
            (*t)->deleteLater();
            *t = nullptr;
        }
    }
    stopAndDestroySession();
    m_rxResampler.reset();
    m_scope = ScopeDecoder{};
    m_scopeCal = ScopeCalibration{};
    m_receivers = {};
    m_antennaConnectorModes = {1, -1, -1, -1};
    m_rxAntennaConnectorMode = -1;
    m_lastDualAntennaPoll.reset();
    m_lastAntennaSettingsPoll.reset();
    m_dualInitialized = false;
    m_dualPanOpening = m_dualPanClosing = m_dualWatchOwned = m_dualPanHasOpened = false;
    m_dualMainMonitorPan = 0;
    m_dualPanWatchRequested = false;
    m_dualSavedPresets.clear();
    m_dualWrittenPresets.clear();
    m_dualPresetReads.clear();
    m_dualObservedPresets.clear();
    m_dualRestoreExpected.clear();
    m_dualRestoreSlots = {};
    m_dualRestoring = false;
    m_dualSplit.reset();
    m_dualRequestedTxReceiver.reset();
    m_dualTxFrequencyHz.reset();
    m_dualModInputs.fill(-1);
    m_dualWatch.reset();
    m_selectedBand.reset();
    m_confirmedScopeSource.reset();
    m_ic7110RegionMismatchWarned = false;
    m_scopeEnabled.reset();
    m_scopeOutputEnabled.reset();
    m_mainModeConfirmed = false;
    m_pendingMainVfoEdit.reset();
    m_dualTxReceiver = 0;
    m_dualFocus = 0;
    m_lanOutput = -1;
    m_lanOutputReadStartedAt.reset();
    m_lanOutputUnknownWarned = false;
    m_lastScopeRejectionWarningAt.reset();
    m_compEnable = false;
    discardTxTripletBatch();
    resetReceiveMeterLeases(false);
    m_lastTxAudioSource = TxAudioSource::Microphone;
    m_meters.reset();
    if (m_civPaceTimer) {
        m_civPaceTimer->stop();
    }
    m_connectHydrating = false;
    m_connectHydrateUntilMs = 0;
    m_memoryPendingSlots.clear();
    m_memoryRefreshActive = false;
    m_civScheduler.setTxActive(false);
    m_civScheduler.setInteractiveQuietUntil(0, 0);
    updateReadPipelineWidth();
    terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                       SchedulerWaiterOutcome::Cancelled);
    m_schedulerTimeoutsReported = 0;
    m_pendingPttIntent.reset();
    m_pendingPttAnchorMs = 0;
    m_pendingPttUntilMs = 0;
    m_txSpeakerMuteUntilMs = 0;
    m_monitorConfirmedOff = false;
    m_lastTransceiveAtMs = -1;
    m_lastDualTransceivePollMs = 0;
    m_pendingMode.reset();
    m_dualControlPollPhase = 0;
    m_squelchOpen = false;
    m_transmitFrequencyCheck = false;
    m_xfcReleaseRequired = false;
    m_radioDialLocked.reset();
    // The radio keeps its own DSP state across our sessions and we have not
    // read it back, so "unknown" is the only honest starting point — carrying
    // the last session's belief would suppress the first command that matters.
    m_nrEnableSent = m_nbEnableSent = m_anfEnableSent = m_mnEnableSent = -1;
    m_voxEnableSent = m_monitorSent = -1;
    m_repeaterToneOn.reset();
    m_repeaterTsqlOn.reset();
    m_basicTsqlRequestedMode.clear();
    m_repeaterToneHz.reset();
    m_repeaterOffsetDirection.reset();
    m_repeaterOffsetHz.reset();
    m_repeaterAccess.reset();
    m_repeaterRxToneHz.reset();
    m_repeaterDtcsCode.reset();
    m_repeaterDtcsTxReverse.reset();
    m_repeaterDtcsRxReverse.reset();
    m_repeaterTxFrequencyHz.reset();
    // Same reasoning, applied to every OTHER control: the scrub mirrors are
    // stale the moment the session ends, so a scrub run after a reconnect that
    // dropped a read must report NOT-TESTED rather than re-asserting the
    // previous session's belief. The two observation sets are cleared with it
    // so `controls map`'s seenThisSession/sentThisSession columns mean what
    // they say across a reconnect.
    m_controlsValueKnown.clear();
    m_controlsSeen.clear();
    m_confirmedState.clear();
    // stop() emits no disconnected(), so onSessionDisconnected's reset does
    // not run for an operator disconnect; the next connect's 0 is not ours.
    m_squelchOnAtZero = false;
    m_squelchOn = false;
    ++m_stateContext;
    m_controlsSent.clear();
    m_controlsScheduled.clear();
    m_framesObserved = 0;
    // The CI-V address resolution is per-session for the same reason: the
    // operator can move to a different radio, or change the address on this one,
    // between sessions. An auto-detected value is DETECTED, never CHOSEN — it is
    // never written back to settings, so "auto" survives more than one session.
    m_civReported = 0;
    m_civModelId = 0;
    m_civAmbiguous = false;
    m_civUnexpectedResponderWarned = false;
    m_civDetectAttempts = 0;
    m_scopeStarted = false;
    resetScopeEdgeState();
    m_tuning = false;
    m_civScheduler.setTxActive(false);
    m_txSpeakerMuteUntilMs = 0;
    m_tuneOperation = {};
    refreshAntennaReplayPermits(nowMs());
    m_cwBreakInMode = 1;
    m_preTuneTxPowerPercent = -1;
    if (m_connected) {
        m_connected = false;
        if (!standbyOutcome.isEmpty()) {
            qCInfo(lcIcomLink).noquote() << standbyOutcome;
            emit disconnectStatus(standbyOutcome);
            if (!alive) { return; }
        }
        emit disconnected();
    }
}

void IcomCivBackend::retireReceiveData()
{
    discardTxTripletBatch();
    resetReceiveMeterLeases(false);
}

bool IcomCivBackend::isConnected() const { return m_connected; }

// The connect-edge read snapshot, re-issued on a CI-V address retarget (reads
// sent to the wrong address are never answered; at most once per connect). The
// order is startup preference only: IcomCivScheduler paces and coalesces the
// frames (RFC #4983).
void IcomCivBackend::sendConnectReadBurst()
{
    if (!m_session)
        return;
    // A valid identity ends discovery before the model-shaped snapshot starts.
    if (m_civDetectTimer)
        m_civDetectTimer->stop();
    m_connectHydrating = true;
    m_connectHydrateUntilMs = nowMs() + kConnectHydrateMaxMs;
    updateReadPipelineWidth();

    // ASK the radio what it is. The CI-V address is user-changeable and several
    // models speak this same transport, so a hardcoded 0xA4 would silently
    // mis-decode an IC-9700 someone pointed this at.
    //
    // Still DIRECTED, alongside the broadcast the caller sent: this one confirms
    // that the address we are actually using has something behind it, which the
    // broadcast cannot tell us on a bus with more than one device.
    const auto queueStartupRead = [this](const std::vector<std::uint8_t>& frame) {
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Maintenance);
    };
    queueRead(cmdReadId(m_session->civAddress()), "identity.directed",
              IcomCivScheduler::Priority::Maintenance);
    if (hasSelectedBandDualwatch()) {
        pollSelectedBandRadio();
        queueStartupRead(buildFrameSub(m_session->civAddress(), cmd::kScope, scope::kSingleDual));
        return;
    }
    queueStartupRead(cmdReadFrequency(m_session->civAddress()));
    queueStartupRead(cmdReadMode(m_session->civAddress()));
    // ...AND WHETHER THAT MODE IS A DATA MODE. 04 answers USB for both USB and
    // USB-D, so without this a radio the operator left in USB-D was adopted as
    // plain USB at every connect — the mode indicator, the passband and the
    // modulation-source diagnostic all decided for the wrong mode, and the
    // first thing AetherSDR wrote pushed the radio the rest of the way out of
    // DATA. 26 00 reports mode, DATA and filter together, so it also corrects
    // the 04 above if the two ever disagree.
    if (profileFor(*m_model).supports(IcomFeature::VfoMode))
        queueStartupRead(cmdReadVfoMode(m_session->civAddress()));

    // ASK WHERE THE RADIO TAKES ITS MODULATION FROM, using this model's own
    // guide. The SET-menu numbers and enum values differ even between the
    // IC-705 and IC-7300MK2, so an unknown model is deliberately left unread.
    if (const auto mod = currentModulationProfile()) {
        for (int item : {mod->dataOffInputItem, mod->dataInputItem,
                         mod->usbLevelItem, mod->accessoryLevelItem,
                         mod->networkLevelItem}) {
            if (item >= 0) {
                queueStartupRead(cmdReadSetting(m_session->civAddress(), item));
            }
        }
    }

    const IcomModelProfile& profile = profileFor(*m_model);
    if (profile.rxAntenna && profile.rxAntenna->readbackAvailable) {
        queueStartupRead(cmdReadRxAntenna(m_session->civAddress()));
    }
    if (profile.supports(IcomFeature::GpsPosition)) {
        queueStartupRead(cmdReadGpsSource(m_session->civAddress()));
        queueStartupRead(cmdReadGpsPosition(m_session->civAddress()));
    }
    if (profile.supports(IcomFeature::GpsTimeConfiguration) && profile.gps) {
        for (int item : {profile.gps->ntpEnabledItem, profile.gps->ntpServerItem,
                         profile.gps->timeCorrectItem}) {
            queueStartupRead(cmdReadSetting(m_session->civAddress(), item));
        }
        if (profile.gps->hasNtpAccess) {
            queueStartupRead(cmdReadNtpAccessResult(m_session->civAddress()));
        }
    }
    // IC-9700 CI-V Reference Guide (2019), printed p. 8. These are the
    // radio-authoritative effective address, subnet prefix and default gateway.
    // Other Icom profiles do not inherit the register map merely because they
    // share the 1A 05 envelope.
    if (const auto network = profile.networkConfiguration) {
        for (int item : {network->effectiveIpItem, network->subnetMaskItem,
                         network->gatewayItem, network->networkNameItem}) {
            queueStartupRead(cmdReadSetting(m_session->civAddress(), item));
        }
    }

    // Read the radio's own levels so controls open at its values, not
    // construction defaults. Read-only: each answer is decoded in onCivFrame
    // and published as a delta, like an unsolicited change.
    for (std::uint8_t which : {level::kRfPower, level::kAf, level::kSquelch,
                               level::kMicGain, level::kCompLevel, level::kMonitor,
                               level::kNrLevel, level::kNbLevel,
                               level::kNotchPos, level::kRf, level::kVoxGain,
                               level::kCwPitch, level::kKeySpeed})
        queueStartupRead(cmdReadLevel(m_session->civAddress(), which));

    // ...and the switches, which have the same problem: the applet toggles all
    // read "off" on a radio that may have NR or the compressor running.
    for (std::uint8_t fn : {func::kPreamp, func::kAgc, func::kNoiseReduce,
                            func::kNoiseBlanker, func::kAutoNotch,
                            func::kManualNotch,
                            func::kCompressor, func::kMonitorFn, func::kVox,
                            func::kBreakIn}) {
        queueStartupRead(cmdReadFunction(m_session->civAddress(), fn));
    }
    if (profile.setMenu.voxDelayItem >= 0) {
        queueStartupRead(cmdReadSetting(m_session->civAddress(), profile.setMenu.voxDelayItem));
    }
    if (capabilities().hasRadioDialLock) {
        queueStartupRead(cmdReadFunction(m_session->civAddress(), func::kDialLock));
    }

    // FM repeater state lives in three more command families.  Read every
    // field at connect so an FM memory or front-panel setup opens in the UX as
    // radio truth rather than SliceModel's generic defaults.
    const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
    if (fm && fm->hasDuplex) {
        queueStartupRead(cmdReadRepeaterOffsetDirection(m_session->civAddress()));
        queueStartupRead(cmdReadRepeaterOffset(m_session->civAddress()));
    }
    // Extended access, receive tone, DTCS polarity and transmit-frequency
    // readback are a separate capability from the shared basic surface above.
    // The IC-705 and IC-9700 each activate it from their own official CI-V
    // guide; other Icom models must not inherit the traffic merely because the
    // bytes look similar. The model profile is the sole activation gate.
    if (extendedFmReadbackProfileFor(m_model)) {
        queueStartupRead(cmdReadRepeaterToneRegister(
            m_session->civAddress(), repeaterTone::kTxCtcss));
        queueStartupRead(cmdReadRepeaterAccess(m_session->civAddress()));
        queueStartupRead(cmdReadRepeaterToneRegister(
            m_session->civAddress(), repeaterTone::kRxCtcss));
        queueStartupRead(cmdReadRepeaterToneRegister(
            m_session->civAddress(), repeaterTone::kDtcs));
        queueStartupRead(cmdReadTransmitFrequency(m_session->civAddress()));
    } else if (ctcssRxProfileFor(m_model)) {
        queueStartupRead(cmdReadFunction(m_session->civAddress(), func::kRepeaterTone));
        queueStartupRead(cmdReadToneSquelch(m_session->civAddress()));
        queueStartupRead(cmdReadRepeaterToneRegister(
            m_session->civAddress(), repeaterTone::kTxCtcss));
        queueStartupRead(cmdReadRepeaterToneRegister(
            m_session->civAddress(), repeaterTone::kRxCtcss));
    } else if (fm && fm->hasTxCtcss) {
        queueStartupRead(cmdReadFunction(m_session->civAddress(), func::kRepeaterTone));
        queueStartupRead(cmdReadRepeaterTone(m_session->civAddress()));
    }
    if (supportsTransmitFrequencyCheck(m_model)) {
        queueStartupRead(cmdReadTransmitFrequencyCheck(m_session->civAddress()));
    }

    // Filter width (1A 03) and Twin PBT edges (14 07 / 14 08). Queued
    // unconditionally, not via requestPassbandState(): the mode reads above are
    // unanswered yet, so m_mode is still the constructor default. The decode
    // validates against the mode known when the reply lands.
    {
        const auto width = cmdReadFilterWidth(m_session->civAddress());
        queueStartupRead(width);
    }
    for (std::uint8_t which : {level::kPbtInner, level::kPbtOuter})
        queueStartupRead(cmdReadLevel(m_session->civAddress(), which));

    // WHICH TRANSMIT PASSBAND IS IN CIRCUIT. 16 58 names one of three stored
    // slots; the edges live in the slot, so this read is what tells the follow
    // -up which SET item to ask for. Asking for all four slots instead would
    // read three passbands the transmitter is not using.
    if (txBandwidthProfileFor(*m_model))
        queueStartupRead(cmdReadFunction(m_session->civAddress(), func::kTxBandwidth));

    // The attenuator is NOT sub-addressed, so it needs its own read rather than
    // a slot in the loop above.
    queueStartupRead(cmdReadAttenuator(m_session->civAddress()));
    // RIT / XIT and the antenna tuner. All four were write-only: the controls
    // opened at OUR defaults, so an operator who set RIT on the radio and
    // reconnected saw zero on a rig that was still offset.
    for (std::uint8_t sub : {tuneOffset::kFrequency, tuneOffset::kRitOnOff,
                             tuneOffset::kXitOnOff})
        queueStartupRead(cmdReadTuneOffset(m_session->civAddress(), sub));
    queueTunerReadIfSupported(m_session->civAddress(),
                              IcomCivScheduler::Priority::Maintenance);

}

void IcomCivBackend::updateReadPipelineWidth()
{
    const bool unkeyPending = m_pendingPttIntent && !*m_pendingPttIntent
        && nowMs() < m_pendingPttUntilMs;
    if (m_keyed && !unkeyPending) {
        const bool txWanLink = m_link.rttMs > IcomCivScheduler::kTxPipelineWanRttThresholdMs;
        m_civScheduler.setMaxReadInFlight(txWanLink ? 2 : 3);
        return;
    }
    const bool bulkPhase = m_memoryRefreshActive || m_connectHydrating;
    if (!bulkPhase) {
        m_civScheduler.setMaxReadInFlight(1);
        return;
    }
    const bool wanLink = m_link.rttMs > IcomCivScheduler::kWanRttThresholdMs;
    const std::size_t width = (wanLink || hasDualReceivers()) ? 2 : 3;
    m_civScheduler.setMaxReadInFlight(width);
}

int IcomCivBackend::queueMemorySnapshot(const MemoryProfile& profile, int selectedGroup)
{
    if (!m_session || !m_model) {
        return 0;
    }
    m_memoryPendingSlots.clear();
    const auto& history = m_civScheduler.recentTransactions();
    m_memoryLastEventId = history.empty() ? 0 : history.back().eventId;
    int queued = 0;
    const int firstGroup = profile.firstGroup < 0 ? -1
        : (selectedGroup >= profile.firstGroup ? selectedGroup : profile.firstGroup);
    const int lastGroup = profile.firstGroup < 0 ? -1
        : (selectedGroup >= profile.firstGroup ? selectedGroup : profile.lastGroup);
    for (int group = firstGroup; group <= lastGroup; ++group) {
        for (int channel = profile.firstChannel; channel <= profile.lastChannel; ++channel) {
            const std::vector<std::uint8_t> frame =
                cmdReadMemory(m_session->civAddress(), profile.dialect, group, channel);
            const std::optional<CivFrame> parsed = parseFrame(frame);
            if (!parsed || parsed->data.empty()) {
                continue;
            }
            const std::string key = "memory." + std::to_string(group) + "." + std::to_string(channel);
            m_memoryPendingSlots[key] = PendingMemorySlot{group, channel, 1, false};
            queueRead(frame, key, IcomCivScheduler::Priority::Maintenance, 0, parsed->data);
            ++queued;
        }
    }
    return queued;
}

void IcomCivBackend::processMemoryRefreshRetries()
{
    if (!m_memoryRefreshActive || !m_session || !m_model || !profileFor(*m_model).memory) {
        return;
    }
    const MemoryProfile& memory = *profileFor(*m_model).memory;
    const auto& history = m_civScheduler.recentTransactions();
    for (const auto& event : history) {
        if (event.eventId <= m_memoryLastEventId) {
            continue;
        }
        m_memoryLastEventId = event.eventId;
        if (event.completion != IcomCivScheduler::Completion::Timeout
            || !event.key.starts_with("memory.")) {
            continue;
        }
        const auto it = m_memoryPendingSlots.find(event.key);
        if (it == m_memoryPendingSlots.end() || it->second.exhausted) {
            continue;
        }
        if (it->second.attempts < kMaxMemoryReadAttempts) {
            ++it->second.attempts;
            const std::vector<std::uint8_t> frame = cmdReadMemory(
                m_session->civAddress(), memory.dialect, it->second.group, it->second.channel);
            const std::optional<CivFrame> parsed = parseFrame(frame);
            if (parsed && !parsed->data.empty()) {
                qCDebug(lcIcomCiv) << "retrying timed-out memory slot"
                                   << QString::fromStdString(event.key)
                                   << "attempt" << it->second.attempts
                                   << "of" << kMaxMemoryReadAttempts;
                queueRead(frame, event.key, IcomCivScheduler::Priority::Maintenance,
                          0, parsed->data);
            } else {
                it->second.exhausted = true;
            }
        } else {
            it->second.exhausted = true;
        }
    }

    int exhaustedCount = 0;
    for (const auto& [slotKey, slot] : m_memoryPendingSlots) {
        (void)slotKey;
        if (slot.exhausted) {
            ++exhaustedCount;
        }
    }
    if (m_memoryPendingSlots.empty()) {
        finishMemoryRefresh(true);
    } else if (exhaustedCount == static_cast<int>(m_memoryPendingSlots.size())) {
        finishMemoryRefresh(false);
    }
}

void IcomCivBackend::refreshMemories(const QString& groupName)
{
    if (m_memoryRefreshActive || !m_session || !m_model
        || !profileFor(*m_model).memory) {
        return;
    }
    const MemoryProfile& memory = *profileFor(*m_model).memory;
    if (m_memoryImportSource.isEmpty()) {
        qCWarning(lcIcomCiv)
            << "memory sync refused: RS-BA1 supplied no stable radio identity";
        emit configurationWarning(
            QStringLiteral("This radio did not provide a stable RS-BA1 identity, so its "
                           "memories cannot be synced safely."));
        return;
    }
    int selectedGroup = -1;
    if (!groupName.isEmpty() && memory.firstGroup >= 0) {
        for (int group = memory.firstGroup; group <= memory.lastGroup; ++group) {
            if (groupName.trimmed().compare(
                    QString::fromStdString(memoryGroupName(memory.dialect, group)),
                    Qt::CaseInsensitive) == 0) {
                selectedGroup = group;
                break;
            }
        }
    }
    if (memory.requiresGroupSelection && selectedGroup < memory.firstGroup) {
        qCWarning(lcIcomCiv)
            << "memory sync refused: invalid group selection" << groupName;
        emit configurationWarning(
            QStringLiteral("Choose a valid Icom memory group before syncing."));
        return;
    }
    m_memoryRefreshActive = true;
    m_memoryRefreshReplies.clear();
    const quint64 generation = ++m_memoryRefreshGeneration;
    m_memoryRefreshTotal = queueMemorySnapshot(memory, selectedGroup);
    if (m_memoryRefreshTotal == 0) {
        m_memoryRefreshActive = false;
        m_memoryPendingSlots.clear();
        updateReadPipelineWidth();
        return;
    }
    updateReadPipelineWidth();
    emit memoryRefreshStarted(m_memoryRefreshTotal);
    pumpCiv(nowMs());
    QTimer::singleShot(30'000, this, [this, generation]() {
        if (m_memoryRefreshActive && generation == m_memoryRefreshGeneration) {
            finishMemoryRefreshWhenDrained(generation);
        }
    });
}

void IcomCivBackend::finishMemoryRefreshWhenDrained(quint64 generation)
{
    if (!m_memoryRefreshActive || generation != m_memoryRefreshGeneration) {
        return;
    }
    processMemoryRefreshRetries();
    if (!m_memoryRefreshActive || generation != m_memoryRefreshGeneration) {
        return;
    }
    // A timed-out UI operation must not enable a second sweep while requests
    // from the first one can still produce replies. Wait through queued,
    // in-flight, and late-reply-grace entries before declaring it incomplete.
    if (m_civScheduler.hasPendingKeyPrefix("memory.", nowMs())) {
        QTimer::singleShot(500, this, [this, generation]() {
            finishMemoryRefreshWhenDrained(generation);
        });
        return;
    }
    finishMemoryRefresh(false);
}

void IcomCivBackend::finishMemoryRefresh(bool success)
{
    if (!m_memoryRefreshActive) {
        return;
    }
    m_memoryRefreshActive = false;
    m_memoryPendingSlots.clear();
    updateReadPipelineWidth();
    emit memoryRefreshFinished(success, m_memoryRefreshReplies.size(), m_memoryRefreshTotal);
}

// CI-V 19 00 carries two independent facts: the envelope's source is the
// operating address, and its payload is the model ID (wfview icomcommander,
// funcTransceiverId / determineRigCaps). A changed address is not a changed model.
bool IcomCivBackend::adoptCivIdentity(std::uint8_t address, std::uint8_t modelId)
{
    if (m_civAmbiguous || !m_session) {
        return false;
    }
    if (m_civAddressPinned && address != m_session->civAddress()) {
        return false; // a reply from another bus device cannot identify our selection
    }
    if (m_civReported != 0) {
        if (m_civReported == address && m_civModelId == modelId) {
            return false; // directed confirmation must not restart the snapshot
        }
        m_civAmbiguous = true;
        terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                           SchedulerWaiterOutcome::Cancelled);
        // Native CW may still be queued in the radio even when PTT reads RX.
        // Send a response-free abort before withdrawing its keyer capability;
        // Clear/ESC can no longer route to that keyer after publication below.
        if (capabilities().hasRadioSideCwKeyer) {
            queueEmergencyWriteNoReply(cmdAbortCwMessage(m_session->civAddress()),
                                       "cw.message");
            pumpCiv(nowMs());
        }
        // Release the destination previously selected by this session before
        // withdrawing its profile. Do not redirect an unkey to the seed address.
        if (m_keyed || m_tuning || m_pendingPttIntent.value_or(false)) {
            if (m_lastTxOperation.permitsCleanup()) {
                setKeying(false, m_lastTxOperation);
            } else {
                // No locally admitted operation: retain the existing one-way
                // identity-withdrawal stop for radio-originated PTT as well.
                // This is never a key-on or an ownership acknowledgment.
                applyKeying(false, {});
            }
        }
        m_model = &unknownModel();
        SliceDelta unassigned;
        unassigned.txSlice = false;
        emit sliceChanged(sliceId(), unassigned);
        if (m_civDetectTimer) {
            m_civDetectTimer->stop();
        }
        if (m_meterTimer) {
            m_meterTimer->stop();
        }
        m_scopeStarted = false;
        resetScopeEdgeState();
        publishCapabilities();
        publishMeterDefs();
        publishModeList();
        publishIdentity();
        emit configurationWarning(QStringLiteral(
            "Conflicting CI-V identification replies. Receive audio is muted and transmit is disabled. "
            "select the radio's CI-V address and reconnect."));
        return false;
    }

    m_civReported = address;
    m_civModelId = modelId;
    if (m_civDetectTimer) {
        m_civDetectTimer->stop();
    }
    const IcomModel* identified = modelForId(modelId, m_ic7110Market);
    m_model = identified ? identified : &unknownModel();
    // Cancel the identity read and any fallback snapshot before selecting the
    // destination. The new snapshot must use the resolved model's vocabulary.
    terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                       SchedulerWaiterOutcome::Cancelled);
    m_session->setCivAddress(address);
    m_scopeStarted = false;
    resetScopeEdgeState();
    ScopeGeometry geometry;
    if (m_model->scopePoints == kScopePointsIc7851) {
        geometry = ScopeGeometry::ic7851();
    } else if (m_model->scopePoints > 0) {
        geometry.points = m_model->scopePoints;
        geometry.maxAmplitude = m_model->scopeMaxAmplitude > 0
            ? m_model->scopeMaxAmplitude : kScopeMaxAmplitude;
        geometry.divisionsUsb = m_model->scopeDivisionsUsb;
    } else {
        geometry = ScopeGeometry::ic705();
    }
    m_scope.setGeometry(geometry);
    m_scopeCal = ScopeCalibration::forGeometry(geometry);
    if (hasDualReceivers()) {
        initializeDualReceivers();
    } else {
        SliceDelta main;
        main.txSlice = m_model->hasTransmit;
        main.inCapture = !hasSelectedBandDualwatch();
        emit sliceChanged(sliceId(), main);
        sendConnectReadBurst();
    }
    applyScopeStartup();
    qCInfo(lcIcomAddr) << "CI-V identity: model ID" << Qt::hex << modelId
                     << "at address" << address;
    if (!identified) {
        emit configurationWarning(QStringLiteral(
            "Unrecognized Icom model ID %1. Model-specific controls and transmit "
            "remain disabled.").arg(QString::number(modelId, 16).toUpper()));
    }
    return true;
}

void IcomCivBackend::requestCivIdentity(std::uint64_t sessionGeneration)
{
    if (!m_connected || !m_session || sessionGeneration != m_sessionGeneration
        || m_civReported != 0 || m_civAmbiguous) {
        return;
    }
    const int maxAttempts = m_waitingForWake ? kCivDetectWakeMaxAttempts
                                             : kCivDetectMaxAttempts;
    if (m_civDetectAttempts >= maxAttempts) {
        m_civDetectTimer->stop();
        qCWarning(lcIcomAddr) << "CI-V identification failed after"
                             << m_civDetectAttempts << "attempts";
        if (m_wakeOnConnect) {
            m_wakeOnConnect = false; // one request per initial connection attempt
            // Auto uses the authenticated network radio's advertised destination.
            // This selects where to send power-on, never a capability identity.
            const uint address = m_civAddressPinned ? m_session->civAddress()
                                                   : m_session->advertisedCivAddress();
            if (address > 0 && address < 0xE0) {
                emit extensionStatus(QStringLiteral("icom"), QStringLiteral("power.wakeNeeded"),
                    QVariantMap{{QStringLiteral("modelId"), m_wakeModelId},
                                {QStringLiteral("address"), address}});
                return;
            }
            emit configurationWarning(QStringLiteral("Radio did not provide a wake address. Retry the connection."));
            return;
        }
        emit configurationWarning(QStringLiteral(
            "The Icom network connection is open, but the radio did not answer "
            "model identification. Check its network CI-V settings and selected "
            "CI-V address, then reconnect. Receive audio and transmit require identification."));
        return;
    }
    ++m_civDetectAttempts;
    qCInfo(lcIcomAddr) << "CI-V identification attempt" << m_civDetectAttempts
                      << "of" << maxAttempts;
    queueRead(cmdReadId(m_civAddressPinned ? m_session->civAddress()
                                         : kBroadcastAddress),
              m_civAddressPinned ? "identity.directed" : "identity.broadcast",
              IcomCivScheduler::Priority::Operator);
    pumpCiv(nowMs());
}

void IcomCivBackend::onSessionConnected(const QString& deviceName)
{
    m_deviceName = deviceName.trimmed();
    const std::string stableRadioId = radioIdHex(m_session->radioId());
    if (stableRadioId.empty()) {
        m_memoryImportSource.clear();
    } else {
        m_memoryImportSource = QStringLiteral("icom:%1").arg(
            QString::fromStdString(stableRadioId));
    }
    m_connected = true;
    m_connectedAtMs = nowMs();
    m_frequencyHz = 0; // A new session must establish its own receive frequency.
    m_lastIncident.clear();
    m_civScheduler.clearTransactionHistory();
    m_civScheduler.setTxActive(false);
    m_civScheduler.setInteractiveQuietUntil(0, 0);
    m_pttIncidentReported = false;
    m_civBacklogIncidentReported = false;
    m_txSpeakerMuteUntilMs = 0;
    m_monitorConfirmedOff = false;
    m_lastTransceiveAtMs = -1;
    m_lastDualTransceivePollMs = 0;
    m_pendingMode.reset();
    m_repeaterTsqlOn.reset();
    m_basicTsqlRequestedMode.clear();
    m_squelchOpen = false;
    m_compEnable = false;
    m_dualControlPollPhase = 0;
    m_scope = ScopeDecoder{};
    m_scopeCal = ScopeCalibration{};
    m_lastInboundCivAtMs = 0;
    m_lastOutboundCiv.clear();
    m_lastOutboundCivKey.clear();
    m_lastOutboundCivAtMs = 0;

    // Network Radio Name is operator-defined presentation text. Even a name
    // matching a supported model cannot grant capabilities before CI-V replies.
    m_model = &unknownModel();
    publishIdentity();

    // LAN audio is 48 kHz PCM; the seam uses 24 kHz interleaved stereo. The
    // single-receiver converter is built once per session: r8brain is
    // stateful, and a fresh instance per callback restarts its filter history
    // every block, which is audible as a periodic tick.
    m_rxResampler = std::make_unique<Resampler>(
        static_cast<double>(m_audioRateHz), static_cast<double>(kEngineAudioRateHz),
        4096, TxVoiceProcessor::kVoiceSrcTransitionBandPercent);

    // A freshly opened serial pipe can echo traffic before the radio answers
    // 19 00. Retry identity itself; polling the seed cannot recover Auto when
    // the actual radio is at a different address (#5164, IC-7300MK2 logs).
    m_civDetectTimer = new QTimer(this);
    const std::uint64_t generation = m_sessionGeneration;
    connect(m_civDetectTimer, &QTimer::timeout, this, [this, generation] {
        requestCivIdentity(generation);
    });
    m_civDetectTimer->start(kCivDetectIntervalMs);
    requestCivIdentity(generation);
    applyScopeStartup();

    // CONNECTED FIRST, then the state.
    //
    // RadioModel stages the previous session's slices and CLEARS m_slices on
    // the connect edge (stagePreviousSessionModelsForReconnect). Publishing the
    // slice before connected() therefore created it and had it swept away in
    // the same breath — the model ended with no slice at all, which is why
    // click-to-tune reported "Slice capacity is full" (the spectrum could not
    // resolve a tune target, so it fell through to the create-a-slice path
    // against a one-slice radio) and why txSlice never took.
    emit connected();
    publishCapabilities();

    // The pan must be announced before the slice that names it: RadioModel
    // maps a pan id to a neutral index on first sight, and a slice naming an
    // unregistered pan belongs to no pane. Geometry is provisional until the
    // first 0x27 sweep.
    emit panCenterBandwidthChanged(panId(), 0.0, 0.0);

    // One slice, and it exists from the moment we connect. Without it nothing
    // downstream has anything to attach audio to — including the TCI receiver
    // channel, which is routed by slice.
    SliceDelta s;
    s.panId = panId();
    s.inUse = true;
    s.active = true;
    s.txSlice = false;  // CI-V identity establishes transmit eligibility.
    emit sliceChanged(sliceId(), s);

    // Publish conservative placeholders until the identity reply arrives.
    publishModeList();

    discardTxTripletBatch();
    resetReceiveMeterLeases(true);
    m_lastTxAudioSource = TxAudioSource::Microphone;
    publishMeterDefs();

    // RF gain is the continuous 14 02 register (0000..0255, no published dB
    // mapping, hence percent), not the 16 02 preamp.
    emit panRfGainInfoChanged(panId(), 0, 100, 1, QStringLiteral("%"));

    // A small default set so the status bar is alive before any UI declares
    // what it is showing. setMeterVisible() narrows or widens this.
    m_meters.setVisible(MeterId::SMeter, true);
    m_meters.setVisible(MeterId::Overflow, true);
    // The transmit meters. Visible so the poller WILL ask for them — it still
    // only does so while transmitting, which is what the TX/RX split is for.
    m_meters.setVisible(MeterId::Power, true);
    m_meters.setVisible(MeterId::Swr, true);
    m_meters.setVisible(MeterId::Alc, true);
    m_meters.setVisible(MeterId::Comp, m_compEnable);

    m_meterTimer = new QTimer(this);
    connect(m_meterTimer, &QTimer::timeout, this, &IcomCivBackend::onMeterTick);
    m_meterTimer->start(kMeterTickMs);

    m_linkTimer = new QTimer(this);
    connect(m_linkTimer, &QTimer::timeout, this, &IcomCivBackend::onLinkTick);
    m_linkTimer->start(kLinkTickMs);

    // Start the first snapshot request now.  Every remaining startup/control/
    // meter request leaves through the same paced writer on timer ticks.
    pumpCiv(nowMs());


}

void IcomCivBackend::publishModelControls()
{
    SliceDelta s;
    if (m_model && profileFor(*m_model).rxAntenna
        && profileFor(*m_model).rxAntenna->selectable) {
        s.rxAntennaList = QStringList{QStringLiteral("ANT1"),
                                      QStringLiteral("RX-ANT")};
        s.txAntennaList = QStringList{QStringLiteral("ANT1")};
        s.txAntenna = QStringLiteral("ANT1");
        // Selection is adopted only from a validated 12 reply, never from
        // the construction default or a client-side saved antenna.
    } else if (m_model && m_model->isKnown() && !hasDualReceivers()) {
        // Publish the single port so UI, bridge, and TCI surfaces refuse
        // nonexistent RX-ANT / ANT2 selections instead of mutating SliceModel.
        s.rxAntennaList = QStringList{QStringLiteral("ANT1")};
        s.rxAntenna = QStringLiteral("ANT1");
        if (m_model->hasTransmit) {
            s.txAntennaList = QStringList{QStringLiteral("ANT1")};
            s.txAntenna = QStringLiteral("ANT1");
        }
    }
    emit sliceChanged(sliceId(), s);
    publishPreampControls();
    publishAttenuatorControls();
}

void IcomCivBackend::publishAttenuatorControls()
{
    const auto attenSteps = attenStepsFor(*m_model, m_frequencyHz);
    if (!attenSteps.empty()) {
        QStringList labels;
        for (const auto& a : attenSteps)
            labels << QString::fromUtf8(a.label.data(), static_cast<int>(a.label.size()));
        emit panAttenuatorInfoChanged(panId(), labels);
    }
}

void IcomCivBackend::publishPreampControls()
{
    const auto preampLabels = preampLabelsFor(*m_model, m_frequencyHz);
    if (preampLabels.empty()) {
        return;
    }
    QStringList labels;
    for (std::string_view label : preampLabels) {
        labels << QString::fromUtf8(label.data(), static_cast<int>(label.size()));
    }
    emit panPreampInfoChanged(panId(), labels);
}

void IcomCivBackend::onSessionDisconnected(const QString& reason)
{
    if (m_standbyPhase != StandbyPhase::Idle) {
        finishStandbyDisconnect(m_standbyPowerSent
            ? tr("Icom standby unconfirmed because the control session ended.")
            : tr("Icom standby skipped because the control session ended."));
        return;
    }
    m_mainModeConfirmed = false;
    m_pendingMainVfoEdit.reset();
    m_tuneTimer->stop();
    m_tuning = false;
    m_civScheduler.setTxActive(false);
    m_txSpeakerMuteUntilMs = 0;
    m_tuneOperation = {};
    refreshAntennaReplayPermits(nowMs());
    m_preTuneTxPowerPercent = -1;
    const bool was = m_connected;
    if (was && !reason.isEmpty()) {
        recordIncident(QStringLiteral("session-disconnected"), reason);
    }
    m_connected = false;
    discardTxTripletBatch();
    resetReceiveMeterLeases(false);
    m_lastTxAudioSource = TxAudioSource::Microphone;
    if (m_civPaceTimer) {
        m_civPaceTimer->stop();
    }
    m_connectHydrating = false;
    m_connectHydrateUntilMs = 0;
    m_memoryPendingSlots.clear();
    m_memoryRefreshActive = false;
    m_civScheduler.setTxActive(false);
    updateReadPipelineWidth();
    m_txSpeakerMuteUntilMs = 0;
    m_pendingMode.reset();
    ++m_sessionGeneration;
    refreshAntennaReplayPermits(nowMs());
    if (m_session) {
        disconnect(m_session.get(), nullptr, this, nullptr);
    }
    terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                       SchedulerWaiterOutcome::Cancelled);

    // UNKNOWN IS THE ONLY HONEST STARTING POINT for anything the radio told
    // us, and this object outlives the session: the same backend serves the
    // next connect, and a radio swap in one process reaches a DIFFERENT radio.
    // Carrying these over meant Radio Health could print the previous radio's
    // MOD levels beside the new radio's selection, and a surviving
    // m_lastModInputWarning silently swallowed a warning that was still true
    // in the new session because it happened to read the same.
    m_dataOffModInput = -1;
    m_dataModInput = -1;
    m_usbModLevelPercent = -1;
    m_accessoryModLevelPercent = -1;
    m_networkModLevelPercent = -1;
    m_micGainReported = false;
    m_squelchOnAtZero = false;
    m_squelchOn = false;
    m_pcAudioEnabled.reset();
    m_dataOffModRestore.reset();
    m_lastModInputWarning.clear();
    m_gpsSource = -1;
    m_gpsPositionValid = false;
    m_ntpAccess.finish();

    if (extendedFmReadbackProfileFor(m_model)) {
        SliceDelta d;
        d.fmDtcsCode = -1;
        d.fmDtcsTxReverse = false;
        d.fmDtcsRxReverse = false;
        emit sliceChanged(sliceId(), d);
    }

    if (was)
        emit disconnected();
    if (!reason.isEmpty())
        emit connectionError(reason);
}

void IcomCivBackend::checkModInput()
{
    const auto mod = currentModulationProfile();
    if (!mod)
        return;
    const auto name = [&mod](int value) {
        for (const ModulationInputChoice& choice : mod->choices) {
            if (choice.value == value) {
                return QString::fromUtf8(choice.label.data(),
                                         static_cast<int>(choice.label.size()));
            }
        }
        return QStringLiteral("unknown(%1)").arg(value);
    };

    QStringList wrong;
    // ONLY THE "ON" DIRECTION IS THE CLIENT'S BUSINESS. PC Audio on and
    // DATA OFF MOD somewhere else is a real fault: the radio keys and puts no
    // modulation on the air. PC Audio OFF makes no claim at all — the operator
    // is then free to route voice from MIC, USB, ACC or anything else, and
    // asserting an expected value there would be the client telling a working
    // radio it is misconfigured.
    if (!m_dataMode && m_pcAudioEnabled && *m_pcAudioEnabled && m_dataOffModInput >= 0
        && m_dataOffModInput != mod->networkOnlyValue) {
        wrong << QStringLiteral("PC Audio is on but DATA OFF MOD is %1")
                     .arg(name(m_dataOffModInput));
    }
    if (m_dataMode && m_dataModInput >= 0
        && m_dataModInput != mod->networkOnlyValue) {
        const QString variant = hasDualReceivers()
            ? QStringLiteral("DATA%1 MOD").arg(m_receivers[m_dualTxReceiver].data)
            : QStringLiteral("DATA MOD");
        wrong << QStringLiteral("%1 is %2, so network digital audio is ignored")
                     .arg(variant, name(m_dataModInput));
    }
    if (wrong.isEmpty()) {
        m_lastModInputWarning.clear();
        return;
    }

    // NAME THE REMEDY, because this client deliberately will not apply it
    // unasked: DATA OFF MOD is the radio's to persist (Constitution III), so
    // the fix has to come from the operator. Without the second sentence the
    // advisory describes a fault and leaves them to guess that the button they
    // already have is what corrects it.
    const QString warning = hasDualReceivers()
        ? QStringLiteral("Icom modulation input: %1. Select a DATA variant configured for LAN, "
                         "or change that variant's MOD Input on the radio. "
                         "PC Audio selects DATA OFF input only.").arg(wrong.join(QStringLiteral(", ")))
        :
        QStringLiteral("Icom modulation input: %1. Toggle PC Audio off and on to "
                       "select it, or set it on the radio's front panel "
                       "(MENU > SET > Connectors > MOD Input). Check Radio Health "
                       "for the reported source and level.")
            .arg(wrong.join(QStringLiteral(", ")));
    if (warning != m_lastModInputWarning) {
        m_lastModInputWarning = warning;
        emit configurationWarning(warning);
    }
}

void IcomCivBackend::publishPhoneModulationLevel()
{
    const auto mod = currentModulationProfile();
    if (!mod || !mod->phoneLevelFollowsNetworkInput) {
        return;
    }

    const int activeInput = m_dataMode ? m_dataModInput : m_dataOffModInput;
    if (activeInput == mod->networkOnlyValue && m_networkModLevelPercent >= 0) {
        TransmitDelta t;
        t.micLevel = m_networkModLevelPercent;
        emit transmitChanged(t);
    } else if (activeInput >= 0 && activeInput != mod->networkOnlyValue
               && m_micGainReported) {
        // Preserve the established physical-input behavior whenever LAN is not
        // selected.  In particular, a connect-time source read must not leave
        // a stale LAN value displayed after the operator changes the radio.
        TransmitDelta t;
        t.micLevel = m_micGainPercent;
        emit transmitChanged(t);
    }
}

void IcomCivBackend::applyScopeStartup()
{
    if (!m_session || !m_model->hasScope || m_scopeStarted)
        return;
    // ONCE PER SESSION, because it is now called from two places. The connect
    // edge runs it for a radio the handshake name already resolved; a radio
    // resolved LATE — only by its 0x19 0x00 address, which is the case
    // auto-detect newly makes reachable — would otherwise never have its scope
    // switched on at all, and would show the black panadapter this function
    // exists to prevent.
    m_scopeStarted = true;
    if (hasDualReceivers()) {
        // Both native scopes share one CI-V stream. 27 11 may be refused on
        // LAN; that does not invalidate sweeps delivered by the radio.
        sendUserCommand(cmdScopeOnOff(m_session->civAddress(), true));
        sendUserCommand(cmdScopeDataOutput(m_session->civAddress(), true));
        return;
    }
    // BOTH switches. Enabling only 0x27 0x10 turns the scope on the radio's own
    // screen and sends us nothing — the number-one "black panadapter" cause.
    queueWrite(cmdScopeOnOff(m_session->civAddress(), true), "scope.on",
               IcomCivScheduler::Priority::Maintenance, false);
    queueWrite(cmdScopeDataOutput(m_session->civAddress(), true), "scope.output",
               IcomCivScheduler::Priority::Maintenance, false);

    // The radio owns its scope mode: read it, then initialise the panadapter
    // from the reply (initialiseScopeMode). Old firmware answers FA to the
    // read; see handleScopeRefusal().
    publishScopeModes();
    if (hasSelectedBandDualwatch()) {
        const auto addr = m_session->civAddress();
        for (const auto sub : {scope::kOnOff, scope::kDataOutput}) {
            const auto read = buildFrameSub(addr, cmd::kScope, sub);
            queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Maintenance);
        }
    } else if (scopeModesOffered()) {
        m_scopeInitPending = true;
        queueScopeStartupReads();
    }
}

// The edge slot first, then the mode: a Fixed reply is judged against the slot
// the radio is showing (ours, or one of the operator's presets). An FA to the
// slot read leaves the slot unknown; only the mode read decides the firmware.
void IcomCivBackend::queueScopeStartupReads()
{
    queueRead(cmdReadScopeEdgeNumber(m_session->civAddress(), m_scopeSelector), "scope.edge.read",
              IcomCivScheduler::Priority::Maintenance);
    queueRead(cmdReadScopeMode(m_session->civAddress(), m_scopeSelector), "scope.mode.read",
              IcomCivScheduler::Priority::Maintenance);
}

// The first mode the radio reports this session. Center is the one mode no
// panadapter should start in (the window is slaved to the VFO), so it is
// initialised to SCROLL-F; SCROLL-F and Fixed are the operator's and are kept.
void IcomCivBackend::initialiseScopeMode(ScopeMode reported)
{
    if (!m_scopeInitPending) {
        return;
    }
    m_scopeInitPending = false;
    if (!m_session || !scopeModesOffered()) {
        return;
    }
    if (reported != ScopeMode::Centre) {
        // Kept as found, slot included: a front-panel Fixed on slot 1-3 is the
        // operator's preset (gestures are refused on it, see setPanCenter), and
        // in SCROLL-F the first gesture here moves the radio to our slot 4.
        // Nothing is written until the operator does something.
        qCInfo(lcIcomPan).noquote()
            << "scope mode at startup: radio is in"
            << (reported == ScopeMode::Fixed ? "Fixed"
                : reported == ScopeMode::ScrollF ? "SCROLL-F" : "SCROLL-C")
            << "on edge slot"
            << (m_scopeEdgeNumber > 0 ? QString::number(m_scopeEdgeNumber)
                                      : QStringLiteral("(not yet read)"))
            << "- kept, nothing written";
        return;
    }
    qCInfo(lcIcomPan) << "scope mode at startup: radio is in Center - initialising SCROLL-F";
    m_scopeView = ScopeView::ScrollF;
    m_scopeModeRequestedAtMs = nowMs();
    m_scopePublishedModeIndex = scopeModeIndexFor(m_scopeView);
    emit panScopeModeChanged(panId(), m_scopePublishedModeIndex);
    publishZoomPlacement();
    selectScopeEdgeSlot(IcomCivScheduler::Priority::Maintenance);
    queueWrite(cmdScopeMode(m_session->civAddress(),
                            static_cast<std::uint8_t>(ScopeMode::ScrollF), m_scopeSelector),
               "scope.mode", IcomCivScheduler::Priority::Maintenance, false);
    m_scopeEnsureVfoVisible = true;
}

bool IcomCivBackend::scopeModesOffered() const
{
    if (!m_model || !m_model->hasScope || m_scopeScrollRefused) {
        return false;
    }
    const ScopeCommandProfile& scope = profileFor(*m_model).scope;
    return scope.center && scope.scrollFixed && scope.dedicatedEdgeSlot > 0
        && scope.edgeTable != ScopeEdgeTable::None;
}

// SCROLL-F always; Fixed only when chosen here and showing our slot, because a
// front-panel Fixed shows one of the operator's presets, which we never write.
// A mode just commanded here counts before the radio's sweeps catch up.
bool IcomCivBackend::scopeWindowIsEdgeDriven() const
{
    if (!scopeModesOffered()) {
        return false;
    }
    if (scopeModeChangeInFlight()) {
        return scopeViewUsesEdgeSlot() && m_scopeUpperHz > m_scopeLowerHz;
    }
    if (!m_scopeReportedMode) {
        return false;
    }
    if (*m_scopeReportedMode == ScopeMode::ScrollF) {
        return true;
    }
    // An unread slot (before the startup 27 16 reply) is not ours.
    return *m_scopeReportedMode == ScopeMode::Fixed
        && m_scopeView == IcomCivBackend::ScopeView::Fixed
        && m_scopeEdgeNumber == scopeEdgeSlot();
}

bool IcomCivBackend::scopeViewUsesEdgeSlot() const
{
    return scopeModesOffered() && m_scopeView != IcomCivBackend::ScopeView::Center;
}

std::span<const ScopeEdgeRange> IcomCivBackend::scopeEdgeRanges() const
{
    if (!m_model) {
        return {};
    }
    switch (profileFor(*m_model).scope.edgeTable) {
    case ScopeEdgeTable::Hf:     return kScopeEdgeRangesHf;
    case ScopeEdgeTable::Hf60:   return std::span{kScopeEdgeRangesHf}.first(12);
    case ScopeEdgeTable::Ic705:  return kScopeEdgeRangesIc705;
    case ScopeEdgeTable::Ic9700: return kScopeEdgeRangesIc9700;
    case ScopeEdgeTable::None:   break;
    }
    return {};
}

std::optional<ScopeEdgeRange> IcomCivBackend::scopeEdgeRangeAt(std::uint64_t hz) const
{
    if (hz == 0) {
        return std::nullopt;
    }
    return scopeEdgeRangeFor(scopeEdgeRanges(), hz);
}

// The IC-9700 can report the operating VFO on one band while streaming SUB
// on another. Only the received sweep identifies the band of that view.
bool IcomCivBackend::subScopeOutsideRange(const ScopeEdgeRange& range) const
{
    return m_scopeSelector == 1
        && (m_scopeUpperHz <= m_scopeLowerHz
            || m_scopeUpperHz < static_cast<std::int64_t>(range.lowerHz)
            || m_scopeLowerHz > static_cast<std::int64_t>(range.upperHz));
}

// The window on screen: the one in flight if any, else the last sweep's.
std::optional<ScopeEdgeWindow> IcomCivBackend::scopeShownWindow() const
{
    if (m_scopeEdgeTarget) {
        return m_scopeEdgeTarget;
    }
    if (m_scopeUpperHz > m_scopeLowerHz && m_scopeLowerHz >= 0) {
        return ScopeEdgeWindow{static_cast<std::uint64_t>(m_scopeLowerHz),
                               static_cast<std::uint64_t>(m_scopeUpperHz)};
    }
    return std::nullopt;
}

std::optional<ScopeEdgeRange> IcomCivBackend::scopeShownRange() const
{
    if (m_scopeEdgeTarget && m_scopeEdgeTargetRange > 0) {
        for (const ScopeEdgeRange& r : scopeEdgeRanges()) {
            if (r.number == m_scopeEdgeTargetRange) {
                return r;
            }
        }
    }
    if (const auto w = scopeShownWindow()) {
        return scopeEdgeRangeAt((w->lowerHz + w->upperHz) / 2);
    }
    return scopeEdgeRangeAt(m_frequencyHz);
}

// The VFO a window must hold: our newest tune while its echo is outstanding,
// else the radio's last report. The GUI tunes before it reveals, so this is
// the frequency a reveal or a band change is about.
std::uint64_t IcomCivBackend::scopeVfoHz() const
{
    if (hasSelectedBandDualwatch() && m_confirmedScopeSource != 0) { return 0; }
    if (!m_scopeRecentTunes.empty()
        && nowMs() - m_scopeRecentTunes.back().atMs < kScopeCommandedTuneMs) {
        return m_scopeRecentTunes.back().hz;
    }
    return m_frequencyHz;
}

void IcomCivBackend::noteCommandedTune(std::uint64_t hz)
{
    const qint64 now = nowMs();
    while (!m_scopeRecentTunes.empty()
           && (now - m_scopeRecentTunes.front().atMs >= kScopeCommandedTuneMs
               || m_scopeRecentTunes.size() >= kScopeCommandedTuneRing)) {
        m_scopeRecentTunes.pop_front();
    }
    m_scopeRecentTunes.push_back({hz, now});
}

// The newest tune stays ours until we command another: its echo can arrive
// seconds later, on the next 03 poll, after a fast spin.
bool IcomCivBackend::wasCommandedTune(std::uint64_t hz) const
{
    if (m_scopeRecentTunes.empty()) {
        return false;
    }
    const qint64 now = nowMs();
    // The newest tune stays ours until its echo lands or the bound lapses;
    // after that a dial move onto the same frequency is the operator's.
    if (m_scopeRecentTunes.back().hz == hz
        && now - m_scopeRecentTunes.back().atMs < kScopeCommandedTuneEchoMs) {
        return true;
    }
    return std::ranges::any_of(m_scopeRecentTunes, [&](const CommandedTune& t) {
        return t.hz == hz && now - t.atMs < kScopeCommandedTuneMs;
    });
}

// Every radio-reported VFO move. A new range brings back the radio's own slot
// for that band, so ours is re-selected when ours is what the radio was
// showing; on an operator's slot (or before the startup read) nothing is
// touched. A move AetherSDR did not command (the dial, a front-panel recall,
// another CI-V client) is followed here; the GUI already placed the window for
// the tunes it sent. The session's first report is a reading, not a move.
void IcomCivBackend::onScopeVfoMoved(std::uint64_t previousHz, std::uint64_t hz)
{
    if (hasSelectedBandDualwatch() && m_confirmedScopeSource != 0) { return; }
    if (!scopeViewUsesEdgeSlot() || !m_connected || hz == 0 || previousHz == 0
        || previousHz == hz) {
        return;
    }
    const auto after = scopeEdgeRangeAt(hz);
    const auto before = scopeEdgeRangeAt(previousHz);
    if (after && subScopeOutsideRange(*after)) {
        return;
    }
    if (after && (!before || before->number != after->number)) {
        if (m_scopeEdgeNumber != scopeEdgeSlot()) {
            return;
        }
        qCInfo(lcIcomPan) << "VFO entered edge range" << after->number
                          << "- re-selecting slot" << scopeEdgeSlot();
        selectScopeEdgeSlot(IcomCivScheduler::Priority::Operator);
        pumpCiv(nowMs());
        if (!m_scopeEdgeTarget || m_scopeEdgeTargetRange != after->number) {
            resetScopeEdgeState();
            m_scopeEnsureVfoVisible = true;
        }
        return;
    }
    if (wasCommandedTune(hz) || !scopeWindowIsEdgeDriven()) {
        return;
    }
    const auto window = scopeShownWindow();
    const auto shownRange = scopeShownRange();
    if (!window || !after || !shownRange || shownRange->number != after->number) {
        return;
    }
    if (const auto centre = scopeFollowCentre(
            static_cast<double>(window->lowerHz), static_cast<double>(window->upperHz),
            static_cast<double>(previousHz), static_cast<double>(hz),
            kScopeFollowZoneFraction, kScopeFollowInsetFraction)) {
        requestScopeEdgeWindow(*centre, static_cast<double>(window->upperHz - window->lowerHz),
                               "follow");
    }
}

// In SCROLL-F every window keeps the VFO a margin inside, because the radio
// pages straight away from any window that loses it. Fixed never pages.
double IcomCivBackend::scopeDragCentre(double requestedHz, double widthHz) const
{
    const std::uint64_t vfoHz = scopeVfoHz();
    const bool scrollF = scopeModeChangeInFlight()
        ? m_scopeView == IcomCivBackend::ScopeView::ScrollF
        : m_scopeReportedMode && *m_scopeReportedMode == ScopeMode::ScrollF;
    if (!scrollF || vfoHz == 0) {
        return requestedHz;
    }
    return scopeCentreHoldingVfo(requestedHz, widthHz, static_cast<double>(vfoHz),
                                 std::max(widthHz * kScopeDragVfoMarginFraction,
                                          kScopeDragVfoMarginMinHz));
}

int IcomCivBackend::scopeEdgeSlot() const
{
    return m_model ? profileFor(*m_model).scope.dedicatedEdgeSlot : 0;
}

bool IcomCivBackend::scopeModeChangeInFlight() const
{
    return m_scopeModeRequestedAtMs > 0
        && nowMs() - m_scopeModeRequestedAtMs < kScopeModeRequestGraceMs;
}

// Queued: RadioModel writes the requested centre into the pan model after the
// refusing call returns, so a direct emit would be overwritten.
void IcomCivBackend::putBackScopeView()
{
    if (m_scopeSpanHz <= 0) {
        return;
    }
    const double centreMhz = static_cast<double>(m_scopeCentreHz) / 1e6;
    const double widthMhz = static_cast<double>(m_scopeSpanHz * 2) / 1e6;
    QMetaObject::invokeMethod(this, [this, centreMhz, widthMhz] {
        emit panCenterBandwidthChanged(panId(), centreMhz, widthMhz);
    }, Qt::QueuedConnection);
}

void IcomCivBackend::selectScopeEdgeSlot(IcomCivScheduler::Priority priority)
{
    if (!m_session || scopeEdgeSlot() < 1) {
        return;
    }
    queueWrite(cmdScopeEdgeNumber(m_session->civAddress(), scopeEdgeSlot(), m_scopeSelector),
               "scope.edge", priority, true);
    // Optimistic; a front-panel change is caught by the hold-expiry re-read.
    m_scopeEdgeNumber = scopeEdgeSlot();
}

void IcomCivBackend::publishScopeModes()
{
    if (!scopeModesOffered()) {
        // An Icom scope without a choice (model or firmware) publishes its one
        // mode; no scope publishes none. The row shows dimmed either way.
        const bool hasScope = m_model && m_model->hasScope;
        emit panScopeModesChanged(panId(), hasScope ? QStringList{QStringLiteral("Center")}
                                                    : QStringList{});
        if (hasScope) {
            emit panScopeModeChanged(panId(), kScopeModeIndexCenter);
        }
        publishZoomPlacement(/*force*/ true);
        return;
    }
    emit panScopeModesChanged(panId(), {QStringLiteral("Center"), QStringLiteral("Scroll-F"),
                                        QStringLiteral("Fixed")});
    // Published optimistically, like the preamp; the grace window that lets a
    // commanded mode count before its sweeps arrive is armed only by a write.
    m_scopePublishedModeIndex = scopeModeIndexFor(m_scopeView);
    emit panScopeModeChanged(panId(), m_scopePublishedModeIndex);
    publishZoomPlacement(/*force*/ true);
}

void IcomCivBackend::noteSweepScopeMode(ScopeMode mode)
{
    const bool changed = !m_scopeReportedMode || *m_scopeReportedMode != mode;
    m_scopeReportedMode = mode;
    // The radio's mode is the mirror's source, except while our own change is
    // still in flight (sweeps queued before it carry the old mode).
    if (!scopeModeChangeInFlight()) {
        if (mode == ScopeMode::Centre) {
            m_scopeView = ScopeView::Center;
        } else if (mode == ScopeMode::Fixed) {
            m_scopeView = ScopeView::Fixed;
        } else if (mode == ScopeMode::ScrollF) {
            m_scopeView = ScopeView::ScrollF;
        } else {
            // SCROLL-C is span-based like Center and uses no edge slot.
            m_scopeView = ScopeView::Center;
        }
    }
    initialiseScopeMode(mode);
    if (changed && !scopeWindowIsEdgeDriven()) {
        resetScopeEdgeState();
    }
    publishReportedScopeMode();
    publishZoomPlacement();
}

// The Scope row lights the radio's reported mode. Fixed lights only on our
// slot: a front-panel Fixed on slot 1-3 shows the operator's preset, not the
// Fixed this menu offers, so nothing lights (like SCROLL-C) and a click on
// Fixed reclaims slot 4 through setPanScopeMode instead of being swallowed
// as "already selected". Re-run when the slot changes, not only the mode.
void IcomCivBackend::publishReportedScopeMode()
{
    if (!scopeModesOffered() || !m_scopeReportedMode) {
        return;
    }
    const ScopeMode mode = *m_scopeReportedMode;
    const int index = mode == ScopeMode::Centre  ? kScopeModeIndexCenter
                    : mode == ScopeMode::ScrollF ? kScopeModeIndexScrollF
                    : (mode == ScopeMode::Fixed && m_scopeEdgeNumber == scopeEdgeSlot())
                        ? kScopeModeIndexFixed : -1;
    if (index == m_scopePublishedModeIndex || scopeModeChangeInFlight()) {
        return;
    }
    qCInfo(lcIcomPan) << "radio reports scope mode" << static_cast<int>(mode)
                      << "on edge slot" << m_scopeEdgeNumber;
    m_scopePublishedModeIndex = index;
    emit panScopeModeChanged(panId(), index);
}

PanZoomPlacement IcomCivBackend::zoomPlacement() const
{
    if (hasSelectedBandDualwatch() && m_confirmedScopeSource != 0) {
        return PanZoomPlacement::Unavailable;
    }
    if (!m_model || !m_model->hasScope) {
        return PanZoomPlacement::Unknown;
    }
    if (!scopeModesOffered()) {
        return PanZoomPlacement::FitAroundCenter;
    }
    if (scopeWindowIsEdgeDriven()) {
        return PanZoomPlacement::CenterAllocation;
    }
    if (scopeModeChangeInFlight()) {
        return m_scopeView == ScopeView::Center ? PanZoomPlacement::FitAroundCenter
                                                : PanZoomPlacement::Unknown;
    }
    if (!m_scopeReportedMode) {
        return PanZoomPlacement::Unknown;
    }
    // Fixed that is not edge-driven (an operator preset, or a slot never read
    // back) is put back by setPanBandwidth().
    if (*m_scopeReportedMode == ScopeMode::Fixed) {
        return PanZoomPlacement::Unavailable;
    }
    // Center and SCROLL-C take a span around the radio's center.
    return PanZoomPlacement::FitAroundCenter;
}

void IcomCivBackend::publishZoomPlacement(bool force)
{
    // The hold follows the mode the radio last reported, so a commanded change
    // still in flight (placement Unknown) keeps it; before any report nothing
    // is promised.
    const bool holds = scopeModesOffered() && m_scopeReportedMode
        && scopeModeHoldsView(*m_scopeReportedMode);
    if (force || m_viewHoldPublished != holds) {
        m_viewHoldPublished = holds;
        emit panViewHoldChanged(panId(), holds);
    }
    const PanZoomPlacement placement = zoomPlacement();
    if (!force && m_zoomPlacementPublished == placement) {
        return;
    }
    m_zoomPlacementPublished = placement;
    emit panZoomPlacementChanged(panId(), placement);
}

void IcomCivBackend::setPanScopeMode(const QString& id, int index)
{
    if (hasSelectedBandDualwatch() && (id != panId() || m_confirmedScopeSource != 0)) {
        putBackScopeView();
        return;
    }
    if (hasDualReceivers()) {
        bool ok = false;
        const int receiver = id.toInt(&ok);
        if (!ok || receiver < 0 || receiver > 1 || index < 0 || index > 2
            || !m_session || !m_connected) { return; }
        const std::array<ScopeMode,3> modes{ScopeMode::Centre, ScopeMode::ScrollF, ScopeMode::Fixed};
        auto& state = m_receivers[receiver];
        state.viewInitialized = true;
        state.windowTarget.reset();
        state.pendingCenterHz.reset();
        state.windowFlushScheduled = false;
        ++state.windowEpoch;
        sendUserCommand(cmdScopeMode(m_session->civAddress(),
            static_cast<std::uint8_t>(modes[index]), static_cast<std::uint8_t>(receiver)));
        return;
    }
    if (!scopeModesOffered()) {
        return;
    }
    const IcomCivBackend::ScopeView view = index == kScopeModeIndexFixed
        ? IcomCivBackend::ScopeView::Fixed
        : index == kScopeModeIndexScrollF ? IcomCivBackend::ScopeView::ScrollF
                                          : IcomCivBackend::ScopeView::Center;
    // Seed our slot from the window on screen, so an edge mode starts where the
    // operator is looking (the radio's own SCROLL-F paging is never stored).
    const auto seedWindow = scopeShownWindow();
    m_scopeView = view;
    resetScopeEdgeState();
    // The operator's pick is the mode now; a startup report still in flight
    // must not initialize over it.
    m_scopeInitPending = false;
    m_scopeModeRequestedAtMs = nowMs();
    m_scopePublishedModeIndex = scopeModeIndexFor(view);
    emit panScopeModeChanged(panId(), m_scopePublishedModeIndex);
    publishZoomPlacement();
    if (!m_session || !m_connected) {
        return;
    }
    qCInfo(lcIcomPan) << "operator selects scope mode" << scopeViewName(view);
    const bool usesSlot = scopeViewUsesEdgeSlot();
    // Preset, then slot, then mode: the first sweep in the new mode is already
    // the seeded window rather than a flash of the slot's old one.
    bool seeded = false;
    if (usesSlot && seedWindow) {
        if (const auto range = scopeEdgeRangeAt(scopeVfoHz()); range && !subScopeOutsideRange(*range)) {
            const double width = static_cast<double>(seedWindow->upperHz - seedWindow->lowerHz);
            double centre = (static_cast<double>(seedWindow->lowerHz) + seedWindow->upperHz) / 2.0;
            // A Fixed window the VFO was dragged off would make the radio page
            // as soon as SCROLL-F lands, so it keeps the VFO inside like a drag.
            if (view == IcomCivBackend::ScopeView::ScrollF && scopeVfoHz() > 0) {
                centre = scopeCentreHoldingVfo(centre, width, static_cast<double>(scopeVfoHz()),
                                               std::max(width * kScopeDragVfoMarginFraction,
                                                        kScopeDragVfoMarginMinHz));
            }
            const ScopeEdgeWindow w = clampScopeEdgeWindow(*range, centre, width);
            writeScopeEdgeWindow(range->number, w);
            seeded = true;
        }
    }
    if (usesSlot) {
        selectScopeEdgeSlot(IcomCivScheduler::Priority::Operator);
    }
    queueWrite(cmdScopeMode(m_session->civAddress(),
                            static_cast<std::uint8_t>(scopeWireModeFor(view)), m_scopeSelector),
               "scope.mode", IcomCivScheduler::Priority::Operator, true);
    pumpCiv(nowMs());
    m_scopeEnsureVfoVisible = usesSlot && !seeded;
}

void IcomCivBackend::handleScopeReply(const CivFrame& frame)
{
    if (!frame.hasSub || frame.data.size() < 2 || frame.data[0] != m_scopeSelector) {
        return;
    }
    if (frame.sub == scope::kEdgeNumber) {
        const int edge = decodeBcdByte(frame.data[1]);
        // A read answered before our queued select went out describes the
        // slot that select is replacing.
        if (m_civScheduler.hasQueuedOrInFlight("scope.edge")) {
            return;
        }
        if (edge >= 1 && edge <= 4) {
            if (edge != m_scopeEdgeNumber) {
                qCInfo(lcIcomPan) << "scope edge slot" << edge;
            }
            m_scopeEdgeNumber = edge;
            publishReportedScopeMode();
            publishZoomPlacement();
        }
    } else if (frame.sub == scope::kMode) {
        const int mode = decodeBcdByte(frame.data[1]);
        if (mode >= 0 && mode <= static_cast<int>(ScopeMode::ScrollF)) {
            noteSweepScopeMode(static_cast<ScopeMode>(mode));
        }
    }
}

// FA to a scope write or mode read. "scope.mode"/"scope.edge" mean firmware without
// SCROLL-F or slot 4 (IC-705 < 1.20, IC-9700 < 1.30): fall back to Center for
// the session and say so. "scope.edgewin" is a refused window: show the
// radio's own.
void IcomCivBackend::handleScopeRefusal(const std::string& key)
{
    if (key == "scope.edgewin") {
        qCWarning(lcIcomPan) << "radio refused the scope edge window (CI-V FA)";
        resetScopeEdgeState();
        if (m_scopeUpperHz > m_scopeLowerHz) {
            emit panCenterBandwidthChanged(panId(), static_cast<double>(m_scopeCentreHz) / 1e6,
                                           static_cast<double>(m_scopeUpperHz - m_scopeLowerHz)
                                               / 1e6);
        }
        return;
    }
    if ((key != "scope.mode" && key != "scope.mode.read" && key != "scope.edge")
        || m_scopeScrollRefused) {
        return;
    }
    m_scopeInitPending = false;
    qCWarning(lcIcomPan) << "radio refused" << QString::fromStdString(key)
                         << "- no SCROLL-F on this firmware; keeping Center";
    m_scopeScrollRefused = true;
    resetScopeEdgeState();
    publishScopeModes();
    publishCapabilities();  // scopeModesOffered() just changed what is declared
    if (m_session) {
        // A SCROLL-F write still queued behind the refused one must not follow it.
        m_civScheduler.cancelQueued("scope.mode");
        queueWrite(cmdScopeMode(m_session->civAddress(),
                                static_cast<std::uint8_t>(ScopeMode::Centre), m_scopeSelector),
                   "scope.centre", IcomCivScheduler::Priority::Operator, true);
        pumpCiv(nowMs());
    }
    emit configurationWarning(
        tr("This radio's firmware has no SCROLL-F scope mode, so the panadapter stays "
           "centered on the VFO. Updating the radio's firmware (IC-705 1.20 or later, "
           "IC-9700 1.30 or later) adds it."));
}

void IcomCivBackend::resetScopeEdgeState()
{
    m_scopeEdgeTarget.reset();
    m_scopeEdgeWritten.reset();
    m_scopeEdgeTargetRange = 0;
    m_scopeEdgeWrittenRange = 0;
    m_scopeEdgeHoldUntilMs = 0;
    m_scopePendingCentreHz.reset();
    if (m_scopeEdgeWriteTimer) {
        m_scopeEdgeWriteTimer->stop();
    }
    if (!m_connected || !m_scopeStarted) {
        // A new session (or a new radio) re-reads all of this.
        m_scopeReportedMode.reset();
        m_scopePublishedModeIndex = -2;
        m_zoomPlacementPublished.reset();
        m_viewHoldPublished.reset();
        m_scopeModeRequestedAtMs = 0;
        m_scopeEdgeNumber = 0;
        m_scopeLowerHz = 0;
        m_scopeUpperHz = 0;
        m_scopeEnsureVfoVisible = false;
        m_scopeScrollRefused = false;
        m_scopeInitPending = false;
        m_scopeView = ScopeView::ScrollF;
        m_scopeSelector = 0;
        m_scopeSelectorSeenAtMs.reset();
        m_scopeLastEdgeWriteMs.reset();
        m_scopeBlankSweepUntilMs = 0;
        m_scopeRecentTunes.clear();
    }
}

// Every Fixed / SCROLL-F window change comes through here. The window is made
// legal for `range` (default: the one on screen) and becomes the view's target
// at once; the write goes out on the next event-loop turn at most every
// kScopeEdgeWriteIntervalMs, carrying the latest target, so a zoom's centre
// and width cost one write and a drag of any length a handful.
void IcomCivBackend::requestScopeEdgeWindow(double centreHz, double widthHz, const char* why,
                                            std::optional<ScopeEdgeRange> range)
{
    if (!m_session || !m_connected || scopeEdgeSlot() < 1
        || (hasSelectedBandDualwatch() && m_confirmedScopeSource != 0)) {
        return;
    }
    if (!range) {
        range = scopeShownRange();
    }
    if (!range) {
        qCDebug(lcIcomPan) << "scope edge request (" << why << ") outside every edge range";
        return;
    }
    if (subScopeOutsideRange(*range)) {
        putBackScopeView();
        return;
    }
    const auto before = scopeShownWindow();
    double heldCentre = centreHz;
    if (const auto vfoRange = scopeEdgeRangeAt(scopeVfoHz());
        vfoRange && vfoRange->number == range->number) {
        heldCentre = scopeDragCentre(centreHz, widthHz);
    }
    const ScopeEdgeWindow w = clampScopeEdgeWindow(*range, heldCentre, widthHz);
    const double gotCentre = (static_cast<double>(w.lowerHz) + static_cast<double>(w.upperHz)) / 2.0;
    const double gotWidth = static_cast<double>(w.upperHz - w.lowerHz);
    const double beforeWidth = before ? static_cast<double>(before->upperHz - before->lowerHz) : 0.0;
    m_scopeEdgeTarget = w;
    m_scopeEdgeTargetRange = range->number;
    m_scopeEdgeHoldUntilMs = nowMs() + kScopeEdgeHoldMs;
    qCDebug(lcIcomPan) << "scope edge target (" << why << "):" << w.lowerHz << "-" << w.upperHz
                       << "Hz, range" << range->number << "slot" << scopeEdgeSlot();

    // A new width is announced now: RadioModel then writes only the centre,
    // keeping the width, so the view never sees the old width again. A centre
    // the limits moved is re-asserted queued, after RadioModel's own write.
    // Re-asserting a kHz-rounded centre on every drag event would fight a slow drag.
    const double centreMhz = gotCentre / 1e6;
    const double widthMhz = gotWidth / 1e6;
    if (std::abs(gotWidth - beforeWidth) > kScopeEdgeMatchHz) {
        emit panCenterBandwidthChanged(panId(), centreMhz, widthMhz);
    }
    if (std::abs(gotCentre - centreHz) > kScopeEdgeMatchHz) {
        QMetaObject::invokeMethod(this, [this, centreMhz, widthMhz] {
            emit panCenterBandwidthChanged(panId(), centreMhz, widthMhz);
        }, Qt::QueuedConnection);
    }

    if (!m_scopeEdgeWriteTimer) {
        m_scopeEdgeWriteTimer = new QTimer(this);
        m_scopeEdgeWriteTimer->setSingleShot(true);
        connect(m_scopeEdgeWriteTimer, &QTimer::timeout, this,
                &IcomCivBackend::flushScopeEdgeWrite);
    }
    if (m_scopeEdgeWriteTimer->isActive()) {
        return;   // the pending flush carries this target
    }
    const qint64 wait = m_scopeLastEdgeWriteMs
        ? std::max<qint64>(0, kScopeEdgeWriteIntervalMs - (nowMs() - *m_scopeLastEdgeWriteMs))
        : 0;
    m_scopeEdgeWriteTimer->start(static_cast<int>(wait));
}

void IcomCivBackend::flushScopeEdgeWrite()
{
    if (!m_scopeEdgeTarget || !m_session || !m_connected || scopeEdgeSlot() < 1) {
        return;
    }
    const ScopeEdgeWindow t = *m_scopeEdgeTarget;
    const bool alreadyShown = static_cast<std::int64_t>(t.lowerHz) == m_scopeLowerHz
        && static_cast<std::int64_t>(t.upperHz) == m_scopeUpperHz;
    const bool alreadyWritten = m_scopeEdgeWritten
        && m_scopeEdgeWrittenRange == m_scopeEdgeTargetRange
        && m_scopeEdgeWritten->lowerHz == t.lowerHz && m_scopeEdgeWritten->upperHz == t.upperHz;
    // A write still awaiting its sweep makes the shown geometry stale: a
    // gesture back to what is on screen must still go out, or the scope
    // settles on the earlier gesture once that write's sweep lands.
    const bool writeUnconfirmed = m_scopeEdgeWritten
        && (static_cast<std::int64_t>(m_scopeEdgeWritten->lowerHz) != m_scopeLowerHz
            || static_cast<std::int64_t>(m_scopeEdgeWritten->upperHz) != m_scopeUpperHz);
    if ((alreadyShown && !writeUnconfirmed) || alreadyWritten) {
        return;
    }
    writeScopeEdgeWindow(m_scopeEdgeTargetRange, t);
    // Our slot, never the one the radio happens to show: a gesture here asks
    // to move THIS view, so the slot is re-selected rather than theirs rewritten.
    if (m_scopeEdgeNumber != scopeEdgeSlot()) {
        selectScopeEdgeSlot(IcomCivScheduler::Priority::Operator);
    }
}

void IcomCivBackend::writeScopeEdgeWindow(int rangeNumber, const ScopeEdgeWindow& w)
{
    qCInfo(lcIcomPan) << "scope edge write: range" << rangeNumber << "slot" << scopeEdgeSlot()
                      << w.lowerHz << "-" << w.upperHz << "Hz";
    const qint64 now = nowMs();
    // Bound the wait while queued; pumpCiv replaces it with the wire-time hold
    // the moment the frame goes out, so this must be set before pumping.
    m_scopeEdgeHoldUntilMs = std::max(m_scopeEdgeHoldUntilMs, now + kScopeEdgeQueuedHoldMs);
    queueWrite(cmdScopeFixedEdge(m_session->civAddress(), rangeNumber, scopeEdgeSlot(),
                                 w.lowerHz, w.upperHz),
               "scope.edgewin", IcomCivScheduler::Priority::Operator, true);
    pumpCiv(now);
    m_scopeEdgeWritten = w;
    m_scopeEdgeWrittenRange = rangeNumber;
    m_scopeLastEdgeWriteMs = now;
}

// Each source has its own mode and edges. Discard work for the old view
// before accepting the new receiver's sweeps.
void IcomCivBackend::onScopeSelectorChanged(std::uint8_t selector)
{
    qCInfo(lcIcomPan) << "radio now streams scope" << (selector == 0 ? "MAIN" : "SUB");
    m_civScheduler.cancelQueued("scope.edgewin");
    m_civScheduler.cancelQueued("scope.edge");
    resetScopeEdgeState();
    m_scopeSelector = selector;
    if (!hasSelectedBandDualwatch() && selector == 1) {
        emit configurationWarning(tr("Showing the SUB scope. Select MAIN on the radio's spectrum scope to view MAIN."));
    }
    m_scopeReportedMode.reset();
    m_scopeModeRequestedAtMs = 0;
    // The other scope's slot is unknown until its 27 16 reply: not ours.
    m_scopeEdgeNumber = 0;
    publishZoomPlacement();
    if (!m_session || !scopeModesOffered()) {
        return;
    }
    // SUB can be on a different band from the operating VFO. Preserve the
    // mode and edge slot that the operator selected for its display.
    m_scopeInitPending = !hasSelectedBandDualwatch() && selector == 0;
    queueScopeStartupReads();
}

// ---------------------------------------------------------------------------
// CI-V decode
// ---------------------------------------------------------------------------

void IcomCivBackend::warnScopeRejection(const ScopeDecoder& decoder)
{
    const auto& rejection = decoder.rejection();
    if (!rejection) { return; }
    constexpr qint64 kWarningIntervalMs = 5000;
    const qint64 now = nowMs();
    if (m_lastScopeRejectionWarningAt
        && now - *m_lastScopeRejectionWarningAt < kWarningIntervalMs) { return; }
    m_lastScopeRejectionWarningAt = now;
    if (rejection->kind == ScopeDecoder::Rejection::Kind::Size) {
        qCWarning(lcIcomPan) << "scope sweep rejected: expected" << rejection->expected
                           << "waveform bytes, received" << rejection->received;
    } else {
        qCWarning(lcIcomPan) << "scope sweep rejected: mode" << rejection->received
                           << "exceeds supported maximum" << rejection->expected;
    }
}

bool IcomCivBackend::confirmsCivOpen(const CivFrame& frame) noexcept
{
    if (frame.from == kControllerAddress || frame.isOk() || frame.isNg()) {
        return false;
    }
    if (frame.cmd == cmd::kScope && frame.hasSub && frame.sub == scope::kWaveData) {
        return false;
    }
    return frame.cmd == cmd::kReadId
        || frame.cmd == cmd::kReadFreq
        || frame.cmd == cmd::kReadMode
        || frame.cmd == 0x25
        || frame.cmd == cmd::kVfoMode;
}

bool IcomCivBackend::isTxPermittedRead(const CivFrame& parsed) noexcept
{
    if (parsed.cmd == cmd::kReadId) {
        return true;
    }
    if (!parsed.hasSub) {
        return false;
    }
    if (parsed.cmd == cmd::kControl) {
        return parsed.sub == control::kPtt
            || parsed.sub == control::kTuner
            || parsed.sub == control::kReadTxFreq;
    }
    if (parsed.cmd == cmd::kMeter) {
        return parsed.sub == meter::kPower
            || parsed.sub == meter::kSwr
            || parsed.sub == meter::kAlc
            || parsed.sub == meter::kComp
            || parsed.sub == meter::kVd
            || parsed.sub == meter::kId;
    }
    return false;
}

bool IcomCivBackend::shouldMuteTxSpeaker(qint64 now) const noexcept
{
    if (m_keyed || m_tuning) {
        return true;
    }
    if (m_monitorConfirmedOff) {
        return false;
    }
    return m_txSpeakerMuteUntilMs > 0 && now < m_txSpeakerMuteUntilMs;
}

bool IcomCivBackend::shouldUseCompositeSquelch() const noexcept
{
    if (!m_model || !profileFor(*m_model).hasCompositeSquelch) {
        return false;
    }
    if (m_mode == CivMode::Dv) {
        return true;
    }
    if (m_mode != CivMode::Fm) {
        return false;
    }
    if (m_repeaterTsqlOn.value_or(false)) {
        return true;
    }
    if (m_repeaterAccess) {
        const std::uint8_t access = *m_repeaterAccess;
        return access == 0x02 || access == 0x03 || access == 0x07
            || access == 0x08 || access == 0x09;
    }
    return false;
}

int IcomCivBackend::pttPollIntervalMs(qint64 now) const noexcept
{
    if (m_pendingPttIntent) {
        if (*m_pendingPttIntent) {
            return now < m_pendingPttUntilMs ? kPttFastKeyOnPollMs : kPttTxPollMs;
        }
        return now < m_pendingPttUntilMs ? kPttFastKeyOffPollMs : kPttIdlePollMs;
    }
    return (m_keyed || m_tuning) ? kPttTxPollMs : kPttIdlePollMs;
}

void IcomCivBackend::clearConfirmedEnableGuard(const std::string& key)
{
    if (key == "civ.22.64" || key == "receiver.0.41.22.64") {
        m_nrEnableSent = -1;
        m_receivers[0].nrEnableConfirmed = -1;
    } else if (key == "receiver.1.41.22.64") {
        m_receivers[1].nrEnableConfirmed = -1;
    } else if (key == "civ.22.34" || key == "receiver.0.41.22.34") {
        m_nbEnableSent = -1;
        m_receivers[0].nbEnableConfirmed = -1;
    } else if (key == "receiver.1.41.22.34") {
        m_receivers[1].nbEnableConfirmed = -1;
    } else if (key == "civ.22.65" || key == "receiver.0.41.22.65") {
        m_anfEnableSent = -1;
        m_receivers[0].anfEnableConfirmed = -1;
    } else if (key == "receiver.1.41.22.65") {
        m_receivers[1].anfEnableConfirmed = -1;
    } else if (key == "civ.22.72" || key == "receiver.0.41.22.72") {
        m_mnEnableSent = -1;
        m_receivers[0].mnEnableConfirmed = -1;
    } else if (key == "receiver.1.41.22.72") {
        m_receivers[1].mnEnableConfirmed = -1;
    } else if (key == "civ.22.70") {
        m_voxEnableSent = -1;
    } else if (key == "civ.22.69") {
        m_monitorSent = -1;
    } else if (key == "mode") {
        m_pendingMode.reset();
    }
}

void IcomCivBackend::publishBasicFmToneMode()
{
    SliceDelta d;
    if (m_repeaterTsqlOn.value_or(false)) {
        d.fmToneMode = m_basicTsqlRequestedMode == QLatin1String("ctcss_rx")
            ? QStringLiteral("ctcss_rx") : QStringLiteral("ctcss_txrx");
    } else if (m_repeaterToneOn.value_or(false)) {
        d.fmToneMode = QStringLiteral("ctcss_tx");
    } else {
        d.fmToneMode = QStringLiteral("off");
    }
    emit sliceChanged(sliceId(), d);
}

void IcomCivBackend::refreshAntennaReplayPermits(qint64 now)
{
    if (m_antennaReplayPermits.empty()) {
        return;
    }
    const bool rxAllowed = m_connected && !m_dualRestoring && antennaWritesAllowed(now);
    for (auto it = m_antennaReplayPermits.begin(); it != m_antennaReplayPermits.end();) {
        const auto* write = rxAllowed ? m_civScheduler.replayableWrite(it->sequence, now) : nullptr;
        const bool stillValid = write != nullptr
            && antennaReceiverAllowed(it->requiredTxReceiver);
        if (!stillValid) {
            if (it->allowed) {
                it->allowed->store(false, std::memory_order_release);
            }
            it = m_antennaReplayPermits.erase(it);
        } else {
            ++it;
        }
    }
}

void IcomCivBackend::onCivFrame(const CivFrame& incoming,
                                std::uint64_t sessionGeneration)
{
    if (!m_connected || sessionGeneration != m_sessionGeneration) {
        return;
    }
    if (m_standbyPhase != StandbyPhase::Idle) {
        handleStandbyCivFrame(incoming);
        return;
    }
    CivFrame frame = incoming;
    if (m_session && !m_session->isCivConfirmed() && confirmsCivOpen(frame)) {
        m_session->confirmCivReady();
    }
    if ((hasDualReceivers() || hasSelectedBandDualwatch()) && m_civReported != 0 && frame.from != m_civReported
        && frame.cmd != cmd::kReadId) {
        return;
    }
    if (hasSelectedBandDualwatch()
        && ((frame.to != kControllerAddress && frame.to != kBroadcastAddress) || !validSelectedBandReply(frame))) {
        return;
    }
    if (hasDualReceivers() && handleDualReceiverFrame(frame)) {
        return;
    }
    // Reject invalid/foreign ID replies before they can retire a scheduler
    // transaction. Model ID and source need not match on a customized bus.
    if (frame.cmd == cmd::kReadId) {
        if (!parseModelIdReply(frame)) {
            return;
        }
        if (m_civAddressPinned && m_session && frame.from != m_session->civAddress()) {
            if (m_civReported == 0 && !m_civUnexpectedResponderWarned) {
                m_civUnexpectedResponderWarned = true;
                emit configurationWarning(QStringLiteral(
                    "A CI-V device answered at %1, but the selected address %2 has not "
                    "identified. Check the selected CI-V address; it has not been changed.")
                    .arg(QString::number(frame.from, 16).toUpper(),
                         QString::number(m_session->civAddress(), 16).toUpper()));
            }
            return;
        }
    }
    // Validate before retiring a read or marking the scrub mirror as known.
    if (frame.cmd == cmd::kRxAntenna) {
        const auto antenna = profileFor(*m_model).rxAntenna;
        if (!antenna || !antenna->readbackAvailable || !frame.hasSub
            || frame.sub != 0 || frame.data.size() != 1 || frame.data[0] > 1) {
            return;
        }
    }
    const bool recoveryFrequencyCandidate = m_civRecoveryStartedAtMs > 0
        && frame.cmd == cmd::kReadFreq
        && m_session && frame.from == m_session->civAddress();
    if (hasDualReceivers() && (frame.cmd == cmd::kSetFreqTrx || frame.cmd == cmd::kSetModeTrx
        || frame.cmd == cmd::kReadFreq || frame.cmd == cmd::kReadMode)) {
        const qint64 now = nowMs();
        if (frame.to == kBroadcastAddress
            && (frame.cmd == cmd::kSetFreqTrx || frame.cmd == cmd::kSetModeTrx)) {
            m_lastTransceiveAtMs = now;
        }
        if (m_session && (m_lastDualTransceivePollMs == 0
                          || now - m_lastDualTransceivePollMs >= kDualTransceiveMinIntervalMs)) {
            m_lastDualTransceivePollMs = now;
            const std::uint8_t address = m_session->civAddress();
            for (std::uint8_t receiver : {0, 1}) {
                const auto fRead = buildFrameSub(address, 0x25, receiver);
                const auto mRead = buildFrameSub(address, 0x26, receiver);
                queueRead(fRead, semanticKey(fRead), IcomCivScheduler::Priority::Control);
                queueRead(mRead, semanticKey(mRead), IcomCivScheduler::Priority::Control);
            }
            pumpCiv(now);
        }
        return;
    }
    // Scope first: it is by far the highest-rate frame, and the decoder already
    // rejects anything that is not waveform data.
    const auto sweep = m_scope.feed(frame);
    warnScopeRejection(m_scope);
    if (sweep) {
        ScopeGeometry geom;
        geom.points = m_model->scopePoints ? m_model->scopePoints : kScopePointsIc705;
        geom.maxAmplitude = m_model->scopeMaxAmplitude ? m_model->scopeMaxAmplitude
                                                       : kScopeMaxAmplitude;
        // THE RADIO'S OWN GEOMETRY, kept so the pan intents below have something
        // true to reason against. Both of them need it: a zoom step has to know
        // which of the eight spans it is leaving, and a centre request has to
        // know what to snap the view back to.
        if (profileFor(*m_model).scope.mainSubSelector && sweep->selector != m_scopeSelector) {
            if (m_scopeSelectorSeenAtMs
                && nowMs() - *m_scopeSelectorSeenAtMs < kScopeSelectorSwitchMs) {
                return;   // Dual scope: the other scope's sweep; the pan follows one.
            }
            onScopeSelectorChanged(sweep->selector);
        }
        m_scopeSelectorSeenAtMs = nowMs();
        // The radio answers each 27 1E with one sweep of all-zero bins at the
        // new edges (IC-7300MK2, 20-50 ms later). Drawn, it dips the noise
        // floor on every drag step.
        if (m_scopeBlankSweepUntilMs > 0 && nowMs() < m_scopeBlankSweepUntilMs
            && !sweep->outOfRange && !sweep->raw.empty()
            && std::ranges::all_of(sweep->raw, [](std::uint8_t v) { return v == 0; })) {
            m_scopeBlankSweepUntilMs = 0;
            qCDebug(lcIcomPan) << "dropped the blank sweep after an edge write";
            return;
        }
        noteSweepScopeMode(sweep->mode);
        if (sweep->bandwidthHz() > 0
            && (sweep->startHz != m_scopeLowerHz || sweep->endHz != m_scopeUpperHz)) {
            qCDebug(lcIcomPan) << "sweep window" << sweep->startHz << "-" << sweep->endHz
                               << "mode" << static_cast<int>(sweep->mode) << "last edge write"
                               << (m_scopeLastEdgeWriteMs ? nowMs() - *m_scopeLastEdgeWriteMs : -1)
                               << "ms ago";
        }
        if (sweep->bandwidthHz() > 0) {
            m_scopeCentreHz = sweep->centreHz();
            m_scopeSpanHz   = sweep->bandwidthHz() / 2;
            m_scopeLowerHz  = sweep->startHz;
            m_scopeUpperHz  = sweep->endHz;
        }
        std::vector<float> dbm = toDbm(*sweep, geom, m_scopeCal);

        // A window change in flight: the view already shows the requested
        // window, so until a sweep arrives with those edges, draw this one's
        // spectrum where it was measured (see remapToWindow) instead of
        // snapping the view back to the old edges.
        if (m_scopeEdgeTarget && m_scopeEdgeHoldUntilMs > 0) {
            const ScopeEdgeWindow t = *m_scopeEdgeTarget;
            const bool arrived =
                std::llabs(sweep->startHz - static_cast<std::int64_t>(t.lowerHz)) <= kScopeEdgeMatchHz
                && std::llabs(sweep->endHz - static_cast<std::int64_t>(t.upperHz)) <= kScopeEdgeMatchHz;
            const bool holding = scopeWindowIsEdgeDriven() && nowMs() < m_scopeEdgeHoldUntilMs;
            if (!arrived && holding) {
                // A sweep with no window (out-of-range flag) says nothing about the write.
                if (sweep->bandwidthHz() > 0) {
                    const float fill =
                        static_cast<float>(m_scopeCal.floorDbm - m_scopeCal.referenceDb);
                    emit spectrumFrameReady(0, floatBytes(remapToWindow(
                        dbm, sweep->startHz, sweep->endHz, static_cast<std::int64_t>(t.lowerHz),
                        static_cast<std::int64_t>(t.upperHz), fill)));
                }
                return;
            }
            if (!arrived && m_session) {
                // Not shown in time: the operator changed slot on the radio,
                // or the radio paged away. Believe the sweep and re-read the slot.
                qCInfo(lcIcomPan) << "scope edge write not reflected after hold; radio shows"
                                  << sweep->startHz << "-" << sweep->endHz;
                queueRead(cmdReadScopeEdgeNumber(m_session->civAddress(), m_scopeSelector),
                          "scope.edge.read", IcomCivScheduler::Priority::Maintenance);
            }
            m_scopeEdgeTarget.reset();
            m_scopeEdgeWritten.reset();
            m_scopeEdgeTargetRange = 0;
            m_scopeEdgeWrittenRange = 0;
            m_scopeEdgeHoldUntilMs = 0;
        }

        // After startup, a mode switch, or a range change the radio shows our
        // slot's stored window for this range, which may not hold the VFO.
        // Same range only: right after a band change a sweep or two of the old
        // band's window still arrive.
        const auto sweepRange = sweep->centreHz() > 0
            ? scopeEdgeRangeAt(static_cast<std::uint64_t>(sweep->centreHz()))
            : std::nullopt;
        const auto vfoRange = scopeEdgeRangeAt(m_frequencyHz);
        if ((!hasSelectedBandDualwatch() || m_confirmedScopeSource == 0)
            && m_scopeEnsureVfoVisible && scopeWindowIsEdgeDriven()
            && sweep->bandwidthHz() > 0 && sweep->startHz >= 0 && sweepRange && vfoRange
            && sweepRange->number == vfoRange->number) {
            m_scopeEnsureVfoVisible = false;
            const ScopeEdgeWindow shown{static_cast<std::uint64_t>(sweep->startHz),
                                        static_cast<std::uint64_t>(sweep->endHz)};
            const double width = static_cast<double>(sweep->bandwidthHz());
            const double zone = width * kScopeFollowZoneFraction;
            const double vfo = static_cast<double>(m_frequencyHz);
            if (vfo < static_cast<double>(shown.lowerHz) + zone
                || vfo > static_cast<double>(shown.upperHz) - zone) {
                requestScopeEdgeWindow(vfo, width, "vfo outside the slot's stored window",
                                       vfoRange);
            }
        }

        emit panCenterBandwidthChanged(panId(),
                                       static_cast<double>(sweep->centreHz()) / 1e6,
                                       static_cast<double>(sweep->bandwidthHz()) / 1e6);
        emit spectrumFrameReady(0, floatBytes(dbm));
        return;
    }

    const qint64 frameAtMs = nowMs();
    ++m_framesObserved;
    m_lastInboundCivAtMs = frameAtMs;

    // PAST THE SCOPE RETURN, so sweeps never enter the ring. Re-serialised
    // rather than captured raw because the parsed frame is what we have here,
    // and for diagnosis the envelope is noise — the command bytes are the
    // evidence. Terminator included so an FB/FA reply is unmistakable.
    {
        std::vector<std::uint8_t> flat;
        flat.reserve(frame.data.size() + 4);
        flat.push_back(frame.cmd);
        if (frame.hasSub)
            flat.push_back(frame.sub);
        flat.insert(flat.end(), frame.data.begin(), frame.data.end());
        const bool routine = frame.cmd == cmd::kMeter
            || (frame.cmd == cmd::kControl && frame.hasSub && frame.sub == control::kPtt);
        traceCiv(/*outbound=*/false, flat, routine);
    }

    // A bus echo is not a reply. IcomSession normally removes it, but keep the
    // scheduler from retiring an identity transaction if an echo reaches this
    // seam: the echoed 19 00 has the same command shape as the real answer.
    if (frame.cmd == cmd::kReadId && frame.from == kControllerAddress)
        return;

    const IcomCivScheduler::Observation observation =
        m_civScheduler.observe(frame, frameAtMs);
    if (recoveryFrequencyCandidate
        && observation != IcomCivScheduler::Observation::Stale) {
        // CI-V has no transaction identifier. The strongest correlation the
        // protocol permits is therefore all three: selected-radio source,
        // frequency-reply shape, and a reply that has not been superseded by
        // newer intent. A reply slower than the scheduler's 350 ms wait is
        // Unmatched but still authoritative; Stale is the sole outcome that
        // proves a newer semantic generation replaced it. An unsolicited
        // frequency frame from this same radio also proves the CI-V command
        // plane is alive, while another bus device cannot verify the session.
        qCInfo(lcIcomLink)
            << "CI-V command plane verified after targeted data restart";
        m_civRecoveryStartedAtMs = 0;
        m_lastCivRecoveryAttemptAtMs = 0;
        m_civRecoveryAttempts = 0;
        m_civStallReported = false;
    }
    // Retire queued work for the old scope before dispatching the next frame.
    const bool scopeSourceReply = hasSelectedBandDualwatch()
        && frame.cmd == cmd::kScope && frame.sub == scope::kMainSub;
    // FA (NG) to a cmd 05 frequency write means the tune did not take (e.g.
    // IC-9700 refuses a band the other receiver holds, #4840). Decided BEFORE
    // the pump: a window placed for that tune (an AllowRecenter tune outside
    // the span queues its 27 1E behind the 05) would otherwise be the next
    // frame out, and would put the refused destination's window on the radio.
    // Every clause is needed: Accepted means THIS frame retired the in-flight
    // transaction (an Unmatched NG leaves a stale lastCompletedKey), and the
    // cmd must be 05 because 03 reads share the "frequency" semantic key.
    const bool refusedTune = frame.isNg()
        && observation == IcomCivScheduler::Observation::Accepted
        && m_civScheduler.stats().lastCompletedKey == "frequency"
        && (m_civScheduler.stats().lastCompletedCmd == cmd::kSetFreq
            || (hasSelectedBandDualwatch() && m_civScheduler.stats().lastCompletedCmd == 0x25))
        && m_frequencyHz != 0;
    const bool refusedScopeSource = hasSelectedBandDualwatch() && frame.isNg()
        && observation == IcomCivScheduler::Observation::Accepted
        && m_civScheduler.stats().lastCompletedKey == "scope.source";
    if (refusedTune) {
        if (const std::size_t dropped = m_civScheduler.cancelQueued("scope.edgewin");
            dropped > 0) {
            qCInfo(lcIcomPan) << "dropped" << dropped
                              << "scope window write(s) queued for the refused tune";
        }
        // So is the slot select that rode with it (radio on an operator slot),
        // and the slot it optimistically recorded is re-read from the radio.
        if (m_civScheduler.cancelQueued("scope.edge") > 0 && m_session) {
            m_scopeEdgeNumber = 0;
            queueRead(cmdReadScopeEdgeNumber(m_session->civAddress(), m_scopeSelector),
                      "scope.edge.read", IcomCivScheduler::Priority::Maintenance);
        }
        // A window placed for the refused tune must not stay on screen either.
        resetScopeEdgeState();
    }
    const bool isPttState = frame.cmd == cmd::kControl && frame.hasSub
        && frame.sub == control::kPtt && !frame.data.empty();
    // Adopt identity, scope-source, and PTT state changes before dispatching
    // the next queued frame on return.
    const auto pumpOnExit = qScopeGuard([this, frameAtMs] {
        pumpCiv(frameAtMs);
    });
    if (observation == IcomCivScheduler::Observation::Stale && !isPttState) {
        qCDebug(lcIcomScheduler)
            << "suppressed stale CI-V completion" << frame.cmd << frame.sub;
        return;
    }

    // The refused tune (decided above, before the pump): restore the
    // radio-authoritative m_frequencyHz. Only frequency writes are handled.
    if (refusedTune) {
        // Re-assert the radio's real VFO one event-loop turn later, exactly as
        // the out-of-band gate in setSliceFrequency() and the refused mode in
        // setSliceMode() already do: SliceModel has accepted and announced the
        // operator's request by now, so a direct emit would be overwritten by
        // that announcement and the indicator would keep lying.
        const double actualMhz = static_cast<double>(m_frequencyHz) / 1.0e6;
        qCWarning(lcIcomLink)
            << "radio refused the frequency write (CI-V FA); restoring"
            << actualMhz << "MHz";
        scheduleFrequencyRestore();
        // The dual-receiver explanation is TRUE ONLY WHERE THERE ARE TWO.
        // This block fires on every Icom model, so an IC-705 refusing a write
        // for some other reason was being handed a reason that cannot apply to
        // it. State the refusal generically and append the cause only where the
        // profile actually has a second receiver to collide with.
        QString why = tr("The radio refused the tune. It is still on %1 MHz.")
                          .arg(actualMhz, 0, 'f', 6);
        if (m_model && m_model->receivers > 1 && !hasSelectedBandDualwatch()) {
            why += QLatin1Char(' ');
            why += tr("On this model a receiver cannot move to a band the "
                      "other receiver already holds.");
        }
        emit configurationWarning(why);
    }

    if (frame.isNg() && observation == IcomCivScheduler::Observation::Accepted) {
        clearConfirmedEnableGuard(m_civScheduler.stats().lastCompletedKey);
    }
    if (refusedScopeSource) {
        emit configurationWarning(tr("The radio refused the IC-7110 scope-source request."));
    } else if (frame.isNg() && observation == IcomCivScheduler::Observation::Accepted
        && m_civScheduler.stats().lastCompletedCmd == cmd::kScope) {
        handleScopeRefusal(m_civScheduler.stats().lastCompletedKey);
    }

    noteControlSeen(frame.cmd, frame.sub, frame.hasSub);
    if (hasSelectedBandDualwatch()) {
        if (frame.cmd == cmd::kVfoControl && frame.sub == 0xd2) {
            m_selectedBand = frame.data.front();
            return;
        }
        if (frame.cmd == cmd::kFunction && frame.sub == 0x59) {
            m_dualWatch = frame.data.front() != 0;
            return;
        }
        if (frame.cmd == cmd::kScope && frame.sub == scope::kOnOff) {
            m_scopeEnabled = frame.data[0] != 0;
            return;
        }
        if (frame.cmd == cmd::kScope && frame.sub == scope::kDataOutput) {
            m_scopeOutputEnabled = frame.data[0] != 0;
            return;
        }
        if (frame.cmd == cmd::kScope && frame.sub == scope::kReference) {
            // REF is common to both sources, encoded in signed hundredths of a dB.
            if (frame.data.size() == 4 && frame.data[1] <= 0x20 && (frame.data[1] & 15) <= 9
                && (frame.data[2] == 0 || frame.data[2] == 0x50) && frame.data[3] <= 1) {
                const double magnitude = decodeBcdByte(frame.data[1]) + decodeBcdByte(frame.data[2]) / 100.0;
                if (magnitude <= 20.0) {
                    m_scopeCal.referenceDb = frame.data[3] == 0 ? magnitude : -magnitude;
                    publishScopeDbmRange();
                }
            }
            return;
        }
        if (scopeSourceReply) {
            const std::uint8_t source = frame.data.front();
            if (source != m_confirmedScopeSource) {
                const bool leavingPreview = m_confirmedScopeSource == 1;
                if (m_confirmedScopeSource) {
                    // Retire gestures, reads and generic ACK/NG from the old
                    // view before its successor can dispatch another write.
                    m_civScheduler.invalidateMatching([](const IcomCivScheduler::Request& request) {
                        const auto previous = parseFrame(request.frame);
                        return previous && (previous->cmd == 0x25 || previous->cmd == cmd::kVfoMode
                            || (previous->cmd == cmd::kScope && previous->hasSub && previous->sub >= scope::kMode));
                    });
                    m_scopeRecentTunes.clear();
                    m_scopeBlankSweepUntilMs = 0;
                    m_mainModeConfirmed = false;
                    m_pendingMainVfoEdit.reset();
                    const std::uint8_t addr = m_session->civAddress();
                    queueRead(buildFrameSub(addr, 0x25, vfoMode::kSelected), "frequency",
                              IcomCivScheduler::Priority::Control);
                    queueRead(cmdReadVfoMode(addr), "mode", IcomCivScheduler::Priority::Control);
                }
                m_confirmedScopeSource = source;
                m_scopeSelectorSeenAtMs.reset();
                m_scope.reset();
                m_scopeLowerHz = m_scopeUpperHz = m_scopeCentreHz = m_scopeSpanHz = 0;
                m_scopeEnsureVfoVisible = false;
                onScopeSelectorChanged(source);
                SliceDelta main;
                main.inCapture = source == 0;
                main.txSlice = false;
                emit sliceChanged(sliceId(), main);
                if (source == 1) {
                    emit configurationWarning(tr("SUB scope preview. Select the MAIN scope to tune the MAIN receiver."));
                } else if (leavingPreview) {
                    emit configurationWarning(tr("MAIN scope selected. MAIN tuning is available."));
                }
                const auto ref = buildFrameSub(m_session->civAddress(), cmd::kScope, scope::kReference,
                                               std::array<std::uint8_t, 1>{source});
                queueRead(ref, semanticKey(ref), IcomCivScheduler::Priority::Control);
            }
            pumpCiv(frameAtMs);
            return;
        }
    }

    // Scheduler matching uses the receiver-tagged frame. Decode MAIN's
    // whitelisted 29 replies through the established register handlers.
    if (hasDualReceivers() && frame.cmd == 0x29 && frame.hasSub && frame.sub == 0) {
        const auto decoded = parseFrame(buildFrame(frame.from, frame.data.front(),
            std::span<const std::uint8_t>(frame.data).subspan(1)));
        if (!decoded) { return; }
        frame = *decoded;
        noteControlSeen(frame.cmd, frame.sub, frame.hasSub);
    }

    switch (frame.cmd) {
    case cmd::kReadId: {
        if (const auto id = parseModelIdReply(frame);
            id && adoptCivIdentity(frame.from, *id)) {
            const auto widths = availableBandwidthsHz();
            if (!widths.empty() && m_model->hasScope) {
                emit panBandwidthLimitsChanged(panId(), widths.front() / 1e6,
                                               widths.back() / 1e6);
            }
            publishScopeDbmRange();
            publishMeterDefs();
            publishCapabilities();
            publishModeList();
            publishModelControls();
            applyScopeStartup();
            publishIdentity();
        }
        pumpCiv(frameAtMs);
        return;
    }

    case 0x25:
        if (!hasSelectedBandDualwatch()) { return; }
        [[fallthrough]];
    case cmd::kReadFreq:
    case cmd::kSetFreqTrx: {
        // 0x00 is the TRANSCEIVE push the radio sends unprompted when the
        // operator turns the dial; 0x03 is the answer to our poll. Same payload,
        // and both are the truth — which is why they share a case.
        if (frame.cmd == cmd::kSetFreqTrx && frame.to == kBroadcastAddress) {
            m_lastTransceiveAtMs = frameAtMs;
        }
        if (auto hz = decodeFreq(frame.data)) {
            confirmState(QStringLiteral("frequency"), QVariant::fromValue<qulonglong>(*hz));
            const std::uint64_t previousHz = m_frequencyHz;
            const auto oldPreampLabels = preampLabelsFor(*m_model, m_frequencyHz);
            m_frequencyHz = *hz;
            m_frequencyEchoAtMs = nowMs();
            onScopeVfoMoved(previousHz, *hz);
            if (!std::ranges::equal(oldPreampLabels, preampLabelsFor(*m_model, m_frequencyHz))) {
                publishPreampControls();
                // A range change changes the choices, never the radio setting.
                // Read back the current stage after publishing its new ladder.
                if (m_session) {
                    const auto read = cmdReadFunction(m_session->civAddress(), func::kPreamp);
                    queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Operator);
                    pumpCiv(frameAtMs);
                }
            }
            const auto currentAttenSteps = attenStepsFor(*m_model, *hz);
            if (attenStepsFor(*m_model, previousHz).size() != currentAttenSteps.size()) {
                publishAttenuatorControls();
                if (m_session) {
                    const auto read = cmdReadAttenuator(m_session->civAddress());
                    // The disabled control can reconcile behind live meters.
                    const auto priority = currentAttenSteps.size() > 1
                        ? IcomCivScheduler::Priority::Operator : IcomCivScheduler::Priority::Control;
                    queueRead(read, semanticKey(read), priority);
                    pumpCiv(frameAtMs);
                }
            }
            SliceDelta s;
            s.frequency = static_cast<double>(*hz) / 1e6;
            emit sliceChanged(sliceId(), s);
            if (frame.cmd == 0x25 && !m_ic7110RegionMismatchWarned
                && !supportsFrequency(*m_model, *hz)) {
                m_ic7110RegionMismatchWarned = true;
                emit configurationWarning(tr("The radio reports %1 MHz outside this region's tuning limits. "
                                             "Check IC-7110 region in Connect by IP.")
                                              .arg(*s.frequency, 0, 'f', 6));
            }
            // TxApplet's ATU toggle is deliberately frequency-aware: a second
            // click bypasses only the match made at the current TX frequency.
            // Icom has one VFO here, so publish that same authoritative dial
            // frequency on the transmit model instead of leaving it at 0 MHz.
            if (!hasSelectedBandDualwatch()) {
                TransmitDelta t;
                t.transmitFreq = s.frequency;
                emit transmitChanged(t);
            }
        }
        return;
    }

    case cmd::kReadMode:
    case cmd::kSetModeTrx: {
        if (frame.data.empty())
            return;
        if (frame.cmd == cmd::kSetModeTrx && frame.to == kBroadcastAddress) {
            m_lastTransceiveAtMs = frameAtMs;
        }
        m_mode = static_cast<CivMode>(frame.data[0]);
        m_pendingMode.reset();
        // THE SECOND BYTE IS THE FILTER SLOT (1..3), and it was being discarded.
        // It is the only way to know which of the three IF filters is in use —
        // the radio cannot report a passband in Hz — so without it the window
        // was drawn from a per-mode default and never followed the operator
        // changing the filter on the radio's own front panel.
        if (frame.data.size() >= 2 && frame.data[1] >= 1 && frame.data[1] <= 3)
            m_filter = frame.data[1];
        // An unsolicited 01 (front-panel MODE knob) cannot carry the DATA flag:
        // USB->USB-D sends the same 01 01 xx. On VfoMode radios, read 0x26 once
        // per such push (not for our own 04 poll), and never publish 04/01
        // directly — 26 is the single authoritative mode publication there.
        const bool dataCapableMode = m_mode == CivMode::Lsb || m_mode == CivMode::Usb
            || m_mode == CivMode::Am || m_mode == CivMode::Fm;
        if (frame.cmd == cmd::kSetModeTrx && m_session
            && profileFor(*m_model).supports(IcomFeature::VfoMode)) {
            const auto read = cmdReadVfoMode(m_session->civAddress());
            queueRead(read, semanticKey(read),
                      dataCapableMode ? IcomCivScheduler::Priority::Operator
                                      : IcomCivScheduler::Priority::Maintenance);
            pumpCiv(nowMs());
        } else if (!profileFor(*m_model).supports(IcomFeature::VfoMode)) {
            // This model has no verified DATA readback. An ordinary mode frame
            // can only justify an ordinary mode claim.
            m_dataMode = false;
            updateSessionTxLowLatencyMode();
            // ...and that claim is still a confirmation. Without this, the only
            // confirmState("mode") call sat in the 0x26 decode, so a model
            // without IcomFeature::VfoMode could never reach `confirmed` on the
            // mode field and trackedStateReady was unreachable for its whole
            // session. 04 is what this model is polled with (onLinkTick's
            // phase % 2 group picks it), so it is the right publication to
            // record — with dataMode false, exactly as published above.
            confirmState(QStringLiteral("mode"), QStringLiteral("%1/%2/%3")
                .arg(static_cast<int>(m_mode)).arg(0).arg(m_filter));
            publishModeState();
        }
        return;
    }

    case cmd::kDuplex: {
        const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
        if (!fm || !fm->hasDuplex) {
            return;
        }
        const auto direction = decodeRepeaterOffsetDirection(frame.data);
        if (!direction) {
            return;
        }
        m_repeaterOffsetDirection = *direction;
        SliceDelta d;
        d.repeaterOffsetDir = *direction == RepeaterOffsetDirection::Down
            ? QStringLiteral("down")
            : *direction == RepeaterOffsetDirection::Up
            ? QStringLiteral("up") : QStringLiteral("simplex");
        if (m_repeaterOffsetHz) {
            const double offsetMhz = static_cast<double>(*m_repeaterOffsetHz) / 1.0e6;
            d.txOffsetFreq = *direction == RepeaterOffsetDirection::Down
                ? -offsetMhz
                : *direction == RepeaterOffsetDirection::Up ? offsetMhz : 0.0;
        }
        emit sliceChanged(sliceId(), d);
        return;
    }

    case cmd::kReadRepeaterOffset:
    case cmd::kSetRepeaterOffset: {
        const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
        if (!fm || !fm->hasDuplex) {
            return;
        }
        const auto offsetHz = decodeRepeaterOffsetHz(frame.data);
        if (!offsetHz) {
            return;
        }
        m_repeaterOffsetHz = *offsetHz;
        const double offsetMhz = static_cast<double>(*offsetHz) / 1.0e6;
        SliceDelta d;
        d.fmRepeaterOffsetFreq = offsetMhz;
        if (m_repeaterOffsetDirection) {
            d.txOffsetFreq = *m_repeaterOffsetDirection == RepeaterOffsetDirection::Down
                ? -offsetMhz
                : *m_repeaterOffsetDirection == RepeaterOffsetDirection::Up
                ? offsetMhz : 0.0;
        }
        emit sliceChanged(sliceId(), d);
        return;
    }

    case cmd::kTone: {
        if (!frame.hasSub) {
            return;
        }
        if (frame.sub == repeaterTone::kTxCtcss) {
            const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
            if (!fm || !fm->hasTxCtcss) {
                return;
            }
            const auto toneHz = decodeRepeaterToneHz(frame.data);
            if (!toneHz) {
                return;
            }
            m_repeaterToneHz = *toneHz;
            if (extendedFmReadbackProfileFor(m_model)) {
                publishExtendedRepeaterState();
                return;
            }
            SliceDelta d;
            d.fmToneValue = *toneHz;
            emit sliceChanged(sliceId(), d);
            return;
        }
        const FmRepeaterProfile* extended = extendedFmReadbackProfileFor(m_model);
        const FmRepeaterProfile* ctcssRx = ctcssRxProfileFor(m_model);
        if (!extended && !ctcssRx) {
            return;
        }
        const auto value = decodeRepeaterToneRegister(frame.data);
        if (!value) {
            return;
        }
        if (frame.sub == repeaterTone::kRxCtcss) {
            if (!ctcssRx || value->txReverse || value->rxReverse
                || value->value > 2999) {
                return;
            }
            m_repeaterRxToneHz = static_cast<double>(value->value) / 10.0;
            SliceDelta d;
            d.fmToneRxValue = m_repeaterRxToneHz;
            emit sliceChanged(sliceId(), d);
        } else if (frame.sub == repeaterTone::kDtcs) {
            if (!extended || !extended->hasDtcs || value->value > 999) {
                return;
            }
            m_repeaterDtcsCode = value->value;
            m_repeaterDtcsTxReverse = value->txReverse;
            m_repeaterDtcsRxReverse = value->rxReverse;
            if (ctcssRx) {
                SliceDelta d;
                d.fmDtcsCode = value->value;
                d.fmDtcsTxReverse = value->txReverse;
                d.fmDtcsRxReverse = value->rxReverse;
                emit sliceChanged(sliceId(), d);
            }
        }
        if (extended) {
            publishExtendedRepeaterState();
        }
        return;
    }

    case cmd::kRxAntenna: {
        m_rxAntennaExternal = frame.data[0] == 1;
        SliceDelta delta;
        delta.rxAntenna = m_rxAntennaExternal ? QStringLiteral("RX-ANT")
                                             : QStringLiteral("ANT1");
        emit sliceChanged(sliceId(), delta);
        return;
    }

    // The radio's levels and switches, from connect-time reads and from
    // unsolicited front-panel changes alike. Every decode also updates the
    // "last intent per control" mirror that `controls.scrub` re-asserts, so a
    // scrub writes back the radio's value rather than a construction default.
    case cmd::kLevel: {
        if (!frame.hasSub)
            return;
        const auto raw = decodeLevel(frame.data);
        if (!raw)
            return;
        // Match the radio's own integer display buckets. Nearest rounding made
        // RF power, mic gain, monitor level, and every sibling percentage read
        // one point ahead of the front panel for roughly half their range.
        const int pct = levelRawToPercent(*raw);
        switch (frame.sub) {
        // TWIN PBT — RAW, NOT A PERCENTAGE. Every other 0..255 level on this
        // radio is a magnitude that maps onto 0..100 sensibly; these two are a
        // SIGNED POSITION about 128, and how many Hz a step is worth depends on
        // the width in circuit. Rounding them through levelRawToPercent first
        // would quantise the centre away — 128 becomes 50%, and 50% back is
        // 127 — so the passband would drift one step every time it was
        // round-tripped.
        case level::kPbtInner:
        case level::kPbtOuter: {
            (frame.sub == level::kPbtInner ? m_pbtInner : m_pbtOuter) = *raw;
            publishPassband();
            return;
        }
        case level::kRfPower: {
            confirmState(QStringLiteral("civ.20.10"), pct);
            m_txPowerPercent = pct;
            // During TUNE the register holds the tune drive, not the operator's
            // RF power; publishing it would make a relative step (wheel, CAT)
            // start from the tune level and become the value the unkey restores.
            // CI-V cannot tell that confirming read from a front-panel change, so
            // an RF-power knob turned during TUNE is not seen either.
            if (m_tuning) {
                return;
            }
            TransmitDelta t; t.rfPower = pct;
            emit transmitChanged(t);
            return;
        }
        case level::kMicGain: {
            m_micGainPercent = pct;
            m_micGainReported = true;
            const auto mod = currentModulationProfile();
            if (mod && mod->phoneLevelFollowsNetworkInput) {
                // IC-9700 LAN audio has its own radio-owned level register.
                // Keep this physical-MIC report cached for a later source
                // change, but do not let its periodic poll overwrite the
                // active LAN value in the shared Phone control.
                publishPhoneModulationLevel();
            } else {
                TransmitDelta t;
                t.micLevel = pct;
                emit transmitChanged(t);
            }
            return;
        }
        case level::kCompLevel: {
            // The SAME domain setSpeechProcessor writes from, the profile's
            // 0..maximum: TransmitModel clamps to that maximum, so a percent
            // here would read every non-zero level as the top step.
            const int maximum = m_model
                ? profileFor(*m_model).speechProcessorLevelMaximum : 2;
            m_compLevel = speechProcessorLevelFromRaw(maximum, *raw);
            TransmitDelta t;
            t.speechProcLevel = m_compLevel;
            emit transmitChanged(t);
            return;
        }
        case level::kAf: {
            m_afGainPercent = pct;
            if (hasDualReceivers()) {
                m_receivers[0].afGainPercent = pct;
            }
            SliceDelta d; d.audioGain = pct;
            emit sliceChanged(sliceId(), d);
            return;
        }
        case level::kSquelch: {
            confirmState(QStringLiteral("civ.20.3"), pct);
            m_squelchPercent = pct;
            SliceDelta d;
            // NO SEPARATE ENABLE on this radio — the threshold IS the control,
            // so a non-zero threshold means "on". A zero is "off" unless it is
            // the echo of our own on-at-0 write; a radio-side non-zero value
            // ends that, so its later return to 0 reads as off again. Judged on
            // the raw threshold: raw 1..2 round to 0 % but are not 0.
            if (*raw > 0) {
                m_squelchOnAtZero = false;
            }
            m_squelchOn = *raw > 0 || m_squelchOnAtZero;
            d.squelchOn = m_squelchOn;
            // An Off 0 is not a level. Publishing it would replace the slice's
            // remembered manual threshold with 0, so the next SQL -> Manual
            // would come back on at a threshold that gates nothing.
            if (m_squelchOn) {
                d.squelchLevel = pct;
            }
            emit sliceChanged(sliceId(), d);
            return;
        }
        case level::kNrLevel: {
            const int nrPct = nrRawToPercent(*raw);
            m_nrLevelPercent = nrPct;
            SliceDelta d; d.nrLevel = nrPct;
            emit sliceChanged(sliceId(), d);
            return;
        }
        case level::kNbLevel: {
            m_nbLevelPercent = pct;
            SliceDelta d; d.nbLevel = pct;
            emit sliceChanged(sliceId(), d);
            return;
        }
        case level::kNotchPos: {
            m_notchPosPercent = pct;
            SliceDelta d; d.mnLevel = pct;
            emit sliceChanged(sliceId(), d);
            return;
        }
        case level::kRf: {
            m_rfGainPercent = pct;
            emit panRfGainChanged(panId(), pct);
            return;
        }
        case level::kVoxGain: {
            m_voxLevelPercent = pct;
            TransmitDelta t; t.voxLevel = pct;
            emit transmitChanged(t);
            return;
        }
        case level::kMonitor: {
            m_monitorLevelPercent = pct;
            TransmitDelta t; t.monGainSb = pct;
            emit transmitChanged(t);
            return;
        }
        case level::kCwPitch: {
            TransmitDelta t;
            const int step = profileFor(*m_model).cwPitchStepHz;
            t.cwPitch = 300 + step * std::lround(
                static_cast<double>(*raw) * 600.0 / (255.0 * step));
            emit transmitChanged(t);
            return;
        }
        case level::kKeySpeed: {
            TransmitDelta t;
            t.cwSpeed = cwSpeedRawToWpm(*raw, m_model && profileFor(*m_model).useMk2CwSpeedTable);
            emit transmitChanged(t);
            return;
        }
        default:
            return;
        }
    }

    case cmd::kFunction: {
        if (!frame.hasSub || frame.data.empty())
            return;
        const int v = frame.data[0];
        switch (frame.sub) {
        case repeaterAccess::kFunction: {
            const FmRepeaterProfile* fm = extendedFmReadbackProfileFor(m_model);
            const auto access = decodeRepeaterAccess(frame.data);
            if (!fm || !access) {
                return;
            }
            const QString mode = QString::fromLatin1(repeaterAccessModeName(*access));
            const bool offered = capabilities().fmToneModes.contains(mode);
            if (!offered) {
                return;
            }
            m_repeaterAccess = *access;
            publishExtendedRepeaterState();
            return;
        }
        // WHICH OF THE THREE TRANSMIT PASSBANDS IS IN CIRCUIT. Not a passband
        // itself — it names the SET item that holds one, so the only useful
        // thing to do with it is go and read that item.
        case func::kTxBandwidth: {
            if (v > 2)
                return;   // 00 WIDE, 01 MID, 02 NAR; anything else is not this reply
            if (m_txBandwidthSlot == v)
                return;
            m_txBandwidthSlot = v;
            const int item = activeTxBandwidthItem();
            if (item >= 0 && m_session) {
                const auto read = cmdReadSetting(m_session->civAddress(), item);
                queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Maintenance);
                pumpCiv(nowMs());
            }
            return;
        }
        case func::kNoiseReduce: {
            m_nrEnableSent = v ? 1 : 0;   // adopt, so we do not re-send it
            if (hasDualReceivers()) { m_receivers[0].nrEnableConfirmed = m_nrEnableSent; }
            SliceDelta d; d.nr = (v != 0);
            emit sliceChanged(sliceId(), d);
            return;
        }
        case func::kNoiseBlanker: {
            m_nbEnableSent = v ? 1 : 0;
            if (hasDualReceivers()) { m_receivers[0].nbEnableConfirmed = m_nbEnableSent; }
            SliceDelta d; d.nb = (v != 0);
            emit sliceChanged(sliceId(), d);
            return;
        }
        case func::kAutoNotch: {
            m_anfEnableSent = v ? 1 : 0;
            if (hasDualReceivers()) { m_receivers[0].anfEnableConfirmed = m_anfEnableSent; }
            SliceDelta d; d.anf = (v != 0);
            emit sliceChanged(sliceId(), d);
            return;
        }
        case func::kRepeaterTone: {
            if (extendedFmReadbackProfileFor(m_model)) {
                return;
            }
            const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
            if (!fm || !fm->hasTxCtcss) {
                return;
            }
            m_repeaterToneOn = v != 0;
            publishBasicFmToneMode();
            return;
        }
        case func::kToneSquelch: {
            if (extendedFmReadbackProfileFor(m_model) || !ctcssRxProfileFor(m_model)) {
                return;
            }
            m_repeaterTsqlOn = v != 0;
            publishBasicFmToneMode();
            return;
        }
        case func::kManualNotch: {
            m_mnEnableSent = v ? 1 : 0;
            if (hasDualReceivers()) { m_receivers[0].mnEnableConfirmed = m_mnEnableSent; }
            SliceDelta d; d.mn = (v != 0);
            emit sliceChanged(sliceId(), d);
            return;
        }
        case func::kDialLock: {
            if (!capabilities().hasRadioDialLock || (v != 0 && v != 1)) {
                return;
            }
            const bool locked = v != 0;
            if (m_radioDialLocked == locked) {
                return;
            }
            m_radioDialLocked = locked;
            emit radioDialLockChanged(locked);
            return;
        }
        case func::kMonitorFn: {
            // Was read at connect and dropped through this switch's default, so
            // the monitor button opened at OUR default on a radio that may have
            // had it on.
            m_monitorSent = v ? 1 : 0;
            m_monitorOn = (v != 0);
            m_monitorConfirmedOff = (v == 0);
            if (m_monitorConfirmedOff) {
                m_txSpeakerMuteUntilMs = 0;
            }
            TransmitDelta t; t.sbMonitor = (v != 0);
            emit transmitChanged(t);
            return;
        }
        case func::kVox: {
            // Same story: asked for at connect, answer discarded. A read whose
            // reply is thrown away is pure cost on a shared stream.
            m_voxEnableSent = v ? 1 : 0;
            m_voxOn = (v != 0);
            TransmitDelta t; t.voxEnable = m_voxOn;
            emit transmitChanged(t);
            return;
        }
        case func::kCompressor: {
            m_compEnable = (v != 0);
            m_meters.setVisible(MeterId::Comp, m_compEnable);
            TransmitDelta t; t.speechProcEnable = m_compEnable;
            emit transmitChanged(t);
            return;
        }
        case func::kBreakIn: {
            if (v == 1 || v == 2) {
                m_cwBreakInMode = v;
            }
            TransmitDelta t;
            t.cwBreakIn = v != 0;
            emit transmitChanged(t);
            return;
        }
        case func::kAgc: {
            // 01 FAST, 02 MID, 03 SLOW. An off-shape payload is logged and
            // dropped with no confirmation (#5516): unlike the PTT readback
            // there is no safe value to publish, and the decode below would
            // collapse it to "med". civ.22.18 gates trackedStateReady, so a
            // radio answering this way persistently stays not-ready.
            if (frame.data.size() != 1 || v < 1 || v > 3) {
                qCWarning(lcIcomScheduler)
                    << "AGC readback has an unexpected payload; not publishing"
                    << "and not recording a confirmation. bytes ="
                    << frame.data.size() << "first =" << int(v);
                return;
            }
            confirmState(QStringLiteral("civ.22.18"), v);
            SliceDelta d;
            d.agcMode = v == 1 ? QStringLiteral("fast")
                      : v == 3 ? QStringLiteral("slow")
                               : QStringLiteral("med");
            m_agcMode = *d.agcMode;
            if (hasDualReceivers()) { m_receivers[0].agcMode = m_agcMode; }
            emit sliceChanged(sliceId(), d);
            return;
        }
        case func::kPreamp: {
            // The PREAMP control, not the RF-gain slider. It used to publish
            // into SliceDelta::rfGain, which is what made a three-position
            // switch look like a gain reading.
            // Preserve the radio's wire state independently of the labels the
            // UI is allowed to offer. 16 02 carries 00/01/02 even when a
            // model's verified presentation ladder names fewer positions.
            m_preampStep = std::clamp(v, 0, 2);
            if (hasDualReceivers()) { m_receivers[0].preampStep = m_preampStep; }
            emit panPreampChanged(panId(), m_preampStep);
            return;
        }
        default:
            return;
        }
    }

    case cmd::kAttenuator: {
        // 11 <bcd dB>. Anything non-zero is the attenuator's one engaged
        // position; the dB figure is decoded rather than assumed so a model
        // with more than one step still lands on "not off".
        if (frame.data.empty())
            return;
        const int db = decodeBcdByte(frame.data[0]);
        // Map the reported dB back through the SAME table the setter sends
        // from, so a model with more than one step lands on the right position
        // instead of collapsing to "not off". Unrecognised dB falls back to
        // that collapse, which is still better than reporting OFF.
        const auto steps = attenStepsFor(*m_model);
        int reported = db > 0 ? 1 : 0;
        for (std::size_t i = 0; i < steps.size(); ++i) {
            if (steps[i].db == db) {
                reported = static_cast<int>(i);
                break;
            }
        }
        m_attenStep = reported;
        emit panAttenuatorChanged(panId(), reported);
        return;
    }

    // 26 00 <mode> <data> <filter>: the only report that distinguishes USB
    // from USB-D (mode byte 0x01 either way). Radio-authoritative: it
    // overwrites whatever setSliceMode optimistically assumed.
    case cmd::kVfoMode: {
        // THE SELECTED VFO ONLY. A reply for the unselected one describes a VFO
        // the app does not model, and adopting it would publish the other VFO's
        // mode on the slice the operator is listening to.
        if (!frame.hasSub || frame.sub != vfoMode::kSelected)
            return;
        const auto st = decodeVfoMode(frame.data);
        if (!st)
            return;
        confirmState(QStringLiteral("mode"), QStringLiteral("%1/%2/%3")
            .arg(static_cast<int>(st->mode)).arg(st->dataMode).arg(st->filter));
        const bool previousData = m_dataMode;
        m_mode = st->mode;
        m_pendingMode.reset();
        m_dataMode = st->dataMode;
        // Zero means the radio named a slot outside 1..3 — see VfoModeState.
        // Keeping the previous slot is what stops mode and filter clobbering
        // each other, which is the whole reason the three travel in one frame.
        if (st->filter != 0)
            m_filter = st->filter;
        if (hasSelectedBandDualwatch()
            && (!m_pendingMainVfoEdit || observation == IcomCivScheduler::Observation::Accepted
                || frameAtMs >= m_pendingMainVfoEdit->deadlineMs)) {
            const auto pending = std::exchange(m_pendingMainVfoEdit, std::nullopt);
            m_mainModeConfirmed = true;
            if (pending && frameAtMs < pending->deadlineMs && (pending->mode || pending->filter)) {
                requestMainVfoEdit(pending->mode, pending->data, pending->filter);
            }
        }
        publishModeState();
        // Width and both PBTs are stored per mode, DATA flag and filter slot,
        // and the radio swaps them silently. Re-read whenever that context
        // differs from the one the width was read in — not on a detected
        // change, which optimistic setters would already have masked.
        if (!hasSelectedBandDualwatch() && !passbandWidthIsCurrent()) {
            requestPassbandState();
        }
        // A TRANSMIT slot change rides on the same edge, because which TBW item
        // is live depends on m_dataMode.
        if (previousData != m_dataMode) {
            updateSessionTxLowLatencyMode();
            const int item = activeTxBandwidthItem();
            if (item >= 0 && m_session) {
                const auto read = cmdReadSetting(m_session->civAddress(), item);
                queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Maintenance);
                pumpCiv(nowMs());
            }
        }
        checkModInput();
        return;
    }

    case cmd::kGps: {
        if (!frame.hasSub
            || !profileFor(*m_model).supports(IcomFeature::GpsPosition)) {
            return;
        }
        if (frame.sub == gps::kSource) {
            if (frame.data.size() != 1
                || (frame.data[0] != 0x00 && frame.data[0] != 0x01
                    && frame.data[0] != 0x03)) {
                return;
            }
            const bool sourceChanged = m_gpsSource != frame.data[0];
            m_gpsSource = frame.data[0];
            GpsDelta d;
            d.source = m_gpsSource == 0x00 ? QStringLiteral("Off")
                : m_gpsSource == 0x03 ? QStringLiteral("Manual")
                                      : QStringLiteral("Internal GPS");
            if (m_gpsSource == 0x00) {
                d.status = QStringLiteral("GPS off");
                clearGpsPosition(d);
                m_gpsPositionValid = false;
            } else if (sourceChanged || !m_gpsPositionValid) {
                // The source is re-read every 12 s; while a fix is being
                // reported the 23 00 poll owns the status text, and a
                // periodic "Waiting for position" would contradict it.
                d.status = m_gpsSource == 0x03 ? QStringLiteral("Manual position")
                                               : QStringLiteral("Waiting for position");
            }
            emit gpsChanged(d);
            return;
        }
        if (frame.sub != gps::kPosition) {
            return;
        }
        const std::optional<GpsPosition> position = decodeGpsPosition(frame.data);
        if (!position) {
            m_gpsPositionValid = false;
            GpsDelta d;
            clearGpsPosition(d);
            d.status = m_gpsSource == 0x00 ? QStringLiteral("GPS off")
                                           : QStringLiteral("No position data");
            emit gpsChanged(d);
            return;
        }
        m_gpsPositionValid = true;
        GpsDelta d;
        d.positionValid = true;
        d.status = m_gpsSource == 0x03 ? QStringLiteral("Manual position")
                                       : QStringLiteral("Position reported");
        d.lat = gpsCoordinateText(position->latitude, false);
        d.lon = gpsCoordinateText(position->longitude, true);
        d.grid = aprs::gridSquare(position->latitude, position->longitude);
        d.altitude = position->altitudeMetres
            ? QStringLiteral("%1 m").arg(*position->altitudeMetres, 0, 'f', 1)
            : QString();
        d.speed = position->speedKmh
            ? QStringLiteral("%1 km/h").arg(*position->speedKmh, 0, 'f', 1)
            : QString();
        d.track = position->courseDegrees
            ? QStringLiteral("%1 deg").arg(*position->courseDegrees)
            : QString();
        if (position->utcIso8601) {
            const QString utc = QString::fromStdString(*position->utcIso8601);
            d.date = utc.left(10);
            d.time = utc.mid(11, 8) + QLatin1Char('Z');
        } else {
            d.date = QString();
            d.time = QString();
        }
        emit gpsChanged(d);
        return;
    }

    case cmd::kSetting: {
        const IcomModelProfile& profile = profileFor(*m_model);
        const std::optional<int> afIfItem = profile.dualReceiver
            ? std::optional<int>(profile.dualReceiver->lanOutputItem) : profile.networkAfIfItem;
        if (afIfItem && frame.hasSub && frame.sub == settingSub::kMenu && frame.data.size() == 3) {
            const int item = *afIfItem;
            const std::array<std::uint8_t, 2> itemBytes{encodeBcdByte(item / 100), encodeBcdByte(item % 100)};
            if (frame.data[0] == itemBytes[0] && frame.data[1] == itemBytes[1]
                && frame.data[2] <= 1) {
                const bool changed = m_lanOutput != frame.data[2];
                m_lanOutput = frame.data[2];
                if (changed && m_lanOutput != 0) {
                    if (hasSelectedBandDualwatch() && m_rxResampler) { m_rxResampler->reset(); }
                    emit configurationWarning(hasSelectedBandDualwatch() ? QStringLiteral(
                        "Wi-Fi output is IF. Select AF in the radio's Wi-Fi AF/IF Output menu for PC receive audio.")
                        : QStringLiteral("LAN output is IF. Select AF in the radio's LAN AF/IF Output menu for PC receive audio."));
                }
                return;
            }
        }
        if (!frame.hasSub)
            return;
        if (frame.sub == 0x00) {
            if (!m_model || !profileFor(*m_model).memory) {
                return;
            }
            const MemoryProfile& profile = *profileFor(*m_model).memory;
            const std::optional<IcomMemoryChannel> memory =
                decodeMemory(profile.dialect, frame.data);
            if (!memory) {
                qCWarning(lcIcomScheduler)
                    << "discarded malformed Icom memory record"
                    << QByteArray(reinterpret_cast<const char*>(frame.data.data()),
                                  static_cast<qsizetype>(frame.data.size())).toHex(' ');
                return;
            }
            const int index = memoryIndex(profile.dialect, memory->group, memory->channel);
            if (index < 0) {
                return;
            }
            // Publish the delta before completion: the model must have the last
            // row (including an empty-channel removal) before it saves the bank.
            const std::string slotKey = "memory." + std::to_string(memory->group)
                + "." + std::to_string(memory->channel);
            const auto publishMemory = [this, index, slotKey](const MemoryDelta& delta) {
                emit memoryChanged(delta);
                if (m_memoryRefreshActive) {
                    m_memoryPendingSlots.erase(slotKey);
                    m_civScheduler.cancelQueued(slotKey);
                    if (!m_memoryRefreshReplies.contains(index)) {
                        m_memoryRefreshReplies.insert(index);
                        emit memoryRefreshProgress(m_memoryRefreshReplies.size(), m_memoryRefreshTotal);
                    }
                    int exhaustedCount = 0;
                    for (const auto& [k, slot] : m_memoryPendingSlots) {
                        (void)k;
                        if (slot.exhausted) {
                            ++exhaustedCount;
                        }
                    }
                    if (m_memoryPendingSlots.empty()) {
                        finishMemoryRefresh(true);
                    } else if (exhaustedCount == static_cast<int>(m_memoryPendingSlots.size())) {
                        finishMemoryRefresh(false);
                    }
                }
            };
            MemoryDelta delta;
            delta.index = index;
            delta.importSource = m_memoryImportSource;
            delta.importKey = QStringLiteral("%1:%2")
                .arg(memory->group)
                .arg(memory->channel);
            delta.owner = m_model
                ? QString::fromLatin1(m_model->name.data(),
                                      static_cast<qsizetype>(m_model->name.size()))
                : QStringLiteral("Icom");
            if (!memory->occupied) {
                delta.removed = true;
                publishMemory(delta);
                return;
            }

            delta.group = QString::fromStdString(
                memoryGroupName(profile.dialect, memory->group));
            delta.channel = QStringLiteral("%1").arg(
                memory->channel, 2, 10, QLatin1Char('0'));
            delta.freq = static_cast<double>(memory->frequencyHz) / 1.0e6;
            delta.name = QString::fromLatin1(memory->name);
            delta.mode = QString::fromStdString(memory->mode);
            delta.nativeFilter = memory->filter;
            delta.dataMode = memory->dataMode;
            delta.recallable = memory->recallable;
            switch (memory->duplex) {
            case 1: delta.offsetDir = QStringLiteral("down"); break;
            case 2: delta.offsetDir = QStringLiteral("up"); break;
            default: delta.offsetDir = QStringLiteral("simplex"); break;
            }
            delta.repeaterOffset = static_cast<double>(memory->offsetHz) / 1.0e6;
            // TX and RX tones are independent stored fields. Publish both
            // regardless of which tone mode currently consumes them.
            delta.toneValue = memory->txToneHz;
            delta.rxToneValue = memory->rxToneHz;
            delta.dtcsCode = memory->dtcsCode;
            delta.dtcsTxReverse = memory->dtcsTxReverse;
            delta.dtcsRxReverse = memory->dtcsRxReverse;
            switch (memory->toneMode) {
            case 1:
                delta.toneMode = QStringLiteral("ctcss_tx");
                break;
            case 2:
                delta.toneMode = QStringLiteral("ctcss_txrx");
                break;
            case 3:
                delta.toneMode = QStringLiteral("dtcs_txrx");
                break;
            default:
                delta.toneMode = QStringLiteral("off");
                break;
            }
            publishMemory(delta);
            return;
        }
        // 1A 03 <bcd code> — THE IF WIDTH IN CIRCUIT. One byte, BCD, and its
        // meaning depends on the mode: code 40 is 3.6 kHz in SSB, out of range
        // in RTTY, and 8.2 kHz in AM. Decoding it against the mode the radio is
        // actually in is what stops a stale reply from a mode change still in
        // flight being adopted as this mode's width.
        if (frame.sub == settingSub::kFilterWidth) {
            if (frame.data.empty())
                return;
            const auto hz = filterWidthHzFromCode(currentLadderMode().toStdString(),
                                                  static_cast<std::uint8_t>(
                                                      decodeBcdByte(frame.data[0])));
            // A code this mode's table does not define is a reply we have
            // mis-attributed, not a narrow filter. Keep the previous width
            // rather than publishing a passband from a byte we cannot read.
            if (!hz)
                return;
            m_ifWidthHz = *hz;
            // STAMP WHAT THIS ANSWER IS ABOUT, at the only place that knows:
            // the decode. Anywhere else runs ahead of the radio.
            m_ifWidthMode = m_mode;
            m_ifWidthData = m_dataMode;
            m_ifWidthSlot = m_filter;
            publishCapabilities();
            publishPassband();
            return;
        }
        if (frame.sub == settingSub::kNtpResult) {
            if (!profileFor(*m_model).supports(IcomFeature::GpsTimeConfiguration)
                || frame.data.size() != 1
                || frame.data[0] > 0x02) {
                return;
            }
            publishNtpAccessResult(frame.data[0]);
            return;
        }
        // 1A 05 <item hi> <item lo> <value>
        if (frame.sub != settingSub::kMenu || frame.data.size() < 3)
            return;
        const int item = decodeBcdByte(frame.data[0]) * 100 + decodeBcdByte(frame.data[1]);

        if (profile.setMenu.voxDelayItem >= 0 && item == profile.setMenu.voxDelayItem
            && frame.data.size() == 3) {
            const std::uint8_t bcd = frame.data[2];
            if ((bcd >> 4) <= 9 && (bcd & 0x0f) <= 9) {
                const int step = decodeBcdByte(bcd);
                if (step >= 0 && step <= 20) {
                    m_voxDelayMs = step * 5;
                    TransmitDelta t;
                    t.voxDelay = m_voxDelayMs;
                    emit transmitChanged(t);
                }
            }
            return;
        }

        if (profile.supports(IcomFeature::GpsTimeConfiguration) && profile.gps) {
            GpsDelta d;
            if (item == profile.gps->ntpEnabledItem && frame.data.size() == 3
                && frame.data[2] <= 0x01) {
                d.ntpEnabled = frame.data[2] == 0x01;
                emit gpsChanged(d);
                return;
            }
            if (item == profile.gps->timeCorrectItem && frame.data.size() == 3
                && frame.data[2] <= 0x01) {
                d.gpsTimeCorrectionEnabled = frame.data[2] == 0x01;
                emit gpsChanged(d);
                return;
            }
            if (item == profile.gps->ntpServerItem) {
                QByteArray raw(reinterpret_cast<const char*>(frame.data.data() + 2),
                               static_cast<qsizetype>(frame.data.size() - 2));
                // The IC-705 answers this SET-menu leaf as a fixed-width,
                // NUL-padded field (64 bytes in the observed 2026-08-21
                // response), not as the variable-length string our fake used
                // to return. The padding is transport shape, not hostname.
                const qsizetype nul = raw.indexOf('\0');
                if (nul >= 0) {
                    raw.truncate(nul);
                }
                while (!raw.isEmpty()
                       && (static_cast<std::uint8_t>(raw.back()) == 0xff
                           || raw.back() == ' ')) {
                    raw.chop(1);   // FF or space padding is transport shape too
                }
                // Radio-authoritative (Principle II): whatever the radio
                // stores is displayed, even when it is outside the alphabet
                // our own write path accepts; only unprintable bytes are
                // refused, because they cannot be a hostname at all.
                bool printable = true;
                for (const char ch : raw) {
                    if (ch < 0x20 || ch == 0x7f) {
                        printable = false;
                        break;
                    }
                }
                if (printable) {
                    d.ntpServer = QString::fromLatin1(raw);
                    emit gpsChanged(d);
                } else {
                    qCWarning(lcIcomCiv)
                        << "ignoring unprintable NTP server readback of"
                        << raw.size() << "bytes";
                }
                return;
            }
        }
        if (const auto networkProfile = profileFor(*m_model).networkConfiguration) {
            RadioDelta network;
            if (item == networkProfile->effectiveIpItem) {
                const auto address = decodeNetworkAddress(
                    std::span<const std::uint8_t>(frame.data).subspan(2));
                if (!address) {
                    return;
                }
                network.ip = formatNetworkAddress(*address);
            } else if (item == networkProfile->subnetMaskItem) {
                if (frame.data.size() != 3) {
                    return;
                }
                const auto mask = subnetMaskFromBcdPrefix(frame.data[2]);
                if (!mask) {
                    return;
                }
                network.netmask = formatNetworkAddress(*mask);
            } else if (item == networkProfile->gatewayItem) {
                if (frame.data.size() == 3 && frame.data[2] == 0xff) {
                    network.gateway = QString();
                } else {
                    const auto address = decodeNetworkAddress(
                        std::span<const std::uint8_t>(frame.data).subspan(2));
                    if (!address) {
                        return;
                    }
                    network.gateway = formatNetworkAddress(*address);
                }
            } else if (item == networkProfile->networkNameItem) {
                const auto name = decodeNetworkName(
                    std::span<const std::uint8_t>(frame.data).subspan(2));
                if (!name) {
                    return;
                }
                network.networkName = QString::fromLatin1(
                    name->data(), static_cast<qsizetype>(name->size()));
            }
            if (network.ip || network.netmask || network.gateway || network.networkName) {
                emit radioChanged(network);
                return;
            }
        }

        // TRANSMIT PASSBAND EDGES, which are a different shape from every other
        // SET item: the high nibble indexes the high edge; the low nibble
        // indexes the low edge (MK2 CI-V guide p. 20; IC-705 guide p. 19).
        //
        // PUBLISHED FROM THE REPLY, never from the request. The tables are
        // short and model-specific, so a Phone applet asking for 150 Hz on an
        // IC-705 gets 100 or 200 — and showing 150 afterwards would put a
        // number on screen that the transmitter cannot produce.
        if (const auto profile = txBandwidthProfileFor(*m_model)) {
            const bool isTbwItem = item == profile->wideItem || item == profile->midItem
                                || item == profile->narrowItem || item == profile->dataItem;
            if (isTbwItem) {
                if (item != activeTxBandwidthItem())
                    return;   // a slot the transmitter is not using
                const int lowIdx  = frame.data[2] & 0x0f;
                const int highIdx = (frame.data[2] >> 4) & 0x0f;
                if (lowIdx >= static_cast<int>(profile->lowEdgesHz.size())
                    || highIdx >= static_cast<int>(profile->highEdgesHz.size()))
                    return;   // not the packed-nibble shape we expect; do not guess
                m_txFilterLowHz  = profile->lowEdgesHz[static_cast<std::size_t>(lowIdx)];
                m_txFilterHighHz = profile->highEdgesHz[static_cast<std::size_t>(highIdx)];
                TransmitDelta t;
                t.txFilterLow  = m_txFilterLowHz;
                t.txFilterHigh = m_txFilterHighHz;
                emit transmitChanged(t);
                return;
            }
        }

        const auto mod = currentModulationProfile();
        if (!mod)
            return;
        if (hasDualReceivers()) {
            const auto& items = profileFor(*m_model).dualReceiver->dataInputItems;
            int variant = item == mod->dataOffInputItem ? 0 : -1;
            for (int index = 0; index < 3; ++index) {
                if (item == items[index]) { variant = index + 1; }
            }
            if (variant >= 0) {
                if (frame.data.size() != 3 || !std::ranges::any_of(mod->choices,
                    [&frame](const auto& choice) { return choice.value == frame.data[2]; })) { return; }
                m_dualModInputs[variant] = frame.data[2];
                m_dataOffModInput = m_dualModInputs[0];
                const int active = m_receivers[m_dualTxReceiver].data;
                m_dataModInput = active > 0 ? m_dualModInputs[active] : -1;
                publishPhoneModulationLevel();
                checkModInput();
                return;
            }
        }
        if (item == mod->dataOffInputItem) {
            m_dataOffModInput = frame.data[2];
        } else if (item == mod->dataInputItem) {
            m_dataModInput = frame.data[2];
        } else {
            const auto raw = decodeLevel(std::span(frame.data).subspan(2));
            if (!raw)
                return;
            const int pct = levelRawToPercent(*raw);
            if (item == mod->usbLevelItem) {
                m_usbModLevelPercent = pct;
            } else if (item == mod->accessoryLevelItem) {
                m_accessoryModLevelPercent = pct;
            } else if (item == mod->networkLevelItem) {
                m_networkModLevelPercent = pct;
                // SET 0114 is the authoritative mirror behind the shared
                // mic.gain seam verb while LAN is selected.  Its wire address
                // is model-specific and therefore absent from the generic
                // 14 0B control registry; record the logical control only
                // after a real radio reply has established this value.  The
                // same logical known-state may also be established by a 14 0B
                // reply while MIC is authoritative; publishPhoneModulationLevel()
                // always re-derives the displayed value from the active input,
                // so the set records readiness rather than register identity.
                m_controlsValueKnown.insert(QStringLiteral("mic.gain"));
            } else {
                return;
            }
        }
        publishPhoneModulationLevel();
        checkModInput();
        return;
    }

    case cmd::kMeter: {
        if (!frame.hasSub)
            return;
        if (frame.sub == meter::kCompositeSquelch || frame.sub == meter::kSquelchStatus) {
            if (!m_model || !profileFor(*m_model).hasCompositeSquelch) {
                return;
            }
            const std::uint8_t expectedSub = shouldUseCompositeSquelch()
                ? meter::kCompositeSquelch : meter::kSquelchStatus;
            if (frame.sub != expectedSub) {
                return;
            }
            const auto open = decodeSquelchOpen(frame.data);
            if (!open) {
                return;
            }
            m_meters.markAnswered(MeterId::CompositeSquelch, nowMs());
            m_squelchOpen = *open;
            return;
        }
        const MeterSpec* spec = meterSpecForSub(frame.sub);
        if (!spec)
            return;

        // 15 07 (OVF) answers a one-byte 00/01 flag, not a two-byte BCD level,
        // and decodeLevel rejects anything shorter than two bytes.
        std::optional<int> raw = spec->id == MeterId::Overflow
            ? (frame.data.empty() ? std::nullopt
                                  : std::optional<int>(frame.data[0] != 0 ? 1 : 0))
            : decodeLevel(frame.data);
        if (!raw)
            return;

        const qint64 answeredAtMs = nowMs();
        m_meters.markAnswered(spec->id, answeredAtMs);
        const bool unkeyPending = m_pendingPttIntent && !*m_pendingPttIntent
            && answeredAtMs < m_pendingPttUntilMs;
        if (MeterPoller::isTxTripletMeter(spec->id)
            && (unkeyPending || (!m_keyed && m_meters.isVisible(spec->id)))) {
            discardTxTripletBatch();
            return;
        }
        // S-meter dBm needs the radio's band-dependent S9 reference. A new
        // session has no receive frequency until the radio reports it.
        if (spec->id == MeterId::SMeter && m_frequencyHz == 0) {
            return;
        }
        const MeterCalibrationProfile meterProfile = m_model
            ? profileFor(*m_model).meters : MeterCalibrationProfile{};
        const std::span<const CurvePoint> powerCurve = m_model
            ? powerCurveFor(*m_model) : std::span<const CurvePoint>{};
        // IC-9700 Po/Id replies may already be on the wire when the
        // authoritative PTT-OFF report arrives. Do not let those late TX-only
        // samples repopulate the model after the idle reset below. Keep the
        // exceptions profile-shaped so native-watt/current Icom radios retain
        // their established meter timing.
        const bool lateDerivedPower = spec->id == MeterId::Power
            && meterProfile.powerConversion
                == MeterCalibrationProfile::PowerConversion::RelativePercentOfBandRating;
        const bool latePaCurrent = spec->id == MeterId::Id
            && meterProfile.hasPaCurrentTelemetry;
        if (!m_keyed && (lateDerivedPower || latePaCurrent)) {
            return;
        }
        const bool holdIsolatedMinimums = m_model
            && profileFor(*m_model).meters.holdIsolatedTxMinimums;
        if (!m_meters.shouldPublish(spec->id, *raw, answeredAtMs,
                                    holdIsolatedMinimums)) {
            if (shouldBatchTxTriplet(spec->id)) {
                markTxTripletSettled(spec->id);
            }
            return;
        }
        double value = spec->id == MeterId::Power && !powerCurve.empty()
            ? interpolateCurve(powerCurve, *raw)
            : meterValue(spec->id, *raw, s9ReferenceFor(hasDualReceivers() ? m_receivers[0].frequencyHz : m_frequencyHz),
                         meterProfile.calibration);
        if (spec->id == MeterId::Power
            && meterProfile.powerConversion
                == MeterCalibrationProfile::PowerConversion::RelativePercentOfBandRating) {
            const std::optional<double> ratedWatts = m_model
                ? bandRatedPowerWatts(*m_model, m_frequencyHz)
                : std::nullopt;
            if (!ratedWatts) {
                // Do not borrow an adjacent deck's rating while frequency state
                // is absent or between supported bands. No reading is safer
                // than a derived watt estimate with the wrong denominator.
                if (shouldBatchTxTriplet(spec->id)) {
                    markTxTripletSettled(spec->id);
                }
                return;
            }
            value = derivedPowerWatts(value, *ratedWatts);
        }

        if (spec->id == MeterId::Overflow) {
            m_overflow = value > 0.5;
        } else if (spec->id == MeterId::Vd) {
            m_vdVolts = value;
        } else if (spec->id == MeterId::Id) {
            m_idAmps = value;
        }
        if (shouldBatchTxTriplet(spec->id)) {
            stageTxTripletMeter(spec->id, value);
            return;
        }
        // "SOURCE:NAME", the id every consumer looks up by. Emitting the bare
        // name published a meter nothing could find: radiocert's inventory
        // reported SLC:LEVEL as never defined while the S-meter was decoding
        // correctly the whole time — the orphaned-meter-seam defect, again.
        emit meterUpdate(QStringLiteral("%1:%2")
                             .arg(QString::fromUtf8(spec->source.data(),
                                                    static_cast<int>(spec->source.size())),
                                  QString::fromUtf8(spec->name.data(),
                                                    static_cast<int>(spec->name.size()))),
                         value);
        return;
    }

    case cmd::kControl: {
        if (frame.hasSub && frame.sub == control::kPtt && !frame.data.empty()) {
            const bool keyed = frame.data[0] != 0;
            // A 1C 00 answer is one byte, 00 or 01. An off-shape payload is
            // still published (any non-zero reads as keyed, failing closed) but
            // never recorded as a confirmation others can cite (#5516).
            const bool wellFormed = frame.data.size() == 1 && frame.data[0] <= 1;
            if (!wellFormed) {
                qCWarning(lcIcomScheduler)
                    << "PTT readback has an unexpected payload; publishing it as"
                    << (keyed ? "KEYED" : "unkeyed")
                    << "but refusing to record it as a confirmation. bytes ="
                    << frame.data.size() << "first =" << int(frame.data[0]);
            }
            // A read already on the wire when the operator keys answers with
            // the pre-write OFF. Inside the confirmation window, while the
            // pending intent is KEY ON, only the requested value confirms it; a
            // contradiction is diagnostic, and after the window fresh reports
            // win again. Never suppressed while the intent is key off: an
            // unexpected ON after unkey is the only sign the radio is still on
            // the air (RFC #4983).
            bool republishContradiction = false;
            if (m_pendingPttIntent) {
                const bool confirmsIntent = keyed == *m_pendingPttIntent;
                const bool guarding = *m_pendingPttIntent
                    && !confirmsIntent && frameAtMs < m_pendingPttUntilMs;
                if (guarding) {
                    qCWarning(lcIcomScheduler)
                        << "suppressed contradictory PTT state during confirmation"
                        << "reported" << keyed << "intent" << *m_pendingPttIntent;
                    return;
                }
                const bool stalePreUnkeyRead = !*m_pendingPttIntent
                    && !confirmsIntent
                    && observation == IcomCivScheduler::Observation::Stale
                    && frameAtMs < m_pendingPttUntilMs;
                if (stalePreUnkeyRead) {
                    qCDebug(lcIcomScheduler)
                        << "suppressed stale pre-unkey PTT readback during unkey confirmation";
                    return;
                }
                if (!confirmsIntent && !*m_pendingPttIntent) {
                    // The radio says it is keyed while we asked it to stop.
                    // Publish it and say so — this is the fail-closed path.
                    //
                    // FORCE the publication. setKeying(false) no longer moves
                    // m_keyed optimistically, so a radio that stays keyed
                    // answers with the value m_keyed already holds and the
                    // on-change gate below would swallow it — leaving
                    // RadioModel's optimistic RX presentation uncorrected while
                    // the transmitter is on the air.
                    qCWarning(lcIcomScheduler)
                        << "radio reports KEYED after an unkey request; "
                           "publishing radio truth";
                    republishContradiction = true;
                } else if (!confirmsIntent && *m_pendingPttIntent) {
                    qCWarning(lcIcomScheduler)
                        << "radio did not confirm key-on before the PTT intent window expired";
                    if (!m_pttIncidentReported) {
                        recordIncident(
                            QStringLiteral("ptt-not-confirmed"),
                            QStringLiteral("radio reported unkeyed after key-on confirmation window"));
                        m_pttIncidentReported = true;
                    }
                } else if (confirmsIntent) {
                    m_pttIncidentReported = false;
                }
                m_pendingPttIntent.reset();
                m_pendingPttAnchorMs = 0;
                m_pendingPttUntilMs = 0;
            } else if (observation == IcomCivScheduler::Observation::Stale) {
                return;
            }
            // Accepted means this explicit PTT readback belongs to the current
            // scheduler generation. Publish that proof even when the value is
            // unchanged from our optimistic edge; TCI's unkey barrier must not
            // mistake local presentation state for a radio acknowledgement.
            const bool acceptedReadback =
                observation == IcomCivScheduler::Observation::Accepted;
            // ON CHANGE ONLY. This is the answer to a poll that runs four times
            // a second, and it used to republish the transmit state on every
            // one of them — a 4 Hz stream of "the radio is transmitting" events
            // riding on top of every transmission, each re-applied through
            // TransmitModel and everything downstream of it.
            //
            // Republishing unchanged state is never merely wasteful on a path
            // this hot: it is indistinguishable, to every consumer, from the
            // state having just changed.
            if (wellFormed) {
                // NOT `acceptedReadback`. Observation::Unmatched covers an
                // unsolicited front-panel publication and a reply slower than
                // the scheduler's 350 ms wait, both of which are authoritative
                // -- this file already says so at the recovery gate above:
                // "Unmatched but still authoritative; Stale is the sole outcome
                // that proves a newer semantic generation replaced it." Gating
                // the harness on `== Accepted` would have failed a real unkey
                // on a loaded CI-V bus.
                confirmState(QStringLiteral("ptt"), keyed,
                             observation != IcomCivScheduler::Observation::Stale);
            }
            refreshAntennaReplayPermits(frameAtMs);
            if (!keyed) {
                const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
                for (const std::uint8_t txSub : kTxOnlyMeterSubs) {
                    m_civScheduler.cancelQueued(semanticKey(cmdReadMeter(addr, txSub)));
                }
            }
            updateReadPipelineWidth();
            if (keyed == m_keyed && !republishContradiction) {
                if (acceptedReadback) {
                    emit keyingStateConfirmed(keyed);
                }
                return;
            }
            const bool wasKeyed = m_keyed;
            const int restoreTunePower = !keyed ? stopTuneProducer() : -1;
            m_keyed = keyed;
            m_civScheduler.setTxActive(m_keyed || m_tuning);
            m_meters.setTransmitting(m_keyed);
            updateReadPipelineWidth();
            if (m_keyed) {
                m_lastPttPollMs = frameAtMs;
                if (m_session) {
                    const std::uint8_t addr = m_session->civAddress();
                    for (const std::uint8_t rxSub : {meter::kSMeter, meter::kSquelchStatus,
                                                     meter::kCompositeSquelch, meter::kOverflow}) {
                        m_civScheduler.cancelQueued(semanticKey(cmdReadMeter(addr, rxSub)));
                    }
                }
            }
            if (wasKeyed && !m_keyed && !m_monitorConfirmedOff) {
                m_txSpeakerMuteUntilMs = std::max(m_txSpeakerMuteUntilMs,
                                                  frameAtMs + kTxMoniTailMs);
            }
            refreshAntennaReplayPermits(frameAtMs);
            if (!keyed && m_session) {
                m_session->flushTxAudio();
            }
            if (!keyed && m_txResampler) {
                m_txResampler->reset();
            }
            if (!m_keyed) {
                m_lastTxAudioSource = TxAudioSource::Microphone;
                updateSessionTxLowLatencyMode();
                discardTxTripletBatch();
                clearForwardPower();
            }
            TransmitDelta t;
            t.mox = m_keyed;
            emit transmitChanged(t);
            if (acceptedReadback) {
                emit keyingStateConfirmed(keyed);
            }
            if (restoreTunePower >= 0) {
                setTxPower(restoreTunePower);
            }
            if (m_session && extendedFmReadbackProfileFor(m_model)) {
                // The IC-9700 can clear or retain XFC across a PTT edge. Ask
                // for both facts after the confirmed edge and record the
                // radio's answer; never infer the TX frequency from our RX
                // presentation or change the shared XFC UI path.
                for (const std::vector<std::uint8_t>& read
                     : {cmdReadTransmitFrequencyCheck(m_session->civAddress()),
                        cmdReadTransmitFrequency(m_session->civAddress())}) {
                    queueRead(read, semanticKey(read),
                              IcomCivScheduler::Priority::Control);
                }
                pumpCiv(frameAtMs);
            }
            if (m_keyed) {
                onMeterTick();
            }
            return;
        }
        if (frame.hasSub && frame.sub == control::kTuner && !frame.data.empty()) {
            // 00 off, 01 on (matched), 02 mid-cycle. Reported as the neutral
            // tokens TunerModel's ATUStatus parse already understands, so the
            // ATU button's three states come from the radio rather than from
            // our own guess about how long a cycle takes.
            const int v = frame.data[0];
            TransmitDelta t;
            // Apply frequency and tuner status in ONE delta. That makes the
            // successful-state callback capture the right frequency even if a
            // tuner reply overtakes the separate connect-time frequency read.
            if (m_frequencyHz > 0)
                t.transmitFreq = static_cast<double>(m_frequencyHz) / 1e6;
            t.atuEnabled = (v != 0);
            t.atuStatusRaw = v == 0x02 ? QStringLiteral("TUNE_IN_PROGRESS")
                           : v == 0x01 ? QStringLiteral("TUNE_SUCCESSFUL")
                                       : QStringLiteral("TUNE_BYPASS");
            emit transmitChanged(t);
        }
        if (frame.hasSub && frame.sub == control::kXfc && !frame.data.empty()) {
            if (!supportsTransmitFrequencyCheck(m_model)
                && !m_xfcReleaseRequired && !m_transmitFrequencyCheck) {
                return;
            }
            if (frame.data[0] != 0x00 && frame.data[0] != 0x01) {
                qCWarning(lcIcomCiv) << "refusing invalid XFC state" << frame.data[0];
                return;
            }
            const bool on = frame.data[0] == 0x01;
            if (!on) {
                m_xfcReleaseRequired = false;
            }
            if (on != m_transmitFrequencyCheck) {
                m_transmitFrequencyCheck = on;
                emit transmitFrequencyCheckChanged(on);
            }
        }
        if (frame.hasSub && frame.sub == control::kReadTxFreq) {
            if (!extendedFmReadbackProfileFor(m_model)) {
                return;
            }
            const auto hz = decodeFreqExact(frame.data, m_model->freqBytes);
            if (!hz) {
                return;
            }
            m_repeaterTxFrequencyHz = *hz;
        }
        return;
    }

    case cmd::kTuneOffset: {
        if (!frame.hasSub)
            return;
        if (frame.sub == tuneOffset::kRitOnOff && !frame.data.empty()) {
            m_ritOn = frame.data[0] != 0;
            SliceDelta d; d.ritOn = m_ritOn;
            emit sliceChanged(sliceId(), d);
            return;
        }
        if (frame.sub == tuneOffset::kXitOnOff && !frame.data.empty()) {
            m_xitOn = frame.data[0] != 0;
            SliceDelta d; d.xitOn = m_xitOn;
            emit sliceChanged(sliceId(), d);
            return;
        }
        if (frame.sub == tuneOffset::kFrequency && frame.data.size() >= 3) {
            // Two BCD bytes little-endian holding 0000..9999 Hz, then a SIGN
            // byte (00 plus, 01 minus). Folding the sign into the magnitude
            // reads the offset backwards, which is the same mistake the encode
            // side documents.
            const int lo = decodeBcdByte(frame.data[0]);
            const int hi = decodeBcdByte(frame.data[1]);
            int hz = hi * 100 + lo;
            if (frame.data[2] != 0)
                hz = -hz;
            // ONE REGISTER, BOTH CONTROLS. 21 01 / 21 02 choose whether it
            // applies to receive, transmit or both, so the same offset is
            // published to each — a slice that showed RIT 0 while the radio was
            // offset is exactly the reconnect bug this read exists to close.
            m_ritOffsetHz = hz;
            SliceDelta d;
            d.ritFreq = hz;
            d.xitFreq = hz;
            emit sliceChanged(sliceId(), d);
        }
        return;
    }

    case cmd::kScope:
        handleScopeReply(frame);
        return;

    default:
        return;
    }
}

// ---------------------------------------------------------------------------
// Audio — the path WSJT-X depends on
// ---------------------------------------------------------------------------

void IcomCivBackend::onAudio(const std::vector<float>& mono)
{
    // The standby preflight keeps CI-V alive after Disconnect, but retires
    // receive audio immediately, including the legacy signal consumers.
    if (m_standbyPhase != StandbyPhase::Idle) { return; }

    // Audio can precede CI-V identity. Until it arrives the negotiated feed
    // could be a selected-band radio's IF or a mix of both receivers.
    if (!m_connected || m_civReported == 0 || m_civAmbiguous) { return; }
    if (m_session && m_session->rxChannels() == 2) {
        if (hasDualReceivers()) { onDualAudio(mono); }
        return;
    }
    if ((hasDualReceivers() || hasSelectedBandDualwatch()) && m_lanOutput != 0) { return; }
    if (mono.empty() || mono.size() > static_cast<std::size_t>(PcmFrame::kMaxFrames)
        || !m_rxResampler) {
        return;
    }
    for (float sample : mono) {
        if (!std::isfinite(sample)) {
            return; // do not poison the persistent input converter
        }
    }

    // 48 kHz MONO from the radio -> 24 kHz interleaved STEREO for the engine.
    //
    // This one line is the whole TCI/WSJT-X path. The seam's per-slice contract
    // is interleaved stereo float32 at 24 kHz — Hl2RxDsp::audioReady names it
    // `stereoPcm` and TciServer constructs its resampler with a 24000 source
    // rate — and the radio hands us neither. Skipping the rate conversion plays
    // back an octave low; skipping the channel duplication feeds TciServer half
    // the frames it thinks it has, because it divides by 2*sizeof(float).
    const QByteArray stereo24k =
        m_rxResampler->processMonoToStereo(mono.data(), static_cast<int>(mono.size()));
    if (stereo24k.isEmpty())
        return;

    // The speaker feed.
    if (!shouldMuteTxSpeaker(nowMs())) {
        publishLegacyAudio(stereo24k);
    }
    // A7894-4J documents AF/IF but does not identify the receiver in Wi-Fi PCM.
    if (hasSelectedBandDualwatch()) { return; }

    // And the PER-SLICE feed, which is a different consumer and not optional:
    // the TCI receiver channels are routed by slice, because a mixed feed
    // cannot say which slice a buffer belongs to. This is the signal that ends
    // up as TCI audio channel 1 for WSJT-X.
    //
    // Emitted PRE-mute and PRE-gain by contract — muting a slice must silence
    // the monitor without stopping a decoder that is running on it.
    publishLegacySliceAudio(sliceId(), stereo24k);
}

void IcomCivBackend::submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                                   TxAudioSource source,
                                   const TxCoordinator::Context& context)
{
    if (!context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_txAudioContext.sameContext(context)) {
        if (m_txResampler) {
            m_txResampler->reset();
        }
        m_txAudioContext = context;
    }
    if (!m_session || !m_connected)
        return;

    // The seam contract puts the PTT gate in the backend (AudioEngine does not
    // gate this tap). Ungated, live mic audio would reach the radio's WLAN
    // modulation input all session and key a radio with VOX on, which this
    // backend can neither read nor clear. Gating is safe: IcomStream's own idle
    // (0x00) and ping packets keep the session up. TUNE owns its own producer.
    // txAudioGateOpen() follows PTT intent in the key-on window (#5311);
    // hasTransmit refuses audio until 19 00 identifies the model.
    if (m_tuning || !txAudioGateOpen() || !m_model->hasTransmit) {
        return;
    }
    m_lastTxAudioSource = source;
    updateSessionTxLowLatencyMode();
    // The engine hands us interleaved int16 stereo; the radio wants mono at its
    // negotiated rate. Downmix here rather than in IcomSession so the session
    // stays a transport.
    const int frames = static_cast<int>(int16Stereo.size() / (2 * sizeof(qint16)));
    if (frames <= 0)
        return;
    const auto* src = reinterpret_cast<const qint16*>(int16Stereo.constData());
    std::vector<float> mono(static_cast<std::size_t>(frames));
    for (int i = 0; i < frames; ++i) {
        mono[static_cast<std::size_t>(i)] =
            (src[i * 2] + src[i * 2 + 1]) * 0.5f / 32768.0f;
    }

    // RESAMPLE, don't refuse.
    //
    // This used to drop every buffer whose rate was not already the radio's,
    // on the reasoning that converting silently would hide a mismatch. That was
    // backwards: the seam's transmit contract IS 24 kHz (AudioEngine::
    // DEFAULT_SAMPLE_RATE) and this radio's stream is 48 kHz, so converting is
    // the job — exactly as the receive path already converts 48 kHz down to 24.
    // Refusing turned a known, expected rate difference into a transmitter that
    // keyed and sent nothing.
    if (sampleRateHz != m_audioRateHz) {
        if (sampleRateHz <= 0)
            return;
        // Built once and kept: r8brain is stateful, and a fresh instance per
        // buffer restarts its filter history every block — audible as a tick at
        // the block rate, and on a transmit path that goes on the air.
        if (!m_txResampler || m_txResamplerFromHz != sampleRateHz
            || m_txResamplerToHz != m_audioRateHz) {
            m_txResamplerToHz = m_audioRateHz;
            m_txResamplerFromHz = sampleRateHz;
            m_txResampler = std::make_unique<Resampler>(
                static_cast<double>(sampleRateHz),
                static_cast<double>(m_audioRateHz), 4096,
                TxVoiceProcessor::kVoiceSrcTransitionBandPercent);
        }
        const QByteArray out =
            m_txResampler->process(mono.data(), static_cast<int>(mono.size()));
        if (out.isEmpty())
            return;
        const auto* f = reinterpret_cast<const float*>(out.constData());
        mono.assign(f, f + out.size() / static_cast<int>(sizeof(float)));
    }

    appendAx25PostResampleCapture(mono);
    m_session->sendAudio(mono, context);
}

// Transmit-audio admission gate for the seam feed, the TUNE tone producer and
// the finite-stream barrier. Inside the bounded confirmation window the PTT
// intent decides (so overs are not head-clipped by a CI-V round trip, and audio
// stays out of a queue setKeying(false) just flushed); outside it the radio's
// confirmed m_keyed decides, failing closed on an unconfirmed key-on.
bool IcomCivBackend::txAudioGateOpen() const
{
    if (m_pendingPttIntent && nowMs() < m_pendingPttUntilMs) {
        return *m_pendingPttIntent;
    }
    return m_keyed;
}

int IcomCivBackend::finishTxAudio(const TxCoordinator::Context& context)
{
    if (!context.permitsDispatch(TxCoordinator::monotonicMs())
        || !m_txAudioContext.sameContext(context)) {
        return 0;
    }
    if (!m_session || !m_connected || !txAudioGateOpen() || m_tuning) {
        if (m_txResampler) {
            m_txResampler->reset();
        }
        return 0;
    }

    // r8brain holds one group delay of real samples (~70 ms for 24->48 kHz,
    // enough to hide an AX.25 FCS and postamble). Drain it while PTT is still
    // confirmed, then pad the last 20 ms packetizer frame with silence so the
    // unkey flush drops nothing. Padding is unconditional: a non-resampled
    // producer's final partial frame would be lost the same way.
    int drainedSamples = 0;
    if (m_txResampler) {
        const QByteArray tail = m_txResampler->drain();
        if (!tail.isEmpty()) {
            const auto* samples = reinterpret_cast<const float*>(tail.constData());
            const std::span<const float> mono(
                samples, static_cast<std::size_t>(tail.size() / sizeof(float)));
            appendAx25PostResampleCapture(mono);
            m_session->sendAudio(mono, context);
            drainedSamples = tail.size() / static_cast<int>(sizeof(float));
        }
    }
    const std::size_t paddedBytes = m_session->padTxAudioToFrame(context);
    // What is actually still queued, host plus radio — not the packetizer's
    // worst case. After padding, a normal packet holds a single 20 ms frame.
    const int drainMs = m_session->txAudioDrainMs();
    qCInfo(lcIcomTx) << "Icom finite TX audio drained"
                     << drainedSamples
                     << "samples; packetizer silence padding"
                     << paddedBytes << "bytes; drain budget" << drainMs << "ms";
    return drainMs;
}

void IcomCivBackend::onTuneAudioTick()
{
    if (!m_tuning || !txAudioGateOpen() || !m_session || !m_connected) {
        return;
    }

    queueTuneAudioFrame();
}

void IcomCivBackend::queueTuneAudioFrame()
{
    const TxCoordinator::Context context = m_tuneContext;
    if (!m_session || !m_connected || !context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }

    const int samples = m_audioRateHz * kTuneToneFrameMs / 1000;
    std::vector<float> mono(static_cast<std::size_t>(samples));
    const double step = 2.0 * M_PI * kTuneToneHz / static_cast<double>(m_audioRateHz);
    for (float& sample : mono) {
        sample = kTuneToneAmplitude * static_cast<float>(std::sin(m_tunePhase));
        m_tunePhase += step;
        if (m_tunePhase > 2.0 * M_PI) {
            m_tunePhase -= 2.0 * M_PI;
        }
    }
    m_session->sendAudio(mono, context);
}

int IcomCivBackend::stopTuneProducer()
{
    m_tuneTimer->stop();
    if (!m_tuning) {
        return -1;
    }

    const bool wasTuning = m_tuning;
    m_tuning = false;
    m_civScheduler.setTxActive(m_keyed);
    updateSessionTxLowLatencyMode();
    if (wasTuning && !m_monitorConfirmedOff) {
        m_txSpeakerMuteUntilMs = std::max(m_txSpeakerMuteUntilMs, nowMs() + kTxMoniTailMs);
    }
    m_tuneOperation = {};
    refreshAntennaReplayPermits(nowMs());
    const int restore = m_preTuneTxPowerPercent;
    m_preTuneTxPowerPercent = -1;
    return restore;
}

// ---------------------------------------------------------------------------
// Intents DOWN
// ---------------------------------------------------------------------------

std::string IcomCivBackend::semanticKey(std::span<const std::uint8_t> frame) const
{
    const std::optional<CivFrame> parsed = parseFrame(frame);
    if (!parsed) {
        return {};
    }
    if (hasDualReceivers() && isReceiverAntennaCommand(*parsed)) {
        return "receiver." + std::to_string(parsed->sub) + ".antenna";
    }
    if (hasDualReceivers() && parsed->hasSub
        && (parsed->cmd == 0x25 || parsed->cmd == 0x26 || parsed->cmd == 0x29)) {
        std::string key = "receiver." + std::to_string(parsed->sub)
            + "." + std::to_string(parsed->cmd);
        if (parsed->cmd == 0x29 && !parsed->data.empty()) {
            const std::size_t prefixLen = commandHasSubcommand(parsed->data[0])
                ? std::min<std::size_t>(2, parsed->data.size())
                : std::size_t{1};
            for (const std::uint8_t b : std::span<const std::uint8_t>(parsed->data).first(prefixLen)) {
                key += "." + std::to_string(b);
                if (key.size() > 50) { break; }
            }
        }
        return key;
    }
    if (hasDualReceivers() && parsed->cmd == cmd::kScope && parsed->hasSub
        && !parsed->data.empty()) {
        std::string key = "scope." + std::to_string(parsed->sub) + "."
            + std::to_string(parsed->data.front());
        if (parsed->sub == scope::kFixedEdge && parsed->data.size() >= 2) {
            key += "." + std::to_string(parsed->data[1]);
        }
        return key;
    }
    if (hasSelectedBandDualwatch() && parsed->cmd == 0x25 && parsed->sub == vfoMode::kSelected) {
        return "frequency";
    }
    if (hasSelectedBandDualwatch() && parsed->cmd == cmd::kScope && parsed->sub == scope::kMainSub) {
        return "scope.source";
    }
    switch (parsed->cmd) {
    case cmd::kRxAntenna:
        return "rx.antenna";
    case cmd::kSetFreqTrx:
    case cmd::kReadFreq:
    case cmd::kSetFreq:
        return "frequency";
    case cmd::kSetModeTrx:
    case cmd::kReadMode:
    case cmd::kSetMode:
    case cmd::kVfoMode:
        return "mode";
    case cmd::kReadRepeaterOffset:
    case cmd::kSetRepeaterOffset:
        // Read and write use different opcodes but own one state value. Sharing
        // a generation prevents an older poll from winning after an operator
        // changes the offset.
        return "repeater.offset";
    default:
        break;
    }
    if (parsed->cmd == cmd::kControl && parsed->hasSub) {
        if (parsed->sub == control::kPtt) {
            return "ptt";
        }
        if (parsed->sub == control::kTuner) {
            return "tuner";
        }
        if (parsed->sub == control::kXfc) {
            return "xfc";
        }
    }
    std::string key = "civ." + std::to_string(parsed->cmd);
    if (parsed->hasSub) {
        key += "." + std::to_string(parsed->sub);
    }
    // SET-menu reads share 1A 05 but name their leaf in the first two data
    // bytes.  Keep the leaves separate so one startup query cannot coalesce a
    // different setting merely because their outer command matches.
    if (parsed->cmd == cmd::kSetting && parsed->hasSub && parsed->data.size() >= 2) {
        key += "." + std::to_string(parsed->data[0]);
        key += "." + std::to_string(parsed->data[1]);
    }
    return key;
}

std::optional<std::vector<std::uint8_t>>
IcomCivBackend::confirmationFor(std::span<const std::uint8_t> frame) const
{
    const std::optional<CivFrame> parsed = parseFrame(frame);
    if (!parsed || parsed->data.empty()) {
        return std::nullopt;
    }
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    if (hasSelectedBandDualwatch() && parsed->hasSub
        && (parsed->cmd == 0x25 || (parsed->cmd == cmd::kScope && parsed->sub == scope::kMainSub))) {
        return buildFrameSub(addr, parsed->cmd, parsed->sub);
    }
    if (hasSelectedBandDualwatch() && parsed->cmd == cmd::kScope
        && parsed->sub == scope::kReference && parsed->data.size() == 4) {
        return buildFrameSub(addr, cmd::kScope, scope::kReference,
                             std::span<const std::uint8_t>(parsed->data).first(1));
    }
    if (hasDualReceivers() && parsed->hasSub) {
        if (parsed->cmd == cmd::kVfoControl && parsed->sub == 0xc2) {
            return buildFrameSub(addr, cmd::kVfoControl, 0xc2);
        }
        if (parsed->cmd == 0x25 || parsed->cmd == 0x26) {
            return buildFrameSub(addr, parsed->cmd, parsed->sub);
        }
        if (isReceiverAntennaCommand(*parsed)) {
            return decodeReceiverAntenna(*parsed)
                ? std::optional(cmdReadReceiverAntenna(addr, parsed->sub)) : std::nullopt;
        }
        if (parsed->cmd == 0x29 && !parsed->data.empty()) {
            const std::size_t readLen = commandHasSubcommand(parsed->data[0]) ? 2 : 1;
            if (parsed->data.size() >= readLen) {
                return buildFrameSub(addr, 0x29, parsed->sub,
                    std::span<const std::uint8_t>(parsed->data).first(readLen));
            }
        }
        if (parsed->cmd == cmd::kScope && parsed->data.size() >= 2) {
            return buildFrameSub(addr, cmd::kScope, parsed->sub,
                std::span<const std::uint8_t>(parsed->data).first(parsed->sub == scope::kFixedEdge ? 2 : 1));
        }
    }
    switch (parsed->cmd) {
    case cmd::kRxAntenna:
        if (m_model && profileFor(*m_model).rxAntenna
            && profileFor(*m_model).rxAntenna->readbackAvailable) {
            return cmdReadRxAntenna(addr);
        }
        break;
    case cmd::kSetFreq:
        return cmdReadFrequency(addr);
    case cmd::kSetMode:
        return cmdReadMode(addr);
    case cmd::kSetRepeaterOffset:
        return cmdReadRepeaterOffset(addr);
    case cmd::kDuplex:
        return cmdReadRepeaterOffsetDirection(addr);
    case cmd::kTone:
        return repeaterToneConfirmationForWrite(addr, *parsed);
    case cmd::kVfoMode:
        return cmdReadVfoMode(addr);
    case cmd::kLevel:
    case cmd::kFunction:
    case cmd::kControl:
    case cmd::kTuneOffset:
        if (parsed->hasSub) {
            return buildFrameSub(addr, parsed->cmd, parsed->sub);
        }
        break;
    case cmd::kSetting:
        if (parsed->hasSub && parsed->sub == settingSub::kNtpAccess) {
            return cmdReadNtpAccessResult(addr);
        }
        if (parsed->hasSub && parsed->sub == settingSub::kMenu && parsed->data.size() >= 3) {
            const int item = decodeBcdByte(parsed->data[0]) * 100
                + decodeBcdByte(parsed->data[1]);
            return cmdReadSetting(addr, item);
        }
        // A WIDTH WRITE IS INTENT; the read is what makes it state. The radio
        // clamps a code the current mode does not reach — RTTY stops at 2.7 kHz
        // where SSB goes to 3.6 — and answers with what it took, so echoing the
        // requested width instead would draw a passband 900 Hz wider than the
        // one in circuit.
        if (parsed->hasSub && parsed->sub == settingSub::kFilterWidth) {
            return cmdReadFilterWidth(addr);
        }
        break;
    case cmd::kAttenuator:
        return cmdReadAttenuator(addr);
    default:
        break;
    }
    return std::nullopt;
}

void IcomCivBackend::queueRead(const std::vector<std::uint8_t>& frame,
                               const std::string& key,
                               IcomCivScheduler::Priority priority,
                               qint64 notBeforeMs,
                               std::vector<std::uint8_t> replyDataPrefix, bool coalesce)
{
    if (m_standbyPhase != StandbyPhase::Idle) { return; }
    const std::vector<std::uint8_t> wire = receiverCommand(frame);
    const std::optional<CivFrame> parsed = parseFrame(wire);
    if (!parsed || (hasSelectedBandDualwatch() && !selectedBandCommandAllowed(*parsed, false))) {
        return;
    }
    IcomCivScheduler::Request request;
    request.frame = wire;
    // A receiver-addressed (29-wrapped) read shares the generation of the
    // wrapped write sendUserCommand queues, so a newer write stales it.
    request.key = key.empty() || (wire != frame && key == semanticKey(frame))
        ? semanticKey(wire) : key;
    request.priority = priority;
    request.expectsReply = true;
    request.replyCmd = parsed->cmd;
    request.replyHasSub = parsed->hasSub;
    request.replySub = parsed->sub;
    if (parsed->cmd == cmd::kRxAntenna && !parsed->hasSub) {
        // The bare 12 query has no subcommand; its 12 00 00/01 reply does.
        // Retire the read on that reply instead of delaying the next control
        // until the timeout, while retaining the same semantic generation.
        request.replyHasSub = true;
        request.replySub = 0;
    }
    if (parsed->cmd == 0x29 || parsed->cmd == cmd::kScope
        || (hasDualReceivers() && parsed->cmd == cmd::kSetting && parsed->sub == settingSub::kMenu)
        || (hasSelectedBandDualwatch() && parsed->cmd == cmd::kSetting)) {
        replyDataPrefix = parsed->data;
    }
    request.replyDataPrefix = std::move(replyDataPrefix);
    request.coalesce = coalesce;
    request.isWrite = false;
    request.allowDuringTx = isTxPermittedRead(*parsed);
    request.notBeforeMs = notBeforeMs;
    m_civScheduler.enqueue(std::move(request), nowMs());
}

void IcomCivBackend::queueWrite(const std::vector<std::uint8_t>& frame,
                                const std::string& key,
                                IcomCivScheduler::Priority priority,
                                bool supersedes,
                                bool coalesce, const std::optional<TxCoordinator::Command>& command,
                                std::optional<int> requiredTxReceiver)
{
    if (m_standbyPhase != StandbyPhase::Idle) { return; }
    IcomCivScheduler::Request request;
    const auto parsed = parseFrame(frame);
    if (hasSelectedBandDualwatch() && (!parsed || !selectedBandCommandAllowed(*parsed, true))) {
        return;
    }
    request.frame = frame;
    request.key = key.empty() ? semanticKey(frame) : key;
    request.priority = priority;
    request.expectsReply = true;
    request.acceptsGenericReply = true;
    request.isWrite = true;
    const QString stateKey = QString::fromStdString(request.key);
    if (stateKey == QLatin1String("mode") || stateKey == QLatin1String("frequency")
        || (parsed && parsed->cmd == 0x07)) { // Official CI-V: VFO select/exchange.
        ++m_stateContext;
    }
    for (const auto& tracked : kTrackedStateFields) {
        if (stateKey == QLatin1String(tracked.key)) {
            m_confirmedState[stateKey].pending = true;
            break;
        }
    }
    request.supersedes = supersedes;
    request.coalesce = coalesce;
    request.txCommand = command;
    request.requiredTxReceiver = requiredTxReceiver;
    m_civScheduler.enqueue(std::move(request), nowMs());
}

void IcomCivBackend::queueEmergencyWriteNoReply(const std::vector<std::uint8_t>& frame,
                                                const std::string& key)
{
    if (hasSelectedBandDualwatch()) { return; }
    IcomCivScheduler::Request request;
    request.frame = frame;
    request.key = key.empty() ? semanticKey(frame) : key;
    request.priority = IcomCivScheduler::Priority::Emergency;
    request.isWrite = true;
    request.supersedes = true;
    request.coalesce = false;
    m_civScheduler.enqueue(std::move(request), nowMs());
}

void IcomCivBackend::pumpCiv(qint64 nowMs)
{
    if (!m_session || !m_connected) {
        refreshAntennaReplayPermits(nowMs);
        serviceSchedulerWaiters(nowMs);
        return;
    }
    const bool antennaRouting = profileFor(*m_model).antennaRouting.has_value();
    if (antennaRouting) {
        const bool receiveConfirmed = antennaWritesAllowed(nowMs);
        m_civScheduler.invalidateMatching([this, receiveConfirmed](const IcomCivScheduler::Request& request) {
            return request.key.ends_with(".antenna")
                && (!receiveConfirmed || !antennaReceiverAllowed(request.requiredTxReceiver))
                && (request.acceptsGenericReply
                    || request.priority == IcomCivScheduler::Priority::Operator);
        });
        refreshAntennaReplayPermits(nowMs);
    }
    constexpr int kMaxDispatchBurst = 8;
    for (int count = 0; count < kMaxDispatchBurst; ++count) {
        const std::optional<IcomCivScheduler::Dispatch> dispatch = m_civScheduler.takeNext(nowMs);
        if (!dispatch) {
            break;
        }
        const auto consumed = qScopeGuard([command = dispatch->txCommand] {
            if (command) {
                command->completion.finish();
            }
        });
        // ROUTINE = the high-rate loops only.  `>= Ptt` also swept up Control and
        // Maintenance, which hid the startup snapshot and the scope on/output
        // writes from the default `civ trace` — the frames behind the documented
        // number-one "black panadapter" cause. Before the scheduler every outbound
        // frame was shown; keep it that way for everything but the pollers.
        const bool routineDispatch = dispatch->priority == IcomCivScheduler::Priority::Ptt
            || dispatch->priority == IcomCivScheduler::Priority::ActiveMeter;
        traceCiv(/*outbound=*/true, dispatch->frame, routineDispatch);
        if (dispatch->supersedes) {
            if (dispatch->frame.size() > 5) {
                noteControlSent(dispatch->frame[4], dispatch->frame[5], true);
            } else if (dispatch->frame.size() > 4) {
                noteControlSent(dispatch->frame[4], 0, false);
            }
        }
        if (dispatch->frame.size() > 4) {
            QString hex;
            for (std::size_t i = 4; i + 1 < dispatch->frame.size(); ++i) {
                hex += QStringLiteral("%1 ").arg(dispatch->frame[i], 2, 16, QLatin1Char('0'));
            }
            m_lastOutboundCiv = hex.trimmed();
            m_lastOutboundCivKey = QString::fromStdString(dispatch->key);
            m_lastOutboundCivAtMs = nowMs;
        }
        if (!m_lanOutputReadStartedAt && m_lanOutput < 0 && hasDualReceivers()
            && dispatch->frame == cmdReadSetting(m_session->civAddress(), profileFor(*m_model).dualReceiver->lanOutputItem)) {
            m_lanOutputReadStartedAt = nowMs;
        }
        std::function<bool()> replayAllowed;
        if (antennaRouting && dispatch->supersedes && dispatch->key.ends_with(".antenna")) {
            const auto* write = m_civScheduler.replayableWrite(dispatch->sequence, nowMs);
            const std::optional<int> requiredTxReceiver = write ? write->requiredTxReceiver : std::nullopt;
            const bool initiallyAllowed = write != nullptr && antennaWritesAllowed(nowMs)
                && antennaReceiverAllowed(requiredTxReceiver);
            auto permit = std::make_shared<std::atomic<bool>>(initiallyAllowed);
            if (initiallyAllowed) {
                m_antennaReplayPermits.push_back(
                    AntennaReplayPermit{dispatch->sequence, requiredTxReceiver, permit});
            }
            const qint64 deadlineMonoMs = TxCoordinator::monotonicMs() + m_civScheduler.readTimeoutMs();
            replayAllowed = [permit = std::move(permit), deadlineMonoMs]() {
                return permit->load(std::memory_order_acquire)
                    && TxCoordinator::monotonicMs() < deadlineMonoMs;
            };
        }
        m_session->sendCiv(dispatch->frame, dispatch->txCommand, std::move(replayAllowed));
        if (dispatch->key == "scope.edgewin") {
            // The hold and the blank-sweep drop run from the wire, not the queue:
            // behind a memory recall's writes an edge write can wait seconds.
            m_scopeEdgeHoldUntilMs = nowMs + kScopeEdgeHoldMs;
            m_scopeBlankSweepUntilMs = nowMs + kScopeBlankSweepMs;
        } else if (hasDualReceivers() && dispatch->supersedes
                   && dispatch->frame.size() > 6 && dispatch->frame[4] == cmd::kScope
                   && dispatch->frame[5] == scope::kFixedEdge) {
            for (auto& state : m_receivers) {
                state.blankSweepUntilMs = nowMs + kScopeBlankSweepMs;
            }
        }
    }
    if (m_memoryRefreshActive) {
        processMemoryRefreshRetries();
        if (m_memoryRefreshActive && !m_civScheduler.idle()) {
            // Dispatch any freshly re-queued retry slot immediately if ready.
            if (const auto retryDispatch = m_civScheduler.takeNext(nowMs)) {
                traceCiv(true, retryDispatch->frame, false);
                m_session->sendCiv(retryDispatch->frame, retryDispatch->txCommand, {});
            }
        }
    }
    if (m_connectHydrating && (m_civScheduler.idle() || nowMs >= m_connectHydrateUntilMs)) {
        m_connectHydrating = false;
        updateReadPipelineWidth();
    }
    if (m_civPaceTimer) {
        const std::int64_t nextDelay = m_civScheduler.nextDispatchDelayMs(nowMs);
        if (nextDelay > 0) {
            m_civPaceTimer->start(static_cast<int>(nextDelay));
        } else {
            m_civPaceTimer->stop();
        }
    }
    serviceSchedulerWaiters(nowMs);
}

void IcomCivBackend::confirmState(const QString& key, const QVariant& value,
                                  bool accepted)
{
    // Called after onCivFrame's stale-generation and PTT-intent rejections;
    // ACKs, setters and "seen" counters never confirm. `accepted` means "not
    // superseded" (Unmatched replies are authoritative). Only a stale PTT frame
    // that agrees with a pending intent arrives with accepted=false; it is still
    // radio truth, so it is recorded and `stateFreshness` exports it (#5516).
    // `pending` has no timer because every tracked key is re-polled
    // (confirmationFor() after writes; onLinkTick() for frequency/mode, AGC,
    // RF power, PTT). Squelch is the exception (see kTrackedStateFields); a
    // removed poll would need an expiry here.
    const auto previous = m_confirmedState.constFind(key);
    if ((key == QLatin1String("frequency") || key == QLatin1String("mode"))
        && previous != m_confirmedState.cend() && previous->value != value) {
        ++m_stateContext;
    }
    m_confirmedState[key] = {value, nowMs(), m_sessionGeneration, m_stateContext,
                             false, accepted};
}

QVariantMap IcomCivBackend::stateFreshness(bool withValues) const
{
    // Diagnostic budget, not a change to polling or a transmit permission.
    constexpr qint64 kFreshMs = 5000;
    QVariantMap fields;
    bool ready = m_connected && m_civReported != 0 && !m_civAmbiguous;
    for (const auto& tracked : kTrackedStateFields) {
        const QString key = QString::fromLatin1(tracked.key);
        if (hasSelectedBandDualwatch() && key != QLatin1String("frequency")
            && key != QLatin1String("mode") && key != QLatin1String("ptt")) {
            continue;
        }
        const auto it = m_confirmedState.constFind(key);
        const bool known = it != m_confirmedState.cend() && it->value.isValid();
        const qint64 age = known ? std::max<qint64>(0, nowMs() - it->atMs) : -1;
        const bool current = known && m_connected && it->session == m_sessionGeneration
            && it->context == m_stateContext;
        // `pending` IS ITS OWN AXIS, not the top of the ladder. Ranking it above
        // every other branch meant an outstanding write hid the real state:
        // squelch is the one tracked key nothing re-polls outside the MK2
        // profile, so a `civ.20.3` write whose confirmation read was lost to a
        // timeout or a scheduler reset reported `pending` for the rest of the
        // session and never aged to `stale` — the opposite of what
        // docs/automation-bridge.md promises (#5516 review).
        const bool pending = it != m_confirmedState.cend() && it->pending;
        const QString status = !known ? QStringLiteral("never-confirmed")
            : !current ? QStringLiteral("previous-context")
            : age > kFreshMs ? QStringLiteral("stale") : QStringLiteral("confirmed");
        if (tracked.gatesReadiness) {
            // A write in flight still withholds readiness: intent is not
            // evidence. That part of the old ladder was right.
            ready = ready && !pending && status == QLatin1String("confirmed");
        }
        fields.insert(QString::fromLatin1(tracked.label), QVariantMap{
            {QStringLiteral("status"), status}, {QStringLiteral("ageMs"), age},
            // Omitted, not nulled, when values are suppressed: a null would be
            // indistinguishable from a field that has no confirmed value.
            {QStringLiteral("value"),
             withValues && known ? it->value : QVariant()},
            {QStringLiteral("valuesRedacted"), !withValues},
            {QStringLiteral("pending"), pending},
            // Whether the confirming frame was an ACCEPTED observation. Always
            // true except on the one PTT path that can record a Stale frame;
            // an unkey proof must require it.
            {QStringLiteral("accepted"),
             it != m_confirmedState.cend() && it->accepted},
            // Say which fields the roll-up actually depends on, so a reader
            // never has to infer it from a table that may change.
            {QStringLiteral("gatesReadiness"), tracked.gatesReadiness},
            {QStringLiteral("semanticKey"), QString::fromLatin1(tracked.key)}});
    }
    return {{QStringLiteral("backendInstanceId"), m_diagnosticInstanceId},
        {QStringLiteral("transportConnected"), m_connected},
        {QStringLiteral("identified"), m_civReported != 0 && !m_civAmbiguous},
        {QStringLiteral("trackedStateReady"), ready},
        {QStringLiteral("freshnessBudgetMs"), kFreshMs},
        {QStringLiteral("sessionGeneration"), QVariant::fromValue<qulonglong>(m_sessionGeneration)},
        {QStringLiteral("contextGeneration"), QVariant::fromValue<qulonglong>(m_stateContext)},
        {QStringLiteral("fields"), fields},
        {QStringLiteral("limitation"), QStringLiteral(
            "Selected-VFO receive publications only; untracked fields have no freshness claim. "
            "CI-V has no transaction IDs; delayed unsolicited replies cannot be correlated to physical intent. "
            "Readiness is diagnostic, not TX authorization.")}};
}

QVariantMap IcomCivBackend::schedulerDiagnostics(std::size_t traceLimit,
                                                bool withValues) const
{
    const IcomCivScheduler::Stats stats = m_civScheduler.stats();
    QVariantMap out;
    out.insert(QStringLiteral("backendInstanceId"), m_diagnosticInstanceId);
    out.insert(QStringLiteral("stateFreshness"), stateFreshness(withValues));
    // Callers that already publish their own trace (incidentSnapshot) or that
    // only need the freshness block pass a shallow limit. Only the explicit
    // `civ scheduler` verb asks for the full ring.
    const QVariantList trace = schedulerTransactionTrace(traceLimit);
    out.insert(QStringLiteral("transactions"), trace);
    // THE ENDPOINTS DESCRIBE THE ROWS RETURNED, not the whole ring. Taking them
    // from the ring instead meant a truncated reply — `freshness`, which the TX
    // harness polls on its unkey loop, and incidentSnapshot, both of which pass
    // 0 — still advertised all 128 event IDs. A collector following the rule
    // this repo documents (dedupe on backendInstanceId+eventId; read a jump as
    // an evidence gap) would then mark events covered on the strength of a
    // reply that deliberately omitted them (#5516 review).
    const auto endpointId = [](const QVariant& row) {
        return row.toMap().value(QStringLiteral("eventId")).toULongLong();
    };
    out.insert(QStringLiteral("firstRetainedEventId"),
        QVariant::fromValue<qulonglong>(trace.isEmpty() ? 0 : endpointId(trace.front())));
    out.insert(QStringLiteral("lastRetainedEventId"),
        QVariant::fromValue<qulonglong>(trace.isEmpty() ? 0 : endpointId(trace.back())));
    out.insert(QStringLiteral("idle"), m_civScheduler.idle());
    out.insert(QStringLiteral("slotMs"), IcomCivScheduler::kSlotMs);
    out.insert(QStringLiteral("readTimeoutMs"), stats.readTimeoutMs);
    out.insert(QStringLiteral("queueDepth"), static_cast<qulonglong>(stats.queueDepth));
    out.insert(QStringLiteral("readInFlight"), stats.readInFlight);
    out.insert(QStringLiteral("inFlightCount"), static_cast<qulonglong>(stats.inFlightCount));
    out.insert(QStringLiteral("inFlightKey"), QString::fromStdString(stats.inFlightKey));
    out.insert(QStringLiteral("refusals"), static_cast<qulonglong>(stats.refusals));
    out.insert(QStringLiteral("txDeferredRequeues"),
               static_cast<qulonglong>(stats.txDeferredRequeues));
    out.insert(QStringLiteral("queued"), static_cast<qulonglong>(stats.queued));
    out.insert(QStringLiteral("dispatched"), static_cast<qulonglong>(stats.dispatched));
    out.insert(QStringLiteral("coalesced"), static_cast<qulonglong>(stats.coalesced));
    out.insert(QStringLiteral("replies"), static_cast<qulonglong>(stats.replies));
    out.insert(QStringLiteral("staleReplies"), static_cast<qulonglong>(stats.staleReplies));
    out.insert(QStringLiteral("lateReplies"), static_cast<qulonglong>(stats.lateReplies));
    out.insert(QStringLiteral("unmatchedFrames"),
               static_cast<qulonglong>(stats.unmatchedFrames));
    out.insert(QStringLiteral("timeouts"), static_cast<qulonglong>(stats.timeouts));
    out.insert(QStringLiteral("responseSamples"),
               static_cast<qulonglong>(stats.responseSamples));
    out.insert(QStringLiteral("lastResponseMs"),
               static_cast<qlonglong>(stats.lastResponseMs));
    out.insert(QStringLiteral("maxResponseMs"),
               static_cast<qlonglong>(stats.maxResponseMs));
    out.insert(QStringLiteral("averageResponseMs"),
               stats.responseSamples > 0
                   ? static_cast<double>(stats.totalResponseMs)
                         / static_cast<double>(stats.responseSamples)
                   : -1.0);
    out.insert(QStringLiteral("lastResponseAgeMs"),
               stats.lastResponseAtMs > 0
                   ? std::max<qint64>(0, nowMs() - stats.lastResponseAtMs) : -1);
    out.insert(QStringLiteral("lastCompletedKey"),
               QString::fromStdString(stats.lastCompletedKey));
    out.insert(QStringLiteral("lastTimeoutKey"),
               QString::fromStdString(stats.lastTimeoutKey));
    out.insert(QStringLiteral("cancelledRequests"),
               static_cast<qulonglong>(m_schedulerCancelledRequests));
    out.insert(QStringLiteral("failedRequests"),
               static_cast<qulonglong>(m_schedulerFailedRequests));
    out.insert(QStringLiteral("pendingPttIntent"), m_pendingPttIntent.has_value());
    if (m_pendingPttIntent) {
        out.insert(QStringLiteral("pttIntent"), *m_pendingPttIntent);
        // REMAINING, not a deadline. The backend's clock is monotonic since
        // construction, so the absolute value means nothing to a consumer;
        // "how much longer can this suppress a contradictory report" is the
        // question anyone reads this field to answer.
        out.insert(QStringLiteral("pttIntentRemainingMs"),
                   std::max<qint64>(0, m_pendingPttUntilMs - nowMs()));
    }
    return out;
}

QVariantList IcomCivBackend::schedulerTransactionTrace(std::size_t limit) const
{
    QVariantList out;
    const auto& events = m_civScheduler.recentTransactions();
    const std::size_t begin = events.size() > limit ? events.size() - limit : 0;
    const qint64 now = nowMs();
    for (std::size_t i = begin; i < events.size(); ++i) {
        const IcomCivScheduler::TransactionEvent& event = events[i];
        QVariantMap row;
        row.insert(QStringLiteral("eventId"), QVariant::fromValue<qulonglong>(event.eventId));
        row.insert(QStringLiteral("key"), QString::fromStdString(event.key));
        row.insert(QStringLiteral("priority"), priorityName(event.priority));
        row.insert(QStringLiteral("generation"),
                   QVariant::fromValue<qulonglong>(event.generation));
        row.insert(QStringLiteral("completion"), completionName(event.completion));
        row.insert(QStringLiteral("ageMs"),
                   std::max<qint64>(0, now - event.completedAtMs));
        row.insert(QStringLiteral("queueWaitMs"),
                   static_cast<qlonglong>(event.queueWaitMs));
        row.insert(QStringLiteral("responseMs"),
                   static_cast<qlonglong>(event.responseMs));
        out.push_back(row);
    }
    return out;
}

QVariantMap IcomCivBackend::incidentSnapshot(const QString& kind,
                                             const QString& reason) const
{
    const qint64 now = nowMs();
    QVariantMap out;
    out.insert(QStringLiteral("schemaVersion"), 1);
    out.insert(QStringLiteral("kind"), kind);
    out.insert(QStringLiteral("reason"), reason);
    out.insert(QStringLiteral("capturedAtUtc"),
               QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    out.insert(QStringLiteral("connected"), m_connected);
    out.insert(QStringLiteral("sessionAgeMs"),
               m_connectedAtMs > 0 ? std::max<qint64>(0, now - m_connectedAtMs) : -1);
    out.insert(QStringLiteral("model"),
               QString::fromUtf8(m_model->name.data(),
                                 static_cast<int>(m_model->name.size())));
    out.insert(QStringLiteral("civAddress"),
               QStringLiteral("0x%1")
                   .arg(m_session ? m_session->civAddress() : m_model->civAddress,
                        2, 16, QLatin1Char('0')));

    QVariantMap commandPlane;
    commandPlane.insert(QStringLiteral("lastInboundAgeMs"),
                        m_lastInboundCivAtMs > 0
                            ? std::max<qint64>(0, now - m_lastInboundCivAtMs) : -1);
    commandPlane.insert(QStringLiteral("lastOutboundAgeMs"),
                        m_lastOutboundCivAtMs > 0
                            ? std::max<qint64>(0, now - m_lastOutboundCivAtMs) : -1);
    commandPlane.insert(QStringLiteral("lastOutboundKey"), m_lastOutboundCivKey);
    // `commandPlane.transactions` below is this snapshot's trace. Asking
    // schedulerDiagnostics() for a deep one too would ship the same events
    // twice, at two different truncations, with nothing saying which is
    // authoritative (#5516 review).
    //
    // AND WITHOUT FIELD VALUES: recordIncident() qCWarning-logs this snapshot
    // into the default application log, which is the file operators paste into
    // public support threads. Statuses and ages are the diagnostic; the
    // operator's dial frequency is not.
    commandPlane.insert(QStringLiteral("scheduler"),
                        schedulerDiagnostics(0, /*withValues=*/false));
    commandPlane.insert(QStringLiteral("transactions"), schedulerTransactionTrace());
    out.insert(QStringLiteral("commandPlane"), commandPlane);

    QVariantMap ptt;
    ptt.insert(QStringLiteral("publishedKeyed"), m_keyed);
    ptt.insert(QStringLiteral("pendingIntent"), m_pendingPttIntent.has_value());
    if (m_pendingPttIntent) {
        ptt.insert(QStringLiteral("intentKeyed"), *m_pendingPttIntent);
        ptt.insert(QStringLiteral("confirmationRemainingMs"),
                   std::max<qint64>(0, m_pendingPttUntilMs - now));
    }
    out.insert(QStringLiteral("ptt"), ptt);

    if (m_session) {
        out.insert(QStringLiteral("lease"), m_session->leaseDiagnostics());
        out.insert(QStringLiteral("transport"), m_session->transportDiagnostics());
    }
    return out;
}

void IcomCivBackend::recordIncident(const QString& kind, const QString& reason)
{
    QVariantMap snapshot = incidentSnapshot(kind, reason);
    snapshot.insert(QStringLiteral("sequence"),
                    QVariant::fromValue<qulonglong>(++m_incidentSequence));
    m_lastIncident = snapshot;
    qCWarning(lcIcomIncident).noquote()
        << "ICOM INCIDENT"
        << QJsonDocument::fromVariant(m_lastIncident).toJson(QJsonDocument::Compact);
}

void IcomCivBackend::serviceSchedulerWaiters(
    qint64 nowMs, std::optional<SchedulerWaiterOutcome> terminal,
    std::optional<QVariantMap> diagnosticSnapshot)
{
    // COLLECT, ERASE, THEN EMIT. extensionResult is a direct connection, so a
    // slot that registers another waiter would reallocate the vector under an
    // iterator we are still holding. Finishing all mutation first makes the
    // re-entrant case merely queue more work instead of corrupting the walk.
    std::vector<quint64> ready;
    for (auto it = m_schedulerWaiters.begin(); it != m_schedulerWaiters.end();) {
        if (!terminal && !m_civScheduler.idle() && nowMs < it->deadlineMs) {
            ++it;
            continue;
        }
        ready.push_back(it->requestId);
        it = m_schedulerWaiters.erase(it);
    }
    if (ready.empty())
        return;
    // NOT value_or: it evaluates its argument even when the optional is
    // engaged, so every terminateScheduler() call built a full diagnostics map
    // — freshness block and transaction trace — only to discard it.
    QVariantMap result = diagnosticSnapshot ? *diagnosticSnapshot
                                            : schedulerDiagnostics();
    SchedulerWaiterOutcome outcome = SchedulerWaiterOutcome::Completed;
    if (terminal) {
        outcome = *terminal;
    } else if (!m_civScheduler.idle()) {
        outcome = SchedulerWaiterOutcome::TimedOut;
    }
    const QString outcomeName = outcome == SchedulerWaiterOutcome::Completed
        ? QStringLiteral("completed")
        : outcome == SchedulerWaiterOutcome::TimedOut
            ? QStringLiteral("timed-out")
            : outcome == SchedulerWaiterOutcome::Failed
                ? QStringLiteral("failed") : QStringLiteral("cancelled");
    result.insert(QStringLiteral("outcome"), outcomeName);
    result.insert(QStringLiteral("timedOut"), outcome == SchedulerWaiterOutcome::TimedOut);
    result.insert(QStringLiteral("failed"), outcome == SchedulerWaiterOutcome::Failed);
    result.insert(QStringLiteral("cancelled"), outcome == SchedulerWaiterOutcome::Cancelled);
    for (quint64 requestId : ready)
        emit extensionResult(requestId, result);
}

void IcomCivBackend::terminateScheduler(
    IcomCivScheduler::TerminalOutcome requestOutcome,
    SchedulerWaiterOutcome waiterOutcome)
{
    // Snapshot first, reset second, emit last. extensionResult is a direct
    // connection: emitting before reset let a re-entrant observer queue fresh
    // work that the following reset silently erased.
    QVariantMap diagnostics = schedulerDiagnostics();
    const IcomCivScheduler::ResetResult terminal =
        m_civScheduler.reset(requestOutcome);
    refreshAntennaReplayPermits(nowMs());
    const quint64 requestCount = static_cast<quint64>(terminal.requests.size());
    if (requestOutcome == IcomCivScheduler::TerminalOutcome::Failed) {
        m_schedulerFailedRequests += requestCount;
    } else {
        m_schedulerCancelledRequests += requestCount;
    }
    diagnostics.insert(QStringLiteral("cancelledRequests"),
                       static_cast<qulonglong>(m_schedulerCancelledRequests));
    diagnostics.insert(QStringLiteral("failedRequests"),
                       static_cast<qulonglong>(m_schedulerFailedRequests));
    m_schedulerTimeoutsReported = 0;
    serviceSchedulerWaiters(nowMs(), waiterOutcome, diagnostics);
}

void IcomCivBackend::sendUserCommand(const std::vector<std::uint8_t>& frame,
                                    const std::optional<TxCoordinator::Command>& command,
                                    std::optional<int> requiredTxReceiver)
{
    if (m_dualRestoring) { return; }
    const std::vector<std::uint8_t> wire = receiverCommand(frame);
    if (wire != frame) {
        sendUserCommand(wire, command, requiredTxReceiver);
        return;
    }

    if (command && !command->permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_session || !m_connected)
        return;
    const qint64 now = nowMs();
    if (m_connectHydrating) {
        m_connectHydrating = false;
        updateReadPipelineWidth();
    }
    m_civScheduler.setInteractiveQuietUntil(now, kInteractiveQuietWindowMs);
    const std::string key = semanticKey(frame);
    const std::optional<CivFrame> parsed = parseFrame(frame);
    if (parsed) {
        noteControlScheduled(parsed->cmd, parsed->sub, parsed->hasSub);
    }
    const bool isPttCommand = parsed && parsed->cmd == cmd::kControl
        && parsed->hasSub && parsed->sub == control::kPtt
        && !parsed->data.empty();
    const bool failSafeUnkey = isPttCommand && parsed->data.front() == 0;
    const bool isPttKeyOn = isPttCommand && parsed->data.front() != 0;
    if (!isPttKeyOn) {
        m_meters.noteUserCommand(now);
    }
    queueWrite(frame, key, failSafeUnkey ? IcomCivScheduler::Priority::Emergency
                                        : IcomCivScheduler::Priority::Operator,
               true, true, command, requiredTxReceiver);
    if (const auto confirmation = confirmationFor(frame)) {
        // Queue immediate confirmation read: the write's semantic generation
        // already rejects any older read on the wire, and delayed repeater
        // registers get a bounded follow-up read when the model requires it.
        queueRead(*confirmation, key, IcomCivScheduler::Priority::Operator, now);
        if (m_model && parsed) {
            const IcomModelProfile& profile = profileFor(*m_model);
            const bool isDelayedRepeaterWrite = profile.needsDelayedRepeaterReadback
                && (parsed->cmd == cmd::kSetRepeaterOffset
                    || (parsed->cmd == cmd::kTone && parsed->hasSub
                        && (parsed->sub == repeaterTone::kTxCtcss
                            || parsed->sub == repeaterTone::kRxCtcss)));
            if (isDelayedRepeaterWrite) {
                queueRead(*confirmation, key, IcomCivScheduler::Priority::Control,
                          now + profile.delayedRepeaterReadbackMs, {}, false);
            }
        }
    }
    pumpCiv(now);
}

// Re-assert the radio's real VFO one event-loop turn from now, after SliceModel
// has announced the operator's request (same ordering contract as
// setSliceMode()). m_frequencyHz is read at fire time so a 03 reply in the gap
// wins, and a newer tune (m_tuneEpoch changed) cancels the restore.
void IcomCivBackend::scheduleFrequencyRestore()
{
    const std::uint64_t epoch = m_tuneEpoch;
    QTimer::singleShot(0, this, [this, epoch] {
        if (epoch != m_tuneEpoch || m_frequencyHz == 0) {
            return;
        }
        SliceDelta delta;
        delta.frequency = static_cast<double>(m_frequencyHz) / 1.0e6;
        emit sliceChanged(sliceId(), delta);
    });
}

void IcomCivBackend::setSliceFrequency(int receiver, double hz)
{
    if (hasDualReceivers()) {
        if (!m_session || !m_connected || receiver < 0 || receiver > 1 || !std::isfinite(hz)
            || hz < m_model->tuningMinHz || hz > m_model->tuningMaxHz) { return; }
        m_receivers[receiver].commandedFrequencyHz = static_cast<std::uint64_t>(std::llround(hz));
        sendUserCommand(buildFrameSub(m_session->civAddress(), 0x25,
            static_cast<std::uint8_t>(receiver), encodeFreq(*m_receivers[receiver].commandedFrequencyHz)));
        return;
    }
    if (hasSelectedBandDualwatch()) {
        if (receiver != 0) { return; }
        if (m_confirmedScopeSource != 0) {
            scheduleFrequencyRestore();
            emit configurationWarning(QStringLiteral("Select the MAIN scope before tuning the MAIN receiver."));
            return;
        }
    }
    if (!std::isfinite(hz) || hz <= 0.0
        || hz > static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
        return;
    }
    const std::uint64_t roundedHz = static_cast<std::uint64_t>(std::llround(hz));
    // Every operator tune opens a new epoch: any frequency re-assert still
    // deferred from an earlier refusal now belongs to a request the operator
    // has already moved past, and must not fire on top of this one.
    ++m_tuneEpoch;
    // Only a model that DECLARES discontinuous bands gets this gate. Every
    // other Icom keeps its existing command path — an empty table is the
    // predicate, so the day another model's holes are documented, this site
    // and setPanCenter() below light up together rather than one at a time.
    if (!bandsFor(*m_model).empty() && !supportsFrequency(*m_model, roundedHz)) {
        emit configurationWarning(
            tr("%1 cannot tune %2 MHz; the request is outside its supported bands")
                .arg(QString::fromUtf8(m_model->name.data(),
                                       static_cast<int>(m_model->name.size())))
                .arg(hz / 1.0e6, 0, 'f', 6));
        // There is no radio-authoritative value to restore until the first
        // frequency reply arrives. Refuse the command, but do not replace the
        // optimistic display with the construction default of 0 MHz.
        if (m_frequencyHz == 0) {
            return;
        }
        // SliceModel has already accepted and announced the operator's request
        // by the time this seam verb runs. Re-assert the radio's actual VFO on
        // the next event-loop turn, after that optimistic announcement, so a
        // refused gap tune cannot leave the display claiming a frequency the
        // radio never entered. Same ordering contract as setSliceMode().
        scheduleFrequencyRestore();
        return;
    }
    noteCommandedTune(roundedHz);
    const std::uint8_t address = m_session ? m_session->civAddress() : 0xA4;
    sendUserCommand(hasSelectedBandDualwatch()
        ? buildFrameSub(address, 0x25, vfoMode::kSelected, encodeFreq(roundedHz))
        : cmdSetFrequency(address, roundedHz));
}

// AllowRecenter (a CAT or TCI tune outside the span) re-centres the window like
// Go To Frequency; in SCROLL-F the radio would only page to it.
void IcomCivBackend::requestSliceTune(int sliceId, const SliceTuneRequest& request)
{
    setSliceFrequency(sliceId, request.frequencyHz);
    if (hasSelectedBandDualwatch() && (sliceId != 0 || m_confirmedScopeSource != 0)) { return; }
    if (hasDualReceivers()) {
        if (sliceId >= 0 && sliceId < 2 && request.panIntent == SliceTuneRequest::PanIntent::AllowRecenter) {
            const auto& state = m_receivers[sliceId];
            if (state.scopeMode != ScopeMode::Centre && state.spanHz > 0
                && std::abs(request.frequencyHz - state.centerHz) > state.spanHz) {
                requestDualScopeWindow(sliceId, request.frequencyHz, state.spanHz * 2.0);
            }
        }
        return;
    }
    if (request.panIntent != SliceTuneRequest::PanIntent::AllowRecenter
        || !scopeWindowIsEdgeDriven() || !std::isfinite(request.frequencyHz)
        || request.frequencyHz <= 0.0) {
        return;
    }
    const auto shown = scopeShownWindow();
    const auto range = scopeEdgeRangeAt(static_cast<std::uint64_t>(std::llround(request.frequencyHz)));
    if (shown && range) {
        requestScopeEdgeWindow(request.frequencyHz,
                               static_cast<double>(shown->upperHz - shown->lowerHz),
                               "tune recentre", range);
    }
}

void IcomCivBackend::setSliceMode(int receiver, const QString& mode)
{
    if (hasDualReceivers()) {
        if (receiver < 0 || receiver > 1) { return; }
        bool data = false;
        const auto civ = modeFromNeutral(mode.toStdString(), data);
        if (!civ || std::ranges::find(modeListFor(*m_model), mode.toStdString())
                == modeListFor(*m_model).end()) { return; }
        const ReceiverState& state = m_receivers[receiver];
        writeDualMode(receiver, *civ, data ? std::max<std::uint8_t>(1, state.data) : 0, state.filter);
        return;
    }
    if (hasSelectedBandDualwatch()) {
        if (receiver == 0) {
            bool data = false;
            const auto civ = modeFromNeutral(mode.toStdString(), data);
            const auto modes = modeListFor(*m_model);
            if (civ && std::ranges::find(modes, mode.toStdString()) != modes.end()) {
                requestMainVfoEdit(civ, data, 0);
            }
        }
        if (receiver == 0 && m_mainModeConfirmed) {
            QTimer::singleShot(0, this, [this] { if (m_mainModeConfirmed) { publishModeState(); } });
        }
        return;
    }
    bool data = false;
    auto civ = modeFromNeutral(mode.toStdString(), data);
    if (!civ) {
        // No CI-V equivalent (SAM, DRM, DSB): refuse rather than substitute,
        // and re-assert the radio's actual mode because SliceModel has already
        // taken the operator's choice. Queued: SliceModel::setMode emits
        // modeChanged(mode) after modeChangeRequested returns, which would
        // announce a direct correction away.
        const QString actual = QString::fromStdString(modeToNeutral(m_mode, m_dataMode));
        if (!actual.isEmpty()) {
            const auto [lo, hi] =
                passbandForModeAndFilter(currentLadderMode().toStdString(), m_filter);
            QMetaObject::invokeMethod(this, [this, actual, lo, hi] {
                SliceDelta d;
                d.mode = actual;
                d.filterLow  = lo;
                d.filterHigh = hi;
                emit sliceChanged(sliceId(), d);
            }, Qt::QueuedConnection);
        }
        return;
    }
    // Track pending mode intent without mutating confirmed m_mode or publishing
    // optimistically; sendUserCommand's confirmation read updates radio truth.
    m_pendingMode = *civ;
    // KEEP THE FILTER SLOT across a mode change. Hardcoding FIL1 here meant
    // every mode change jumped to the widest filter, so an operator working a
    // narrow CW filter lost it the moment they visited another mode and came
    // back.
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    // Mode, DATA flag and filter go in one 0x26 frame: DIGU and USB share a
    // mode byte and command 06 cannot carry the DATA flag (06 alone would
    // modulate from the mic). Writing 06 also clears DATA, so a mode-then-DATA
    // pair would depend on ordering; 26 is applied or refused as a unit.
    if (profileFor(*m_model).supports(IcomFeature::VfoMode)) {
        sendUserCommand(cmdSetVfoMode(addr, *civ, data, m_filter));
    } else {
        // A radio we cannot characterise. 06 has existed on every Icom for
        // decades; 26 has not, and a mode change the radio answers NG to is a
        // mode change that silently does not happen. No DATA control here, which
        // is what an unknown radio had before this existed.
        sendUserCommand(cmdSetMode(addr, *civ, m_filter));
    }
}

void IcomCivBackend::requestSliceFilter(int receiver, const SliceFilterRequest& request)
{
    if (hasDualReceivers() && request.origin == SliceFilterRequest::Origin::ModeNormalization) {
        return;
    }
    setSliceFilter(receiver, request.lowHz, request.highHz);
}

void IcomCivBackend::setSliceFilter(int receiver, int lowHz, int highHz)
{
    if (hasSelectedBandDualwatch()) {
        if (receiver == 0 && m_mainModeConfirmed) { publishModeState(); }
        return;
    }
    const bool dual = hasDualReceivers();
    if (dual && (receiver < 0 || receiver > 1 || !m_receivers[receiver].modeKnown
                 || m_receivers[receiver].modeWritePending)) {
        return;
    }
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const std::string ladder = dual ? filterMode(m_receivers[receiver].mode, m_receivers[receiver].data != 0)
                                    : currentLadderMode().toStdString();
    const int width = std::abs(highHz - lowHz);

    const FilterWidthLimits limits = filterWidthLimitsFor(ladder);

    // FM, DV and WFM have no settable width. Their FIL selection travels
    // through setSliceFilterPreset(); a skirt edit has no radio command.
    if (limits.maxHz <= 0) {
        return;
    }

    // ── A resize, and/or a shift ──────────────────────────────────────────
    //
    // THE ICOM DECOMPOSITION. AetherSDR's seam carries two independent edges
    // because that is what a Flex takes; an Icom has no such command. What it
    // has is a WIDTH that opens and closes symmetrically about the mode's
    // filter centre, and a PBT PAIR that slides the result. So two edges become
    // one width plus one shift, and that is exactly reversible — which is why
    // the drawn passband can be trusted afterwards.
    const int requestedWidth = std::clamp(width, limits.minHz, limits.maxHz);
    const auto code = filterWidthCodeFor(ladder, requestedWidth);
    if (!code)
        return;
    const auto appliedWidth = filterWidthHzFromCode(ladder, *code);
    if (!appliedWidth)
        return;

    // The shift is measured against where this mode PUTS its passband, not
    // against zero: in USB the filter is centred at +1500 Hz, so a request for
    // 300..2700 is a centred filter and needs no PBT at all. Measuring from
    // zero instead would shove every SSB passband a whole 1500 Hz sideways.
    const int requestedCentre = (lowHz + highHz) / 2;
    const int shift = requestedCentre - passbandCentreHz(ladder, *appliedWidth);
    const int pbtCode = pbtCodeForShiftHz(shift, *appliedWidth);

    const auto send = [&](const std::vector<std::uint8_t>& command) {
        sendUserCommand(dual ? receiverCommand(command, receiver) : command);
    };
    send(cmdSetFilterWidth(addr, *code));
    // BOTH PBTs TO THE SAME CODE. Apart they narrow the passband from the
    // inside, and the width command has already set the width — so moving them
    // apart here would subtract from a window that is already the right size,
    // and the operator's drag would come out narrower than they drew it.
    send(cmdSetLevel(addr, level::kPbtInner, pbtCode));
    send(cmdSetLevel(addr, level::kPbtOuter, pbtCode));
    if (dual) { return; } // Addressed readbacks publish each receiver's applied shape.

    // Optimistic, and corrected by the read-backs sendUserCommand queues. Same
    // reason setSliceMode publishes early: the radio's own report only arrives
    // unprompted when CI-V Transceive is on, and the operator dragging an edge
    // is owed an answer now.
    m_ifWidthHz = *appliedWidth;
    m_ifWidthMode = m_mode;
    m_ifWidthData = m_dataMode;
    m_ifWidthSlot = m_filter;
    m_pbtInner = pbtCode;
    m_pbtOuter = pbtCode;
    publishCapabilities();
    const auto edges = passbandFromWidthAndPbt(passbandCentreHz(ladder, m_ifWidthHz),
                                                m_ifWidthHz,
                                                m_pbtInner, m_pbtOuter);
    SliceDelta d;
    d.filterLow  = edges.lowHz;
    d.filterHigh = edges.highHz;
    emit sliceChanged(sliceId(), d);
}

void IcomCivBackend::setSliceFilterPreset(int receiver, int presetId)
{
    if (hasSelectedBandDualwatch()) {
        if (receiver == 0 && presetId >= 1 && presetId <= 3) {
            requestMainVfoEdit(std::nullopt, false, presetId);
        }
        return;
    }
    if (hasDualReceivers()) {
        if (receiver < 0 || receiver > 1 || presetId < 1 || presetId > 3) { return; }
        const ReceiverState& state = m_receivers[receiver];
        writeDualMode(receiver, state.mode, state.data, presetId);
        return;
    }
    const std::string ladder = currentLadderMode().toStdString();
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const std::optional<FilterPresetRecallPlan> plan = filterPresetRecallPlan(
        addr, ladder, m_mode, m_dataMode, presetId,
        profileFor(*m_model).supports(IcomFeature::VfoMode));
    if (!plan) {
        return;
    }
    for (const std::vector<std::uint8_t>& command : plan->commands) {
        sendUserCommand(command);
    }
    // Radio readback from sendUserCommand()'s confirmation reads updates
    // m_filter, m_ifWidthHz, PBT, and the published passband authoritatively.
}

void IcomCivBackend::setTxFilter(int lowHz, int highHz)
{
    // NO PROFILE, NO WRITE. The SET-menu item numbers that hold the transmit
    // passband are model-specific and this backend only has them for radios
    // whose own guide has been read. Borrowing another model's numbers would
    // put a passband into whatever setting happens to live there — a silent
    // misconfiguration of the transmitter, which is worse in every way than a
    // control that declines.
    const auto profile = txBandwidthProfileFor(*m_model);
    if (!profile || !m_session)
        return;
    const int item = activeTxBandwidthItem();
    if (item < 0) {
        qCWarning(lcIcomTx) << "declining TX filter write before 16 58 reports the active slot";
        return;   // 16 58 has not answered; reshaping a guessed slot is not a fix
    }

    // SNAP BOTH EDGES to what this model can actually reach. The IC-7300MK2
    // has six low edges (it added 120 and 150 Hz); the IC-705 has four. Nothing
    // between them exists, and the read-back this write triggers is what puts
    // the snapped pair on screen instead of the requested one.
    const int lowIdx  = edgeIndexFor(profile->lowEdgesHz, lowHz);
    const int highIdx = edgeIndexFor(profile->highEdgesHz, highHz);

    // The diagrams put the higher edge in the upper nibble and the lower
    // edge in the lower nibble (MK2 guide p. 20; IC-705 guide p. 19).
    // For example, MK2 100–2900 Hz is 0x30, not 0x03.
    const auto packed = static_cast<std::uint8_t>((highIdx << 4) | lowIdx);
    sendUserCommand(cmdWriteSetting(m_session->civAddress(), item, packed));
    // No optimistic publish. Unlike the receive passband, the operator cannot
    // hear this one, so there is nothing to be owed an instant answer about —
    // and the whole point of snapping is that the number they asked for is not
    // the number they get. confirmationFor() reads the item straight back and
    // the decode publishes the pair the radio actually holds.
}

void IcomCivBackend::setSliceAgc(int receiver, const QString& mode, int)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    if (!capabilities().agcModes.contains(mode.toLower())) {
        // OFF is 1A 04 time-constant editing, not a 16 12 selector value.
        // Do not substitute FAST or overwrite the radio's stored constants.
        SliceDelta delta;
        delta.agcMode = hasDualReceivers() ? m_receivers[receiver].agcMode : m_agcMode;
        emit sliceChanged(hasDualReceivers() ? receiver : sliceId(), delta);
        return;
    }
    // thresholdDb has NOWHERE to go: the radio offers FAST/MID/SLOW and no
    // threshold. A documented no-op beats inventing a mapping.
    const QString m = mode.toUpper();
    int value = 2;   // MID
    if (m == QLatin1String("FAST"))
        value = 1;
    else if (m == QLatin1String("SLOW"))
        value = 3;
    const auto cmd = cmdSetFunction(m_session ? m_session->civAddress() : 0xA4,
                                    func::kAgc, value);
    sendUserCommand(hasDualReceivers()
        ? receiverCommand(cmd, static_cast<std::uint8_t>(receiver)) : cmd);
}

void IcomCivBackend::setPanCenter(const QString& id, double hz, PanCenterIntent intent)
{
    if (hasSelectedBandDualwatch() && (id != panId() || m_confirmedScopeSource != 0)) {
        putBackScopeView();
        return;
    }
    if (hasDualReceivers()) {
        bool valid = false;
        const int receiver = id.toInt(&valid);
        if (!valid || receiver < 0 || receiver > 1) { return; }
        ReceiverState& state = m_receivers[receiver];
        if (!state.visible || !std::isfinite(hz)) { return; }
        if (intent == PanCenterIntent::Drag && state.scopeMode == ScopeMode::Centre) {
            setSliceFrequency(receiver, hz);
        } else if (state.spanHz > 0 && state.scopeMode != ScopeMode::Centre) {
            state.pendingCenterHz = hz;
            const auto generation = m_sessionGeneration;
            QTimer::singleShot(0, this, [this, receiver, generation] {
                if (generation != m_sessionGeneration) { return; }
                auto& current = m_receivers[receiver];
                const auto center = std::exchange(current.pendingCenterHz, std::nullopt);
                if (center) { requestDualScopeWindow(receiver, *center, current.spanHz * 2.0); }
            });
        }
        return;
    }
    if (m_scopeSpanHz <= 0)
        return;

    // Fixed / SCROLL-F: the window is free, so a drag scrolls it and never
    // tunes, and a range change (reveal, follow, band, zoom anchor) is honoured
    // in the range of the VFO it is about. Everything below this is Center.
    if (scopeWindowIsEdgeDriven() && std::isfinite(hz)) {
        const auto shown = scopeShownWindow();
        if (!shown) {
            return;
        }
        const double curCentre = (static_cast<double>(shown->lowerHz) + shown->upperHz) / 2.0;
        const double curWidth = static_cast<double>(shown->upperHz - shown->lowerHz);
        if (intent == PanCenterIntent::Drag) {
            if (std::abs(hz - curCentre) < curWidth / 2.0 * kPanDragDeadZoneFraction) {
                return;
            }
            // An edge-pan drags the VFO with it (the GUI tunes, then asks for
            // the centre), so its window lives in the VFO's range, which may be
            // the next one over; a pan drag tracks no VFO and stays in the
            // range on screen, where it stops at the boundary.
            // "Tracking" holds while the radio's last echo agrees with (or has
            // not yet answered) our newest tune; an echo elsewhere means the
            // VFO is not where the drag is taking it.
            const bool trackingVfo = !m_scopeRecentTunes.empty()
                && nowMs() - m_scopeRecentTunes.back().atMs < kScopeEdgePanTrackMs
                && (m_frequencyHz == m_scopeRecentTunes.back().hz
                    || m_frequencyEchoAtMs <= m_scopeRecentTunes.back().atMs);
            requestScopeEdgeWindow(hz, curWidth, "drag",
                                   trackingVfo ? scopeEdgeRangeAt(scopeVfoHz()) : std::nullopt);
            return;
        }
        // One turn later: a reveal arrives before the tune it reveals (the
        // slice announces its new frequency first), and the window belongs in
        // the range of that tune. A zoom in the same turn absorbs it.
        const bool scheduled = m_scopePendingCentreHz.has_value();
        m_scopePendingCentreHz = hz;
        if (!scheduled) {
            QTimer::singleShot(0, this, &IcomCivBackend::applyPendingScopeCentre);
        }
        return;
    }

    // Fixed that is not ours (an operator slot, picked on the radio) shows a
    // preset we never rewrite, and a retune would not move it: refuse and
    // re-assert. Our own Fixed returned above as edge-driven.
    if (scopeModesOffered() && m_scopeReportedMode
        && *m_scopeReportedMode == ScopeMode::Fixed) {
        putBackScopeView();
        return;
    }

    const double centreMhz = static_cast<double>(m_scopeCentreHz) / 1e6;
    const double widthMhz  = static_cast<double>(m_scopeSpanHz * 2) / 1e6;

    // A range change (zoom) carries a centre too; honouring it would walk the
    // VFO across the band, so it is refused and the real centre re-asserted.
    // Queued: RadioModel writes the requested centre into the pan model after
    // this call returns, so a direct emit would be overwritten.
    if (intent != PanCenterIntent::Drag) {
        qCDebug(lcIcomPan) << "pan-centre from a range change REFUSED;"
                           << "asked" << hz << "Hz, radio is at" << m_scopeCentreHz << "Hz";
        QMetaObject::invokeMethod(this, [this, centreMhz, widthMhz] {
            emit panCenterBandwidthChanged(panId(), centreMhz, widthMhz);
        }, Qt::QueuedConnection);
        return;
    }

    // Center mode: the scope window is the operating frequency, so a drag
    // retunes. The dead zone (kPanDragDeadZoneFraction of the span) keeps a click with a
    // pixel of hand movement from moving the dial.
    const double requestedHz = hz;
    const double deltaHz = requestedHz - static_cast<double>(m_scopeCentreHz);
    const double deadZoneHz = static_cast<double>(m_scopeSpanHz) * kPanDragDeadZoneFraction;
    if (std::abs(deltaHz) < deadZoneHz) {
        qCDebug(lcIcomPan) << "pan drag inside the dead zone (" << deltaHz << "Hz of"
                           << deadZoneHz << ") — ignored";
        return;
    }

    double tuneHz = requestedHz;
    if (!bandsFor(*m_model).empty() && std::isfinite(requestedHz)
        && requestedHz > 0.0
        && requestedHz <= static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
        const std::uint64_t roundedHz = static_cast<std::uint64_t>(std::llround(requestedHz));
        tuneHz = static_cast<double>(nearestSupportedFrequency(*m_model, roundedHz));
    }
    qCDebug(lcIcomPan) << "pan drag retunes:" << m_scopeCentreHz << "Hz ->"
                       << tuneHz << "Hz (asked" << requestedHz << "Hz, delta"
                       << deltaHz << ")";
    setSliceFrequency(sliceId(), tuneHz);
}

void IcomCivBackend::applyPendingScopeCentre()
{
    const auto hz = std::exchange(m_scopePendingCentreHz, std::nullopt);
    const auto shown = scopeShownWindow();
    if (!hz || !shown || !scopeWindowIsEdgeDriven()) {
        return;
    }
    const auto vfoRange = scopeEdgeRangeAt(scopeVfoHz());
    if (!vfoRange) {
        qCDebug(lcIcomPan) << "range-change centre" << *hz << "Hz: VFO outside every edge range";
        return;
    }
    requestScopeEdgeWindow(*hz, static_cast<double>(shown->upperHz - shown->lowerHz), "range",
                           vfoRange);
}

void IcomCivBackend::setPanBandwidth(const QString& id, double hz)
{
    if (hasSelectedBandDualwatch() && (id != panId() || m_confirmedScopeSource != 0)) {
        putBackScopeView();
        return;
    }
    if (hasDualReceivers()) {
        bool valid = false;
        const int receiver = id.toInt(&valid);
        if (!valid || receiver < 0 || receiver > 1 || !m_session || !std::isfinite(hz)
            || hz <= 0 || hz > 1e6) { return; }
        ReceiverState& state = m_receivers[receiver];
        if (!state.visible) { return; }
        if (state.scopeMode != ScopeMode::Centre) {
            const double center = state.pendingCenterHz.value_or(state.centerHz);
            state.pendingCenterHz.reset();
            requestDualScopeWindow(receiver, center, hz);
            return;
        }
        int span = spanForBandwidthHz(static_cast<int>(std::llround(hz)));
        if (span == state.spanHz && hz != state.spanHz * 2.0) {
            span = adjacentScopeSpanHz(span, hz < state.spanHz * 2.0 ? -1 : 1);
        }
        std::vector<std::uint8_t> data{static_cast<std::uint8_t>(receiver)};
        const auto frequency = encodeFreq(span);
        data.insert(data.end(), frequency.begin(), frequency.end());
        sendUserCommand(buildFrameSub(m_session->civAddress(), cmd::kScope, 0x15, data));
        return;
    }
    if (hz <= 0.0 || !m_model->hasScope)
        return;
    // Fixed / SCROLL-F: the width is the edge preset's (27 15 does nothing
    // here), continuous to the kHz up to 1 MHz, centred on the pending target.
    if (scopeWindowIsEdgeDriven()) {
        const auto shown = scopeShownWindow();
        if (!shown) {
            return;
        }
        const bool absorbed = m_scopePendingCentreHz.has_value();
        const double centre = absorbed
            ? *std::exchange(m_scopePendingCentreHz, std::nullopt)
            : (static_cast<double>(shown->lowerHz) + shown->upperHz) / 2.0;
        requestScopeEdgeWindow(centre, hz, "zoom",
                               absorbed ? scopeEdgeRangeAt(scopeVfoHz()) : std::nullopt);
        return;
    }
    // Fixed that is not ours: 27 15 does nothing there and the edges are the
    // operator's preset, so put the view back rather than send a dead span.
    if (scopeModesOffered() && m_scopeReportedMode
        && *m_scopeReportedMode == ScopeMode::Fixed) {
        putBackScopeView();
        return;
    }
    // hz is a TOTAL width and Icom's span is a HALF-width, so the conversion is
    // not a rename. It also SNAPS to one of eight values — what was actually
    // taken comes back with the next sweep, via panCenterBandwidthChanged.
    const int requested = spanForBandwidthHz(static_cast<int>(std::llround(hz)));
    int target = requested;

    // NEAREST IS NOT ENOUGH — see adjacentScopeSpanHz. A zoom step of 1.5
    // against spans spaced by 2 and 2.5 lands short of the midpoint every time
    // it widens, so nearest-snapping returned the current span and the command
    // was a no-op. Zoom out did nothing at all eight spans.
    //
    // When the request resolves back to where we already are, honour its
    // DIRECTION instead of its magnitude and move exactly one detent. Quantised
    // zoom is the truth about this radio; inert zoom is a bug.
    if (m_scopeSpanHz > 0 && target == m_scopeSpanHz) {
        const int wanted = static_cast<int>(std::llround(hz / 2.0));
        if (wanted < m_scopeSpanHz)
            target = adjacentScopeSpanHz(target, -1);
        else if (wanted > m_scopeSpanHz)
            target = adjacentScopeSpanHz(target, +1);
        else
            return;   // genuinely no change asked for
    }

    qCDebug(lcIcomPan) << "pan-bandwidth request" << hz << "Hz ->"
                       << "span" << target << "Hz (nearest was" << requested
                       << ", radio is at" << m_scopeSpanHz << ")";
    sendUserCommand(cmdScopeSpan(m_session ? m_session->civAddress() : 0xA4, target));
}

// The parameter is named gainDb by the seam and is a PERCENT here — see the
// unit suffix published at connect. Renaming it would mean renaming the seam,
// which is right for a Flex and wrong only for the radios that have no dB.
void IcomCivBackend::setPanRfGain(const QString& id, int gainDb)
{
    if (hasDualReceivers()) {
        bool valid = false;
        const int receiver = id.toInt(&valid);
        if (!valid || receiver < 0 || receiver > 1 || !m_session) { return; }
        const auto command = cmdSetLevel(m_session->civAddress(), level::kRf,
                                        percentToLevelRaw(std::clamp(gainDb,0,100)));
        sendUserCommand(buildFrameSub(m_session->civAddress(), 0x29,
            static_cast<std::uint8_t>(receiver),
            std::span<const std::uint8_t>(command).subspan(4,command.size()-5)));
        return;
    }
    m_rfGainPercent = std::clamp(gainDb, 0, 100);
    sendUserCommand(cmdSetLevel(m_session ? m_session->civAddress() : 0xA4,
                                level::kRf, percentToLevelRaw(std::clamp(gainDb, 0, 100))));
}

// On the IC-7300MK2, engaging ATT drops the preamp, engaging the preamp
// drops ATT, and ATT off restores the preamp. These interlock changes have no
// unsolicited report, so the other stage needs a read after the write.
void IcomCivBackend::queueFrontEndInterlockRead(const std::vector<std::uint8_t>& read)
{
    if (!m_session || !m_connected) {
        return;
    }
    const qint64 now = nowMs();
    // Hold the cross-stage relay interlock read behind the write so the radio's
    // front-end preamp/ATT relay settles before readback. Keep a fresh read
    // even when that register is queued/in flight.
    queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Operator, now + 60, {}, false);
    pumpCiv(now);
}

void IcomCivBackend::setPanPreamp(const QString& id, int step)
{
    // Operator intent is bounded by the model's verified presentation ladder.
    // This deliberately prevents the IC-9700 UI from requesting External
    // P.AMP states while still allowing radio-originated state 02 to be
    // mirrored and reasserted unchanged by the diagnostic scrub path below.
    int receiver = 0;
    if (hasDualReceivers()) {
        bool ok = false;
        receiver = id.toInt(&ok);
        if (!ok || receiver < 0 || receiver > 1) { return; }
    }
    const std::uint64_t freqHz = hasDualReceivers()
        ? m_receivers[receiver].frequencyHz : m_frequencyHz;
    const int maxStep = std::max(
        0, static_cast<int>(preampLabelsFor(*m_model, freqHz).size()) - 1);
    const int wanted = std::clamp(step, 0, maxStep);
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const auto cmd = cmdSetFunction(addr, func::kPreamp, wanted);
    sendUserCommand(hasDualReceivers()
        ? receiverCommand(cmd, static_cast<std::uint8_t>(receiver)) : cmd);
    if (attenStepsFor(*m_model, freqHz).size() > 1 && m_session) {
        const auto attRead = cmdReadAttenuator(addr);
        queueFrontEndInterlockRead(hasDualReceivers()
            ? receiverCommand(attRead, static_cast<std::uint8_t>(receiver)) : attRead);
    }
}

void IcomCivBackend::reassertPanPreampWireStep(int step)
{
    const int wireStep = std::clamp(step, 0, 2);
    sendUserCommand(cmdSetFunction(m_session ? m_session->civAddress() : 0xA4,
                                   func::kPreamp, wireStep));
}

void IcomCivBackend::setPanAttenuator(const QString& id, int step)
{
    // THE dB COMES FROM THE MODEL'S TABLE, not from a literal. A hardcoded 20
    // is the IC-705's single step; a radio with a different ladder would get
    // that number sent to a register that means something else.
    int receiver = 0;
    if (hasDualReceivers()) {
        bool ok = false;
        receiver = id.toInt(&ok);
        if (!ok || receiver < 0 || receiver > 1) { return; }
    }
    const std::uint64_t freqHz = hasDualReceivers()
        ? m_receivers[receiver].frequencyHz : m_frequencyHz;
    const auto steps = attenStepsFor(*m_model, freqHz);
    if (steps.size() <= 1) {
        return;
    }
    const int wanted =
        std::clamp(step, 0, static_cast<int>(steps.size()) - 1);
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const auto cmd = cmdSetAttenuator(addr, steps[static_cast<std::size_t>(wanted)].db);
    sendUserCommand(hasDualReceivers()
        ? receiverCommand(cmd, static_cast<std::uint8_t>(receiver)) : cmd);
    if (m_session) {
        const auto preampRead = cmdReadFunction(addr, func::kPreamp);
        queueFrontEndInterlockRead(hasDualReceivers()
            ? receiverCommand(preampRead, static_cast<std::uint8_t>(receiver)) : preampRead);
    }
}

ReceiveDispatch IcomCivBackend::requestSliceControl(int sliceId, const SliceControlRequest& request)
{
    using Field = SliceControlRequest::Field;
    if (m_model && profileFor(*m_model).antennaRouting
        && request.field == Field::TxAntenna && request.valid()) {
        return requestDualAntenna(sliceId, std::get<QString>(request.value), true);
    }
    if (hasDualReceivers() && request.valid() && sliceId >= 0 && sliceId < 2) {
        if (request.field == Field::ActiveSlice) {
            setActiveSlice(sliceId);
            return ReceiveDispatch::LocalOnly;
        }
        if (request.field == Field::TxSlice) {
            const int receiver = std::get<bool>(request.value) ? sliceId : 1 - sliceId;
            if (!m_connected || !m_session || m_keyed || m_dualRestoring
                || !m_receivers[receiver].visible || !m_dualSplit.has_value()) {
                return ReceiveDispatch::Unsupported;
            }
            // MAIN transmits with split OFF, SUB with split ON. Editing focus
            // stays independent; a selection never keys the global PTT.
            m_dualRequestedTxReceiver = receiver;
            refreshAntennaReplayPermits(nowMs());
            sendUserCommand(buildFrame(m_session->civAddress(), cmd::kDuplex,
                std::array<std::uint8_t, 1>{static_cast<std::uint8_t>(receiver)}));
            queueRead(cmdReadTransmitFrequency(m_session->civAddress()),
                "dual.tx-frequency", IcomCivScheduler::Priority::Operator);
            pumpCiv(nowMs());
            return ReceiveDispatch::Dispatched;
        }
    }
    const bool validSlice = hasDualReceivers() ? (sliceId >= 0 && sliceId <= 1) : (sliceId == 0);
    if (!m_connected || !m_session || !m_model || !validSlice || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
    switch (request.field) {
    case Field::Rit: case Field::Xit: {
        const IncrementalTuning tuning = std::get<IncrementalTuning>(request.value);
        if (request.field == Field::Rit) { setSliceRitEnabled(sliceId, tuning.enabled); }
        else { setSliceXitEnabled(sliceId, tuning.enabled); }
        setSliceRitOffset(sliceId, tuning.hz); // one register shared by RX and TX
        break;
    }
    case Field::FmToneMode: {
        const QString mode = std::get<QString>(request.value).trimmed().toLower();
        if (!fm || !fm->hasTxCtcss || !capabilities().fmToneModes.contains(mode)) {
            return ReceiveDispatch::Unsupported;
        }
        setSliceFmToneMode(sliceId, mode); break;
    }
    case Field::FmToneValue: {
        const double hz = std::get<double>(request.value);
        if (!fm || !fm->hasTxCtcss
            || (ctcssRxProfileFor(m_model) ? !isCanonicalCtcssTone(hz) : hz > 299.9)) {
            return ReceiveDispatch::Unsupported;
        }
        setSliceFmToneValue(sliceId, hz); break;
    }
    case Field::FmRxToneValue: {
        const double hz = std::get<double>(request.value);
        if (!ctcssRxProfileFor(m_model) || !isCanonicalCtcssTone(hz)) {
            return ReceiveDispatch::Unsupported;
        }
        setSliceFmToneRxValue(sliceId, hz); break;
    }
    case Field::FmDtcs: {
        const DtcsSetting setting = std::get<DtcsSetting>(request.value);
        const FmRepeaterProfile* extended = extendedFmReadbackProfileFor(m_model);
        if (!extended || !extended->hasDtcs || !isCanonicalDtcsCode(setting.code)) {
            return ReceiveDispatch::Unsupported;
        }
        setSliceFmDtcs(sliceId, setting.code, setting.txReverse, setting.rxReverse); break;
    }
    case Field::RepeaterDirection: {
        const QString direction = std::get<QString>(request.value).trimmed().toLower();
        if (!fm || !fm->hasDuplex || (direction != QLatin1String("simplex")
            && direction != QLatin1String("up") && direction != QLatin1String("down"))) {
            return ReceiveDispatch::Unsupported;
        }
        setSliceRepeaterOffsetDir(sliceId, direction); break;
    }
    case Field::RepeaterOffset:
        if (!fm || !fm->hasDuplex || std::get<double>(request.value) < 0
            || std::get<double>(request.value) > 99'999'900.0) {
            return ReceiveDispatch::Unsupported;
        }
        setSliceFmRepeaterOffset(sliceId, std::get<double>(request.value)); break;
    case Field::RepeaterRecall: {
        if (!fm || !fm->hasDuplex || !fm->hasTxCtcss) { return ReceiveDispatch::Unsupported; }
        const RepeaterSetting setting = std::get<RepeaterSetting>(request.value);
        const QString direction = setting.direction.trimmed().toLower();
        const QString mode = setting.toneMode.trimmed().toLower();
        // Validate the whole recall before the first write of its four parts.
        if ((direction != QLatin1String("simplex") && direction != QLatin1String("up")
             && direction != QLatin1String("down")) || setting.offsetHz < 0
            || setting.offsetHz > 99'999'900.0 || !capabilities().fmToneModes.contains(mode)
            || (ctcssRxProfileFor(m_model) ? !isCanonicalCtcssTone(setting.toneHz)
                                         : setting.toneHz > 299.9)) {
            return ReceiveDispatch::Unsupported;
        }
        setSliceFmRepeater(sliceId, direction, setting.offsetHz, mode, setting.toneHz);
        break;
    }
    case Field::ActiveSlice: case Field::TxSlice:
        return ReceiveDispatch::LocalOnly; // the existing sole selected VFO
    case Field::TxAntenna: case Field::DaxChannel: case Field::RttyMark:
    case Field::RttyShift: case Field::DiglOffset: case Field::DiguOffset:
    case Field::Record: case Field::Play: case Field::TxOffset:
    case Field::FmDeviation: case Field::RfGain: case Field::Diversity:
    case Field::EscEnabled: case Field::EscGain: case Field::EscPhase: case Field::Count:
        return ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch IcomCivBackend::requestTransmitControl(const TransmitControlRequest& request,
                                               TunePowerContext context)
{
    using Field = TransmitControlRequest::Field;
    if (!m_connected || !m_session || !m_model || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    const RadioCapabilities caps = capabilities();
    switch (request.field) {
    case Field::RfPower: setTxPower(std::get<int>(request.value)); break;
    case Field::TunePower:
        if (context == TunePowerContext::Deferred) { return ReceiveDispatch::LocalOnly; }
        if (context != TunePowerContext::LiveLocalCarrier || !m_tuning
            || !TxCoordinator::Command{m_tuneOperation, true}.permitsDispatch(TxCoordinator::monotonicMs())
            || !transmitContext().permitsDispatch(TxCoordinator::monotonicMs())) {
            return ReceiveDispatch::Unsupported;
        }
        setTunePower(std::get<int>(request.value)); break;
    case Field::MicGain: setMicGain(std::get<int>(request.value)); break;
    case Field::CwPitch: case Field::CwSpeed: case Field::CwBreakIn:
        // Preserve the current capability gate until #6110 defines its replacement.
        if (!caps.hasRadioSideCwKeyer) { return ReceiveDispatch::Unsupported; }
        if (request.field == Field::CwPitch) { setCwPitch(std::get<int>(request.value)); }
        else if (request.field == Field::CwSpeed) { setCwSpeed(std::get<int>(request.value)); }
        else { setCwBreakIn(std::get<bool>(request.value)); }
        break;
    case Field::Filter: {
        if (!caps.hasTxFilterControls || activeTxBandwidthItem() < 0) {
            return ReceiveDispatch::Unsupported;
        }
        const TxPassband filter = std::get<TxPassband>(request.value);
        setTxFilter(filter.lowHz, filter.highHz); break;
    }
    case Field::ProcessorEnabled: case Field::ProcessorLevel: {
        if (!caps.speechProcessorControl) { return ReceiveDispatch::Unsupported; }
        const ProcessorSetting setting = std::get<ProcessorSetting>(request.value);
        setSpeechProcessor(setting.enabled, setting.level); break;
    }
    case Field::VoxEnabled: case Field::VoxLevel: case Field::VoxDelay: {
        if (!caps.voxControl) { return ReceiveDispatch::Unsupported; }
        if (request.field == Field::VoxDelay && !caps.voxControl->hasDelay) {
            return ReceiveDispatch::Unsupported;
        }
        const VoxSetting setting = std::get<VoxSetting>(request.value);
        setVox(setting.enabled, setting.level, setting.delay); break;
    }
    case Field::MonitorEnabled: case Field::MonitorLevel: {
        if (!caps.txMonitorControl) { return ReceiveDispatch::Unsupported; }
        const MonitorSetting setting = std::get<MonitorSetting>(request.value);
        setTxMonitor(setting.enabled, setting.level); break;
    }
    case Field::TuneMode: case Field::MicInput: case Field::MicAccessory:
    case Field::Dax: case Field::MicBoost: case Field::MicBias:
    case Field::AmCarrier: case Field::ExpanderEnabled: case Field::ExpanderLevel:
    case Field::CwDelay: case Field::CwSidetone: case Field::CwIambic:
    case Field::CwIambicMode: case Field::CwSwap: case Field::CwlEnabled:
    case Field::CwMonitorGain: case Field::CwMonitorPan: case Field::TxProfile:
    case Field::MicProfile: case Field::ApdEnabled: case Field::ApdSampler:
    case Field::ApdReset: case Field::AtuMemories: case Field::AtuClear:
    case Field::PttMicOverride: case Field::Count:
        return ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch IcomCivBackend::requestSliceDsp(int sliceId, const SliceDspRequest& request)
{
    const bool validSlice = hasDualReceivers() ? (sliceId >= 0 && sliceId <= 1) : (sliceId == 0);
    if (!m_connected || !m_session || !m_model || !validSlice || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    switch (request.feature) {
    case SliceDspRequest::Feature::Nb:
        setSliceNoiseBlanker(sliceId, request.requestedBlanker(), request.level, request.fill); break;
    case SliceDspRequest::Feature::Nr:
        setSliceNoiseReduction(sliceId, request.enabled, request.level); break;
    case SliceDspRequest::Feature::Anf:
        if (request.field != SliceDspRequest::Field::Enabled) {
            return ReceiveDispatch::Unsupported;
        }
        setSliceAutoNotch(sliceId, request.enabled); break;
    case SliceDspRequest::Feature::Mn:
        setSliceManualNotch(sliceId, request.enabled, request.level); break;
    default: return ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch IcomCivBackend::requestSliceAudio(int sliceId, const SliceAudioRequest& request)
{
    if (hasDualReceivers()) {
        if (!m_connected || !m_session || sliceId < 0 || sliceId > 1 || !request.valid()) {
            return ReceiveDispatch::Unsupported;
        }
        ReceiverState& state = m_receivers[sliceId];
        if (!state.visible) { return ReceiveDispatch::Unsupported; }
        if (request.field == SliceAudioRequest::Field::Gain) {
            setSliceAudioGain(sliceId, request.value);
            return ReceiveDispatch::Dispatched;
        }
        SliceDelta delta;
        switch (request.field) {
        case SliceAudioRequest::Field::Mute:
            state.monitorMute = request.value != 0;
            delta.audioMute = state.monitorMute;
            break;
        case SliceAudioRequest::Field::Pan:
            state.monitorPan = request.value;
            delta.audioPan = request.value;
            break;
        case SliceAudioRequest::Field::Gain:
            break;
        }
        emit sliceChanged(sliceId, delta);
        return ReceiveDispatch::LocalOnly;
    }
    if (!m_connected || !m_session || !m_model || sliceId != 0
        || !request.valid() || request.field != SliceAudioRequest::Field::Gain) {
        return ReceiveDispatch::Unsupported;
    }
    setSliceAudioGain(sliceId, request.value);
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch IcomCivBackend::requestSliceSquelch(int sliceId, const SliceSquelchRequest& request)
{
    if (request.kind != SliceSquelchRequest::Kind::Manual) {
        return ReceiveDispatch::Unsupported;
    }
    const bool validSlice = hasDualReceivers() ? (sliceId >= 0 && sliceId <= 1) : (sliceId == 0);
    if (!m_connected || !m_session || !m_model || !validSlice || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    setSliceSquelch(sliceId, request.enabled, request.level);
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch IcomCivBackend::requestSliceRxAntenna(int sliceId, const QString& antenna)
{
    if (m_model && profileFor(*m_model).antennaRouting) {
        return requestDualAntenna(sliceId, antenna, false);
    }
    if (!m_connected || !m_session || sliceId != 0 || !m_model || !profileFor(*m_model).rxAntenna
        || !profileFor(*m_model).rxAntenna->selectable
        || (antenna.compare(QLatin1String("ANT1"), Qt::CaseInsensitive) != 0
            && antenna.compare(QLatin1String("RX-ANT"), Qt::CaseInsensitive) != 0)) {
        return ReceiveDispatch::Unsupported;
    }
    setSliceRxAntenna(sliceId, antenna);
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch IcomCivBackend::requestSliceLock(int sliceId, bool locked)
{
    if (sliceId != 0) {
        return ReceiveDispatch::Unsupported;
    }
    if (!capabilities().hasRadioDialLock) {
        return ReceiveDispatch::LocalOnly;
    }
    if (!m_connected || !m_session) {
        return ReceiveDispatch::Unsupported;
    }
    setRadioDialLock(locked);
    return ReceiveDispatch::Dispatched;
}

void IcomCivBackend::setSliceRxAntenna(int receiver, const QString& antenna)
{
    if (refuseDeferredSubControl(receiver)) { return; }

    if (!m_model || !profileFor(*m_model).rxAntenna
        || !profileFor(*m_model).rxAntenna->selectable)
        return;
    const bool external = antenna.compare(QStringLiteral("RX-ANT"),
                                          Qt::CaseInsensitive) == 0;
    m_rxAntennaExternal = external;
    sendUserCommand(cmdSetRxAntenna(m_session ? m_session->civAddress() : 0xB6,
                                    external));
}

void IcomCivBackend::setRadioDialLock(bool locked)
{
    if (!capabilities().hasRadioDialLock || !m_session) {
        return;
    }
    sendUserCommand(cmdSetFunction(m_session->civAddress(),
                                   func::kDialLock, locked ? 1 : 0));
}

void IcomCivBackend::setSpeechProcessor(bool on, int level)
{
    m_compEnable = on;
    m_meters.setVisible(MeterId::Comp, m_compEnable);
    const int maximum = m_model
        ? profileFor(*m_model).speechProcessorLevelMaximum : 2;
    m_compLevel = std::clamp(level, 0, maximum);
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;

    // TWO REGISTERS, not one: 16 44 enables the compressor and 14 0E sets its
    // level. Presentation is profile-shaped (legacy presets or continuous
    // COMP). Sending only the
    // enable is what left AetherSDR's PROC disagreeing with a front panel that
    // plainly showed the compressor on.
    sendUserCommand(cmdSetFunction(addr, func::kCompressor, on ? 1 : 0));
    // 16 58 is conditional on compressor state: toggling COMP can change which
    // WIDE/MID/NAR/SSB-D slot is active. Re-read it after the function write so
    // the displayed edges and the target of the next write converge on radio
    // truth instead of retaining the slot from the previous COMP state.
    if (txBandwidthProfileFor(*m_model)) {
        const auto read = cmdReadFunction(addr, func::kTxBandwidth);
        queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Operator, nowMs());
        pumpCiv(nowMs());
    }
    if (!on)
        return;   // the level is meaningless while the compressor is bypassed

    // Legacy Icom profiles retain NOR / DX / DX+ thirds. A profile with an
    // evidenced continuous control writes its own steps (MK2 0..10, IC-9700
    // percent); the kCompLevel readback decodes with the same maximum.
    const int raw = speechProcessorRawLevel(maximum, m_compLevel);
    sendUserCommand(cmdSetLevel(addr, level::kCompLevel, raw));
}

void IcomCivBackend::setMicGain(int gainPercent)
{
    if (const auto mod = currentModulationProfile();
        mod && mod->phoneLevelFollowsNetworkInput) {
        const int activeInput = m_dataMode ? m_dataModInput : m_dataOffModInput;
        if (activeInput == mod->networkOnlyValue) {
            // The LAN register is radio-persisted state.  Until its readback
            // arrives, the shared slider does not describe it and must not
            // turn a construction/physical-mic mirror into a LAN write.
            if (m_networkModLevelPercent < 0) {
                qCWarning(lcIcomTx)
                    << "ignoring Phone level change: LAN MOD readback is not established";
                return;
            }
            m_networkModLevelPercent = std::clamp(gainPercent, 0, 100);
            sendUserCommand(cmdWriteSettingLevel(
                m_session ? m_session->civAddress() : m_model->civAddress,
                mod->networkLevelItem,
                percentToLevelRaw(m_networkModLevelPercent)));
            return;
        }
    }
    m_micGainPercent = gainPercent;
    m_micGainReported = true;
    sendUserCommand(cmdSetLevel(m_session ? m_session->civAddress() : 0xA4,
                                level::kMicGain, percentToLevelRaw(gainPercent)));
}

void IcomCivBackend::setTxAudioMonitor(bool on)
{
    m_monitorOn = on;
    // The FUNCTION only. The radio has a separate monitor LEVEL (14 15) and no
    // seam verb carries it, so setting it here would either overwrite whatever
    // the operator dialled in on the radio or invent a value — both worse than
    // leaving their own setting alone and toggling what was actually asked for.
    sendUserCommand(cmdSetFunction(m_session ? m_session->civAddress() : 0xA4,
                                   func::kMonitorFn, on ? 1 : 0));
}

void IcomCivBackend::setTxMonitor(bool on, int levelPercent)
{
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const int clamped = std::clamp(levelPercent, 0, 100);
    if (m_monitorSent != (on ? 1 : 0)) {
        sendUserCommand(cmdSetFunction(addr, func::kMonitorFn, on ? 1 : 0));
    }
    sendUserCommand(cmdSetLevel(addr, level::kMonitor, percentToLevelRaw(clamped)));
}

void IcomCivBackend::setSliceNoiseReduction(int receiver, bool on, int level)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const int confirmed = hasDualReceivers()
        ? m_receivers[receiver].nrEnableConfirmed : m_nrEnableSent;
    const auto wrap = [this, receiver](const std::vector<std::uint8_t>& frame) {
        return hasDualReceivers()
            ? receiverCommand(frame, static_cast<std::uint8_t>(receiver)) : frame;
    };
    if (confirmed != (on ? 1 : 0)) {
        sendUserCommand(wrap(cmdSetFunction(addr, func::kNoiseReduce, on ? 1 : 0)));
    }
    if (on) {
        // The level register survives the function being switched off, so pushing
        // it while disabled would silently change what the operator gets back when
        // they re-enable. Only touch it when it can take effect.
        sendUserCommand(wrap(cmdSetLevel(addr, level::kNrLevel, nrPercentToRaw(level))));
    }
}

void IcomCivBackend::setSliceNoiseBlanker(int receiver, AetherSDR::NoiseBlankerKind kind,
                                          int level, AetherSDR::NoiseBlankerFill fill)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    // The radio has ONE blanker, so anything but Off is on and the fill is not a
    // thing this radio has an opinion about. Not a downgrade of the operator's
    // request: Advanced is only reachable where hasHostNoiseBlanker is set, and
    // an Icom leaves that false.
    Q_UNUSED(fill);
    const bool on = kind != AetherSDR::NoiseBlankerKind::Off;
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const int confirmed = hasDualReceivers()
        ? m_receivers[receiver].nbEnableConfirmed : m_nbEnableSent;
    const auto wrap = [this, receiver](const std::vector<std::uint8_t>& frame) {
        return hasDualReceivers()
            ? receiverCommand(frame, static_cast<std::uint8_t>(receiver)) : frame;
    };
    if (confirmed != (on ? 1 : 0)) {
        sendUserCommand(wrap(cmdSetFunction(addr, func::kNoiseBlanker, on ? 1 : 0)));
    }
    if (on) {
        sendUserCommand(wrap(cmdSetLevel(addr, level::kNbLevel, percentToLevelRaw(level))));
    }
}

void IcomCivBackend::setSliceAutoNotch(int receiver, bool on)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    const auto cmd = cmdSetFunction(m_session ? m_session->civAddress() : 0xA4,
                                    func::kAutoNotch, on ? 1 : 0);
    sendUserCommand(hasDualReceivers()
        ? receiverCommand(cmd, static_cast<std::uint8_t>(receiver)) : cmd);
}

void IcomCivBackend::setSliceManualNotch(int receiver, bool on, int position)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    // Same enable-dedupe as NR and NB, and for the same reason documented on
    // m_nrEnableSent: the position setter carries the current enable with it, so
    // without this a drag would put 16 48 on the wire on every tick.
    const int confirmed = hasDualReceivers()
        ? m_receivers[receiver].mnEnableConfirmed : m_mnEnableSent;
    const auto wrap = [this, receiver](const std::vector<std::uint8_t>& frame) {
        return hasDualReceivers()
            ? receiverCommand(frame, static_cast<std::uint8_t>(receiver)) : frame;
    };
    if (confirmed != (on ? 1 : 0)) {
        sendUserCommand(wrap(cmdSetFunction(addr, func::kManualNotch, on ? 1 : 0)));
    }
    // POSITION IS PUSHED EVEN WHEN THE NOTCH IS OFF, which is the opposite of
    // what NR and NB do above — and deliberately so. Their level registers are
    // an amount of processing, and writing one while disabled changes what the
    // operator gets back on re-enable. This one is a PLACE: 14 0D is where the
    // notch will appear, the operator sets it by dragging a marker they can
    // see, and refusing the write would leave the marker and the notch in
    // different places until the next drag after enabling.
    sendUserCommand(wrap(cmdSetLevel(addr, level::kNotchPos, percentToLevelRaw(position))));
}

// AF GAIN. Read and decoded since the first bring-up, and until now never
// settable: `setSliceAudioGain` was simply not overridden, so the operator's AF
// slider moved, persisted, and reached no register. `controls map` reported it
// as decode-only, which is what made a dead slider distinguishable from a
// working one.
void IcomCivBackend::setSliceAudioGain(int receiver, int gainPercent)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }
    const int clamped = std::clamp(gainPercent, 0, 100);
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const auto cmd = cmdSetLevel(addr, level::kAf, percentToLevelRaw(clamped));
    sendUserCommand(hasDualReceivers()
        ? receiverCommand(cmd, static_cast<std::uint8_t>(receiver)) : cmd);
}

// VOX. The enable is a function (16 46) and the trigger threshold a level
// (14 16) — the same two-register shape the speech processor has, and the same
// reason both arrive together.
//
// THE DELAY IS NOT HERE. The guide puts VOX DELAY in the SET menu at
// 1A 05 0359 in 0.1 s steps, and 14 17 is the ANTI-vox gain, which is a third
// control again. Writing a delay we were handed in milliseconds into a menu
// item measured in tenths would be an invented conversion on a setting the
// operator may have deliberately chosen, so it is left alone and said so.
void IcomCivBackend::setVox(bool on, int level, int delayMs)
{
    if (!m_model->hasTransmit) { return; }
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    if (m_voxEnableSent != (on ? 1 : 0)) {
        sendUserCommand(cmdSetFunction(addr, func::kVox, on ? 1 : 0));
    }
    // The level slider is an explicit operator intent even while VOX is off:
    // the register survives disable and determines the next enable threshold.
    sendUserCommand(cmdSetLevel(addr, level::kVoxGain, percentToLevelRaw(level)));
    const int delayItem = profileFor(*m_model).setMenu.voxDelayItem;
    if (delayItem >= 0 && delayMs >= 0) {
        const int clamped = std::clamp(delayMs, 0, 100);
        const int step = std::clamp((clamped * 20 + 50) / 100, 0, 20);
        sendUserCommand(cmdWriteSetting(addr, delayItem, encodeBcdByte(step)));
    }
}

// THE ANTENNA TUNER, and it keys.
//
// `1C 01 02` starts a matching cycle on an EXTERNAL AH-705; `1C 01 00` bypasses.
// There is no command to ask whether an external tuner is attached, so only an
// exact model profile with a documented tuner path may send this command. The
// IC-9700 has no such path.
void IcomCivBackend::setAtu(bool start, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (!sendTunerCommandIfSupported(start, operation, completion)) {
        qCWarning(lcIcomTx)
            << "refusing antenna-tuner command: unsupported by active Icom profile";
    }
}

bool IcomCivBackend::sendTunerCommandIfSupported(bool start, const TxCoordinator::Operation& operation,
                                               const TxCoordinator::Completion& completion)
{
    if (!TxCoordinator::Command{operation, start}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return false;
    }
    if (!tunerSupported()) {
        return false;
    }
    sendUserCommand(cmdSetTuner(m_session ? m_session->civAddress() : 0xA4,
                                start ? 0x02 : 0x00), TxCoordinator::Command{operation, start, completion,
                                    TxCoordinator::Command::ReplayGroup::Atu});
    // sendUserCommand queues a readback after the radio has applied the write;
    // that confirmation is also what lets the transient tuning state settle.
    return true;
}

bool IcomCivBackend::tunerSupported() const
{
    return m_model && profileFor(*m_model).supports(IcomFeature::AntennaTuner);
}

bool IcomCivBackend::queueTunerReadIfSupported(
    std::uint8_t address, IcomCivScheduler::Priority priority)
{
    if (!tunerSupported()) {
        return false;
    }
    const std::vector<std::uint8_t> frame = cmdReadTuner(address);
    queueRead(frame, semanticKey(frame), priority);
    return true;
}

void IcomCivBackend::setSliceSquelch(int receiver, bool on, int level)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    // sendUserCommand drops a write outside a connected session; record no
    // on-at-0 intent for a write that never reaches the radio.
    if (!m_session || !m_connected)
        return;
    // NO SQUELCH ENABLE EXISTS on this radio — the threshold IS the control.
    // Off writes 0; on writes the level, and on-at-0 is remembered so its own
    // 0 readback stays on (the kSquelch decode). Mapping the UI's toggle onto
    // the threshold is the only honest translation available.
    const int raw = on ? percentToLevelRaw(level) : 0;
    if (hasDualReceivers() && receiver == 1) {
        m_receivers[1].squelchOnAtZero = on && raw == 0;
    } else {
        m_squelchPercent = on ? level : 0;
        m_squelchOnAtZero = on && raw == 0;
    }
    const auto cmd = cmdSetLevel(m_session->civAddress(), level::kSquelch, raw);
    sendUserCommand(hasDualReceivers()
        ? receiverCommand(cmd, static_cast<std::uint8_t>(receiver)) : cmd);
}

void IcomCivBackend::setSliceFmToneMode(int receiver, const QString& mode)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
    if (!fm || !fm->hasTxCtcss) {
        return;
    }
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const auto wrap = [this, receiver](const std::vector<std::uint8_t>& frame) {
        return hasDualReceivers()
            ? receiverCommand(frame, static_cast<std::uint8_t>(receiver)) : frame;
    };
    const QString normalized = mode.trimmed().toLower();
    if (extendedFmReadbackProfileFor(m_model)) {
        const QByteArray normalizedUtf8 = normalized.toUtf8();
        const auto value = repeaterAccessModeValue(std::string_view(
            normalizedUtf8.constData(), static_cast<std::size_t>(normalizedUtf8.size())));
        const bool offered = capabilities().fmToneModes.contains(normalized);
        if (!value || !offered) {
            qCWarning(lcIcomCiv) << "refusing unsupported FM tone mode" << mode;
            return;
        }
        sendUserCommand(cmdSetRepeaterAccess(addr, *value));
        return;
    }
    if (ctcssRxProfileFor(m_model)) {
        if (!capabilities().fmToneModes.contains(normalized)) {
            qCWarning(lcIcomCiv) << "refusing unsupported FM tone mode" << mode;
            return;
        }
        // Basic-dialect mutual exclusion: clear the opposite switch first
        // before enabling TONE (16 42) or TSQL (16 43).
        if (normalized == QLatin1String("off")) {
            if (hasDualReceivers()) { m_receivers[receiver].basicTsqlRequestedMode.clear(); }
            if (receiver == 0) { m_basicTsqlRequestedMode.clear(); }
            sendUserCommand(wrap(cmdSetToneSquelch(addr, false)));
            sendUserCommand(wrap(cmdSetFunction(addr, func::kRepeaterTone, 0)));
        } else if (normalized == QLatin1String("ctcss_tx")) {
            if (hasDualReceivers()) { m_receivers[receiver].basicTsqlRequestedMode.clear(); }
            if (receiver == 0) { m_basicTsqlRequestedMode.clear(); }
            sendUserCommand(wrap(cmdSetToneSquelch(addr, false)));
            sendUserCommand(wrap(cmdSetFunction(addr, func::kRepeaterTone, 1)));
        } else {
            if (hasDualReceivers()) { m_receivers[receiver].basicTsqlRequestedMode = normalized; }
            if (receiver == 0) { m_basicTsqlRequestedMode = normalized; }
            sendUserCommand(wrap(cmdSetFunction(addr, func::kRepeaterTone, 0)));
            sendUserCommand(wrap(cmdSetToneSquelch(addr, true)));
        }
        return;
    }
    if (normalized != QLatin1String("off") && normalized != QLatin1String("ctcss_tx")) {
        qCWarning(lcIcomCiv) << "refusing unsupported FM tone mode" << mode;
        return;
    }
    const bool on = normalized == QLatin1String("ctcss_tx");
    sendUserCommand(wrap(cmdSetFunction(addr, func::kRepeaterTone, on ? 1 : 0)));
}

void IcomCivBackend::setSliceFmToneRxValue(int receiver, double hz)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    if (!ctcssRxProfileFor(m_model) || !isCanonicalCtcssTone(hz)) {
        qCWarning(lcIcomCiv) << "refusing invalid receive CTCSS frequency" << hz;
        return;
    }
    const auto cmd = cmdSetCtcssTone(m_session ? m_session->civAddress() : 0xA4,
                                     repeaterTone::kRxCtcss, hz);
    sendUserCommand(hasDualReceivers()
        ? receiverCommand(cmd, static_cast<std::uint8_t>(receiver)) : cmd);
}

void IcomCivBackend::setSliceFmDtcs(int receiver, int code, bool txReverse,
                                    bool rxReverse)
{
    if (refuseDeferredSubControl(receiver)) { return; }

    const FmRepeaterProfile* fm = extendedFmReadbackProfileFor(m_model);
    if (!fm || !fm->hasDtcs || !isCanonicalDtcsCode(code)) {
        qCWarning(lcIcomCiv) << "refusing invalid DTCS code" << code;
        return;
    }
    sendUserCommand(cmdSetDtcsTone(
        m_session ? m_session->civAddress() : 0xA4,
        code, txReverse, rxReverse));
}

void IcomCivBackend::setSliceFmToneValue(int receiver, double hz)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
    if (!fm || !fm->hasTxCtcss) {
        return;
    }
    const bool valid = ctcssRxProfileFor(m_model)
        ? isCanonicalCtcssTone(hz)
        : std::isfinite(hz) && hz >= 0.0 && hz <= 299.9;
    if (!valid) {
        qCWarning(lcIcomCiv) << "refusing invalid repeater tone frequency" << hz;
        return;
    }
    const auto cmd = cmdSetRepeaterTone(m_session ? m_session->civAddress() : 0xA4, hz);
    sendUserCommand(hasDualReceivers()
        ? receiverCommand(cmd, static_cast<std::uint8_t>(receiver)) : cmd);
}

void IcomCivBackend::setSliceRepeaterOffsetDir(int receiver, const QString& direction)
{
    if (refuseDeferredSubControl(receiver)) { return; }

    const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
    if (!fm || !fm->hasDuplex) {
        return;
    }
    const QString normalized = direction.trimmed().toLower();
    RepeaterOffsetDirection wireDirection = RepeaterOffsetDirection::Simplex;
    if (normalized == QLatin1String("down")) {
        wireDirection = RepeaterOffsetDirection::Down;
    } else if (normalized == QLatin1String("up")) {
        wireDirection = RepeaterOffsetDirection::Up;
    } else if (normalized != QLatin1String("simplex")) {
        qCWarning(lcIcomCiv) << "refusing invalid repeater offset direction" << direction;
        return;
    }
    m_repeaterOffsetDirection = wireDirection;
    sendUserCommand(cmdSetRepeaterOffsetDirection(
        m_session ? m_session->civAddress() : 0xA4, wireDirection));
}

void IcomCivBackend::setSliceFmRepeaterOffset(int receiver, double hz)
{
    if (refuseDeferredSubControl(receiver)) { return; }

    const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
    if (!fm || !fm->hasDuplex) {
        return;
    }
    if (!std::isfinite(hz) || hz < 0.0 || hz > 99'999'900.0) {
        qCWarning(lcIcomCiv) << "refusing invalid repeater offset" << hz;
        return;
    }
    const int roundedHz = static_cast<int>(std::lround(hz / 100.0) * 100.0);
    m_repeaterOffsetHz = roundedHz;
    sendUserCommand(cmdSetRepeaterOffset(m_session ? m_session->civAddress() : 0xA4,
                                         roundedHz));
}

bool IcomCivBackend::applyMemoryRecallDetails(const MemoryRecallDetails& details)
{
    const MemoryProfile* memory = m_model && profileFor(*m_model).memory
        ? &*profileFor(*m_model).memory : nullptr;
    if (!memory || !m_session) {
        return false;
    }
    if (memory->dialect == MemoryDialect::Ic7300Mk2) {
        if (details.filterPreset < 1 || details.filterPreset > 3) {
            return false;
        }
        const CivMode targetMode = m_pendingMode.value_or(m_mode);
        sendUserCommand(cmdSetVfoMode(m_session->civAddress(), targetMode,
                                      details.dataMode, details.filterPreset));
        return IRadioBackend::applyMemoryRecallDetails(details);
    }
    if (memory->dialect == MemoryDialect::Ic7851) {
        if (details.filterPreset < 1 || details.filterPreset > 3) {
            return false;
        }
        const int receiver = (details.sliceId >= 0 && details.sliceId <= 1)
            ? details.sliceId : m_dualFocus;
        const ReceiverState& state = m_receivers[receiver];
        const CivMode targetMode = m_pendingMode.value_or(state.mode);
        const std::uint8_t dataVariant = details.dataMode
            ? std::max<std::uint8_t>(1, state.data) : std::uint8_t{0};
        if (state.modeKnown) {
            writeDualMode(receiver, targetMode, dataVariant, details.filterPreset);
        } else {
            const std::array<std::uint8_t, 3> value{
                static_cast<std::uint8_t>(targetMode), dataVariant,
                static_cast<std::uint8_t>(details.filterPreset)};
            sendUserCommand(buildFrameSub(m_session->civAddress(), 0x26,
                                          static_cast<std::uint8_t>(receiver), value));
        }
        return IRadioBackend::applyMemoryRecallDetails(details);
    }
    const FmRepeaterProfile* fm = extendedFmReadbackProfileFor(m_model);
    if (!fm) {
        return false;
    }

    const QString normalized = details.toneMode.trimmed().toLower();
    static const std::array<std::pair<std::string_view, std::uint8_t>, 8> kAccessValues{{
        {"off", 0x00}, {"ctcss_tx", 0x01}, {"ctcss_rx", 0x02},
        {"dtcs_txrx", 0x03}, {"dtcs_tx", 0x06},
        {"ctcss_tx_dtcs_rx", 0x07}, {"dtcs_tx_ctcss_rx", 0x08},
        {"ctcss_txrx", 0x09},
    }};
    const auto access = std::ranges::find_if(kAccessValues, [&normalized](const auto& item) {
        return normalized == QString::fromLatin1(
            item.first.data(), static_cast<qsizetype>(item.first.size()));
    });
    if (access == kAccessValues.end()) {
        qCWarning(lcIcomCiv) << "refusing unsupported memory tone mode" << details.toneMode;
        return false;
    }

    const std::uint8_t addr = m_session->civAddress();
    if (details.filterPreset < 1 || details.filterPreset > 3
        || !std::isfinite(details.offsetHz) || details.offsetHz < 0.0
        || details.offsetHz > 99'999'900.0) {
        qCWarning(lcIcomCiv) << "refusing invalid native memory recall fields";
        return false;
    }
    RepeaterOffsetDirection wireDirection = RepeaterOffsetDirection::Simplex;
    if (details.direction == QLatin1String("up")) {
        wireDirection = RepeaterOffsetDirection::Up;
    } else if (details.direction == QLatin1String("down")) {
        wireDirection = RepeaterOffsetDirection::Down;
    } else if (details.direction != QLatin1String("simplex")) {
        qCWarning(lcIcomCiv) << "refusing invalid native memory direction" << details.direction;
        return false;
    }
    const CivMode targetMode = m_pendingMode.value_or(m_mode);
    const bool includeMode = m_pendingMode.has_value()
        || targetMode != m_mode
        || details.dataMode != m_dataMode
        || details.filterPreset != m_filter;
    const auto frames = buildExtendedMemoryRecallFrames(
        addr, targetMode, details.dataMode, details.filterPreset, wireDirection,
        static_cast<int>(std::lround(details.offsetHz / 100.0) * 100.0),
        access->second, details.txToneHz, details.rxToneHz, details.dtcsCode,
        details.dtcsTxReverse, details.dtcsRxReverse, includeMode);
    if (!frames) {
        qCWarning(lcIcomCiv) << "refusing invalid native memory tone fields";
        return false;
    }
    for (const std::vector<std::uint8_t>& frame : *frames) {
        sendUserCommand(frame);
    }
    return true;
}

void IcomCivBackend::publishExtendedRepeaterState()
{
    if (!extendedFmReadbackProfileFor(m_model) || !m_repeaterAccess) {
        return;
    }
    SliceDelta delta;
    delta.fmToneMode = QString::fromLatin1(
        repeaterAccessModeName(*m_repeaterAccess));
    const auto attachDtcs = [this, &delta]() {
        if (m_repeaterDtcsCode) {
            delta.fmDtcsCode = *m_repeaterDtcsCode;
            if (m_repeaterDtcsTxReverse) {
                delta.fmDtcsTxReverse = *m_repeaterDtcsTxReverse;
            }
            if (m_repeaterDtcsRxReverse) {
                delta.fmDtcsRxReverse = *m_repeaterDtcsRxReverse;
            }
        }
    };
    switch (*m_repeaterAccess) {
    case 0x02: // RX CTCSS
        if (m_repeaterRxToneHz) {
            delta.fmToneRxValue = *m_repeaterRxToneHz;
        }
        break;
    case 0x03: // DTCS TX/RX
    case 0x06: // DTCS TX
        attachDtcs();
        break;
    case 0x07: // CTCSS TX, DTCS RX
        if (m_repeaterToneHz) {
            delta.fmToneValue = *m_repeaterToneHz;
        }
        attachDtcs();
        break;
    case 0x08: // DTCS TX, CTCSS RX
        attachDtcs();
        if (m_repeaterRxToneHz) {
            delta.fmToneRxValue = *m_repeaterRxToneHz;
        }
        break;
    case 0x09: // CTCSS TX/RX
        if (m_repeaterToneHz) {
            delta.fmToneValue = *m_repeaterToneHz;
        }
        if (m_repeaterRxToneHz) {
            delta.fmToneRxValue = *m_repeaterRxToneHz;
        }
        break;
    default:
        if (m_repeaterToneHz) {
            delta.fmToneValue = *m_repeaterToneHz;
        }
        break;
    }
    emit sliceChanged(sliceId(), delta);
}

void IcomCivBackend::setTransmitFrequencyCheck(bool on)
{
    if (on && !supportsTransmitFrequencyCheck(m_model)) {
        return;
    }
    if (!on && !supportsTransmitFrequencyCheck(m_model)
        && !m_xfcReleaseRequired && !m_transmitFrequencyCheck) {
        return;
    }
    if (on) {
        m_xfcReleaseRequired = true;
    }
    // Do not deduplicate release. A mouse-up is a fail-safe edge: even if our
    // mirror already says OFF, the radio may have missed the prior write, the
    // front panel may have changed after the last poll, or authoritative model
    // identity may have withdrawn the capability while ON was in flight.
    sendUserCommand(cmdSetTransmitFrequencyCheck(
        m_session ? m_session->civAddress() : 0xA4, on));
}

void IcomCivBackend::setSliceRitEnabled(int sliceId, bool on)
{
    if (hasDualReceivers() && (sliceId < 0 || sliceId > 1)) { return; }

    sendUserCommand(cmdRitEnable(m_session ? m_session->civAddress() : 0xA4, on));
}

void IcomCivBackend::setSliceXitEnabled(int sliceId, bool on)
{
    if (hasDualReceivers() && (sliceId < 0 || sliceId > 1)) { return; }

    sendUserCommand(cmdXitEnable(m_session ? m_session->civAddress() : 0xA4, on));
}

void IcomCivBackend::setSliceRitOffset(int sliceId, int hz)
{
    if (hasDualReceivers() && (sliceId < 0 || sliceId > 1)) { return; }

    // ONE offset register serves both RIT and XIT on this radio — 21 00 is the
    // shift, and 21 01 / 21 02 decide which of receive and transmit it applies
    // to. A caller that expects two independent offsets will not get them.
    sendUserCommand(cmdTuneOffsetHz(m_session ? m_session->civAddress() : 0xA4, hz));
}

// Receive-only mode gate: the wire backstop for every path that can key. WFM on
// the IC-705 is RX-only (#5040), and CI-V cannot confirm a refusal (an ignored
// key request looks like success), so no PTT frame leaves in such a mode by any
// path. Silent apart from the log: RadioModel::refuseKeyInReceiveOnlyMode()
// gates first, tells the operator and rolls back MOX/TUNE (#5106).
// Returns true when the caller must not key.
bool IcomCivBackend::refuseKeyingInReceiveOnlyMode()
{
    const QString neutral = currentNeutralMode();
    if (!modeIsReceiveOnly(*m_model, neutral.toStdString()))
        return false;

    qCWarning(lcIcomTx) << "refusing to key: this radio receives only in" << neutral;
    return true;
}

void IcomCivBackend::setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (m_standbyPhase != StandbyPhase::Idle) { return; }
    if (!TxCoordinator::Command{operation, key}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (key && !m_model->hasTransmit) {
        return; // identity withdrawal must never swallow an unkey
    }

    // A RECEIVE-ONLY MODE DOES NOT KEY, and the refusal is ONE-DIRECTIONAL:
    // gated on the KEY edge only, so an unkey always reaches the radio whatever
    // mode it is in. A guard that could swallow an unkey would be a stuck
    // transmitter, which is far worse than the emission it prevents.
    if (key && hasDualReceivers() && (m_dualRequestedTxReceiver || !m_dualSplit.has_value()
        || !m_receivers[m_dualTxReceiver].modeKnown
        || m_receivers[m_dualTxReceiver].frequencyHz == 0)) {
        emit configurationWarning(QStringLiteral("PTT refused: MAIN/SUB TX selection is pending or mode, frequency or split is unknown. Select a TX receiver again if the radio did not accept the request."));
        return;
    }
    if (key && refuseKeyingInReceiveOnlyMode())
        return;

    applyKeying(key, TxCoordinator::Command{operation, key, completion,
        TxCoordinator::Command::ReplayGroup::Keying});
}

void IcomCivBackend::applyKeying(bool key, const std::optional<TxCoordinator::Command>& command)
{
    // An unfenced call exists only for the one-way identity-withdrawal stop
    // above. Ambiguity remains latched until reconnect, which destroys the
    // serial replay cache; it can neither admit TX nor cross a new session.
    if (key && (!command || !command->permitsDispatch(TxCoordinator::monotonicMs()))) {
        return;
    }
    // TUNE is an audio-source lease, not merely the TUNE button's latch. Every
    // unkey path ends that lease before the PTT-off command leaves: MOX, CW PTT,
    // automation/watchdog release and setTune(false) all converge here.
    const int restoreTunePower = !key ? stopTuneProducer() : -1;
    if (command) {
        m_lastTxOperation = command->operation;
    }

    const qint64 now = nowMs();
    if (key) {
        // Flush any stale pre-key silence frames before opening the live-voice
        // TX gate; keep already-queued TUNE frames or mid-over re-keys intact.
        const bool freshKeyOn = !m_tuning && !m_keyed
            && (!m_pendingPttIntent || !*m_pendingPttIntent);
        if (freshKeyOn) {
            if (m_session) {
                m_session->flushTxAudio();
            }
            if (m_txResampler) {
                m_txResampler->reset();
            }
            m_lastTxAudioSource = TxAudioSource::Microphone;
            updateSessionTxLowLatencyMode();
        }
        // Anchor key-on confirmation deadline on first send so duplicates cannot extend it.
        if (!m_pendingPttIntent || !*m_pendingPttIntent) {
            m_pendingPttAnchorMs = now;
            m_pendingPttUntilMs = now + kPttFastKeyOnWindowMs;
        }
        m_pendingPttIntent = true;
    } else {
        m_pendingPttIntent = false;
        m_pendingPttAnchorMs = now;
        m_pendingPttUntilMs = now + kPttFastKeyOffWindowMs;
        if (m_keyed && !m_monitorConfirmedOff) {
            m_txSpeakerMuteUntilMs = std::max(m_txSpeakerMuteUntilMs, now + kTxMoniTailMs);
        }
    }
    m_pttIncidentReported = false;
    m_lastPttPollMs = now;
    refreshAntennaReplayPermits(now);
    updateReadPipelineWidth();
    sendUserCommand(cmdSetPtt(m_session ? m_session->civAddress() : 0xA4, key),
                    command);
    // Intent is not published as radio state: only the decoded 1C 00 reply
    // (confirming read + 250 ms fallback poll) moves m_keyed, the meters and
    // transmitChanged, so audio consumers never start before the radio is in TX.
    // On the command itself: txAudioGateOpen follows intent, queued TX audio is
    // dropped on unkey, and the derived IC-9700 forward power is zeroed (Po
    // polling stops at unkey). A contradicting readback is republished by onCivFrame.
    if (!key) {
        const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
        for (const std::uint8_t txSub : kTxOnlyMeterSubs) {
            m_civScheduler.cancelQueued(semanticKey(cmdReadMeter(addr, txSub)));
        }
        discardTxTripletBatch();
        clearForwardPower();
    }
    if (!key && m_session) {
        m_session->flushTxAudio();   // queued audio belongs to the transmission that ended
    }
    if (!key && m_txResampler) {
        m_txResampler->reset();
    }
    if (!key) {
        m_lastTxAudioSource = TxAudioSource::Microphone;
        updateSessionTxLowLatencyMode();
    }
    if (restoreTunePower >= 0) {
        setTxPower(restoreTunePower);
    }
}

void IcomCivBackend::clearForwardPower()
{
    if (!m_model) {
        return;
    }

    // CI-V stops Po polling at the unkey edge. Clear only the derived IC-9700
    // estimate; native-watt Icom radios and every other TX meter keep their
    // established idle behavior. Both operator-requested and radio-originated
    // unkeys call this helper, so the model cannot retain the last keyed value.
    emit meterUpdate(QStringLiteral("TX:FWDPWR"), 0.0);
}

void IcomCivBackend::updateSessionTxLowLatencyMode()
{
    if (!m_session) {
        return;
    }
    const bool liveVoice = !m_dataMode && !m_tuning
        && m_lastTxAudioSource == TxAudioSource::Microphone;
    if (m_session->txLowLatencyMode() != liveVoice) {
        m_session->setTxLowLatencyMode(liveVoice);
    }
}

void IcomCivBackend::resetReceiveMeterLeases(bool active)
{
    if (m_receiveSessionEpoch) {
        m_receiveSessionEpoch->active.store(false, std::memory_order_release);
        m_receiveSessionEpoch.reset();
    }
    for (auto& epoch : m_meterDefinitionEpochs) {
        if (epoch) {
            epoch->active.store(false, std::memory_order_release);
            epoch.reset();
        }
    }
    if (active) {
        m_receiveSessionEpoch = std::make_shared<ReceiveDataEpoch>();
    }
}

void IcomCivBackend::ensureReceiveMeterLeases()
{
    if (!m_receiveSessionEpoch || !m_receiveSessionEpoch->current()) {
        m_receiveSessionEpoch = std::make_shared<ReceiveDataEpoch>();
    }
    for (const MeterId id : {MeterId::Power, MeterId::Swr, MeterId::Alc}) {
        const std::size_t idx = static_cast<std::size_t>(id);
        if (!m_meterDefinitionEpochs[idx] || !m_meterDefinitionEpochs[idx]->current()) {
            auto epoch = std::make_shared<ReceiveDataEpoch>();
            epoch->session = m_receiveSessionEpoch;
            m_meterDefinitionEpochs[idx] = std::move(epoch);
        }
    }
}

bool IcomCivBackend::shouldBatchTxTriplet(MeterId id) const noexcept
{
    if (!m_keyed || !MeterPoller::isTxTripletMeter(id)) {
        return false;
    }
    const int visibleCount = static_cast<int>(m_meters.isVisible(MeterId::Power))
        + static_cast<int>(m_meters.isVisible(MeterId::Swr))
        + static_cast<int>(m_meters.isVisible(MeterId::Alc));
    return visibleCount >= 2;
}

bool IcomCivBackend::txTripletComplete() const noexcept
{
    const auto memberReady = [this](MeterId id, bool settled) noexcept {
        return !m_meters.isVisible(id) || settled;
    };
    return memberReady(MeterId::Power, m_txTripletPending.powerSettled)
        && memberReady(MeterId::Swr, m_txTripletPending.swrSettled)
        && memberReady(MeterId::Alc, m_txTripletPending.alcSettled);
}

void IcomCivBackend::markTxTripletSettled(MeterId id)
{
    switch (id) {
    case MeterId::Power:
        m_txTripletPending.powerSettled = true;
        break;
    case MeterId::Swr:
        m_txTripletPending.swrSettled = true;
        break;
    case MeterId::Alc:
        m_txTripletPending.alcSettled = true;
        break;
    default:
        return;
    }
    if (txTripletComplete()) {
        flushTxTripletBatch();
    }
}

void IcomCivBackend::stageTxTripletMeter(MeterId id, double value)
{
    const bool duplicateMember =
        (id == MeterId::Power && (m_txTripletPending.power || m_txTripletPending.powerSettled))
        || (id == MeterId::Swr && (m_txTripletPending.swr || m_txTripletPending.swrSettled))
        || (id == MeterId::Alc && (m_txTripletPending.alc || m_txTripletPending.alcSettled));
    if (duplicateMember) {
        flushTxTripletBatch();
    }

    switch (id) {
    case MeterId::Power:
        m_txTripletPending.power = value;
        m_txTripletPending.powerSettled = true;
        break;
    case MeterId::Swr:
        m_txTripletPending.swr = value;
        m_txTripletPending.swrSettled = true;
        break;
    case MeterId::Alc:
        m_txTripletPending.alc = value;
        m_txTripletPending.alcSettled = true;
        break;
    default:
        return;
    }

    if (txTripletComplete()) {
        flushTxTripletBatch();
        return;
    }
    if (m_txTripletFlushTimer && !m_txTripletFlushTimer->isActive()) {
        m_txTripletFlushTimer->start(kTxTripletFlushFallbackMs);
    }
}

void IcomCivBackend::flushTxTripletBatch()
{
    if (m_txTripletFlushTimer) {
        m_txTripletFlushTimer->stop();
    }
    const PendingTxTriplet pending = m_txTripletPending;
    m_txTripletPending.clear();
    if (!m_connected || !m_keyed || pending.empty()) {
        return;
    }

    ensureReceiveMeterLeases();
    if (!m_receiveSessionEpoch || !m_receiveSessionEpoch->current()) {
        return;
    }

    ReceiveMeterBatch batch;
    batch.lease = m_receiveSessionEpoch;
    batch.receipt = ReceiveReceipt::now();
    batch.samples.reserve(3);
    const auto appendSample = [&](MeterId id, const std::optional<double>& sampleValue) {
        if (!sampleValue || !std::isfinite(*sampleValue)) {
            return;
        }
        const std::size_t idx = static_cast<std::size_t>(id);
        if (idx >= m_meterDefinitionEpochs.size()
            || !m_meterDefinitionEpochs[idx]
            || !m_meterDefinitionEpochs[idx]->current()) {
            return;
        }
        batch.samples.append(ReceiveMeterSample{
            static_cast<quint16>(idx),
            static_cast<float>(*sampleValue),
            m_meterDefinitionEpochs[idx],
        });
    };
    // Emit Power before Swr so MeterModel::swrSampleLive() evaluates SWR
    // against the same-triplet forward power inside one applyValues() pass.
    appendSample(MeterId::Power, pending.power);
    appendSample(MeterId::Swr, pending.swr);
    appendSample(MeterId::Alc, pending.alc);
    if (batch.samples.isEmpty()) {
        return;
    }
    emit receiveMetersReady(batch);
}

void IcomCivBackend::discardTxTripletBatch()
{
    if (m_txTripletFlushTimer) {
        m_txTripletFlushTimer->stop();
    }
    m_txTripletPending.clear();
}

void IcomCivBackend::setTune(bool on, int tunePowerPercent, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (m_standbyPhase != StandbyPhase::Idle) { return; }
    if (!TxCoordinator::Command{operation, on}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    const TxCoordinator::Context context = transmitContext();
    if (on && !context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    // THERE IS NO TUNE-CARRIER COMMAND. `1C 01` is the antenna tuner, which is
    // a different feature and may not even be attached. A steady tune carrier
    // is COMPOSED: set the drive, then key. The mode save/restore that a full
    // implementation needs is deliberately absent here rather than half-done —
    // see the design note.
    if (on) {
        // BEFORE anything is borrowed. The gate lives in setKeying() too, but
        // reaching it from here would already have moved the RF-power setpoint
        // to the tune level and latched m_tuning — leaving the operator's drive
        // overwritten by a carrier that was then refused.
        const QString mode = QString::fromStdString(modeToNeutral(m_mode, m_dataMode));
        const bool cwMode = mode.startsWith(QLatin1String("CW"));
        if ((!capabilities().hasCwTune && cwMode)
            || !m_session || !m_connected || !m_model->hasTransmit
            || refuseKeyingInReceiveOnlyMode()
            || (hasDualReceivers() && (m_dualRequestedTxReceiver || !m_dualSplit.has_value()
                || !m_receivers[m_dualTxReceiver].modeKnown
                || m_receivers[m_dualTxReceiver].frequencyHz == 0))) {
            return;
        }
        m_tuneOperation = operation;
        if (m_tuning) {
            if (tunePowerPercent >= 0) {
                writeTxPowerLevel(tunePowerPercent);
            }
            return;
        }
        m_preTuneTxPowerPercent = m_txPowerPercent;
        if (tunePowerPercent >= 0) {
            writeTxPowerLevel(tunePowerPercent);
        }
        // Raise the tone BEFORE keying, so no part of the keyed window is
        // silent — a tuner sampling that edge can otherwise read infinite SWR.
        m_tuning = true;
        m_civScheduler.setTxActive(true);
        m_tuneContext = context;
        m_tunePhase = 0.0;
        refreshAntennaReplayPermits(nowMs());
        updateSessionTxLowLatencyMode();
        if (m_session) {
            m_session->flushTxAudio();
        }
        // This priming frame intentionally precedes the optimistic keyed edge.
        // Periodic ticks are keyed-gated; keeping the one-shot generator
        // separate prevents that fail-closed guard from deleting the prime.
        queueTuneAudioFrame();
        setKeying(true, operation, completion);
        m_tuneTimer->start();
        return;
    }

    // Unkey BEFORE restoring ordinary RF power. The tune setpoint is temporary
    // and must not become the radio's new operating drive after the carrier.
    setKeying(false, operation, completion);
}

void IcomCivBackend::setTxPower(int percent)
{
    if (!m_model->hasTransmit) { return; }
    // TUNE borrows the one drive register: RF power set meanwhile is what the
    // unkey restores, and the carrier keeps its tune drive.
    if (m_tuning) {
        m_preTuneTxPowerPercent = std::clamp(percent, 0, 100);
        return;
    }
    writeTxPowerLevel(percent);
}

// A carrier whose admission has lapsed takes no drive change.
void IcomCivBackend::setTunePower(int percent)
{
    if (!m_tuning) {
        return;
    }
    // The admission setTune(true) checked: the carrier's operation and this
    // backend's transmit context. The verb returns nothing, so a refusal is logged.
    const qint64 now = TxCoordinator::monotonicMs();
    if (!TxCoordinator::Command{m_tuneOperation, true}.permitsDispatch(now)
        || !transmitContext().permitsDispatch(now)) {
        qCWarning(lcIcomTx) << "Icom: TUNE power" << percent
                            << "% not applied: the TUNE carrier's transmit admission has lapsed";
        return;
    }
    writeTxPowerLevel(percent);
}

void IcomCivBackend::writeTxPowerLevel(int percent)
{
    m_txPowerPercent = std::clamp(percent, 0, 100);
    sendUserCommand(cmdSetLevel(m_session ? m_session->civAddress() : 0xA4,
                                level::kRfPower, percentToLevelRaw(m_txPowerPercent)));
}

QString IcomCivBackend::sendCwText(const QString& text, const TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (!m_model->hasTransmit) {
        return QStringLiteral("transmit is unavailable for this radio profile");
    }
    if (!operation.permitsDispatch(TxCoordinator::monotonicMs())) {
        return QStringLiteral("transmit operation is no longer admitted");
    }
    if (!m_session || !m_connected) {
        return QStringLiteral("radio is not connected");
    }
    if (text.isEmpty()) {
        return QStringLiteral("message is empty");
    }
    if (text.size() > 30) {
        return QStringLiteral("CI-V text keyer messages are limited to 30 characters");
    }

    QByteArray ascii;
    ascii.reserve(text.size());
    static constexpr std::string_view allowed =
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz/'()?=+.\"-@^, :";
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        const char byte = ch.toLatin1();
        if (byte == 0 || allowed.find(byte) == std::string_view::npos) {
            return QStringLiteral("unsupported character at position %1").arg(i + 1);
        }
        ascii.append(byte);
    }

    const std::uint8_t addr = m_session->civAddress();
    queueWrite(cmdSendCwMessage(
                   addr,
                   std::string_view(ascii.constData(),
                                    static_cast<std::size_t>(ascii.size()))),
               "cw.message", IcomCivScheduler::Priority::Operator,
               false, false, TxCoordinator::Command{operation, true, completion,
                   TxCoordinator::Command::ReplayGroup::CwText});
    pumpCiv(nowMs());
    return {};
}

void IcomCivBackend::abortCwText(const TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (!m_session || !m_connected) {
        return;
    }
    queueWrite(cmdAbortCwMessage(m_session->civAddress()), "cw.message",
               IcomCivScheduler::Priority::Emergency, true, true,
               TxCoordinator::Command{operation, false, completion,
                   TxCoordinator::Command::ReplayGroup::CwText});
    pumpCiv(nowMs());
}

void IcomCivBackend::setCwSpeed(int wpm)
{
    const int raw = cwSpeedWpmToRaw(wpm, m_model && profileFor(*m_model).useMk2CwSpeedTable);
    sendUserCommand(cmdSetLevel(m_session ? m_session->civAddress() : 0xA4,
                                level::kKeySpeed, raw));
}

void IcomCivBackend::setCwPitch(int hz)
{
    const int step = profileFor(*m_model).cwPitchStepHz;
    const int clamped = std::clamp(hz, 300, 900);
    const int snapped = 300 + step * std::lround(static_cast<double>(clamped - 300) / step);
    const double scaled = static_cast<double>(snapped - 300) * 255.0 / 600.0;
    const int raw = step > 1 ? static_cast<int>(std::ceil(scaled)) : std::lround(scaled);
    sendUserCommand(cmdSetLevel(m_session ? m_session->civAddress() : 0xA4,
                                level::kCwPitch, raw));
}

void IcomCivBackend::setCwBreakIn(bool on)
{
    if (!m_model->hasTransmit) { return; }
    // The shared control is boolean, but the Icom register is Off/Semi/Full.
    // Preserve the last radio-reported active value so an OFF -> ON round trip
    // restores Full instead of silently demoting it to Semi.
    sendUserCommand(cmdSetFunction(m_session ? m_session->civAddress() : 0xA4,
                                   func::kBreakIn, on ? m_cwBreakInMode : 0));
}

// EVERY registry row a frame belongs to, not the first.
//
// One CI-V frame can carry more than one operator control: 0x06 sets the mode
// AND the filter slot in the same message, and both are real controls with their
// own seam verbs. Returning the first match credited `mode` and left `filter`
// looking unwired on a radio where they cannot be separated.
static void forEachSpecForFrame(const IcomModel& model,
                                const IcomModelProfile& profile,
                                std::uint8_t cmd, std::uint8_t sub, bool hasSub,
                                const std::function<void(const icom::ControlSpec&)>& fn)
{
    // The SET address is the row's identity, but a radio answers a read with its
    // own command and reports a change with a third. Without this a control that
    // is read at connect and reported unsolicited — which is most of the tuning
    // plane — never registered as seen.
    std::uint8_t setCmd = cmd;
    switch (cmd) {
    case cmd::kReadFreq:    case cmd::kSetFreqTrx: setCmd = cmd::kSetFreq; break;
    case cmd::kReadRepeaterOffset: setCmd = cmd::kSetRepeaterOffset; break;
    case cmd::kReadMode:    case cmd::kSetModeTrx: setCmd = cmd::kSetMode; break;
    default: break;
    }

    // A 26 frame states MODE, DATA AND FILTER, so it satisfies three rows, not
    // one. Without this the mode and filter rows read as never-sent the moment
    // writes moved onto 26 — `controls.map` would report two controls
    // unexercised on a session that had just exercised both.
    const bool alsoModeRows = cmd == cmd::kVfoMode && hasSub && sub == vfoMode::kSelected;

    for (const auto& c : icom::controlSpecs(profile)) {
        if (!controlSupported(model, profile, c)) {
            continue;
        }
        if (c.cmd != setCmd && !(alsoModeRows && c.cmd == cmd::kSetMode))
            continue;
        if (c.hasSub && (!hasSub || c.sub != sub))
            continue;
        fn(c);
    }
}

void IcomCivBackend::noteControlSent(std::uint8_t cmd, std::uint8_t sub, bool hasSub)
{
    forEachSpecForFrame(*m_model, profileFor(*m_model), cmd, sub, hasSub,
                        [this](const icom::ControlSpec& c) {
        const QString id = QString::fromUtf8(c.id.data(), static_cast<int>(c.id.size()));
        m_controlsSent.insert(id);
        // We commanded it, so the mirror holds a real value from here on.
        m_controlsValueKnown.insert(id);
    });
}

void IcomCivBackend::noteControlScheduled(std::uint8_t cmd, std::uint8_t sub,
                                          bool hasSub)
{
    forEachSpecForFrame(*m_model, profileFor(*m_model), cmd, sub, hasSub,
                        [this](const icom::ControlSpec& c) {
        const QString id = QString::fromUtf8(c.id.data(), static_cast<int>(c.id.size()));
        m_controlsScheduled.insert(id);
    });
}

void IcomCivBackend::noteControlSeen(std::uint8_t cmd, std::uint8_t sub, bool hasSub)
{
    forEachSpecForFrame(*m_model, profileFor(*m_model), cmd, sub, hasSub,
                        [this](const icom::ControlSpec& c) {
        const QString id = QString::fromUtf8(c.id.data(), static_cast<int>(c.id.size()));
        m_controlsSeen.insert(id);
        // The radio answered for this row, so the decode above adopted its
        // value into the scrub mirror. This is the OTHER half of "we know what
        // this control is set to" — the half that does not require the operator
        // to have touched it. Only sendCiv-issued connect reads reach here;
        // they are the reads whose answers populate the mirrors.
        if (c.wiring != icom::Wiring::SendOnly)
            m_controlsValueKnown.insert(id);
    });
}

QVariantList IcomCivBackend::controlMap() const
{
    const auto sv = [](std::string_view v) {
        return QString::fromUtf8(v.data(), static_cast<int>(v.size()));
    };

    QVariantList out;
    // A DIAGNOSTIC ROW FIRST. Without it an all-false `seenThisSession` column
    // is ambiguous: it looks the same whether the radio is silent, the registry
    // matches nothing, or the observation hook is not running at all. The two
    // counters separate those three.
    {
        QVariantMap diag;
        diag.insert(QStringLiteral("id"), QStringLiteral("_diagnostics"));
        diag.insert(QStringLiteral("framesObserved"), static_cast<qint64>(m_framesObserved));
        diag.insert(QStringLiteral("controlsSeen"), m_controlsSeen.size());
        diag.insert(QStringLiteral("controlsSent"), m_controlsSent.size());
        out.append(diag);
    }
    const IcomModelProfile& profile = profileFor(*m_model);
    for (const auto& c : icom::controlSpecs(profile)) {
        const QString id = sv(c.id);
        const FeatureEvidence* evidence = profile.evidenceFor(c.requiredFeature);
        QVariantMap m;
        m.insert(QStringLiteral("id"), id);
        m.insert(QStringLiteral("label"), sv(c.label));
        m.insert(QStringLiteral("civ"),
                 c.hasSub ? QStringLiteral("%1 %2")
                                .arg(c.cmd, 2, 16, QLatin1Char('0'))
                                .arg(c.sub, 2, 16, QLatin1Char('0'))
                          : QStringLiteral("%1").arg(c.cmd, 2, 16, QLatin1Char('0')));
        m.insert(QStringLiteral("plane"), sv(icom::planeName(c.plane)));
        m.insert(QStringLiteral("encoding"), sv(icom::encodingName(c.encoding)));
        m.insert(QStringLiteral("wiring"), sv(icom::wiringName(c.wiring)));
        m.insert(QStringLiteral("rawRange"),
                 QStringLiteral("%1..%2").arg(c.rawLow).arg(c.rawHigh));
        m.insert(QStringLiteral("neutralRange"),
                 c.neutralUnit.empty()
                     ? QString()
                     : QStringLiteral("%1..%2 %3").arg(c.neutralLow).arg(c.neutralHigh)
                           .arg(sv(c.neutralUnit)));
        m.insert(QStringLiteral("seamVerb"), sv(c.seamVerb));
        m.insert(QStringLiteral("uiTarget"), sv(c.uiTarget));
        m.insert(QStringLiteral("readAtConnect"), c.readAtConnect);
        m.insert(QStringLiteral("supported"), controlSupported(*m_model, profile, c));
        m.insert(QStringLiteral("profileFeature"), sv(featureName(c.requiredFeature)));
        m.insert(QStringLiteral("profileEvidence"),
                 sv(evidenceName(evidence ? evidence->evidence : EvidenceKind::None)));
        if (evidence && !evidence->source.empty()) {
            m.insert(QStringLiteral("profileSource"), sv(evidence->source));
        }
        if (!c.note.empty()) {
            m.insert(QStringLiteral("note"), sv(c.note));
        }

        // OBSERVED, next to declared. The table says what the code intends; these
        // two say what this session has actually put on the wire and taken off
        // it. A row claiming `both` with sent=false and seen=false after a full
        // connect is the interesting case.
        m.insert(QStringLiteral("sentThisSession"), m_controlsSent.contains(id));
        m.insert(QStringLiteral("seenThisSession"), m_controlsSeen.contains(id));

        // The gap, named. Anything other than an empty string here is a finding
        // rather than a description, which is what lets a caller sort by it.
        QString gap;
        if (!controlSupported(*m_model, profile, c)) {
            gap = QStringLiteral("unsupported by the active model profile");
        } else if (c.wiring == icom::Wiring::Declared) {
            gap = QStringLiteral("no code path at all — the constant exists and nothing uses it");
        } else if (c.wiring == icom::Wiring::DecodeOnly && c.seamVerb.empty()) {
            gap = QStringLiteral("readable but not settable — no seam verb reaches this register");
        } else if (c.wiring == icom::Wiring::SendOnly) {
            gap = QStringLiteral("settable but never read back — the control opens at our default, not the radio's");
        } else if (!c.uiTarget.empty() && c.wiring == icom::Wiring::DecodeOnly) {
            gap = QStringLiteral("the UI control exists and reaches no register");
        }
        m.insert(QStringLiteral("gap"), gap);
        out.append(m);
    }
    return out;
}

QVariantMap IcomCivBackend::profileMap() const
{
    const auto sv = [](std::string_view v) {
        return QString::fromUtf8(v.data(), static_cast<int>(v.size()));
    };
    const IcomModelProfile& profile = profileFor(*m_model);
    QVariantMap out;
    out.insert(QStringLiteral("model"), sv(m_model->name));
    out.insert(QStringLiteral("modelId"),
               QStringLiteral("0x%1").arg(m_civModelId, 2, 16, QLatin1Char('0')));
    out.insert(QStringLiteral("civAddress"),
               QStringLiteral("0x%1").arg(m_session ? m_session->civAddress() : m_civSeedAddress,
                                         2, 16, QLatin1Char('0')));
    out.insert(QStringLiteral("supportedBringup"), profile.supportedBringup);
    out.insert(QStringLiteral("guideRevision"), sv(profile.guideRevision));
    out.insert(QStringLiteral("voxDelaySetItem"), profile.setMenu.voxDelayItem);
    out.insert(QStringLiteral("civTransceiveSetItem"), profile.setMenu.civTransceiveItem);
    // Kept with the existing profile diagnostic so offline evidence cannot
    // be mistaken for a live receiver/channel-mapping qualification.
    QVariantList features;
    for (const FeatureEvidence& feature : profile.features) {
        QVariantMap row;
        row.insert(QStringLiteral("feature"), sv(featureName(feature.feature)));
        row.insert(QStringLiteral("supported"), feature.evidence != EvidenceKind::None);
        row.insert(QStringLiteral("evidence"), sv(evidenceName(feature.evidence)));
        row.insert(QStringLiteral("source"), sv(feature.source));
        features.append(row);
    }
    out.insert(QStringLiteral("features"), features);
    if (profile.fmRepeater) {
        QVariantMap fm;
        fm.insert(QStringLiteral("dialect"),
                  profile.fmRepeater->dialect == FmRepeaterDialect::Extended
                      ? QStringLiteral("extended") : QStringLiteral("basic"));
        fm.insert(QStringLiteral("duplex"), profile.fmRepeater->hasDuplex);
        fm.insert(QStringLiteral("txCtcss"), profile.fmRepeater->hasTxCtcss);
        fm.insert(QStringLiteral("rxCtcss"), profile.fmRepeater->hasRxCtcss);
        fm.insert(QStringLiteral("dtcs"), profile.fmRepeater->hasDtcs);
        fm.insert(QStringLiteral("xfc"), profile.fmRepeater->hasXfc);
        fm.insert(QStringLiteral("txFrequencyReadback"),
                  profile.fmRepeater->hasTxFrequencyReadback);
        QStringList accessModes;
        for (const std::string_view mode : profile.fmRepeater->accessModes) {
            accessModes.append(sv(mode));
        }
        fm.insert(QStringLiteral("accessModes"), accessModes);
        out.insert(QStringLiteral("fmRepeater"), fm);
    }
    if (profile.rxAntenna) {
        QVariantMap rxAntenna;
        rxAntenna.insert(QStringLiteral("selectable"), profile.rxAntenna->selectable);
        rxAntenna.insert(QStringLiteral("readbackAvailable"),
                         profile.rxAntenna->readbackAvailable);
        out.insert(QStringLiteral("rxAntenna"), rxAntenna);
    }
    QVariantMap scope;
    if (hasSelectedBandDualwatch()) {
        out.insert(QStringLiteral("dualWatch"), m_dualWatch ? QVariant(*m_dualWatch) : QVariant());
        out.insert(QStringLiteral("lanOutput"), m_lanOutput);
        out.insert(QStringLiteral("selectedBand"), m_selectedBand ? QVariant(int(*m_selectedBand)) : QVariant());
        out.insert(QStringLiteral("scopeSource"), m_confirmedScopeSource ? QVariant(int(*m_confirmedScopeSource)) : QVariant());
        out.insert(QStringLiteral("scopeFrameSource"), m_scopeSelectorSeenAtMs ? QVariant(int(m_scopeSelector)) : QVariant());
        scope.insert(QStringLiteral("enabled"), m_scopeEnabled ? QVariant(*m_scopeEnabled) : QVariant());
        scope.insert(QStringLiteral("outputEnabled"), m_scopeOutputEnabled ? QVariant(*m_scopeOutputEnabled) : QVariant());
    }
    scope.insert(QStringLiteral("center"), profile.scope.center);
    scope.insert(QStringLiteral("fixed"), profile.scope.fixed);
    scope.insert(QStringLiteral("scrollCenter"), profile.scope.scrollCenter);
    scope.insert(QStringLiteral("scrollFixed"), profile.scope.scrollFixed);
    scope.insert(QStringLiteral("sweepSpeed"), profile.scope.hasSweepSpeed);
    out.insert(QStringLiteral("scope"), scope);
    if (profile.gps) {
        QVariantMap gps;
        gps.insert(QStringLiteral("ntpEnabledSetItem"), profile.gps->ntpEnabledItem);
        gps.insert(QStringLiteral("ntpServerSetItem"), profile.gps->ntpServerItem);
        gps.insert(QStringLiteral("timeCorrectSetItem"), profile.gps->timeCorrectItem);
        gps.insert(QStringLiteral("ntpAccess"), profile.gps->hasNtpAccess);
        out.insert(QStringLiteral("gps"), gps);
    }
    if (hasDualReceivers()) {
        QVariantList receivers;
        for (int receiver = 0; receiver < 2; ++receiver) {
            const ReceiverState& state = m_receivers[receiver];
            receivers.append(QVariantMap{
                {QStringLiteral("id"), receiver},
                {QStringLiteral("name"), receiver == 0 ? QStringLiteral("MAIN") : QStringLiteral("SUB")},
                {QStringLiteral("frequencyHz"), QVariant::fromValue<qulonglong>(state.frequencyHz)},
                {QStringLiteral("dataVariant"), state.data},
                {QStringLiteral("filter"), state.filter},
                {QStringLiteral("scopeBins"), state.scope.geometry().points},
                {QStringLiteral("scopeMode"), static_cast<int>(state.scopeMode)},
                {QStringLiteral("visible"), state.visible},
                {QStringLiteral("scopeEdgeSlot"), state.edgeSlot},
                {QStringLiteral("borrowedEdgeSlot"), state.borrowedSlot},
                {QStringLiteral("monitorPan"), state.monitorPan},
                {QStringLiteral("monitorMute"), state.monitorMute},
                {QStringLiteral("scopeFrames"), QVariant::fromValue<qulonglong>(state.scopeFrames)},
                {QStringLiteral("scopeAgeMs"), state.scopeFrames ? nowMs() - state.lastScopeAtMs : -1},
                {QStringLiteral("audioFrames"), QVariant::fromValue<qulonglong>(state.audioFrames)},
                {QStringLiteral("audioRms"), state.audioRms},
                {QStringLiteral("centerHz"), static_cast<qlonglong>(state.centerHz)},
                {QStringLiteral("halfSpanHz"), static_cast<qlonglong>(state.spanHz)}});
        }
        out.insert(QStringLiteral("receivers"), receivers);
        QVariantList presets;
        for (const auto& [key, value] : m_dualSavedPresets) {
            presets.append(QVariantMap{{QStringLiteral("range"), key.first}, {QStringLiteral("slot"), key.second},
                {QStringLiteral("originalLowerHz"), QVariant::fromValue<qulonglong>(value.lowerHz)},
                {QStringLiteral("originalUpperHz"), QVariant::fromValue<qulonglong>(value.upperHz)}});
        }
        out.insert(QStringLiteral("borrowedScopePresets"), presets);
        QVariantList observedPresets;
        for (const auto& [key, value] : m_dualObservedPresets) {
            observedPresets.append(QVariantMap{{QStringLiteral("range"), key.first}, {QStringLiteral("slot"), key.second},
                {QStringLiteral("lowerHz"), QVariant::fromValue<qulonglong>(value.lowerHz)},
                {QStringLiteral("upperHz"), QVariant::fromValue<qulonglong>(value.upperHz)}});
        }
        out.insert(QStringLiteral("scopePresetValues"), observedPresets);
        out.insert(QStringLiteral("scopeRestoring"), m_dualRestoring);
        out.insert(QStringLiteral("subOpening"), m_dualPanOpening);
        out.insert(QStringLiteral("subClosing"), m_dualPanClosing);
        out.insert(QStringLiteral("dualWatchOwned"), m_dualWatchOwned);
        out.insert(QStringLiteral("txReceiver"), m_dualTxReceiver);
        if (m_dualRequestedTxReceiver) { out.insert(QStringLiteral("pendingTxReceiver"), *m_dualRequestedTxReceiver); }
        if (m_dualTxFrequencyHz) { out.insert(QStringLiteral("txFrequencyHz"), static_cast<qint64>(*m_dualTxFrequencyHz)); }
        QVariantList inputs;
        const auto mod = currentModulationProfile();
        for (int variant = 0; variant < 4; ++variant) {
            const int item = variant == 0 ? mod->dataOffInputItem
                : profileFor(*m_model).dualReceiver->dataInputItems[variant - 1];
            QVariantMap input{{QStringLiteral("variant"), variant}, {QStringLiteral("item"), item}};
            if (m_dualModInputs[variant] >= 0) {
                input.insert(QStringLiteral("value"), m_dualModInputs[variant]);
                for (const auto& choice : mod->choices) {
                    if (choice.value == m_dualModInputs[variant]) {
                        input.insert(QStringLiteral("source"), QString::fromUtf8(choice.label.data(), choice.label.size()));
                    }
                }
            }
            inputs.append(input);
        }
        out.insert(QStringLiteral("modulationInputs"), inputs);
        out.insert(QStringLiteral("dualWatch"), m_dualWatch ? QVariant(*m_dualWatch) : QVariant());
        out.insert(QStringLiteral("lanOutput"), m_lanOutput);
        out.insert(QStringLiteral("rxChannels"), m_session ? m_session->rxChannels() : 0);
        out.insert(QStringLiteral("hardwareQualified"), false);
    }
    return out;
}

QVariantMap IcomCivBackend::repeaterStateMap() const
{
    QVariantMap out;
    out.insert(QStringLiteral("model"), QString::fromUtf8(
        m_model->name.data(), static_cast<int>(m_model->name.size())));
    out.insert(QStringLiteral("supported"),
               extendedFmReadbackProfileFor(m_model) != nullptr);
    if (!extendedFmReadbackProfileFor(m_model)) {
        return out;
    }
    if (m_repeaterAccess) {
        out.insert(QStringLiteral("accessMode"), QString::fromLatin1(
                       repeaterAccessModeName(*m_repeaterAccess)));
    }
    if (m_repeaterToneHz) {
        out.insert(QStringLiteral("txCtcssHz"), *m_repeaterToneHz);
    }
    if (m_repeaterRxToneHz) {
        out.insert(QStringLiteral("rxCtcssHz"), *m_repeaterRxToneHz);
    }
    if (m_repeaterDtcsCode) {
        out.insert(QStringLiteral("dtcsCode"), *m_repeaterDtcsCode);
    }
    if (m_repeaterDtcsTxReverse) {
        out.insert(QStringLiteral("dtcsTxReverse"),
                   *m_repeaterDtcsTxReverse);
    }
    if (m_repeaterDtcsRxReverse) {
        out.insert(QStringLiteral("dtcsRxReverse"),
                   *m_repeaterDtcsRxReverse);
    }
    if (m_repeaterTxFrequencyHz) {
        out.insert(QStringLiteral("txFrequencyHz"),
                   static_cast<qulonglong>(*m_repeaterTxFrequencyHz));
    }
    return out;
}

// The meter half of the registry: every 0x15 subcommand polled, its published
// scale, and `ageMs` since its last reading — the field that distinguishes a
// working meter from one that is defined but never fed
// (docs/radio-certification.md). TX-only meters read -1 while receiving and are
// labelled as such.
QVariantList IcomCivBackend::meterMap() const
{
    if (hasSelectedBandDualwatch()) {
        return {};
    }
    const auto sv = [](std::string_view v) {
        return QString::fromUtf8(v.data(), static_cast<int>(v.size()));
    };
    const qint64 now = nowMs();
    const IcomModelProfile& profile = profileFor(*m_model);

    QVariantList out;
    for (const auto& m : allMeterSpecs()) {
        if (m.id == MeterId::CompositeSquelch) {
            continue;
        }
        if ((m.id == MeterId::Vd
             && !hasVoltageCalibration(profile.meters.calibration))
            || (m.id == MeterId::Id
                && !hasCurrentCalibration(profile.meters.calibration))) {
            continue;
        }
        QVariantMap r;
        r.insert(QStringLiteral("id"), QStringLiteral("%1:%2").arg(sv(m.source), sv(m.name)));
        r.insert(QStringLiteral("civ"),
                 QStringLiteral("%1 %2")
                     .arg(m.cmd, 2, 16, QLatin1Char('0'))
                     .arg(m.sub, 2, 16, QLatin1Char('0')));
        QString unit = sv(m.unit);
        double high = m.high;
        if (m.id == MeterId::Power) {
            const std::span<const CurvePoint> curve = powerCurveFor(*m_model);
            if (curve.empty()) {
                unit = QStringLiteral("Percent");
                high = 100.0;
            } else {
                high = curve.back().value;
            }
            if (profile.meters.powerConversion
                == MeterCalibrationProfile::PowerConversion::RelativePercentOfBandRating) {
                high = bandRatedPowerWatts(*m_model, m_frequencyHz).value_or(0.0);
                r.insert(QStringLiteral("basis"),
                         QStringLiteral("derived: relative Po percent x active-band rated watts"));
            }
        } else if (m.id == MeterId::Vd) {
            high = profile.meters.voltageFullScaleVolts;
        } else if (m.id == MeterId::Id) {
            high = profile.meters.currentFullScaleAmps;
        }
        const int pollMs = m_meters.pollIntervalMs(m.id);
        r.insert(QStringLiteral("unit"), unit);
        r.insert(QStringLiteral("range"), QStringLiteral("%1..%2").arg(m.low).arg(high));
        r.insert(QStringLiteral("pollMs"), pollMs);
        r.insert(QStringLiteral("when"),
                 m.when == MeterWhen::RxOnly   ? QStringLiteral("rx-only")
                 : m.when == MeterWhen::TxOnly ? QStringLiteral("tx-only")
                                               : QStringLiteral("always"));
        r.insert(QStringLiteral("visible"), m_meters.isVisible(m.id));

        const qint64 at = m_meters.lastReadingAtMs(m.id);
        const qint64 age = at > 0 ? now - at : -1;
        r.insert(QStringLiteral("ageMs"), age);
        r.insert(QStringLiteral("status"),
                 age < 0
                     ? (m.when == MeterWhen::TxOnly
                            ? QStringLiteral("IDLE — transmit-only, correct while receiving")
                            : QStringLiteral("NEVER FED — defined and no reading has ever arrived"))
                 : age > 5 * pollMs
                     ? QStringLiteral("STALE — last reading is far older than its own poll interval")
                     : QStringLiteral("LIVE"));
        out.append(r);
    }
    return out;
}

QVariantMap IcomCivBackend::controlScrub(const QString& filter)
{
    const auto sv = [](std::string_view v) {
        return QString::fromUtf8(v.data(), static_cast<int>(v.size()));
    };

    QVariantMap out;
    if (!m_session || !m_connected) {
        out.insert(QStringLiteral("error"), QStringLiteral("not connected"));
        return out;
    }

    // NEVER THESE. Two of them transmit and the third powers the radio off over
    // a link that cannot power it back on. A scrub that has to be supervised is
    // a scrub nobody runs.
    static const QSet<QString> kNeverScrub = {
        QStringLiteral("ptt"), QStringLiteral("tuner"), QStringLiteral("power"),
    };

    QVariantList rows;
    int checked = 0, reached = 0, skipped = 0;
    const auto& profile = profileFor(*m_model);
    for (const auto& c : icom::controlSpecs(profile)) {
        if (!controlSupported(*m_model, profile, c)) {
            continue;
        }
        const QString id = sv(c.id);
        if (kNeverScrub.contains(id))
            continue;
        if (!filter.isEmpty() && id != filter
            && sv(icom::planeName(c.plane)) != filter)
            continue;
        // Only rows we CLAIM to send. A declared-only or decode-only row has
        // nothing to drive, and reporting it as failed would confuse a missing
        // implementation with a broken one — the map already names those.
        if (c.wiring != icom::Wiring::Both && c.wiring != icom::Wiring::SendOnly)
            continue;
        if (c.seamVerb.empty())
            continue;

        ++checked;
        m_controlsSent.remove(id);
        m_controlsScheduled.remove(id);

        // DRIVE IT THROUGH THE SEAM, with a value that changes nothing.
        //
        // Re-asserting the current value is the whole trick: the question is
        // "does this intent reach the wire", not "does the radio obey", and a
        // scrub that moved every control would leave the operator's radio
        // rearranged.
        const bool driven = scrubDrive(c);
        const bool onWire = m_controlsSent.contains(id);
        const bool scheduled = m_controlsScheduled.contains(id);
        const bool linked = onWire || scheduled;
        if (linked)
            ++reached;
        else if (!driven)
            ++skipped;

        QVariantMap r;
        r.insert(QStringLiteral("id"), id);
        r.insert(QStringLiteral("civ"),
                 c.hasSub ? QStringLiteral("%1 %2")
                                .arg(c.cmd, 2, 16, QLatin1Char('0'))
                                .arg(c.sub, 2, 16, QLatin1Char('0'))
                          : QStringLiteral("%1").arg(c.cmd, 2, 16, QLatin1Char('0')));
        r.insert(QStringLiteral("seamVerb"), sv(c.seamVerb));
        r.insert(QStringLiteral("reachedWire"), onWire);
        r.insert(QStringLiteral("reachedScheduler"), scheduled);
        r.insert(QStringLiteral("status"),
                 linked    ? QStringLiteral("LINKED")
                 : !driven ? QStringLiteral("NOT-TESTED")
                           : QStringLiteral("BROKEN"));
        r.insert(QStringLiteral("verdict"),
                 onWire
                     ? QStringLiteral("the seam verb put this command on the wire")
                 : scheduled
                     ? QStringLiteral("the seam verb admitted this exact command to the CI-V "
                                      "scheduler; wait for `civ scheduler` idle with no new "
                                      "timeout to prove dispatch and readback")
                 : !driven
                     ? QStringLiteral("no safe way to re-assert this without changing "
                                      "the operator's setting — not a fault, not a pass")
                     : QStringLiteral("the seam verb ran and emitted NO frame — the "
                                      "intent reaches nothing"));
        rows.append(r);
    }

    out.insert(QStringLiteral("checked"), checked);
    out.insert(QStringLiteral("linked"), reached);
    out.insert(QStringLiteral("notTested"), skipped);
    out.insert(QStringLiteral("broken"), checked - reached - skipped);
    out.insert(QStringLiteral("rows"), rows);
    out.insert(QStringLiteral("note"),
               QStringLiteral("Each control is re-asserted at its CURRENT value, so nothing "
                              "on the radio moves. PTT, the antenna tuner and power-off are "
                              "never scrubbed. Scheduler admission is reported separately "
                              "from physical dispatch; finish the proof with `civ scheduler`."));
    return out;
}

// Re-assert one control at its current value. Returns false (NOT-TESTED, a
// third outcome distinct from sent / sent-nothing) when there is no safe way to
// drive the row: no tracked value, or a guard needing the operator's setting
// changed. The NR/NB/notch dedupe sentinels are cleared first so the unchanged
// value actually reaches the wire and the frame is observable.
bool IcomCivBackend::scrubDrive(const icom::ControlSpec& c)
{
    const int slice = sliceId();
    const QString pan = panId();
    const QString id = QString::fromUtf8(c.id.data(), static_cast<int>(c.id.size()));

    // Until the radio has answered for this row or we have commanded it, the
    // mirror holds a construction default (0 % gain, switches off), and
    // re-asserting it would silently write that default to the radio. Report
    // NOT-TESTED instead; normally the connect-time read burst establishes
    // every row, so this fires only when a read was lost.
    if (!m_controlsValueKnown.contains(id))
        return false;

    if (id == QLatin1String("rf.gain"))  { setPanRfGain(pan, m_rfGainPercent); return true; }
    if (id == QLatin1String("preamp"))   { reassertPanPreampWireStep(m_preampStep); return true; }
    if (id == QLatin1String("atten")) {
        if (attenStepsFor(*m_model, m_frequencyHz).size() <= 1) { return false; }
        setPanAttenuator(pan, m_attenStep);
        return true;
    }
    if (id == QLatin1String("rx.antenna")) {
        setSliceRxAntenna(slice, m_rxAntennaExternal
                                   ? QStringLiteral("RX-ANT")
                                   : QStringLiteral("ANT1"));
        return true;
    }
    if (id == QLatin1String("squelch"))  { setSliceSquelch(slice, m_squelchOn, m_squelchPercent); return true; }
    if (id == QLatin1String("agc"))      { setSliceAgc(slice, m_agcMode, 0); return true; }
    if (id == QLatin1String("tx.power")) { writeTxPowerLevel(m_txPowerPercent); return true; }
    if (id == QLatin1String("mic.gain")) {
        const auto mod = currentModulationProfile();
        const int activeInput = m_dataMode ? m_dataModInput : m_dataOffModInput;
        if (mod && mod->phoneLevelFollowsNetworkInput
            && activeInput == mod->networkOnlyValue) {
            if (m_networkModLevelPercent < 0) {
                qCWarning(lcIcomTx)
                    << "mic.gain scrub skipped: LAN MOD readback is not established";
                return false;
            }
            setMicGain(m_networkModLevelPercent);
            // The shared seam verb is logically mic.gain even though this
            // model routes it to SET 0114.  The generic cmd/sub registry sees
            // the physical 14 0B row or the SET row, so retain the logical
            // alias explicitly for the scrub verdict.
            m_controlsScheduled.insert(id);
            return true;
        }
        setMicGain(m_micGainPercent);
        return true;
    }
    if (id == QLatin1String("mod.input.dataoff")) {
        // Re-assert the CURRENT selection, which is the whole scrub contract:
        // the question is whether the intent reaches the wire, not whether the
        // radio obeys. Falls through to NOT-TESTED on a model with no verified
        // SET-menu map, or before the readback has landed — there is no safe
        // value to send in either case, and inventing one would move the
        // operator's radio.
        const auto mod = currentModulationProfile();
        if (!mod || m_dataOffModInput < 0)
            return false;
        sendUserCommand(cmdWriteSetting(
            m_session ? m_session->civAddress() : m_model->civAddress,
            mod->dataOffInputItem,
            static_cast<std::uint8_t>(m_dataOffModInput)));
        return true;
    }
    if (id == QLatin1String("monitor") || id == QLatin1String("monitor.level")) {
        m_monitorSent = -1;
        setTxMonitor(m_monitorOn, m_monitorLevelPercent);
        return true;
    }
    if (id == QLatin1String("af.gain"))  { setSliceAudioGain(slice, m_afGainPercent); return true; }

    if (id == QLatin1String("vox") || id == QLatin1String("vox.gain")) {
        m_voxEnableSent = -1;   // defeat the dedupe; the value is unchanged
        setVox(m_voxOn, m_voxLevelPercent, m_voxDelayMs);
        return true;
    }
    if (id == QLatin1String("rit.enable")) { setSliceRitEnabled(slice, m_ritOn); return true; }
    if (id == QLatin1String("xit.enable")) { setSliceXitEnabled(slice, m_xitOn); return true; }
    if (id == QLatin1String("rit.offset")) { setSliceRitOffset(slice, m_ritOffsetHz); return true; }
    if (id == QLatin1String("repeater.tone")) {
        if (!m_repeaterToneOn) {
            return false;
        }
        setSliceFmToneMode(slice, *m_repeaterToneOn
                                     ? QStringLiteral("ctcss_tx")
                                     : QStringLiteral("off"));
        return true;
    }
    if (id == QLatin1String("repeater.tone.frequency")) {
        if (!m_repeaterToneHz) {
            return false;
        }
        setSliceFmToneValue(slice, *m_repeaterToneHz);
        return true;
    }
    if (id == QLatin1String("repeater.shift")) {
        if (!m_repeaterOffsetDirection) {
            return false;
        }
        const QString direction = *m_repeaterOffsetDirection == RepeaterOffsetDirection::Down
            ? QStringLiteral("down")
            : *m_repeaterOffsetDirection == RepeaterOffsetDirection::Up
            ? QStringLiteral("up") : QStringLiteral("simplex");
        setSliceRepeaterOffsetDir(slice, direction);
        return true;
    }
    if (id == QLatin1String("repeater.offset")) {
        if (!m_repeaterOffsetHz) {
            return false;
        }
        setSliceFmRepeaterOffset(slice, *m_repeaterOffsetHz);
        return true;
    }

    if (id == QLatin1String("nr") || id == QLatin1String("nr.level")) {
        // UNKNOWN IS NOT OFF, and this is the guard that says so.
        //
        // -1 means the connect-time read never came back — which on the lossy
        // link this backend exists for is one lost datagram. Treating it as off
        // makes the scrub SEND "off": an operator with NR running has it
        // switched off by a check documented to leave the radio untouched, and
        // the row is reported LINKED because the intent did reach the wire.
        // NOT-TESTED is the honest answer, and the scrub already has that state.
        if (m_nrEnableSent < 0)
            return false;
        // The LEVEL is only sent while the function is on — the register
        // survives the function being switched off, so pushing it while
        // disabled would change what the operator gets back on re-enable.
        if (id.endsWith(QLatin1String(".level")) && m_nrEnableSent != 1)
            return false;
        // CAPTURE THE STATE BEFORE CLEARING THE SENTINEL. Reading it after the
        // assignment yields -1, which is not 1, so the scrub asked for NR OFF —
        // a read-only diagnostic that switched off the operator's noise
        // reduction and then reported the row LINKED, because the intent did
        // reach the wire. The three branches below get this right.
        const bool on = m_nrEnableSent == 1;
        m_nrEnableSent = -1;
        setSliceNoiseReduction(slice, on, m_nrLevelPercent);
        return true;
    }
    if (id == QLatin1String("nb") || id == QLatin1String("nb.level")) {
        // Unknown is not off — see the nr branch above.
        if (m_nbEnableSent < 0)
            return false;
        if (id.endsWith(QLatin1String(".level")) && m_nbEnableSent != 1)
            return false;
        const bool on = m_nbEnableSent == 1;
        m_nbEnableSent = -1;
        setSliceNoiseBlanker(slice,
                             on ? AetherSDR::NoiseBlankerKind::Impulse
                                : AetherSDR::NoiseBlankerKind::Off,
                             m_nbLevelPercent, AetherSDR::kDefaultNoiseBlankerFill);
        return true;
    }
    if (id == QLatin1String("anf")) {
        // Unknown is not off — see the nr branch above.
        if (m_anfEnableSent < 0)
            return false;
        const bool on = m_anfEnableSent == 1;
        m_anfEnableSent = -1;
        setSliceAutoNotch(slice, on);
        return true;
    }
    if (id == QLatin1String("notch") || id == QLatin1String("notch.pos")) {
        // Unknown is not off — see the nr branch above.
        if (m_mnEnableSent < 0)
            return false;
        const bool on = m_mnEnableSent == 1;
        m_mnEnableSent = -1;
        setSliceManualNotch(slice, on, m_notchPosPercent);
        return true;
    }
    if (id == QLatin1String("comp") || id == QLatin1String("comp.level")) {
        // Same shape: 14 0E only goes out while the compressor is enabled.
        if (id.endsWith(QLatin1String(".level")) && !m_compEnable)
            return false;
        setSpeechProcessor(m_compEnable, m_compLevel);
        return true;
    }

    if (id == QLatin1String("freq")) {
        // The DECODED frequency, not our last intent: this is read at connect,
        // so it is populated even in a session where nothing has tuned yet.
        if (m_frequencyHz <= 0)
            return false;
        setSliceFrequency(slice, static_cast<double>(m_frequencyHz));
        return true;
    }
    // No verified 0x26 means there is no frame that can carry data.mode. Report
    // NOT-TESTED, not MISSING after driving an unrelated bare 0x06 mode write.
    if (id == QLatin1String("data.mode")
        && !profileFor(*m_model).supports(IcomFeature::VfoMode))
        return false;
    if (id == QLatin1String("mode") || id == QLatin1String("filter")
        || id == QLatin1String("data.mode")) {
        // data.mode rides the same verb: setSliceMode states mode, DATA and
        // slot in one 26 frame, so re-asserting the mode re-asserts the DATA
        // flag with it and the scrub sees it go out. The round-trip guard below
        // is what makes that safe — m_dataMode is now the RADIO's reported
        // state, so the re-assertion carries what the radio said rather than a
        // client guess.
        const QString m = currentNeutralMode();
        if (m.isEmpty())
            return false;
        // ONLY IF THE NAME ROUND-TRIPS. The neutral vocabulary is smaller than
        // the radio's: RTTY and RTTY-R both come back as DIGL/DIGU, so
        // re-asserting the neutral name on a radio in RTTY would command it to
        // LSB-D — a scrub documented as leaving the radio untouched changing
        // the operating mode. Where the round trip is lossy there is no way to
        // re-assert what the radio is in, which is what NOT-TESTED means.
        bool data = false;
        const auto civ = modeFromNeutral(m.toStdString(), data);
        if (!civ || *civ != m_mode || data != m_dataMode)
            return false;
        setSliceMode(slice, m);
        return true;
    }

    // scope.span short-circuits a request for the span it is already on, and
    // getting past that would mean actually zooming the operator's display.
    // rit.*, scope.onoff/output/reference track no current value, so
    // re-asserting one would invent it.
    return false;
}

void IcomCivBackend::traceCiv(bool outbound, std::span<const std::uint8_t> frame,
                              bool routine)
{
    QString hex;
    hex.reserve(static_cast<int>(frame.size()) * 3);
    for (std::uint8_t b : frame) {
        if (!hex.isEmpty())
            hex += QLatin1Char(' ');
        hex += QStringLiteral("%1").arg(b, 2, 16, QLatin1Char('0'));
    }
    m_civTrace.push_back({nowMs(), outbound, routine, hex});
    while (m_civTrace.size() > kCivTraceMax)
        m_civTrace.pop_front();

    // Also to the log, which outlives the backend. Decode the command and
    // subcommand alongside the raw bytes: `1a 06` means nothing to a reader
    // scanning a log, and the whole point of switching this on is to answer
    // "did the 1A 06 query go out, and did the radio answer it".
    if (lcIcomCiv().isDebugEnabled()) {
        // The two call sites pass different layouts:
        //   TX (sendUserCommand): FE FE <to> <from> <cmd> [<sub>] <data…> FD -> cmd at 4
        //   RX (onCivFrame):      <cmd> [<sub>] <data…> (envelope dropped)   -> cmd at 0
        const std::size_t cmdIdx = outbound ? 4 : 0;
        const std::size_t endIdx = (outbound && !frame.empty() && frame.back() == kCivEom)
            ? frame.size() - 1
            : frame.size();
        QString tag;
        if (endIdx > cmdIdx) {
            const std::uint8_t c = frame[cmdIdx];
            tag = QStringLiteral(" cmd=%1").arg(c, 2, 16, QLatin1Char('0'));
            // Which commands carry a subcommand is a per-command fact, and
            // commandHasSubcommand() is the single list parseFrame() decodes
            // by. Keeping a second copy here would let the two drift, and a
            // drift would label command 0x05's first frequency digit as a
            // subcommand — the wrong-but-plausible output this tag exists to
            // avoid.
            if (endIdx > cmdIdx + 1 && commandHasSubcommand(c)
                && frame[cmdIdx + 1] != kCivEom) {
                tag += QStringLiteral(" sub=%1")
                           .arg(frame[cmdIdx + 1], 2, 16, QLatin1Char('0'));
            }
        }
        qCDebug(lcIcomCiv).noquote().nospace()
            << (outbound ? "TX -> " : "RX <- ") << hex << tag;
    }
}

QVariantList IcomCivBackend::civTrace(bool includeRoutine) const
{
    const std::int64_t now = nowMs();
    QVariantList out;
    for (const auto& e : m_civTrace) {
        // ROUTINE POLL TRAFFIC IS HIDDEN BY DEFAULT, and this was learned by
        // using the tool: the very first real trace buried the one frame that
        // mattered under ~12 meter replies per second. The scope sweeps were
        // already excluded for the same reason; these are the rest of the
        // heartbeat — 15 xx meter answers and the 1C 00 transmit-state poll.
        //
        // Hidden, not dropped: `civ trace all` still returns them, because
        // "the meters stopped answering" is itself a diagnosis and needs them.
        if (!includeRoutine && e.routine) {
            continue;
        }
        QVariantMap m;
        // AGE, not a wall clock. The consumer is an agent correlating a reply
        // with a command it just sent, and "12 ms ago" answers that directly.
        m.insert(QStringLiteral("ageMs"), static_cast<qint64>(now - e.atMs));
        m.insert(QStringLiteral("dir"), e.outbound ? QStringLiteral("tx")
                                                   : QStringLiteral("rx"));
        m.insert(QStringLiteral("hex"), e.hex);
        out.append(m);
    }
    return out;
}

namespace {
// "27 15 00" / "271500" / "0x27,0x15" all parse. Deliberately permissive about
// separators and strict about everything else: a malformed byte is refused
// rather than silently dropped, because a short frame is still a legal frame
// and the radio would act on it.
std::optional<std::vector<std::uint8_t>> parseHexBytes(const QString& in)
{
    QString compact;
    for (QChar c : in) {
        if (c.isLetterOrNumber())
            compact += c;
        else if (c == QLatin1Char(' ') || c == QLatin1Char(',') || c == QLatin1Char(':'))
            continue;
        else
            return std::nullopt;
    }
    // Strip any "0x" pairs. NOTE this removes EVERY occurrence, not only
    // leading ones — "270x15" compacts the same way "0x27 0x15" does. Harmless,
    // because anything it would mangle was not valid hex to begin with, but the
    // filter is not the thing making that safe: isLetterOrNumber() above admits
    // 'g'-'z' and non-ASCII digits, and it is toUInt(&ok, 16) below that
    // rejects them. Correctness here is downstream, deliberately, rather than
    // in the character filter.
    compact.remove(QLatin1String("0x"), Qt::CaseInsensitive);
    if (compact.isEmpty() || compact.size() % 2 != 0)
        return std::nullopt;
    std::vector<std::uint8_t> out;
    out.reserve(static_cast<std::size_t>(compact.size() / 2));
    for (int i = 0; i < compact.size(); i += 2) {
        bool ok = false;
        const uint v = compact.mid(i, 2).toUInt(&ok, 16);
        if (!ok)
            return std::nullopt;
        out.push_back(static_cast<std::uint8_t>(v));
    }
    return out;
}
}  // namespace

void IcomCivBackend::appendAx25PostResampleCapture(
    std::span<const float> mono)
{
    if (m_ax25PostResampleCapturePath.isEmpty()
        || m_ax25PostResampleCaptureTruncated) {
        return;
    }

    const qsizetype captureBytes = static_cast<qsizetype>(mono.size())
        * static_cast<qsizetype>(sizeof(float));
    const qsizetype remaining = kAx25PostResampleCaptureMaxBytes
        - m_ax25PostResampleCapturePcm.size();
    const qsizetype appendBytes = std::min(captureBytes, remaining);
    if (appendBytes > 0) {
        m_ax25PostResampleCapturePcm.append(
            reinterpret_cast<const char*>(mono.data()), appendBytes);
    }
    if (appendBytes < captureBytes) {
        m_ax25PostResampleCaptureTruncated = true;
        qCWarning(lcIcomTx)
            << "AX.25 post-resample capture reached its 64 MiB bound";
    }
}

QVariantMap IcomCivBackend::finishAx25PostResampleCapture()
{
    QVariantMap result;
    if (m_ax25PostResampleCapturePath.isEmpty()) {
        result.insert(QStringLiteral("active"), false);
        result.insert(QStringLiteral("written"), false);
        return result;
    }

    const QString path = m_ax25PostResampleCapturePath;
    const QByteArray pcm = std::move(m_ax25PostResampleCapturePcm);
    const bool truncated = m_ax25PostResampleCaptureTruncated;
    m_ax25PostResampleCapturePath.clear();
    m_ax25PostResampleCapturePcm.clear();
    m_ax25PostResampleCaptureTruncated = false;

    result.insert(QStringLiteral("active"), false);
    result.insert(QStringLiteral("path"), path);
    result.insert(QStringLiteral("bytes"), pcm.size());
    result.insert(QStringLiteral("truncated"), truncated);
    if (pcm.isEmpty()) {
        result.insert(QStringLiteral("written"), false);
        result.insert(QStringLiteral("error"),
                      QStringLiteral("no TX audio reached the Icom backend"));
        qCInfo(lcIcomTx)
            << "AX.25 post-resample capture ended without audio" << path;
        return result;
    }

    QString error;
    const bool written = writeAx25Float32Wav(
        path, pcm, m_audioRateHz, 1, &error);
    result.insert(QStringLiteral("written"), written);
    if (!written) {
        result.insert(QStringLiteral("error"), error);
        qCWarning(lcIcomTx)
            << "AX.25 post-resample capture failed" << path << error;
        return result;
    }

    qCInfo(lcIcomTx)
        << "AX.25 post-resample capture saved" << path
        << "bytes" << pcm.size()
        << "sampleRate" << m_audioRateHz
        << "truncated" << truncated;
    return result;
}

void IcomCivBackend::startNtpAccess(qint64 now)
{
    m_ntpAccess.start(now);
    GpsDelta d;
    d.ntpSyncStatus = QStringLiteral("Accessing");
    emit gpsChanged(d);
}

void IcomCivBackend::publishNtpAccessResult(std::uint8_t result)
{
    // A read already in flight at the deadline may report 00 afterward. Keep
    // timeout terminal until a new operator request starts; otherwise the UI
    // flashes "Timed out" and immediately regresses to "Not accessed".
    if (result == 0x00 && m_ntpAccess.timedOut()) {
        return;
    }

    // "Still accessing" arrives once per link tick until the radio finishes;
    // the model already shows Accessing, and re-emitting it every second
    // would churn every gpsTimeSettingsChanged consumer (the dialog's
    // hostname edit among them) for nothing.
    if (result == 0x00 && m_ntpAccess.active()) {
        return;
    }
    GpsDelta d;
    if (result == 0x00) {
        d.ntpSyncStatus = QStringLiteral("Not accessed");
    } else if (result == 0x01) {
        d.ntpSyncStatus = QStringLiteral("Succeeded");
        m_ntpAccess.finish();
    } else {
        d.ntpSyncStatus = QStringLiteral("Failed");
        m_ntpAccess.finish();
    }
    emit gpsChanged(d);
}

bool IcomCivBackend::expireNtpAccess(qint64 now)
{
    if (!m_ntpAccess.expire(now)) {
        return false;
    }
    GpsDelta d;
    d.ntpSyncStatus = QStringLiteral("Timed out");
    emit gpsChanged(d);
    qCWarning(lcIcomCiv) << "NTP access timed out waiting for a terminal result";
    return true;
}

void IcomCivBackend::invokeExtension(const QString& ns, const QString& verb, quint64 requestId,
                                     const QVariant& arg)
{
    if (ns != QLatin1String("icom")) {
        emit extensionError(requestId, QStringLiteral("unknown namespace %1").arg(ns));
        return;
    }
    if (verb == QLatin1String("power.wake")) {
        if (m_standbyPhase != StandbyPhase::Idle) {
            emit extensionError(requestId, tr("The radio is disconnecting."));
            return;
        }
        const QVariantMap selection = arg.toMap();
        bool modelOk = false;
        bool addressOk = false;
        const uint modelId = selection.value(QStringLiteral("modelId")).toUInt(&modelOk);
        const uint address = selection.value(QStringLiteral("address")).toUInt(&addressOk);
        const IcomModel* selected = modelOk && modelId <= 255
            ? modelForId(static_cast<std::uint8_t>(modelId)) : nullptr;
        if (!m_connected || !m_session || m_civAmbiguous
            || !addressOk || address == 0 || address >= 0xE0
            || !modelOk || (modelId != 0 && (!selected || !profileFor(*selected).powerOn))) {
            emit extensionError(requestId, QStringLiteral(
                "Wake requires an open Icom network session, a supported model and a radio address (01-DF)."));
            return;
        }
        if ((m_civReported && (m_civReported != address || (modelId != 0 && m_civModelId != modelId)))
            || (m_civAddressPinned && m_session->civAddress() != address)) {
            emit extensionError(requestId, QStringLiteral(
                "Wake selection disagrees with the identified or pinned radio."));
            return;
        }
        if (m_keyed || m_tuning || m_pendingPttIntent.value_or(false)) {
            emit extensionError(requestId, QStringLiteral("Release transmit before waking the radio."));
            return;
        }
        // A saved address or editable nickname is not a model hint. Prefer
        // verified identity, then an explicit model. For an unidentified Auto
        // connection, only a supported factory destination advertised by this
        // network session selects framing (never capabilities). At an unknown
        // custom address there is no way to distinguish standard framing from
        // the IC-9700's measured FE/E1 sequence: explain instead of guessing.
        const IcomModel* framing = m_civReported ? m_model : selected;
        if (!framing && address == m_session->advertisedCivAddress()) {
            framing = modelForId(static_cast<std::uint8_t>(address));
        }
        if (!framing || !profileFor(*framing).powerOn) {
            emit extensionError(requestId, QStringLiteral(
                "Cannot choose wake framing for this CI-V address. Select the Icom "
                "model in Connect by IP and retry, or use an explicit model and "
                "address with civ wake. The network name cannot identify the model."));
            return;
        }
        const PowerOnProfile& power = *profileFor(*framing).powerOn;
        for (QTimer* timer : {m_meterTimer, m_linkTimer, m_civDetectTimer}) {
            if (timer) { timer->stop(); }
        }
        terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                           SchedulerWaiterOutcome::Cancelled);
        const std::vector<std::uint8_t> frame = cmdPowerOn(
            static_cast<std::uint8_t>(address), power.extraPreambleBytes,
            power.controllerAddress);
        traceCiv(true, frame);
        m_session->sendCiv(frame);
        emit extensionResult(requestId, QVariantMap{
            {QStringLiteral("delayMs"), power.readyDelayMs},
            {QStringLiteral("model"), selected
                ? QString::fromUtf8(selected->name.data(), static_cast<int>(selected->name.size()))
                : QString{}},
            {QStringLiteral("sent"), true}});
        return;
    }
    if (verb == QLatin1String("debug.ax25.capture.begin")) {
        const QVariantMap args = arg.toMap();
        const QString captureId = args.value(QStringLiteral("captureId"))
                                      .toString().trimmed();
        const int packetSequence =
            args.value(QStringLiteral("packetSequence")).toInt();
        const QString path = ax25AudioCapturePath(
            Ax25AudioCaptureStage::TxIcomPostResample,
            captureId,
            packetSequence);
        if (path.isEmpty()) {
            emit extensionError(
                requestId,
                QStringLiteral("invalid AX.25 capture id or packet sequence"));
            return;
        }

        finishAx25PostResampleCapture();
        m_ax25PostResampleCapturePath = path;
        m_ax25PostResampleCapturePcm.clear();
        m_ax25PostResampleCaptureTruncated = false;
        qCInfo(lcIcomTx) << "AX.25 post-resample capture armed" << path;
        if (requestId != 0) {
            QVariantMap result;
            result.insert(QStringLiteral("active"), true);
            result.insert(QStringLiteral("path"), path);
            emit extensionResult(requestId, result);
        }
        return;
    }
    if (verb == QLatin1String("debug.ax25.capture.end")) {
        const QVariantMap result = finishAx25PostResampleCapture();
        if (requestId != 0) {
            emit extensionResult(requestId, result);
        }
        return;
    }
    if (verb.startsWith(QLatin1String("gps."))) {
        if (!m_connected || !m_session) {
            if (requestId != 0) {
                emit extensionError(requestId, QStringLiteral("Icom radio is not connected"));
            }
            return;
        }
        const IcomModelProfile& profile = profileFor(*m_model);
        if (!profile.supports(IcomFeature::GpsTimeConfiguration) || !profile.gps) {
            if (requestId != 0) {
                emit extensionError(requestId,
                                    QStringLiteral("GPS clock controls are not supported by %1")
                                        .arg(QString::fromUtf8(m_model->name.data(),
                                                               static_cast<int>(m_model->name.size()))));
            }
            return;
        }
        const std::uint8_t addr = m_session->civAddress();
        if (verb == QLatin1String("gps.ntp.enabled")) {
            sendUserCommand(cmdWriteSetting(addr, profile.gps->ntpEnabledItem,
                                            arg.toBool() ? 0x01 : 0x00));
        } else if (verb == QLatin1String("gps.time-correction")) {
            sendUserCommand(cmdWriteSetting(addr, profile.gps->timeCorrectItem,
                                            arg.toBool() ? 0x01 : 0x00));
        } else if (verb == QLatin1String("gps.ntp.server")) {
            const QString address = arg.toString().trimmed();
            if (!validNtpServer(address)) {
                if (requestId != 0) {
                    emit extensionError(requestId,
                                        QStringLiteral("NTP server must be 1-64 ASCII letters, digits, dots, or hyphens"));
                }
                return;
            }
            const QByteArray ascii = address.toLatin1();
            const std::span<const std::uint8_t> bytes(
                reinterpret_cast<const std::uint8_t*>(ascii.constData()),
                static_cast<std::size_t>(ascii.size()));
            sendUserCommand(cmdWriteSettingData(addr, profile.gps->ntpServerItem, bytes));
        } else if (verb == QLatin1String("gps.ntp.sync")) {
            if (!profile.gps->hasNtpAccess) {
                if (requestId != 0) {
                    emit extensionError(requestId,
                                        QStringLiteral("NTP access is not supported by %1")
                                            .arg(QString::fromUtf8(m_model->name.data(),
                                                                   static_cast<int>(m_model->name.size()))));
                }
                return;
            }
            startNtpAccess(nowMs());
            sendUserCommand(cmdNtpAccess(addr, true));
        } else {
            if (requestId != 0) {
                emit extensionError(requestId,
                                    QStringLiteral("unknown Icom GPS verb %1").arg(verb));
            }
            return;
        }
        if (requestId != 0) {
            emit extensionResult(requestId, true);
        }
        return;
    }
    if (verb == QLatin1String("scope.reference")) {
        if (hasDualReceivers()) {
            const double value = arg.toDouble();
            const auto& profile = *profileFor(*m_model).dualReceiver;
            if (!m_session || !std::isfinite(value)
                || value < profile.referenceMinDb || value > profile.referenceMaxDb) {
                emit extensionError(requestId, QStringLiteral("Scope REF requires %1 to %2 dB.")
                    .arg(profile.referenceMinDb).arg(profile.referenceMaxDb));
                return;
            }
            const int hundredths = static_cast<int>(std::lround(std::abs(value) * 2.0)) * 50;
            const std::array<std::uint8_t,4> data{static_cast<std::uint8_t>(m_dualFocus),
                encodeBcdByte(hundredths / 100), encodeBcdByte(hundredths % 100),
                static_cast<std::uint8_t>(value < 0 ? 1 : 0)};
            sendUserCommand(buildFrameSub(m_session->civAddress(), cmd::kScope, scope::kReference, data));
            emit extensionResult(requestId, true);
            return;
        }
        if (hasSelectedBandDualwatch()) {
            bool numeric = false;
            const double value = arg.toDouble(&numeric);
            if (!m_connected || !m_session || !m_confirmedScopeSource || !numeric || !std::isfinite(value)
                || value < -20.0 || value > 20.0) {
                emit extensionError(requestId, QStringLiteral("Scope REF requires a confirmed scope and a value from -20 to +20 dB."));
                return;
            }
            sendUserCommand(cmdScopeReference(m_session->civAddress(), value, *m_confirmedScopeSource));
            emit extensionResult(requestId, true);
            return;
        }
        sendUserCommand(cmdScopeReference(m_session ? m_session->civAddress() : 0xA4,
                                          arg.toDouble()));
        m_scopeCal.referenceDb = arg.toDouble();
        // The reference level shifts the whole trace, so the AXIS has to move
        // with it. Without this the range published at connect goes stale the
        // moment the operator changes the reference — the trace slides and the
        // scale it is drawn against does not, which reads as a calibration
        // error rather than a missing update.
        publishScopeDbmRange();
        emit extensionResult(requestId, true);
        return;
    }
    // `audio.pc.state` is an observation of the client's local audio routing,
    // published at connect so checkModInput() can advise without writing
    // anything; the radio persists DATA OFF MOD itself, so a client value is
    // never replayed onto it. `audio.pc` is the operator-click request and the
    // only path that writes DATA OFF MOD.
    if (verb == QLatin1String("audio.pc.state")) {
        m_pcAudioEnabled = arg.toBool();
        checkModInput();
        if (requestId != 0) {
            emit extensionResult(requestId, true);
        }
        return;
    }
    if (verb == QLatin1String("audio.pc")) {
        const auto mod = currentModulationProfile();
        if (!mod) {
            // Reachable only from an operator click now that the connect edge
            // publishes state instead of commanding. A warning that answers a
            // request the radio cannot honour is the useful kind — unlike the
            // once-per-session one on a correctly configured radio, which is
            // the one the operator learns to scroll past.
            const QString reason = QStringLiteral(
                "PC Audio cannot select DATA OFF MOD for this Icom model: "
                "its model-specific SET-menu map is not verified.");
            emit configurationWarning(reason);
            if (requestId != 0) {
                emit extensionError(requestId, reason);
            }
            return;
        }
        const bool on = arg.toBool();
        // Capture the operator's DATA OFF MOD selection on every click, not
        // once: the register is theirs between clicks (a front-panel change to
        // ACC must be restored as ACC), and the link-tick poll keeps
        // m_dataOffModInput current. The network source is never captured —
        // restoring it on "off" would leave nothing modulating.
        if (m_dataOffModInput >= 0 && m_dataOffModInput != mod->networkOnlyValue) {
            m_dataOffModRestore = m_dataOffModInput;
        }
        m_pcAudioEnabled = on;
        const auto value = static_cast<std::uint8_t>(
            on ? mod->networkOnlyValue
               : m_dataOffModRestore.value_or(mod->micValue));
        sendUserCommand(cmdWriteSetting(
            m_session ? m_session->civAddress() : m_model->civAddress,
            mod->dataOffInputItem, value));
        if (requestId != 0) {
            emit extensionResult(requestId, true);
        }
        return;
    }
    if (verb == QLatin1String("controls.map")) {
        emit extensionResult(requestId, controlMap());
        return;
    }
    if (verb == QLatin1String("scope.preset") || verb == QLatin1String("scope.slot")) {
        const QStringList fields = arg.toString().simplified().split(QLatin1Char(' '));
        const bool preset = verb == QLatin1String("scope.preset");
        if (!hasDualReceivers() || !m_session || !m_connected || m_keyed || m_dualRestoring
            || (preset ? fields.size() != 2 && fields.size() != 4 : fields.size() != 2)) {
            emit extensionError(requestId, QStringLiteral("Scope preset/slot requires connected RX and valid fields."));
            return;
        }
        bool firstValid = false, slotValid = false;
        const int first = fields[0].toInt(&firstValid);
        const int slot = fields[1].toInt(&slotValid);
        if (!firstValid || !slotValid || slot < 1 || slot > 4
            || (preset ? first < 1 || first > 12 : first < 0 || first > 1)) {
            emit extensionError(requestId, QStringLiteral("Invalid scope range/receiver or slot."));
            return;
        }
        if (!preset) {
            sendUserCommand(cmdScopeEdgeNumber(m_session->civAddress(), slot, static_cast<std::uint8_t>(first)));
        } else if (fields.size() == 2) {
            const auto read = buildFrameSub(m_session->civAddress(), cmd::kScope, scope::kFixedEdge,
                std::array<std::uint8_t,2>{encodeBcdByte(first), encodeBcdByte(slot)});
            queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Operator);
            pumpCiv(nowMs());
        } else {
            bool lowValid = false, highValid = false;
            const auto low = fields[2].toULongLong(&lowValid);
            const auto high = fields[3].toULongLong(&highValid);
            const auto ranges = scopeEdgeRanges();
            const auto range = std::ranges::find_if(ranges, [first](const auto& value) { return value.number == first; });
            if (!lowValid || !highValid || range == ranges.end() || low < range->lowerHz
                || high > range->upperHz || high < low || high - low > kScopeFixedEdgeMaxWidthHz
                || low % 1000 || high % 1000) {
                emit extensionError(requestId, QStringLiteral("Preset requires whole-kHz edges inside its range and width at most 1 MHz."));
                return;
            }
            sendUserCommand(cmdScopeFixedEdge(m_session->civAddress(), first, slot, low, high));
        }
        emit extensionResult(requestId, QStringLiteral("Scope request queued; confirm through profile readback."));
        return;
    }
    if (verb == QLatin1String("scope.source")) {
        const QString source = arg.toString().trimmed().toLower();
        if (!hasSelectedBandDualwatch() || !m_session || !m_connected || m_keyed
            || (source != QLatin1String("main") && source != QLatin1String("sub"))) {
            emit extensionError(requestId, QStringLiteral("Scope source requires a connected IC-7110 in receive and MAIN or SUB."));
            return;
        }
        const std::array<std::uint8_t, 1> value{static_cast<std::uint8_t>(source == QLatin1String("sub"))};
        sendUserCommand(buildFrameSub(m_session->civAddress(), cmd::kScope, scope::kMainSub, value));
        emit extensionResult(requestId, QStringLiteral("Scope source requested; confirm with civ profile."));
        return;
    }
    if (verb == QLatin1String("receiver.dualwatch")) {
        const QString value = arg.toString().trimmed().toLower();
        if ((!hasDualReceivers() && !hasSelectedBandDualwatch()) || !m_session || !m_connected
            || (hasSelectedBandDualwatch() && m_keyed)
            || (value != QLatin1String("on") && value != QLatin1String("off"))) {
            emit extensionError(requestId, QStringLiteral("Dualwatch requires a connected MAIN/SUB profile and on/off."));
            return;
        }
        const std::array<std::uint8_t, 1> setting{static_cast<std::uint8_t>(value == QLatin1String("on"))};
        if (hasSelectedBandDualwatch()) {
            sendUserCommand(buildFrameSub(m_session->civAddress(), cmd::kFunction, 0x59, setting));
            emit extensionResult(requestId, QStringLiteral("Dualwatch requested; confirm with civ profile."));
            return;
        }
        m_dualWatchOwned = false; // explicit operator request supersedes pane ownership
        m_dualPanWatchRequested = true;
        if ((value == QLatin1String("off") && m_dualPanOpening)
            || (value == QLatin1String("on") && m_dualPanClosing)) {
            m_dualPanOpening = m_dualPanClosing = false;
            ++m_dualPaneEpoch;
        }
        sendUserCommand(buildFrameSub(m_session->civAddress(), cmd::kVfoControl, 0xc2, setting));
        emit extensionResult(requestId, QStringLiteral("Dualwatch requested; confirm with civ profile."));
        return;
    }
    if (verb == QLatin1String("profile.show")) {
        emit extensionResult(requestId, profileMap());
        return;
    }
    if (verb == QLatin1String("repeater.state")) {
        emit extensionResult(requestId, repeaterStateMap());
        return;
    }
    if (verb == QLatin1String("controls.meters")) {
        emit extensionResult(requestId, meterMap());
        return;
    }
    if (verb == QLatin1String("controls.scrub")) {
        emit extensionResult(requestId, controlScrub(arg.toString().trimmed()));
        return;
    }
    if (verb == QLatin1String("civ.scheduler.status")) {
        // `civ scheduler freshness` asks for the confirmation block WITHOUT the
        // transaction ring. The TX harness polls this on its unkey path purely
        // to read stateFreshness.fields.ptt, and shipping 128 transaction rows
        // per call to answer one boolean is waste on a loop that runs while the
        // transmitter may still be keyed (#5516 review).
        const bool freshnessOnly = arg.toString().trimmed()
            .compare(QLatin1String("freshness"), Qt::CaseInsensitive) == 0;
        emit extensionResult(requestId, schedulerDiagnostics(freshnessOnly ? 0 : 128));
        return;
    }
    if (verb == QLatin1String("civ.incident")) {
        emit extensionResult(
            requestId,
            m_lastIncident.isEmpty()
                ? incidentSnapshot(QStringLiteral("live"),
                                   QStringLiteral("no incident captured this session"))
                : m_lastIncident);
        return;
    }
    if (verb == QLatin1String("civ.scheduler.wait-idle")) {
        int timeoutMs = arg.toMap().value(QStringLiteral("timeoutMs"), 3000).toInt();
        if (!arg.canConvert<QVariantMap>()) {
            timeoutMs = arg.toInt();
            if (timeoutMs <= 0) {
                timeoutMs = 3000;
            }
        }
        timeoutMs = std::clamp(timeoutMs, 0, 10000);
        m_schedulerWaiters.push_back(
            SchedulerWaiter{requestId, nowMs() + timeoutMs});
        serviceSchedulerWaiters(nowMs());
        return;
    }
    if (verb == QLatin1String("civ.trace")) {
        const QString mode = arg.toString().trimmed().toLower();
        emit extensionResult(requestId, civTrace(mode == QLatin1String("all")));
        return;
    }
    if (verb == QLatin1String("civ.session")) {
        QVariantMap result;
        if (m_session) {
            result = m_session->leaseDiagnostics();
            result.insert(QStringLiteral("transport"),
                          m_session->transportDiagnostics());
        } else {
            result.insert(QStringLiteral("connected"), false);
            result.insert(QStringLiteral("lastRenewalResult"),
                          QStringLiteral("no session"));
        }
        emit extensionResult(requestId, result);
        return;
    }
    if (verb == QLatin1String("civ.send")) {
        // RAW INJECTION. The caller supplies the command bytes ONLY — the
        // preamble, addresses and terminator are ours. That is not politeness:
        // letting a caller write the address fields would let it address a
        // different radio on the bus, or forge a frame that looks like the
        // radio's own reply on the way back through our decoder.
        //
        // Everything after that is unguarded on purpose. This exists to answer
        // "does the radio accept THIS byte sequence", and a version that only
        // permitted sequences we already believed in could not answer it.
        if (!m_session || !m_connected) {
            emit extensionError(requestId, QStringLiteral("not connected"));
            return;
        }
        if (m_model->isKnown() && !m_model->hasTransmit) {
            emit extensionError(requestId, QStringLiteral("Raw CI-V is unavailable on a receive-only profile."));
            return;
        }
        const auto bytes = parseHexBytes(arg.toString());
        if (!bytes || bytes->empty()) {
            emit extensionError(
                requestId,
                QStringLiteral("civ.send wants hex command bytes, e.g. \"27 15 00 00 00 25 00 00\""));
            return;
        }
        if (bytes->size() + 6 > kMaxCommandFrameBytes) {
            emit extensionError(requestId,
                                QStringLiteral("frame too long (%1 command bytes)")
                                    .arg(bytes->size()));
            return;
        }
        std::vector<std::uint8_t> frame;
        frame.reserve(bytes->size() + 6);
        frame.push_back(kCivPreamble);
        frame.push_back(kCivPreamble);
        frame.push_back(m_session->civAddress());
        frame.push_back(kControllerAddress);
        frame.insert(frame.end(), bytes->begin(), bytes->end());
        frame.push_back(kCivEom);
        sendUserCommand(frame);
        QVariantMap r;
        r.insert(QStringLiteral("sent"), true);
        r.insert(QStringLiteral("bytes"), static_cast<int>(frame.size()));
        emit extensionResult(requestId, r);
        return;
    }
    emit extensionError(requestId, QStringLiteral("unknown verb %1").arg(verb));
}

// ---------------------------------------------------------------------------
// Metering and diagnostics
// ---------------------------------------------------------------------------

void IcomCivBackend::setMeterVisible(MeterId id, bool visible)
{
    m_meters.setVisible(id, visible);
    if (!m_txTripletPending.empty() && txTripletComplete()) {
        flushTxTripletBatch();
    }
}

void IcomCivBackend::publishModeList()
{
    // ALWAYS ENGAGED, even when the span is empty. SliceModel change-gates the
    // apply, so a repeat costs nothing — and the empty case has to travel, or
    // the slice would go on holding a withdrawn radio's vocabulary after the
    // ambiguous-bus revert gave that identity back.
    SliceDelta d;
    QStringList modes;
    for (const std::string_view m : modeListFor(*m_model))
        modes << QString::fromUtf8(m.data(), static_cast<int>(m.size()));
    d.modeList = modes;
    emit sliceChanged(sliceId(), d);
}

void IcomCivBackend::publishMeterDefs()
{
    // 15 xx meter replies carry no receiver identity. Withdraw the generic
    // catalogue published before the selected-band profile was identified.
    if (hasSelectedBandDualwatch()) {
        for (const MeterSpec& spec : meterSpecs()) {
            const std::size_t idx = static_cast<std::size_t>(spec.id);
            if (idx < m_meterDefinitionEpochs.size() && m_meterDefinitionEpochs[idx]) {
                m_meterDefinitionEpochs[idx]->active.store(false, std::memory_order_release);
                m_meterDefinitionEpochs[idx].reset();
            }
            emit meterRemoved(static_cast<int>(spec.id));
        }
        return;
    }
    if (!m_receiveSessionEpoch || !m_receiveSessionEpoch->current()) {
        m_receiveSessionEpoch = std::make_shared<ReceiveDataEpoch>();
    }
    const IcomModelProfile& profile = profileFor(*m_model);
    const MeterCalibration calibration = profile.meters.calibration;
    const bool hasVoltage = hasVoltageCalibration(calibration);
    const bool hasCurrent = hasCurrentCalibration(calibration);
    // Poll eligibility follows the active profile too. This runs both for the
    // conservative startup and for an authoritative CI-V identity reply.
    m_meters.setVisible(MeterId::Vd, hasVoltage);
    m_meters.setVisible(MeterId::Id, hasCurrent);

    for (const MeterSpec& s : allMeterSpecs()) {
        if (s.id == MeterId::CompositeSquelch) {
            continue;
        }
        const int index = static_cast<int>(s.id);
        const std::size_t epochIndex = static_cast<std::size_t>(s.id);
        if ((s.id == MeterId::Vd && !hasVoltage)
            || (s.id == MeterId::Id && !hasCurrent)) {
            // Meter indices are stable identities, not positions in the
            // currently visible subset. Withdraw old definitions explicitly
            // so a calibrated handshake name corrected to another model cannot
            // leave Vd/Id cached or alias OVF onto the former Vd index.
            if (epochIndex < m_meterDefinitionEpochs.size()
                && m_meterDefinitionEpochs[epochIndex]) {
                m_meterDefinitionEpochs[epochIndex]->active.store(false, std::memory_order_release);
                m_meterDefinitionEpochs[epochIndex].reset();
            }
            emit meterRemoved(index);
            continue;
        }
        if (epochIndex < m_meterDefinitionEpochs.size()
            && (!m_meterDefinitionEpochs[epochIndex]
                || !m_meterDefinitionEpochs[epochIndex]->current())) {
            auto epoch = std::make_shared<ReceiveDataEpoch>();
            epoch->session = m_receiveSessionEpoch;
            m_meterDefinitionEpochs[epochIndex] = std::move(epoch);
        }
        MeterDef d;
        d.index = index;
        d.source = QString::fromUtf8(s.source.data(), static_cast<int>(s.source.size()));
        d.name = QString::fromUtf8(s.name.data(), static_cast<int>(s.name.size()));
        d.unit = QString::fromUtf8(s.unit.data(), static_cast<int>(s.unit.size()));
        d.low = s.low;
        d.high = s.high;
        // MeterDef is the model-wide identity published at connect, not the
        // active-deck diagnostic. IC-9700's relative curve is converted below
        // the seam to derived watts and its highest deck is 100 W, so the
        // stable definition deliberately remains 100 W. meterMap() reports the
        // current 100/75/10 W deck rating without forcing definition churn on
        // every band transition.
        if (s.id == MeterId::Power) {
            const std::span<const CurvePoint> curve = powerCurveFor(*m_model);
            if (curve.empty()) {
                d.unit = QStringLiteral("Percent");
                d.high = 100.0;
            } else {
                d.high = curve.back().value;
            }
        } else if (s.id == MeterId::Comp
                   && (calibration == MeterCalibration::Ic7300Mk2
                       || calibration == MeterCalibration::Ic7851)) {
            d.high = 30.0;
        } else if (s.id == MeterId::Vd) {
            d.high = profile.meters.voltageFullScaleVolts;
        } else if (s.id == MeterId::Id) {
            d.high = profile.meters.currentFullScaleAmps;
        }
        emit meterDefined(d);
    }
}

void IcomCivBackend::onMeterTick()
{
    if (m_dualRestoring) { return; }
    if (!m_session || !m_connected)
        return;
    const std::int64_t now = nowMs();
    if (m_civReported == 0 || m_civAmbiguous) {
        // Expire/dispatch identity transactions without creating a backlog of
        // meter and PTT reads at a destination we have not identified yet.
        pumpCiv(now);
        return;
    }

    // ASK THE RADIO WHETHER IT IS TRANSMITTING, rather than assuming we are the
    // only thing that can key it.
    //
    // m_keyed was set only by our own setKeying() and by an unsolicited 1C 00
    // frame — which arrives only if CI-V Transceive is on. Key from the
    // radio's own PTT and we never learned, so the TX/RX split kept every
    // transmit meter suppressed and they read as "defined but never fed" while
    // the radio's own meters were plainly moving. That is the operator's
    // report, and it is a receive-side blindness rather than a metering bug.
    const int pttCadenceMs = pttPollIntervalMs(now);
    if (m_session && now - m_lastPttPollMs >= pttCadenceMs) {
        m_lastPttPollMs = now;
        const auto frame = buildFrameSub(m_session->civAddress(), cmd::kControl,
                                         control::kPtt);
        queueRead(frame, "ptt", IcomCivScheduler::Priority::Ptt);
    }
    if (m_session && !m_keyed && !m_tuning && supportsTransmitFrequencyCheck(m_model)
        && (m_mode == CivMode::Fm || m_xfcReleaseRequired || m_transmitFrequencyCheck)) {
        const auto xfc = cmdReadTransmitFrequencyCheck(m_session->civAddress());
        queueRead(xfc, "xfc", IcomCivScheduler::Priority::Control);
    }

    if (hasSelectedBandDualwatch()) {
        pumpCiv(now);
        return;
    }
    const IcomModelProfile& meterProfile = profileFor(*m_model);
    const bool wantSquelchPoll = !m_keyed && !m_tuning
        && meterProfile.hasCompositeSquelch
        && (m_squelchOn || shouldUseCompositeSquelch());
    m_meters.setVisible(MeterId::CompositeSquelch, wantSquelchPoll);
    const bool unkeyPending = m_pendingPttIntent && !*m_pendingPttIntent
        && now < m_pendingPttUntilMs;
    if (!unkeyPending) {
        const std::uint8_t addr = m_session->civAddress();
        for (const MeterSpec& spec : allMeterSpecs()) {
            if (!m_meters.isInFlight(spec.id)) {
                continue;
            }
            bool tracked = false;
            if (spec.id == MeterId::CompositeSquelch) {
                tracked = m_civScheduler.hasQueuedOrInFlight(
                        semanticKey(cmdReadCompositeSquelch(addr)))
                    || m_civScheduler.hasQueuedOrInFlight(
                        semanticKey(cmdReadMeter(addr, meter::kSquelchStatus)));
            } else {
                tracked = m_civScheduler.hasQueuedOrInFlight(
                    semanticKey(cmdReadMeter(addr, spec.sub)));
            }
            if (!tracked) {
                m_meters.markExpired(spec.id, now);
                if (shouldBatchTxTriplet(spec.id) && !m_txTripletPending.empty()) {
                    markTxTripletSettled(spec.id);
                }
            }
        }
        for (MeterId id : m_meters.due(now)) {
            const auto& dual = meterProfile.dualReceiver;
            if (id == MeterId::Overflow && dual && !dual->adcOverflowRead) { continue; }
            const MeterSpec* spec = meterSpecFor(id);
            if (!spec)
                continue;
            // Deliberately NOT sendUserCommand(): a meter poll must not reset the
            // scheduler's own user-command guard, or metering would permanently
            // suppress itself.
            std::vector<std::uint8_t> frame;
            if (id == MeterId::CompositeSquelch) {
                frame = shouldUseCompositeSquelch()
                    ? cmdReadCompositeSquelch(m_session->civAddress())
                    : cmdReadMeter(m_session->civAddress(), meter::kSquelchStatus);
            } else {
                frame = cmdReadMeter(m_session->civAddress(), spec->sub);
            }
            queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::ActiveMeter);
        }
    }
    pumpCiv(now);
}

void IcomCivBackend::onLinkTick()
{
    if (m_dualRestoring) { return; }
    if (!m_session)
        return;
    const auto s = m_session->stats();

    LinkStats out;
    out.reported = true;
    const quint64 rxPackets = s.control.rxPackets + s.serial.rxPackets + s.audio.rxPackets;
    out.alive = rxPackets > m_link.rxPackets;
    out.rxBytes = static_cast<qint64>(s.control.rxBytes + s.serial.rxBytes + s.audio.rxBytes);
    out.txBytes = static_cast<qint64>(s.control.txBytes + s.serial.txBytes + s.audio.txBytes);
    out.rxPackets = rxPackets;
    out.rxPacketsLost = s.serial.rxLost + s.audio.rxLost;
    // The ping round trip on the CONTROL stream only: the serial and audio
    // streams carry real traffic and their timing is not a clean round trip.
    out.rttMs = s.control.rttMs;
    out.jitterMs = s.control.jitterMs;

    m_civScheduler.setLinkMetrics(s.control.rttMs, s.control.jitterMs);
    m_meters.setLinkRttMs(s.control.rttMs);

    m_link = out;
    updateReadPipelineWidth();
    emit linkStatsUpdated(out);

    const IcomCivScheduler::Stats schedulerStats = m_civScheduler.stats();
    if (schedulerStats.queueDepth < 4) {
        m_civBacklogIncidentReported = false;
    }
    if (schedulerStats.timeouts > m_schedulerTimeoutsReported) {
        clearConfirmedEnableGuard(schedulerStats.lastTimeoutKey);
        qCWarning(lcIcomScheduler)
            << "CI-V read timeout; scheduler recovered"
            << "timeouts" << schedulerStats.timeouts
            << "queueDepth" << schedulerStats.queueDepth
            << "lastTimeoutKey" << QString::fromStdString(schedulerStats.lastTimeoutKey)
            << "lastResponseMs" << schedulerStats.lastResponseMs;
        if (schedulerStats.lastTimeoutKey == "ptt" && m_pendingPttIntent
            && *m_pendingPttIntent && !m_pttIncidentReported) {
            recordIncident(
                QStringLiteral("ptt-confirmation-timeout"),
                QStringLiteral("CI-V PTT transaction timed out while key-on confirmation was pending"));
            m_pttIncidentReported = true;
        }
        if (schedulerStats.queueDepth >= 8 && !m_civBacklogIncidentReported) {
            recordIncident(
                QStringLiteral("civ-timeout-backlog"),
                QStringLiteral("CI-V read timed out with %1 queued transactions")
                    .arg(schedulerStats.queueDepth));
            m_civBacklogIncidentReported = true;
        }
        m_schedulerTimeoutsReported = schedulerStats.timeouts;
    }

    // CI-V stall detection. The UDP transport (pings, rxPackets, `alive`) can
    // stay healthy while the radio answers no CI-V frame at all, so the command
    // plane is watched separately. The stall log names the last frame sent and
    // fires once per stall, not once per tick.
    if (!m_connected)
        return;
    const qint64 now = nowMs();
    const IcomModelProfile& activeProfile = profileFor(*m_model);
    const std::optional<CivRecoveryProfile>& recovery = activeProfile.civRecovery;

    if (m_civRecoveryStartedAtMs > 0) {
        // A recovery can exist only under the model profile that started it.
        // If authoritative identity ever withdraws that capability, stop the
        // model-specific state machine without changing the new model's
        // connection, scheduler, or timer policy.
        if (!activeProfile.supports(IcomFeature::CivDataRestart) || !recovery) {
            m_civRecoveryStartedAtMs = 0;
            m_lastCivRecoveryAttemptAtMs = 0;
            m_civRecoveryAttempts = 0;
            return;
        }
        if (now - m_lastCivRecoveryAttemptAtMs < recovery->retryIntervalMs) {
            return;
        }
        // Retire the previous unanswered probe before queuing the next one;
        // otherwise semantic coalescing would correctly suppress the retry.
        pumpCiv(now);
        if (m_civRecoveryAttempts < recovery->maxAttempts
            && m_session->reopenCivPipe()) {
            ++m_civRecoveryAttempts;
            m_lastCivRecoveryAttemptAtMs = now;
            const std::vector<std::uint8_t> probe =
                cmdReadFrequency(m_session->civAddress());
            queueRead(probe, semanticKey(probe),
                      IcomCivScheduler::Priority::Maintenance);
            pumpCiv(now);
            qCWarning(lcIcomLink) << "CI-V data restart attempt"
                                  << m_civRecoveryAttempts << "of"
                                  << recovery->maxAttempts;
            return;
        }
        qCWarning(lcIcomLink)
            << "CI-V data restarts produced no command reply; reconnecting session";
        const QString reason = QStringLiteral(
            "Icom CI-V stream stopped responding; reconnecting the radio session");
        disconnectRadio();
        emit connectionError(reason);
        return;
    }

    if (m_civReported == 0 || m_civAmbiguous) {
        return; // identity discovery owns startup; do not poll the seed address
    }

    const bool pauseRxControlPolls = m_keyed || m_tuning || m_pendingPttIntent.has_value()
        || m_civScheduler.isInteractiveQuiet(now) || m_memoryRefreshActive;
    if (!pauseRxControlPolls) {
        if (hasDualReceivers()) {
            pollDualReceivers();
        } else if (hasSelectedBandDualwatch()) {
            pollSelectedBandRadio();
        } else {
            // CI-V Transceive is a low-latency hint, not a subscription. Queue bounded
            // reconciliation groups; the scheduler turns them into one paced stream,
            // coalesces duplicates and lets an operator command overtake all of them.
            const std::uint8_t addr = m_session->civAddress();
            const auto queueControl = [this](const std::vector<std::uint8_t>& frame) {
                queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Control);
            };
            const int phase = ++m_controlPollPhase;

            const IcomModelProfile& profile = profileFor(*m_model);
            if (profile.supports(IcomFeature::GpsPosition) && m_gpsSource != 0x00) {
                queueRead(cmdReadGpsPosition(addr), semanticKey(cmdReadGpsPosition(addr)),
                          IcomCivScheduler::Priority::Maintenance);
            }
            if (m_ntpAccess.active()) {
                if (!expireNtpAccess(now)) {
                    queueRead(cmdReadNtpAccessResult(addr),
                              semanticKey(cmdReadNtpAccessResult(addr)),
                              IcomCivScheduler::Priority::Maintenance);
                }
            }

            // Switches whose front-panel state must feel live. NR/NB were the measured
            // failure: Transceive sometimes announced them and sometimes did not.
            for (std::uint8_t fn : {func::kAutoNotch, func::kManualNotch,
                                    func::kNoiseReduce, func::kNoiseBlanker}) {
                queueControl(cmdReadFunction(addr, fn));
            }
            if (capabilities().hasRadioDialLock) {
                queueControl(cmdReadFunction(addr, func::kDialLock));
            }
            const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
            if (extendedFmReadbackProfileFor(m_model)) {
                queueControl(cmdReadRepeaterAccess(addr));
            } else if (ctcssRxProfileFor(m_model)) {
                queueControl(cmdReadFunction(addr, func::kRepeaterTone));
                queueControl(cmdReadToneSquelch(addr));
            } else if (fm && fm->hasTxCtcss) {
                queueControl(cmdReadFunction(addr, func::kRepeaterTone));
            }

            const bool transceiveActive = m_lastTransceiveAtMs >= 0
                && (now - m_lastTransceiveAtMs) < kTransceiveActiveWindowMs;
            const int freqModePeriod = transceiveActive ? kTransceiveBackoffSeconds : 2;
            if (phase % freqModePeriod == 0) {
                queueControl(cmdReadFrequency(addr));
                queueControl(profileFor(*m_model).supports(IcomFeature::VfoMode)
                                 ? cmdReadVfoMode(addr) : cmdReadMode(addr));
            }

            if (phase % 2 == 0) {
                if (fm && fm->hasDuplex) {
                    queueControl(cmdReadRepeaterOffsetDirection(addr));
                    queueControl(cmdReadRepeaterOffset(addr));
                }
                if (fm && fm->hasTxCtcss) {
                    queueControl(cmdReadRepeaterToneRegister(
                        addr, repeaterTone::kTxCtcss));
                    if (ctcssRxProfileFor(m_model)) {
                        queueControl(cmdReadRepeaterToneRegister(
                            addr, repeaterTone::kRxCtcss));
                    }
                }
                for (std::uint8_t fn : {func::kMonitorFn, func::kVox}) {
                    queueControl(cmdReadFunction(addr, fn));
                }
            }

            if (phase % 3 == 0) {
                // Write confirmations are not subscriptions. Native front-panel edits
                // of these MK2 controls need periodic reads even without Transceive.
                if (profile.pollCwSquelchAndTxBandwidth) {
                    for (std::uint8_t which : {level::kSquelch, level::kCwPitch, level::kKeySpeed}) {
                        queueControl(cmdReadLevel(addr, which));
                    }
                    queueControl(cmdReadFunction(addr, func::kTxBandwidth));
                    const int item = activeTxBandwidthItem();
                    if (item >= 0) {
                        queueControl(cmdReadSetting(addr, item));
                    }
                }
                for (std::uint8_t which : {level::kRf, level::kMicGain, level::kMonitor,
                                           level::kVoxGain, level::kNotchPos,
                                           level::kNrLevel, level::kNbLevel}) {
                    queueControl(cmdReadLevel(addr, which));
                }
                if (!m_tuning) {
                    queueControl(cmdReadLevel(addr, level::kRfPower));
                }
                for (std::uint8_t fn : {func::kPreamp, func::kAgc}) {
                    queueControl(cmdReadFunction(addr, fn));
                }
                queueControl(cmdReadAttenuator(addr));
                if (profile.rxAntenna && profile.rxAntenna->readbackAvailable) {
                    queueControl(cmdReadRxAntenna(addr));
                }
                queueTunerReadIfSupported(addr, IcomCivScheduler::Priority::Control);
                for (std::uint8_t sub : {tuneOffset::kFrequency, tuneOffset::kRitOnOff,
                                         tuneOffset::kXitOnOff}) {
                    queueControl(cmdReadTuneOffset(addr, sub));
                }
                if (extendedFmReadbackProfileFor(m_model)) {
                    queueControl(cmdReadRepeaterToneRegister(
                        addr, repeaterTone::kDtcs));
                }
            }
            // SET-menu changes can originate on the front panel. Refresh slowly: they
            // are troubleshooting state, not interactive controls, and share this CI-V
            // stream with tuning and meters.
            if (phase % 12 == 0) {
                if (profile.setMenu.voxDelayItem >= 0) {
                    queueControl(cmdReadSetting(addr, profile.setMenu.voxDelayItem));
                }
                if (const auto mod = currentModulationProfile()) {
                    for (int item : {mod->dataOffInputItem, mod->dataInputItem,
                                     mod->usbLevelItem, mod->accessoryLevelItem,
                                     mod->networkLevelItem}) {
                        if (item >= 0) {
                            queueControl(cmdReadSetting(addr, item));
                        }
                    }
                }
                if (profile.supports(IcomFeature::GpsPosition)) {
                    queueControl(cmdReadGpsSource(addr));
                }
                if (profile.supports(IcomFeature::GpsTimeConfiguration) && profile.gps) {
                    for (int item : {profile.gps->ntpEnabledItem, profile.gps->ntpServerItem,
                                     profile.gps->timeCorrectItem}) {
                        queueControl(cmdReadSetting(addr, item));
                    }
                }
            }
        }
    }
    pumpCiv(now);
    if (m_lastInboundCivAtMs <= 0) {
        m_lastInboundCivAtMs = now;   // start the clock at the first tick
        return;
    }
    const qint64 silentMs = now - m_lastInboundCivAtMs;
    if (silentMs < kCivStallMs) {
        m_civStallReported = false;
        return;
    }
    if (m_civStallReported)
        return;
    m_civStallReported = true;
    qCWarning(lcIcomLink).noquote()
        << "CI-V STALL: no frame from the radio for" << silentMs << "ms."
        << "Last command sent:" << (m_lastOutboundCiv.isEmpty()
                                        ? QStringLiteral("(none this session)")
                                        : m_lastOutboundCiv)
        << QStringLiteral("%1 ms ago.").arg(m_lastOutboundCivAtMs > 0
                                                ? now - m_lastOutboundCivAtMs : -1)
        << "The transport is still up (rxPackets" << out.rxPackets
        << "), so this is the command plane alone."
        << "Read `civ trace all` for the frames either side of it.";
    recordIncident(QStringLiteral("civ-stall"),
                   QStringLiteral("no CI-V frame for %1 ms while transport remained active")
                       .arg(silentMs));

    // The 0x04 data-pipe restart, scheduler termination, and retry timer are a
    // single model capability.  Profiles without it retain main's warn-only
    // stall behavior byte-for-byte: no scheduler reset, no refresh command,
    // no recovery timer, and no connection replacement.
    if (activeProfile.supports(IcomFeature::CivDataRestart) && recovery
        && m_session->reopenCivPipe()) {
        terminateScheduler(IcomCivScheduler::TerminalOutcome::Failed,
                           SchedulerWaiterOutcome::Failed);
        m_civRecoveryStartedAtMs = now;
        m_lastCivRecoveryAttemptAtMs = now;
        m_civRecoveryAttempts = 1;
        const std::vector<std::uint8_t> probe =
            cmdReadFrequency(m_session->civAddress());
        queueRead(probe, semanticKey(probe),
                  IcomCivScheduler::Priority::Maintenance);
        pumpCiv(now);
        qCWarning(lcIcomLink) << "CI-V data restart attempt 1 of"
                              << recovery->maxAttempts;
        return;
    }

    // This is intentionally not a family-wide reconnect. Before #5119, a
    // non-9700 stall was diagnostic only; preserve that shipping contract for
    // IC-705, IC-7300MK2 and unknown models.
}

IRadioBackend::HealthSnapshot IcomCivBackend::healthSnapshot() const
{
    HealthSnapshot h;
    h.sections.insert(QStringLiteral("model"), QStringLiteral("Radio"));
    h.values.insert(QStringLiteral("model"),
                    QString::fromUtf8(m_model->name.data(),
                                      static_cast<int>(m_model->name.size())));
    h.labels.insert(QStringLiteral("model"), QStringLiteral("Model"));
    h.order << QStringLiteral("model");

    h.values.insert(QStringLiteral("civ"),
                    QStringLiteral("0x%1").arg(m_session ? m_session->civAddress() : m_civSeedAddress,
                                              2, 16, QLatin1Char('0')));
    h.labels.insert(QStringLiteral("civ"), QStringLiteral("CI-V address"));

    // WHERE THE RADIO TAKES ITS MODULATION FROM, plus the level of every source
    // named by that selection. These are separate rows because DATA OFF and
    // DATA are independent radio-owned settings; folding them together hid the
    // exact half responsible for a keyed-but-silent transmission.
    if (const auto mod = currentModulationProfile()) {
        const auto describe = [this, &mod](int value) {
            const ModulationInputChoice* selected = nullptr;
            for (const ModulationInputChoice& choice : mod->choices) {
                if (choice.value == value) {
                    selected = &choice;
                    break;
                }
            }
            if (!selected) {
                return QStringLiteral("unknown (%1)").arg(value);
            }
            QString result = QString::fromUtf8(selected->label.data(),
                                               static_cast<int>(selected->label.size()));
            QStringList levels;
            const auto addLevel = [&levels](const QString& name, int percent) {
                levels << (percent >= 0 ? QStringLiteral("%1 %2%").arg(name).arg(percent)
                                        : QStringLiteral("%1 not reported").arg(name));
            };
            if ((selected->sources & ModSourceMic) != 0U) {
                addLevel(QStringLiteral("MIC Gain"),
                         m_micGainReported ? m_micGainPercent : -1);
            }
            if ((selected->sources & ModSourceUsb) != 0U) {
                addLevel(QStringLiteral("USB MOD Level"), m_usbModLevelPercent);
            }
            if ((selected->sources & ModSourceAccessory) != 0U) {
                addLevel(QStringLiteral("ACC MOD Level"), m_accessoryModLevelPercent);
            }
            if ((selected->sources & ModSourceNetwork) != 0U) {
                const QString name = m_model->hasWifi ? QStringLiteral("WLAN MOD Level")
                                                       : QStringLiteral("LAN MOD Level");
                addLevel(name, m_networkModLevelPercent);
            }
            if (!levels.isEmpty()) {
                result += QStringLiteral(" — ") + levels.join(QStringLiteral(", "));
            }
            return result;
        };
        if (m_dataOffModInput >= 0) {
            h.values.insert(QStringLiteral("dataoffmod"), describe(m_dataOffModInput));
            h.labels.insert(QStringLiteral("dataoffmod"), QStringLiteral("DATA OFF MOD"));
            h.order << QStringLiteral("dataoffmod");
        }
        if (m_dataModInput >= 0) {
            h.values.insert(QStringLiteral("datamod"), describe(m_dataModInput));
            h.labels.insert(QStringLiteral("datamod"), hasDualReceivers()
                ? QStringLiteral("DATA%1 MOD").arg(m_receivers[m_dualTxReceiver].data)
                : QStringLiteral("DATA MOD"));
            h.order << QStringLiteral("datamod");
        }
    }
    h.order << QStringLiteral("civ");

    // THE NEGOTIATED AUDIO RATE, because it is the single biggest thing this
    // session puts on the network and it was previously invisible. 48 kHz
    // uncompressed is 768 kbps each way; on a marginal link that starves both
    // the audio and the CI-V stream sharing it, and an operator debugging
    // "my transmit breaks up" has no way to see which rate they are on.
    h.values.insert(QStringLiteral("audiorate"),
                    QStringLiteral("%1 kHz LPCM (~%2 kbps each way)")
                        .arg(m_audioRateHz / 1000)
                        .arg(m_audioRateHz * 16 / 1000));
    h.labels.insert(QStringLiteral("audiorate"), QStringLiteral("Audio rate"));
    h.order << QStringLiteral("audiorate");

    // RS-BA1 lease state is separate from UDP transport liveness. A rejected
    // or expired token leaves the outer socket answering while CI-V and audio
    // stop, so packet counters alone cannot diagnose this class of freeze.
    if (m_session) {
        const QVariantMap lease = m_session->leaseDiagnostics();
        h.sections.insert(QStringLiteral("lease"), QStringLiteral("RS-BA1 session"));
        h.values.insert(QStringLiteral("lease"),
                        QStringLiteral("%1, %2")
                            .arg(lease.value(QStringLiteral("authenticated")).toBool()
                                     ? QStringLiteral("authenticated")
                                     : QStringLiteral("not authenticated"),
                                 lease.value(QStringLiteral("lastRenewalResult")).toString()));
        h.labels.insert(QStringLiteral("lease"), QStringLiteral("Lease"));
        h.order << QStringLiteral("lease");

        const qint64 ageMs = lease.value(QStringLiteral("lastAcceptedAgeMs")).toLongLong();
        h.values.insert(QStringLiteral("leaseage"),
                        ageMs >= 0 ? QStringLiteral("%1 ms").arg(ageMs)
                                   : QStringLiteral("no accepted token"));
        h.labels.insert(QStringLiteral("leaseage"), QStringLiteral("Last token ACK"));
        h.order << QStringLiteral("leaseage");

        h.values.insert(QStringLiteral("leaseseq"),
                        QStringLiteral("last %1 / next %2 / pending %3")
                            .arg(lease.value(QStringLiteral("lastRenewalSequence")).toUInt())
                            .arg(lease.value(QStringLiteral("nextInnerSequence")).toUInt())
                            .arg(lease.value(QStringLiteral("pendingRenewals")).toInt()));
        h.labels.insert(QStringLiteral("leaseseq"), QStringLiteral("Token sequence"));
        h.order << QStringLiteral("leaseseq");

        h.values.insert(QStringLiteral("leasecounts"),
                        QStringLiteral("%1 accepted / %2 reissued / %3 rejected / %4 stale")
                            .arg(lease.value(QStringLiteral("acceptedRenewals")).toULongLong())
                            .arg(lease.value(QStringLiteral("reissuedTokens")).toULongLong())
                            .arg(lease.value(QStringLiteral("rejectedRenewals")).toULongLong())
                            .arg(lease.value(QStringLiteral("ignoredAuthReplies")).toULongLong()
                                 + lease.value(QStringLiteral("ignoredControlPackets")).toULongLong()));
        h.labels.insert(QStringLiteral("leasecounts"), QStringLiteral("Token replies"));
        h.order << QStringLiteral("leasecounts");
    }

    if (!m_model->verified) {
        // Say so rather than presenting cross-referenced numbers as measured.
        h.values.insert(QStringLiteral("verified"), QStringLiteral("capabilities unverified"));
        h.labels.insert(QStringLiteral("verified"), QStringLiteral("Model data"));
        h.order << QStringLiteral("verified");
    }

    h.sections.insert(QStringLiteral("ovf"), QStringLiteral("Front end"));
    h.values.insert(QStringLiteral("ovf"), m_overflow ? QStringLiteral("OVERLOAD")
                                                      : QStringLiteral("ok"));
    h.labels.insert(QStringLiteral("ovf"), QStringLiteral("ADC overflow"));
    h.order << QStringLiteral("ovf");

    // Vd and Id only if the radio has actually reported them. A key absent from
    // `values` renders as "not reported", which is genuinely different from 0 V.
    if (m_vdVolts > 0.0) {
        h.values.insert(QStringLiteral("vd"), QStringLiteral("%1 V").arg(m_vdVolts, 0, 'f', 1));
        h.labels.insert(QStringLiteral("vd"), QStringLiteral("PA supply"));
        h.order << QStringLiteral("vd");
    }
    if (m_idAmps > 0.0) {
        h.values.insert(QStringLiteral("id"), QStringLiteral("%1 A").arg(m_idAmps, 0, 'f', 2));
        h.labels.insert(QStringLiteral("id"), QStringLiteral("PA current"));
        h.order << QStringLiteral("id");
    }
    // NO PA TEMPERATURE. The IC-705 does not report one, and the key is omitted
    // rather than reported as zero.
    return h;
}

IRadioBackend::LinkStats IcomCivBackend::linkStats() const { return m_link; }

}  // namespace AetherSDR::icom
