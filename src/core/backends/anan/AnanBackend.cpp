#include "core/backends/anan/AnanBackend.h"
#include "core/AppActivity.h"
#include "core/backends/anan/AnanDroopCalibrator.h"
#include "core/backends/anan/AnanDroopDefaults.h"
#include "core/backends/anan/AnanReceiverRoutes.h"
#include "core/backends/WdspNoiseBlanker.h"
#include "core/AppSettings.h"
#include "core/RadioSettingsScope.h"

#include <QDebug>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <span>

Q_LOGGING_CATEGORY(lcAnanDefaults, "aether.anan.droopdefaults", QtWarningMsg)
Q_LOGGING_CATEGORY(lcAnan, "aether.anan.backend", QtWarningMsg)

namespace AetherSDR::anan {

namespace {

constexpr float kUncalibratedDbfsToDbmOffset = 0.0f;

constexpr int kMsPerAverageStep = 10;

constexpr double kSMeterDbmOffset = 0.0;

QByteArray floatBytes(const std::vector<float>& v)
{
    return {reinterpret_cast<const char*>(v.data()),
           static_cast<qsizetype>(v.size() * sizeof(float))};
}

QString agcModeName(int wdspMode)
{
    switch (wdspMode) {
    case 0: return QStringLiteral("off");
    case 2: return QStringLiteral("slow");
    case 4: return QStringLiteral("fast");
    default: return QStringLiteral("med");
    }
}

int agcModeFromName(const QString& name)
{
    const QString m = name.trimmed().toLower();
    if (m == QLatin1String("off"))  return 0;
    if (m == QLatin1String("slow")) return 2;
    if (m == QLatin1String("fast")) return 4;
    return 3;
}

}

WdspChannel::Mode AnanBackend::modeFromString(const QString& mode) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("LSB"))  return WdspChannel::Mode::Lsb;
    if (u == QLatin1String("USB"))  return WdspChannel::Mode::Usb;
    if (u == QLatin1String("DSB"))  return WdspChannel::Mode::Dsb;
    if (u == QLatin1String("CWU") || u == QLatin1String("CW")) return WdspChannel::Mode::Cwu;
    if (u == QLatin1String("CWL")) return WdspChannel::Mode::Cwl;
    if (u == QLatin1String("FM") || u == QLatin1String("NFM")) return WdspChannel::Mode::Fm;
    if (u == QLatin1String("AM"))   return WdspChannel::Mode::Am;
    if (u == QLatin1String("DIGU")) return WdspChannel::Mode::Digu;
    if (u == QLatin1String("DIGL")) return WdspChannel::Mode::Digl;
    if (u == QLatin1String("RTTY")) return WdspChannel::Mode::Digu;
    if (u == QLatin1String("SAM"))  return WdspChannel::Mode::Sam;
    if (u == QLatin1String("DRM"))  return WdspChannel::Mode::Drm;
    if (u == QLatin1String("WBFM") || u == QLatin1String("WFM")) return WdspChannel::Mode::Wbfm;
    return WdspChannel::Mode::Usb;
}

bool AnanBackend::isKnownModeString(const QString& mode) noexcept
{
    static const QStringList kKnown = {
        QStringLiteral("LSB"),  QStringLiteral("USB"),  QStringLiteral("DSB"),
        QStringLiteral("CWU"),  QStringLiteral("CW"),   QStringLiteral("CWL"),
        QStringLiteral("FM"),   QStringLiteral("NFM"),  QStringLiteral("AM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL"), QStringLiteral("RTTY"),
        QStringLiteral("SAM"),  QStringLiteral("DRM"),  QStringLiteral("WBFM"),
        QStringLiteral("WFM"),
    };
    return kKnown.contains(mode.toUpper());
}

const QStringList& AnanBackend::publishedModeStrings() noexcept
{
    static const QStringList kPublished = {
        QStringLiteral("LSB"), QStringLiteral("USB"), QStringLiteral("DSB"),
        QStringLiteral("CWL"), QStringLiteral("CW"),  QStringLiteral("FM"),
        QStringLiteral("AM"),  QStringLiteral("SAM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL"),
    };
    return kPublished;
}

bool AnanBackend::isOfferedModeString(const QString& mode) noexcept
{
    return isKnownModeString(mode) && publishedModeStrings().contains(canonicalOfferedMode(mode));
}

QString AnanBackend::canonicalOfferedMode(const QString& mode) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("NFM"))  return QStringLiteral("FM");
    if (u == QLatin1String("CWU"))  return QStringLiteral("CW");
    if (u == QLatin1String("WFM"))  return QStringLiteral("WBFM");
    if (u == QLatin1String("RTTY")) return QStringLiteral("DIGU");
    return u;
}

bool AnanBackend::isRestorableFrequencyHz(double hz) noexcept
{
    return std::isfinite(hz) && hz > 0.0
           && hz < static_cast<double>(kDspClockHz) / 2.0;
}

std::pair<int, int> AnanBackend::defaultPassbandForMode(const QString& mode) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("USB"))  return {100, 2900};
    if (u == QLatin1String("LSB"))  return {-2900, -100};
    if (u == QLatin1String("DIGU")) return {150, 3000};
    if (u == QLatin1String("DIGL")) return {-3000, -150};
    if (u == QLatin1String("RTTY")) return {150, 3000};
    if (u == QLatin1String("CWU") || u == QLatin1String("CW")
        || u == QLatin1String("CWL")) return {-250, 250};
    if (u == QLatin1String("AM") || u == QLatin1String("SAM")) return {-4000, 4000};
    if (u == QLatin1String("DSB")) return {-3000, 3000};
    if (u == QLatin1String("FM") || u == QLatin1String("NFM")) return {-8000, 8000};
    if (u == QLatin1String("WBFM") || u == QLatin1String("WFM")) return {-40000, 40000};
    if (u == QLatin1String("DRM")) return {-5000, 5000};
    return {150, 3000};
}

double AnanBackend::cwBfoOffsetHz(const QString& mode, int pitchHz) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("CWU") || u == QLatin1String("CW"))
        return static_cast<double>(pitchHz);
    if (u == QLatin1String("CWL"))
        return -static_cast<double>(pitchHz);
    return 0.0;
}

AnanBackend::AnanBackend(QObject* parent)
    : IRadioBackend(parent)
    , m_droopCalibrator(AnanDroopCalibrator::Hooks{
        [this] { return m_connected && !m_radioSerial.isEmpty()
                         && capabilities().hostDroopCalibration; },
        [this](int rateKsps) { setPanBandwidth(rx1().panId, rateKsps * 1000.0); },
        [this](bool bypass) {
            for (const Receiver& rx : m_receivers) {
                QMetaObject::invokeMethod(rx.dsp, "setDroopCorrectionBypassed",
                    Qt::QueuedConnection, Q_ARG(bool, bypass));
            }
        },
        [this](const QMap<int, DroopCorrectionTable>& tables) {
            return applyDroopTables(tables);
        }})
{
    connect(&m_droopCalibrator, &AnanDroopCalibrator::started, this, [this] {
        m_droopMessage = QStringLiteral("Sweeping");
        m_droopPercent = 0;
        publishDroopStatus();
    });
    connect(&m_droopCalibrator, &AnanDroopCalibrator::progress, this,
            [this](int rateIndex, int totalRates, int percent) {
        m_droopPercent = percent;
        m_droopMessage = QStringLiteral("Sweeping — rate %1 of %2…")
                            .arg(rateIndex + 1).arg(totalRates);
        publishDroopStatus();
    });
    connect(&m_droopCalibrator, &AnanDroopCalibrator::error, this,
            [this](const QString& reason) {
        m_droopMessage = QStringLiteral("Error: %1").arg(reason);
        publishDroopStatus();
    });
    connect(&m_droopCalibrator, &AnanDroopCalibrator::finished, this, [this](bool applied) {
        if (!m_droopMessage.startsWith(QLatin1String("Error:"))) {
            m_droopMessage = applied
                ? QStringLiteral("Applied — the measured correction is now live and saved.")
                : (m_droopCalibrator.hasResult()
                    ? QStringLiteral("Sweep stopped — review the result, then Apply or Discard.")
                    : QStringLiteral("Sweep stopped — no result to apply."));
        }
        publishDroopStatus();
    });
    m_client = new P2Client(nullptr);
    for (std::size_t i = 0; i < m_receivers.size(); ++i) {
        Receiver& rx = m_receivers[i];
        rx.index = static_cast<int>(i);
        rx.route = kReceiverRoutes[i];
        rx.adc = rx.route.adc;
        rx.panId = QStringLiteral("anan-%1").arg(rx.index);
        rx.open = i == 0;
        rx.dsp = new AnanRxDsp(nullptr);
    }
    m_speakerMix.setInputActive(rx1().index, true);

    m_tuneThrottleTimer = new QTimer(this);
    m_tuneThrottleTimer->setSingleShot(true);
    connect(m_tuneThrottleTimer, &QTimer::timeout, this, [this] {
        if (m_tunePendingApply) {
            m_tunePendingApply = false;
            applyTuneToRadioAndPan();
            m_tuneThrottleTimer->start(kTuneThrottleMs);
        }
    });

    m_ioThread = new QThread(this);
    m_ioThread->setObjectName(QStringLiteral("anan-io"));
    m_client->moveToThread(m_ioThread);
    for (Receiver& rx : m_receivers)
        rx.dsp->moveToThread(m_ioThread);
    AetherSDR::startStreamThread(m_ioThread);

    m_dspBuildThread = new QThread(this);
    m_dspBuildThread->setObjectName(QStringLiteral("anan-dsp-build"));
    m_dspBuildContext = new QObject();
    m_dspBuildContext->moveToThread(m_dspBuildThread);
    AetherSDR::startStreamThread(m_dspBuildThread);

    for (const Receiver& rx : m_receivers) {
        connect(m_client, &P2Client::ddcIqReady, rx.dsp,
                [dsp = rx.dsp, ddc = rx.route.ddc](int ddcIndex,
                                                   const std::vector<std::complex<float>>& block) {
            if (ddcIndex == ddc) {
                dsp->processIqBlock(block);
            }
        }, Qt::DirectConnection);
    }

    connect(m_client, &P2Client::linkUp, this, [this] {
        m_connected = true;
        const bool wasRateChange = m_rateChanging;
        m_rateChanging = false;
        if (!wasRateChange) {
            emit connected();
            defineMeters();
            for (Receiver& rx : m_receivers)
                rx.sMeter.reset();
            resetSupplyRailWindow();
        }
        emitSliceState();
        emitPanState();
        emit radioSpeakerAudioReported(m_speakerAudioEnabled);
        publishDroopStatus();
        for (const Receiver& rx : m_receivers)
            emitPanLimits(rx);
        if (wasRateChange) {
            const quint64 generation = m_connectGeneration;
            QTimer::singleShot(kRateChangeAudioSettleMs, this, [this, generation] {
                if (generation != m_connectGeneration)
                    return;
                for (const Receiver& rx : m_receivers) {
                    QMetaObject::invokeMethod(rx.dsp, "setAudioMuted", Qt::QueuedConnection,
                                              Q_ARG(bool, false));
                }
            });
            resumeAfterRebuild();
        }
    });
    connect(m_client, &P2Client::linkDown, this, [this] {
        m_connected = false;
        if (!m_rateChanging) {
            m_droopCalibrator.stop(false);
            m_droopCalibrator.setLandedRate(0);
            emit disconnected();
        }
    });
    connect(m_client, &P2Client::connectionError, this,
            [this](const QString& reason) { emit connectionError(reason); });
    connect(m_client, &P2Client::linkCountersUpdated, this,
            &AnanBackend::onLinkCounters);
    connect(m_client, &P2Client::supplyRailSampled, this,
            &AnanBackend::onSupplyRailCounts);
    for (const Receiver& rx : m_receivers) {
        connect(m_client, &P2Client::ddcSequenceGap, rx.dsp,
                [dsp = rx.dsp, ddc = rx.route.ddc](int ddcIndex) {
            if (ddcIndex == ddc) {
                dsp->onSequenceGap();
            }
        }, Qt::DirectConnection);
    }
    connect(m_client, &P2Client::discoveryInfoReceived, this,
            [this](quint8 boardId, quint8 firmwareVer, quint8 numDdc) {
        m_discoveredBoardId = boardId;
        m_discoveredFirmwareVer = firmwareVer;
        m_discoveredNumDdc = numDdc;
        m_discoveryInfoReceived = true;
        if (firmwareVer != kDefaultsGatewareVersion) {
            qCWarning(lcAnanDefaults).nospace()
                << "ANAN: radio reports gateware " << firmwareVer
                << ", shipped droop defaults were derived against "
                << kDefaultsGatewareVersion
                << " -- applying them anyway; run the in-app droop sweep if "
                   "the panadapter edges look wrong";
        }
        emit capabilitiesChanged();
    });

    for (const Receiver& rx : m_receivers)
        connectReceiverOutputs(rx.index);
}

