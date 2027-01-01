#include "core/backends/icom/IcomCivBackend.h"

#include <QPointer>

#include <QDateTime>
#include <QEventLoop>
#include <QHash>
#include <QHostAddress>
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
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <utility>
#include <span>

#include "core/AppActivity.h"
#include "core/NetworkModulationSettings.h"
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
    bool gatesReadiness;
};

constexpr TrackedStateField kTrackedStateFields[] = {
    {"frequency", "frequencyHz", true}, {"mode", "modeDataFilter", true},
    {"civ.20.3", "squelchPercent", false}, {"civ.22.18", "agcCode", true},
    {"civ.20.10", "rfPowerPercent", true}, {"ptt", "ptt", true}};

Q_LOGGING_CATEGORY(lcIcomPan, "aether.icom.pan")

Q_LOGGING_CATEGORY(lcIcomLink, "aether.icom.link")
Q_LOGGING_CATEGORY(lcIcomScheduler, "aether.icom.scheduler")
Q_LOGGING_CATEGORY(lcIcomIncident, "aether.icom.incident")

constexpr int kStandbyDisconnectTimeoutMs = 1500;

Q_LOGGING_CATEGORY(lcIcomAddr, "aether.icom.address")

Q_LOGGING_CATEGORY(lcIcomTx, "aether.icom.tx")

Q_LOGGING_CATEGORY(lcIcomCiv, "aether.icom.civ")

constexpr int kMeterTickMs = 10;
constexpr std::array<std::uint8_t, 5> kTxOnlyMeterSubs{{
    meter::kPower,
    meter::kSwr,
    meter::kAlc,
    meter::kComp,
    meter::kId,
}};
constexpr int kLinkTickMs = 1000;
constexpr qint64 kStateFreshMs = 5000;
constexpr RadioCapabilities::CwKeyerControl kIcomCwLimits{
    .minimumWpm = 6, .maximumWpm = 48, .minimumPitchHz = 300, .maximumPitchHz = 900};
constexpr int kIcomCwPitchSpan = kIcomCwLimits.maximumPitchHz - kIcomCwLimits.minimumPitchHz;
constexpr int kTunerRetrySlots = 20;
constexpr double kPanDragDeadZoneFraction = 0.01;
constexpr int kScopeEdgeHoldMs = 1000;
constexpr int kScopeEdgeQueuedHoldMs = 8000;
constexpr std::int64_t kScopeEdgeMatchHz = 1000;
constexpr int kScopeBlankSweepMs = 300;
constexpr int kScopeModeRequestGraceMs = 1500;
constexpr int kScopeSelectorSwitchMs = 1000;
constexpr int kScopeModeIndexCenter = 0;
constexpr int kScopeModeIndexScrollF = 1;
constexpr int kScopeModeIndexFixed = 2;
constexpr double kScopeFollowZoneFraction = 0.10;
constexpr double kScopeFollowInsetFraction = 0.25;
constexpr qint64 kScopeCommandedTuneMs = 2000;
constexpr qint64 kScopeCommandedTuneEchoMs = 10000;
constexpr qint64 kScopeEdgePanTrackMs = 500;
constexpr std::size_t kScopeCommandedTuneRing = 32;

bool isPttOrMenu(const CivFrame& frame)
{
    return frame.hasSub && ((frame.cmd == cmd::kControl && frame.sub == control::kPtt)
                           || (frame.cmd == cmd::kSetting && frame.sub == settingSub::kMenu));
}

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

const MemoryProfile* recallableMemoryProfile(const IcomModel* model) noexcept
{
    if (!model) {
        return nullptr;
    }
    const auto& memory = profileFor(*model).memory;
    return memory ? &*memory : nullptr;
}

bool hasThirtyDbCompression(MeterCalibration calibration) noexcept
{
    return calibration == MeterCalibration::Ic7300Mk2
        || calibration == MeterCalibration::Ic7851
        || calibration == MeterCalibration::Ic7610
        || calibration == MeterCalibration::Ic7760;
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

}

IcomCivBackend::IcomCivBackend(QObject* parent)
    : IRadioBackend(parent), m_model(&unknownModel())
{
    m_lookupHost = [this](const QString& host, HostReply reply) {
        return QHostInfo::lookupHost(host, this, std::move(reply));
    };
    m_abortHostLookup = &QHostInfo::abortHostLookup;
    m_clock.start();
    m_diagnosticInstanceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_civScheduler.setMaxReadInFlight(1);

    m_civPaceTimer = new QTimer(this);
    m_civPaceTimer->setSingleShot(true);
    m_civPaceTimer->setTimerType(Qt::PreciseTimer);
    connect(m_civPaceTimer, &QTimer::timeout, this, [this]() { pumpCiv(nowMs()); });

    m_dualTransceiveTrailingTimer = new QTimer(this);
    m_dualTransceiveTrailingTimer->setSingleShot(true);
    m_dualTransceiveTrailingTimer->setTimerType(Qt::PreciseTimer);
    connect(m_dualTransceiveTrailingTimer, &QTimer::timeout,
            this, &IcomCivBackend::flushDualTransceiveTrailingRead);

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
    if (m_nowMsForTest) { return *m_nowMsForTest; }
    return m_clock.elapsed();
}

IcomCivBackend::~IcomCivBackend()
{
    discardTxTripletBatch();
    resetReceiveMeterLeases(false);
    if (m_civPaceTimer) {
        m_civPaceTimer->stop();
    }
    if (m_dualTransceiveTrailingTimer) {
        m_dualTransceiveTrailingTimer->stop();
    }
    cancelPendingHostLookup();
    stopAndDestroySession();
    finishAx25PostResampleCapture();
    terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                       SchedulerWaiterOutcome::Cancelled);
}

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
    c.sessionControl = std::nullopt;
    c.panLifecycleControl = hasDualReceivers()
        ? std::optional{PanLifecycleControl{PanLifecycleControl::Creation::Native,
            {PanLifecycleAction::Create, PanLifecycleAction::Remove}}} : std::nullopt;
    c.audioStreamControl = std::nullopt;
    c.radioGraphicEqControl = std::nullopt;
    c.manufacturer = QStringLiteral("Icom");
    c.model = QString::fromUtf8(m.name.data(), static_cast<int>(m.name.size()));

    c.canCreateSlices = false;
    c.maxSlices = profile.selectedBandDualwatch ? 1 : m.receivers;
    c.maxPanadapters = m.hasScope ? (hasDualReceivers() ? 2 : 1) : 0;
    c.tuningMinHz = static_cast<double>(m.tuningMinHz);
    c.tuningMaxHz = static_cast<double>(m.tuningMaxHz);
    c.sliceFrequencyControl = {SliceFrequencyControl::Authority::Radio,
                               static_cast<qint64>(m.tuningMinHz),
                               static_cast<qint64>(m.tuningMaxHz)};
    c.receiveModeControl = std::nullopt;
    c.receiveFilterControl = std::nullopt;
    c.receiveAudioControl = std::nullopt;
    using AudioField = SliceAudioRequest::Field;
    // Only the dual-receiver monitor implements per-slice mute and pan.
    // The single-receiver path accepts gain alone.
    c.sliceAudioControl = hasDualReceivers()
        ? SliceAudioControl{{AudioField::Gain, AudioField::Mute, AudioField::Pan}}
        : SliceAudioControl{{AudioField::Gain}};
    c.receiveAudioExport = std::nullopt;
    c.receiveAudioPlayout = m_session && m_session->rxChannels() > 0
        ? std::optional{ReceiveAudioPlayout{200, 400}} : std::nullopt;
    c.dspParameterReset = std::nullopt;
    c.dspParameters = std::nullopt;
    c.receivePanCenterControl = std::nullopt;
    c.receivePanBandwidthControl = std::nullopt;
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
    c.hasRadioPttReadback = true;
    c.radioPttObservation = std::nullopt;
    c.txSliceControl = std::nullopt;
    c.hasRadioSideCwKeyer = c.canTransmit && profile.cwTextKeyer.has_value();
    c.cwTextControl = std::nullopt;
    c.hostCwKeyingControl = std::nullopt;
    c.cwTextKeyerName = QStringLiteral("CWK");
    c.cwTextMinWpm = profile.cwTextKeyer ? profile.cwTextKeyer->minWpm : 6;
    c.cwTextMaxWpm = profile.cwTextKeyer ? profile.cwTextKeyer->maxWpm : 48;
    RadioCapabilities::CwKeyerControl cw = kIcomCwLimits;
    if (profile.cwPitchStepHz > 1) {
        cw.pitchStepHz = profile.cwPitchStepHz;
    }
    c.cwSpeedMinWpm = cw.minimumWpm;
    c.cwSpeedMaxWpm = cw.maximumWpm;
    c.cwPitchMinHz = cw.minimumPitchHz;
    c.cwPitchMaxHz = cw.maximumPitchHz;
    c.cwPitchStepHz = cw.pitchStepHz;
    if (profile.supports(IcomFeature::CwKeyerControls)) {
        c.receiveCwPitchControl = ReceiveCwPitchControl{
            SliceFrequencyControl::Authority::Unknown, cw.minimumPitchHz,
            cw.maximumPitchHz, cw.pitchStepHz};
        if (c.canTransmit) {
            c.cwKeyerControl = cw;
        }
    }
    c.cwTextMaxMessageChars = profile.cwTextKeyer
        ? profile.cwTextKeyer->maxMessageChars : 30;
    c.cwTextAllowedCharacters =
        QStringLiteral("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz/'()?=+.\"-@^, :");
    c.cwTextHasProgress = false;
    c.cwTextHasStoredMacros = c.hasRadioSideCwKeyer
        && profile.cwTextKeyer->memoryKeyerSlots > 0;
    if (c.cwTextHasStoredMacros) {
        c.cwStoredMacrosControl = CwStoredMacrosControl{
            profile.cwTextKeyer->memoryKeyerSlots,
            c.cwTextMaxMessageChars,
            true,
            false,
            false,
            false,
            QStringLiteral("M"),
            QString::fromLatin1(kKeyerMemoryCharacters.data(),
                                static_cast<qsizetype>(kKeyerMemoryCharacters.size()))};
    }
    c.cwTextSupportsLive = false;
    c.cwTextSupportsSpeedModifiers = false;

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
    if (m.hasTransmit) {
        c.transmitDriveControl = RadioCapabilities::TransmitDriveControl{
            SliceFrequencyControl::Authority::Radio, true};
    }
    c.transmitDriveCeiling = std::nullopt;  // no watts-to-drive mapping

    for (const std::string_view mode : modeListFor(m))
        if (icom::modeIsReceiveOnly(m, mode))
            c.receiveOnlyModes << QString::fromUtf8(mode.data(),
                                                    static_cast<int>(mode.size()));

    if (basicFmProfileFor(m_model)) {
        c.fmTonePresentation = FmTonePresentation::Legacy;
    }
    const FmRepeaterProfile* repeaterProfile = basicFmProfileFor(m_model);
    c.hasFmRepeaterOffset = repeaterProfile && repeaterProfile->hasDuplex;
    // CI-V 0F is read in every mode and the radio applies it in every mode (#7702).
    c.vfoWideRepeaterDuplex = c.hasFmRepeaterOffset
        ? std::optional<RadioCapabilities::VfoWideRepeaterDuplex>(
              RadioCapabilities::VfoWideRepeaterDuplex{QStringLiteral("CI-V 0F")})
        : std::nullopt;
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

    c.radioOwnsDbmScale = false;

    c.hostModulates = false;

    c.takesTxAudioOverSeam = m.hasTransmit;

    c.hasRadioSideDsp = !profile.selectedBandDualwatch;

    c.hasLmsNoiseFilters = false;
    c.hasAudioPeakingFilter = false;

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
    if (m.hasTransmit && profile.supports(IcomFeature::DigitalPredistortion)
        && m_dpdSupport == DpdSupportState::Confirmed) {
        c.predistortionControl = RadioCapabilities::PredistortionControl{
            QStringLiteral("DPD"),
            QStringLiteral("DPD pre-distortion"),
            QStringLiteral("Toggle radio digital pre-distortion"),
            false,
            true};
    } else {
        c.predistortionControl = std::nullopt;
    }
    c.hasTransmitFrequencyCheck = supportsTransmitFrequencyCheck(&m);

    c.hasHostNoiseBlanker = false;
    c.hasDdcPanEdgeRolloff = false;
    if (m.hasScope) {
        const auto widths = availableBandwidthsHz();
        c.panZoomModes = RadioCapabilities::PanZoomModes{
            QStringLiteral("setPanBandwidth"),
            RadioCapabilities::PanZoomModes::Control::NativeScopeSpan,
            QVector<int>(widths.begin(), widths.end())};
    }
    c.panViewHold = scopeModesOffered()
        ? std::optional(RadioCapabilities::PanViewHold{1.0}) : std::nullopt;
    c.panFrameRateShaping = std::nullopt;
    c.panWaterfallRateShaping =
        PanWaterfallRateShaping{ true};

    c.hasDaxStreams = false;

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
    c.hasMainFanTelemetry = false;
    c.hasRadioDialLock = profile.supports(IcomFeature::DialLock);

    c.hasTuner = m.hasTransmit && profile.supports(IcomFeature::AntennaTuner);
    c.hasTunerMemories = false;

    c.hasSelectableMicInputs = false;

    c.hasDownwardExpander = false;
    c.alcMeterUnit = QStringLiteral("Percent");
    c.compressionMaximumDb = hasThirtyDbCompression(profile.meters.calibration)
        ? 30.0f : 25.0f;
    c.hasAgcThreshold = false;
    c.agcModes = profile.selectedBandDualwatch ? QStringList{}
        : QStringList{QStringLiteral("slow"), QStringLiteral("med"), QStringLiteral("fast")};
    c.hasModeIndependentSquelch = profile.hasModeIndependentSquelch;
    c.squelchLevelScale = profile.squelchScale
        ? measuredSquelchScale(*profile.squelchScale)
        : legacyDbmSquelchScale();
    c.hasCwTune = profile.hasCwTune;
    c.twoToneGenerator = std::nullopt;
    c.boardIdentity = std::nullopt;
    c.firmwareUpdateSource = std::nullopt;
    c.hasAmCarrierLevel = false;
    c.voxControl = m.hasTransmit
        ? std::optional(RadioCapabilities::VoxControl{/*hasDelay*/ profile.setMenu.voxDelayItem >= 0})
        : std::nullopt;
    c.txMonitorControl = m.hasTransmit
        ? std::optional(RadioCapabilities::TxMonitorControl{})
        : std::nullopt;
    c.lineoutControl = std::nullopt;
    if (const auto mod = modulationProfileFor(m)) {
        c.networkModulationRouting = RadioCapabilities::NetworkModulationRoutingControl{
            modInputChoiceName(*mod, mod->networkOnlyValue)};
    } else {
        c.networkModulationRouting = std::nullopt;
    }
    c.txWaterfallClientFlag = std::nullopt;

    if (m_model->hasScope || m_model->isKnown()) {
        const auto makeControl = [](const std::string& mode, int slot, int width) {
            RxFilterControl control;
            control.rttyCarrierLowCutHz = kDataPassbandLowCutHz;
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
                control.rttyCarrierLowCutHz = kDataPassbandLowCutHz;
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
            for (const auto& preset : c.rxFilterControl.presets) { c.rxFilterWidthsHz.append(preset.widthHz); }
            std::sort(c.rxFilterWidthsHz.begin(), c.rxFilterWidthsHz.end());
        } else {
            const FilterCapabilitiesKey key = filterCapabilitiesKey();
            c.rxFilterControl = makeControl(key.ladder, key.preset, key.widthHz);
            auto widths = filterWidthsForMode(key.ladder);
            if (widths.size() == 3 && key.widthHz > 0 && key.preset >= 1 && key.preset <= 3) {
                widths[3 - key.preset] = key.widthHz;
                std::sort(widths.begin(), widths.end());
            }
            c.rxFilterWidthsHz = QList<int>(widths.begin(), widths.end());
        }
    }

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
    c.alwaysUseClientSideSpots = true;
    c.hasRadioSideWaterfallAutoBlack = false;
    const MemoryProfile* memory = recallableMemoryProfile(m_model);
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

    c.clientSettingsDomains = {};
    c.extensionNamespaces << QStringLiteral("icom");

    return c;
}

void IcomCivBackend::publishCapabilities()
{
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
    m_publishedFilterKey = filterCapabilitiesKey();
    emit capabilitiesChanged();
}

void IcomCivBackend::publishIdentity(const QHostAddress& peer)
{
    RadioDelta r;
    if (!peer.isNull()) { r.peerAddress = peer.toString(); }
    const QString modelName = QString::fromUtf8(m_model->name.data(),
                                                static_cast<int>(m_model->name.size()));
    r.model = modelName;
    r.nickname = m_deviceName.isEmpty() ? modelName : m_deviceName;
    r.bandsRaw = QString::fromUtf8(m_model->bands.data(),
                                   static_cast<int>(m_model->bands.size()));
    emit radioChanged(r);
}

void IcomCivBackend::publishScopeDbmRange()
{
    if (!m_model->hasScope)
        return;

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
    const double marginDb = profileFor(*m_model).scopeFloorMarginDb;
    emit panRangeChanged(panId(), floorDbm - marginDb, floorDbm + m_scopeCal.spanDb);
}

QString IcomCivBackend::currentNeutralMode() const
{
    return QString::fromStdString(modeToNeutral(m_mode, m_dataMode));
}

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

IcomCivBackend::FilterCapabilitiesKey IcomCivBackend::filterCapabilitiesKey() const
{
    return {filterMode(m_mode, m_dataMode), m_filter, passbandWidthIsCurrent() ? m_ifWidthHz : 0};
}

void IcomCivBackend::publishModeState(ModeFilterReport report)
{
    const QString neutral = currentNeutralMode();
    if (neutral.isEmpty())
        return;
    SliceDelta s;
    s.mode = neutral;
    s.modeFilterReport = report;
    if (m_model && profileFor(*m_model).supports(IcomFeature::VfoMode)) {
        s.hardwareDataMode = m_dataMode ? 1 : 0;
    }
    const auto [low, high] = currentPassbandHz();
    s.filterLow  = low;
    s.filterHigh = high;
    emit sliceChanged(sliceId(), s);
    // Preserve every radio confirmation. Only a change to the filter controls
    // warrants a capability refresh (and a new TCI permission announcement).
    if (m_publishedFilterKey != filterCapabilitiesKey()) {
        publishCapabilities();
    }
}

bool IcomCivBackend::passbandWidthIsCurrent() const
{
    if (m_ifWidthMode != m_mode || m_ifWidthData != m_dataMode || m_ifWidthSlot != m_filter)
        return false;
    if (filterWidthLimitsFor(currentLadderMode().toStdString()).maxHz <= 0)
        return true;
    return m_ifWidthHz > 0;
}