void AnanBackend::connectReceiverOutputs(int index)
{
    AnanRxDsp* const dsp = m_receivers[static_cast<std::size_t>(index)].dsp;
    connect(dsp, &AnanRxDsp::pcmReady, this, [this, index](const PcmFrame& frame) {
        const Receiver& rx = m_receivers[static_cast<std::size_t>(index)];
        if (!rx.open) {
            return;
        }
        QByteArray bytes = frame.legacyStereo24();
        if (bytes.isEmpty()) {
            return;
        }
        publishLegacySliceAudio(rx.index, bytes);

        applySliceAudioInPlace(reinterpret_cast<float*>(bytes.data()),
                               static_cast<std::size_t>(bytes.size())
                                   / (2 * sizeof(float)),
                               rx.audioMuted, rx.audioGainPercent,
                               rx.audioPanPercent);
        const std::span<const float> samples(reinterpret_cast<const float*>(bytes.constData()),
                                             static_cast<std::size_t>(bytes.size()) / sizeof(float));
        const std::span<const float> mixed = m_speakerMix.push(rx.index, samples);
        if (mixed.data() == samples.data()) {
            publishLegacyAudio(bytes);
        } else if (!mixed.empty()) {
            publishLegacyAudio(QByteArray(reinterpret_cast<const char*>(mixed.data()),
                                          static_cast<qsizetype>(mixed.size_bytes())));
        }
        if (&rx == &rx1()) {
            sendSpeakerAudioToRadio(bytes);
        }
    });
    connect(dsp, &AnanRxDsp::spectrumReady, this, [this, index](const std::vector<float>& binsDbfs) {
        const Receiver& rx = m_receivers[static_cast<std::size_t>(index)];
        if (!rx.open) {
            return;
        }
        std::vector<float> dbm(binsDbfs.size());
        const float attenuation = static_cast<float>(attenuationDbForAdc(rx.adc));
        for (std::size_t i = 0; i < binsDbfs.size(); ++i) {
            dbm[i] = binsDbfs[i] + kUncalibratedDbfsToDbmOffset + attenuation;
        }
        if (&rx == &rx1()) {
            m_droopCalibrator.onSpectrumFrame(dbm);
        }
        emit spectrumFrameReady(rx.index, floatBytes(dbm));
    });
    connect(dsp, &AnanRxDsp::meterUpdate, this,
            [this, index](float dbfs) { onDspMeter(index, dbfs); });
}

AnanBackend::~AnanBackend()
{
    m_droopCalibrator.stop(false);
    ++m_connectGeneration;

    if (m_dspBuildThread) {
        m_dspBuildThread->quit();
        m_dspBuildThread->wait();
    }
    delete m_dspBuildContext;

    if (m_ioThread) {
        if (m_client)
            QMetaObject::invokeMethod(m_client, "stop", Qt::BlockingQueuedConnection);
        m_ioThread->quit();
        m_ioThread->wait();
    }
    for (Receiver& rx : m_receivers) {
        delete rx.dsp;
        rx.dsp = nullptr;
    }
    delete m_client;
}

AnanBackend::Receiver* AnanBackend::receiverForSlice(int sliceId) noexcept
{
    for (Receiver& rx : m_receivers) {
        if (rx.open && rx.index == sliceId)
            return &rx;
    }
    return nullptr;
}

AnanBackend::Receiver* AnanBackend::receiverForPan(const QString& panId) noexcept
{
    for (Receiver& rx : m_receivers) {
        if (rx.open && rx.panId.compare(panId, Qt::CaseInsensitive) == 0)
            return &rx;
    }
    return nullptr;
}

P2Client::Params AnanBackend::sessionParams() const
{
    P2Client::Params params = m_pendingParams;
    params.activeDdcs.clear();
    for (const Receiver& rx : m_receivers) {
        if (!rx.open || rx.openBuild != 0)
            continue;
        params.activeDdcs.push_back(
            DdcConfig{.ddc = rx.route.ddc, .rateKsps = rx.rateKsps, .adcIndex = rx.adc});
    }
    return params;
}

RadioCapabilities AnanBackend::capabilities() const
{
    RadioCapabilities c;
    c.cwTextControl = std::nullopt;
    c.hostCwKeyingControl = std::nullopt;
    c.broadcastFmReceive = std::nullopt;
    c.family = QStringLiteral("anan");
    c.cwReceiveControl = std::nullopt;
    c.panDisplayControl = PanDisplayControl{{PanDisplayField::Geometry, PanDisplayField::RfGain,
        PanDisplayField::FrameRate, PanDisplayField::Average, PanDisplayField::WeightedAverage,
        PanDisplayField::SpectrumPoints}, {PanGeometryComponent::Center, PanGeometryComponent::Bandwidth}};
    c.sessionControl = std::nullopt;
    c.panLifecycleControl = PanLifecycleControl{
        .creation = PanLifecycleControl::Creation::Native,
        .actions = {PanLifecycleAction::Create, PanLifecycleAction::Remove},
        .createWaitsForLocalBuild = true,
    };
    c.audioStreamControl = std::nullopt;
    c.radioGraphicEqControl = std::nullopt;
    c.twoToneGenerator = std::nullopt;
    c.boardIdentity = std::nullopt;
    c.firmwareUpdateSource = std::nullopt;
    c.voxControl = std::nullopt;
    c.speechProcessorControl = std::nullopt;
    c.predistortionControl = std::nullopt;
    c.txMonitorControl = std::nullopt;
    c.lineoutControl = RadioCapabilities::LineoutControl{};
    c.networkModulationRouting = std::nullopt;
    c.radioSetupControl = RadioSetupControl{{RadioSetupField::LineoutGain, RadioSetupField::LineoutMute}};
    c.txWaterfallClientFlag = std::nullopt;
    PanAmplitudeModel amplitude;
    amplitude.calibratedDbm = false;
    amplitude.binsAbsolute = true;
    amplitude.clientPersistsDbmRange = true;
    c.panAmplitude = amplitude;
    c.squelchLevelScale = legacyDbmSquelchScale();

    PanSpanModel span;
    span.followsSampleRate = true;
    span.radioWide = false;
    c.panSpanModel = span;
    c.hasAgcThreshold = true;
    c.agcGainScale = RadioCapabilities::AgcGainScale{kAgcKnobMinDb, kAgcKnobDbPerStep};
    c.manufacturer = QStringLiteral("Apache Labs");
    c.model = QStringLiteral("ANAN-G2");
    c.adcFrontEnd = RadioCapabilities::AdcFrontEnd{};

    c.hasSupplyVoltageTelemetry = true;
    c.paTelemetryAudit = RadioCapabilities::PaTelemetryAudit{
        true};
    c.canCreateSlices = false;
    c.maxSlices = static_cast<int>(kReceiverRoutes.size());
    c.maxPanadapters = static_cast<int>(kReceiverRoutes.size());
    for (const int ksps : kDdc0RatesKsps)
        c.sampleRatesHz.append(ksps * 1000);
    c.tuningMinHz = 0.0;
    c.tuningMaxHz = 0.0;
    c.sliceFrequencyControl = {SliceFrequencyControl::Authority::Engine,
                               kHeadlessTuneMinHz, kHeadlessTuneMaxHz};
    c.receiveModeControl = ReceiveModeControl{SliceFrequencyControl::Authority::Engine,
                                              publishedModeStrings()};
    c.receiveFilterControl = ReceiveFilterControl{SliceFrequencyControl::Authority::Engine, {
        {QStringLiteral("USB"), 0, 11990, 10, 12000, 10, 12000},
        {QStringLiteral("DIGU"), 0, 11990, 10, 12000, 10, 12000},
        {QStringLiteral("LSB"), -12000, -10, -11990, 0, 10, 12000},
        {QStringLiteral("DIGL"), -12000, -10, -11990, 0, 10, 12000},
        {QStringLiteral("AM"), -12000, -10, 10, 12000, 20, 24000},
        {QStringLiteral("SAM"), -12000, -10, 10, 12000, 20, 24000},
        {QStringLiteral("DSB"), -12000, -10, 10, 12000, 20, 24000},
        {QStringLiteral("FM"), -12000, -10, 10, 12000, 20, 24000},
        {QStringLiteral("CW"), -6000, -10, 10, 6000, 20, 12000},
        {QStringLiteral("CWL"), -6000, -10, 10, 6000, 20, 12000}}};
    {
        using Feature = ReceiveDspControl::Feature;
        ReceiveDspControl dsp;
        dsp.modes = publishedModeStrings();
        dsp.features = {Feature::Agc, Feature::Nb, Feature::Nr, Feature::Rit};
        dsp.authority = SliceFrequencyControl::Authority::Engine;
        dsp.maximumRitOffsetHz = kMaxRitOffsetHz;
        c.receiveDspControl = dsp;
    }
    c.receivePanRfGainControl = ReceivePanRfGainControl{SliceFrequencyControl::Authority::Engine,
                                                        -kMaxStepAttenuationDb, 0, 1};
    c.radioSpeakerControl = RadioSpeakerControl{SliceFrequencyControl::Authority::Engine};
    c.receiveAudioControl = ReceiveAudioControl{SliceFrequencyControl::Authority::Engine};
    c.sliceAudioControl = std::nullopt;
    c.receiveAudioExport = std::nullopt;
    c.receiveAudioPlayout = std::nullopt;
    c.dspParameterReset = std::nullopt;
    c.dspParameters = std::nullopt;
    c.receivePanCenterControl = std::nullopt;
    c.receivePanBandwidthControl = ReceivePanRangeControl{SliceFrequencyControl::Authority::Engine,
                                                         48'000, 1'536'000};
    c.canTransmit = false;
    c.txPowerMaxWatts = 0.0;
    c.hostModulates = true;
    c.takesTxAudioOverSeam = true;
    c.transmitDriveControl = RadioCapabilities::TransmitDriveControl{
        SliceFrequencyControl::Authority::Engine, false};
    c.transmitDriveCeiling = std::nullopt;  // no watts-to-drive mapping
    c.hasRadioPttReadback = false;
    c.radioPttObservation = std::nullopt;
    c.txSliceControl = std::nullopt;
    c.hasTuner = false;
    c.hasTunerMemories = false;
    c.hasAmplifier = false;
    c.hasRadioSideDsp = false;
    c.hasAudioPeakingFilter = false;
    c.hasHostNoiseBlanker = true;
    c.alwaysUseClientSideSpots = true;
    c.radioOwnsDbmScale = false;
    c.hasDdcPanEdgeRolloff = true;
    c.backendPanAveraging = BackendPanAveraging{kMsPerAverageStep, false, {}, {}};
    c.panFrameRateShaping = std::nullopt;
    c.panWaterfallRateShaping =
        PanWaterfallRateShaping{ true};
    c.panZoomModes = std::nullopt;
    c.panViewHold = std::nullopt;
    c.persistsMemories = false;
    c.clientSettingsDomains = RadioCapabilities::ClientSettingsDomain::RfGain
                              | RadioCapabilities::ClientSettingsDomain::Tuning
                              | RadioCapabilities::ClientSettingsDomain::ReceiveOutputLevel
                              | RadioCapabilities::ClientSettingsDomain::Agc
                              | RadioCapabilities::ClientSettingsDomain::Receivers;
    c.hostDroopCalibration = true;
    c.extensionNamespaces = {QStringLiteral("anan")};
    if (m_discoveryInfoReceived) {
        QVariantMap anan;
        anan[QStringLiteral("gatewareVersion")] = m_discoveredFirmwareVer;
        anan[QStringLiteral("numDdc")] = m_discoveredNumDdc;
        anan[QStringLiteral("boardId")] = m_discoveredBoardId;
        c.extensions[QStringLiteral("anan")] = anan;
    }
    return c;
}

void AnanBackend::applyRestoredState(const RestoredRadioState& state)
{
    const QJsonObject gain = state.extension.value(QStringLiteral("rfGain")).toObject();
    m_pendingParams.adc0AttenuationDb = std::clamp(
        gain.value(QStringLiteral("adc0AttenuationDb")).toInt(0), 0, kMaxStepAttenuationDb);
    m_pendingParams.adc1AttenuationDb = std::clamp(
        gain.value(QStringLiteral("adc1AttenuationDb")).toInt(0), 0, kMaxStepAttenuationDb);

    m_restoredFreqHz = isRestorableFrequencyHz(state.rfFrequencyHz)
        ? state.rfFrequencyHz : 0.0;
    m_restoredMode = isOfferedModeString(state.mode) ? canonicalOfferedMode(state.mode) : QString();
    m_lineoutGainPercent = state.receiveOutputLevelPct >= 0
        ? state.receiveOutputLevelPct : kDefaultLineoutGainPercent;
    Receiver& rx = rx1();
    rx.agcMode = agcModeFromName(state.agcMode);
    rx.agcThreshold = state.agcThreshold >= 0 && state.agcThreshold <= 100
        ? state.agcThreshold : kDefaultAgcThreshold;
    const int offLevel = state.agcOffLevels.value(0, -1);
    rx.agcOffLevel = offLevel >= 0 && offLevel <= 100 ? offLevel : kDefaultAgcOffLevel;
    const QJsonArray remembered = state.extension.value(QStringLiteral("receivers")).toArray();
    restoreRitAndNr(rx, remembered.at(0).toObject());

    for (std::size_t i = 1; i < m_receivers.size(); ++i) {
        Receiver& other = m_receivers[i];
        other.open = false;
        other.reopenFailed = false;
        other.freqHz = 0.0;
        other.agcMode = 3;
        other.agcThreshold = kDefaultAgcThreshold;
        const int level = state.agcOffLevels.value(static_cast<qsizetype>(i), -1);
        other.agcOffLevel = level >= 0 && level <= 100 ? level : kDefaultAgcOffLevel;
        const QJsonObject entry = remembered.at(static_cast<qsizetype>(i)).toObject();
        restoreRitAndNr(other, entry);
        const double hz = entry.value(QStringLiteral("freqHz")).toDouble();
        const QString saved = entry.value(QStringLiteral("mode")).toString();
        if (!isRestorableFrequencyHz(hz) || !isOfferedModeString(saved))
            continue;
        const QString mode = canonicalOfferedMode(saved);
        other.freqHz = hz;
        if (mode.compare(other.mode, Qt::CaseInsensitive) != 0) {
            const auto [lo, hi] = defaultPassbandForMode(mode);
            other.filterLowHz = lo;
            other.filterHighHz = hi;
        }
        other.mode = mode;
        other.agcMode = agcModeFromName(entry.value(QStringLiteral("agcMode")).toString());
        const int threshold = entry.value(QStringLiteral("agcThreshold")).toInt(-1);
        other.agcThreshold = threshold >= 0 && threshold <= 100 ? threshold : kDefaultAgcThreshold;
        other.open = entry.value(QStringLiteral("open")).toBool(false);
    }
}

RestoredRadioState AnanBackend::currentOperatingState() const
{
    RestoredRadioState state;
    const Receiver& rx = rx1();
    state.rfFrequencyHz = rx.freqHz;
    state.mode = rx.mode;
    state.receiveOutputLevelPct = m_lineoutGainPercent;
    state.agcMode = agcModeName(rx.agcMode);
    state.agcThreshold = rx.agcThreshold;
    for (const Receiver& each : m_receivers)
        state.agcOffLevels.append(each.agcOffLevel);
    state.extensionSchemaVersion = 1;
    state.extension = QJsonObject{
        {QStringLiteral("rfGain"), QJsonObject{
            {QStringLiteral("adc0AttenuationDb"), m_pendingParams.adc0AttenuationDb},
            {QStringLiteral("adc1AttenuationDb"), m_pendingParams.adc1AttenuationDb}}}};
    std::size_t last = 0;
    for (std::size_t i = 1; i < m_receivers.size(); ++i) {
        if (m_receivers[i].freqHz > 0.0)
            last = i;
    }
    QJsonArray receivers;
    for (std::size_t i = 0; i <= last; ++i)
        receivers.append(receiverEntryJson(m_receivers[i]));
    state.extension.insert(QStringLiteral("receivers"), receivers);
    return state;
}

QJsonObject AnanBackend::receiverEntryJson(const Receiver& rx)
{
    QJsonObject entry{
        {QStringLiteral("ritOn"), rx.ritEnabled},
        {QStringLiteral("ritHz"), rx.ritOffsetHz},
        {QStringLiteral("nrOn"), rx.nrEnabled},
        {QStringLiteral("nrLevel"), rx.nrLevel}};
    if (rx.index == 0)
        return entry;
    entry.insert(QStringLiteral("open"), rx.open || rx.reopenFailed);
    if (rx.freqHz > 0.0) {
        entry.insert(QStringLiteral("freqHz"), rx.freqHz);
        entry.insert(QStringLiteral("mode"), rx.mode);
        entry.insert(QStringLiteral("agcMode"), agcModeName(rx.agcMode));
        entry.insert(QStringLiteral("agcThreshold"), rx.agcThreshold);
    }
    return entry;
}

void AnanBackend::restoreRitAndNr(Receiver& rx, const QJsonObject& entry)
{
    const int ritHz = entry.value(QStringLiteral("ritHz")).toInt(0);
    const bool ritOk = ritHz >= -kMaxRitOffsetHz && ritHz <= kMaxRitOffsetHz;
    rx.ritOffsetHz = ritOk ? ritHz : 0;
    rx.ritEnabled = ritOk && entry.value(QStringLiteral("ritOn")).toBool(false);
    const int nrLevel = entry.value(QStringLiteral("nrLevel")).toInt(-1);
    rx.nrLevel = nrLevel >= 0 && nrLevel <= 100 ? nrLevel : kDefaultNrLevel;
    rx.nrEnabled = entry.value(QStringLiteral("nrOn")).toBool(false);
}

void AnanBackend::connectRadio(const RadioConnectRequest& request)
{
    if (!m_busyProbe)
        m_busyProbe = new ReconnectBusyProbe(this);
    m_busyProbe->cancel();
    const QHostAddress host(request.host);
    if (request.automaticReconnect && !host.isNull()) {
        if (m_client)
            QMetaObject::invokeMethod(m_client, "abandon", Qt::BlockingQueuedConnection);
        m_busyProbeRequest = request;
        const auto discovery = buildDiscovery();
        m_busyProbe->start(host, kRadioPort,
            QByteArray(reinterpret_cast<const char*>(discovery.data()),
                       static_cast<qsizetype>(discovery.size())),
            [](std::span<const std::uint8_t> datagram) -> std::optional<bool> {
                const auto reply = parseDiscoveryReply(datagram);
                return reply ? std::optional<bool>(reply->streaming) : std::nullopt;
            },
            [this](std::optional<bool> streaming) { finishBusyProbe(streaming); });
        return;
    }
    m_busyWarned = false;
    startConnect(request);
}

void AnanBackend::finishBusyProbe(std::optional<bool> streaming)
{
    if (!ReconnectBusyProbe::mayProceed(streaming)) {
        qCInfo(lcAnan) << "ANAN: not reconnecting to" << m_busyProbeRequest.host
                       << "- another client has the radio";
        if (!m_busyWarned) {
            m_busyWarned = true;
            emit configurationWarning(QStringLiteral(
                "ANAN: the radio at %1 is in use by another client. AetherSDR will "
                "reconnect once it is free, without taking it over.").arg(m_busyProbeRequest.host));
        }
        return;
    }
    m_busyWarned = false;
    startConnect(m_busyProbeRequest);
}

void AnanBackend::startConnect(const RadioConnectRequest& request)
{
    const QHostAddress hostAddr(request.host);
    if (hostAddr.isNull()) {
        emit connectionError(QStringLiteral("ANAN: invalid host '%1'").arg(request.host));
        return;
    }
    if (m_connected)
        disconnectRadio();

    m_discoveryInfoReceived = false;
    m_discoveredBoardId = 0;
    m_discoveredFirmwareVer = 0;
    m_discoveredNumDdc = 0;

    m_radioSerial = request.serial;
    {
        for (const Receiver& rx : m_receivers) {
            QMetaObject::invokeMethod(rx.dsp, "clearDroopCorrectionTables",
                                      Qt::QueuedConnection);
        }

        auto pushTable = [this](int rateKsps, const DroopCorrectionTable& t) {
            for (const Receiver& rx : m_receivers) {
                QMetaObject::invokeMethod(rx.dsp, "setDroopCorrectionTable",
                    Qt::QueuedConnection, Q_ARG(int, rateKsps),
                    Q_ARG(std::vector<float>, std::vector<float>(t.begin(), t.end())));
            }
        };

        for (const int rateKsps : defaultDroopRatesKsps()) {
            if (const DroopCorrectionTable* t = defaultDroopTableForRate(rateKsps))
                pushTable(rateKsps, *t);
        }

        const auto tables = AnanDroopCalibrator::loadTables(
            RadioSettingsScope(QStringLiteral("anan"), m_radioSerial));
        for (auto it = tables.constBegin(); it != tables.constEnd(); ++it)
            pushTable(it.key(), it.value());
    }

    m_pendingParams.host = request.host;
    Receiver& rx = rx1();
    rx.rateKsps = request.params.value(QStringLiteral("anan.ddc0RateKsps"), 48).toInt();
    m_pendingParams.ditherEnabled =
        request.params.value(QStringLiteral("anan.ditherEnabled"), true).toBool();
    m_pendingParams.randomEnabled =
        request.params.value(QStringLiteral("anan.randomEnabled"), true).toBool();
    rx.adc = request.params.value(QStringLiteral("anan.ddc0AdcIndex"), rx.route.adc).toInt() == 1
        ? 1 : 0;
    m_pendingParams.bypassAdc0Filters =
        request.params.value(QStringLiteral("anan.bypassAdc0Filters"), true).toBool();
    m_pendingParams.bypassAdc1Filters =
        request.params.value(QStringLiteral("anan.bypassAdc1Filters"), true).toBool();
    m_pendingParams.speakerAudioEnabled =
        request.params.value(QStringLiteral("anan.speakerAudioEnabled"), false).toBool();
    m_pendingParams.bandFiltersEnabled =
        request.params.value(QStringLiteral("anan.bandFiltersEnabled"), false).toBool();
    m_pendingParams.speakerAmpMuted =
        request.params.value(QStringLiteral("anan.speakerAmpMuted"), false).toBool();

    if (request.params.contains(QStringLiteral("anan.rxFrequencyHz"))) {
        rx.freqHz = request.params.value(QStringLiteral("anan.rxFrequencyHz")).toDouble();
    } else if (m_restoredFreqHz > 0.0) {
        rx.freqHz = m_restoredFreqHz;
    } else {
        rx.freqHz = kFirstConnectFrequencyHz;
    }
    const QString mode = m_restoredMode.isEmpty()
        ? QString::fromLatin1(kFirstConnectMode) : m_restoredMode;
    if (mode.compare(rx.mode, Qt::CaseInsensitive) != 0) {
        const auto [lo, hi] = defaultPassbandForMode(mode);
        rx.filterLowHz = lo;
        rx.filterHighHz = hi;
    }
    rx.mode = mode;

    for (std::size_t i = 1; i < m_receivers.size(); ++i) {
        Receiver& other = m_receivers[i];
        other.rateKsps = rx.rateKsps;
        other.openBuild = 0;
        if (other.open && other.freqHz <= 0.0) {
            other.freqHz = rx.freqHz;
            other.mode = rx.mode;
            other.filterLowHz = rx.filterLowHz;
            other.filterHighHz = rx.filterHighHz;
        }
    }
    for (const Receiver& receiver : m_receivers) {
        if (!receiver.open)
            continue;
        QMetaObject::invokeMethod(receiver.dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, detectorShiftHz(receiver.mode, m_cwPitchHz,
                                          receiver.ritEnabled, receiver.ritOffsetHz)));
    }
    m_activeReceiver = rx.index;
    m_openingReceiver = -1;
    for (const Receiver& receiver : m_receivers)
        m_speakerMix.setInputActive(receiver.index, receiver.open);

    m_speakerAudioEnabled = m_pendingParams.speakerAudioEnabled;
    emit radioSpeakerAudioReported(m_speakerAudioEnabled);
    for (Receiver& receiver : m_receivers)
        prepareDspConfig(receiver);

    ++m_connectGeneration;
    beginDspSetup();
}