std::pair<int, int> IcomCivBackend::currentPassbandHz() const
{
    const std::string ladder = currentLadderMode().toStdString();
    if (m_ifWidthHz > 0 && passbandWidthIsCurrent()) {
        const auto edges = passbandFromWidthAndPbt(passbandCentreHz(ladder, m_ifWidthHz),
                                                    m_ifWidthHz, m_pbtInner, m_pbtOuter);
        return {edges.lowHz, edges.highHz};
    }
    return passbandForModeAndFilter(ladder, m_filter);
}

void IcomCivBackend::publishPassband(ModeFilterReport report)
{
    const auto [low, high] = currentPassbandHz();
    SliceDelta s;
    s.modeFilterReport = report;
    s.filterLow  = low;
    s.filterHigh = high;
    emit sliceChanged(sliceId(), s);
}

void IcomCivBackend::requestPassbandState()
{
    if (!m_session)
        return;
    const std::uint8_t addr = m_session->civAddress();
    if (filterWidthLimitsFor(currentLadderMode().toStdString()).maxHz > 0) {
        const auto width = cmdReadFilterWidth(addr);
        queueRead(width, semanticKey(width), IcomCivScheduler::Priority::Maintenance);
    } else {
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
    if (m_dataMode)
        return profile->dataItem;
    switch (m_txBandwidthSlot) {
    case 0:  return profile->wideItem;
    case 1:  return profile->midItem;
    case 2:  return profile->narrowItem;
    default: return -1;
    }
}

void IcomCivBackend::cancelPendingHostLookup()
{
    if (m_pendingHostLookupId >= 0) {
        m_abortHostLookup(m_pendingHostLookupId);
        m_pendingHostLookupId = -1;
    }
}

void IcomCivBackend::startSession(const IcomSession::Params& params,
                                  std::uint64_t sessionGeneration,
                                  std::unique_ptr<IcomSession> session)
{
    if (sessionGeneration != m_sessionGeneration) {
        return;
    }
    stopAndDestroySession();
    m_session = std::move(session);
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
    // start() reports failures via disconnected, with the specific reason.
    QMetaObject::invokeMethod(sessionPtr, [sessionPtr, params]() {
        sessionPtr->start(params);
    }, Qt::QueuedConnection);
}

void IcomCivBackend::stopAndDestroySession()
{
    for (ModInputSlot& slot : m_modSlots) {
        slot.pending.reset();
    }
    for (auto& entry : m_antennaReplayPermits) {
        if (entry.allowed) {
            entry.allowed->store(false, std::memory_order_release);
        }
    }
    m_antennaReplayPermits.clear();

    if (!m_session) {
        return;
    }
    disconnect(m_session.get(), nullptr, this, nullptr);
    if (!m_sessionThread) {
        m_session->stop();
        m_session.release()->deleteLater();
        return;
    }

    auto worker = std::move(m_sessionThread);
    auto* session = m_session.release();
    // The queued stop follows the emergency CI-V writes. Never wait on a
    // blocking invoke before starting the deadline. Arm both cleanup paths
    // before posting stop so even a finish racing a timeout is collected.
    connect(worker.get(), &QThread::finished, session, &QObject::deleteLater);
    connect(worker.get(), &QThread::finished, worker.get(), &QObject::deleteLater,
            Qt::QueuedConnection);
    QMetaObject::invokeMethod(session, [session] {
        session->stop();
        QThread::currentThread()->quit();
    }, Qt::QueuedConnection);
    if (!worker->wait(3000)) {
        qCWarning(lcIcomScheduler) << "Icom session cleanup still running after 3 s";
        worker.release(); // finished will delete the thread on the owning event loop.
    }
}

void IcomCivBackend::configureSettingsScope(const RadioSettingsScope& scope,
                                            const RadioSerialIdentity& /*identity*/)
{
    m_settingsScope = scope;
    m_autoModInputEnabled = NetworkModulationSettings::autoSelectEnabled(m_settingsScope);
}

void IcomCivBackend::connectRadio(const RadioConnectRequest& request)
{
    if (m_dualRestoring || m_modRestoring) {
        emit connectionError(QStringLiteral("Disconnect restoration is still completing; connect again after disconnect."));
        return;
    }
    disconnectRadio();

    if (m_settingsScope.isValid()) {
        m_autoModInputEnabled = NetworkModulationSettings::autoSelectEnabled(m_settingsScope);
    }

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
    const bool haveCiv = request.params.contains(QStringLiteral("icom.civAddress"));
    const uint civParam = request.params.value(QStringLiteral("icom.civAddress"), 0).toUInt();
    const bool civValid = haveCiv && civParam > 0 && civParam <= 0xFF;
    p.civAddress = civValid ? static_cast<std::uint8_t>(civParam)
                            : IcomSettings::kDefaultCivAddress;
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

    // A manual probe has just resolved this endpoint. Retries carry only
    // the name so a DHCP change cannot pin them to the previous session.
    const QHostAddress probed = request.params.value(QStringLiteral("icom.probedAddress")).value<QHostAddress>();
    if (!request.automaticReconnect && probed.protocol() == QAbstractSocket::IPv4Protocol) {
        p.host = probed;
        startSession(p, sessionGeneration);
        return;
    }

    m_pendingHostLookupId = m_lookupHost(
        normalizedHost,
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
                emit connectionError(info.addresses().isEmpty()
                    ? QStringLiteral("No addresses found for Icom host %1.").arg(normalizedHost)
                    : QStringLiteral("Icom host %1 resolved only to IPv6. RS-BA1 requires IPv4.")
                          .arg(normalizedHost));
                return;
            }
            params.host = ipv4;
            startSession(params, sessionGeneration);
        });
}