void AnanBackend::prepareDspConfig(Receiver& rx)
{
    AnanRxDsp::Config& config = rx.pendingDspConfig;
    config = AnanRxDsp::Config{};
    config.inputSampleRateHz = rx.rateKsps * 1000;
    config.audioSampleRateHz = 24000;
    config.dspBlockSize = 1024;
    config.panPoints = rx.panPoints;
    applyLiveRxState(rx, config);
}

void AnanBackend::applyLiveRxState(const Receiver& rx, AnanRxDsp::Config& config) const
{
    config.mode = modeFromString(rx.mode);
    config.filterLowHz = static_cast<double>(rx.filterLowHz) + cwBfoHz(rx);
    config.filterHighHz = static_cast<double>(rx.filterHighHz) + cwBfoHz(rx);
    config.agcMode = rx.agcMode;
    config.maximumAgcGainDb = agcKnobDb(rx.agcThreshold);
    config.agcFixedGainDb = agcKnobDb(rx.agcOffLevel);
    config.noiseBlanker = AetherSDR::toWdsp(rx.nbKind);
    config.noiseBlankerLevel = rx.nbLevel;
    config.noiseBlankerFill = AetherSDR::toWdsp(rx.nbFill);
    config.noiseReduction = rx.nrEnabled;
    config.noiseReductionLevel = rx.nrLevel;
}

void AnanBackend::beginDspSetup()
{
    const quint64 generation = m_connectGeneration;
    m_dspSetupError.clear();
    m_dspSetupPending = 0;
    for (const Receiver& rx : m_receivers)
        m_dspSetupPending += rx.open ? 1 : 0;
    for (const Receiver& rx : m_receivers) {
        if (rx.open)
            startDspBuild(rx, generation, &AnanBackend::finishDspSetup);
    }
}

void AnanBackend::startDspBuild(const Receiver& rx, quint64 token, DspBuildDone done)
{
    AnanRxDsp* const dsp = rx.dsp;
    const AnanRxDsp::Config cfg = rx.pendingDspConfig;
    const int index = rx.index;

    QMetaObject::invokeMethod(dsp, [this, dsp, index, token, cfg, done]() {
        dsp->beginInitialBuild(cfg);

        QMetaObject::invokeMethod(m_dspBuildContext, [this, dsp, index, token, cfg, done]() {
            AnanRxDsp::RebuildResult result = AnanRxDsp::buildChannel(cfg);
            const bool ok = result.channel != nullptr;
            const QString errStr = ok ? QString()
                : QStringLiteral("ANAN: DSP configure failed: %1")
                      .arg(QString::fromStdString(result.error));

            QMetaObject::invokeMethod(dsp, [dsp, r = std::move(result)]() mutable {
                dsp->installRebuiltChannel(std::move(r));
            }, Qt::QueuedConnection);

            QMetaObject::invokeMethod(this, [this, index, token, ok, errStr, done]() {
                (this->*done)(index, token, ok, errStr);
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void AnanBackend::finishDspSetup(int index, quint64 generation, bool ok, const QString& error)
{
    if (generation != m_connectGeneration)
        return;

    if (!ok && index != rx1().index) {
        Receiver& other = m_receivers[static_cast<std::size_t>(index)];
        qCWarning(lcAnan).noquote() << QStringLiteral("ANAN: RX%1 not reopened -- %2")
                                           .arg(index + 1).arg(error);
        other.open = false;
        other.reopenFailed = true;
        m_speakerMix.setInputActive(other.index, false);
        emit sliceLifecycleFailed(QStringLiteral("create"), other.index, error);
    } else if (!ok && m_dspSetupError.isEmpty()) {
        m_dspSetupError = error.isEmpty() ? QStringLiteral("unknown error") : error;
    }
    if (--m_dspSetupPending > 0)
        return;

    if (!m_dspSetupError.isEmpty()) {
        emit connectionError(QStringLiteral("ANAN: DSP configure failed: %1")
                             .arg(m_dspSetupError));
        const bool wasRateChange = m_rateChanging;
        m_rateChanging = false;
        emitPanState();
        if (wasRateChange)
            retryPendingRateChange();
        return;
    }

    startP2ClientSession(generation);
}

void AnanBackend::startP2ClientSession(quint64 generation)
{
    resetSpeakerResamplers();
    m_speakerMix.reset();
    const P2Client::Params params = sessionParams();
    std::vector<std::pair<int, double>> tunes;
    for (const Receiver& rx : m_receivers) {
        if (rx.open && rx.freqHz > 0.0)
            tunes.emplace_back(rx.route.ddc, rx.freqHz);
    }
    const bool isRateChange = m_rateChanging;
    QMetaObject::invokeMethod(m_client, [this, generation, params, tunes, isRateChange]() {
        const bool started = isRateChange
            ? m_client->start(params, kRateChangeConnectTimeoutMs)
            : m_client->start(params);
        if (!started) {
            QMetaObject::invokeMethod(this, [this, generation]() {
                if (generation != m_connectGeneration)
                    return;
                emit connectionError(QStringLiteral("ANAN: could not open the UDP socket"));
                if (m_pendingBandwidthKsps != 0) {
                    retryPendingRateChange();
                } else {
                    m_rateChanging = false;
                    emitPanState();
                }
            }, Qt::QueuedConnection);
            return;
        }
        for (const auto& [ddc, hz] : tunes)
            m_client->setDdcFrequencyHz(ddc, hz);
    }, Qt::QueuedConnection);
}

void AnanBackend::disconnectRadio()
{
    if (m_busyProbe)
        m_busyProbe->cancel();
    retirePcmStreams();
    m_droopCalibrator.stop(false);
    m_droopCalibrator.setLandedRate(0);
    ++m_connectGeneration;
    if (m_client)
        QMetaObject::invokeMethod(m_client, "stop", Qt::BlockingQueuedConnection);
    m_tuneThrottleTimer->stop();
    m_tunePendingApply = false;
    for (Receiver& rx : m_receivers) {
        rx.tuneDirty = false;
        rx.openBuild = 0;
    }
    m_openingReceiver = -1;
    m_activeReceiver = rx1().index;
    m_speakerMix.reset();
    m_pendingBandwidthKsps = 0;
    m_heldPanCreate = {};
    m_linkCounters = {};
    m_linkCountersSeen = false;
    m_lastSnapshotRxBytes = 0;
    resetSupplyRailWindow();
    m_rateChanging = false;
    for (const Receiver& rx : m_receivers) {
        QMetaObject::invokeMethod(rx.dsp, "setAudioMuted", Qt::QueuedConnection,
                                  Q_ARG(bool, false));
        QMetaObject::invokeMethod(rx.dsp, "clearDroopCorrectionTables",
                                  Qt::QueuedConnection);
        QMetaObject::invokeMethod(rx.dsp, "setDroopCorrectionBypassed",
                                  Qt::QueuedConnection, Q_ARG(bool, false));
    }
}

void AnanBackend::pushModeFilterShift(const Receiver& rx)
{
    const double bfo = cwBfoHz(rx);
    QMetaObject::invokeMethod(rx.dsp, "setMode", Qt::QueuedConnection,
        Q_ARG(WdspChannel::Mode, modeFromString(rx.mode)));
    QMetaObject::invokeMethod(rx.dsp, "setFilter", Qt::QueuedConnection,
        Q_ARG(double, static_cast<double>(rx.filterLowHz) + bfo),
        Q_ARG(double, static_cast<double>(rx.filterHighHz) + bfo));
    QMetaObject::invokeMethod(rx.dsp, "setShift", Qt::QueuedConnection,
        Q_ARG(double, detectorShiftHz(rx.mode, m_cwPitchHz, rx.ritEnabled, rx.ritOffsetHz)));
}

void AnanBackend::setSliceFrequency(int sliceId, double hz)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx)
        return;
    rx->freqHz = hz;
    rx->tuneDirty = true;
    emitSliceState(*rx);
    scheduleTuneApply();
}

void AnanBackend::setSliceMode(int sliceId, const QString& requested)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx)
        return;
    if (!isOfferedModeString(requested)) {
        qCWarning(lcAnan) << "ANAN: refusing mode" << requested
                          << "- this radio demodulates only" << publishedModeStrings();
        emitSliceState(*rx);
        return;
    }
    const QString mode = canonicalOfferedMode(requested);
    if (mode.compare(rx->mode, Qt::CaseInsensitive) != 0) {
        const auto [lo, hi] = defaultPassbandForMode(mode);
        rx->filterLowHz = lo;
        rx->filterHighHz = hi;
    }
    rx->mode = mode;
    pushModeFilterShift(*rx);
    emitSliceState(*rx);
    emit operatingStateChanged();
}

void AnanBackend::setSliceFilter(int sliceId, int lowHz, int highHz)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx)
        return;
    rx->filterLowHz = lowHz;
    rx->filterHighHz = highHz;
    const double bfo = cwBfoHz(*rx);
    QMetaObject::invokeMethod(rx->dsp, "setFilter", Qt::QueuedConnection,
        Q_ARG(double, static_cast<double>(lowHz) + bfo),
        Q_ARG(double, static_cast<double>(highHz) + bfo));
    emitSliceState(*rx);
}

void AnanBackend::setSliceAgc(int sliceId, const QString& mode, int thresholdDb)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx)
        return;
    const int wdspMode = agcModeFromName(mode);
    const int threshold = std::clamp(thresholdDb, 0, 100);
    const bool changed = wdspMode != rx->agcMode || threshold != rx->agcThreshold;
    rx->agcMode = wdspMode;
    rx->agcThreshold = threshold;
    QMetaObject::invokeMethod(rx->dsp, "setAgc", Qt::QueuedConnection,
        Q_ARG(int, wdspMode), Q_ARG(double, agcKnobDb(rx->agcThreshold)));
    emitSliceState(*rx);
    if (changed) {
        emit operatingStateChanged();
    }
}

void AnanBackend::requestSliceAgc(int sliceId, const SliceAgcRequest& request)
{
    if (request.field != SliceAgcRequest::Field::OffLevel) {
        IRadioBackend::requestSliceAgc(sliceId, request);
        return;
    }
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx)
        return;
    const int offLevel = std::clamp(request.offLevel, 0, 100);
    const bool changed = offLevel != rx->agcOffLevel;
    rx->agcOffLevel = offLevel;
    QMetaObject::invokeMethod(rx->dsp, "setAgcFixedGain", Qt::QueuedConnection,
        Q_ARG(double, agcKnobDb(rx->agcOffLevel)));
    emitSliceState(*rx);
    if (changed) {
        emit operatingStateChanged();
    }
}

ReceiveDispatch AnanBackend::requestSliceDsp(int sliceId, const SliceDspRequest& request)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx || !request.valid()) {
        return ReceiveDispatch::Unsupported;
    }
    if (request.feature == SliceDspRequest::Feature::Nr) {
        if (request.field != SliceDspRequest::Field::Enabled
            && request.field != SliceDspRequest::Field::Level) {
            return ReceiveDispatch::Unsupported;
        }
        const bool wasOn = rx->nrEnabled;
        const int wasLevel = rx->nrLevel;
        if (request.field == SliceDspRequest::Field::Enabled)
            rx->nrEnabled = request.enabled;
        else
            rx->nrLevel = std::clamp(request.level, 0, 100);
        QMetaObject::invokeMethod(rx->dsp, "setNoiseReduction", Qt::QueuedConnection,
            Q_ARG(bool, rx->nrEnabled), Q_ARG(int, rx->nrLevel));
        emitSliceState(*rx);
        if (rx->nrEnabled != wasOn || rx->nrLevel != wasLevel) {
            emit operatingStateChanged();
        }
        return ReceiveDispatch::Dispatched;
    }
    if (request.feature != SliceDspRequest::Feature::Nb) {
        return ReceiveDispatch::Unsupported;
    }
    setSliceNoiseBlanker(sliceId, request.requestedBlanker(), request.level, request.fill);
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch AnanBackend::requestSliceControl(int sliceId, const SliceControlRequest& request)
{
    if (request.valid() && request.field == SliceControlRequest::Field::Rit
        && receiverForSlice(sliceId)) {
        const IncrementalTuning tuning = std::get<IncrementalTuning>(request.value);
        setSliceRit(sliceId, tuning.enabled, tuning.hz);
        return ReceiveDispatch::Dispatched;
    }
    if (request.valid() && request.field == SliceControlRequest::Field::ActiveSlice
        && std::get<bool>(request.value)) {
        setActiveSlice(sliceId);
    }
    return IRadioBackend::requestSliceControl(sliceId, request);
}

ReceiveDispatch AnanBackend::requestRadioSpeakerAudio(bool on)
{
    m_pendingParams.speakerAudioEnabled = on;
    if (m_speakerAudioEnabled != on) {
        m_speakerAudioEnabled = on;
        resetSpeakerResamplers();
        if (m_client) {
            QMetaObject::invokeMethod(m_client, "setSpeakerAudioEnabled", Qt::QueuedConnection,
                                      Q_ARG(bool, on));
        }
    }
    emit radioSpeakerAudioReported(m_speakerAudioEnabled);
    return ReceiveDispatch::Dispatched;
}

void AnanBackend::setSliceRit(int sliceId, bool on, int hz)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx)
        return;
    const int offset = std::clamp(hz, -kMaxRitOffsetHz, kMaxRitOffsetHz);
    const bool changed = offset != rx->ritOffsetHz || on != rx->ritEnabled;
    rx->ritOffsetHz = offset;
    rx->ritEnabled = on;
    pushModeFilterShift(*rx);
    emitSliceState(*rx);
    if (changed) {
        emit operatingStateChanged();
    }
}

void AnanBackend::setSliceNoiseBlanker(int sliceId, AetherSDR::NoiseBlankerKind kind,
                                       int level, AetherSDR::NoiseBlankerFill fill)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx)
        return;
    rx->nbKind = kind;
    rx->nbLevel = std::clamp(level, 0, 100);
    rx->nbFill = fill;
    QMetaObject::invokeMethod(rx->dsp, "setNoiseBlanker", Qt::QueuedConnection,
        Q_ARG(WdspChannel::NoiseBlanker, AetherSDR::toWdsp(rx->nbKind)),
        Q_ARG(int, rx->nbLevel),
        Q_ARG(WdspChannel::NoiseBlankerFill, AetherSDR::toWdsp(rx->nbFill)));
    emitSliceState(*rx);
}

ReceiveDispatch AnanBackend::requestSliceAudio(int sliceId, const SliceAudioRequest& request)
{
    if (!receiverForSlice(sliceId) || !request.valid()
        || request.origin != SliceAudioRequest::Origin::Operator) {
        return ReceiveDispatch::Unsupported;
    }
    switch (request.field) {
    case SliceAudioRequest::Field::Gain: setSliceAudioGain(sliceId, request.value); break;
    case SliceAudioRequest::Field::Mute: setSliceAudioMute(sliceId, request.value != 0); break;
    case SliceAudioRequest::Field::Pan: setSliceAudioPan(sliceId, request.value); break;
    }
    return ReceiveDispatch::Dispatched;
}

void AnanBackend::setSliceAudioMute(int sliceId, bool mute)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx || rx->audioMuted == mute) {
        return;
    }
    rx->audioMuted = mute;
    emitSliceState(*rx);
}

void AnanBackend::setSliceAudioGain(int sliceId, int gainPercent)
{
    Receiver* const rx = receiverForSlice(sliceId);
    const int bounded = std::clamp(gainPercent, 0, 100);
    if (!rx || rx->audioGainPercent == bounded) {
        return;
    }
    rx->audioGainPercent = bounded;
    emitSliceState(*rx);
}

void AnanBackend::setSliceAudioPan(int sliceId, int panPercent)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx)
        return;
    rx->audioPanPercent = std::clamp(panPercent, 0, 100);
}