void IcomCivBackend::disconnectRadio(const RadioDisconnectRequest& request)
{
    if (m_modRestoring || m_dualRestoring) {
        return;
    }
    if (!request.requestStandby || !m_connected) {
        disconnectRadio();
        return;
    }
    const auto standbyItem = profileFor(*m_model).remoteStandbyItem;
    if (!standbyItem) {
        emit disconnectStatus(tr("Icom standby skipped. Remote standby is not supported on this model."));
        disconnectRadio();
        return;
    }
    if (m_standbyPhase != StandbyPhase::Idle) {
        return;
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

    const QPointer<IcomCivBackend> alive(this);
    if (hasOwnedModInputsToRestore()) {
        (void)restoreModInputsConfirmed();
        if (!alive) { return; }
        if (m_linkLostDuringRestore) {
            m_standbyOutcome = tr("Icom standby skipped because the radio link was lost.");
            disconnectRadio();
            return;
        }
        if (!m_connected) { return; }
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
    for (int i = 0; i < 64 && !m_civScheduler.idle(); ++i) {
        pumpCiv(now);
    }
}

void IcomCivBackend::disconnectRadio()
{
    if (m_dualRestoring || m_modRestoring) { return; }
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
    if (m_connected && !standbyPowerSent && hasOwnedModInputsToRestore()) {
        (void)restoreModInputsConfirmed();
        if (!alive) { return; }
    }
    if (hasDualReceivers() && m_session && m_session->isConnected() && m_session->isLinkHealthy()
        && m_connected && !m_keyed
        && (!m_dualWrittenPresets.empty() || m_dualWatchOwned)) {
        if (!restoreDualScopePresetsConfirmed() && alive) {
            qCWarning(lcIcomPan) << "scope preset restoration did not confirm before disconnect";
        }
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
    m_dualWatch.reset();
    resetModInputSessionState();
    m_pcAudioEnabled.reset();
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
    if (m_dualTransceiveTrailingTimer) {
        m_dualTransceiveTrailingTimer->stop();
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
    resetDualTransceiveState();
    m_pendingMode.reset();
    m_dualControlPollPhase = 0;
    m_transmitFrequencyCheck = false;
    m_xfcReleaseRequired = false;
    m_tunerStatusPending = false;
    m_tunerStartRefused = false;
    m_tunerCycleRunning = false;
    m_tunerPollsToSkip = 0;
    m_radioDialLocked.reset();
    resetDpdState();
    m_nrEnableSent = m_nbEnableSent = m_anfEnableSent = m_mnEnableSent = -1;
    m_voxEnableSent = m_monitorSent = -1;
    m_repeaterToneOn.reset();
    m_repeaterTsqlOn.reset();
    m_basicTsqlRequestedMode.clear();
    m_repeaterToneHz.reset();
    m_repeaterOffsetDirection.reset();
    m_duplexReadReportsShift = false;
    m_repeaterOffsetHz.reset();
    m_repeaterAccess.reset();
    m_repeaterRxToneHz.reset();
    m_repeaterDtcsCode.reset();
    m_repeaterDtcsTxReverse.reset();
    m_repeaterDtcsRxReverse.reset();
    m_repeaterTxFrequencyHz.reset();
    m_controlsValueKnown.clear();
    m_controlsSeen.clear();
    m_confirmedState.clear();
    m_squelchOnAtZero = false;
    m_squelchOn = false;
    ++m_stateContext;
    m_controlsSent.clear();
    m_controlsScheduled.clear();
    m_framesObserved = 0;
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
    // The operator asked for this disconnect, so a link lost during the restore
    // is not a connection error. One would also cancel a pending radio switch.
    const bool linkLost = std::exchange(m_linkLostDuringRestore, false);
    if (m_connected || linkLost) {
        m_connected = false;
        if (!standbyOutcome.isEmpty()) { qCInfo(lcIcomLink).noquote() << standbyOutcome; }
        emitFinalDisconnectStatus(standbyOutcome);
        if (!alive) { return; }
        emit disconnected();
    }
}

void IcomCivBackend::retireReceiveData()
{
    discardTxTripletBatch();
    resetReceiveMeterLeases(false);
}

bool IcomCivBackend::isConnected() const { return m_connected; }

void IcomCivBackend::sendConnectReadBurst()
{
    if (!m_session)
        return;
    if (m_civDetectTimer)
        m_civDetectTimer->stop();
    m_connectHydrating = true;
    m_connectHydrateUntilMs = nowMs() + kConnectHydrateMaxMs;
    updateReadPipelineWidth();

    const auto queueStartupRead = [this](const std::vector<std::uint8_t>& frame) {
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Maintenance);
    };
    const auto queueCoreRead = [this](const std::vector<std::uint8_t>& frame) {
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Control);
    };
    queueRead(cmdReadId(m_session->civAddress()), "identity.directed",
              IcomCivScheduler::Priority::Control);
    if (hasSelectedBandDualwatch()) {
        pollSelectedBandRadio();
        queueStartupRead(buildFrameSub(m_session->civAddress(), cmd::kScope, scope::kSingleDual));
        return;
    }
    queueCoreRead(cmdReadFrequency(m_session->civAddress()));
    queueCoreRead(cmdReadMode(m_session->civAddress()));
    if (profileFor(*m_model).supports(IcomFeature::VfoMode)) {
        queueCoreRead(cmdReadVfoMode(m_session->civAddress()));
    }
    queueCoreRead(buildFrameSub(m_session->civAddress(), cmd::kControl, control::kPtt));
    queueCoreRead(cmdReadLevel(m_session->civAddress(), level::kRfPower));
    queueCoreRead(cmdReadFunction(m_session->civAddress(), func::kAgc));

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
    if (const auto network = profile.networkConfiguration) {
        for (int item : {network->effectiveIpItem, network->subnetMaskItem,
                         network->gatewayItem, network->networkNameItem}) {
            queueStartupRead(cmdReadSetting(m_session->civAddress(), item));
        }
    }

    for (std::uint8_t which : {level::kAf, level::kSquelch,
                               level::kMicGain, level::kCompLevel, level::kMonitor,
                               level::kNrLevel, level::kNbLevel,
                               level::kNotchPos, level::kRf, level::kVoxGain,
                               level::kCwPitch, level::kKeySpeed}) {
        queueStartupRead(cmdReadLevel(m_session->civAddress(), which));
    }

    for (std::uint8_t fn : {func::kPreamp, func::kNoiseReduce,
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

    const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
    if (fm && fm->hasDuplex) {
        queueStartupRead(cmdReadRepeaterOffsetDirection(m_session->civAddress()));
        queueStartupRead(cmdReadRepeaterOffset(m_session->civAddress()));
    }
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

    {
        const auto width = cmdReadFilterWidth(m_session->civAddress());
        queueStartupRead(width);
    }
    for (std::uint8_t which : {level::kPbtInner, level::kPbtOuter})
        queueStartupRead(cmdReadLevel(m_session->civAddress(), which));

    if (txBandwidthProfileFor(*m_model))
        queueStartupRead(cmdReadFunction(m_session->civAddress(), func::kTxBandwidth));

    queueStartupRead(cmdReadAttenuator(m_session->civAddress()));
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
    const MemoryProfile* supported = recallableMemoryProfile(m_model);
    if (m_memoryRefreshActive || !m_session || !supported) {
        return;
    }
    const MemoryProfile& memory = *supported;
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

bool IcomCivBackend::adoptCivIdentity(std::uint8_t address, std::uint8_t modelId)
{
    if (m_civAmbiguous || !m_session) {
        return false;
    }
    if (m_civAddressPinned && address != m_session->civAddress()) {
        return false;
    }
    if (m_civReported != 0) {
        if (m_civReported == address && m_civModelId == modelId) {
            return false;
        }
        m_civAmbiguous = true;
        terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                           SchedulerWaiterOutcome::Cancelled);
        if (capabilities().hasRadioSideCwKeyer) {
            queueEmergencyWriteNoReply(cmdAbortCwMessage(m_session->civAddress()),
                                       "cw.message");
            pumpCiv(nowMs());
        }
        if (m_keyed || m_tuning || m_pendingPttIntent.value_or(false)) {
            if (m_lastTxOperation.permitsCleanup()) {
                setKeying(false, m_lastTxOperation);
            } else {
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
    resetDpdState();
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
    m_scopeCal.spanDb = ScopeCalibration::forGeometry(geometry).spanDb;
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
            m_wakeOnConnect = false;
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
    m_frequencyHz = 0;
    m_lastIncident.clear();
    m_civScheduler.clearTransactionHistory();
    m_civScheduler.setTxActive(false);
    m_civScheduler.setInteractiveQuietUntil(0, 0);
    m_pttIncidentReported = false;
    m_civBacklogIncidentReported = false;
    m_txSpeakerMuteUntilMs = 0;
    m_monitorConfirmedOff = false;
    m_lastTransceiveAtMs = -1;
    resetDualTransceiveState();
    m_pendingMode.reset();
    m_repeaterTsqlOn.reset();
    m_basicTsqlRequestedMode.clear();
    m_compEnable = false;
    m_dualControlPollPhase = 0;
    m_scope = ScopeDecoder{};
    m_scopeCal = ScopeCalibration{};
    m_lastInboundCivAtMs = 0;
    m_lastOutboundCiv.clear();
    m_lastOutboundCivKey.clear();
    m_lastOutboundCivAtMs = 0;
    resetModInputSessionState();

    m_model = &unknownModel();
    publishIdentity(m_session->peerAddress());

    m_rxResampler = std::make_unique<Resampler>(
        static_cast<double>(m_audioRateHz), static_cast<double>(kEngineAudioRateHz),
        4096, TxVoiceProcessor::kVoiceSrcTransitionBandPercent);

    m_civDetectTimer = new QTimer(this);
    const std::uint64_t generation = m_sessionGeneration;
    connect(m_civDetectTimer, &QTimer::timeout, this, [this, generation] {
        requestCivIdentity(generation);
    });
    m_civDetectTimer->start(kCivDetectIntervalMs);
    requestCivIdentity(generation);
    applyScopeStartup();

    emit connected();
    publishCapabilities();

    emit panCenterBandwidthChanged(panId(), 0.0, 0.0);

    SliceDelta s;
    s.panId = panId();
    s.inUse = true;
    s.active = true;
    s.txSlice = false;
    emit sliceChanged(sliceId(), s);

    publishModeList();

    discardTxTripletBatch();
    resetReceiveMeterLeases(true);
    m_lastTxAudioSource = TxAudioSource::Microphone;
    publishMeterDefs();

    emit panRfGainInfoChanged(panId(), 0, 100, 1, QStringLiteral("%"));

    m_meters.setVisible(MeterId::SMeter, true);
    m_meters.setVisible(MeterId::Overflow, true);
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
    } else if (m_model && m_model->isKnown() && !hasDualReceivers()) {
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

void IcomCivBackend::resetDpdState()
{
    m_dpdSupport = DpdSupportState::Unknown;
    m_dpdEnabled.reset();
    m_dpdRequested.reset();
    m_dpdConfirmedAtMs = -1;
    m_dpdTxContext.reset();
    m_confirmedState.remove(QStringLiteral("dpd"));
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
    if (m_dualTransceiveTrailingTimer) {
        m_dualTransceiveTrailingTimer->stop();
    }
    m_connectHydrating = false;
    m_connectHydrateUntilMs = 0;
    finishMemoryRefresh(false);
    m_civScheduler.setTxActive(false);
    updateReadPipelineWidth();
    m_txSpeakerMuteUntilMs = 0;
    m_lastTransceiveAtMs = -1;
    resetDualTransceiveState();
    m_pendingMode.reset();
    ++m_sessionGeneration;
    refreshAntennaReplayPermits(nowMs());
    if (m_session) {
        disconnect(m_session.get(), nullptr, this, nullptr);
    }
    terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                       SchedulerWaiterOutcome::Cancelled);

    if (!m_modRestoring && hasOwnedModInputsToRestore()) {
        warnUnrestoredModInputs(QStringLiteral("link dropped before restoring"));
    }
    resetModInputSessionState();
    m_usbModLevelPercent = -1;
    m_accessoryModLevelPercent = -1;
    m_networkModLevelPercent = -1;
    m_micGainReported = false;
    m_squelchOnAtZero = false;
    m_squelchOn = false;
    m_pcAudioEnabled.reset();
    m_gpsSource = -1;
    m_gpsPositionValid = false;
    m_ntpAccess.finish();
    resetDpdState();

    if (extendedFmReadbackProfileFor(m_model)) {
        SliceDelta d;
        d.fmDtcsCode = -1;
        d.fmDtcsTxReverse = false;
        d.fmDtcsRxReverse = false;
        emit sliceChanged(sliceId(), d);
    }

    if (m_modRestoring) {
        // A reconnect started from disconnected() must not run inside the
        // restore loop: the disconnect below it would tear down the new session.
        m_linkLostDuringRestore = was;
        return;
    }
    const QPointer<IcomCivBackend> alive(this);
    if (!m_unrestoredModWarning.isEmpty()) { emitFinalDisconnectStatus(reason); }
    if (alive && was) { emit disconnected(); }
    if (alive && !reason.isEmpty()) { emit connectionError(reason); }
}

void IcomCivBackend::emitFinalDisconnectStatus(const QString& outcome)
{
    // The window shows this after the disconnect's own messages, which would
    // otherwise replace the earlier warning before anyone could read it.
    QStringList parts{outcome, std::exchange(m_unrestoredModWarning, {})};
    parts.removeAll(QString());
    if (!parts.isEmpty()) { emit disconnectStatus(parts.join(QLatin1Char(' '))); }
}

qint64 IcomCivBackend::modIdleFreshMs() const noexcept
{
    return m_modRestoring ? kPttPollMs : kModIdleFreshMs;
}

bool IcomCivBackend::transmitterConfirmedIdle(qint64 now) const noexcept
{
    return m_connected && m_session && m_session->isConnected() && m_session->isLinkHealthy()
        && m_civReported && !m_civAmbiguous
        && m_session->civAddress() == m_civReported
        && m_modIdleConfirmedAtMs && now - *m_modIdleConfirmedAtMs < modIdleFreshMs()
        && !m_keyed
        // A PTT poll sent before the tuner start can still answer "receive".
        // A restore sends no tuner reads, so these could never clear there.
        && (m_modRestoring || (!m_tuning && !m_pendingPttIntent
                               && !m_tunerStatusPending && !m_tunerCycleRunning));
}

int IcomCivBackend::modInputItemForSlot(const ModulationProfile& mod, int slotIndex) const noexcept
{
    if (slotIndex == 0) {
        return mod.dataOffInputItem;
    }
    if (hasDualReceivers()) {
        if (slotIndex >= 1 && slotIndex <= 3 && m_model && profileFor(*m_model).dualReceiver) {
            return profileFor(*m_model).dualReceiver->dataInputItems[slotIndex - 1];
        }
        return -1;
    }
    return slotIndex == 1 ? mod.dataInputItem : -1;
}

QString IcomCivBackend::modInputSlotName(int slotIndex) const
{
    if (slotIndex == 0) {
        return QStringLiteral("DATA OFF MOD");
    }
    if (hasDualReceivers() && slotIndex >= 1 && slotIndex <= 3) {
        return QStringLiteral("DATA%1 MOD").arg(slotIndex);
    }
    return QStringLiteral("DATA MOD");
}

QString IcomCivBackend::modInputChoiceName(const ModulationProfile& mod, int value)
{
    for (const ModulationInputChoice& choice : mod.choices) {
        if (choice.value == value) {
            return QString::fromUtf8(choice.label.data(),
                                     static_cast<int>(choice.label.size()));
        }
    }
    return QStringLiteral("unknown(%1)").arg(value);
}

QString IcomCivBackend::modInputRecoveryHint() const
{
    if (hasDualReceivers()) {
        return QStringLiteral(
            "Recover on the radio's front panel under MENU > SET > Connectors > MOD Input "
            "(DATA OFF MOD and DATA1-3 MOD).");
    }
    return QStringLiteral(
        "Recover on the radio's front panel under MENU > SET > Connectors > MOD Input "
        "(DATA OFF MOD and DATA MOD).");
}

bool IcomCivBackend::hasOwnedModInputsToRestore() const noexcept
{
    const auto mod = currentModulationProfile();
    if (!mod) {
        return false;
    }
    for (int i = 0; i < static_cast<int>(m_modSlots.size()); ++i) {
        const ModInputSlot& slot = m_modSlots[static_cast<std::size_t>(i)];
        if (slot.owned && slot.latchOriginalValue.has_value()
            && modInputItemForSlot(*mod, i) >= 0) {
            return true;
        }
    }
    return false;
}

void IcomCivBackend::resetModInputSessionState()
{
    // m_modRestoring stays set here: only restoreModInputsConfirmed() clears it,
    // because its nested loop may still be on the stack.
    m_modIdleConfirmedAtMs.reset();
    m_modRestoreReadingSlot.reset();
    m_modRestoreCheckedSlot.reset();
    m_modSlots = {};
    m_modRestoreExpected = {};
    m_modRestoreFailedSlots.clear();
    m_dataOffModInput = -1;
    m_dataModInput = -1;
    m_dualModInputs.fill(-1);
    m_lastModInputWarning.clear();
}

bool IcomCivBackend::autoModInputEligible(int slotIndex) const noexcept
{
    if (!m_autoModInputEnabled || m_modRestoring || m_dualRestoring
        || m_standbyPhase != StandbyPhase::Idle) {
        return false;
    }
    if (slotIndex == 0) {
        return m_pcAudioEnabled.value_or(false);
    }
    if (!hasDualReceivers()) {
        return slotIndex == 1;
    }
    const ReceiverState& tx = m_receivers[m_dualTxReceiver];
    return m_dualSplit.has_value() && !m_dualRequestedTxReceiver && tx.modeKnown
        && tx.data == slotIndex;
}

void IcomCivBackend::queueModInputWrite(ModInputSlot& slot, ModInputWrite::Kind kind, int item, int value)
{
    const auto addr = m_session->civAddress();
    const auto write = cmdWriteSetting(addr, item, static_cast<std::uint8_t>(value));
    const std::string key = semanticKey(write);
    slot.pending = ModInputWrite{kind, value, key};
    if (kind == ModInputWrite::Kind::Manual) {
        sendUserCommand(write);
        return;
    }
    const auto priority = kind == ModInputWrite::Kind::Setup
        ? IcomCivScheduler::Priority::Control : IcomCivScheduler::Priority::Operator;
    queueWrite(write, key, priority, true);
    queueRead(cmdReadSetting(addr, item), key, priority);
}

// The session worker checks the same permit for its initial handoff and replay.
// Revocation must distinguish a queued packet from one the worker already admitted.
bool IcomCivBackend::ModInputWrite::Permit::admit() noexcept
{
    if (TxCoordinator::monotonicMs() >= deadline) {
        return false;
    }
    State expected = State::Waiting;
    return state.compare_exchange_strong(expected, State::Sent) || expected == State::Sent;
}

IcomCivBackend::ModInputWrite::Permit::State IcomCivBackend::ModInputWrite::Permit::revoke() noexcept
{
    return state.exchange(State::Revoked);
}

void IcomCivBackend::refreshModInputWrites(qint64 now, bool cancelAll)
{
    for (int i = 0; i < static_cast<int>(m_modSlots.size()); ++i) {
        ModInputSlot& slot = m_modSlots[i];
        auto& pending = slot.pending;
        if (!pending || pending->kind == ModInputWrite::Kind::Manual) {
            continue;
        }
        const bool eligible = pending->kind == ModInputWrite::Kind::Restore
            ? m_modRestoring && m_modRestoreExpected[i].has_value() : autoModInputEligible(i);
        if (!cancelAll && eligible && transmitterConfirmedIdle(now)
            && (!pending->permit || TxCoordinator::monotonicMs() < pending->permit->deadline)) {
            continue;
        }
        if (pending->dispatched && (!pending->permit
                || pending->permit->revoke() == ModInputWrite::Permit::State::Sent)) {
            // Retain the confirmation read and responsibility for a change already sent.
            pending->permit.reset();
            continue;
        }
        if (pending->kind == ModInputWrite::Kind::Setup && pending->dispatched) {
            slot.autoAttempted = false;
            slot.owned = false;
            slot.latchOriginalValue.reset();
        }
        m_civScheduler.cancelQueued(pending->key);
        pending.reset();
    }
}

std::function<bool()> IcomCivBackend::dispatchModInputWrite(const std::string& key, qint64 now)
{
    for (ModInputSlot& slot : m_modSlots) {
        if (!slot.pending || slot.pending->dispatched || slot.pending->key != key) {
            continue;
        }
        ModInputWrite& write = *slot.pending;
        write.dispatched = true;
        write.awaitingAck = true;
        if (write.kind != ModInputWrite::Kind::Restore) {
            slot.autoAttempted = true;
            const auto mod = currentModulationProfile();
            if (mod && write.value == mod->networkOnlyValue && slot.currentValue >= 0
                && slot.currentValue != mod->networkOnlyValue) {
                slot.latchOriginalValue = slot.currentValue;
                slot.owned = true;
            }
        }
        if (write.kind == ModInputWrite::Kind::Manual) {
            return {};
        }
        // A worker handoff or RS-BA1 replay can outlive this scheduler transaction.
        // Only the backend owns the permit. A later idle report cannot revive it.
        write.permit = std::make_shared<ModInputWrite::Permit>();
        const qint64 remaining = m_modIdleConfirmedAtMs.value_or(now - modIdleFreshMs())
            + modIdleFreshMs() - now;
        write.permit->deadline = TxCoordinator::monotonicMs()
            + std::min<qint64>(remaining, m_civScheduler.readTimeoutMs());
        return [permit = std::weak_ptr(write.permit)] {
            const auto active = permit.lock();
            return active && active->admit();
        };
    }
    return {};
}

void IcomCivBackend::maybeRunAutoModInputSetup()
{
    if (!m_connected || !m_session || !m_autoModInputEnabled || !m_model || !m_model->isKnown()
        || !transmitterConfirmedIdle(nowMs())) {
        return;
    }
    const auto mod = currentModulationProfile();
    if (!mod) {
        return;
    }
    bool queuedAny = false;
    for (int i = 0; i < static_cast<int>(m_modSlots.size()); ++i) {
        ModInputSlot& slot = m_modSlots[i];
        if (!autoModInputEligible(i) || slot.autoAttempted || slot.currentValue < 0 || slot.pending) {
            continue;
        }
        if (slot.currentValue == mod->networkOnlyValue) {
            slot.autoAttempted = true;
            continue;
        }
        const int item = modInputItemForSlot(*mod, i);
        if (item >= 0) {
            queueModInputWrite(slot, ModInputWrite::Kind::Setup, item, mod->networkOnlyValue);
            queuedAny = true;
        }
    }
    if (queuedAny) {
        pumpCiv(nowMs());
    }
}

void IcomCivBackend::handleModInputReply(int slotIndex, std::uint8_t reported,
                                         IcomCivScheduler::Observation observation)
{
    const auto mod = currentModulationProfile();
    if (!mod || slotIndex < 0 || slotIndex >= static_cast<int>(m_modSlots.size())) {
        return;
    }
    refreshModInputWrites(nowMs());
    ModInputSlot& slot = m_modSlots[static_cast<std::size_t>(slotIndex)];
    const int previous = slot.currentValue;
    slot.currentValue = reported;
    if (hasDualReceivers()) {
        m_dualModInputs[static_cast<std::size_t>(slotIndex)] = reported;
        m_dataOffModInput = m_dualModInputs[0];
        const int active = m_receivers[m_dualTxReceiver].data;
        m_dataModInput = active > 0 ? m_dualModInputs[static_cast<std::size_t>(active)] : -1;
    } else if (slotIndex == 0) {
        m_dataOffModInput = reported;
    } else if (slotIndex == 1) {
        m_dataModInput = reported;
    }

    const auto relinquish = [&] {
        if (slot.pending) {
            m_civScheduler.cancelQueued(slot.pending->key);
            slot.pending.reset();
        }
        slot.owned = false;
        slot.latchOriginalValue.reset();
        slot.autoAttempted = true;
    };

    if (m_modRestoring) {
        auto& target = m_modRestoreExpected[slotIndex];
        if (!target) {
            return;
        }
        const int item = modInputItemForSlot(*mod, slotIndex);
        const std::string key = semanticKey(cmdReadSetting(m_session->civAddress(), item));
        const bool matched = observation == IcomCivScheduler::Observation::Accepted
            && m_civScheduler.stats().lastCompletedKey == key;
        if (matched && m_modRestoreReadingSlot == slotIndex) {
            m_modRestoreReadingSlot.reset();
        }
        if (slot.pending && slot.pending->dispatched) {
            if (matched) {
                if (reported != *target) {
                    m_modRestoreFailedSlots.insert(slotIndex);
                }
                target.reset();
                relinquish();
            } else if (reported != mod->networkOnlyValue && reported != *target) {
                // A new operator choice also retires a possible transport replay.
                target.reset();
                relinquish();
            }
        } else if (reported != mod->networkOnlyValue) {
            // Even a delayed poll during the idle wait can retire our ownership.
            m_civScheduler.cancelQueued(key);
            target.reset();
            relinquish();
        } else if (matched && !slot.pending && !m_keyed) {
            // The source read can outlive the initial idle report. Require a
            // separate, solicited PTT reply immediately before this setter.
            m_modRestoreCheckedSlot = slotIndex;
            m_modIdleConfirmedAtMs.reset();
            queueRead(buildFrameSub(m_session->civAddress(), cmd::kControl, control::kPtt),
                      "ptt", IcomCivScheduler::Priority::Operator);
        }
        return;
    }

    if (slot.pending && slot.pending->dispatched) {
        const int expected = slot.pending->value;
        if (observation == IcomCivScheduler::Observation::Accepted
            || !slot.pending->awaitingAck || reported == expected) {
            slot.pending.reset();
            if (reported != expected || expected != mod->networkOnlyValue) {
                relinquish();
            }
            if (reported != expected) {
                emit configurationWarning(QStringLiteral(
                    "Icom modulation input: %1 read back as %2 instead of %3. %4")
                    .arg(modInputSlotName(slotIndex),
                         modInputChoiceName(*mod, reported),
                         modInputChoiceName(*mod, expected),
                         modInputRecoveryHint()));
            }
        } else if (reported != previous) {
            relinquish();
        }
    } else if (previous >= 0 && reported != previous
               && (!slot.pending || slot.pending->kind != ModInputWrite::Kind::Manual)) {
        relinquish();
        qCInfo(lcIcomLink).noquote()
            << "modulation input" << modInputSlotName(slotIndex)
            << "changed externally to" << modInputChoiceName(*mod, reported)
            << "- relinquishing session ownership";
    }

    maybeRunAutoModInputSetup();
    publishPhoneModulationLevel();
    checkModInput();
}

void IcomCivBackend::handleModInputAckOrRefusal(const std::string& completedKey, bool accepted)
{
    const auto mod = currentModulationProfile();
    if (!mod || !m_session) {
        return;
    }
    for (int i = 0; i < static_cast<int>(m_modSlots.size()); ++i) {
        ModInputSlot& slot = m_modSlots[i];
        if (!slot.pending || !slot.pending->awaitingAck || slot.pending->key != completedKey) {
            continue;
        }
        slot.pending->permit.reset();
        slot.pending->awaitingAck = false;
        if (accepted) {
            return;
        }
        const int expected = slot.pending->value;
        slot.pending.reset();
        if (m_modRestoring) {
            m_modRestoreFailedSlots.insert(i);
            m_modRestoreExpected[i].reset();
            m_civScheduler.cancelQueued(completedKey);
            return;
        }
        if (expected == mod->networkOnlyValue) {
            slot.owned = false;
            slot.latchOriginalValue.reset();
        }
        emit configurationWarning(QStringLiteral(
            "Icom modulation input: the radio refused setting %1 to %2. %3")
            .arg(modInputSlotName(i),
                 modInputChoiceName(*mod, expected),
                 modInputRecoveryHint()));
        return;
    }
}

void IcomCivBackend::queueNextModRestoreRead(qint64 now)
{
    if (!m_civScheduler.idle()) {
        return;
    }
    // A refused or timed-out source read cannot authorize a write. Continue
    // with the other inputs instead of retrying the same read until timeout.
    const auto unanswered = std::exchange(m_modRestoreReadingSlot, std::nullopt);
    if (unanswered && m_modRestoreExpected[*unanswered]) {
        m_modRestoreFailedSlots.insert(*unanswered);
        m_modRestoreExpected[*unanswered].reset();
    }
    if (!transmitterConfirmedIdle(now)) {
        return;
    }
    const auto mod = currentModulationProfile();
    if (!mod || !m_session) {
        return;
    }
    for (int i = 0; i < static_cast<int>(m_modSlots.size()); ++i) {
        if (!m_modRestoreExpected[i] || m_modSlots[i].pending) {
            continue;
        }
        const int item = modInputItemForSlot(*mod, i);
        if (item >= 0) {
            m_modRestoreReadingSlot = i;
            queueRead(cmdReadSetting(m_session->civAddress(), item), {},
                      IcomCivScheduler::Priority::Operator);
            return;
        }
    }
}

void IcomCivBackend::warnUnrestoredModInputs(const QString& reason, const QStringList& slotNames)
{
    const auto mod = currentModulationProfile();
    if (!mod) {
        return;
    }
    QStringList affected = slotNames;
    if (affected.isEmpty()) {
        for (int i = 0; i < static_cast<int>(m_modSlots.size()); ++i) {
            const ModInputSlot& slot = m_modSlots[static_cast<std::size_t>(i)];
            if (slot.owned && slot.latchOriginalValue.has_value()
                && modInputItemForSlot(*mod, i) >= 0) {
                affected << modInputSlotName(i);
            }
        }
    }
    if (affected.isEmpty()) {
        return;
    }
    const QString netName = modInputChoiceName(*mod, mod->networkOnlyValue);
    m_unrestoredModWarning = QStringLiteral(
        "Icom modulation input: %1 %2 (may remain on %3). %4")
        .arg(reason, affected.join(QStringLiteral(", ")), netName, modInputRecoveryHint());
    emit configurationWarning(m_unrestoredModWarning);
}

bool IcomCivBackend::restoreModInputsConfirmed()
{
    refreshModInputWrites(nowMs(), true);
    const auto mod = currentModulationProfile();
    if (!mod) {
        return true;
    }
    QStringList targetNames;
    std::array<std::optional<int>, 4> targets{};
    for (int i = 0; i < static_cast<int>(m_modSlots.size()); ++i) {
        const ModInputSlot& slot = m_modSlots[static_cast<std::size_t>(i)];
        if (slot.owned && slot.latchOriginalValue.has_value()
            && modInputItemForSlot(*mod, i) >= 0) {
            targets[static_cast<std::size_t>(i)] = slot.latchOriginalValue;
            targetNames << modInputSlotName(i);
        }
    }
    if (targetNames.isEmpty()) {
        return true;
    }
    if (!m_session || !m_connected || m_modRestoring
        || !m_session->isConnected() || !m_session->isLinkHealthy()) {
        warnUnrestoredModInputs(QStringLiteral("restore unconfirmed for"), targetNames);
        for (ModInputSlot& slot : m_modSlots) {
            slot.owned = false;
        }
        return false;
    }

    const QPointer<IcomCivBackend> alive(this);
    const auto generation = m_sessionGeneration;
    m_modRestoring = true;
    m_modIdleConfirmedAtMs.reset();
    m_modRestoreReadingSlot.reset();
    m_modRestoreCheckedSlot.reset();
    m_modRestoreExpected = targets;
    m_modRestoreFailedSlots.clear();

    retirePcmStreams();
    m_tuneTimer->stop();
    m_session->flushTxAudio();
    terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                       SchedulerWaiterOutcome::Cancelled);

    const std::uint8_t addr = m_session->civAddress();
    // A newly queued CW message may precede the next keyed report.
    if (m_model->hasTransmit) {
        if (capabilities().hasRadioSideCwKeyer) {
            queueEmergencyWriteNoReply(cmdAbortCwMessage(addr), "cw.message");
        }
        queueWrite(cmdSetPtt(addr, false), "ptt",
                   IcomCivScheduler::Priority::Emergency, true, false);
    }
    qint64 lastPttPollMs = nowMs();
    queueRead(buildFrameSub(addr, cmd::kControl, control::kPtt), "ptt",
              IcomCivScheduler::Priority::Operator);
    pumpCiv(lastPttPollMs);

    QEventLoop loop;
    QTimer timer;
    const qint64 deadline = nowMs() + kModRestoreTimeoutMs;
    QObject::connect(&timer, &QTimer::timeout, &loop,
        [alive, generation, addr, deadline, &lastPttPollMs, &loop] {
            if (!alive || alive->m_sessionGeneration != generation
                || !alive->m_session || !alive->m_session->isLinkHealthy()) {
                loop.quit();
                return;
            }
            const bool done = std::ranges::all_of(
                alive->m_modRestoreExpected,
                [](const std::optional<int>& v) { return !v.has_value(); });
            if (done || alive->nowMs() >= deadline) {
                loop.quit();
                return;
            }
            const qint64 now = alive->nowMs();
            if (!alive->transmitterConfirmedIdle(now)
                && alive->m_civScheduler.idle()
                && now - lastPttPollMs >= kModRestorePttRepollMs) {
                lastPttPollMs = now;
                alive->queueRead(buildFrameSub(addr, cmd::kControl, control::kPtt), "ptt",
                                 IcomCivScheduler::Priority::Operator);
            }
            alive->pumpCiv(now);
        });
    timer.start(10);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (!alive) {
        return false;
    }

    if (m_sessionGeneration == generation) {
        terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled,
                           SchedulerWaiterOutcome::Cancelled);
    }
    m_modRestoring = false;
    m_modRestoreReadingSlot.reset();
    m_modRestoreCheckedSlot.reset();

    QStringList unconfirmed;
    for (int i = 0; i < static_cast<int>(m_modSlots.size()); ++i) {
        if (!targets[static_cast<std::size_t>(i)].has_value()) {
            continue;
        }
        const bool pending = m_modRestoreExpected[static_cast<std::size_t>(i)].has_value();
        if (pending || m_modRestoreFailedSlots.contains(i)) {
            unconfirmed << modInputSlotName(i);
        }
        m_modSlots[static_cast<std::size_t>(i)].owned = false;
    }
    m_modRestoreExpected = {};
    m_modRestoreFailedSlots.clear();

    if (!unconfirmed.isEmpty() || m_sessionGeneration != generation) {
        warnUnrestoredModInputs(
            m_sessionGeneration != generation
                ? QStringLiteral("link dropped before restoring")
                : QStringLiteral("restore unconfirmed for"),
            unconfirmed.isEmpty() ? targetNames : unconfirmed);
        return false;
    }
    qCInfo(lcIcomLink).noquote()
        << "completed modulation input restore checks for:" << targetNames.join(QStringLiteral(", "));
    return true;
}

void IcomCivBackend::checkModInput()
{
    const auto mod = currentModulationProfile();
    if (!mod)
        return;

    const int activeDataSlot = hasDualReceivers() ? m_receivers[m_dualTxReceiver].data : 1;
    const bool dataOffPending = m_modSlots[0].pending.has_value();
    const bool dataPending = activeDataSlot >= 1
        && activeDataSlot < static_cast<int>(m_modSlots.size())
        && m_modSlots[static_cast<std::size_t>(activeDataSlot)].pending.has_value();

    const QString netName = modInputChoiceName(*mod, mod->networkOnlyValue);
    bool dataOffWrong = false;
    bool dataModWrong = false;
    QStringList wrong;
    if (!m_dataMode && !dataOffPending && m_pcAudioEnabled && *m_pcAudioEnabled
        && m_dataOffModInput >= 0 && m_dataOffModInput != mod->networkOnlyValue) {
        dataOffWrong = true;
        wrong << QStringLiteral("PC Audio is on but DATA OFF MOD is %1")
                     .arg(modInputChoiceName(*mod, m_dataOffModInput));
    }
    if (m_dataMode && !dataPending && m_dataModInput >= 0
        && m_dataModInput != mod->networkOnlyValue) {
        dataModWrong = true;
        const QString variant = hasDualReceivers()
            ? QStringLiteral("DATA%1 MOD").arg(m_receivers[m_dualTxReceiver].data)
            : QStringLiteral("DATA MOD");
        wrong << QStringLiteral("%1 is %2, so network digital audio is ignored")
                     .arg(variant, modInputChoiceName(*mod, m_dataModInput));
    }
    if (wrong.isEmpty()) {
        m_lastModInputWarning.clear();
        return;
    }

    QString warning;
    if (dataModWrong && !dataOffWrong) {
        if (hasDualReceivers()) {
            warning = QStringLiteral(
                "Icom modulation input: %1. Select a DATA variant configured for %2, "
                "or set DATA1-3 MOD on the radio's front panel "
                "(MENU > SET > Connectors > MOD Input; DATA OFF MOD is in the same menu). "
                "PC Audio selects DATA OFF input only.")
                .arg(wrong.join(QStringLiteral(", ")), netName);
        } else {
            warning = QStringLiteral(
                "Icom modulation input: %1. Set DATA MOD to %2 on the radio's front panel "
                "(MENU > SET > Connectors > MOD Input; DATA OFF MOD is in the same menu). "
                "PC Audio selects DATA OFF MOD only. Check Radio Health for the reported "
                "source and level.")
                .arg(wrong.join(QStringLiteral(", ")), netName);
        }
    } else {
        warning = QStringLiteral(
            "Icom modulation input: %1. Toggle PC Audio off and on to select %2, "
            "or set DATA OFF MOD on the radio's front panel "
            "(MENU > SET > Connectors > MOD Input; %3 is in the same menu). "
            "Check Radio Health for the reported source and level.")
            .arg(wrong.join(QStringLiteral(", ")), netName,
                 hasDualReceivers() ? QStringLiteral("DATA1-3 MOD") : QStringLiteral("DATA MOD"));
    }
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
        TransmitDelta t;
        t.micLevel = m_micGainPercent;
        emit transmitChanged(t);
    }
}

void IcomCivBackend::applyScopeStartup()
{
    if (!m_session || !m_model->hasScope || m_scopeStarted)
        return;
    m_scopeStarted = true;
    queueWrite(cmdScopeOnOff(m_session->civAddress(), true), "scope.on",
               IcomCivScheduler::Priority::Maintenance, false);
    queueWrite(cmdScopeDataOutput(m_session->civAddress(), true), "scope.output",
               IcomCivScheduler::Priority::Maintenance, false);

    if (hasDualReceivers()) {
        return; // The per-receiver burst already queued the mode reads.
    }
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

void IcomCivBackend::queueScopeStartupReads()
{
    queueRead(cmdReadScopeEdgeNumber(m_session->civAddress(), m_scopeSelector), "scope.edge.read",
              IcomCivScheduler::Priority::Maintenance);
    queueRead(cmdReadScopeMode(m_session->civAddress(), m_scopeSelector), "scope.mode.read",
              IcomCivScheduler::Priority::Maintenance);
}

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

bool IcomCivBackend::subScopeOutsideRange(const ScopeEdgeRange& range) const
{
    return m_scopeSelector == 1
        && (m_scopeUpperHz <= m_scopeLowerHz
            || m_scopeUpperHz < static_cast<std::int64_t>(range.lowerHz)
            || m_scopeLowerHz > static_cast<std::int64_t>(range.upperHz));
}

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

bool IcomCivBackend::wasCommandedTune(std::uint64_t hz) const
{
    if (m_scopeRecentTunes.empty()) {
        return false;
    }
    const qint64 now = nowMs();
    if (m_scopeRecentTunes.back().hz == hz
        && now - m_scopeRecentTunes.back().atMs < kScopeCommandedTuneEchoMs) {
        return true;
    }
    return std::ranges::any_of(m_scopeRecentTunes, [&](const CommandedTune& t) {
        return t.hz == hz && now - t.atMs < kScopeCommandedTuneMs;
    });
}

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
    m_scopeEdgeNumber = scopeEdgeSlot();
}

void IcomCivBackend::publishScopeModes()
{
    if (!scopeModesOffered()) {
        const bool hasScope = m_model && m_model->hasScope;
        emit panScopeModesChanged(panId(), hasScope ? QStringList{QStringLiteral("Center")}
                                                    : QStringList{});
        if (hasScope) {
            emit panScopeModeChanged(panId(), kScopeModeIndexCenter);
        }
        publishZoomPlacement( true);
        return;
    }
    emit panScopeModesChanged(panId(), {QStringLiteral("Center"), QStringLiteral("Scroll-F"),
                                        QStringLiteral("Fixed")});
    m_scopePublishedModeIndex = scopeModeIndexFor(m_scopeView);
    emit panScopeModeChanged(panId(), m_scopePublishedModeIndex);
    publishZoomPlacement( true);
}

void IcomCivBackend::noteSweepScopeMode(ScopeMode mode)
{
    const bool changed = !m_scopeReportedMode || *m_scopeReportedMode != mode;
    m_scopeReportedMode = mode;
    if (!scopeModeChangeInFlight()) {
        if (mode == ScopeMode::Centre) {
            m_scopeView = ScopeView::Center;
        } else if (mode == ScopeMode::Fixed) {
            m_scopeView = ScopeView::Fixed;
        } else if (mode == ScopeMode::ScrollF) {
            m_scopeView = ScopeView::ScrollF;
        } else {
            m_scopeView = ScopeView::Center;
        }
    }
    initialiseScopeMode(mode);
    if (changed) {
        m_scopeEdgesOnWire.clear();
    }
    if (changed && !scopeWindowIsEdgeDriven()) {
        resetScopeEdgeState();
    }
    publishReportedScopeMode();
    publishZoomPlacement();
}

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
    if (*m_scopeReportedMode == ScopeMode::Fixed) {
        return PanZoomPlacement::Unavailable;
    }
    return PanZoomPlacement::FitAroundCenter;
}

void IcomCivBackend::publishZoomPlacement(bool force)
{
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
        state.scopeModeInitialized = true; // an explicit choice wins even before the first reply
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
    const auto seedWindow = scopeShownWindow();
    m_scopeView = view;
    resetScopeEdgeState();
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
    bool seeded = false;
    if (usesSlot && seedWindow) {
        if (const auto range = scopeEdgeRangeAt(scopeVfoHz()); range && !subScopeOutsideRange(*range)) {
            const double width = static_cast<double>(seedWindow->upperHz - seedWindow->lowerHz);
            double centre = (static_cast<double>(seedWindow->lowerHz) + seedWindow->upperHz) / 2.0;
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
    publishCapabilities();
    if (m_session) {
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
    m_scopeEdgesOnWire.clear();
    m_scopePendingCentreHz.reset();
    if (m_scopeEdgeWriteTimer) {
        m_scopeEdgeWriteTimer->stop();
    }
    if (!m_connected || !m_scopeStarted) {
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
        return;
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
    const bool writeUnconfirmed = m_scopeEdgeWritten
        && (static_cast<std::int64_t>(m_scopeEdgeWritten->lowerHz) != m_scopeLowerHz
            || static_cast<std::int64_t>(m_scopeEdgeWritten->upperHz) != m_scopeUpperHz);
    if ((alreadyShown && !writeUnconfirmed) || alreadyWritten) {
        return;
    }
    writeScopeEdgeWindow(m_scopeEdgeTargetRange, t);
    if (m_scopeEdgeNumber != scopeEdgeSlot()) {
        selectScopeEdgeSlot(IcomCivScheduler::Priority::Operator);
    }
}

void IcomCivBackend::writeScopeEdgeWindow(int rangeNumber, const ScopeEdgeWindow& w)
{
    qCInfo(lcIcomPan) << "scope edge write: range" << rangeNumber << "slot" << scopeEdgeSlot()
                      << w.lowerHz << "-" << w.upperHz << "Hz";
    const qint64 now = nowMs();
    m_scopeEdgeHoldUntilMs = std::max(m_scopeEdgeHoldUntilMs, now + kScopeEdgeQueuedHoldMs);
    queueWrite(cmdScopeFixedEdge(m_session->civAddress(), rangeNumber, scopeEdgeSlot(),
                                 w.lowerHz, w.upperHz),
               "scope.edgewin", IcomCivScheduler::Priority::Operator, true);
    pumpCiv(now);
    m_scopeEdgeWritten = w;
    m_scopeEdgeWrittenRange = rangeNumber;
    m_scopeLastEdgeWriteMs = now;
}

// A dispatched 27 1E is answered within kScopeBlankSweepMs. Until a sweep shows
// it, or that time passes, the radio can still move to its window.
void IcomCivBackend::noteScopeEdgeDispatched(const IcomCivScheduler::Dispatch& dispatch,
                                             qint64 nowMs)
{
    const bool single = dispatch.key == "scope.edgewin";
    if (!single && (!hasDualReceivers() || m_dualRestoring)) {
        return;
    }
    if (dispatch.frame.size() < 6 || dispatch.frame[4] != cmd::kScope
        || dispatch.frame[5] != scope::kFixedEdge) {
        return;
    }
    const auto frame = parseFrame(dispatch.frame);
    if (!frame || frame->cmd != cmd::kScope || !frame->hasSub || frame->sub != scope::kFixedEdge
        || frame->data.size() != 12) {
        return;
    }
    const auto lower = decodeFreq(std::span<const std::uint8_t>(frame->data).subspan(2, 5));
    const auto upper = decodeFreq(std::span<const std::uint8_t>(frame->data).subspan(7, 5));
    if (!lower || !upper) {
        return;
    }
    const ScopeEdgeOnWire sent{ScopeEdgeWindow{*lower, *upper}, nowMs + kScopeBlankSweepMs};
    const auto expired = [nowMs](const ScopeEdgeOnWire& e) { return nowMs >= e.answeredByMs; };
    if (single) {
        std::erase_if(m_scopeEdgesOnWire, expired);
        m_scopeEdgesOnWire.push_back(sent);
        return;
    }
    const int range = decodeBcdByte(frame->data[0]);
    const int slot = decodeBcdByte(frame->data[1]);
    for (ReceiverState& state : m_receivers) {
        if (state.windowTarget && state.windowRange == range && state.borrowedSlot == slot) {
            std::erase_if(state.edgesOnWire, expired);
            state.edgesOnWire.push_back(sent);
        }
    }
}

// The radio applies edge writes in order, so a sweep showing the oldest one
// retires it, and nothing newer.
void IcomCivBackend::noteSweepOnWire(std::vector<ScopeEdgeOnWire>& onWire, std::int64_t startHz,
                                     std::int64_t endHz, std::int64_t toleranceHz, qint64 nowMs)
{
    std::erase_if(onWire, [nowMs](const ScopeEdgeOnWire& e) { return nowMs >= e.answeredByMs; });
    if (!onWire.empty()
        && std::llabs(startHz - static_cast<std::int64_t>(onWire.front().window.lowerHz)) <= toleranceHz
        && std::llabs(endHz - static_cast<std::int64_t>(onWire.front().window.upperHz)) <= toleranceHz) {
        onWire.erase(onWire.begin());
    }
}

bool IcomCivBackend::earlierWriteOnWire(const std::vector<ScopeEdgeOnWire>& onWire,
                                        const ScopeEdgeWindow& target)
{
    return std::ranges::any_of(onWire, [&target](const ScopeEdgeOnWire& e) {
        return e.window.lowerHz != target.lowerHz || e.window.upperHz != target.upperHz;
    });
}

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
    m_scopeEdgeNumber = 0;
    publishZoomPlacement();
    if (!m_session || !scopeModesOffered()) {
        return;
    }
    m_scopeInitPending = !hasSelectedBandDualwatch() && selector == 0;
    queueScopeStartupReads();
}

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
    if (parsed.cmd == cmd::kLevel) {
        // The RF power setting, read while keyed so a raise at the radio can
        // end an over above a client transverter's Max Power (#6472).
        return parsed.sub == level::kRfPower;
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

int IcomCivBackend::pttPollIntervalMs(qint64 now) const noexcept
{
    if (m_pendingPttIntent && now < m_pendingPttUntilMs) {
        return *m_pendingPttIntent ? kPttFastKeyOnPollMs : kPttFastKeyOffPollMs;
    }
    return kPttPollMs;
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
    if ((hasDualReceivers() || hasSelectedBandDualwatch() || isPttOrMenu(frame))
        && m_civReported != 0 && frame.from != m_civReported
        && frame.cmd != cmd::kReadId) {
        return;
    }
    if (hasSelectedBandDualwatch()
        && ((frame.to != kControllerAddress && frame.to != kBroadcastAddress) || !validSelectedBandReply(frame))) {
        return;
    }
    // Transceive traffic must not restart tuning activity during disconnect.
    if (m_modRestoring && (frame.cmd == cmd::kSetFreqTrx || frame.cmd == cmd::kSetModeTrx
                           || frame.cmd == cmd::kReadFreq || frame.cmd == cmd::kReadMode)) {
        return;
    }
    if (hasDualReceivers() && handleDualReceiverFrame(frame)) {
        return;
    }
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
        handleDualTransceiveFrame(frame);
        return;
    }
    const auto sweep = m_scope.feed(frame);
    warnScopeRejection(m_scope);
    if (sweep) {
        // Before identity the decoder can recognize a canonical sweep.
        // Keep the radio's current reference level when the geometry changes.
        const ScopeGeometry& geom = m_scope.geometry();
        if (!m_scope.geometryLocked()) {
            m_scopeCal.spanDb = ScopeCalibration::forGeometry(geom).spanDb;
        }
        if (profileFor(*m_model).scope.mainSubSelector && sweep->selector != m_scopeSelector) {
            if (m_scopeSelectorSeenAtMs
                && nowMs() - *m_scopeSelectorSeenAtMs < kScopeSelectorSwitchMs) {
                return;
            }
            onScopeSelectorChanged(sweep->selector);
        }
        m_scopeSelectorSeenAtMs = nowMs();
        if (!sweep->outOfRange && sweep->bandwidthHz() > 0) {
            noteSweepOnWire(m_scopeEdgesOnWire, sweep->startHz, sweep->endHz, kScopeEdgeMatchHz,
                            nowMs());
        }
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
        // The deferred center request still owns the displayed geometry.
        // The latest sweep remains available to size its window.
        const bool edgeDriven = scopeWindowIsEdgeDriven();
        if (edgeDriven && m_scopePendingCentreHz) {
            return;
        }
        std::vector<float> dbm = toDbm(*sweep, geom, m_scopeCal);

        if (m_scopeEdgeTarget && m_scopeEdgeHoldUntilMs > 0) {
            const ScopeEdgeWindow t = *m_scopeEdgeTarget;
            // A matching sweep can predate a different write, queued or on the
            // wire, that can still move the radio after it.
            const bool otherWrite = m_scopeEdgeWritten
                && (m_scopeEdgeWrittenRange != m_scopeEdgeTargetRange
                    || m_scopeEdgeWritten->lowerHz != t.lowerHz
                    || m_scopeEdgeWritten->upperHz != t.upperHz);
            const bool arrived = !otherWrite && !earlierWriteOnWire(m_scopeEdgesOnWire, t)
                && std::llabs(sweep->startHz - static_cast<std::int64_t>(t.lowerHz)) <= kScopeEdgeMatchHz
                && std::llabs(sweep->endHz - static_cast<std::int64_t>(t.upperHz)) <= kScopeEdgeMatchHz;
            const bool holding = edgeDriven && nowMs() < m_scopeEdgeHoldUntilMs;
            if (!arrived && holding) {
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

    {
        std::vector<std::uint8_t> flat;
        flat.reserve(frame.data.size() + 4);
        flat.push_back(frame.cmd);
        if (frame.hasSub)
            flat.push_back(frame.sub);
        flat.insert(flat.end(), frame.data.begin(), frame.data.end());
        const bool routine = frame.cmd == cmd::kMeter
            || (frame.cmd == cmd::kControl && frame.hasSub && frame.sub == control::kPtt);
        traceCiv(false, flat, routine);
    }

    if (frame.cmd == cmd::kReadId && frame.from == kControllerAddress)
        return;

    const bool tunerReadNg = frame.isNg() && m_civScheduler.awaitingRead("tuner");
    const bool dpdReadNg = frame.isNg() && m_civScheduler.awaitingRead("dpd");
    const IcomCivScheduler::Observation observation =
        m_civScheduler.observe(frame, frameAtMs);
    if (tunerReadNg && observation == IcomCivScheduler::Observation::Accepted) {
        if (m_tunerStartRefused && m_tunerStatusPending) {
            m_tunerStatusPending = false;
        } else if (!m_tunerStatusPending) {
            m_tunerPollsToSkip = kTunerRetrySlots - 1;
        }
    }
    // FA has no command header. Once the radio has answered 16 67, even a
    // refusal attributed to a read cannot disprove support or confirm OFF.
    if (dpdReadNg && observation == IcomCivScheduler::Observation::Accepted
        && m_dpdSupport == DpdSupportState::Unknown) {
        m_dpdSupport = DpdSupportState::Unavailable;
        qCInfo(lcIcomTx)
            << "CI-V 16 67 (DPD) refused by radio (FA); marking DPD unavailable for this session";
    }
    const bool dpdWriteNg = frame.isNg() && !dpdReadNg
        && observation == IcomCivScheduler::Observation::Accepted
        && m_civScheduler.stats().lastCompletedKey == "dpd";
    const bool refusedAtuStart = frame.isNg() && !tunerReadNg && m_tunerStatusPending
        && observation == IcomCivScheduler::Observation::Accepted
        && m_civScheduler.stats().lastCompletedKey == "tuner";
    if (recoveryFrequencyCandidate
        && observation != IcomCivScheduler::Observation::Stale) {
        qCInfo(lcIcomLink)
            << "CI-V command plane verified after targeted data restart";
        m_civRecoveryStartedAtMs = 0;
        m_lastCivRecoveryAttemptAtMs = 0;
        m_civRecoveryAttempts = 0;
        m_civStallReported = false;
    }
    const bool scopeSourceReply = hasSelectedBandDualwatch()
        && frame.cmd == cmd::kScope && frame.sub == scope::kMainSub;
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
        if (m_civScheduler.cancelQueued("scope.edge") > 0 && m_session) {
            m_scopeEdgeNumber = 0;
            queueRead(cmdReadScopeEdgeNumber(m_session->civAddress(), m_scopeSelector),
                      "scope.edge.read", IcomCivScheduler::Priority::Maintenance);
        }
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

    if (refusedTune) {
        const double actualMhz = static_cast<double>(m_frequencyHz) / 1.0e6;
        qCWarning(lcIcomLink)
            << "radio refused the frequency write (CI-V FA); restoring"
            << actualMhz << "MHz";
        scheduleFrequencyRestore();
        QString why = tr("The radio refused the tune. It is still on %1 MHz.")
                          .arg(actualMhz, 0, 'f', 6);
        if (m_model && m_model->receivers > 1 && !hasSelectedBandDualwatch()) {
            why += QLatin1Char(' ');
            why += tr("On this model a receiver cannot move to a band the "
                      "other receiver already holds.");
        }
        emit configurationWarning(why);
    }

    if (refusedAtuStart) {
        qCWarning(lcIcomTx) << "radio refused the antenna tuner start (CI-V FA)";
        TransmitDelta refused;
        // Refusing a repeated start does not end the cycle already running:
        // its status, and the ATU activity that depends on it, stay.
        if (!m_tunerCycleRunning) {
            m_tunerStartRefused = true;
            refused.atuStatusRaw = QStringLiteral("TUNE_FAIL");
        }
        refused.atuStartRefused = true;
        emit transmitChanged(refused);
    }

    if (frame.isNg() && observation == IcomCivScheduler::Observation::Accepted) {
        clearConfirmedEnableGuard(m_civScheduler.stats().lastCompletedKey);
        handleModInputAckOrRefusal(m_civScheduler.stats().lastCompletedKey, false);
    } else if (frame.isOk() && observation == IcomCivScheduler::Observation::Accepted) {
        handleModInputAckOrRefusal(m_civScheduler.stats().lastCompletedKey, true);
    }
    if (dpdWriteNg) {
        qCWarning(lcIcomTx) << "radio refused DPD write (CI-V FA)";
        TransmitDelta d;
        d.apdEnabled = m_dpdEnabled.value_or(false);
        emit transmitChanged(d);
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
        if (frame.data.size() >= 2 && frame.data[1] >= 1 && frame.data[1] <= 3)
            m_filter = frame.data[1];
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
            m_dataMode = false;
            updateSessionTxLowLatencyMode();
            confirmState(QStringLiteral("mode"), QStringLiteral("%1/%2/%3")
                .arg(static_cast<int>(m_mode)).arg(0).arg(m_filter));
            publishModeState();
            if (!passbandWidthIsCurrent()) {
                requestPassbandState();
            }
        }
        return;
    }

    case cmd::kDuplex: {
        const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
        if (!fm || !fm->hasDuplex) {
            return;
        }
        auto direction = decodeRepeaterOffsetDirection(frame.data);
        if (direction && *direction != RepeaterOffsetDirection::Simplex) {
            m_duplexReadReportsShift = true;
        }
        // With DUP off, an IC-9700 (Main CPU 1.50) answers this read with the
        // split state, 0F 00, not 0F 10 (#8151). A profile that records this
        // takes 0F 00 as simplex from the first reply. Any other radio takes it
        // only after reporting a shift here, since one that answers with the
        // split state alone says nothing about its duplex.
        if (!direction && (fm->duplexOffReadsSplitOff || m_duplexReadReportsShift)
            && frame.data.size() == 1 && frame.data.front() == 0x00) {
            direction = RepeaterOffsetDirection::Simplex;
        }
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

    case cmd::kLevel: {
        if (!frame.hasSub)
            return;
        const auto raw = decodeLevel(frame.data);
        if (!raw)
            return;
        const int pct = levelRawToPercent(*raw);
        switch (frame.sub) {
        case level::kPbtInner:
        case level::kPbtOuter: {
            (frame.sub == level::kPbtInner ? m_pbtInner : m_pbtOuter) = *raw;
            publishPassband(ModeFilterReport::Snapshot);
            return;
        }
        case level::kRfPower: {
            confirmState(QStringLiteral("civ.20.10"), pct);
            m_txPowerPercent = pct;
            TransmitDelta t;
            if (m_tuning) {
                // The level is the TUNE carrier's, not the RF power setting
                // the radio returns to after TUNE: reported apart, so a raise
                // at the radio during TUNE is seen and the pre-tune value
                // stays as it was.
                t.tuneCarrierPower = pct;
                emit transmitChanged(t);
                return;
            }
            t.rfPower = pct;
            emit transmitChanged(t);
            return;
        }
        case level::kMicGain: {
            m_micGainPercent = pct;
            m_micGainReported = true;
            const auto mod = currentModulationProfile();
            if (mod && mod->phoneLevelFollowsNetworkInput) {
                publishPhoneModulationLevel();
            } else {
                TransmitDelta t;
                t.micLevel = pct;
                emit transmitChanged(t);
            }
            return;
        }
        case level::kCompLevel: {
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
            if (*raw > 0) {
                m_squelchOnAtZero = false;
            }
            m_squelchOn = *raw > 0 || m_squelchOnAtZero;
            d.squelchOn = m_squelchOn;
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
            t.cwPitch = kIcomCwLimits.minimumPitchHz + step * std::lround(
                static_cast<double>(*raw) * kIcomCwPitchSpan / (255.0 * step));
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
        if (frame.hasSub && (frame.sub == repeaterAccess::kFunction
                             || frame.sub == func::kRepeaterTone)) {
            m_confirmedState.remove(QStringLiteral("fmTone"));
        }
        const auto confirmTone = [this, &frame](bool active) {
            const auto read = cmdReadFunction(frame.from, frame.sub);
            if (!m_civScheduler.hasQueuedOrInFlight(semanticKey(read))) {
                confirmState(QStringLiteral("fmTone"), active);
            }
        };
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
            confirmTone(*access != 0);
            publishExtendedRepeaterState();
            return;
        }
        case func::kTxBandwidth: {
            if (v > 2)
                return;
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
            m_nrEnableSent = v ? 1 : 0;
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
            if (frame.data.size() != 1 || v > 1) { return; }
            m_repeaterToneOn = v != 0;
            confirmTone(*m_repeaterToneOn);
            publishBasicFmToneMode();
            return;
        }
        case func::kToneSquelch: {
            if (extendedFmReadbackProfileFor(m_model) || !ctcssRxProfileFor(m_model)) {
                return;
            }
            if (frame.data.size() != 1 || v > 1) { return; }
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
        case func::kDpd: {
            if (frame.to != kControllerAddress && frame.to != kBroadcastAddress) {
                return;
            }
            if (!m_model || !m_model->hasTransmit
                || !profileFor(*m_model).supports(IcomFeature::DigitalPredistortion)) {
                return;
            }
            const std::optional<bool> enabled = decodeDpd(frame.data);
            if (!enabled) {
                return;
            }
            const bool newlyConfirmed = (m_dpdSupport != DpdSupportState::Confirmed);
            m_dpdSupport = DpdSupportState::Confirmed;
            m_dpdEnabled = *enabled;
            m_dpdConfirmedAtMs = frameAtMs;
            confirmState(QStringLiteral("dpd"), *enabled);
            if (newlyConfirmed) {
                publishCapabilities();
            }
            TransmitDelta t;
            t.apdEnabled = *enabled;
            emit transmitChanged(t);
            return;
        }
        case func::kMonitorFn: {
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
        if (frame.data.empty())
            return;
        const int db = decodeBcdByte(frame.data[0]);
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

    case cmd::kVfoMode: {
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
        if (!hasSelectedBandDualwatch() && !passbandWidthIsCurrent()) {
            requestPassbandState();
        }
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
            const MemoryProfile* supported = recallableMemoryProfile(m_model);
            if (!supported) {
                return;
            }
            const MemoryProfile& profile = *supported;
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
        if (frame.sub == settingSub::kKeyerMemory) {
            handleKeyerMemoryFrame(frame);
            return;
        }
        if (frame.sub == settingSub::kFilterWidth) {
            if (frame.data.empty())
                return;
            const auto hz = filterWidthHzFromCode(currentLadderMode().toStdString(),
                                                  static_cast<std::uint8_t>(
                                                      decodeBcdByte(frame.data[0])));
            if (!hz)
                return;
            m_ifWidthHz = *hz;
            m_ifWidthMode = m_mode;
            m_ifWidthData = m_dataMode;
            m_ifWidthSlot = m_filter;
            publishCapabilities();
            publishPassband(ModeFilterReport::WidthOnly);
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
                const qsizetype nul = raw.indexOf('\0');
                if (nul >= 0) {
                    raw.truncate(nul);
                }
                while (!raw.isEmpty()
                       && (static_cast<std::uint8_t>(raw.back()) == 0xff
                           || raw.back() == ' ')) {
                    raw.chop(1);
                }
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

        if (const auto profile = txBandwidthProfileFor(*m_model)) {
            const bool isTbwItem = item == profile->wideItem || item == profile->midItem
                                || item == profile->narrowItem || item == profile->dataItem;
            if (isTbwItem) {
                if (item != activeTxBandwidthItem())
                    return;
                const int lowIdx  = frame.data[2] & 0x0f;
                const int highIdx = (frame.data[2] >> 4) & 0x0f;
                if (lowIdx >= static_cast<int>(profile->lowEdgesHz.size())
                    || highIdx >= static_cast<int>(profile->highEdgesHz.size()))
                    return;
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
                handleModInputReply(variant, frame.data[2], observation);
                return;
            }
        }
        if (item == mod->dataOffInputItem || item == mod->dataInputItem) {
            if (frame.data.size() != 3 || !std::ranges::any_of(mod->choices,
                [&frame](const auto& choice) { return choice.value == frame.data[2]; })) { return; }
            handleModInputReply(item == mod->dataOffInputItem ? 0 : 1, frame.data[2], observation);
            return;
        }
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
            m_controlsValueKnown.insert(QStringLiteral("mic.gain"));
        } else {
            return;
        }
        publishPhoneModulationLevel();
        checkModInput();
        return;
    }

    case cmd::kMeter: {
        if (!frame.hasSub)
            return;
        const MeterSpec* spec = meterSpecForSub(frame.sub);
        if (!spec)
            return;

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
        if (spec->id == MeterId::SMeter && m_frequencyHz == 0) {
            return;
        }
        const MeterCalibrationProfile meterProfile = m_model
            ? profileFor(*m_model).meters : MeterCalibrationProfile{};
        const std::span<const CurvePoint> powerCurve = m_model
            ? powerCurveFor(*m_model) : std::span<const CurvePoint>{};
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
            const bool wellFormed = frame.data.size() == 1 && frame.data[0] <= 1;
            if (keyed || !wellFormed) {
                m_modIdleConfirmedAtMs.reset();
                m_modRestoreCheckedSlot.reset();
                refreshModInputWrites(frameAtMs);
            }
            if (m_modRestoring) {
                // Only a reply to our post-unkey poll can authorize restoration.
                // An unsolicited keyed report always revokes that permission.
                if (wellFormed && observation != IcomCivScheduler::Observation::Stale) {
                    m_keyed = keyed;
                    m_civScheduler.setTxActive(keyed);
                    if (!keyed && observation == IcomCivScheduler::Observation::Accepted) {
                        m_modIdleConfirmedAtMs = frameAtMs;
                        const auto slotIndex = std::exchange(m_modRestoreCheckedSlot, std::nullopt);
                        const auto mod = currentModulationProfile();
                        if (slotIndex && mod && m_modRestoreExpected[*slotIndex]) {
                            queueModInputWrite(m_modSlots[*slotIndex], ModInputWrite::Kind::Restore,
                                               modInputItemForSlot(*mod, *slotIndex),
                                               *m_modRestoreExpected[*slotIndex]);
                        }
                    }
                }
                return;
            }
            if (!wellFormed) {
                qCWarning(lcIcomScheduler)
                    << "PTT readback has an unexpected payload; publishing it as"
                    << (keyed ? "KEYED" : "unkeyed")
                    << "but refusing to record it as a confirmation. bytes ="
                    << frame.data.size() << "first =" << int(frame.data[0]);
            }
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
                // Even a late keyed reply may be the only indication that
                // the transmitter is still on after an unkey request.
                if (!confirmsIntent && !*m_pendingPttIntent) {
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
                // Publish even a displaced poll, but do not let it reopen
                // audio or retire the request before the current readback.
                if (!republishContradiction || observation != IcomCivScheduler::Observation::Stale) {
                    m_pendingPttIntent.reset();
                    m_pendingPttAnchorMs = 0;
                    m_pendingPttUntilMs = 0;
                }
            } else if (observation == IcomCivScheduler::Observation::Stale) {
                return;
            }
            const bool acceptedReadback =
                observation == IcomCivScheduler::Observation::Accepted;
            if (wellFormed) {
                confirmState(QStringLiteral("ptt"), keyed,
                             observation != IcomCivScheduler::Observation::Stale);
                if (!keyed && m_civReported != 0 && frame.from == m_civReported
                    && observation != IcomCivScheduler::Observation::Stale) {
                    m_modIdleConfirmedAtMs = frameAtMs;
                }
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
                if (!keyed && wellFormed) {
                    maybeRunAutoModInputSetup();
                }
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
                    for (const std::uint8_t rxSub : {meter::kSMeter, meter::kOverflow}) {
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
            if (!m_keyed && wellFormed) {
                maybeRunAutoModInputSetup();
            }
            if (restoreTunePower >= 0) {
                setTxPower(restoreTunePower);
            }
            if (m_session && extendedFmReadbackProfileFor(m_model)) {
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
        if (frame.hasSub && frame.sub == control::kTuner) {
            if (frame.data.size() != 1 || frame.data.front() > 0x02) {
                return;
            }
            m_tunerPollsToSkip = 0;
            m_tunerCycleRunning = frame.data.front() == 0x02;
            m_tunerStatusPending = m_tunerCycleRunning;
            // Only 01 is ambiguous after a refusal: switched in, not matched.
            m_tunerStartRefused = m_tunerStartRefused && frame.data.front() == 0x01;
            const int v = frame.data[0];
            TransmitDelta t;
            if (m_frequencyHz > 0)
                t.transmitFreq = static_cast<double>(m_frequencyHz) / 1e6;
            t.atuEnabled = (v != 0);
            if (!m_tunerStartRefused) {
                t.atuStatusRaw = v == 0x02 ? QStringLiteral("TUNE_IN_PROGRESS")
                               : v == 0x01 ? QStringLiteral("TUNE_SUCCESSFUL")
                                           : QStringLiteral("TUNE_BYPASS");
            }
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
            const int lo = decodeBcdByte(frame.data[0]);
            const int hi = decodeBcdByte(frame.data[1]);
            int hz = hi * 100 + lo;
            if (frame.data[2] != 0)
                hz = -hz;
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

void IcomCivBackend::onAudio(const std::vector<float>& mono)
{
    if (m_standbyPhase != StandbyPhase::Idle || m_modRestoring) { return; }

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
            return;
        }
    }

    const QByteArray stereo24k =
        m_rxResampler->processMonoToStereo(mono.data(), static_cast<int>(mono.size()));
    if (stereo24k.isEmpty())
        return;

    if (!shouldMuteTxSpeaker(nowMs())) {
        publishLegacyAudio(stereo24k);
    }
    if (hasSelectedBandDualwatch()) { return; }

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

    if (m_tuning || !txAudioGateOpen() || !m_model->hasTransmit) {
        return;
    }
    m_lastTxAudioSource = source;
    updateSessionTxLowLatencyMode();
    const int frames = static_cast<int>(int16Stereo.size() / (2 * sizeof(qint16)));
    if (frames <= 0)
        return;
    const auto* src = reinterpret_cast<const qint16*>(int16Stereo.constData());
    std::vector<float> mono(static_cast<std::size_t>(frames));
    for (int i = 0; i < frames; ++i) {
        mono[static_cast<std::size_t>(i)] =
            (src[i * 2] + src[i * 2 + 1]) * 0.5f / 32768.0f;
    }

    if (sampleRateHz != m_audioRateHz) {
        if (sampleRateHz <= 0)
            return;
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

bool IcomCivBackend::txAudioGateOpen() const
{
    // A pending unkey holds the gate shut until a current reply settles it.
    if (m_pendingPttIntent && (!*m_pendingPttIntent || nowMs() < m_pendingPttUntilMs)) {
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
        return "repeater.offset";
    default:
        break;
    }
    if (parsed->cmd == cmd::kSetting && parsed->hasSub
        && parsed->sub == settingSub::kKeyerMemory && !parsed->data.empty()) {
        return "cw.keyerMemory." + std::to_string(parsed->data[0]);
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
    if (parsed->cmd == cmd::kFunction && parsed->hasSub && parsed->sub == func::kDpd) {
        return "dpd";
    }
    std::string key = "civ." + std::to_string(parsed->cmd);
    if (parsed->hasSub) {
        key += "." + std::to_string(parsed->sub);
    }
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
        if (parsed->hasSub && parsed->sub == settingSub::kKeyerMemory && !parsed->data.empty()) {
            return cmdReadKeyerMemory(addr, static_cast<int>(parsed->data[0]));
        }
        if (parsed->hasSub && parsed->sub == settingSub::kNtpAccess) {
            return cmdReadNtpAccessResult(addr);
        }
        if (parsed->hasSub && parsed->sub == settingSub::kMenu && parsed->data.size() >= 3) {
            const int item = decodeBcdByte(parsed->data[0]) * 100
                + decodeBcdByte(parsed->data[1]);
            return cmdReadSetting(addr, item);
        }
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
    // A late transceive frame or timer must not restart polling in the restore loop.
    if (!parsed || (m_modRestoring && !isPttOrMenu(*parsed))
        || (hasSelectedBandDualwatch() && !selectedBandCommandAllowed(*parsed, false))) {
        return;
    }
    IcomCivScheduler::Request request;
    request.frame = wire;
    request.key = key.empty() || (wire != frame && key == semanticKey(frame))
        ? semanticKey(wire) : key;
    request.priority = priority;
    request.expectsReply = true;
    request.replyCmd = parsed->cmd;
    request.replyHasSub = parsed->hasSub;
    request.replySub = parsed->sub;
    if (parsed->cmd == cmd::kRxAntenna && !parsed->hasSub) {
        request.replyHasSub = true;
        request.replySub = 0;
    }
    if (parsed->cmd == 0x29 || parsed->cmd == cmd::kScope
        || (parsed->cmd == cmd::kSetting && parsed->sub == settingSub::kMenu)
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
    if (parsed && parsed->cmd == cmd::kFunction && parsed->hasSub
        && (parsed->sub == repeaterAccess::kFunction || parsed->sub == func::kRepeaterTone)) {
        m_confirmedState.remove(QStringLiteral("fmTone"));
    }
    request.isWrite = true;
    const QString stateKey = QString::fromStdString(request.key);
    if (stateKey == QLatin1String("mode") || stateKey == QLatin1String("frequency")
        || (parsed && parsed->cmd == 0x07)) {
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
    // Enqueue can stamp a later millisecond than the caller sampled.
    nowMs = std::max(nowMs, this->nowMs());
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
        refreshModInputWrites(nowMs);
        if (m_modRestoring) {
            queueNextModRestoreRead(nowMs);
        }
        auto dispatch = m_civScheduler.takeNext(nowMs);
        if (!dispatch && m_memoryRefreshActive) {
            // takeNext may just have retired a timed-out slot. A newly
            // eligible retry needs the same permits and bookkeeping.
            processMemoryRefreshRetries();
            dispatch = m_civScheduler.takeNext(nowMs);
        }
        if (!dispatch) {
            break;
        }
        const auto consumed = qScopeGuard([command = dispatch->txCommand] {
            if (command) {
                command->completion.finish();
            }
        });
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
        if (dispatch->supersedes && !replayAllowed) {
            replayAllowed = dispatchModInputWrite(dispatch->key, nowMs);
        }
        m_session->sendCiv(dispatch->frame, dispatch->txCommand, std::move(replayAllowed));
        if (hasDualReceivers() && dispatch->frame.size() == 7
            && dispatch->frame[4] == 0x25 && dispatch->frame[5] <= 1) {
            m_receivers[dispatch->frame[5]].freqReadDispatchedGen = m_dualTransceiveFreqGen;
        }
        noteScopeEdgeDispatched(*dispatch, nowMs);
        if (dispatch->key == "scope.edgewin") {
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
        const bool pending = it != m_confirmedState.cend() && it->pending;
        const QString status = !known ? QStringLiteral("never-confirmed")
            : !current ? QStringLiteral("previous-context")
            : age > kStateFreshMs ? QStringLiteral("stale") : QStringLiteral("confirmed");
        if (tracked.gatesReadiness) {
            ready = ready && !pending && status == QLatin1String("confirmed");
        }
        fields.insert(QString::fromLatin1(tracked.label), QVariantMap{
            {QStringLiteral("status"), status}, {QStringLiteral("ageMs"), age},
            {QStringLiteral("value"),
             withValues && known ? it->value : QVariant()},
            {QStringLiteral("valuesRedacted"), !withValues},
            {QStringLiteral("pending"), pending},
            {QStringLiteral("accepted"),
             it != m_confirmedState.cend() && it->accepted},
            {QStringLiteral("gatesReadiness"), tracked.gatesReadiness},
            {QStringLiteral("semanticKey"), QString::fromLatin1(tracked.key)}});
    }
    return {{QStringLiteral("backendInstanceId"), m_diagnosticInstanceId},
        {QStringLiteral("transportConnected"), m_connected},
        {QStringLiteral("identified"), m_civReported != 0 && !m_civAmbiguous},
        {QStringLiteral("trackedStateReady"), ready},
        {QStringLiteral("freshnessBudgetMs"), kStateFreshMs},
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
    const QVariantList trace = schedulerTransactionTrace(traceLimit);
    out.insert(QStringLiteral("transactions"), trace);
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
    commandPlane.insert(QStringLiteral("scheduler"),
                        schedulerDiagnostics(0, false));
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
    m_dualCwRoute.reset();
    QVariantMap diagnostics = schedulerDiagnostics();
    refreshModInputWrites(nowMs(), true);
    const IcomCivScheduler::ResetResult terminal =
        m_civScheduler.reset(requestOutcome);
    for (ModInputSlot& slot : m_modSlots) {
        slot.pending.reset();
    }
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
    if (m_dualRestoring || m_modRestoring) { return; }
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
        if (receiver == m_dualTxReceiver) {
            m_dualCwRoute.reset();
        }
        m_dualTransceiveReceiver.reset();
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
    ++m_tuneEpoch;
    if (!bandsFor(*m_model).empty() && !supportsFrequency(*m_model, roundedHz)) {
        emit configurationWarning(
            tr("%1 cannot tune %2 MHz; the request is outside its supported bands")
                .arg(QString::fromUtf8(m_model->name.data(),
                                       static_cast<int>(m_model->name.size())))
                .arg(hz / 1.0e6, 0, 'f', 6));
        if (m_frequencyHz == 0) {
            return;
        }
        scheduleFrequencyRestore();
        return;
    }
    noteCommandedTune(roundedHz);
    const std::uint8_t address = m_session ? m_session->civAddress() : 0xA4;
    sendUserCommand(hasSelectedBandDualwatch()
        ? buildFrameSub(address, 0x25, vfoMode::kSelected, encodeFreq(roundedHz))
        : cmdSetFrequency(address, roundedHz));
}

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
            QTimer::singleShot(0, this, [this] {
                if (m_mainModeConfirmed) { publishModeState(ModeFilterReport::Snapshot); }
            });
        }
        return;
    }
    bool data = false;
    auto civ = modeFromNeutral(mode.toStdString(), data);
    if (!civ) {
        const QString actual = QString::fromStdString(modeToNeutral(m_mode, m_dataMode));
        if (!actual.isEmpty()) {
            const auto [lo, hi] =
                passbandForModeAndFilter(currentLadderMode().toStdString(), m_filter);
            QMetaObject::invokeMethod(this, [this, actual, lo, hi] {
                SliceDelta d;
                d.mode = actual;
                d.modeFilterReport = ModeFilterReport::Snapshot;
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
    m_pendingModeData = data;
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    if (profileFor(*m_model).supports(IcomFeature::VfoMode)) {
        sendUserCommand(cmdSetVfoMode(addr, *civ, data, m_filter));
    } else {
        sendUserCommand(cmdSetMode(addr, *civ, m_filter));
    }
}

void IcomCivBackend::requestSliceFilter(int receiver, const SliceFilterRequest& request)
{
    // The width and Twin PBT commands edit the radio's saved FIL slot, and the
    // radio keeps its own width and PBT for each mode. Only an operator edit may
    // write them, on single and dual receivers alike. The confirmed mode change
    // reads the new mode's width and PBT back, so the display still follows.
    if (request.origin != SliceFilterRequest::Origin::Operator) {
        return;
    }
    setSliceFilter(receiver, request.lowHz, request.highHz);
}

void IcomCivBackend::setSliceFilter(int receiver, int lowHz, int highHz)
{
    if (hasSelectedBandDualwatch()) {
        if (receiver == 0 && m_mainModeConfirmed) { publishModeState(ModeFilterReport::Snapshot); }
        return;
    }
    const bool dual = hasDualReceivers();
    if (dual && (receiver < 0 || receiver > 1 || !m_receivers[receiver].modeKnown
                 || m_receivers[receiver].pendingMode)) {
        return;
    }
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    // A width sent right after a mode is for that mode, confirmed or not.
    const CivMode targetMode = m_pendingMode.value_or(m_mode);
    const bool targetData = m_pendingMode ? m_pendingModeData : m_dataMode;
    const std::string ladder = dual ? filterMode(m_receivers[receiver].mode, m_receivers[receiver].data != 0)
                                    : filterMode(targetMode, targetData);
    const int width = static_cast<int>(std::min<qint64>(std::abs(qint64(highHz) - lowHz),
                                                        std::numeric_limits<int>::max()));

    const FilterWidthLimits limits = filterWidthLimitsFor(ladder);

    if (limits.maxHz <= 0) {
        return;
    }

    const int requestedWidth = std::clamp(width, limits.minHz, limits.maxHz);
    const auto code = filterWidthCodeFor(ladder, requestedWidth);
    if (!code)
        return;
    const auto appliedWidth = filterWidthHzFromCode(ladder, *code);
    if (!appliedWidth)
        return;

    const int requestedCentre = std::midpoint(lowHz, highHz);
    // The RTTY centre follows the width. Quantizing the width must preserve
    // the requested offset from that centre, including a neutral Twin PBT.
    const int shift = requestedCentre - passbandCentreHz(ladder, width);
    const int pbtCode = pbtCodeForShiftHz(shift, *appliedWidth);

    const auto send = [&](const std::vector<std::uint8_t>& command) {
        sendUserCommand(dual ? receiverCommand(command, receiver) : command);
    };
    send(cmdSetFilterWidth(addr, *code));
    send(cmdSetLevel(addr, level::kPbtInner, pbtCode));
    send(cmdSetLevel(addr, level::kPbtOuter, pbtCode));
    if (dual) { return; }

    m_ifWidthHz = *appliedWidth;
    m_ifWidthMode = targetMode;
    m_ifWidthData = targetData;
    m_ifWidthSlot = m_filter;
    m_pbtInner = pbtCode;
    m_pbtOuter = pbtCode;
    publishCapabilities();
    const auto edges = passbandFromWidthAndPbt(passbandCentreHz(ladder, m_ifWidthHz),
                                                m_ifWidthHz,
                                                m_pbtInner, m_pbtOuter);
    SliceDelta d;
    d.modeFilterReport = ModeFilterReport::Snapshot;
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
    const auto profile = txBandwidthProfileFor(*m_model);
    if (!profile || !m_session)
        return;
    const int item = activeTxBandwidthItem();
    if (item < 0) {
        qCWarning(lcIcomTx) << "declining TX filter write before 16 58 reports the active slot";
        return;
    }

    const int lowIdx  = edgeIndexFor(profile->lowEdgesHz, lowHz);
    const int highIdx = edgeIndexFor(profile->highEdgesHz, highHz);

    const auto packed = static_cast<std::uint8_t>((highIdx << 4) | lowIdx);
    sendUserCommand(cmdWriteSetting(m_session->civAddress(), item, packed));
}

void IcomCivBackend::setSliceAgc(int receiver, const QString& mode, int)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    if (!capabilities().agcModes.contains(mode.toLower())) {
        SliceDelta delta;
        delta.agcMode = hasDualReceivers() ? m_receivers[receiver].agcMode : m_agcMode;
        emit sliceChanged(hasDualReceivers() ? receiver : sliceId(), delta);
        return;
    }
    const QString m = mode.toUpper();
    int value = 2;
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
            const bool trackingVfo = !m_scopeRecentTunes.empty()
                && nowMs() - m_scopeRecentTunes.back().atMs < kScopeEdgePanTrackMs
                && (m_frequencyHz == m_scopeRecentTunes.back().hz
                    || m_frequencyEchoAtMs <= m_scopeRecentTunes.back().atMs);
            requestScopeEdgeWindow(hz, curWidth, "drag",
                                   trackingVfo ? scopeEdgeRangeAt(scopeVfoHz()) : std::nullopt);
            return;
        }
        const bool scheduled = m_scopePendingCentreHz.has_value();
        m_scopePendingCentreHz = hz;
        if (!scheduled) {
            QTimer::singleShot(0, this, &IcomCivBackend::applyPendingScopeCentre);
        }
        return;
    }

    if (scopeModesOffered() && m_scopeReportedMode
        && *m_scopeReportedMode == ScopeMode::Fixed) {
        putBackScopeView();
        return;
    }

    const double centreMhz = static_cast<double>(m_scopeCentreHz) / 1e6;
    const double widthMhz  = static_cast<double>(m_scopeSpanHz * 2) / 1e6;

    if (intent != PanCenterIntent::Drag) {
        qCDebug(lcIcomPan) << "pan-centre from a range change REFUSED;"
                           << "asked" << hz << "Hz, radio is at" << m_scopeCentreHz << "Hz";
        QMetaObject::invokeMethod(this, [this, centreMhz, widthMhz] {
            emit panCenterBandwidthChanged(panId(), centreMhz, widthMhz);
        }, Qt::QueuedConnection);
        return;
    }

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
    if (scopeModesOffered() && m_scopeReportedMode
        && *m_scopeReportedMode == ScopeMode::Fixed) {
        putBackScopeView();
        return;
    }
    const int requested = spanForBandwidthHz(static_cast<int>(std::llround(hz)));
    int target = requested;

    if (m_scopeSpanHz > 0 && target == m_scopeSpanHz) {
        const int wanted = static_cast<int>(std::llround(hz / 2.0));
        if (wanted < m_scopeSpanHz)
            target = adjacentScopeSpanHz(target, -1);
        else if (wanted > m_scopeSpanHz)
            target = adjacentScopeSpanHz(target, +1);
        else
            return;
    }

    qCDebug(lcIcomPan) << "pan-bandwidth request" << hz << "Hz ->"
                       << "span" << target << "Hz (nearest was" << requested
                       << ", radio is at" << m_scopeSpanHz << ")";
    sendUserCommand(cmdScopeSpan(m_session ? m_session->civAddress() : 0xA4, target));
}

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
            m_dualCwRoute.reset();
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
        // CI-V 21 has no receiver selector. Only MAIN owns this shared register.
        if (sliceId != 0) {
            if (m_receivers[1].visible) {
                // Correct the optimistic SUB display synchronously. No change
                // to the shared register, even when SUB is the focused slice.
                SliceDelta reset;
                if (request.field == Field::Rit) { reset.ritOn = false; reset.ritFreq = 0; }
                else { reset.xitOn = false; reset.xitFreq = 0; }
                emit sliceChanged(sliceId, reset);
            }
            return ReceiveDispatch::Unsupported;
        }
        const IncrementalTuning tuning = std::get<IncrementalTuning>(request.value);
        if (request.field == Field::Rit) { setSliceRitEnabled(sliceId, tuning.enabled); }
        else { setSliceXitEnabled(sliceId, tuning.enabled); }
        setSliceRitOffset(sliceId, tuning.hz);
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
        return ReceiveDispatch::LocalOnly;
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
    case Field::CwPitch:
        if (!caps.receiveCwPitchControl) { return ReceiveDispatch::Unsupported; }
        setCwPitch(std::get<int>(request.value));
        break;
    case Field::CwSpeed:
        if (!caps.cwKeyerControl) { return ReceiveDispatch::Unsupported; }
        setCwSpeed(std::get<int>(request.value));
        break;
    case Field::CwBreakIn:
        if (!caps.cwKeyerControl) { return ReceiveDispatch::Unsupported; }
        setCwBreakIn(std::get<bool>(request.value));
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
    case Field::ApdEnabled: {
        if (!caps.predistortionControl) { return ReceiveDispatch::Unsupported; }
        const bool on = std::get<bool>(request.value);
        m_dpdRequested = on;
        sendUserCommand(cmdSetDpd(m_session->civAddress(), on));
        break;
    }
    case Field::TuneMode: case Field::MicInput: case Field::MicAccessory:
    case Field::Dax: case Field::MicBoost: case Field::MicBias:
    case Field::AmCarrier: case Field::ExpanderEnabled: case Field::ExpanderLevel:
    case Field::CwDelay: case Field::CwSidetone: case Field::CwIambic:
    case Field::CwIambicMode: case Field::CwSwap: case Field::CwlEnabled:
    case Field::CwMonitorGain: case Field::CwMonitorPan: case Field::TxProfile:
    case Field::MicProfile: case Field::ApdSampler:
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

    sendUserCommand(cmdSetFunction(addr, func::kCompressor, on ? 1 : 0));
    if (txBandwidthProfileFor(*m_model)) {
        const auto read = cmdReadFunction(addr, func::kTxBandwidth);
        queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Operator, nowMs());
        pumpCiv(nowMs());
    }
    if (!on)
        return;

    const int raw = speechProcessorRawLevel(maximum, m_compLevel);
    sendUserCommand(cmdSetLevel(addr, level::kCompLevel, raw));
}

void IcomCivBackend::setMicGain(int gainPercent)
{
    if (const auto mod = currentModulationProfile();
        mod && mod->phoneLevelFollowsNetworkInput) {
        const int activeInput = m_dataMode ? m_dataModInput : m_dataOffModInput;
        if (activeInput == mod->networkOnlyValue) {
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
    sendUserCommand(cmdSetFunction(m_session ? m_session->civAddress() : 0xA4,
                                   func::kMonitorFn, on ? 1 : 0));
}

void IcomCivBackend::setTxMonitor(bool on, int levelPercent)
{
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const int clamped = std::clamp(levelPercent, 0, 100);
    if (m_monitorSent != (on ? 1 : 0)) {
        m_monitorSent = on ? 1 : 0;
        sendUserCommand(cmdSetFunction(addr, func::kMonitorFn, on ? 1 : 0));
    }
    sendUserCommand(cmdSetLevel(addr, level::kMonitor, percentToLevelRaw(clamped)));
}

void IcomCivBackend::setSliceNoiseReduction(int receiver, bool on, int level)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    int& lastEnable = hasDualReceivers()
        ? m_receivers[receiver].nrEnableConfirmed : m_nrEnableSent;
    const auto wrap = [this, receiver](const std::vector<std::uint8_t>& frame) {
        return hasDualReceivers()
            ? receiverCommand(frame, static_cast<std::uint8_t>(receiver)) : frame;
    };
    if (lastEnable != (on ? 1 : 0)) {
        lastEnable = on ? 1 : 0;
        sendUserCommand(wrap(cmdSetFunction(addr, func::kNoiseReduce, on ? 1 : 0)));
    }
    if (on) {
        sendUserCommand(wrap(cmdSetLevel(addr, level::kNrLevel, nrPercentToRaw(level))));
    }
}

void IcomCivBackend::setSliceNoiseBlanker(int receiver, AetherSDR::NoiseBlankerKind kind,
                                          int level, AetherSDR::NoiseBlankerFill fill)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }

    Q_UNUSED(fill);
    const bool on = kind != AetherSDR::NoiseBlankerKind::Off;
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    int& lastEnable = hasDualReceivers()
        ? m_receivers[receiver].nbEnableConfirmed : m_nbEnableSent;
    const auto wrap = [this, receiver](const std::vector<std::uint8_t>& frame) {
        return hasDualReceivers()
            ? receiverCommand(frame, static_cast<std::uint8_t>(receiver)) : frame;
    };
    if (lastEnable != (on ? 1 : 0)) {
        lastEnable = on ? 1 : 0;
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
    int& lastEnable = hasDualReceivers()
        ? m_receivers[receiver].mnEnableConfirmed : m_mnEnableSent;
    const auto wrap = [this, receiver](const std::vector<std::uint8_t>& frame) {
        return hasDualReceivers()
            ? receiverCommand(frame, static_cast<std::uint8_t>(receiver)) : frame;
    };
    if (lastEnable != (on ? 1 : 0)) {
        lastEnable = on ? 1 : 0;
        sendUserCommand(wrap(cmdSetFunction(addr, func::kManualNotch, on ? 1 : 0)));
    }
    sendUserCommand(wrap(cmdSetLevel(addr, level::kNotchPos, percentToLevelRaw(position))));
}

void IcomCivBackend::setSliceAudioGain(int receiver, int gainPercent)
{
    if (hasDualReceivers() && (receiver < 0 || receiver > 1)) { return; }
    const int clamped = std::clamp(gainPercent, 0, 100);
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    const auto cmd = cmdSetLevel(addr, level::kAf, percentToLevelRaw(clamped));
    sendUserCommand(hasDualReceivers()
        ? receiverCommand(cmd, static_cast<std::uint8_t>(receiver)) : cmd);
}

void IcomCivBackend::setVox(bool on, int level, int delayMs)
{
    if (!m_model->hasTransmit) { return; }
    const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
    if (m_voxEnableSent != (on ? 1 : 0)) {
        m_voxEnableSent = on ? 1 : 0;
        sendUserCommand(cmdSetFunction(addr, func::kVox, on ? 1 : 0));
    }
    sendUserCommand(cmdSetLevel(addr, level::kVoxGain, percentToLevelRaw(level)));
    const int delayItem = profileFor(*m_model).setMenu.voxDelayItem;
    if (delayItem >= 0 && delayMs >= 0) {
        const int clamped = std::clamp(delayMs, 0, 100);
        const int step = std::clamp((clamped * 20 + 50) / 100, 0, 20);
        sendUserCommand(cmdWriteSetting(addr, delayItem, encodeBcdByte(step)));
    }
}

void IcomCivBackend::setAtu(bool start, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (!sendTunerCommandIfSupported(start, operation, completion)) {
        qCWarning(lcIcomTx)
            << "refusing antenna-tuner command: check session, profile and dispatch authority";
    }
}

bool IcomCivBackend::sendTunerCommandIfSupported(bool start, const TxCoordinator::Operation& operation,
                                               const TxCoordinator::Completion& completion)
{
    if (!TxCoordinator::Command{operation, start}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return false;
    }
    if (!m_session || !m_connected || !tunerSupported()) {
        return false;
    }
    m_tunerPollsToSkip = 0;
    m_tunerStatusPending = start;
    m_tunerStartRefused = false;
    if (start) {
        // The tuner keys the radio before the next PTT report says so.
        m_modIdleConfirmedAtMs.reset();
        refreshModInputWrites(nowMs());
    }
    sendUserCommand(cmdSetTuner(m_session->civAddress(),
                                start ? 0x02 : 0x00), TxCoordinator::Command{operation, start, completion,
                                    TxCoordinator::Command::ReplayGroup::Atu});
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

    if (!m_session || !m_connected)
        return;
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
    const MemoryProfile* memory = recallableMemoryProfile(m_model);
    if (!memory || !m_session || details.dataMode < 0
        || details.dataMode > (memory->dialect == MemoryDialect::Ic7851 ? 3 : 1)) {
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
        const int receiver = details.sliceId;
        if (receiver < 0 || receiver > 1 || details.filterPreset < 1 || details.filterPreset > 3
            || !m_connected || m_dualRestoring) {
            return false;
        }
        auto& state = m_receivers[receiver];
        // The common mode command may still be in flight, or the slice may
        // have elided it altogether. Prefer the saved mode over a stale echo.
        auto mode = state.pendingMode;
        if (!details.mode.isEmpty()) {
            bool data = false;
            mode = modeFromNeutral(details.mode.toStdString(), data);
            // Legacy memories encode native RTTY and RTTY-R as DIGL/DIGU
            // with DATA off. Keep those distinct from LSB-D and USB-D.
            if (data && details.dataMode == 0) {
                if (mode == CivMode::Lsb) { mode = CivMode::Rtty; }
                else if (mode == CivMode::Usb) { mode = CivMode::RttyR; }
                else { return false; }
            }
            if (!mode) { return false; }
        } else if (!mode && state.modeKnown) {
            mode = state.mode;
        }
        if (!mode) { return false; }
        const auto data = static_cast<std::uint8_t>(details.dataMode);
        writeDualMode(receiver, *mode, data, details.filterPreset, /*completeRecall=*/true);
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
    case 0x02:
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
    case 0x09:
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
    sendUserCommand(cmdSetTransmitFrequencyCheck(
        m_session ? m_session->civAddress() : 0xA4, on));
}

void IcomCivBackend::setSliceRitEnabled(int sliceId, bool on)
{
    if (sliceId != 0) { return; }

    sendUserCommand(cmdRitEnable(m_session ? m_session->civAddress() : 0xA4, on));
}

void IcomCivBackend::setSliceXitEnabled(int sliceId, bool on)
{
    if (sliceId != 0) { return; }

    sendUserCommand(cmdXitEnable(m_session ? m_session->civAddress() : 0xA4, on));
}

void IcomCivBackend::setSliceRitOffset(int sliceId, int hz)
{
    if (sliceId != 0) { return; }

    sendUserCommand(cmdTuneOffsetHz(m_session ? m_session->civAddress() : 0xA4, hz));
}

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
    if (m_standbyPhase != StandbyPhase::Idle || m_modRestoring) { return; }
    if (!TxCoordinator::Command{operation, key}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (key && !m_model->hasTransmit) {
        return;
    }

    if (key && hasDualReceivers() && !dualTxReceiverReady()) {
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
    if (key && (!command || !command->permitsDispatch(TxCoordinator::monotonicMs()))) {
        return;
    }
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
    m_modIdleConfirmedAtMs.reset();
    refreshModInputWrites(now);
    refreshAntennaReplayPermits(now);
    updateReadPipelineWidth();
    sendUserCommand(cmdSetPtt(m_session ? m_session->civAddress() : 0xA4, key),
                    command);
    if (!key) {
        const std::uint8_t addr = m_session ? m_session->civAddress() : 0xA4;
        for (const std::uint8_t txSub : kTxOnlyMeterSubs) {
            m_civScheduler.cancelQueued(semanticKey(cmdReadMeter(addr, txSub)));
        }
        discardTxTripletBatch();
        clearForwardPower();
    }
    if (!key && m_session) {
        m_session->flushTxAudio();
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
    if (m_standbyPhase != StandbyPhase::Idle || m_modRestoring) { return; }
    if (!TxCoordinator::Command{operation, on}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    const TxCoordinator::Context context = transmitContext();
    if (on && !context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (on) {
        const QString mode = QString::fromStdString(modeToNeutral(m_mode, m_dataMode));
        const bool cwMode = mode.startsWith(QLatin1String("CW"));
        if ((!capabilities().hasCwTune && cwMode)
            || !m_session || !m_connected || !m_model->hasTransmit
            || refuseKeyingInReceiveOnlyMode()
            || (hasDualReceivers() && !dualTxReceiverReady())) {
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
        m_tuning = true;
        m_civScheduler.setTxActive(true);
        m_tuneContext = context;
        m_tunePhase = 0.0;
        refreshAntennaReplayPermits(nowMs());
        updateSessionTxLowLatencyMode();
        if (m_session) {
            m_session->flushTxAudio();
        }
        queueTuneAudioFrame();
        setKeying(true, operation, completion);
        m_tuneTimer->start();
        return;
    }

    setKeying(false, operation, completion);
}

void IcomCivBackend::setTxPower(int percent)
{
    if (!m_model->hasTransmit) { return; }
    if (m_tuning) {
        m_preTuneTxPowerPercent = std::clamp(percent, 0, 100);
        return;
    }
    writeTxPowerLevel(percent);
}

void IcomCivBackend::setTunePower(int percent)
{
    if (!m_tuning) {
        return;
    }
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
    if (!m_model->hasTransmit || !profileFor(*m_model).cwTextKeyer) {
        return QStringLiteral("CW text is unavailable for this radio profile");
    }
    if (!operation.permitsDispatch(TxCoordinator::monotonicMs())) {
        return QStringLiteral("transmit operation is no longer admitted");
    }
    if (!m_session || !m_connected) {
        return QStringLiteral("radio is not connected");
    }
    if (m_modRestoring) {
        return QStringLiteral("radio is disconnecting");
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

    TxCoordinator::Operation admitted = operation;
    if (hasDualReceivers()) {
        const ReceiverState& tx = m_receivers[m_dualTxReceiver];
        if (!dualTxReceiverReady() || tx.pendingMode || tx.commandedFrequencyHz
            || m_dualRestoring || m_standbyPhase != StandbyPhase::Idle) {
            return QStringLiteral("wait for the radio to confirm the TX receiver, frequency and mode");
        }
        if (tx.mode != CivMode::Cw && tx.mode != CivMode::CwR) {
            return QStringLiteral("select CW or CW-R on the TX receiver");
        }
        if (!m_dualCwRoute) {
            m_dualCwRoute = std::make_shared<CwRoute>();
        }
        const std::weak_ptr<CwRoute> route = m_dualCwRoute;
        admitted = operation.withKeyingPermit([route] { return !route.expired(); });
    }

    const std::uint8_t addr = m_session->civAddress();
    // Buffered CW can key the radio before its next PTT report.
    m_modIdleConfirmedAtMs.reset();
    refreshModInputWrites(nowMs());
    queueWrite(cmdSendCwMessage(
                   addr,
                   std::string_view(ascii.constData(),
                                    static_cast<std::size_t>(ascii.size()))),
               "cw.message", IcomCivScheduler::Priority::Operator,
               false, false, TxCoordinator::Command{admitted, true, completion,
                   TxCoordinator::Command::ReplayGroup::CwText});
    pumpCiv(nowMs());
    return {};
}

ReceiveDispatch IcomCivBackend::requestCwTextControl(const CwTextRequest& request,
    const TxCoordinator::Command& command, const RadioControlFence& current,
    const CwTextCompletion& completion)
{
    Q_UNUSED(completion);
    if (QThread::currentThread() != thread() || !request.valid() || command.keying
        || (current && !current())) {
        return ReceiveDispatch::Unsupported;
    }
    if (!m_session || !m_connected || !m_model || !m_model->hasTransmit
        || m_standbyPhase != StandbyPhase::Idle) {
        return ReceiveDispatch::Unsupported;
    }
    const auto& cwProfile = profileFor(*m_model).cwTextKeyer;
    if (!cwProfile || cwProfile->memoryKeyerSlots <= 0) {
        return ReceiveDispatch::Unsupported;
    }
    const std::uint8_t addr = m_session->civAddress();
    if (request.field == CwTextRequest::Field::RefreshMacros) {
        for (int slot = kKeyerMemoryMinSlot; slot <= cwProfile->memoryKeyerSlots; ++slot) {
            queueRead(cmdReadKeyerMemory(addr, slot),
                      "cw.keyerMemory." + std::to_string(slot),
                      IcomCivScheduler::Priority::Operator,
                      0,
                      {static_cast<std::uint8_t>(slot)},
                      true);
        }
        pumpCiv(nowMs());
        return ReceiveDispatch::Dispatched;
    }
    if (request.field == CwTextRequest::Field::SaveMacro) {
        const int slot = request.value + 1;
        if (m_dualRestoring || slot < kKeyerMemoryMinSlot || slot > cwProfile->memoryKeyerSlots) {
            return ReceiveDispatch::Unsupported;
        }
        if (cwProfile->maxMessageChars > 0 && request.text.size() > cwProfile->maxMessageChars) {
            return ReceiveDispatch::Unsupported;
        }
        for (const QChar ch : request.text) {
            if (ch.unicode() > 0x7e) {
                return ReceiveDispatch::Unsupported;
            }
        }
        const QByteArray latin1 = request.text.toLatin1();
        const auto wire = cmdWriteKeyerMemory(
            addr, slot, std::string_view(latin1.constData(), static_cast<std::size_t>(latin1.size())));
        if (!wire) {
            return ReceiveDispatch::Unsupported;
        }
        sendUserCommand(*wire);
        return ReceiveDispatch::Dispatched;
    }
    return ReceiveDispatch::Unsupported;
}

void IcomCivBackend::handleKeyerMemoryFrame(const CivFrame& frame)
{
    if (!m_model) {
        return;
    }
    const auto& cwProfile = profileFor(*m_model).cwTextKeyer;
    if (!cwProfile || cwProfile->memoryKeyerSlots <= 0) {
        return;
    }
    const std::optional<KeyerMemoryContent> decoded = decodeKeyerMemory(frame.data);
    if (!decoded || decoded->slot > cwProfile->memoryKeyerSlots) {
        return;
    }
    // Storage can exceed a single CW message. The client must see the entire
    // memory to distinguish a long, read-only slot from an editable one.
    const QString text = QString::fromLatin1(decoded->text.data(),
                                             static_cast<qsizetype>(decoded->text.size()));
    CwxStatusDelta delta;
    delta.macros.insert(QStringLiteral("macro%1").arg(decoded->slot),
                        {decoded->slot - 1, text});
    emit cwxStatusObserved(delta);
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
    const int clamped = std::clamp(hz, kIcomCwLimits.minimumPitchHz, kIcomCwLimits.maximumPitchHz);
    const int offset = clamped - kIcomCwLimits.minimumPitchHz;
    const int snapped = step * std::lround(static_cast<double>(offset) / step);
    const double scaled = static_cast<double>(snapped) * 255.0 / kIcomCwPitchSpan;
    const int raw = step > 1 ? static_cast<int>(std::ceil(scaled)) : std::lround(scaled);
    sendUserCommand(cmdSetLevel(m_session ? m_session->civAddress() : 0xA4,
                                level::kCwPitch, raw));
}

void IcomCivBackend::setCwBreakIn(bool on)
{
    if (!m_model->hasTransmit) { return; }
    sendUserCommand(cmdSetFunction(m_session ? m_session->civAddress() : 0xA4,
                                   func::kBreakIn, on ? m_cwBreakInMode : 0));
}

static void forEachSpecForFrame(const IcomModel& model,
                                const IcomModelProfile& profile,
                                std::uint8_t cmd, std::uint8_t sub, bool hasSub,
                                const std::function<void(const icom::ControlSpec&)>& fn)
{
    std::uint8_t setCmd = cmd;
    switch (cmd) {
    case cmd::kReadFreq:    case cmd::kSetFreqTrx: setCmd = cmd::kSetFreq; break;
    case cmd::kReadRepeaterOffset: setCmd = cmd::kSetRepeaterOffset; break;
    case cmd::kReadMode:    case cmd::kSetModeTrx: setCmd = cmd::kSetMode; break;
    default: break;
    }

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
        const icom::NeutralRange neutral = icom::publishedNeutralRange(*m_model, c);
        const bool compressor = c.id == "comp.level";
        const std::int64_t neutralHigh = compressor ? profile.speechProcessorLevelMaximum : neutral.high;
        const QString unit = compressor && neutralHigh == 100 ? QStringLiteral("%") : sv(c.neutralUnit);
        m.insert(QStringLiteral("neutralRange"),
                 unit.isEmpty()
                     ? QString()
                     : QStringLiteral("%1..%2 %3")
                           .arg(static_cast<qlonglong>(neutral.low))
                           .arg(static_cast<qlonglong>(neutralHigh))
                           .arg(unit));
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

        m.insert(QStringLiteral("sentThisSession"), m_controlsSent.contains(id));
        m.insert(QStringLiteral("seenThisSession"), m_controlsSeen.contains(id));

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
    {
        QVariantMap dpd;
        dpd.insert(QStringLiteral("modelSupported"),
                   m_model->hasTransmit
                       && profile.supports(IcomFeature::DigitalPredistortion));
        dpd.insert(QStringLiteral("support"),
                   m_dpdSupport == DpdSupportState::Confirmed
                       ? QStringLiteral("confirmed")
                   : m_dpdSupport == DpdSupportState::Unavailable
                       ? QStringLiteral("unavailable")
                       : QStringLiteral("unknown"));
        dpd.insert(QStringLiteral("requested"),
                   m_dpdRequested ? QVariant(*m_dpdRequested) : QVariant());
        dpd.insert(QStringLiteral("confirmedEnabled"),
                   m_dpdEnabled ? QVariant(*m_dpdEnabled) : QVariant());
        dpd.insert(QStringLiteral("readbackAgeMs"),
                   m_dpdConfirmedAtMs >= 0
                       ? QVariant(nowMs() - m_dpdConfirmedAtMs)
                       : QVariant(-1));
        dpd.insert(QStringLiteral("adjustmentStatus"), QStringLiteral("unknown"));
        out.insert(QStringLiteral("dpd"), dpd);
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
    if (const auto mod = currentModulationProfile()) {
        QVariantMap routing;
        routing.insert(QStringLiteral("autoSelectEnabled"), m_autoModInputEnabled);
        routing.insert(QStringLiteral("networkSource"),
                       modInputChoiceName(*mod, mod->networkOnlyValue));
        routing.insert(QStringLiteral("pttIdleConfirmed"), transmitterConfirmedIdle(nowMs()));
        QVariantMap slotsMap;
        const int slotCount = hasDualReceivers() ? 4 : 2;
        for (int i = 0; i < slotCount; ++i) {
            if (modInputItemForSlot(*mod, i) < 0) {
                continue;
            }
            const ModInputSlot& slot = m_modSlots[static_cast<std::size_t>(i)];
            QVariantMap entry;
            entry.insert(QStringLiteral("current"),
                         slot.currentValue >= 0
                             ? modInputChoiceName(*mod, slot.currentValue)
                             : QString());
            entry.insert(QStringLiteral("latched"),
                         slot.latchOriginalValue
                             ? modInputChoiceName(*mod, *slot.latchOriginalValue)
                             : QString());
            entry.insert(QStringLiteral("owned"), slot.owned);
            entry.insert(QStringLiteral("autoAttempted"), slot.autoAttempted);
            slotsMap.insert(modInputSlotName(i), entry);
        }
        routing.insert(QStringLiteral("slots"), slotsMap);
        out.insert(QStringLiteral("modulationRouting"), routing);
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
        } else if (m.id == MeterId::Comp && hasThirtyDbCompression(profile.meters.calibration)) {
            high = 30.0;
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
        if (c.wiring != icom::Wiring::Both && c.wiring != icom::Wiring::SendOnly)
            continue;
        if (c.seamVerb.empty())
            continue;

        ++checked;
        m_controlsSent.remove(id);
        m_controlsScheduled.remove(id);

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

bool IcomCivBackend::canScrubFrequency() const
{
    if (!m_session || !m_connected || !m_frequencyHz || !m_civReported || m_civAmbiguous) {
        return false;
    }
    const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
    if (!fm || !fm->hasTxCtcss) {
        return true;
    }

    const qint64 now = nowMs();
    const auto current = [this, now](const QString& key) -> const QVariant* {
        const auto it = m_confirmedState.constFind(key);
        if (it == m_confirmedState.cend() || !it->accepted || it->pending
            || it->session != m_sessionGeneration || it->context != m_stateContext
            || now - it->atMs > kStateFreshMs) {
            return nullptr;
        }
        return &it->value;
    };
    const QVariant* mode = current(QStringLiteral("mode"));
    if (!mode || !mode->toString().startsWith(QStringLiteral("%1/").arg(static_cast<int>(m_mode)))
        || !current(QStringLiteral("frequency"))) {
        return false;
    }
    if (m_mode != CivMode::Fm) {
        return m_mode == CivMode::Dv || !currentNeutralMode().isEmpty();
    }
    const QVariant* tone = current(QStringLiteral("fmTone"));
    return tone && !tone->toBool() && !m_repeaterTsqlOn.value_or(false);
}

bool IcomCivBackend::scrubDrive(const icom::ControlSpec& c)
{
    const int slice = sliceId();
    const QString pan = panId();
    const QString id = QString::fromUtf8(c.id.data(), static_cast<int>(c.id.size()));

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
            m_controlsScheduled.insert(id);
            return true;
        }
        setMicGain(m_micGainPercent);
        return true;
    }
    if (id == QLatin1String("mod.input.dataoff")) {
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
        m_voxEnableSent = -1;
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
        if (m_nrEnableSent < 0)
            return false;
        if (id.endsWith(QLatin1String(".level")) && m_nrEnableSent != 1)
            return false;
        const bool on = m_nrEnableSent == 1;
        m_nrEnableSent = -1;
        setSliceNoiseReduction(slice, on, m_nrLevelPercent);
        return true;
    }
    if (id == QLatin1String("nb") || id == QLatin1String("nb.level")) {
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
        if (m_anfEnableSent < 0)
            return false;
        const bool on = m_anfEnableSent == 1;
        m_anfEnableSent = -1;
        setSliceAutoNotch(slice, on);
        return true;
    }
    if (id == QLatin1String("notch") || id == QLatin1String("notch.pos")) {
        if (m_mnEnableSent < 0)
            return false;
        const bool on = m_mnEnableSent == 1;
        m_mnEnableSent = -1;
        setSliceManualNotch(slice, on, m_notchPosPercent);
        return true;
    }
    if (id == QLatin1String("comp") || id == QLatin1String("comp.level")) {
        if (id.endsWith(QLatin1String(".level")) && !m_compEnable)
            return false;
        setSpeechProcessor(m_compEnable, m_compLevel);
        return true;
    }

    if (id == QLatin1String("freq")) {
        if (!canScrubFrequency()) {
            return false;
        }
        setSliceFrequency(slice, static_cast<double>(m_frequencyHz));
        return true;
    }
    if (id == QLatin1String("data.mode")
        && !profileFor(*m_model).supports(IcomFeature::VfoMode))
        return false;
    if (id == QLatin1String("mode") || id == QLatin1String("filter")
        || id == QLatin1String("data.mode")) {
        const QString m = currentNeutralMode();
        if (m.isEmpty())
            return false;
        bool data = false;
        const auto civ = modeFromNeutral(m.toStdString(), data);
        if (!civ || *civ != m_mode || data != m_dataMode)
            return false;
        setSliceMode(slice, m);
        return true;
    }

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

    if (lcIcomCiv().isDebugEnabled()) {
        const std::size_t cmdIdx = outbound ? 4 : 0;
        const std::size_t endIdx = (outbound && !frame.empty() && frame.back() == kCivEom)
            ? frame.size() - 1
            : frame.size();
        QString tag;
        if (endIdx > cmdIdx) {
            const std::uint8_t c = frame[cmdIdx];
            tag = QStringLiteral(" cmd=%1").arg(c, 2, 16, QLatin1Char('0'));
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
        if (!includeRoutine && e.routine) {
            continue;
        }
        QVariantMap m;
        m.insert(QStringLiteral("ageMs"), static_cast<qint64>(now - e.atMs));
        m.insert(QStringLiteral("dir"), e.outbound ? QStringLiteral("tx")
                                                   : QStringLiteral("rx"));
        m.insert(QStringLiteral("hex"), e.hex);
        out.append(m);
    }
    return out;
}

namespace {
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
}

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
    if (result == 0x00 && m_ntpAccess.timedOut()) {
        return;
    }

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
        publishScopeDbmRange();
        emit extensionResult(requestId, true);
        return;
    }
    if (verb == QLatin1String("audio.pc.state")) {
        m_pcAudioEnabled = arg.toBool();
        refreshModInputWrites(nowMs());
        maybeRunAutoModInputSetup();
        checkModInput();
        if (requestId != 0) {
            emit extensionResult(requestId, true);
        }
        return;
    }
    if (verb == QLatin1String("audio.auto_mod_input")) {
        m_autoModInputEnabled = arg.toBool();
        refreshModInputWrites(nowMs());
        if (m_autoModInputEnabled) {
            maybeRunAutoModInputSetup();
        }
        if (requestId != 0) {
            emit extensionResult(requestId, true);
        }
        return;
    }
    if (verb == QLatin1String("audio.pc")) {
        const auto mod = currentModulationProfile();
        if (!mod) {
            const QString reason = QStringLiteral(
                "PC Audio cannot select DATA OFF MOD for this Icom model: "
                "its model-specific SET-menu map is not verified.");
            emit configurationWarning(reason);
            if (requestId != 0) {
                emit extensionError(requestId, reason);
            }
            return;
        }
        if (!m_connected || !m_session || m_modRestoring || m_dualRestoring
            || m_standbyPhase != StandbyPhase::Idle) {
            if (requestId != 0) {
                emit extensionError(requestId, tr("The radio is disconnecting."));
            }
            return;
        }
        const bool on = arg.toBool();
        ModInputSlot& slot = m_modSlots[0];
        slot.autoAttempted = true;
        m_pcAudioEnabled = on;
        const int fallback = slot.currentValue >= 0 && slot.currentValue != mod->networkOnlyValue
            ? slot.currentValue : mod->micValue;
        const int value = on ? mod->networkOnlyValue : slot.latchOriginalValue.value_or(fallback);
        queueModInputWrite(slot, ModInputWrite::Kind::Manual, mod->dataOffInputItem, value);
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
        m_dualWatchOwned = false;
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

void IcomCivBackend::setMeterVisible(MeterId id, bool visible)
{
    m_meters.setVisible(id, visible);
    if (!m_txTripletPending.empty() && txTripletComplete()) {
        flushTxTripletBatch();
    }
}

void IcomCivBackend::publishModeList()
{
    SliceDelta d;
    QStringList modes;
    for (const std::string_view m : modeListFor(*m_model))
        modes << QString::fromUtf8(m.data(), static_cast<int>(m.size()));
    d.modeList = modes;
    emit sliceChanged(sliceId(), d);
}

void IcomCivBackend::publishMeterDefs()
{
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
        if (s.id == MeterId::Power) {
            const std::span<const CurvePoint> curve = powerCurveFor(*m_model);
            if (curve.empty()) {
                d.unit = QStringLiteral("Percent");
                d.high = 100.0;
            } else {
                d.high = curve.back().value;
            }
        } else if (s.id == MeterId::Comp && hasThirtyDbCompression(calibration)) {
            d.high = 30.0;
        } else if (s.id == MeterId::Vd) {
            d.high = profileFor(*m_model).meters.voltageFullScaleVolts;
        } else if (s.id == MeterId::Id) {
            d.high = profile.meters.currentFullScaleAmps;
        }
        emit meterDefined(d);
    }
}

void IcomCivBackend::onMeterTick()
{
    if (m_dualRestoring || m_modRestoring) { return; }
    if (!m_session || !m_connected)
        return;
    const std::int64_t now = nowMs();
    if (m_civReported == 0 || m_civAmbiguous) {
        pumpCiv(now);
        return;
    }

    const int pttCadenceMs = pttPollIntervalMs(now);
    if (m_session && now - m_lastPttPollMs >= pttCadenceMs) {
        m_lastPttPollMs = now;
        const auto frame = buildFrameSub(m_session->civAddress(), cmd::kControl,
                                         control::kPtt);
        queueRead(frame, "ptt", IcomCivScheduler::Priority::Ptt);
        if (!m_keyed && !m_tuning && supportsTransmitFrequencyCheck(m_model)
            && (m_mode == CivMode::Fm || m_xfcReleaseRequired || m_transmitFrequencyCheck)) {
            const auto xfc = cmdReadTransmitFrequencyCheck(m_session->civAddress());
            queueRead(xfc, "xfc", IcomCivScheduler::Priority::Control);
        }
    }

    if (hasSelectedBandDualwatch()) {
        pumpCiv(now);
        return;
    }
    const IcomModelProfile& meterProfile = profileFor(*m_model);
    const bool unkeyPending = m_pendingPttIntent && !*m_pendingPttIntent
        && now < m_pendingPttUntilMs;
    if (!unkeyPending) {
        const std::uint8_t addr = m_session->civAddress();
        for (const MeterSpec& spec : allMeterSpecs()) {
            if (!m_meters.isInFlight(spec.id)) {
                continue;
            }
            const bool tracked = m_civScheduler.hasQueuedOrInFlight(
                semanticKey(cmdReadMeter(addr, spec.sub)));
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
            const auto frame = cmdReadMeter(m_session->civAddress(), spec->sub);
            queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::ActiveMeter);
        }
    }
    pumpCiv(now);
}

void IcomCivBackend::onLinkTick()
{
    if (m_dualRestoring || m_modRestoring) { return; }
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
        for (const std::string& key : m_civScheduler.takeTimedOutKeys()) {
            clearConfirmedEnableGuard(key);
            if (key == "dpd" && m_dpdSupport == DpdSupportState::Confirmed) {
                TransmitDelta d;
                d.apdEnabled = m_dpdEnabled.value_or(false);
                emit transmitChanged(d);
            }
        }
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

    if (!m_connected)
        return;
    const qint64 now = nowMs();
    const IcomModelProfile& activeProfile = profileFor(*m_model);
    const std::optional<CivRecoveryProfile>& recovery = activeProfile.civRecovery;

    if (m_civRecoveryStartedAtMs > 0) {
        if (!activeProfile.supports(IcomFeature::CivDataRestart) || !recovery) {
            m_civRecoveryStartedAtMs = 0;
            m_lastCivRecoveryAttemptAtMs = 0;
            m_civRecoveryAttempts = 0;
            return;
        }
        if (now - m_lastCivRecoveryAttemptAtMs < recovery->retryIntervalMs) {
            return;
        }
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
        return;
    }

    if (m_tunerStatusPending) {
        queueTunerReadIfSupported(m_session->civAddress(), IcomCivScheduler::Priority::Control);
    }
    const bool pauseRxControlPolls = m_keyed || m_tuning || m_pendingPttIntent.has_value()
        || m_civScheduler.isInteractiveQuiet(now) || m_memoryRefreshActive;
    if (!pauseRxControlPolls) {
        if (hasDualReceivers()) {
            pollDualReceivers();
        } else if (hasSelectedBandDualwatch()) {
            pollSelectedBandRadio();
        } else {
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

            for (std::uint8_t fn : {func::kAutoNotch, func::kManualNotch,
                                    func::kNoiseReduce, func::kNoiseBlanker}) {
                queueControl(cmdReadFunction(addr, fn));
            }
            if (capabilities().hasRadioDialLock) {
                queueControl(cmdReadFunction(addr, func::kDialLock));
            }
            const bool fmMode = m_mode == CivMode::Fm;
            const FmRepeaterProfile* fm = basicFmProfileFor(m_model);
            if (!fmMode && !m_xfcReleaseRequired && !m_transmitFrequencyCheck
                && supportsTransmitFrequencyCheck(m_model)) {
                queueControl(cmdReadTransmitFrequencyCheck(addr));
            }
            if (fmMode && extendedFmReadbackProfileFor(m_model)) {
                queueControl(cmdReadRepeaterAccess(addr));
            } else if (fmMode && ctcssRxProfileFor(m_model)) {
                queueControl(cmdReadFunction(addr, func::kRepeaterTone));
                queueControl(cmdReadToneSquelch(addr));
            } else if (fmMode && fm && fm->hasTxCtcss) {
                queueControl(cmdReadFunction(addr, func::kRepeaterTone));
            }
            if (fm && fm->hasDuplex && (fmMode ? phase % 2 == 0 : phase % 12 == 9)) {
                queueControl(cmdReadRepeaterOffsetDirection(addr));
                queueControl(cmdReadRepeaterOffset(addr));
            }

            const bool transceiveActive = m_lastTransceiveAtMs >= 0
                && now - m_lastTransceiveAtMs < kTransceiveActiveWindowMs;
            const int freqModePeriod = transceiveActive ? kTransceiveBackoffSeconds : 2;
            if (phase % freqModePeriod == 0) {
                queueControl(cmdReadFrequency(addr));
                queueControl(profileFor(*m_model).supports(IcomFeature::VfoMode)
                                 ? cmdReadVfoMode(addr) : cmdReadMode(addr));
            }
            if (phase % 2 == 0) {
                if (fmMode && fm && fm->hasTxCtcss) {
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
                if (profile.rxAntenna && profile.rxAntenna->readbackAvailable) {
                    queueControl(cmdReadRxAntenna(addr));
                }
            } else if (phase % 3 == 1) {
                for (std::uint8_t which : {level::kRf, level::kMicGain, level::kMonitor,
                                           level::kVoxGain, level::kNotchPos,
                                           level::kNrLevel, level::kNbLevel}) {
                    queueControl(cmdReadLevel(addr, which));
                }
                // Read during TUNE too: the reply is the carrier's level.
                queueControl(cmdReadLevel(addr, level::kRfPower));
            } else {
                for (std::uint8_t fn : {func::kPreamp, func::kAgc}) {
                    queueControl(cmdReadFunction(addr, fn));
                }
                queueControl(cmdReadAttenuator(addr));
                if (m_tunerPollsToSkip > 0) {
                    --m_tunerPollsToSkip;
                } else {
                    queueTunerReadIfSupported(addr, IcomCivScheduler::Priority::Control);
                }
                for (std::uint8_t sub : {tuneOffset::kFrequency, tuneOffset::kRitOnOff,
                                         tuneOffset::kXitOnOff}) {
                    queueControl(cmdReadTuneOffset(addr, sub));
                }
                if (fmMode && extendedFmReadbackProfileFor(m_model)) {
                    queueControl(cmdReadRepeaterToneRegister(
                        addr, repeaterTone::kDtcs));
                }
            }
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
    } else if ((m_keyed || m_tuning) && !m_civScheduler.isInteractiveQuiet(now)
               && ++m_txPowerPollPhase % 3 == 0) {
        // The control polls pause while keyed, but RF power is still read
        // every third tick, as often as outside TX: during TUNE the reply is
        // the carrier's level, during an over the setting. A client
        // transverter's Max Power ends an over the radio raises above it
        // (#6472).
        const std::uint8_t addr = m_session->civAddress();
        const auto frame = cmdReadLevel(addr, level::kRfPower);
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Control);
    }
    pumpCiv(now);
    if (m_lastInboundCivAtMs <= 0) {
        m_lastInboundCivAtMs = now;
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

    h.values.insert(QStringLiteral("audiorate"),
                    QStringLiteral("%1 kHz LPCM (~%2 kbps each way)")
                        .arg(m_audioRateHz / 1000)
                        .arg(m_audioRateHz * 16 / 1000));
    h.labels.insert(QStringLiteral("audiorate"), QStringLiteral("Audio rate"));
    h.order << QStringLiteral("audiorate");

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
        h.values.insert(QStringLiteral("verified"), QStringLiteral("capabilities unverified"));
        h.labels.insert(QStringLiteral("verified"), QStringLiteral("Model data"));
        h.order << QStringLiteral("verified");
    }

    h.sections.insert(QStringLiteral("ovf"), QStringLiteral("Front end"));
    h.values.insert(QStringLiteral("ovf"), m_overflow ? QStringLiteral("OVERLOAD")
                                                      : QStringLiteral("ok"));
    h.labels.insert(QStringLiteral("ovf"), QStringLiteral("ADC overflow"));
    h.order << QStringLiteral("ovf");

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
    return h;
}

IRadioBackend::LinkStats IcomCivBackend::linkStats() const { return m_link; }

}