void AnanBackend::setLineoutGain(int percent)
{
    const int wanted = std::clamp(percent, 0, 100);
    if (wanted == m_lineoutGainPercent) {
        return;
    }
    m_lineoutGainPercent = wanted;
    emit operatingStateChanged();
}

void AnanBackend::setLineoutMute(bool mute)
{
    m_lineoutMuted = mute;
}

void AnanBackend::setPanCenter(const QString& panId, double hz, PanCenterIntent intent)
{
    Q_UNUSED(intent);
    if (const Receiver* rx = receiverForPan(panId))
        setSliceFrequency(rx->index, hz);
}

int AnanBackend::nearestDdc0RateKsps(int requestedKsps) noexcept
{
    if (requestedKsps <= 0)
        return kDdc0RatesKsps.front();
    int best = kDdc0RatesKsps.front();
    double bestDistance = std::numeric_limits<double>::infinity();
    for (const int r : kDdc0RatesKsps) {
        const double distance = std::abs(std::log(static_cast<double>(requestedKsps) / r));
        if (distance < bestDistance) {
            bestDistance = distance;
            best = r;
        }
    }
    return best;
}

void AnanBackend::setPanBandwidth(const QString& panId, double hz)
{
    Receiver* const rx = receiverForPan(panId);
    if (!rx || hz <= 0.0 || !m_connected)
        return;

    const int requestedKsps = static_cast<int>(hz / 1000.0 + 0.5);
    const int snappedKsps = nearestDdc0RateKsps(requestedKsps);

    if (snappedKsps == rx->rateKsps) {
        m_pendingBandwidthKsps = 0;
        emitPanState(*rx);
        return;
    }

    if (!m_rateChanging && m_openingReceiver < 0) {
        beginRateChange(rx->index, snappedKsps);
    } else {
        m_pendingBandwidthKsps = snappedKsps;
        m_pendingBandwidthReceiver = rx->index;
    }
}

void AnanBackend::retryPendingRateChange()
{
    if (m_pendingBandwidthKsps == 0 || m_openingReceiver >= 0)
        return;
    const int ksps = m_pendingBandwidthKsps;
    m_pendingBandwidthKsps = 0;
    if (m_receivers[static_cast<std::size_t>(m_pendingBandwidthReceiver)].open)
        beginRateChange(m_pendingBandwidthReceiver, ksps);
}

void AnanBackend::beginRateChange(int receiverIndex, int newRateKsps)
{
    Receiver& rx = m_receivers[static_cast<std::size_t>(receiverIndex)];
    m_preRateChangeKsps = rx.rateKsps;
    rx.rateKsps = newRateKsps;
    rx.pendingDspConfig.inputSampleRateHz = newRateKsps * 1000;
    applyLiveRxState(rx, rx.pendingDspConfig);

    m_rateChanging = true;
    ++m_connectGeneration;
    const quint64 generation = m_connectGeneration;
    const AnanRxDsp::Config cfg = rx.pendingDspConfig;
    AnanRxDsp* const dsp = rx.dsp;

    QMetaObject::invokeMethod(dsp, [this, dsp, receiverIndex, generation, cfg]() {
        dsp->beginRebuild();

        QMetaObject::invokeMethod(m_dspBuildContext,
                                  [this, dsp, receiverIndex, generation, cfg]() {
            AnanRxDsp::RebuildResult result = AnanRxDsp::buildChannel(cfg);
            const bool ok = result.channel != nullptr;
            const QString errStr = ok ? QString()
                : QStringLiteral("ANAN: DSP rebuild failed: %1")
                      .arg(QString::fromStdString(result.error));

            QMetaObject::invokeMethod(dsp, [dsp, r = std::move(result)]() mutable {
                dsp->installRebuiltChannel(std::move(r));
            }, Qt::QueuedConnection);

            QMetaObject::invokeMethod(this, [this, receiverIndex, generation, ok, errStr]() {
                finishRateChange(receiverIndex, generation, ok, errStr);
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void AnanBackend::finishRateChange(int receiverIndex, quint64 generation, bool ok,
                                   const QString& error)
{
    if (generation != m_connectGeneration)
        return;

    Receiver& rx = m_receivers[static_cast<std::size_t>(receiverIndex)];
    if (!ok) {
        if (m_preRateChangeKsps > 0) {
            rx.rateKsps = m_preRateChangeKsps;
            rx.pendingDspConfig.inputSampleRateHz = m_preRateChangeKsps * 1000;
        }
        emit connectionError(error);
        m_rateChanging = false;
        emitPanState(rx);
        resumeAfterRebuild();
        return;
    }

    QMetaObject::invokeMethod(rx.dsp, "setAudioMuted", Qt::QueuedConnection, Q_ARG(bool, true));

    const int rateKsps = rx.pendingDspConfig.inputSampleRateHz / 1000;
    auto sendRate = [this, ddc = rx.route.ddc, rateKsps, generation]() {
        if (generation != m_connectGeneration)
            return;
        QMetaObject::invokeMethod(m_client, "setDdcRateLive", Qt::QueuedConnection,
                                  Q_ARG(int, ddc), Q_ARG(int, rateKsps));
    };
    sendRate();
    for (const int delayMs : kRateChangeResendMs)
        QTimer::singleShot(delayMs, this, sendRate);

    QTimer::singleShot(kRateChangeLiveSettleMs, this, [this, receiverIndex, generation]() {
        if (generation != m_connectGeneration)
            return;
        const Receiver& changed = m_receivers[static_cast<std::size_t>(receiverIndex)];
        QMetaObject::invokeMethod(changed.dsp, "setAudioMuted", Qt::QueuedConnection,
                                  Q_ARG(bool, false));
        m_rateChanging = false;
        emitPanState(changed);
        resumeAfterRebuild();
    });
}

void AnanBackend::setPanFrameRate(const QString& panId, int fps)
{
    if (const Receiver* rx = receiverForPan(panId))
        QMetaObject::invokeMethod(rx->dsp, "setSpectrumRateFps", Qt::QueuedConnection,
                                  Q_ARG(int, fps));
}

void AnanBackend::setPanRfGain(const QString& panId, int gainDb)
{
    const Receiver* const rx = receiverForPan(panId);
    if (!rx)
        return;
    const int adc = rx->adc;
    const int attenuation = -std::clamp(gainDb, -kMaxStepAttenuationDb, 0);
    if (adc == 1) {
        m_pendingParams.adc1AttenuationDb = attenuation;
    } else {
        m_pendingParams.adc0AttenuationDb = attenuation;
    }
    if (m_client) {
        QMetaObject::invokeMethod(m_client, "setStepAttenuationDb", Qt::QueuedConnection,
                                  Q_ARG(int, adc), Q_ARG(int, attenuation));
    }
    for (const Receiver& other : m_receivers) {
        if (other.open && other.adc == adc)
            emit panRfGainChanged(other.panId, -attenuation);
    }
    emit operatingStateChanged();
}

void AnanBackend::setPanAverage(const QString& panId, int average)
{
    if (const Receiver* rx = receiverForPan(panId))
        QMetaObject::invokeMethod(rx->dsp, "setSpectrumAverageMs", Qt::QueuedConnection,
                                  Q_ARG(int, std::max(0, average) * kMsPerAverageStep));
}

void AnanBackend::setPanWeightedAverage(const QString& panId, bool on)
{
    if (const Receiver* rx = receiverForPan(panId))
        QMetaObject::invokeMethod(rx->dsp, "setSpectrumLogAverage", Qt::QueuedConnection,
                                  Q_ARG(bool, on));
}

void AnanBackend::setPanPixelWidth(const QString& panId, int pixels)
{
    Receiver* const rx = receiverForPan(panId);
    if (!rx || pixels < 2)
        return;
    rx->panPoints = std::min(pixels, AnanPanAnalyzer::kMaxPoints);
    rx->pendingDspConfig.panPoints = rx->panPoints;
    QMetaObject::invokeMethod(rx->dsp, "setPanPoints", Qt::QueuedConnection,
                              Q_ARG(int, rx->panPoints));
}

void AnanBackend::setCwPitch(int hz)
{
    m_cwPitchHz = std::clamp(hz, 100, 6000);
    for (const Receiver& rx : m_receivers) {
        pushModeFilterShift(rx);
        emitSliceState(rx);
    }
}

void AnanBackend::setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    Q_UNUSED(operation);
    Q_UNUSED(completion);
    if (key)
        qWarning("AnanBackend::setKeying(true) called on a receive-only backend "
                 "(canTransmit=false) -- the engine TX guard should have refused this");
}

QString AnanBackend::persistDroopTables(const QMap<int, anan::DroopCorrectionTable>& tables)
{
    if (tables.isEmpty())
        return QStringLiteral("the request carried no valid correction table");
    if (m_radioSerial.isEmpty()) {
        return QStringLiteral("no radio identity yet -- the correction is live "
                              "for this session only");
    }
    return AnanDroopCalibrator::saveTables(
        RadioSettingsScope(QStringLiteral("anan"), m_radioSerial), tables);
}

QVariantMap AnanBackend::droopStatus() const
{
    QVariantList corrections;
    const auto& measured = m_droopCalibrator.measuredTables();
    for (const int rateKsps : defaultDroopRatesKsps()) {
        const auto it = measured.constFind(rateKsps);
        const bool isMeasured = it != measured.constEnd();
        const DroopCorrectionTable* table =
            isMeasured ? &it.value()
                       : (m_connected ? defaultDroopTableForRate(rateKsps) : nullptr);
        if (!table)
            continue;
        const auto [lo, hi] = std::minmax_element(table->begin(), table->end());
        corrections.append(QVariantMap{
            {QStringLiteral("rateKsps"), rateKsps},
            {QStringLiteral("minDb"), *lo},
            {QStringLiteral("maxDb"), *hi},
            {QStringLiteral("source"), isMeasured ? QStringLiteral("measured")
                                                  : QStringLiteral("default")}});
    }
    return {{QStringLiteral("running"), m_droopCalibrator.isRunning()},
            {QStringLiteral("rateIndex"), m_droopCalibrator.rateIndex()},
            {QStringLiteral("totalRates"), m_droopCalibrator.totalRates()},
            {QStringLiteral("hasResult"), m_droopCalibrator.hasResult()},
            {QStringLiteral("percent"), m_droopPercent},
            {QStringLiteral("message"), m_droopMessage},
            {QStringLiteral("corrections"), corrections}};
}

void AnanBackend::publishDroopStatus()
{
    emit extensionStatus(QStringLiteral("anan"), QStringLiteral("droop"), droopStatus());
}

QString AnanBackend::applyDroopTables(const QMap<int, DroopCorrectionTable>& tables)
{
    for (auto it = tables.constBegin(); it != tables.constEnd(); ++it) {
        for (const Receiver& rx : m_receivers) {
            QMetaObject::invokeMethod(rx.dsp, "setDroopCorrectionTable", Qt::QueuedConnection,
                Q_ARG(int, it.key()), Q_ARG(std::vector<float>,
                    std::vector<float>(it.value().begin(), it.value().end())));
        }
    }
    return persistDroopTables(tables);
}

void AnanBackend::invokeExtension(const QString& ns, const QString& verb,
                                  quint64 requestId, const QVariant& arg)
{
    if (ns == QLatin1String("anan") && verb == QLatin1String("frontend.set")) {
        const QVariantMap fields = arg.toMap();
        if (fields.contains(QStringLiteral("bandFiltersEnabled"))) {
            m_pendingParams.bandFiltersEnabled =
                fields.value(QStringLiteral("bandFiltersEnabled")).toBool();
            if (m_client) {
                QMetaObject::invokeMethod(m_client, "setBandFiltersEnabled",
                                          Qt::QueuedConnection,
                                          Q_ARG(bool, m_pendingParams.bandFiltersEnabled));
            }
        }
        if (fields.contains(QStringLiteral("speakerAmpMuted"))) {
            m_pendingParams.speakerAmpMuted =
                fields.value(QStringLiteral("speakerAmpMuted")).toBool();
            if (m_client) {
                QMetaObject::invokeMethod(m_client, "setSpeakerAmpMuted",
                                          Qt::QueuedConnection,
                                          Q_ARG(bool, m_pendingParams.speakerAmpMuted));
            }
        }
        if (requestId != 0) {
            emit extensionResult(requestId, QVariantMap{{QStringLiteral("ok"), true}});
        }
        return;
    }
    if (ns == QLatin1String("anan") && verb == QLatin1String("nb.get")) {
        if (requestId != 0) {
            QVariantList receivers;
            for (const Receiver& rx : m_receivers) {
                if (!rx.open)
                    continue;
                const AnanRxDsp::NoiseBlankerState applied = rx.dsp->noiseBlankerState();
                receivers.append(QVariantMap{
                    {QStringLiteral("ddc"), rx.route.ddc},
                    {QStringLiteral("panId"), rx.panId},
                    {QStringLiteral("on"), applied.on()},
                    {QStringLiteral("kind"), static_cast<int>(applied.kind)},
                    {QStringLiteral("level"), applied.level},
                    {QStringLiteral("fill"), static_cast<int>(applied.fill)},
                    {QStringLiteral("requestedOn"),
                     rx.nbKind != AetherSDR::NoiseBlankerKind::Off},
                    {QStringLiteral("requestedKind"), static_cast<int>(rx.nbKind)},
                    {QStringLiteral("requestedLevel"), rx.nbLevel},
                    {QStringLiteral("requestedFill"), static_cast<int>(rx.nbFill)},
                    {QStringLiteral("hasChain"), applied.hasChain},
                    {QStringLiteral("threshold"),
                     WdspChannel::noiseBlankerThresholdForLevel(applied.level)},
                });
            }
            emit extensionResult(requestId, QVariantMap{
                {QStringLiteral("receivers"), receivers},
            });
        }
        return;
    }
    if (ns == QLatin1String("anan") && verb.startsWith(QLatin1String("droop."))) {
        if (!capabilities().hostDroopCalibration || !m_connected || m_radioSerial.isEmpty()) {
            emit extensionError(requestId, QStringLiteral("connect an ANAN before calibrating"));
            return;
        }
        const QString action = verb.mid(6);
        if (action == QLatin1String("status")) {
            emit extensionResult(requestId, droopStatus());
            return;
        }
        if (action != QLatin1String("start") && action != QLatin1String("stop")
            && action != QLatin1String("apply") && action != QLatin1String("discard")) {
            emit extensionError(requestId, QStringLiteral("unknown droop calibration action"));
            return;
        }
        if (m_droopCalibrator.isRunning() && action != QLatin1String("stop")) {
            emit extensionError(requestId, QStringLiteral("a sweep is already running -- stop it first"));
            return;
        }
        QString failure;
        const QMetaObject::Connection errorConnection = connect(
            &m_droopCalibrator, &AnanDroopCalibrator::error, this,
            [&failure](const QString& reason) { failure = reason; });
        m_droopMessage.clear();
        if (action == QLatin1String("start")) {
            m_droopCalibrator.start();
        } else if (action == QLatin1String("stop")) {
            m_droopCalibrator.stop();
        } else if (action == QLatin1String("apply")) {
            m_droopCalibrator.applyResult();
        } else {
            m_droopCalibrator.clear();
            m_droopPercent = 0;
            m_droopMessage = QStringLiteral("Discarded — no sweep result staged.");
        }
        QObject::disconnect(errorConnection);
        publishDroopStatus();
        if (!failure.isEmpty()) {
            emit extensionError(requestId, failure);
        } else {
            emit extensionResult(requestId, droopStatus());
        }
        return;
    }
    if (requestId != 0) {
        emit extensionError(requestId, QStringLiteral("ANAN: unknown extension verb '%1.%2'")
                                           .arg(ns, verb));
    }
}

QString AnanBackend::levelMeterId(int receiver)
{
    return receiver == 0 ? QStringLiteral("SLC:LEVEL")
                         : QStringLiteral("SLC%1:LEVEL").arg(receiver);
}

void AnanBackend::defineLevelMeter(const Receiver& rx)
{
    MeterDef d;
    d.index = levelMeterIndex(rx.index);
    d.source = QStringLiteral("SLC");
    d.sourceIndex = rx.index;
    d.name = QStringLiteral("LEVEL");
    d.unit = QStringLiteral("dBm");
    d.low = -140.0;
    d.high = 0.0;
    d.description = rx.index == 0
        ? QStringLiteral("Receive signal level")
        : QStringLiteral("Receive signal level, RX%1").arg(rx.index + 1);
    emit meterDefined(d);
}

void AnanBackend::defineMeters()
{
    defineLevelMeter(rx1());

    MeterDef rail;
    rail.index = 2;
    rail.source = QStringLiteral("RAD");
    rail.name = QStringLiteral("+13.8A");
    rail.unit = QStringLiteral("Volts");
    rail.low = 0.0;
    rail.high = 16.0;
    rail.description = QStringLiteral("DC supply voltage");
    emit meterDefined(rail);

    for (std::size_t i = 1; i < m_receivers.size(); ++i) {
        if (m_receivers[i].open)
            defineLevelMeter(m_receivers[i]);
    }
}

IRadioBackend::LinkStats AnanBackend::linkStats() const
{
    LinkStats s;
    if (!m_connected || !m_linkCountersSeen)
        return s;
    s.reported = true;
    s.alive = m_linkCounters.rxBytes > m_lastSnapshotRxBytes;
    s.rxBytes = static_cast<qint64>(m_linkCounters.rxBytes);
    s.txBytes = static_cast<qint64>(m_linkCounters.txBytes);
    s.rxPackets = m_linkCounters.rxPackets;
    s.rxPacketsLost = m_linkCounters.drops;
    s.localEndpoint = m_linkCounters.localEndpoint;
    return s;
}

void AnanBackend::onLinkCounters(const P2Client::LinkCounters& counters)
{
    if (counters.rxBytes < m_linkCounters.rxBytes)
        m_linkCountersSeen = false;
    m_lastSnapshotRxBytes = m_linkCountersSeen ? m_linkCounters.rxBytes : 0;
    m_linkCounters = counters;
    m_linkCountersSeen = true;
    emit linkStatsUpdated(linkStats());
}

void AnanBackend::onDspMeter(int receiver, float dbfs)
{
    Receiver& rx = m_receivers[static_cast<std::size_t>(receiver)];
    if (!rx.open)
        return;
    const double dbm = static_cast<double>(dbfs) + kSMeterDbmOffset
                       + attenuationDbForAdc(rx.adc);
    if (const auto out = rx.sMeter.feed(dbm))
        emit meterUpdate(levelMeterId(rx.index), *out);
}

void AnanBackend::onSupplyRailCounts(int counts)
{
    if (!m_supplyRailClock.isValid())
        m_supplyRailClock.start();
    onSupplyRailCountsAt(counts, m_supplyRailClock.elapsed());
}

void AnanBackend::onSupplyRailCountsAt(int counts, qint64 nowMs)
{
    if (counts < 0 || counts > 4095)
        return;
    m_supplyRailCountSum += counts;
    ++m_supplyRailSamples;
    if (m_supplyRailWindowStartMs < 0)
        m_supplyRailWindowStartMs = nowMs;
    if (nowMs - m_supplyRailWindowStartMs < kSupplyRailWindowMs)
        return;
    const double meanCounts =
        static_cast<double>(m_supplyRailCountSum) / m_supplyRailSamples;
    m_supplyRailCountSum = 0;
    m_supplyRailSamples = 0;
    m_supplyRailWindowStartMs = nowMs;
    emit meterUpdate(QStringLiteral("RAD:+13.8A"), meanCounts * kSupplyRailVoltsPerCount);
}

void AnanBackend::resetSupplyRailWindow()
{
    m_supplyRailWindowStartMs = -1;
    m_supplyRailCountSum = 0;
    m_supplyRailSamples = 0;
}

void AnanBackend::emitSliceState()
{
    for (const Receiver& rx : m_receivers)
        emitSliceState(rx);
}

void AnanBackend::emitSliceState(const Receiver& rx)
{
    if (!rx.open)
        return;
    SliceDelta d;
    d.frequency = rx.freqHz / 1.0e6;
    d.mode = rx.mode;
    d.modeList = publishedModeStrings();
    d.filterLow = rx.filterLowHz;
    d.filterHigh = rx.filterHighHz;
    d.active = rx.index == m_activeReceiver;
    d.nb = rx.nbKind != AetherSDR::NoiseBlankerKind::Off;
    d.nbKind = rx.nbKind;
    d.nbLevel = rx.nbLevel;
    d.nbFill = rx.nbFill;
    d.nr = rx.nrEnabled;
    d.nrLevel = rx.nrLevel;
    d.ritOn = rx.ritEnabled;
    d.ritFreq = rx.ritOffsetHz;
    d.agcMode = agcModeName(rx.agcMode);
    d.agcThreshold = rx.agcThreshold;
    d.agcOffLevel = rx.agcOffLevel;
    d.audioGain = rx.audioGainPercent;
    d.audioMute = rx.audioMuted;
    d.panId = rx.panId;
    emit sliceChanged(rx.index, d);
}

void AnanBackend::emitPanState()
{
    for (const Receiver& rx : m_receivers)
        emitPanState(rx);
}

void AnanBackend::emitPanState(const Receiver& rx)
{
    if (!rx.open)
        return;
    const double sampleRateHz = static_cast<double>(rx.pendingDspConfig.inputSampleRateHz > 0
        ? rx.pendingDspConfig.inputSampleRateHz : 48000);
    if (&rx == &rx1()) {
        m_droopCalibrator.setLandedRate(static_cast<int>(sampleRateHz / 1000.0));
    }
    emit panCenterBandwidthChanged(rx.panId, rx.freqHz / 1.0e6, sampleRateHz / 1.0e6);
}

void AnanBackend::emitPanLimits(const Receiver& rx)
{
    if (!rx.open)
        return;
    emit panBandwidthLimitsChanged(rx.panId,
                                  kDdc0RatesKsps.front() * 1000.0 / 1.0e6,
                                  kDdc0RatesKsps.back() * 1000.0 / 1.0e6);
    emit panRfGainInfoChanged(rx.panId, -kMaxStepAttenuationDb, 0, 1);
    emit panRfGainChanged(rx.panId, -attenuationDbForAdc(rx.adc));
}

bool AnanBackend::createPanadapter()
{
    const auto closed = std::find_if(m_receivers.begin(), m_receivers.end(),
                                     [](const Receiver& rx) { return !rx.open; });
    if (closed == m_receivers.end() || !m_connected || rebuildingChain()) {
        return false;
    }
    openReceiver(*closed);
    return true;
}

ReceiveDispatch AnanBackend::requestPanLifecycle(const PanLifecycleRequest& request,
                                                 const PanLifecycleCompletion& completion,
                                                 const RadioControlFence& current)
{
    const bool closedRoute = std::any_of(m_receivers.begin(), m_receivers.end(),
                                         [](const Receiver& rx) { return !rx.open; });
    if (request.action == PanLifecycleAction::Create && rebuildingChain() && m_connected
        && closedRoute && !m_heldPanCreate.current && current && current()) {
        m_heldPanCreate = {current, completion};
        qCInfo(lcAnan) << "ANAN: Add Panadapter held until the receiver chain rebuild ends";
        return ReceiveDispatch::Dispatched;
    }
    return IRadioBackend::requestPanLifecycle(request, completion, current);
}

void AnanBackend::openHeldPanadapter()
{
    const HeldPanCreate held = std::exchange(m_heldPanCreate, {});
    if (!held.current) {
        return;
    }
    if (held.current() && createPanadapter()) {
        return;
    }
    const QString reason = QStringLiteral("ANAN: the held Add Panadapter could not open RX2");
    qCInfo(lcAnan).noquote() << reason;
    if (held.completion) {
        held.completion({{RadioControlReply::Kind::Failed, 1, reason}, {}, {}});
    }
}

void AnanBackend::resumeAfterRebuild()
{
    if (rebuildingChain())
        return;
    openHeldPanadapter();
    retryPendingRateChange();
}

bool AnanBackend::removePanadapter(const QString& panId)
{
    Receiver* const rx = receiverForPan(panId);
    if (!rx)
        return false;
    if (rx == &rx1()) {
        qCWarning(lcAnan) << "ANAN: RX1's panadapter stays open; close RX2's instead";
        return false;
    }
    closeReceiver(*rx);
    return true;
}

void AnanBackend::setActiveSlice(int sliceId)
{
    Receiver* const rx = receiverForSlice(sliceId);
    if (!rx || rx->index == m_activeReceiver)
        return;
    const int previous = m_activeReceiver;
    m_activeReceiver = rx->index;
    emitSliceState(m_receivers[static_cast<std::size_t>(previous)]);
    emitSliceState(*rx);
}

void AnanBackend::openReceiver(Receiver& rx)
{
    const Receiver& first = rx1();
    if (rx.freqHz <= 0.0) {
        rx.freqHz = first.freqHz;
        rx.mode = first.mode;
        rx.filterLowHz = first.filterLowHz;
        rx.filterHighHz = first.filterHighHz;
        rx.rateKsps = first.rateKsps;
    }
    rx.open = true;
    rx.reopenFailed = false;
    rx.tuneDirty = false;
    rx.sMeter.reset();
    prepareDspConfig(rx);
    m_speakerMix.setInputActive(rx.index, true);

    emitPanState(rx);
    emitSliceState(rx);
    emitPanLimits(rx);
    defineLevelMeter(rx);

    m_openingReceiver = rx.index;
    rx.openBuild = ++m_nextOpenBuild;
    startDspBuild(rx, rx.openBuild, &AnanBackend::finishReceiverOpen);
    pushModeFilterShift(rx);
    emit operatingStateChanged();
}

void AnanBackend::finishReceiverOpen(int index, quint64 build, bool ok, const QString& error)
{
    Receiver& rx = m_receivers[static_cast<std::size_t>(index)];
    if (!rx.open || rx.openBuild != build)
        return;
    rx.openBuild = 0;
    if (!ok) {
        qCWarning(lcAnan).noquote() << QStringLiteral("ANAN: RX%1 could not be opened -- %2")
                                           .arg(rx.index + 1).arg(error);
        emit sliceLifecycleFailed(QStringLiteral("create"), rx.index, error);
        closeReceiver(rx);
        return;
    }
    m_openingReceiver = -1;
    sendActiveDdcs(&rx);
    resumeAfterRebuild();
}

void AnanBackend::closeReceiver(Receiver& rx)
{
    rx.open = false;
    rx.tuneDirty = false;
    rx.openBuild = 0;
    if (m_pendingBandwidthKsps != 0 && m_pendingBandwidthReceiver == rx.index)
        m_pendingBandwidthKsps = 0;
    m_speakerMix.setInputActive(rx.index, false);
    sendActiveDdcs();

    if (m_activeReceiver == rx.index) {
        m_activeReceiver = rx1().index;
        emitSliceState(rx1());
    }
    emit meterRemoved(levelMeterIndex(rx.index));
    emit sliceRemoved(rx.index);
    emit panRemoved(rx.panId);

    if (m_openingReceiver == rx.index) {
        m_openingReceiver = -1;
        resumeAfterRebuild();
    }
    emit operatingStateChanged();
}

void AnanBackend::sendActiveDdcs(const Receiver* opened)
{
    const auto send = [this](const Receiver* opened) {
        if (!m_connected || !m_client) {
            return;
        }
        const std::vector<DdcConfig> ddcs = sessionParams().activeDdcs;
        const int ddc = opened ? opened->route.ddc : -1;
        const double hz = opened ? opened->freqHz : 0.0;
        QMetaObject::invokeMethod(m_client, [client = m_client, ddcs, ddc, hz] {
            if (client->setActiveDdcsLive(ddcs) && ddc >= 0) {
                client->setDdcFrequencyHz(ddc, hz);
            }
        }, Qt::QueuedConnection);
    };
    send(opened);
    for (const int delayMs : kRateChangeResendMs) {
        QTimer::singleShot(delayMs, this, [send] { send(nullptr); });
    }
}

void AnanBackend::resetSpeakerResamplers()
{
    m_speakerResampleL.reset();
    m_speakerResampleR.reset();
    m_speakerOutL.clear();
    m_speakerOutR.clear();
    if (!m_speakerAudioEnabled) {
        return;
    }
    const int src = rx1().pendingDspConfig.audioSampleRateHz;
    if (src <= 0 || src == kSpeakerSampleRateHz) {
        return;
    }
    m_speakerResampleL = std::make_unique<Resampler>(static_cast<double>(src),
                                                     static_cast<double>(kSpeakerSampleRateHz));
    m_speakerResampleR = std::make_unique<Resampler>(static_cast<double>(src),
                                                     static_cast<double>(kSpeakerSampleRateHz));
}

void AnanBackend::sendSpeakerAudioToRadio(const QByteArray& stereoFloat)
{
    if (!m_speakerAudioEnabled || m_client == nullptr) {
        return;
    }
    const std::size_t frames =
        static_cast<std::size_t>(stereoFloat.size()) / (2 * sizeof(float));
    if (frames == 0) {
        return;
    }
    const auto* in = reinterpret_cast<const float*>(stereoFloat.constData());

    m_speakerSrcL.resize(frames);
    m_speakerSrcR.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        m_speakerSrcL[i] = in[i * 2];
        m_speakerSrcR[i] = in[i * 2 + 1];
    }

    const float* outL = m_speakerSrcL.data();
    const float* outR = m_speakerSrcR.data();
    std::size_t outFrames = frames;
    if (m_speakerResampleL && m_speakerResampleR) {
        const int nL = m_speakerResampleL->process(m_speakerSrcL.data(),
                                                   static_cast<int>(frames), m_speakerOutL);
        const int nR = m_speakerResampleR->process(m_speakerSrcR.data(),
                                                   static_cast<int>(frames), m_speakerOutR);
        const int n = std::min(nL, nR);
        if (n <= 0) {
            return;
        }
        outFrames = static_cast<std::size_t>(n);
        outL = reinterpret_cast<const float*>(m_speakerOutL.constData());
        outR = reinterpret_cast<const float*>(m_speakerOutR.constData());
    }

    const float lineout = m_lineoutMuted ? 0.0f
                                         : sliceAudioAmplitude(m_lineoutGainPercent);

    m_speakerInterleaved.resize(outFrames * 2);
    for (std::size_t i = 0; i < outFrames; ++i) {
        m_speakerInterleaved[i * 2] = sliceAudioToInt16(outL[i] * lineout);
        m_speakerInterleaved[i * 2 + 1] = sliceAudioToInt16(outR[i] * lineout);
    }

    QMetaObject::invokeMethod(m_client, "enqueueSpeakerAudio", Qt::QueuedConnection,
        Q_ARG(QByteArray, QByteArray(reinterpret_cast<const char*>(m_speakerInterleaved.data()),
                                     static_cast<qsizetype>(outFrames * 2 * sizeof(qint16)))));
}

void AnanBackend::scheduleTuneApply()
{
    if (!m_tuneThrottleTimer->isActive()) {
        applyTuneToRadioAndPan();
        m_tuneThrottleTimer->start(kTuneThrottleMs);
    } else {
        m_tunePendingApply = true;
    }
}

void AnanBackend::applyTuneToRadioAndPan()
{
    for (Receiver& rx : m_receivers) {
        if (!rx.tuneDirty)
            continue;
        rx.tuneDirty = false;
        if (m_client && m_connected) {
            const int ddc = rx.route.ddc;
            const double hz = rx.freqHz;
            QMetaObject::invokeMethod(m_client,
                                      [this, ddc, hz]() { m_client->setDdcFrequencyHz(ddc, hz); },
                                      Qt::QueuedConnection);
        }
        emitPanState(rx);
    }
    emit operatingStateChanged();
}

}
