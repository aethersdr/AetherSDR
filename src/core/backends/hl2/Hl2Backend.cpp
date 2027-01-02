#include "core/backends/hl2/Hl2Backend.h"
#include "core/AppActivity.h"
#include "core/backends/WdspNoiseBlanker.h"
#include "core/backends/hl2/Hl2Bands.h"
#include "core/backends/hl2/Hl2ModeVocabulary.h"

#include <QJsonArray>
#include <QJsonObject>

#include <cmath>
#include <limits>

#include "core/backends/hl2/Hl2RxDsp.h"
#include "core/dsp/WdspProcessTally.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/backends/hl2/Hl2AdcPairing.h"
#include "core/backends/hl2/Hl2BandMemoryPolicy.h"
#include "core/backends/hl2/Hl2BandscopeHeadroom.h"
#include "core/backends/hl2/Hl2OverloadPolicy.h"
#include "core/backends/hl2/Hl2DspSetupPolicy.h"
#include "core/backends/hl2/Hl2GainSplit.h"
#include "core/backends/hl2/Hl2RxGainDuringTx.h"
#include "core/backends/hl2/Hl2TxLevelPolicy.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/MetisProtocol.h"

#include "core/AutomationBridgeSettings.h"
#include "core/HostTransmitPolicy.h"
#include "core/LogManager.h"
#include "core/AppSettings.h"
#include "core/MemoryFieldValues.h"
#include "core/RadioSettingsScope.h"
#include "core/backends/hl2/Hl2FreqCal.h"
#include "core/backends/hl2/Hl2LevelCal.h"
#include "core/backends/hl2/Hl2Settings.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QEvent>
#include <QHostAddress>
#include <QLoggingCategory>
#include <QPointer>
#include <QScopeGuard>
#include <QThread>

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

static_assert(AetherSDR::hl2::Hl2TxDsp::kDefaultAlcTargetPeak == 0.95,
              "Hl2Backend.h seeds m_alcTargetPeak with this value — keep them equal");

namespace AetherSDR::hl2 {

struct Hl2Backend::PendingConnect {
    MetisClient::Params mp;
    Hl2RxDsp::Config dc;
    Hl2TxDsp::Config tc;
    int actualNumRx = 0;
    quint64 generation = 0;
    QElapsedTimer clock;
    bool finishSignalled = false;
};

struct Hl2Backend::DspSetupResult {
    std::vector<bool> rxOk;
    std::vector<int> rxChannelId;
    std::vector<std::string> rxErr;
    bool txOk = false;
    std::string txErr;
    bool txSkipped = false;
};

namespace {

SampleRate sampleRateEnum(int hz) noexcept
{
    switch (hz) {
    case 96000:  return SampleRate::R96k;
    case 192000: return SampleRate::R192k;
    case 384000: return SampleRate::R384k;
    default:     return SampleRate::R48k;
    }
}

constexpr int kHl2RatedOutputWatts = 5;

int maxIqSampleRateHz() noexcept
{
    constexpr int kLowBandwidthCeilingHz = 96000;
    if (!Hl2Settings::lowBandwidth())
        return kIqSampleRatesHz[std::size(kIqSampleRatesHz) - 1];
    return kLowBandwidthCeilingHz;
}

int nearestIqSampleRateHz(double requestedHz) noexcept
{
    if (!(requestedHz > 0.0))
        return kIqSampleRatesHz[0];

    const int ceiling = maxIqSampleRateHz();
    int best = kIqSampleRatesHz[0];
    double bestDistance = std::numeric_limits<double>::infinity();
    for (const int rate : kIqSampleRatesHz) {
        if (rate > ceiling)
            break;
        const double distance =
            std::abs(std::log(requestedHz / static_cast<double>(rate)));
        if (distance < bestDistance) {
            bestDistance = distance;
            best = rate;
        }
    }
    return best;
}

int wdspAgcMode(const QString& mode) noexcept
{
    const QString m = mode.trimmed().toLower();
    if (m == QLatin1String("off"))   return 0;
    if (m == QLatin1String("slow"))  return 2;
    if (m == QLatin1String("fast"))  return 4;
    return 3;
}

WdspChannel::Mode modeFromString(const QString& mode) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("LSB"))  return WdspChannel::Mode::Lsb;
    if (u == QLatin1String("USB"))  return WdspChannel::Mode::Usb;
    if (u == QLatin1String("DSB"))  return WdspChannel::Mode::Dsb;
    if (u == QLatin1String("CWL"))  return WdspChannel::Mode::Cwl;
    if (u == QLatin1String("CWU") || u == QLatin1String("CW"))
        return WdspChannel::Mode::Cwu;
    if (u == QLatin1String("FM") || u == QLatin1String("NFM"))
        return WdspChannel::Mode::Fm;
    if (u == QLatin1String("AM"))   return WdspChannel::Mode::Am;
    if (u == QLatin1String("DIGU")) return WdspChannel::Mode::Digu;
    if (u == QLatin1String("DIGL") || u == QLatin1String("RTTY"))
        return WdspChannel::Mode::Digl;
    if (u == QLatin1String("SAM"))  return WdspChannel::Mode::Sam;
    if (u == QLatin1String("DRM"))  return WdspChannel::Mode::Drm;
    if (u == QLatin1String("WBFM") || u == QLatin1String("WFM")) return WdspChannel::Mode::Wbfm;
    return WdspChannel::Mode::Usb;
}

bool isDigitalDataMode(const QString& mode) noexcept
{
    return mode.compare(QLatin1String("DIGU"), Qt::CaseInsensitive) == 0
           || mode.compare(QLatin1String("DIGL"), Qt::CaseInsensitive) == 0;
}

bool isRttyMode(const QString& mode) noexcept
{
    return mode.compare(QLatin1String("RTTY"), Qt::CaseInsensitive) == 0;
}

// RTTY cuts are measured from the dial, which is the mark; space is `shiftHz`
// below it. 115 Hz outside each tone, as a FLEX-8400 reports for 170 Hz.
std::pair<int, int> rttyPassbandHz(int shiftHz) noexcept
{
    return {-shiftHz - 115, 115};
}

// The passband covers both tones with this much to spare (capabilities()).
constexpr int kRttyToneMarginHz = 50;
constexpr int kDefaultRttyShiftHz = 170;

bool isKnownAgcModeString(const QString& mode) noexcept
{
    const QString m = mode.trimmed().toLower();
    return m == QLatin1String("off") || m == QLatin1String("slow")
           || m == QLatin1String("med") || m == QLatin1String("fast");
}

std::pair<int, int> defaultPassbandForMode(const QString& mode) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("USB"))  return {100, 2900};
    if (u == QLatin1String("LSB"))  return {-2900, -100};
    if (u == QLatin1String("DIGU")) return {150, 3000};
    if (u == QLatin1String("DIGL")) return {-3000, -150};
    if (u == QLatin1String("RTTY")) return rttyPassbandHz(kDefaultRttyShiftHz);
    if (u == QLatin1String("CWU") || u == QLatin1String("CW")
        || u == QLatin1String("CWL")) return {-250, 250};
    if (u == QLatin1String("AM") || u == QLatin1String("SAM")) return {-4000, 4000};
    if (u == QLatin1String("DSB")) return {-3000, 3000};
    if (u == QLatin1String("FM") || u == QLatin1String("NFM")) return {-8000, 8000};
    if (u == QLatin1String("WBFM") || u == QLatin1String("WFM")) return {-40000, 40000};
    if (u == QLatin1String("DRM")) return {-5000, 5000};
    return {150, 3000};
}

constexpr double kTuningMinHz = 100'000.0;
constexpr double kTuningMaxHz = 38'400'000.0;

// The transmit power table capabilities() declares; the drive ceiling reads the
// same one to turn watts into drive percent (percent of this figure).
QVector<TxPowerBand> hl2TxPowerBands()
{
    return {TxPowerBand{kTuningMinHz, kTuningMaxHz, static_cast<double>(kHl2RatedOutputWatts)}};
}

[[nodiscard]] bool restorableRfHz(double hz) noexcept
{
    return hz >= kTuningMinHz && hz <= kTuningMaxHz;
}

[[nodiscard]] double tunablePanCenterHz(double hz) noexcept
{
    return std::clamp(hz, kTuningMinHz, kTuningMaxHz);
}

[[nodiscard]] bool restorablePassband(double lowHz, double highHz, bool cw) noexcept
{
    return lowHz < highHz && lowHz >= -12'000.0 && highHz <= 12'000.0
        && (!cw || (lowHz < 0.0 && highHz > 0.0));
}

double cwBfoOffsetHz(const QString& mode, int pitchHz) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("CWU") || u == QLatin1String("CW"))
        return static_cast<double>(pitchHz);
    if (u == QLatin1String("CWL"))
        return -static_cast<double>(pitchHz);
    return 0.0;
}

// CW and RTTY cuts are measured from a marker inside the passband.
bool passbandSpansDial(const QString& mode, int pitchHz) noexcept
{
    return cwBfoOffsetHz(mode, pitchHz) != 0.0 || isRttyMode(mode);
}

std::pair<int, int> defaultTxPassbandForMode(const QString& mode) noexcept
{
    const QByteArray utf8 = mode.toUtf8();
    return AetherSDR::hl2::defaultTxPassbandForModeName(
        std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())));
}

QByteArray floatBytes(const std::vector<float>& v)
{
    return {reinterpret_cast<const char*>(v.data()),
            static_cast<qsizetype>(v.size() * sizeof(float))};
}

QVariantMap notConfiguredTxChain()
{
    return {{QStringLiteral("chain"), QStringLiteral("hl2-tx")},
            {QStringLiteral("level"), QStringLiteral("not-configured")}};
}

}

Hl2Backend::Hl2Backend(QObject* parent) : IRadioBackend(parent)
{
    installDefaultAutoGainLaw();

    m_metis = new MetisClient(nullptr);
    m_txDsp = new Hl2TxDsp(nullptr);
    m_codecMicResampler = std::make_unique<hl2::CodecMicResampler>();
    m_ids.reset(1);
    m_rx.assign(1, Receiver{});

    const bool automation = qEnvironmentVariableIsSet("AETHER_AUTOMATION");
    const bool automationAllowsTx = AutomationBridgeSettings::launchTxAllowed();
    m_txAllowed = hostOffersTransmit() && (!automation || automationAllowsTx);
    if (m_txAllowed) {
        m_metis->enableTransmit(true);
        qInfo() << "Hl2Backend: transmit available"
                << (automation ? "(automation, ALLOW_TX)" : "(interactive)");
    } else if (!hostOffersTransmit()) {
        qInfo() << "Hl2Backend: receive only — this host has no HL2 transmit path";
    } else {
        qInfo() << "Hl2Backend: transmit BLOCKED — automation bridge active "
                   "without AETHER_AUTOMATION_ALLOW_TX, or with AETHER_AUTOMATION_NO_TX";
    }

    m_ioThread = new QThread(this);
    m_ioThread->setObjectName(QStringLiteral("hl2-io"));
    m_metis->moveToThread(m_ioThread);
    m_txDsp->moveToThread(m_ioThread);
    qRegisterMetaType<Hl2PureSignalStatus>("AetherSDR::hl2::Hl2PureSignalStatus");
    m_pureSignal = new Hl2PureSignal(m_txDsp);
    m_pureSignal->setTxGainSink([metis = m_metis](int db) { metis->setPureSignalTxGainDb(db); });
    m_pureSignal->moveToThread(m_ioThread);
    connect(m_pureSignal, &Hl2PureSignal::statusChanged, this,
            [this](const Hl2PureSignalStatus& s) {
        if (s.generation != m_psGeneration) {
            return;
        }
        m_psStatus = s;
        if (m_connected) {
            emit extensionStatus(QStringLiteral("hl2"), QStringLiteral("puresignal"),
                                 pureSignalFields());
        }
    }, Qt::QueuedConnection);
    connect(m_pureSignal, &Hl2PureSignal::feedbackWindow, this,
            &Hl2Backend::onPureSignalFeedbackWindow, Qt::QueuedConnection);
    AetherSDR::startStreamThread(m_ioThread);
    QMetaObject::invokeMethod(m_metis, "setCwEdgeLeadMs", Qt::QueuedConnection,
                              Q_ARG(int, Hl2Settings::cwEdgeLeadMs()));

    m_dspBuildThread = new QThread(this);
    m_dspBuildThread->setObjectName(QStringLiteral("hl2-dsp-build"));
    m_dspBuildContext = new QObject();
    m_dspBuildContext->moveToThread(m_dspBuildThread);
    AetherSDR::startStreamThread(m_dspBuildThread);

    m_unkeyUnmuteTimer = new QTimer(this);
    m_unkeyUnmuteTimer->setSingleShot(true);
    connect(m_unkeyUnmuteTimer, &QTimer::timeout, this, [this] {
        if ((m_keyed || m_radioPtt) && !m_txMonitor) {
            return;
        }
        applyRxAudioMute(false);
    });

    m_txTailTimer = new QTimer(this);
    m_txTailTimer->setSingleShot(true);
    connect(m_txTailTimer, &QTimer::timeout, this, &Hl2Backend::finishTxTail);

    m_cwHangTimer = new QTimer(this);
    m_cwHangTimer->setSingleShot(true);
    connect(m_cwHangTimer, &QTimer::timeout, this, [this] {
        if (!m_cwAutoKeyed) {
            return;
        }
        if (m_metis) {
            const auto onAir = m_metis->cwScheduledUpOnAir();
            const auto due = onAir + std::chrono::milliseconds(m_cwHangDelayMs);
            const auto now = std::chrono::steady_clock::now();
            if (onAir != std::chrono::steady_clock::time_point{} && due > now) {
                m_cwHangTimer->start(static_cast<int>(
                    std::chrono::ceil<std::chrono::milliseconds>(due - now).count()));
                return;
            }
        }
        m_cwAutoKeyed = false;
        const TxCoordinator::Completion completion = std::exchange(m_cwHangCompletion, {});
        applyKeying(false, m_cwHangOperation, completion, true);
    });

    connect(m_metis, &MetisClient::codecMicReady, this, &Hl2Backend::onCodecMic);

    connect(m_metis, &MetisClient::iqBlocksReady, this,
            [this](const std::vector<std::vector<std::complex<float>>>& blocks) {
        const std::size_t n = std::min(blocks.size(), m_ioDsps.size());
        for (std::size_t i = 0; i < n; ++i) {
            if (m_ioDsps[i])
                m_ioDsps[i]->processIqBlock(blocks[i]);
        }
        if (blocks.size() >= 4 && m_pureSignal) {
            m_pureSignal->feed(blocks[3], blocks[2],
                               {m_metis->adcOverloadReports(), m_metis->telemetry().ptt});
        }
    }, Qt::DirectConnection);

    connect(m_metis, &MetisClient::rxSequenceGap, this, [this](quint32) {
        for (auto* dsp : m_ioDsps) {
            if (dsp) {
                dsp->onSequenceGap();
            }
        }
    }, Qt::DirectConnection);

    connect(m_metis, &MetisClient::linkUp, this, [this] {
        m_connected = true;
        m_ceilingAnnouncer.seed(receiverCeiling());
        m_link = LinkStats{};
        m_linkRxPacketsAtLastTick = 0;
        m_rxPacketsAtLastAdvance = 0;
        m_rxAdvanceClock.restart();
        resetBandscopeMirrors();
        m_linkStatsTimer->start();
        emit connected();
        emitAllPanState();
        pushInitialState();
        emitAllSliceState(true);
        defineMeters();
        emit extensionStatus(QStringLiteral("hl2"), QStringLiteral("txprocessing"),
                             txProcessingFields());
        replayRestoredSession();
        refreshPureSignalAvailability();
        restorePureSignalEnabled();
        syncPureSignalMeasure();
        applyIoBoardFrequency();
        publishWideState();
        if (m_autoRfGainWanted && !m_autoRfGainEnabled) {
            setAutoRfGain(true);
        } else {
            applyBandscopeForAutoGain();
        }
    });
    connect(m_metis, &MetisClient::radioPttChanged, this, &Hl2Backend::onRadioPttChanged);
    connect(m_metis, &MetisClient::txRouteRefused, this, &Hl2Backend::onMetisTxRouteRefused);
    connect(m_metis, &MetisClient::cwOverRefused, this, [this] {
        emit transmitFailed(tr("CW keying fell too far behind"));
    });
    connect(m_metis, &MetisClient::linkDown, this, [this] {
        ++m_swrPublicationEpoch;
        onRadioPttChanged(false);
        m_havePaTemp = false;
        m_paTempC = 0.0;
        if (m_lastFrontEndOverload != AetherSDR::FrontEndOverload {}) {
            m_lastFrontEndOverload = {};
            emit frontEndOverloadChanged(m_lastFrontEndOverload);
        }
        if (m_connected) {
            m_connected = false;
            m_ceilingAnnouncer.reset();
            m_linkStatsTimer->stop();
            resetIoBoardSchedule();
            resetBandscopeMirrors();
            refreshPureSignalAvailability();
            emit extensionStatus(QStringLiteral("hl2"), QStringLiteral("puresignal"),
                                 pureSignalFields());
            m_iqTapUis.clear();
            emit disconnected();
        }
    });
    connect(m_metis, &MetisClient::connectFailed, this, [this](const QString& reason) {
        invalidateTxDspConfiguration();
        QMetaObject::invokeMethod(m_metis, "stop", Qt::QueuedConnection);
        m_connected = false;
        m_ceilingAnnouncer.reset();
        m_linkStatsTimer->stop();
        resetIoBoardSchedule();
        resetBandscopeMirrors();
        refreshPureSignalAvailability();
        emit connectionError(QStringLiteral("Hermes-Lite 2: %1").arg(reason));
    });

    connect(m_txDsp, &Hl2TxDsp::iqReady, m_metis,
            [this](const std::vector<std::complex<float>>& iq, const TxCoordinator::Context& context) {
        m_metis->queueTxIq(iq, context);
    });
    connect(m_txDsp, &Hl2TxDsp::micPeak, this,
            [this](float dbfs) {
        emit meterUpdate(QStringLiteral("TX:MICPEAK"), dbfs);
        if (m_keyed)
            m_txMicPeakMaxDbfs = std::max(m_txMicPeakMaxDbfs, dbfs);
    });
    connect(m_txDsp, &Hl2TxDsp::alcPeak, this, [this](float dbfs) {
        m_alcPeakDbfs = dbfs;
        emit meterUpdate(QStringLiteral("TX:ALC"), dbfs);
    });
    connect(m_txDsp, &Hl2TxDsp::filterLevels, this, [this](float in, float out) {
        emit meterUpdate(QStringLiteral("TX:SC_FILT_1"), in);
        emit meterUpdate(QStringLiteral("TX:SC_FILT_2"), out);
    });
    connect(m_txDsp, &Hl2TxDsp::radioHeldFunctionsChanged, this,
            &IRadioBackend::txRadioHeldFunctionsChanged);
    connect(m_txDsp, &Hl2TxDsp::alcGain, this, [this](float db) {
        m_alcGainDb = db;
        emit meterUpdate(QStringLiteral("TX:ALCGAIN"), db);
    });
    connect(m_txDsp, &Hl2TxDsp::eqPeak, this, [this](float dbfs) {
        emit meterUpdate(QStringLiteral("TX:EQPEAK"), dbfs);
    });
    connect(m_txDsp, &Hl2TxDsp::levelerGain, this, [this](float db) {
        emit meterUpdate(QStringLiteral("TX:LEVELERGAIN"), db);
    });
    connect(m_txDsp, &Hl2TxDsp::cfcGain, this, [this](float db) {
        emit meterUpdate(QStringLiteral("TX:CFCGAIN"), db);
    });
    connect(m_txDsp, &Hl2TxDsp::compression, this, [this](float db) {
        emit meterUpdate(QStringLiteral("TX:COMPPEAK"), db);
    });
    connect(m_txDsp, &Hl2TxDsp::micGainChanged, this,
            [this](double linear) { m_appliedMicGainLinear = linear; });

    connect(m_metis, &MetisClient::telemetryUpdated, this,
            [this](const Hl2Telemetry& t) { publishTelemetry(t); });

    auto* pollStateTimer = new QTimer(this);
    pollStateTimer->setInterval(kTelemetryPollStateIntervalMs);
    connect(pollStateTimer, &QTimer::timeout, this, &Hl2Backend::updateTelemetryPollState);
    pollStateTimer->start();
    connect(m_metis, &MetisClient::dropsUpdated, this,
            [this](quint64 drops) { m_drops = drops; });
    connect(m_metis, &MetisClient::linkCountersUpdated, this,
            [this](const MetisClient::LinkCounters& c) {
        m_link.rxBytes = static_cast<qint64>(c.rxBytes);
        m_link.txBytes = static_cast<qint64>(c.txBytes);
        if (c.rxPackets != m_rxPacketsAtLastAdvance) {
            m_rxPacketsAtLastAdvance = c.rxPackets;
            m_rxAdvanceClock.restart();
        }
        m_link.rxPackets = c.rxPackets;
        m_link.rxPacketsLost = c.drops;
        m_link.rttMs = -1;
        m_link.gapMs = c.meanGapMs;
        m_link.gapMaxMs = c.maxGapMs;
        m_link.jitterMs = (c.maxGapMs >= 0 && c.meanGapMs >= 0)
                              ? c.maxGapMs - c.meanGapMs
                              : -1;
        m_link.localEndpoint = c.localEndpoint;
        m_bandscopeEnabled = c.bandscopeEnabled;
        m_ep4Packets = c.ep4Packets;
        m_ep4Drops = c.ep4Drops;
        m_ep4Rewinds = c.ep4Rewinds;
        m_ep4Blocks = c.bandscopeBlocks;
        m_ep4Timeouts = c.bandscopeTimeouts;
        m_silenceRecoveryAttempts = c.silenceRecoveryAttempts;
        m_silenceRecoveriesCompleted = c.silenceRecoveriesCompleted;
    });

    connect(m_metis, &MetisClient::bandscopeBlockReady, this,
            [this](const AetherSDR::hl2::Ep4Stats& block) {
        m_bandscopeBlock = block;
        m_bandscopeBlockClock.restart();
    });

    connect(m_metis, &MetisClient::bandscopeFrameReady, this,
            [this](const QList<float>& samples) {
        const quint64 id = m_bandscopeFrameRequest;
        m_bandscopeFrameRequest = 0;
        if (id == 0)
            return;
        emit extensionResult(id, QVariantMap{
            {QStringLiteral("samples"), QVariant::fromValue(samples)},
            {QStringLiteral("sampleRateHz"), AetherSDR::hl2::kAdcSampleRateHz},
            {QStringLiteral("calibrated"), false},
        });
    });
    connect(m_metis, &MetisClient::bandscopeFrameFailed, this,
            [this](const QString& reason) {
        const quint64 id = m_bandscopeFrameRequest;
        m_bandscopeFrameRequest = 0;
        if (id != 0)
            emit extensionError(id, reason);
    });

    connect(m_metis, &MetisClient::ioBoardStatusReady, this, [this](quint32 registers) {
        const quint64 id = std::exchange(m_ioBoardStatusRequest, 0);
        if (id == 0) {
            return;
        }
        const AetherSDR::hl2::IoBoardStatus s = AetherSDR::hl2::decodeIoBoardStatus(registers);
        if (!s.fromBoard()) {
            emit extensionError(id, QStringLiteral("No IO board answered."));
            return;
        }
        emit extensionResult(id, QVariantMap{
            {QStringLiteral("inputPins"), s.inputPins},
            {QStringLiteral("receiving"), s.receiving()},
            {QStringLiteral("in1"), s.input(1)},
            {QStringLiteral("in2"), s.input(2)},
            {QStringLiteral("in3"), s.input(3)},
            {QStringLiteral("in4"), s.input(4)},
            {QStringLiteral("in5"), s.input(5)},
            {QStringLiteral("antennaTuner"), s.antennaTuner},
            {QStringLiteral("fault"), s.fault},
            {QStringLiteral("firmwareMajor"), s.firmwareMajor},
        });
    });
    connect(m_metis, &MetisClient::ioBoardStatusFailed, this, [this](const QString& reason) {
        const quint64 id = std::exchange(m_ioBoardStatusRequest, 0);
        if (id != 0) {
            emit extensionError(id, reason);
        }
    });

    m_linkStatsTimer = new QTimer(this);
    m_linkStatsTimer->setInterval(kLinkStatsIntervalMs);
    connect(m_linkStatsTimer, &QTimer::timeout, this, &Hl2Backend::publishLinkStats);

    m_dspChains = {notConfiguredTxChain()};
    m_dspChainsPublishTimer = new QTimer(this);
    m_dspChainsPublishTimer->setSingleShot(true);
    m_dspChainsPublishTimer->setInterval(0);
    connect(m_dspChainsPublishTimer, &QTimer::timeout, this,
            &Hl2Backend::postDspChainsGather);
    m_dspChainsRefreshTimer = new QTimer(this);
    m_dspChainsRefreshTimer->setInterval(kDspChainsRefreshIntervalMs);
    connect(m_dspChainsRefreshTimer, &QTimer::timeout, this,
            &Hl2Backend::postDspChainsGather);
    m_dspChainsRefreshTimer->start();
}

void Hl2Backend::publishLinkStats()
{
    m_link.alive = m_connected && m_link.rxPackets != m_linkRxPacketsAtLastTick;
    m_linkRxPacketsAtLastTick = m_link.rxPackets;
    LinkStats s = m_link;
    s.reported = true;
    emit linkStatsUpdated(s);
}

Hl2LinkState Hl2Backend::telemetryLinkState() const
{
    const long long sinceAdvance =
        m_rxAdvanceClock.isValid() ? m_rxAdvanceClock.elapsed() : kStreamStallDeclareMs;

    std::optional<DiscoveryReply> reply;
    if (m_telemetryService)
        reply = m_telemetryService->lastReply();
    const bool heldByOther =
        m_pollTargetHeldByOther || (!m_connected && reply && reply->streaming);

    return hl2LinkStateFor(m_connected, heldByOther, sinceAdvance);
}

void Hl2Backend::updateTelemetryPollState()
{
    if (!m_telemetryService)
        return;

    const Hl2LinkState state = telemetryLinkState();
    m_telemetryService->setLinkState(state);

    if (state == Hl2LinkState::Streaming)
        return;
    const std::optional<DiscoveryReply> reply = m_telemetryService->lastReply();
    if (reply && reply->temperatureRaw)
        emit meterUpdate(QStringLiteral("RAD:PATEMP"),
                         hl2TemperatureCelsius(*reply->temperatureRaw));
    if (reply && reply->biasCurrentRaw)
        emit meterUpdate(QStringLiteral("RAD:PACURRENT"),
                         hl2PaCurrentAmps(*reply->biasCurrentRaw));
}

void Hl2Backend::setTelemetryPollTarget(const QHostAddress& addr, bool heldByOther)
{
    m_pollTargetHeldByOther = heldByOther;
    if (m_telemetryService)
        m_telemetryService->setTarget(addr);
    updateTelemetryPollState();
}

IRadioBackend::LinkStats Hl2Backend::linkStats() const
{
    LinkStats s = m_link;
    s.reported = m_connected;
    return s;
}

Hl2Backend::Receiver* Hl2Backend::rx(int ddc)
{
    if (ddc < 0 || ddc >= static_cast<int>(m_rx.size()))
        return nullptr;
    return &m_rx[static_cast<std::size_t>(ddc)];
}

const Hl2Backend::Receiver* Hl2Backend::rx(int ddc) const
{
    if (ddc < 0 || ddc >= static_cast<int>(m_rx.size()))
        return nullptr;
    return &m_rx[static_cast<std::size_t>(ddc)];
}

int Hl2Backend::ddcForSlice(int sliceId) const
{
    const auto* ids = m_ids.byUi(sliceId);
    return ids ? ids->ddcIndex : -1;
}

int Hl2Backend::ddcForPan(const QString& panId) const
{
    if (panId.isEmpty())
        return m_rx.empty() ? -1 : 0;
    const auto* ids = m_ids.byPanId(panId);
    return ids ? ids->ddcIndex : -1;
}

void Hl2Backend::buildReceivers(int count)
{
    if (count < 1)
        count = 1;

    releaseReceiverDsps();
    const auto previous = m_rx;
    m_rxCarriedState = !previous.empty();

    m_ids.reset(count);
    m_rx.assign(static_cast<std::size_t>(count), Receiver{});

    for (int i = 0; i < count; ++i) {
        Receiver& r = m_rx[static_cast<std::size_t>(i)];
        const std::size_t ui = static_cast<std::size_t>(i);
        if (ui < previous.size()) {
            r = previous[ui];
        } else if (!previous.empty()) {
            r = previous.front();
            r.ritOn = false;
            r.ritHz = 0;
            r.xitOn = false;
            r.xitHz = 0;
            r.ncoMovedForRit = false;
        }
        r.dsp = nullptr;
        r.audioMuted = false;
        r.sMeter.reset();

        std::string err;
        if (!openReceiverDsp(i, &err)) {
            qCWarning(lcHl2) << "HL2: could not create receiver" << i << "—"
                             << QString::fromStdString(err);
        }
    }
    publishIoDsps();
    qCInfo(lcHl2) << "HL2: running" << count << "receiver(s)";
}

bool Hl2Backend::openReceiverDsp(int ddc, std::string* error)
{
    Receiver* r = rx(ddc);
    const auto* ids = m_ids.byDdc(ddc);
    if (!r || !ids) {
        if (error) *error = "no such receiver";
        return false;
    }

    auto* dsp = new Hl2RxDsp(nullptr);
    dsp->moveToThread(m_ioThread);

    const int ui = ids->uiNumber;

    connect(dsp, &Hl2RxDsp::spectrumReady, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](const std::vector<float>& bins) {
        const auto* ids = m_ids.byUi(ui);
        const Receiver* receiver = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !receiver || receiver->dsp != producer.data()) {
            return;
        }
        const double off = displayOffsetDb();
        if (off == 0.0) {
            emit spectrumFrameReady(ui, floatBytes(bins));
            return;
        }
        std::vector<float> dbm(bins.size());
        for (std::size_t i = 0; i < bins.size(); ++i)
            dbm[i] = static_cast<float>(bins[i] + off);
        emit spectrumFrameReady(ui, floatBytes(dbm));
    });

    connect(dsp, &Hl2RxDsp::audioReady, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](const std::vector<float>& pcm) {
        const auto* ids = m_ids.byUi(ui);
        const Receiver* receiver = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !receiver || receiver->dsp != producer.data()) {
            return;
        }
        if (!publishLegacySliceAudio(ids->uiNumber, floatBytes(pcm))) {
            return;
        }

        mixReceiverAudio(ids->ddcIndex, pcm);
    });

    connect(dsp, &Hl2RxDsp::iqReady, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](const std::vector<float>& iq) {
        const auto* ids = m_ids.byUi(ui);
        const Receiver* receiver = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !receiver || receiver->dsp != producer.data()
            || !m_iqTapUis.contains(ui)) {
            return;
        }
        const int rate = receiver->configuredRateHz > 0 ? receiver->configuredRateHz
                                                        : m_sampleRateHz;
        emit sliceIqFrameReady(ui, floatBytes(iq), rate);
    });
    dsp->setIqTap(m_iqTapUis.contains(ui));

    connect(dsp, &Hl2RxDsp::meterUpdate, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](float dbfs) {
        const auto* ids = m_ids.byUi(ui);
        Receiver* r = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !r || r->dsp != producer.data()) {
            return;
        }
        const double dbm = dbfs + displayOffsetDb();

        if (const auto out = r->sMeter.feed(dbm))
            emit meterUpdate(sliceMeterName(ui), *out);
    });

    connect(dsp, &Hl2RxDsp::squelchGateChanged, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](SquelchGateState gate) {
        const auto* ids = m_ids.byUi(ui);
        const Receiver* receiver = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !receiver || receiver->dsp != producer.data()) {
            return;
        }
        SliceDelta d;
        d.squelchGate = gate;
        emit sliceChanged(ui, d);
    });

    defineSliceLevelMeter(ui);

    r->dsp = dsp;
    return true;
}

int Hl2Backend::receiverCeiling() const
{
    MetisClient::Params p;
    p.numRx = kMaxReceivers;
    p.boardMaxRx = m_boardMaxRx;
    const int board = MetisClient::effectiveNumRx(p);
    const int ceiling = std::min(board, maxReceiversAtRate(m_sampleRateHz, board));
    return m_psEnabled ? std::min(ceiling, 2) : ceiling;
}

void Hl2Backend::announceReceiverCeilingRevision()
{
    refreshPureSignalAvailability();
    if (!m_connected)
        return;
    if (m_ceilingAnnouncer.shouldAnnounce(receiverCeiling()))
        emit capabilitiesChanged();
}

Hl2Backend::Receiver Hl2Backend::panadapterSeed(const Receiver& first)
{
    Receiver seed;
    seed.sliceFreqHz = first.sliceFreqHz;
    seed.ncoHz = first.ncoHz;
    seed.mode = first.mode;
    seed.filterLowHz = first.filterLowHz;
    seed.filterHighHz = first.filterHighHz;
    // The RTTY passband is measured from these, so they travel with it.
    seed.rttyMarkHz = first.rttyMarkHz;
    seed.rttyShiftHz = first.rttyShiftHz;
    return seed;
}

bool Hl2Backend::createPanadapter()
{
    m_replayUnreopened.clear();
    return addReceiver(m_rx.empty() ? Receiver{} : panadapterSeed(m_rx.front()));
}

bool Hl2Backend::addReceiver(const Receiver& requested)
{
    if (!m_connected) {
        qCWarning(lcHl2) << "HL2: cannot add a receiver before the radio is connected";
        return false;
    }
    const int running = m_ids.size();
    const int ceiling = receiverCeiling();
    if (running >= ceiling) {
        qCWarning(lcHl2).nospace()
            << "HL2: cannot add a receiver — running " << running << " of " << ceiling
            << " (board reports " << (m_boardMaxRx > 0 ? QString::number(m_boardMaxRx)
                                                       : QStringLiteral("unknown"))
            << ", link budget allows " << maxReceiversAtRate(m_sampleRateHz, kMaxReceivers)
            << " at " << m_sampleRateHz / 1000 << " kHz)";
        return false;
    }

    const int ddc = m_ids.append();

    Receiver seed = requested;
    seed.publishedTxAntenna.clear();
    seed.antennasPublished = false;
    seed.nbEchoPending = true;
    seed.dspEchoPending = true;
    if (!m_rx.empty()) {
        const Receiver& first = m_rx.front();
        seed.agcMode = first.agcMode;
        seed.agcModeBeforeDigital = first.agcModeBeforeDigital;
        seed.agcThresholdDb = first.agcThresholdDb;
        followModeAgc(seed, first.mode);
    }
    if (const int level = rememberedAgcOffLevel(ddc); level >= 0)
        seed.agcOffLevel = level;
    m_rx.push_back(seed);

    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setReceiverCount", Qt::QueuedConnection,
            Q_ARG(int, static_cast<int>(m_rx.size())));
    }

    std::string err;
    if (!openReceiverDsp(ddc, &err)) {
        qCWarning(lcHl2) << "HL2: receiver" << ddc << "could not be created —"
                         << QString::fromStdString(err);
        m_rx.pop_back();
        m_ids.remove(ddc);
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, "setReceiverCount", Qt::QueuedConnection,
                Q_ARG(int, static_cast<int>(m_rx.size())));
        }
        return false;
    }

    const Hl2ReceiverIds* const opened = m_ids.byDdc(ddc);

    emitPanState(ddc);
    emitSliceState(ddc);
    if (opened) {
        emit panBandwidthLimitsChanged(
            opened->panId,
            static_cast<double>(kIqSampleRatesHz[0]) / 1.0e6,
            static_cast<double>(m_sampleRateHz) / 1.0e6);
        emit panRfGainInfoChanged(opened->panId, kLnaGainMinDb, kLnaGainMaxDb,
                                  kLnaGainStepDb);
        emit panRfGainChanged(opened->panId, lnaEffectiveDb());
    }
    applyBandFilter("add receiver");
    publishWideState();

    startReceiverDspBuild(opened ? opened->uiNumber : -1);
    notifyOperatingStateChanged();
    return true;
}

void Hl2Backend::startReceiverDspBuild(int uiNumber)
{
    const Hl2ReceiverIds* const ids = m_ids.byUi(uiNumber);
    Receiver* const r = ids ? rx(ids->ddcIndex) : nullptr;
    if (!r || !r->dsp) {
        qCWarning(lcHl2) << "HL2: no receiver behind UI" << uiNumber
                         << "to build a DSP chain for";
        return;
    }

    Hl2RxDsp::Config config;
    config.inputSampleRateHz = m_rateLedger.committed();
    config.audioSampleRateHz = 24000;
    config.mode = modeFromString(r->mode);
    std::tie(config.filterLowHz, config.filterHighHz) = dspFilterHz(*r);
    config.agcMode = wdspAgcMode(r->agcMode);
    config.maximumAgcGainDb = m_dbRef.agcCeilingDb(r->agcThresholdDb);

    r->dspBuildInFlight = true;

    const quint64 generation = ++m_nextDspBuildGeneration;
    r->dspBuildGeneration = generation;

    Hl2RxDsp* const dsp = r->dsp;
    MetisClient* const metis = m_metis;

    if (!metis || !m_dspBuildContext || !m_ioThread || !m_ioThread->isRunning()
        || QThread::currentThread() == m_ioThread) {
        std::string error;
        const bool ok = dsp->configure(config, &error);
        finishReceiverDspBuild(uiNumber, generation, ok,
                               ok ? dsp->wdspChannelId() : -1,
                               config.inputSampleRateHz, error);
        return;
    }

    QMetaObject::invokeMethod(dsp, [this, metis, dsp, config, uiNumber, generation] {
        dsp->beginRebuild(config);
        const WdspChannel::NoiseBlanker nbKind = dsp->noiseBlankerKind();
        const int nbLevel = dsp->noiseBlankerLevel();
        const WdspChannel::NoiseBlankerFill nbFill = dsp->noiseBlankerFill();
        QPointer<Hl2RxDsp> guard(dsp);

        QMetaObject::invokeMethod(m_dspBuildContext, [this, metis, guard, config,
                                                      uiNumber, generation,
                                                      nbKind, nbLevel, nbFill] {
            Hl2RxDsp::RebuildResult built =
                Hl2RxDsp::buildChannel(config, nbKind, nbLevel, nbFill);

            QMetaObject::invokeMethod(metis, [this, guard, config, uiNumber,
                                              generation,
                                              b = std::move(built)]() mutable {
                bool ok = false;
                int channelId = -1;
                std::string error = b.error;
                if (!guard) {
                    error = "the receiver was closed while its chain was building";
                } else {
                    ok = guard->installRebuiltChannel(std::move(b));
                    channelId = guard->wdspChannelId();
                }

                QMetaObject::invokeMethod(this, [this, uiNumber, generation, ok,
                                                 channelId,
                                                 rate = config.inputSampleRateHz,
                                                 error] {
                    finishReceiverDspBuild(uiNumber, generation, ok, channelId,
                                           rate, error);
                }, Qt::QueuedConnection);
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void Hl2Backend::finishReceiverDspBuild(int uiNumber, quint64 generation, bool ok,
                                        int channelId, int builtRateHz,
                                        const std::string& error)
{
    const Hl2ReceiverIds* ids = m_ids.byUi(uiNumber);
    Receiver* r = ids ? rx(ids->ddcIndex) : nullptr;
    if (!r) {
        qCInfo(lcHl2) << "HL2: receiver UI" << uiNumber
                      << "was closed before its DSP chain finished building";
        return;
    }
    if (r->dspBuildGeneration != generation) {
        qCInfo(lcHl2) << "HL2: discarding a DSP build completion for UI" << uiNumber
                      << "generation" << generation
                      << "— the DSP owning that build has retired"
                      << "(the receiver holding it now is on generation"
                      << r->dspBuildGeneration << ")";
        return;
    }
    const int ddc = ids->ddcIndex;
    r->dspBuildInFlight = false;
    r->dspBuildGeneration = 0;

    if (!ok) {
        qCWarning(lcHl2) << "HL2: receiver" << ddc << "DSP failed —"
                         << QString::fromStdString(error);
        const QString removedPanId = ids->panId;
        const int removedUi = ids->uiNumber;
        withdrawSliceLevelMeter(removedUi);
        Hl2RxDsp* const doomed = r->dsp;
        r->dsp = nullptr;
        withdrawIoDsps();
        if (doomed) {
            doomed->disconnect(this);
            doomed->deleteLater();
        }
        const bool txWasHere = (m_txDdc == ddc);
        const bool activeWasHere = (m_activeDdc == ddc);
        if (txWasHere) {
            qCInfo(lcHl2) << "HL2: transmit moves from DDC" << ddc
                          << "to 0 — its receiver's DSP chain failed to build";
        }
        m_txDdc = txWasHere ? 0 : hl2RoleAfterRemove(m_txDdc, ddc);
        m_activeDdc = activeWasHere ? 0 : hl2RoleAfterRemove(m_activeDdc, ddc);
        m_rx.erase(m_rx.begin() + ddc);
        m_ids.remove(ddc);
        m_mixPending.clear();
        m_mixAccum.clear();
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, "setReceiverCount", Qt::QueuedConnection,
                Q_ARG(int, static_cast<int>(m_rx.size())));
        }
        publishIoDsps();
        if (txWasHere) {
            if (transmitKeyed()) {
                qCWarning(lcHl2) << "HL2: the TX receiver's DSP failed while keyed"
                                    " — ending the over";
                emit transmitFailed(tr("TX receiver failed; transmission stopped."));
                if (m_keyed || m_tuning) {
                    setKeying(false, m_lastTxOperation);
                }
            }
            m_txHandoverOwed = true;
            settleTxHandover();
        }
        emit sliceLifecycleFailed(QStringLiteral("create"), removedUi,
                                  QString::fromStdString(error));
        emit sliceRemoved(removedUi);
        emit panRemoved(removedPanId);
        applyBandFilter("receiver DSP build failed");
        publishWideState();
        if (txWasHere || activeWasHere) {
            emitAllSliceState();
        }
        return;
    }

    r->configuredRateHz = builtRateHz;

    if (auto* mutableIds = m_ids.mutableByDdc(ddc)) {
        mutableIds->dspChannel = channelId;
        mutableIds->analyzerId = mutableIds->uiNumber;
    }

    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
            Q_ARG(int, ddc),
            Q_ARG(std::uint32_t, ncoCommandHz(r->ncoHz)));
    }
    QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
        Q_ARG(double, rxShiftHz(*r)));
    seedNotches(*r);
    pushNoiseBlanker(*r);
    pushPanAveraging(*r);
    pushSquelch(*r);
    pushApf(*r);
    pushChannelNoiseFilters(*r);
    pushAgcOffLevel(*r);

    publishIoDsps();

    qCInfo(lcHl2) << "HL2: added receiver — DDC" << ddc << "pan" << ids->panId
                  << "WDSP channel" << channelId
                  << "; running" << m_rx.size() << "of" << receiverCeiling();

    if (m_rateLedger.committed() != builtRateHz) {
        qCInfo(lcHl2) << "HL2: receiver" << ddc << "opened at" << builtRateHz
                      << "Hz but the radio committed to" << m_rateLedger.committed()
                      << "Hz while it built — rebuilding";
        startReceiverDspBuild(uiNumber);
    }
}

bool Hl2Backend::removePanadapter(const QString& panId)
{
    const int ddc = ddcForPan(panId);
    const auto* ids = m_ids.byDdc(ddc);
    if (ddc < 0 || !ids) {
        qCWarning(lcHl2) << "HL2: no receiver behind pan" << panId;
        return false;
    }
    if (m_ids.size() <= 1) {
        qCWarning(lcHl2) << "HL2: refusing to close the last receiver";
        return false;
    }
    if (ddc == m_txDdc
        && refuseTransmitChangeWhileKeyed(ids->uiNumber,
                                          tr("TX panadapter can't close while transmitting."))) {
        return false;
    }
    m_replayUnreopened.clear();
    const bool txMoved = (ddc == m_txDdc);
    if (txMoved) {
        qCInfo(lcHl2) << "HL2: transmit moves from DDC" << ddc
                      << "to 0 — its receiver is closing";
        m_txDdc = 0;
    } else {
        m_txDdc = hl2RoleAfterRemove(m_txDdc, ddc);
    }

    if (ddc == m_activeDdc) {
        m_activeDdc = 0;
    } else {
        m_activeDdc = hl2RoleAfterRemove(m_activeDdc, ddc);
    }

    const QString removedPanId = ids->panId;
    const int removedUi = ids->uiNumber;

    withdrawSliceLevelMeter(removedUi);

    Hl2RxDsp* doomed = m_rx[static_cast<std::size_t>(ddc)].dsp;
    m_rx[static_cast<std::size_t>(ddc)].dsp = nullptr;
    withdrawIoDsps();
    if (doomed) {
        doomed->disconnect(this);
        doomed->deleteLater();
    }
    m_rx.erase(m_rx.begin() + ddc);
    m_ids.remove(ddc);
    m_mixPending.clear();
    m_mixAccum.clear();

    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setReceiverCount", Qt::BlockingQueuedConnection,
            Q_ARG(int, static_cast<int>(m_rx.size())));
        for (const auto& s : m_ids.all()) {
            if (const Receiver* sr = rx(s.ddcIndex)) {
                QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
                    Q_ARG(int, s.ddcIndex),
                    Q_ARG(std::uint32_t, ncoCommandHz(sr->ncoHz)));
            }
        }
    }

    publishIoDsps();

    qCInfo(lcHl2) << "HL2: closed receiver — pan" << removedPanId << "(UI" << removedUi
                  << "); running" << m_rx.size() << "receiver(s)";

    emit sliceRemoved(removedUi);
    emit panRemoved(removedPanId);
    applyBandFilter("close receiver");
    publishWideState();
    if (txMoved) {
        handTransmitToOwner();
    }
    emitAllSliceState();
    notifyOperatingStateChanged();
    return true;
}

void Hl2Backend::settleTxHandover()
{
    if (!m_txHandoverOwed || transmitKeyed()) {
        return;
    }
    m_txHandoverOwed = false;
    handTransmitToOwner();
}

void Hl2Backend::handTransmitToOwner()
{
    retuneReceiver(m_txDdc);
    if (const Receiver* owner = rx(m_txDdc); owner && m_txDsp) {
        QMetaObject::invokeMethod(m_txDsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode, modeFromString(owner->mode)));
        pushTxPassband(owner->mode);
    }
}

void Hl2Backend::publishWideState()
{
    int want = -1;
    bool spanned = false;
    for (const Receiver& r : m_rx) {
        const int w = static_cast<int>(m_hw.ocReceiveByteForHz(r.sliceFreqHz));
        if (want < 0)
            want = w;
        else if (w != want)
            spanned = true;
    }
    for (const auto& ids : m_ids.all())
        emit panWideChanged(ids.panId, spanned);
}

static void hl2RequireBackendThread(const QObject* owner, const char* what)
{
    if (owner->thread() == QThread::currentThread()) {
        return;
    }
    qCWarning(lcHl2) << "HL2:" << what
                     << "was called from a thread that does not own the "
                        "backend. m_rxAudioMuted is read without "
                        "synchronisation by mixReceiverAudio(), so this is a "
                        "torn receive-audio gate, not a style point.";
    Q_ASSERT_X(false, what, "called off the Hl2Backend's own thread");
}

void Hl2Backend::applyRxAudioMute(bool muted)
{
    hl2RequireBackendThread(this, "applyRxAudioMute");
    m_rxAudioMuted = muted;
    m_sliceSampling.setRequested(!muted, hl2::steadyNowNs());
    for (Receiver& r : m_rx) {
        if (r.dsp) {
            QMetaObject::invokeMethod(r.dsp, "setAudioMuted", Qt::QueuedConnection,
                Q_ARG(bool, muted));
        }
    }
}

void Hl2Backend::publishTransmitState(std::optional<bool> radioPtt)
{
    const bool transmitting = m_keyed || m_radioPtt;
    if (transmitting == m_publishedTransmit && !radioPtt) {
        return;
    }
    TransmitDelta delta;
    if (transmitting != m_publishedTransmit) {
        m_publishedTransmit = transmitting;
        delta.mox = transmitting;
        for (Receiver& r : m_rx) {
            if (r.dsp) {
                QMetaObject::invokeMethod(r.dsp, "setSpectrumTransmitting", Qt::QueuedConnection,
                    Q_ARG(bool, transmitting), Q_ARG(int, m_unkeyUnmuteHoldMs));
            }
        }
        if (hl2::rxGainDuringTxShortfallDb(lnaEffectiveDb(), m_psEnabled) != 0) {
            for (const auto& r : m_rx) {
                dropPanAverage(r);
            }
        }
    }
    delta.radioPtt = radioPtt;
    emit transmitChanged(delta);
}

void Hl2Backend::onRadioPttChanged(bool keyed, bool keyRequest)
{
    hl2RequireBackendThread(this, "onRadioPttChanged");
    if (m_radioPtt == keyed) {
        return;
    }
    m_radioPtt = keyed;
    publishTransmitState(keyed && !keyRequest ? std::nullopt : std::optional<bool>(keyed));
    if (!keyed) {
        settleTxHandover();
    }
    if (m_keyed) {
        return;
    }
    if (!keyed) {
        releaseRxAudioMuteAfterHold();
        applyOwedDriveCeiling();
        return;
    }
    if (m_txMonitor) {
        return;
    }
    if (m_unkeyUnmuteTimer) {
        m_unkeyUnmuteTimer->stop();
    }
    applyRxAudioMute(true);
    for (auto& q : m_mixPending) {
        q.clear();
    }
}

void Hl2Backend::releaseRxAudioMuteAfterHold()
{
    hl2RequireBackendThread(this, "releaseRxAudioMuteAfterHold");
    if (!m_rxAudioMuted) {
        if (m_unkeyUnmuteTimer) {
            m_unkeyUnmuteTimer->stop();
        }
        return;
    }
    if (m_unkeyUnmuteHoldMs <= 0 || !m_unkeyUnmuteTimer) {
        applyRxAudioMute(false);
        return;
    }
    m_unkeyUnmuteTimer->start(m_unkeyUnmuteHoldMs);
}

void Hl2Backend::mixReceiverAudio(int ddc, const std::vector<float>& pcm)
{
    if (m_rxAudioMuted) {
        return;
    }
    const Receiver* r = rx(ddc);
    if (!r || r->audioMuted)
        return;

    if (m_mixPending.size() != m_rx.size())
        m_mixPending.resize(m_rx.size());
    auto& q = m_mixPending[static_cast<std::size_t>(ddc)];
    q.insert(q.end(), pcm.begin(), pcm.end());

    int contributors = 0;
    for (const Receiver& other : m_rx)
        if (other.dsp && !other.audioMuted)
            ++contributors;
    if (contributors <= 1 && r->audioGain == 1.0f
        && r->audioPanPercent == kAudioPanCentre) {
        m_mixLimiterAtten = 0.0f;
        if (q.size() == pcm.size()) {
            publishLegacyAudio(floatBytes(pcm));
            forwardSpeakerAudioToCodec(pcm);
            q.clear();
            return;
        }
        m_mixAccum.assign(q.cbegin(), q.cend());
        q.clear();
        publishLegacyAudio(floatBytes(m_mixAccum));
        forwardSpeakerAudioToCodec(m_mixAccum);
        return;
    }

    std::size_t n = std::numeric_limits<std::size_t>::max();
    std::size_t deepest = 0;
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        if (!m_rx[i].dsp || m_rx[i].audioMuted)
            continue;
        n = std::min(n, m_mixPending[i].size());
        deepest = std::max(deepest, m_mixPending[i].size());
    }
    if (n == std::numeric_limits<std::size_t>::max())
        return;

    if (n == 0) {
        if (deepest < kMixStarvationSamples)
            return;
        n = deepest - kMixStarvationSamples;
        if (n == 0)
            return;
    }

    n &= ~std::size_t{1};
    if (n == 0)
        return;

    m_mixAccum.assign(n, 0.0f);
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        const Receiver& src_rx = m_rx[i];
        if (!src_rx.dsp || src_rx.audioMuted)
            continue;
        auto& src = m_mixPending[i];
        const std::size_t take = std::min(n, src.size()) & ~std::size_t{1};

        const float g = src_rx.audioGain;
        const int p = src_rx.audioPanPercent;
        const float lw = g * (p <= kAudioPanCentre
                                  ? 1.0f
                                  : static_cast<float>(100 - p) / kAudioPanCentre);
        const float rw = g * (p >= kAudioPanCentre
                                  ? 1.0f
                                  : static_cast<float>(p) / kAudioPanCentre);

        for (std::size_t k = 0; k + 1 < take; k += 2) {
            m_mixAccum[k]     += src[k]     * lw;
            m_mixAccum[k + 1] += src[k + 1] * rw;
        }
        src.erase(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(take));
    }

    float atten = m_mixLimiterAtten;
    for (std::size_t k = 0; k + 1 < m_mixAccum.size(); k += 2) {
        const float peak = std::max(std::fabs(m_mixAccum[k]), std::fabs(m_mixAccum[k + 1]));
        if (peak * (1.0f - atten) > kMixCeiling) {
            atten = 1.0f - kMixLimit / peak;
        }
        if (atten != 0.0f) {
            const float g = 1.0f - atten;
            m_mixAccum[k] *= g;
            m_mixAccum[k + 1] *= g;
            atten *= kMixReleasePerFrame;
            if (atten < kMixAttenSnap) {
                atten = 0.0f;
            }
        }
    }
    m_mixLimiterAtten = atten;
    for (float& s : m_mixAccum)
        s = std::clamp(s, -kMixCeiling, kMixCeiling);

    publishLegacyAudio(floatBytes(m_mixAccum));
    forwardSpeakerAudioToCodec(m_mixAccum);
}

void Hl2Backend::releaseReceiverDsps()
{
    std::vector<Hl2RxDsp*> doomed;
    doomed.reserve(m_rx.size());
    for (std::size_t k = 0; k < m_rx.size(); ++k) {
        Receiver& r = m_rx[k];
        r.dspBuildInFlight = false;
        r.dspBuildGeneration = 0;
        if (!r.dsp)
            continue;
        if (const Hl2ReceiverIds* ids = m_ids.byDdc(static_cast<int>(k))) {
            withdrawSliceLevelMeter(ids->uiNumber);
        }
        doomed.push_back(r.dsp);
        r.dsp = nullptr;
    }
    publishIoDsps();
    for (Hl2RxDsp* d : doomed) {
        d->disconnect(this);
        d->deleteLater();
    }
    m_mixAccum.clear();
    m_mixPending.clear();
    m_mixLimiterAtten = 0.0f;
    for (const auto& ids : m_ids.all()) {
        if (auto* m = m_ids.mutableByDdc(ids.ddcIndex)) {
            m->dspChannel = -1;
            m->analyzerId = -1;
        }
    }
}

void Hl2Backend::tearDownReceivers()
{
    invalidateTxDspConfiguration();
    releaseReceiverDsps();
    m_rx.clear();
    publishIoDsps();
    m_ids.clear();
}

void Hl2Backend::withdrawIoDsps()
{
    publishIoDspList({});
}

void Hl2Backend::publishIoDsps()
{
    std::vector<Hl2RxDsp*> next;
    next.reserve(m_rx.size());
    for (const Receiver& r : m_rx)
        next.push_back(r.dsp);
    publishIoDspList(std::move(next));
    refreshPureSignalAvailability();
}

QString Hl2Backend::pureSignalBlocker() const
{
    if (!m_txAllowed)
        return tr("Transmit is not available on this host");
    if (!m_connected)
        return tr("Connect to the radio");
    if (m_boardMaxRx > 0 && m_boardMaxRx < 4)
        return tr("The gateware offers %1 receivers; PureSignal needs 4").arg(m_boardMaxRx);
    if (maxReceiversAtRate(m_sampleRateHz, 4) < 4)
        return tr("Span too wide: zoom in so four receivers fit the link");
    if (!m_psEnabled && m_rx.size() > 2)
        return tr("Close receivers down to two: PureSignal uses DDC 2 and 3");
    return {};
}

void Hl2Backend::applyPureSignalWire(bool on, bool measureOnly)
{
    measureOnly = on && measureOnly;
    if (on == m_psEnabled) {
        if (on && measureOnly != m_psMeasureOnly) {
            m_psMeasureOnly = measureOnly;
            QMetaObject::invokeMethod(m_pureSignal, "setMeasureOnly", Qt::QueuedConnection,
                                      Q_ARG(bool, measureOnly), Q_ARG(int, m_psMeasureAttDb));
            qCInfo(lcHl2) << "HL2: PureSignal" << (measureOnly ? "measuring only" : "correcting");
        }
        return;
    }
    m_psEnabled = on;
    m_psMeasureOnly = measureOnly;
    const quint64 generation = ++m_psGeneration;
    m_psAdcOverload = false;
    m_psStatus.feedbackLimit = 0;
    QMetaObject::invokeMethod(m_metis,
        [metis = m_metis, controller = m_pureSignal, on, measureOnly,
         att = m_psMeasureAttDb, generation] {
            if (on) {
                metis->setPureSignal(true, generation);
                controller->setMeasureOnly(measureOnly, att);
                controller->setEnabled(true, generation);
            } else {
                controller->setEnabled(false, generation);
                metis->setPureSignal(false, generation);
            }
        }, Qt::QueuedConnection);
    qCInfo(lcHl2) << "HL2: PureSignal" << (on ? "on — DDC 2/3 claimed, receiver ceiling 2"
                                              : "off")
                  << (measureOnly ? "(measuring only)" : "");
    announceReceiverCeilingRevision();
}

void Hl2Backend::refreshPureSignalAvailability()
{
    if (!m_pureSignal || !m_metis)
        return;
    const QString blocker = pureSignalBlocker();
    const bool available = blocker.isEmpty();
    if (!available && m_psEnabled)
        applyPureSignalWire(false);
    if (m_sampleRateHz > 0 && m_sampleRateHz != m_psFeedbackRateHz) {
        m_psFeedbackRateHz = m_sampleRateHz;
        QMetaObject::invokeMethod(m_pureSignal, "setFeedbackRateHz", Qt::QueuedConnection,
                                  Q_ARG(int, m_sampleRateHz));
    }
    if (available == m_psAvailable && blocker == m_psUnavailableReason)
        return;
    m_psAvailable = available;
    m_psUnavailableReason = blocker;
    QMetaObject::invokeMethod(m_pureSignal, "setAvailability", Qt::QueuedConnection,
                              Q_ARG(bool, available), Q_ARG(QString, blocker));
}

bool Hl2Backend::setPureSignalEnabled(bool on)
{
    if (on) {
        refreshPureSignalAvailability();
        if (!m_psAvailable) {
            qCWarning(lcHl2) << "HL2: PureSignal refused —" << m_psUnavailableReason;
            return false;
        }
    }
    applyPureSignalWire(on || m_psMeasureWanted, !on);
    return true;
}

void Hl2Backend::syncPureSignalMeasure()
{
    if (!m_pureSignal || !m_metis || m_keyed || pureSignalOperatorOn())
        return;
    if (!m_psMeasureWanted) {
        if (m_psMeasureOnly)
            applyPureSignalWire(false);
        return;
    }
    refreshPureSignalAvailability();
    if (m_psAvailable || m_psEnabled)
        applyPureSignalWire(true, true);
}

void Hl2Backend::onPureSignalFeedbackWindow(const Hl2PsPowerWindow& window)
{
    if (!window.valid() || !m_psMeasureWanted || !m_psEnabled || !m_keyed)
        return;
    const double dbm = hl2PsOutputDbm(window.peakDbfs, window.attDb, m_dbRef, m_psSamplerPath);
    emit meterUpdate(QStringLiteral("TX:EXTFWD"), dbm);
}

void Hl2Backend::restorePureSignalEnabled()
{
    if (!m_psWanted || pureSignalOperatorOn() || m_keyed || !m_pureSignal || !m_metis)
        return;
    if (setPureSignalEnabled(true))
        qCInfo(lcHl2) << "HL2: PureSignal on again, as the operator left it";
    else
        qCInfo(lcHl2) << "HL2: PureSignal was left on but cannot run now —"
                      << m_psUnavailableReason;
}

QVariantMap Hl2Backend::pureSignalFields() const
{
    Hl2PureSignalStatus s = m_psStatus;
    s.enabled = pureSignalOperatorOn();
    s.measureOnly = m_psMeasureOnly;
    s.available = m_psAvailable;
    s.unavailableReason = m_psUnavailableReason;
    s.autoCalibrate = m_psAutoCalibrate;
    s.autoAttenuate = m_psAutoAttenuate;
    if (!m_psAutoAttenuate && s.attenuationDb != m_psAttenuationDb) {
        s.attenuationDb = m_psAttenuationDb;
        s.feedbackLimit = 0;
    }
    if (!m_psEnabled) {
        s.feedbackLimit = 0;
    } else if (m_psAdcOverload) {
        s.feedbackLimit = 2;
    }
    QVariantMap fields = pureSignalStatusFields(s);
    fields.insert(QStringLiteral("measuring"), m_psMeasureWanted && m_psEnabled);
    return fields;
}

namespace {
constexpr auto kPureSignalFeature = "PureSignal";
constexpr int kPureSignalSchemaVersion = 1;
constexpr int kPureSignalMaxPathBytes = 256;
}

void Hl2Backend::loadPureSignalPreferences()
{
    const RadioSettingsScope scope(QStringLiteral("hl2"), m_radioSerial);
    int version = 0;
    const QJsonObject doc = scope.feature(QLatin1String(kPureSignalFeature), &version);
    m_psWanted = false;
    m_psAutoCalibrate = true;
    m_psAutoAttenuate = true;
    m_psAttenuationDb = Hl2PsGain::kAttMax;
    if (!doc.isEmpty() && version <= kPureSignalSchemaVersion) {
        m_psWanted = doc.value(QStringLiteral("enabled")).toBool(false);
        m_psAutoCalibrate = doc.value(QStringLiteral("autoCalibrate")).toBool(m_psAutoCalibrate);
        m_psAutoAttenuate = doc.value(QStringLiteral("autoAttenuate")).toBool(m_psAutoAttenuate);
        const QJsonValue att = doc.value(QStringLiteral("attenuationDb"));
        if (!m_psAutoAttenuate && att.isDouble())
            m_psAttenuationDb = Hl2PsGain::clampAtt(att.toInt(m_psAttenuationDb));
    } else if (version > kPureSignalSchemaVersion) {
        qCWarning(lcHl2) << "HL2: PureSignal preferences are schema" << version
                         << "— newer than this build; using defaults";
    }
    setPureSignalAutoCalibrate(m_psAutoCalibrate);
    setPureSignalAutoAttenuate(m_psAutoAttenuate);
    setPureSignalAttenuationDb(m_psAttenuationDb);
    emit extensionStatus(QStringLiteral("hl2"), QStringLiteral("puresignal"), pureSignalFields());
}

void Hl2Backend::savePureSignalPreferences()
{
    if (m_radioSerial.isEmpty()) {
        qCWarning(lcHl2) << "HL2: not persisting PureSignal preferences —"
                         << "no radio identity yet; applying for this session only";
        return;
    }
    const RadioSettingsScope scope(QStringLiteral("hl2"), m_radioSerial);
    int version = 0;
    QJsonObject doc = scope.featureExact(QLatin1String(kPureSignalFeature), &version);
    if (version > kPureSignalSchemaVersion) {
        qCWarning(lcHl2) << "HL2: not overwriting PureSignal preferences of schema" << version;
        return;
    }
    doc.insert(QStringLiteral("enabled"), m_psWanted);
    doc.insert(QStringLiteral("autoCalibrate"), m_psAutoCalibrate);
    doc.insert(QStringLiteral("autoAttenuate"), m_psAutoAttenuate);
    doc.insert(QStringLiteral("attenuationDb"), m_psAttenuationDb);
    if (!scope.setFeature(QLatin1String(kPureSignalFeature), kPureSignalSchemaVersion, doc))
        qCWarning(lcHl2) << "HL2: PureSignal preferences did not persist";
    AppSettings::instance().save();
}

void Hl2Backend::invokePureSignal(const QString& verb, quint64 requestId, const QVariant& arg)
{
    const auto refuse = [this, requestId](const QString& reason) {
        if (requestId != 0)
            emit extensionError(requestId, reason);
    };
    const auto boolArg = [&arg](bool& out) {
        if (!arg.canConvert<bool>())
            return false;
        out = arg.toBool();
        return true;
    };
    bool on = false;
    if (verb == QLatin1String("puresignal.get")) {
        refreshPureSignalAvailability();
    } else if (verb == QLatin1String("puresignal.enable")) {
        if (!boolArg(on))
            return refuse(QStringLiteral("puresignal.enable: expects a bool"));
        if (on != pureSignalOperatorOn() && m_keyed)
            return refuse(tr("Unkey to change PureSignal"));
        if (!setPureSignalEnabled(on))
            return refuse(m_psUnavailableReason);
        if (on != m_psWanted) {
            m_psWanted = on;
            savePureSignalPreferences();
        }
    } else if (verb == QLatin1String("puresignal.auto")) {
        if (!boolArg(on))
            return refuse(QStringLiteral("puresignal.auto: expects a bool"));
        setPureSignalAutoCalibrate(on);
        if (on != m_psAutoCalibrate) {
            m_psAutoCalibrate = on;
            savePureSignalPreferences();
        }
    } else if (verb == QLatin1String("puresignal.autoatt")) {
        if (!boolArg(on))
            return refuse(QStringLiteral("puresignal.autoatt: expects a bool"));
        setPureSignalAutoAttenuate(on);
        if (on != m_psAutoAttenuate) {
            if (!on)
                m_psAttenuationDb = Hl2PsGain::clampAtt(m_psStatus.attenuationDb);
            m_psAutoAttenuate = on;
            savePureSignalPreferences();
        }
    } else if (verb == QLatin1String("puresignal.att")) {
        bool ok = false;
        const int att = arg.toInt(&ok);
        if (!ok)
            return refuse(QStringLiteral("puresignal.att: expects an integer in dB"));
        const int clamped = Hl2PsGain::clampAtt(att);
        setPureSignalAttenuationDb(clamped);
        if (clamped != m_psAttenuationDb) {
            m_psAttenuationDb = clamped;
            savePureSignalPreferences();
        }
    } else if (verb == QLatin1String("puresignal.single")
               || verb == QLatin1String("puresignal.reset")) {
        if (!pureSignalOperatorOn())
            return refuse(QStringLiteral("PureSignal is off"));
        clearPureSignalAutoCalibrate();
        if (verb == QLatin1String("puresignal.single"))
            pureSignalCalibrateOnce();
        else
            pureSignalResetCorrection();
    } else if (verb == QLatin1String("puresignal.save")
               || verb == QLatin1String("puresignal.restore")) {
        const QString path = arg.toString();
        if (path.isEmpty())
            return refuse(QStringLiteral("%1: expects a file path").arg(verb));
        if (path.toLocal8Bit().size() >= kPureSignalMaxPathBytes)
            return refuse(QStringLiteral("%1: the file path is too long for WDSP (at most %2 bytes)").arg(verb)
                              .arg(kPureSignalMaxPathBytes - 1));
        if (!pureSignalOperatorOn())
            return refuse(QStringLiteral("PureSignal is off"));
        if (verb == QLatin1String("puresignal.save")) {
            savePureSignalCorrection(path);
        } else {
            clearPureSignalAutoCalibrate();
            restorePureSignalCorrection(path);
        }
    } else if (verb == QLatin1String("puresignal.measure")) {
        const QVariantMap m = arg.toMap();
        if (!m.contains(QStringLiteral("on")))
            return refuse(QStringLiteral("puresignal.measure: expects {on, att, portLossDb, couplingDb}"));
        const bool want = m.value(QStringLiteral("on")).toBool();
        const int att = Hl2PsGain::clampAtt(
            m.value(QStringLiteral("att"), Hl2PsGain::kAttMax).toInt());
        m_psSamplerPath.portLossDb = m.value(QStringLiteral("portLossDb"), 0.0).toDouble();
        m_psSamplerPath.couplingDb =
            m.value(QStringLiteral("couplingDb"), Hl2PsSamplerPath::kDefaultCouplingDb).toDouble();
        const bool attChanged = att != m_psMeasureAttDb;
        const bool wantChanged = want != m_psMeasureWanted;
        m_psMeasureWanted = want;
        if (wantChanged && m_connected)
            definePureSignalOutputMeter(true);
        m_psMeasureAttDb = att;
        if (attChanged && m_psMeasureOnly)
            QMetaObject::invokeMethod(m_pureSignal, "setMeasureOnly", Qt::QueuedConnection,
                                      Q_ARG(bool, true), Q_ARG(int, att));
        syncPureSignalMeasure();
        if (want && !m_psEnabled && !m_keyed)
            return refuse(m_psUnavailableReason.isEmpty() ? tr("Connect to the radio")
                                                          : m_psUnavailableReason);
    } else {
        return refuse(QStringLiteral("hl2: unknown verb %1").arg(verb));
    }
    if (requestId != 0)
        emit extensionResult(requestId, pureSignalFields());
}

QVariantMap Hl2Backend::txProcessingFields() const
{
    TxProcessingSettings::LoadStatus status = TxProcessingSettings::LoadStatus::Missing;
    const TxProcessingSettings s =
        TxProcessingSettings::load(RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial), &status);
    QJsonObject doc;
    TxProcessingSettings::mergeInto(doc, s);
    const char* stored = "missing";
    switch (status) {
    case TxProcessingSettings::LoadStatus::Loaded:      stored = "loaded"; break;
    case TxProcessingSettings::LoadStatus::Missing:     stored = "missing"; break;
    case TxProcessingSettings::LoadStatus::NoSerial:    stored = "noSerial"; break;
    case TxProcessingSettings::LoadStatus::NewerSchema: stored = "newerSchema"; break;
    case TxProcessingSettings::LoadStatus::Unreadable:  stored = "unreadable"; break;
    }
    return QVariantMap{
        {QStringLiteral("settings"), doc.toVariantMap()},
        {QStringLiteral("radioId"), m_radioSerial},
        {QStringLiteral("stored"), QString::fromLatin1(stored)},
        {QStringLiteral("keyed"), transmitPathBusy()},
    };
}

void Hl2Backend::applyTxProcessingWanted(const TxProcessingSettings& s)
{
    WdspChannel::TxVoiceStages wanted = hl2TxVoiceStagesFrom(s);
    std::string why;
    if (!WdspChannel::txVoiceStagesValid(wanted, Hl2TxDsp::Config{}.outputSampleRateHz, &why)) {
        qCWarning(lcHl2Tx) << "HL2: TxProcessing settings refused by the modulator,"
                              " no voice stages requested:" << QString::fromStdString(why);
        wanted = {};
    }
    m_txStagesWanted = wanted;
    QMetaObject::invokeMethod(m_txDsp, [dsp = m_txDsp, wanted] {
        if (!dsp->setTxVoiceStages(wanted)) {
            qCWarning(lcHl2Tx) << "HL2: the modulator refused the TxProcessing stages";
        }
    }, Qt::QueuedConnection);
    if (m_connected) {
        defineTxStageMeters(true);
    }
}

void Hl2Backend::invokeTxProcessing(const QString& verb, quint64 requestId, const QVariant& arg)
{
    const auto refuse = [this, requestId](const QString& reason) {
        if (requestId != 0)
            emit extensionError(requestId, reason);
    };
    if (verb == QLatin1String("txprocessing.get")) {
    } else if (verb == QLatin1String("txprocessing.set")) {
        if (arg.typeId() != QMetaType::QVariantMap)
            return refuse(QStringLiteral("txprocessing.set: expects the TxProcessing document as a map"));
        if (transmitPathBusy())
            return refuse(tr("On the air. Unkey to change."));
        if (m_radioSerial.isEmpty())
            return refuse(tr("No radio identity yet: nothing can be stored for this radio."));
        QStringList issues;
        const TxProcessingSettings next =
            TxProcessingSettings::fromJson(QJsonObject::fromVariantMap(arg.toMap()), &issues);
        if (!issues.isEmpty())
            return refuse(issues.constFirst());
        if (const QString invalid = next.validate(); !invalid.isEmpty())
            return refuse(invalid);
        const RadioSettingsScope scope(QStringLiteral("hl2"), m_radioSerial);
        switch (TxProcessingSettings::save(scope, next)) {
        case TxProcessingSettings::SaveResult::Saved:
            AppSettings::instance().save();
            applyTxProcessingWanted(next);
            break;
        case TxProcessingSettings::SaveResult::Unchanged:
            break;
        case TxProcessingSettings::SaveResult::NewerSchema:
            return refuse(tr("This radio's TX processing settings come from a newer version; not overwritten."));
        case TxProcessingSettings::SaveResult::Unreadable:
            return refuse(tr("This radio's TX processing settings cannot be read; not overwritten."));
        case TxProcessingSettings::SaveResult::NoSerial:
            return refuse(tr("No radio identity yet: nothing can be stored for this radio."));
        case TxProcessingSettings::SaveResult::Invalid:
            return refuse(tr("Refused: a value is out of range."));
        case TxProcessingSettings::SaveResult::WriteFailed:
            return refuse(tr("The settings could not be written."));
        }
        emit extensionStatus(QStringLiteral("hl2"), QStringLiteral("txprocessing"),
                             txProcessingFields());
    } else {
        return refuse(QStringLiteral("hl2: unknown verb %1").arg(verb));
    }
    if (requestId != 0)
        emit extensionResult(requestId, txProcessingFields());
}

void Hl2Backend::clearPureSignalAutoCalibrate()
{
    if (!m_psAutoCalibrate)
        return;
    m_psAutoCalibrate = false;
    savePureSignalPreferences();
}

void Hl2Backend::setPureSignalAutoCalibrate(bool on)
{
    if (m_pureSignal)
        QMetaObject::invokeMethod(m_pureSignal, "setAutoCalibrate", Qt::QueuedConnection,
                                  Q_ARG(bool, on));
}

void Hl2Backend::pureSignalCalibrateOnce()
{
    if (m_pureSignal)
        QMetaObject::invokeMethod(m_pureSignal, "calibrateOnce", Qt::QueuedConnection);
}

void Hl2Backend::pureSignalResetCorrection()
{
    if (m_pureSignal)
        QMetaObject::invokeMethod(m_pureSignal, "resetCorrection", Qt::QueuedConnection);
}

void Hl2Backend::setPureSignalAutoAttenuate(bool on)
{
    if (m_pureSignal)
        QMetaObject::invokeMethod(m_pureSignal, "setAutoAttenuate", Qt::QueuedConnection,
                                  Q_ARG(bool, on));
}

void Hl2Backend::setPureSignalAttenuationDb(int att)
{
    if (m_pureSignal)
        QMetaObject::invokeMethod(m_pureSignal, "setAttenuationDb", Qt::QueuedConnection,
                                  Q_ARG(int, att));
}

void Hl2Backend::savePureSignalCorrection(const QString& path)
{
    if (m_pureSignal)
        QMetaObject::invokeMethod(m_pureSignal, "saveCorrection", Qt::QueuedConnection,
                                  Q_ARG(QString, path));
}

void Hl2Backend::restorePureSignalCorrection(const QString& path)
{
    if (m_pureSignal)
        QMetaObject::invokeMethod(m_pureSignal, "restoreCorrection", Qt::QueuedConnection,
                                  Q_ARG(QString, path));
}

void Hl2Backend::publishIoDspList(std::vector<Hl2RxDsp*> next)
{
    if (m_metis && m_ioThread && m_ioThread->isRunning()
        && QThread::currentThread() != m_ioThread) {
        ++m_dspChainsEpoch;
        QMetaObject::invokeMethod(m_metis, [this, next] { m_ioDsps = next; },
                                  Qt::BlockingQueuedConnection);
        requestDspChainsPublish();
        return;
    }
    m_ioDsps = next;
}

Hl2Backend::~Hl2Backend()
{
    if (m_dspBuildThread) {
        m_dspBuildThread->quit();
        m_dspBuildThread->wait();
    }
    if (m_ioThread) {
        if (m_pureSignal)
            QMetaObject::invokeMethod(m_pureSignal, "setEnabled", Qt::BlockingQueuedConnection,
                                      Q_ARG(bool, false));
        if (m_metis)
            QMetaObject::invokeMethod(m_metis, "stop", Qt::BlockingQueuedConnection);
        m_ioThread->quit();
        m_ioThread->wait();
    } else if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "stop");
    }
    for (Receiver& r : m_rx)
        delete r.dsp;
    m_rx.clear();
    m_ioDsps.clear();
    m_ids.clear();
    delete m_pureSignal;
    delete m_txDsp;
    delete m_metis;
    delete m_dspBuildContext;
}

AetherSDR::WidebandConverterView widebandConverterViewRecord() noexcept
{
    AetherSDR::WidebandConverterView wide;
    wide.sampleRateHz = kAdcSampleRateHz;
    wide.blockSamples = kEp4BlockSamples;
    wide.frameNamespace = QStringLiteral("hl2");
    wide.frameVerb = QStringLiteral("bandscope.frame");
    return wide;
}

namespace {
QString txRouteAntToken() { return QStringLiteral("ANT"); }
QString txRouteRf1Token() { return QStringLiteral("RF1"); }
}

RadioCapabilities Hl2Backend::capabilities() const
{
    RadioCapabilities c;
    c.broadcastFmReceive = std::nullopt;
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
    c.hasNetworkConfigurationReadback = false;
    c.hasPrivateIpConnectionPolicy = false;
    c.txPowerBands = {};
    c.declaredBandRanges = {};
    c.family = QStringLiteral("hl2");
    c.cwReceiveControl = std::nullopt;
    c.panDisplayControl = PanDisplayControl{{PanDisplayField::Geometry, PanDisplayField::RfGain,
        PanDisplayField::FrameRate, PanDisplayField::Average, PanDisplayField::WeightedAverage},
        {PanGeometryComponent::Center, PanGeometryComponent::Bandwidth}};
    c.sessionControl = std::nullopt;
    c.panLifecycleControl = PanLifecycleControl{PanLifecycleControl::Creation::Native,
        {PanLifecycleAction::Create, PanLifecycleAction::Remove}};
    c.panLifecycleControl->txPanCloseWhileKeyed = PanLifecycleControl::TxPanCloseWhileKeyed::Refused;
    c.panLifecycleControl->splitOnNewReceiver = PanLifecycleControl::SplitOnNewReceiver::Supported;
    c.audioStreamControl = std::nullopt;
    c.radioGraphicEqControl = std::nullopt;
    c.twoToneGenerator = std::nullopt;
    c.firmwareUpdateSource = std::nullopt;
    c.manufacturer = QStringLiteral("Hermes-Lite");
    c.model = QStringLiteral("Hermes-Lite 2");
    if (m_connected) {
        RadioCapabilities::BoardIdentity identity;
        identity.board = QString::fromLatin1(hl2::boardIdFor(m_gatewareBoard));
        identity.gatewareMajor = m_gatewareMajor;
        c.boardIdentity = identity;
    } else {
        c.boardIdentity = std::nullopt;
    }
    c.hasFmRepeaterOffset = false;
    c.vfoWideRepeaterDuplex = std::nullopt;
    c.fmTonePresentation = FmTonePresentation::Hidden;
    c.fmDtcsCodes = {};
    const int ceiling = m_connected ? receiverCeiling()
                                    : std::max(1, m_ids.size());
    c.canCreateSlices = false;
    c.maxSlices = ceiling;
    c.maxPanadapters = ceiling;
    for (const int rate : kIqSampleRatesHz)
        c.sampleRatesHz.append(rate);
    PanSpanModel span;
    span.followsSampleRate = true;
    span.radioWide = true;
    c.panSpanModel = span;

    PanAmplitudeModel amplitude;
    amplitude.calibratedDbm = false;
    amplitude.binsAbsolute = true;
    amplitude.clientPersistsDbmRange = true;
    c.panAmplitude = amplitude;

    c.radioOwnsDbmScale = false;
    c.tuningMinHz = kTuningMinHz;
    c.tuningMaxHz = kTuningMaxHz;
    c.sliceFrequencyControl = {SliceFrequencyControl::Authority::Engine,
                               100'000, 38'400'000};
    c.receiveModeControl = ReceiveModeControl{SliceFrequencyControl::Authority::Engine,
        {QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("DSB"),
         QStringLiteral("DIGU"), QStringLiteral("DIGL"), QStringLiteral("AM"),
         QStringLiteral("SAM"), QStringLiteral("CW"), QStringLiteral("CWL"),
         QStringLiteral("FM"), QStringLiteral("RTTY")}};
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
        {QStringLiteral("CWL"), -6000, -10, 10, 6000, 20, 12000},
        {QStringLiteral("RTTY"), -6000, -10, 10, 6000, 20, 12000}}, kRttyToneMarginHz};
    c.receiveAudioControl = ReceiveAudioControl{SliceFrequencyControl::Authority::Engine};
    c.sliceAudioControl = std::nullopt;
    {
        using Feature = ReceiveDspControl::Feature;
        ReceiveDspControl dsp;
        for (const QString& mode : hl2::knownModeStrings()) {
            const QString canonical = canonicalOfferedMode(mode);
            if (!dsp.modes.contains(canonical)) {
                dsp.modes.append(canonical);
            }
        }
        dsp.features = {Feature::Agc, Feature::Nb, Feature::Apf, Feature::Rit,
                        Feature::Nr, Feature::Anf};
        dsp.featureModes.insert(Feature::Apf, {QStringLiteral("CW"), QStringLiteral("CWL")});
        QStringList nrModes;
        QStringList anfModes;
        for (const QString& mode : dsp.modes) {
            const WdspChannel::Mode wdsp = modeFromString(mode);
            if (Hl2RxDsp::noiseReductionRunsIn(wdsp)) { nrModes.append(mode); }
            if (Hl2RxDsp::autoNotchRunsIn(wdsp)) { anfModes.append(mode); }
        }
        dsp.featureModes.insert(Feature::Nr, nrModes);
        dsp.featureModes.insert(Feature::Anf, anfModes);
        dsp.authority = SliceFrequencyControl::Authority::Engine;
        dsp.maximumRitOffsetHz = kRitXitMaxHz;
        c.receiveDspControl = dsp;
    }
    c.receivePanRfGainControl = ReceivePanRfGainControl{SliceFrequencyControl::Authority::Engine,
                                                        kLnaGainMinDb, kLnaGainMaxDb, kLnaGainStepDb};
    c.receiveCwPitchControl = ReceiveCwPitchControl{SliceFrequencyControl::Authority::Engine,
        c.cwPitchMinHz, c.cwPitchMaxHz, c.cwPitchStepHz};
    c.receiveAudioExport = std::nullopt;
    c.receiveAudioPlayout = std::nullopt;
    c.dspParameterReset = std::nullopt;
    c.dspParameters = std::nullopt;
    c.receivePanCenterControl = ReceivePanRangeControl{SliceFrequencyControl::Authority::Engine,
        static_cast<qint64>(kTuningMinHz), static_cast<qint64>(kTuningMaxHz)};
    c.receivePanBandwidthControl = std::nullopt;
    c.txPowerBands = hl2TxPowerBands();
    c.independentTxAntenna = IndependentTxAntenna{{txRouteRf1Token()}};
    c.canTransmit = m_txAllowed;
    c.receiveOnlyModes = txReceiveOnlyModeStrings();
    c.hostModulates = true;
    c.takesTxAudioOverSeam = true;
    c.hasRadioPttReadback = false;
    c.radioPttObservation = RadioCapabilities::RadioPttObservation{};
    c.txSliceControl = RadioCapabilities::TxSliceControl{
        RadioCapabilities::TxSliceControl::ChangeWhileKeyed::Refused};
    c.frontEndOverloadObservation = RadioCapabilities::FrontEndOverloadObservation{};
    c.txPowerMaxWatts = m_txAllowed ? static_cast<double>(kHl2RatedOutputWatts) : 0.0;
    c.forwardPowerRequiresSmoothing = true;
    c.transmitDriveControl = RadioCapabilities::TransmitDriveControl{
        SliceFrequencyControl::Authority::Engine, true};
    // Full drive makes about 5.6 W against the 5 W rating (one unit, measured);
    // the lowest drive step is about 0.2 W.
    c.transmitDriveCeiling = RadioCapabilities::TransmitDriveCeilingControl{5.6, 0.2};
    c.hasRadioDialLock = false;
    c.hasTuner = false;
    c.hasTunerMemories = false;
    c.hasAmplifier = false;
    c.hasExtendedDsp = false;
    c.hasLmsNoiseFilters = false;
    c.hasAudioPeakingFilter = true;
    c.hasManualNotch = false;
    c.hasTransmitFrequencyCheck = false;
    c.hasDdcPanEdgeRolloff = false;
    c.backendPanAveraging = BackendPanAveraging{kMsPerAverageStep, true, {}, {}};
    c.panFrameRateShaping = PanFrameRateShaping{ true};
    c.panWaterfallRateShaping =
        PanWaterfallRateShaping{ true};
    c.panZoomModes = std::nullopt;
    c.panViewHold = RadioCapabilities::PanViewHold{kUsablePassbandFraction};
    c.hasHostNoiseBlanker = true;
    c.hasModeIndependentSquelch = false;
    {
        SquelchLevelScale sql;
        sql.dbPerStep = WdspChannel::kLevelSquelchDbPerStep;
        sql.offsetDb = WdspChannel::kLevelSquelchBaseDbfs + m_dbRef.levelSquelchOffsetDb()
                       + m_dbRef.offsetDb() + Hl2Spectrum::kToneGainDb;
        for (const QString& mode : publishedModeStrings()) {
            if (WdspChannel::squelchStageFor(modeFromString(mode))
                == WdspChannel::SquelchStage::Level) {
                sql.modes << mode;
            }
        }
        sql.autoSquelch = false;
        c.squelchLevelScale = sql;
    }
    for (const QString& mode : publishedModeStrings()) {
        if (WdspChannel::squelchStageFor(modeFromString(mode)) == WdspChannel::SquelchStage::Fm) {
            c.squelchGateModes << mode;
        }
    }
    c.hostFrequencyCalibration = true;
    c.hostDroopCalibration = false;
    c.extensionNamespaces << QStringLiteral("hl2");
    {
        QVariantMap hl2Ext = c.extensions.value(QStringLiteral("hl2")).toMap();
        hl2Ext.insert(QStringLiteral("puresignal"), 1);
        hl2Ext.insert(QStringLiteral("psmeasure"), 1);
        hl2Ext.insert(QStringLiteral("txprocessing"), 1);
        c.extensions.insert(QStringLiteral("hl2"), hl2Ext);
    }
    if (m_connected)
        c.widebandConverterView = widebandConverterViewRecord();
    c.hasProfiles = false;
    c.hasSelectableMicInputs = m_hw.hasCodecMicInput();
    if (m_hw.hasCodecMicInput()) {
        c.micInputSet = RadioCapabilities::MicInputSet{hl2::micInputNames(true), true};
    }
    c.hasDownwardExpander = false;
    c.hasAgcThreshold = true;

    c.rxFilterWidthsHz = {};
    c.hasTxFilterControls = true;
    c.hasDaxStreams = false;
    c.hasRadioSideDsp = false;
    c.hasRadioSideWaterfallAutoBlack = false;
    c.hasRadioSideCwKeyer = false;
    c.cwTextControl = std::nullopt;
    c.hostCwKeyingControl = RadioCapabilities::HostCwKeyingControl{};
    c.cwTextMaxMessageChars = 511;
    c.cwTextHasProgress = false;
    c.cwTextHasStoredMacros = false;
    c.cwTextSupportsLive = false;
    c.cwTextSupportsSpeedModifiers = true;
    c.hasVoiceKeyer = false;
    c.hasFullDuplex = false;
    c.hasWaveforms = false;
    c.hasMultiClientSessions = false;
    c.alwaysUseClientSideSpots = true;
    c.maxNotchFilters = 1024;
    c.notchHasDepth = false;
    c.notchMinWidthHz = Hl2RxDsp::kMinNotchWidthHz;
    c.notchMaxWidthHz = 6000.0;
    c.hasGpsLocation = false;
    c.hasGpsSatelliteTelemetry = false;
    c.hasGpsFrequencyReference = false;
    c.hasGpsTimeConfiguration = false;
    c.hasGpsHardware = false;
    c.gpsHardwareRequiresPresence = false;
    c.hasSupplyVoltageTelemetry = false;
    c.hasPaTemperatureTelemetry = true;
    c.hasPaCurrentTelemetry = false;
    c.speechProcessorControl = std::nullopt;
    c.predistortionControl = std::nullopt;
    c.voxControl = std::nullopt;
    c.txMonitorControl = std::nullopt;
    c.lineoutControl = std::nullopt;
    c.networkModulationRouting = std::nullopt;
    c.txWaterfallClientFlag = RadioCapabilities::TxWaterfallClientFlag{
         true};
    c.hasMainFanTelemetry = false;
    c.clientSettingsDomains = RadioCapabilities::ClientSettingsDomain::Tuning
                            | RadioCapabilities::ClientSettingsDomain::Passband
                            | RadioCapabilities::ClientSettingsDomain::SpanRate
                            | RadioCapabilities::ClientSettingsDomain::RfGain
                            | RadioCapabilities::ClientSettingsDomain::TxSetpoints
                            | RadioCapabilities::ClientSettingsDomain::Agc
                            | RadioCapabilities::ClientSettingsDomain::Cw
                            | RadioCapabilities::ClientSettingsDomain::Memories
                            | RadioCapabilities::ClientSettingsDomain::Receivers
                            | RadioCapabilities::ClientSettingsDomain::Notches;
    return c;
}

void Hl2Backend::connectRadio(const RadioConnectRequest& request)
{
    if (!m_busyProbe)
        m_busyProbe = new ReconnectBusyProbe(this);
    m_busyProbe->cancel();
    const QHostAddress probeHost(request.host);
    if (request.automaticReconnect && !probeHost.isNull()) {
        if (m_metis && m_metis->isRunning())
            QMetaObject::invokeMethod(m_metis, "abandon", Qt::BlockingQueuedConnection);
        m_busyProbeRequest = request;
        const auto discovery = discoveryRequest();
        m_busyProbe->start(probeHost, metisPortOrDefault(request.port),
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

void Hl2Backend::armBusyProbeForTest(const RadioConnectRequest& request)
{
    if (!m_busyProbe)
        m_busyProbe = new ReconnectBusyProbe(this);
    m_busyProbeRequest = request;
    m_busyProbe->armForTest([this](std::optional<bool> streaming) { finishBusyProbe(streaming); });
}

void Hl2Backend::finishBusyProbe(std::optional<bool> streaming)
{
    if (!ReconnectBusyProbe::mayProceed(streaming, ReconnectBusyProbe::Silence::Wait)) {
        qCInfo(lcHl2) << "HL2: not reconnecting to" << m_busyProbeRequest.host
                      << (streaming ? "- another client has the radio" : "- no idle answer");
        if (!m_busyWarned) {
            m_busyWarned = true;
            emit configurationWarning(QStringLiteral(
                "HL2: the radio at %1 is not answering, or is in use by another client. "
                "AetherSDR will reconnect once it answers free, without taking it over.")
                .arg(m_busyProbeRequest.host));
        }
        return;
    }
    m_busyWarned = false;
    startConnect(m_busyProbeRequest);
}

void Hl2Backend::startConnect(const RadioConnectRequest& request)
{
    const QHostAddress host(request.host);
    if (host.isNull()) {
        emit connectionError(QStringLiteral("HL2: invalid host '%1'").arg(request.host));
        return;
    }

    setTelemetryPollTarget(host, false);

    if (m_pendingConnect) {
        qCInfo(lcHl2) << "HL2: connect requested while the DSP was still opening"
                      << "— queued behind it";
        ++m_connectGeneration;
        invalidateTxDspConfiguration();
        m_queuedConnect = std::make_unique<RadioConnectRequest>(request);
        return;
    }

    m_passbandDerivedThisConnect = false;

    m_radioSerial = request.serial;
    m_freqCalPpb = Hl2FreqCal::loadPpb(
        RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial));
    m_freqCalScale = Hl2FreqCal::scaleForPpb(m_freqCalPpb);
    if (m_freqCalPpb != 0)
        qCInfo(lcHl2) << "HL2: frequency calibration" << m_freqCalPpb << "ppb"
                      << "— effective clock"
                      << Hl2FreqCal::effectiveClockHz(m_freqCalPpb) << "Hz";
    if (const auto fullScale = Hl2LevelCal::loadFullScaleDbm(
            RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial))) {
        m_dbRef.setFullScaleDbm(*fullScale);
        qCInfo(lcHl2) << "HL2: RX level calibration, full scale" << *fullScale << "dBm";
    } else {
        m_dbRef.clearFullScaleDbm();
    }

    loadBoardIdentity(request.version);
    normalizeCl1Calibration("restored settings disagree");

    m_codecHavePrev = false;
    if (m_hw != Hl2HardwareOptions{})
        qCInfo(lcHl2) << "HL2 hardware options: codec=" << static_cast<int>(m_hw.codec)
                      << "dither=" << m_hw.ditherBitOnWire()
                      << "random=" << m_hw.randomBit
                      << "filterBoard=" << static_cast<int>(m_hw.filterBoard)
                      << "n2adrHpf=" << m_hw.n2adrHpf
                      << "cl1=" << m_hw.cl1RefClock
                      << "atuGateware=" << m_hw.atuGateware;

    m_notches.clear();
    m_notchesEnabled = true;
    m_sessionReplayPending = true;

    if (const double remembered = Hl2Settings::spanMhz(); remembered > 0.0)
        m_sampleRateHz = nearestIqSampleRateHz(remembered * 1.0e6);

    if (m_haveRestoredState && m_restoredState.sampleRateHz > 0)
        m_sampleRateHz = m_restoredState.sampleRateHz;

    if (request.params.contains(QStringLiteral("sampleRateHz")))
        m_sampleRateHz = request.params.value(QStringLiteral("sampleRateHz")).toInt();
    if (request.params.contains(QStringLiteral("lnaGainDb")))
        m_lnaGainDb = request.params.value(QStringLiteral("lnaGainDb")).toInt();
    double startFreqHz = 10'000'000.0;
    if (m_haveRestoredState && m_restoredState.rfFrequencyHz > 0.0)
        startFreqHz = m_restoredState.rfFrequencyHz;
    if (request.params.contains(QStringLiteral("rxFrequencyHz")))
        startFreqHz = request.params.value(QStringLiteral("rxFrequencyHz")).toDouble();

    m_currentBandKey = hl2::bandKeyForHz(startFreqHz);
    {
        const bool paramPresent =
            request.params.contains(QStringLiteral("lnaGainDb"));
        const bool hasStored = m_lnaDbByBand.contains(m_currentBandKey);
        const AetherSDR::hl2::ConnectLna seed = AetherSDR::hl2::connectLna(
            m_haveRestoredState, hasStored,
            m_lnaDbByBand.value(m_currentBandKey, hl2::kLnaDefaultGainDb),
            paramPresent,
            request.params.value(QStringLiteral("lnaGainDb")).toInt(),
            hl2::kLnaDefaultGainDb, kLnaGainMinDb, kLnaGainMaxDb);
        if (m_haveRestoredState || paramPresent) {
            m_lnaGainDb = seed.liveDb;
        }
        m_lnaSessionPin = seed.sessionPin;
        if (m_lnaSessionPin) {
            qCInfo(lcHl2) << "HL2: lnaGainDb param pins" << m_lnaGainDb
                          << "dB for this session;" << m_currentBandKey
                          << "keeps its stored"
                          << m_lnaDbByBand.value(m_currentBandKey) << "dB";
        }
    }
    seedConnectDrive();

    m_requestedNumRx = 1;
    if (request.params.contains(QStringLiteral("numRx")))
        m_requestedNumRx = request.params.value(QStringLiteral("numRx")).toInt();
    if (m_requestedNumRx < 1)
        m_requestedNumRx = 1;

    const int rateLimited = maxReceiversAtRate(m_sampleRateHz, m_requestedNumRx);
    if (rateLimited < m_requestedNumRx) {
        qCInfo(lcHl2) << "HL2: link budget at" << m_sampleRateHz
                      << "Hz allows" << rateLimited << "receiver(s), not"
                      << m_requestedNumRx
                      << QString::asprintf("(%.1f Mbit/s)",
                             ep6BitsPerSecond(m_sampleRateHz, m_requestedNumRx) / 1e6);
    }

    MetisClient::Params mp;
    mp.host = host;
    mp.port = metisPortOrDefault(request.port);
    if (request.localBindAddress.protocol() == QAbstractSocket::IPv4Protocol)
        mp.localAddress = request.localBindAddress;
    mp.sampleRate = sampleRateEnum(m_sampleRateHz);
    m_rateLedger.commit(m_sampleRateHz);
    mp.rxFrequencyHz = ncoCommandHz(startFreqHz);
    mp.lnaGainDb = lnaEffectiveDb();
    mp.numRx = rateLimited;
    m_boardMaxRx = request.params.value(QStringLiteral("boardMaxRx")).toInt();
    if (m_boardMaxRx <= 0) {
        QMetaObject::invokeMethod(m_metis, [this, &host, &mp] {
            for (const auto& d : m_metis->discover(400, host, mp.port)) {
                if (mp.localAddress.isNull())
                    mp.localAddress = d.localAddress;
                if (d.reply.numRx > 0) {
                    m_boardMaxRx = d.reply.numRx;
                    break;
                }
            }
        }, Qt::BlockingQueuedConnection);
    }
    if (m_boardMaxRx <= 0) {
        m_boardMaxRx = kAssumedBoardMaxRx;
        qCInfo(lcHl2) << "HL2: board did not report a receiver count — assuming"
                      << m_boardMaxRx << "(shipping gateware NR)";
    } else {
        qCInfo(lcHl2) << "HL2: board reports" << m_boardMaxRx << "receiver(s)";
    }
    mp.boardMaxRx = m_boardMaxRx;
    applyPureSignalWire(false);
    mp.pureSignal = false;
    loadPureSignalPreferences();
    mp.ocFilterByte = m_hw.ocReceiveByteForHz(startFreqHz);
    m_ocFilterByte = static_cast<int>(mp.ocFilterByte);
    mp.ditherBit   = m_hw.ditherBitOnWire();
    mp.randomBit   = m_hw.randomBit;
    mp.hasCodec    = m_hw.hasLocalCodec();
    mp.codecMicInput = m_hw.hasCodecMicInput();
    mp.codecMicBoost = m_hw.codecMicBoostOnWire();
    mp.gatewareSidetone = m_hw.hasGatewareSidetone();
    mp.sidetoneVolume   = hl2::sidetoneVolumeFor(m_cwSidetoneOn, m_cwMonitorGainPct);
    mp.sidetonePitchHz  = m_cwPitchHz;
    mp.cwHangTimeMs     = m_cwBreakInDelayMs;
    mp.gatewareKeyer    = m_hw.hasGatewareKeyer();
    mp.keyer            = m_cwKeyer;
    mp.cl1RefClock = m_hw.cl1RefClock;
    mp.radioSerial = m_radioSerial;
    mp.txRoute     = m_txRoute;
    qCInfo(lcHl2).nospace()
        << "HL2 band filter: " << QString::asprintf("0x%02X", m_ocFilterByte)
        << " (" << ocFilterName(mp.ocFilterByte) << ") for "
        << QString::number(startFreqHz / 1.0e6, 'f', 6) << " MHz, trigger=connect";
    m_dbRef.setLnaGainDb(lnaEffectiveDb());

    const int actualNumRx = MetisClient::effectiveNumRx(mp);
    mp.numRx = actualNumRx;

    m_txDdc = 0;
    buildReceivers(actualNumRx);
    const bool seedFromMemory =
        request.serial != m_agcSeededSerial || !m_rxCarriedState;
    for (Receiver& r : m_rx) {
        const double carriedNcoHz = r.ncoHz;
        r.sliceFreqHz = startFreqHz;
        r.ncoHz = seedFromMemory ? startFreqHz
                                 : panCentreKeptOrRecentred(r, carriedNcoHz);
    }

    if (seedFromMemory) {
        m_agcSeededSerial = request.serial;
        seedReceiverAgc();
        seedOpenReceiversFromMemory();
    }
    if (!m_rx.empty()) {
        mp.rxFrequencyHz = ncoCommandHz(m_rx.front().ncoHz);
    }

    Hl2RxDsp::Config dc;
    dc.inputSampleRateHz = m_sampleRateHz;
    dc.audioSampleRateHz = 24000;

    const Receiver* txRx = rx(m_txDdc);
    const QString txMode = txRx ? txRx->mode : QStringLiteral("USB");
    Hl2TxDsp::Config tc;
    tc.inputSampleRateHz = 24000;
    tc.outputSampleRateHz = 48000;
    tc.mode = modeFromString(txMode);
    {
        const auto [txLo, txHi] = effectiveTxPassband(txMode);
        tc.filterLowHz  = txLo;
        tc.filterHighHz = txHi;
        m_txPassbandSentLowHz = txLo;
        m_txPassbandSentHighHz = txHi;
    }
    m_alcTargetPeak = tc.alcTargetPeak;
    m_txStagesWanted = {};
    {
        const WdspChannel::TxVoiceStages wanted = hl2TxVoiceStagesFrom(
            TxProcessingSettings::load(RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial)));
        std::string why;
        if (WdspChannel::txVoiceStagesValid(wanted, tc.outputSampleRateHz, &why)) {
            tc.txStages = wanted;
            m_txStagesWanted = wanted;
        } else {
            qCWarning(lcHl2Tx) << "HL2: TxProcessing settings refused by the modulator,"
                                  " no voice stages requested:" << QString::fromStdString(why);
        }
    }

    {
        TransmitDelta delta;
        delta.txFilterLow = tc.filterLowHz;
        delta.txFilterHigh = tc.filterHighHz;
        delta.micBoost = m_hw.codecMicBoostOnWire();
        emit transmitChanged(delta);
    }

    m_pendingConnect = std::make_unique<PendingConnect>();
    m_pendingConnect->mp = mp;
    m_pendingConnect->dc = dc;
    m_pendingConnect->tc = tc;
    m_pendingConnect->actualNumRx = actualNumRx;
    m_pendingConnect->generation = ++m_connectGeneration;
    beginDspSetup();
}

void Hl2Backend::beginDspSetup()
{
    if (!m_pendingConnect)
        return;

    const int actualNumRx = m_pendingConnect->actualNumRx;
    Hl2TxDsp* const txDsp = m_txAllowed ? m_txDsp : nullptr;
    const int total = actualNumRx + (txDsp ? 1 : 0);

    std::vector<Hl2RxDsp*> chains;
    chains.reserve(static_cast<std::size_t>(actualNumRx));
    std::vector<Hl2RxDsp::Config> configs;
    configs.reserve(static_cast<std::size_t>(actualNumRx));
    for (int i = 0; i < actualNumRx; ++i) {
        Receiver& r = m_rx[static_cast<std::size_t>(i)];
        Hl2RxDsp::Config dc = m_pendingConnect->dc;
        dc.mode = modeFromString(r.mode);
        std::tie(dc.filterLowHz, dc.filterHighHz) = dspFilterHz(r);
        dc.agcMode = wdspAgcMode(r.agcMode);
        dc.maximumAgcGainDb = m_dbRef.agcCeilingDb(r.agcThresholdDb);
        chains.push_back(r.dsp);
        configs.push_back(dc);
    }

    emit dspSetupProgress(tr("Preparing the receive chain…"), 0, total);
    qCInfo(lcHl2) << "HL2 DSP setup: opening" << total << "receive chain(s)";
    m_pendingConnect->clock.start();
    armDspSetupWatchdog();

    const Hl2TxDsp::Config tc = m_pendingConnect->tc;
    QPointer<Hl2Backend> self(this);

    QMetaObject::invokeMethod(chains.empty() ? static_cast<QObject*>(m_txDsp)
                                             : static_cast<QObject*>(chains.front()),
        [self, chains, configs, tc, txDsp, total] {
        DspSetupResult result;
        result.rxOk.resize(chains.size(), false);
        result.rxChannelId.resize(chains.size(), -1);
        result.rxErr.resize(chains.size());
        for (std::size_t i = 0; i < chains.size(); ++i) {
            if (self) {
                const int done = static_cast<int>(i);
                const QString stage = tr("Preparing the receive chain…");
                QMetaObject::invokeMethod(self, [self, stage, done, total] {
                    if (self)
                        emit self->dspSetupProgress(stage, done, total);
                }, Qt::QueuedConnection);
            }
            std::string err;
            result.rxOk[i] = chains[i]->configure(configs[i], &err);
            result.rxErr[i] = err;
            if (result.rxOk[i])
                result.rxChannelId[i] = chains[i]->wdspChannelId();
            else
                break;
        }
        if (txDsp && self) {
            const QString stage = tr("Preparing the transmit chain…");
            const int done = static_cast<int>(chains.size());
            QMetaObject::invokeMethod(self, [self, stage, done, total] {
                if (self)
                    emit self->dspSetupProgress(stage, done, total);
            }, Qt::QueuedConnection);
        }
        if (txDsp) {
            result.txOk = txDsp->configure(tc, &result.txErr);
        } else {
            result.txSkipped = true;
        }

        QMetaObject::invokeMethod(self, [self, result] {
            if (self)
                self->finishDspSetup(result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void Hl2Backend::armDspSetupWatchdog()
{
    if (!m_dspSetupWatchdog) {
        m_dspSetupWatchdog = new QTimer(this);
        m_dspSetupWatchdog->setSingleShot(true);
        connect(m_dspSetupWatchdog, &QTimer::timeout, this,
                &Hl2Backend::onDspSetupWatchdog);
    }
    m_dspSetupWatchdog->start(
        static_cast<int>(AetherSDR::hl2::dspSetupNextCheckMs(0)));
}

void Hl2Backend::onDspSetupWatchdog()
{
    if (!m_pendingConnect) {
        return;
    }
    const qint64 elapsed = m_pendingConnect->clock.elapsed();
    switch (AetherSDR::hl2::dspSetupAction(elapsed)) {
    case AetherSDR::hl2::DspSetupAction::None:
        m_dspSetupWatchdog->start(
            static_cast<int>(AetherSDR::hl2::dspSetupNextCheckMs(elapsed)));
        return;
    case AetherSDR::hl2::DspSetupAction::Warn:
        qCWarning(lcHl2) << "HL2 DSP setup: still opening after" << elapsed
                         << "ms — a first open on this machine can be slow;"
                         << "will fail at"
                         << AetherSDR::hl2::kDspSetupFailMs / 1000 << "s";
        m_dspSetupWatchdog->start(
            static_cast<int>(AetherSDR::hl2::dspSetupNextCheckMs(elapsed)));
        return;
    case AetherSDR::hl2::DspSetupAction::Fail:
        break;
    }

    qCWarning(lcHl2) << "HL2 DSP setup: gave up after" << elapsed << "ms";

    ++m_connectGeneration;
    m_pendingConnect->finishSignalled = true;
    invalidateTxDspConfiguration();
    emit connectionError(
        tr("Hermes-Lite 2: the DSP setup did not finish within %1 seconds")
            .arg(AetherSDR::hl2::kDspSetupFailMs / 1000));
    emit dspSetupFinished();
}

void Hl2Backend::finishDspSetup(const DspSetupResult& result)
{
    if (m_dspSetupWatchdog) {
        m_dspSetupWatchdog->stop();
    }
    if (!m_pendingConnect) {
        return;
    }
    qCInfo(lcHl2) << "HL2 DSP setup: chains open after"
                  << m_pendingConnect->clock.elapsed() << "ms";
    if (m_pendingConnect->generation != m_connectGeneration) {
        qCInfo(lcHl2) << "HL2: connect superseded while the DSP was opening —"
                      << "releasing the chains it built";
        const bool alreadyFinished = m_pendingConnect->finishSignalled;
        m_pendingConnect.reset();
        tearDownReceivers();
        if (!alreadyFinished) {
            emit dspSetupFinished();
        }
        if (m_queuedConnect) {
            const RadioConnectRequest queued = *m_queuedConnect;
            m_queuedConnect.reset();
            startConnect(queued);
        }
        return;
    }

    MetisClient::Params mp = m_pendingConnect->mp;
    const int actualNumRx = m_pendingConnect->actualNumRx;
    m_pendingConnect.reset();

    for (int i = 0; i < actualNumRx; ++i) {
        const bool dspOk = result.rxOk[static_cast<std::size_t>(i)];
        const std::string& err = result.rxErr[static_cast<std::size_t>(i)];
        if (!dspOk) {
            if (i == 0) {
                invalidateTxDspConfiguration();
                for (int k = 0; k < actualNumRx; ++k) {
                    if (const Hl2ReceiverIds* gone = m_ids.byDdc(k)) {
                        withdrawSliceLevelMeter(gone->uiNumber);
                    }
                }
                emit connectionError(
                    QStringLiteral("HL2 DSP: %1").arg(QString::fromStdString(err)));
                emit dspSetupFinished();
                return;
            }
            qCWarning(lcHl2) << "HL2: receiver" << i << "DSP failed —"
                             << QString::fromStdString(err)
                             << "; running" << i << "receiver(s)";
            for (int k = i; k < actualNumRx; ++k) {
                if (const Hl2ReceiverIds* gone = m_ids.byDdc(k)) {
                    withdrawSliceLevelMeter(gone->uiNumber);
                }
            }
            std::vector<Hl2RxDsp*> doomed;
            for (int k = i; k < actualNumRx; ++k) {
                if (Hl2RxDsp* d = m_rx[static_cast<std::size_t>(k)].dsp) {
                    doomed.push_back(d);
                    m_rx[static_cast<std::size_t>(k)].dsp = nullptr;
                }
            }
            m_rx.resize(static_cast<std::size_t>(i));
            publishIoDsps();
            for (Hl2RxDsp* d : doomed) {
                d->disconnect(this);
                d->deleteLater();
            }
            mp.numRx = i;
            m_ids.truncate(i);
            break;
        }
        if (auto* ids = m_ids.mutableByDdc(i)) {
            ids->dspChannel = result.rxChannelId[static_cast<std::size_t>(i)];
            ids->analyzerId = i;
        }
    }
    if (result.txSkipped) {
        qCInfo(lcHl2) << "HL2 DSP setup: no transmit chain (receive only)";
    } else if (!result.txOk) {
        qWarning() << "Hl2Backend: TX DSP unavailable —"
                   << QString::fromStdString(result.txErr) << "(receive is unaffected)";
    }

    bool started = false;
    const int cwEdgeLeadMs = Hl2Settings::cwEdgeLeadMs();
    QMetaObject::invokeMethod(m_metis, [this, &mp, &started, cwEdgeLeadMs] {
        m_metis->setCwEdgeLeadMs(cwEdgeLeadMs);
        started = m_metis->start(mp);
    }, Qt::BlockingQueuedConnection);
    if (!started) {
        tearDownReceivers();
        emit connectionError(QStringLiteral("HL2: could not open the UDP socket"));
        emit dspSetupFinished();
        return;
    }
    for (std::size_t i = 1; i < m_rx.size(); ++i) {
        QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
            Q_ARG(int, static_cast<int>(i)),
            Q_ARG(std::uint32_t, ncoCommandHz(m_rx[i].ncoHz)));
    }

    setTxDriveLevel(0);
    requestDspChainsPublish();
    emit dspSetupFinished();

}

void Hl2Backend::invalidateTxDspConfiguration()
{
    if (!m_txDsp) {
        return;
    }
    withdrawCachedTxChain();
    if (!m_ioThread || !m_ioThread->isRunning()
        || QThread::currentThread() == m_txDsp->thread()) {
        m_txDsp->invalidateConfiguration();
        return;
    }
    QMetaObject::invokeMethod(m_txDsp, [dsp = m_txDsp] {
        dsp->invalidateConfiguration();
    }, Qt::QueuedConnection);
}

void Hl2Backend::disconnectRadio()
{
    if (m_busyProbe)
        m_busyProbe->cancel();
    retirePcmStreams();
    invalidateTxDspConfiguration();
    ++m_connectGeneration;
    if (m_dspSetupWatchdog) {
        m_dspSetupWatchdog->stop();
    }

    m_queuedConnect.reset();
    cancelTxTail();

    if (m_metis)
        QMetaObject::invokeMethod(m_metis, "stop");
}

bool Hl2Backend::isConnected() const
{
    return m_connected;
}

QString Hl2Backend::sliceMeterName(int uiNumber)
{
    return uiNumber == 0 ? QStringLiteral("SLC:LEVEL")
                         : QStringLiteral("SLC%1:LEVEL").arg(uiNumber);
}

int Hl2Backend::sliceLevelMeterIndex(int uiNumber)
{
    return uiNumber == 0 ? 1 : kSliceLevelMeterBase + uiNumber;
}

void Hl2Backend::defineSliceLevelMeter(int uiNumber)
{
    if (uiNumber <= 0) {
        return;
    }
    MeterDef d;
    d.index = sliceLevelMeterIndex(uiNumber);
    d.source = QStringLiteral("SLC");
    d.sourceIndex = uiNumber;
    d.name = QStringLiteral("LEVEL");
    d.unit = QStringLiteral("dBm");
    d.low = -140.0;
    d.high = 0.0;
    d.description = QStringLiteral("Receive signal level, receiver %1").arg(uiNumber + 1);
    emit meterDefined(d);
}

void Hl2Backend::withdrawSliceLevelMeter(int uiNumber)
{
    if (uiNumber <= 0) {
        return;
    }
    emit meterRemoved(sliceLevelMeterIndex(uiNumber));
}

void Hl2Backend::setSliceFrequency(int sliceId, double hz)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    r->sliceFreqHz = hz;

    const double halfSpanHz = static_cast<double>(m_sampleRateHz) / 2.0;
    const double usableHz = halfSpanHz * kUsablePassbandFraction;
    const double tunedHz = rxTunedHz(*r);
    const bool ritApplies = (tunedHz != r->sliceFreqHz);
    const bool outsideWindow = std::abs(tunedHz - r->ncoHz) > usableHz;
    const bool ritReturn = !outsideWindow && !ritApplies && r->ncoMovedForRit;
    if (outsideWindow || ritReturn) {
        r->ncoMovedForRit = outsideWindow && ritApplies
            && std::abs(r->sliceFreqHz - r->ncoHz) <= usableHz;
        r->ncoHz = tunedHz;
        if (m_metis)
            QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
                Q_ARG(int, ddc),
                Q_ARG(std::uint32_t, ncoCommandHz(tunedHz)));
        pushNotchTune(*r);
        dropPanAverage(*r);
        restartPanDc(*r);
    }

    if (r->dsp)
        QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(*r)));

    if (ddc == m_txDdc) {
        setTxFrequency(r->sliceFreqHz);
        applyPerBandStateFor(r->sliceFreqHz, "tune");
    }

    applyBandFilter("tune");
    publishWideState();

    emitSliceState(ddc);
    emitPanState(ddc);
    notifyOperatingStateChanged();
}

bool Hl2Backend::followModeAgc(Receiver& r, const QString& previousMode)
{
    const bool wasDigital = isDigitalDataMode(previousMode);
    const bool isDigital = isDigitalDataMode(r.mode);
    if (isDigital && !wasDigital) {
        r.agcModeBeforeDigital = r.agcMode;
        r.agcMode = QStringLiteral("off");
        return true;
    }
    if (wasDigital && !isDigital && !r.agcModeBeforeDigital.isEmpty()) {
        r.agcMode = r.agcModeBeforeDigital;
        r.agcModeBeforeDigital.clear();
        return true;
    }
    return false;
}

void Hl2Backend::setSliceMode(int sliceId, const QString& requested)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;

    if (!isKnownModeString(requested)) {
        qCWarning(lcHl2) << "HL2: refusing mode" << requested
                         << "- this radio demodulates only" << publishedModeStrings();
        emitSliceState(ddc);
        return;
    }
    const QString mode = canonicalOfferedMode(requested);
    if (ddc == m_txDdc && transmitKeyed()) {
        if (r->mode.compare(mode, Qt::CaseInsensitive) != 0) {
            refuseTransmitChangeWhileKeyed(sliceId, tr("Mode can't change while transmitting."));
        }
        emitSliceState(ddc);
        return;
    }

    const QString previous = r->mode;
    r->mode = mode;
    const WdspChannel::Mode wdsp = modeFromString(mode);

    if (!previous.isEmpty() && previous.compare(mode, Qt::CaseInsensitive) != 0) {
        const auto [lo, hi] = isRttyMode(mode) ? rttyPassbandHz(r->rttyShiftHz)
                                               : defaultPassbandForMode(mode);
        r->filterLowHz  = lo;
        r->filterHighHz = hi;
    }

    if (followModeAgc(*r, previous) && r->dsp) {
        QMetaObject::invokeMethod(r->dsp, "setAgc", Qt::QueuedConnection,
            Q_ARG(int, wdspAgcMode(r->agcMode)),
            Q_ARG(double, m_dbRef.agcCeilingDb(r->agcThresholdDb)));
    }

    if (r->dsp) {
        const auto [dspLo, dspHi] = dspFilterHz(*r);
        QMetaObject::invokeMethod(r->dsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode, wdsp));
        QMetaObject::invokeMethod(r->dsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, dspLo), Q_ARG(double, dspHi));
        QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(*r)));
    }

    if (m_txDsp && ddc == m_txDdc) {
        QMetaObject::invokeMethod(m_txDsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode, wdsp));
        pushTxPassband(mode);
    }
    requestDspChainsPublish();
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceFilter(int sliceId, int lowHz, int highHz)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    r->filterLowHz = lowHz;
    r->filterHighHz = highHz;
    if (r->dsp) {
        const auto [dspLo, dspHi] = dspFilterHz(*r);
        QMetaObject::invokeMethod(r->dsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, dspLo), Q_ARG(double, dspHi));
        requestDspChainsPublish();
    }
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceAgc(int sliceId, const QString& mode, int thresholdDb)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    const QString m = mode.trimmed().toLower();

    if (!m.isEmpty() && isKnownAgcModeString(m)) {
        if (m != r->agcMode) {
            r->agcModeBeforeDigital.clear();
        }
        r->agcMode = m;
    } else if (!m.isEmpty()) {
        qCWarning(lcHl2) << "HL2: ignoring unknown AGC mode" << mode
                         << "- keeping" << r->agcMode;
    }
    r->agcThresholdDb = qBound(0, thresholdDb, 100);
    m_agcMode = r->agcModeBeforeDigital.isEmpty() ? r->agcMode
                                                  : r->agcModeBeforeDigital;
    m_agcThresholdDb = r->agcThresholdDb;
    const double ceilingDb = m_dbRef.agcCeilingDb(r->agcThresholdDb);
    if (r->dsp) {
        QMetaObject::invokeMethod(r->dsp, "setAgc", Qt::QueuedConnection,
            Q_ARG(int, wdspAgcMode(r->agcMode)), Q_ARG(double, ceilingDb));
        requestDspChainsPublish();
    }
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceNoiseBlanker(int sliceId, AetherSDR::NoiseBlankerKind kind,
                                      int level, AetherSDR::NoiseBlankerFill fill)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    const bool kindChanged = r->nbKind != kind;
    r->nbKind = kind;
    r->nbLevel = qBound(0, level, 100);
    r->nbFill = fill;
    pushNoiseBlanker(*r);
    if (kindChanged) {
        r->nbEchoPending = true;
        emitSliceState(ddc);
    }
    notifyOperatingStateChanged();
}

ReceiveDispatch Hl2Backend::requestSliceControl(int sliceId, const SliceControlRequest& request)
{
    using Field = SliceControlRequest::Field;
    if (!request.valid() || !rx(ddcForSlice(sliceId))) { return ReceiveDispatch::Unsupported; }
    switch (request.field) {
    case Field::Rit: case Field::Xit: {
        const IncrementalTuning tuning = std::get<IncrementalTuning>(request.value);
        const int ddc = ddcForSlice(sliceId);
        Receiver* receiver = rx(ddc);
        const int hz = clampRitXit(request.field == Field::Rit ? "RIT" : "XIT", tuning.hz);
        const QPointer<Hl2Backend> alive(this);
        if (request.field == Field::Rit) {
            if (receiver->ritOn == tuning.enabled && receiver->ritHz == hz && hz == tuning.hz) {
                return ReceiveDispatch::Dispatched;
            }
            const bool moves = (receiver->ritOn ? receiver->ritHz : 0) != (tuning.enabled ? hz : 0);
            receiver->ritOn = tuning.enabled;
            receiver->ritHz = hz;
            logRitXit("RIT", ddc, receiver->ritOn, receiver->ritHz);
            if (moves) { retuneReceiver(ddc); }
            else { emitSliceState(ddc); }
        } else {
            if (receiver->xitOn == tuning.enabled && receiver->xitHz == hz && hz == tuning.hz) {
                return ReceiveDispatch::Dispatched;
            }
            const bool moves = (receiver->xitOn ? receiver->xitHz : 0) != (tuning.enabled ? hz : 0);
            receiver->xitOn = tuning.enabled;
            receiver->xitHz = hz;
            logRitXit("XIT", ddc, receiver->xitOn, receiver->xitHz);
            if (moves && ddc == m_txDdc) { setTxFrequency(receiver->sliceFreqHz); }
            emitSliceState(ddc);
        }
        if (alive) { notifyOperatingStateChanged(); }
        break;
    }
    case Field::ActiveSlice:
        if (std::get<bool>(request.value)) { setActiveSlice(sliceId); }
        break;
    case Field::TxSlice:
        if (std::get<bool>(request.value)) { setTxSlice(sliceId); }
        break;
    case Field::TxAntenna: {
        const ReceiveDispatch result = requestTxRoute(std::get<QString>(request.value));
        QMetaObject::invokeMethod(this, [this] { emitAllSliceState(); }, Qt::QueuedConnection);
        return result;
    }
    case Field::RttyMark: case Field::RttyShift:
        return setRttyTone(sliceId, request.field == Field::RttyMark,
                           std::get<int>(request.value));
    case Field::DaxChannel: case Field::DiglOffset: case Field::DiguOffset:
    case Field::Record: case Field::Play: case Field::FmToneMode:
    case Field::FmToneValue: case Field::FmRxToneValue: case Field::FmDtcs:
    case Field::RepeaterDirection: case Field::RepeaterOffset: case Field::TxOffset:
    case Field::FmDeviation: case Field::RfGain: case Field::Diversity:
    case Field::EscEnabled: case Field::EscGain: case Field::EscPhase:
    case Field::RepeaterRecall: case Field::Count:
        return ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch Hl2Backend::requestTransmitControl(const TransmitControlRequest& request,
                                               TunePowerContext context)
{
    using Field = TransmitControlRequest::Field;
    if (!request.valid()) { return ReceiveDispatch::Unsupported; }
    switch (request.field) {
    case Field::RfPower: setTxPower(std::get<int>(request.value)); break;
    case Field::TunePower:
        if (context == TunePowerContext::Deferred) {
            if (recordTunePower(std::get<int>(request.value))) { notifyOperatingStateChanged(); }
            return ReceiveDispatch::LocalOnly;
        }
        if (context != TunePowerContext::LiveLocalCarrier || !m_tuning
            || !TxCoordinator::Command{m_tuneOperation, true}.permitsDispatch(TxCoordinator::monotonicMs())) {
            return ReceiveDispatch::Unsupported;
        }
        setTunePower(std::get<int>(request.value)); break;
    case Field::MicGain: setMicGain(std::get<int>(request.value)); break;
    case Field::CwPitch: setCwPitch(std::get<int>(request.value)); break;
    case Field::Filter: {
        const TxPassband filter = std::get<TxPassband>(request.value);
        setTxFilter(filter.lowHz, filter.highHz); break;
    }
    case Field::CwSidetone:
        m_cwSidetoneOn = std::get<bool>(request.value);
        pushGatewareSidetone();
        return ReceiveDispatch::LocalOnly;
    case Field::CwMonitorGain:
        m_cwMonitorGainPct = std::get<int>(request.value);
        pushGatewareSidetone();
        return ReceiveDispatch::LocalOnly;
    case Field::CwSpeed:
        m_cwKeyer.speedWpm = std::get<int>(request.value);
        pushGatewareKeyer();
        return ReceiveDispatch::LocalOnly;
    case Field::CwIambic:
        m_cwKeyer.iambic = std::get<bool>(request.value);
        pushGatewareKeyer();
        return ReceiveDispatch::LocalOnly;
    case Field::CwIambicMode:
        m_cwKeyer.iambicMode = std::get<int>(request.value);
        pushGatewareKeyer();
        return ReceiveDispatch::LocalOnly;
    case Field::CwSwap:
        m_cwKeyer.swapPaddles = std::get<bool>(request.value);
        pushGatewareKeyer();
        return ReceiveDispatch::LocalOnly;
    case Field::CwDelay:
        m_cwBreakInDelayMs = std::get<int>(request.value);
        pushGatewareSidetone();
        return ReceiveDispatch::LocalOnly;
    case Field::ProcessorEnabled: case Field::ProcessorLevel:
    case Field::CwBreakIn: case Field::CwMonitorPan:
        return ReceiveDispatch::LocalOnly;
    case Field::MicInput: {
        const std::optional<hl2::MicSource> next =
            hl2::micSourceFor(std::get<QString>(request.value), m_hw.hasCodecMicInput());
        if (!next) {
            return ReceiveDispatch::Unsupported;
        }
        selectMicSource(*next);
        return ReceiveDispatch::LocalOnly;
    }
    case Field::MicBoost:
        if (!m_hw.hasCodecMicInput()) {
            return ReceiveDispatch::Unsupported;
        }
        setCodecMicBoost(std::get<bool>(request.value));
        return ReceiveDispatch::LocalOnly;
    case Field::TuneMode: case Field::MicAccessory: case Field::Dax:
    case Field::MonitorEnabled: case Field::MonitorLevel: case Field::VoxEnabled:
    case Field::VoxLevel: case Field::VoxDelay:
    case Field::MicBias: case Field::AmCarrier: case Field::ExpanderEnabled:
    case Field::ExpanderLevel: case Field::CwlEnabled: case Field::TxProfile:
    case Field::MicProfile: case Field::ApdEnabled: case Field::ApdSampler:
    case Field::ApdReset: case Field::AtuMemories: case Field::AtuClear:
    case Field::PttMicOverride: case Field::Count:
        return ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch Hl2Backend::requestSliceDsp(int sliceId, const SliceDspRequest& request)
{
    if (!request.valid() || !rx(ddcForSlice(sliceId))) {
        return ReceiveDispatch::Unsupported;
    }
    switch (request.feature) {
    case SliceDspRequest::Feature::Nb:
        setSliceNoiseBlanker(sliceId, request.requestedBlanker(), request.level, request.fill);
        break;
    case SliceDspRequest::Feature::Apf:
        setSliceApf(sliceId, request.enabled, request.level);
        break;
    case SliceDspRequest::Feature::Nr:
    case SliceDspRequest::Feature::Anf:
        setSliceChannelNoiseFilter(sliceId, request);
        break;
    default:
        return ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Dispatched;
}

void Hl2Backend::setSliceChannelNoiseFilter(int sliceId, const SliceDspRequest& request)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r) {
        return;
    }
    const bool nr = request.feature == SliceDspRequest::Feature::Nr;
    bool& on = nr ? r->nrOn : r->anfOn;
    int& level = nr ? r->nrLevel : r->anfLevel;
    if (request.field == SliceDspRequest::Field::Enabled) {
        on = request.enabled;
    } else {
        level = qBound(0, request.level, 100);
    }
    if (r->dsp) {
        QMetaObject::invokeMethod(r->dsp, nr ? "setNoiseReduction" : "setAutoNotch",
            Qt::QueuedConnection, Q_ARG(bool, on), Q_ARG(int, level));
        requestDspChainsPublish();
    }
    (nr ? r->nrEchoPending : r->anfEchoPending) = true;
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

ReceiveDispatch Hl2Backend::requestSliceSquelch(int sliceId, const SliceSquelchRequest& request)
{
    if (request.kind != SliceSquelchRequest::Kind::Manual) {
        return ReceiveDispatch::Unsupported;
    }
    if (!request.valid() || !rx(ddcForSlice(sliceId))) {
        return ReceiveDispatch::Unsupported;
    }
    setSliceSquelch(sliceId, request.enabled, request.level);
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch Hl2Backend::requestSliceRxAntenna(int sliceId, const QString& antenna)
{
    const int ddc = ddcForSlice(sliceId);
    if (!rx(ddc)) {
        return ReceiveDispatch::Unsupported;
    }
    emitSliceState(ddc, true);
    return antenna == QLatin1String("ANT") ? ReceiveDispatch::LocalOnly
                                           : ReceiveDispatch::Unsupported;
}

bool Hl2Backend::setSliceIqTap(int sliceId, bool on)
{
    const auto* ids = m_ids.byUi(sliceId);
    Receiver* r = ids ? rx(ids->ddcIndex) : nullptr;
    if (on && !r) {
        return false;
    }
    if (on) {
        m_iqTapUis.insert(sliceId);
    } else {
        m_iqTapUis.remove(sliceId);
    }
    if (r && r->dsp) {
        r->dsp->setIqTap(on);
    }
    return true;
}

ReceiveDispatch Hl2Backend::requestSliceAudio(int sliceId, const SliceAudioRequest& request)
{
    if (!request.valid() || request.origin != SliceAudioRequest::Origin::Operator
        || !rx(ddcForSlice(sliceId))) {
        return ReceiveDispatch::Unsupported;
    }
    switch (request.field) {
    case SliceAudioRequest::Field::Gain: setSliceAudioGain(sliceId, request.value); break;
    case SliceAudioRequest::Field::Mute: setSliceAudioMute(sliceId, request.value != 0); break;
    case SliceAudioRequest::Field::Pan: setSliceAudioPan(sliceId, request.value); break;
    }
    return ReceiveDispatch::Dispatched;
}

void Hl2Backend::setSliceApf(int sliceId, bool on, int level)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    r->apfOn = on;
    r->apfLevel = qBound(0, level, 100);
    pushApf(*r);
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::requestSliceAgc(int sliceId, const SliceAgcRequest& request)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (request.field != SliceAgcRequest::Field::OffLevel) {
        if (r && request.field == SliceAgcRequest::Field::Mode
            && request.origin == SliceAgcRequest::Origin::Recall
            && isDigitalDataMode(r->mode)) {
            emitSliceState(ddc);
            return;
        }
        IRadioBackend::requestSliceAgc(sliceId, request);
        return;
    }
    if (!r)
        return;
    r->agcOffLevel = qBound(0, request.offLevel, 100);
    pushAgcOffLevel(*r);
    emitSliceState(ddc);
    rememberAgcOffLevel(ddc, r->agcOffLevel);
    m_agcOffLevelsLive = true;
    notifyOperatingStateChanged();
}

int Hl2Backend::rememberedAgcOffLevel(int receiverIndex) const
{
    return receiverIndex >= 0 && receiverIndex < m_agcOffLevels.size()
               ? m_agcOffLevels.at(receiverIndex) : -1;
}

void Hl2Backend::rememberAgcOffLevel(int receiverIndex, int level)
{
    if (receiverIndex < 0 || receiverIndex >= kMaxReceivers)
        return;
    while (m_agcOffLevels.size() <= receiverIndex)
        m_agcOffLevels.append(-1);
    m_agcOffLevels[receiverIndex] = level;
}

void Hl2Backend::setSliceSquelch(int sliceId, bool on, int level)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    r->squelchOn = on;
    r->squelchLevel = qBound(0, level, 100);
    pushSquelch(*r);
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceAudioMute(int sliceId, bool mute)
{
    Receiver* r = rx(ddcForSlice(sliceId));
    if (!r || r->audioMuted == mute)
        return;
    r->audioMuted = mute;
    const int ddc = ddcForSlice(sliceId);
    if (ddc >= 0 && static_cast<std::size_t>(ddc) < m_mixPending.size())
        m_mixPending[static_cast<std::size_t>(ddc)].clear();
    qCDebug(lcHl2) << "HL2: slice" << sliceId << (mute ? "muted" : "unmuted");
    emitSliceState(ddc);
}

void Hl2Backend::setSliceAudioGain(int sliceId, int gainPercent)
{
    Receiver* r = rx(ddcForSlice(sliceId));
    if (!r)
        return;
    const float scaled = std::clamp(gainPercent, 0, 100) / 100.0f;
    if (r->audioGain == scaled) {
        return;
    }
    r->audioGain = scaled;
    emitSliceState(ddcForSlice(sliceId));
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceAudioPan(int sliceId, int panPercent)
{
    Receiver* r = rx(ddcForSlice(sliceId));
    if (!r)
        return;
    const int clamped = std::clamp(panPercent, 0, 100);
    if (clamped == r->audioPanPercent) {
        return;
    }
    r->audioPanPercent = clamped;
    notifyOperatingStateChanged();
}

void Hl2Backend::setActiveSlice(int sliceId)
{
    const int ddc = ddcForSlice(sliceId);
    if (!rx(ddc)) {
        qCWarning(lcHl2) << "HL2: cannot activate slice" << sliceId << "— no such receiver";
        return;
    }
    if (ddc == m_activeDdc) {
        emitSliceState(ddc);
        return;
    }

    const int previous = m_activeDdc;
    m_activeDdc = ddc;

    emitSliceState(previous);
    emitSliceState(ddc);
}

bool Hl2Backend::refuseTransmitChangeWhileKeyed(int sliceId, const QString& message)
{
    if (!transmitKeyed()) {
        return false;
    }
    qCWarning(lcHl2).noquote() << "HL2: refused while transmitting (slice" << sliceId << "):"
                               << message;
    emit transmitChangeRefused(sliceId, message);
    return true;
}

ReceiveDispatch Hl2Backend::requestTxSlice(int sliceId, bool enabled,
                                           const RadioControlCompletion& completion,
                                           const RadioControlFence& current)
{
    const int ddc = ddcForSlice(sliceId);
    if (enabled && transmitKeyed() && ddc >= 0 && ddc != m_txDdc) {
        if (current && !current()) { return ReceiveDispatch::Unsupported; }
        setTxSlice(sliceId);
        if (completion) {
            completion({RadioControlReply::Kind::Refused, RadioControlReply::kRefusedWhileKeyed,
                        QStringLiteral("TX slice can't change while transmitting.")});
        }
        return ReceiveDispatch::LocalOnly;
    }
    return IRadioBackend::requestTxSlice(sliceId, enabled, completion, current);
}

void Hl2Backend::setTxSlice(int sliceId)
{
    const int ddc = ddcForSlice(sliceId);
    const Receiver* r = rx(ddc);
    if (!r) {
        qCWarning(lcHl2) << "HL2: cannot move transmit to slice" << sliceId
                         << "— no such receiver";
        return;
    }
    if (ddc != m_txDdc
        && refuseTransmitChangeWhileKeyed(sliceId, tr("TX slice can't change while transmitting."))) {
        emitSliceState(ddc);
        emitSliceState(m_txDdc);
        return;
    }
    if (ddc == m_txDdc) {
        emitSliceState(ddc);
        return;
    }

    const int previous = m_txDdc;
    m_txDdc = ddc;
    qCInfo(lcHl2) << "HL2: transmit moves from DDC" << previous << "to" << ddc
                  << "(slice" << sliceId << ")";

    setTxFrequency(r->sliceFreqHz);
    applyPerBandStateFor(r->sliceFreqHz, "tx slice move");
    if (m_txDsp) {
        QMetaObject::invokeMethod(m_txDsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode, modeFromString(r->mode)));
        pushTxPassband(r->mode);
    }
    applyBandFilter("tx slice");
    publishWideState();

    emitSliceState(previous);
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

int Hl2Backend::notchIndexFor(int notchId) const
{
    for (std::size_t index = 0; index < m_notches.size(); ++index) {
        if (m_notches[index].id == notchId)
            return static_cast<int>(index);
    }
    return -1;
}

void Hl2Backend::pushNotchTune(const Receiver& r)
{
    if (r.dsp)
        QMetaObject::invokeMethod(r.dsp, "setNotchTuneFrequency", Qt::QueuedConnection,
            Q_ARG(double, r.ncoHz));
}

void Hl2Backend::pushNoiseBlanker(const Receiver& r)
{
    if (!r.dsp)
        return;
    QMetaObject::invokeMethod(r.dsp, "setNoiseBlanker", Qt::QueuedConnection,
        Q_ARG(WdspChannel::NoiseBlanker, AetherSDR::toWdsp(r.nbKind)),
        Q_ARG(int, r.nbLevel),
        Q_ARG(WdspChannel::NoiseBlankerFill, AetherSDR::toWdsp(r.nbFill)));
    requestDspChainsPublish();
}

void Hl2Backend::pushApf(const Receiver& r)
{
    if (!r.dsp)
        return;
    QMetaObject::invokeMethod(r.dsp, "setApf", Qt::QueuedConnection,
        Q_ARG(bool, r.apfOn), Q_ARG(int, r.apfLevel),
        Q_ARG(double, static_cast<double>(m_cwPitchHz)));
    requestDspChainsPublish();
}

void Hl2Backend::pushChannelNoiseFilters(const Receiver& r)
{
    if (!r.dsp) {
        return;
    }
    QMetaObject::invokeMethod(r.dsp, "setNoiseReduction", Qt::QueuedConnection,
        Q_ARG(bool, r.nrOn), Q_ARG(int, r.nrLevel));
    QMetaObject::invokeMethod(r.dsp, "setAutoNotch", Qt::QueuedConnection,
        Q_ARG(bool, r.anfOn), Q_ARG(int, r.anfLevel));
    requestDspChainsPublish();
}

void Hl2Backend::pushAgcOffLevel(const Receiver& r)
{
    if (!r.dsp)
        return;
    QMetaObject::invokeMethod(r.dsp, "setAgcOffLevel", Qt::QueuedConnection,
        Q_ARG(int, r.agcOffLevel));
    requestDspChainsPublish();
}

void Hl2Backend::pushSquelch(const Receiver& r)
{
    if (!r.dsp)
        return;
    QMetaObject::invokeMethod(r.dsp, "setSquelch", Qt::QueuedConnection,
        Q_ARG(bool, r.squelchOn), Q_ARG(int, r.squelchLevel),
        Q_ARG(double, m_dbRef.levelSquelchOffsetDb()));
}

void Hl2Backend::seedNotches(const Receiver& r)
{
    if (!r.dsp)
        return;
    pushNotchTune(r);
    QMetaObject::invokeMethod(r.dsp, "clearNotches", Qt::QueuedConnection);
    for (std::size_t index = 0; index < m_notches.size(); ++index) {
        const NotchRecord& notch = m_notches[index];
        QMetaObject::invokeMethod(r.dsp, "addNotch", Qt::QueuedConnection,
            Q_ARG(int, static_cast<int>(index)), Q_ARG(double, notch.centerHz),
            Q_ARG(double, notch.widthHz), Q_ARG(bool, notch.active));
    }
    QMetaObject::invokeMethod(r.dsp, "setNotchesEnabled", Qt::QueuedConnection,
        Q_ARG(bool, m_notchesEnabled));
    requestDspChainsPublish();
}

void Hl2Backend::createNotch(double centerHz, double widthHz)
{
    if (centerHz <= 0.0 || !std::isfinite(centerHz) || !std::isfinite(widthHz))
        return;
    if (static_cast<int>(m_notches.size()) >= capabilities().maxNotchFilters)
        return;
    const double width = std::max(widthHz, Hl2RxDsp::kMinNotchWidthHz);

    NotchRecord notch;
    notch.id = m_nextNotchId++;
    notch.centerHz = centerHz;
    notch.widthHz = width;
    notch.active = true;
    const int index = static_cast<int>(m_notches.size());
    m_notches.push_back(notch);

    for (const Receiver& r : m_rx) {
        if (!r.dsp)
            continue;
        pushNotchTune(r);
        QMetaObject::invokeMethod(r.dsp, "addNotch", Qt::QueuedConnection,
            Q_ARG(int, index), Q_ARG(double, notch.centerHz),
            Q_ARG(double, notch.widthHz), Q_ARG(bool, notch.active));
    }

    requestDspChainsPublish();
    AetherSDR::NotchDelta delta;
    delta.centerHz = notch.centerHz;
    delta.widthHz = notch.widthHz;
    delta.active = notch.active;
    emit notchChanged(notch.id, delta);
    notifyOperatingStateChanged();
}

void Hl2Backend::setNotch(int notchId, const AetherSDR::NotchDelta& delta)
{
    const int index = notchIndexFor(notchId);
    if (index < 0)
        return;
    NotchRecord& notch = m_notches[static_cast<std::size_t>(index)];

    if (delta.centerHz && std::isfinite(*delta.centerHz))
        notch.centerHz = *delta.centerHz;
    if (delta.widthHz && std::isfinite(*delta.widthHz))
        notch.widthHz = std::max(*delta.widthHz, Hl2RxDsp::kMinNotchWidthHz);
    if (delta.active)
        notch.active = *delta.active;

    for (const Receiver& r : m_rx) {
        if (r.dsp)
            QMetaObject::invokeMethod(r.dsp, "editNotch", Qt::QueuedConnection,
                Q_ARG(int, index), Q_ARG(double, notch.centerHz),
                Q_ARG(double, notch.widthHz), Q_ARG(bool, notch.active));
    }

    requestDspChainsPublish();
    AetherSDR::NotchDelta applied;
    applied.centerHz = notch.centerHz;
    applied.widthHz = notch.widthHz;
    applied.active = notch.active;
    emit notchChanged(notch.id, applied);
    notifyOperatingStateChanged();
}

void Hl2Backend::removeNotch(int notchId)
{
    const int index = notchIndexFor(notchId);
    if (index < 0)
        return;
    m_notches.erase(m_notches.begin() + index);
    for (const Receiver& r : m_rx) {
        if (r.dsp)
            QMetaObject::invokeMethod(r.dsp, "removeNotch", Qt::QueuedConnection,
                Q_ARG(int, index));
    }
    requestDspChainsPublish();
    emit notchRemoved(notchId);
    notifyOperatingStateChanged();
}

void Hl2Backend::setNotchesEnabled(bool on)
{
    m_notchesEnabled = on;
    for (const Receiver& r : m_rx) {
        if (r.dsp)
            QMetaObject::invokeMethod(r.dsp, "setNotchesEnabled", Qt::QueuedConnection,
                Q_ARG(bool, on));
    }
    requestDspChainsPublish();
}

void Hl2Backend::setPanCenter(const QString& panId, double hz, PanCenterIntent)
{
    if (!std::isfinite(hz) || hz <= 0.0)
        return;
    hz = tunablePanCenterHz(hz);
    const int ddc = ddcForPan(panId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    if (hz == r->ncoHz)
        return;
    r->ncoHz = hz;
    r->ncoMovedForRit = false;
    if (m_metis)
        QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
            Q_ARG(int, ddc),
            Q_ARG(std::uint32_t, ncoCommandHz(hz)));
    if (r->dsp)
        QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(*r)));
    pushNotchTune(*r);
    dropPanAverage(*r);
    restartPanDc(*r);
    applyBandFilter("pan");
    publishWideState();
    emitPanState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::setPanBandwidth(const QString& panId, double hz)
{
    if (hz <= 0.0)
        return;
    if (ddcForPan(panId) < 0)
        return;

    if (!m_bandwidthThrottle) {
        m_bandwidthThrottle = new QTimer(this);
        m_bandwidthThrottle->setSingleShot(true);
        m_bandwidthThrottle->setInterval(kBandwidthThrottleMs);
        connect(m_bandwidthThrottle, &QTimer::timeout, this, [this] {
            if (m_pendingBandwidthHz <= 0.0)
                return;
            const double pending = m_pendingBandwidthHz;
            m_pendingBandwidthHz = 0.0;
            applyPanBandwidth(pending);
            m_bandwidthThrottle->start();
        });
    }

    if (m_bandwidthThrottle->isActive()) {
        m_pendingBandwidthHz = hz;
        return;
    }

    applyPanBandwidth(hz);
    m_bandwidthThrottle->start();
}

void Hl2Backend::setPanRfGain(const QString& panId, int gainDb)
{
    if (ddcForPan(panId) < 0)
        return;
    const int clamped = qBound(kLnaGainMinDb, gainDb, kLnaGainMaxDb);

    const bool moved = (clamped != m_lnaGainDb);
    if (moved) {
        applyLnaGainDb(clamped);
        qCInfo(lcHl2) << "HL2 LNA gain:" << m_lnaGainDb << "dB (requested" << gainDb << ")";
    }

    const bool endedPin = m_lnaSessionPin;
    m_lnaSessionPin = false;
    bool recordedBand = false;
    if (!m_currentBandKey.isEmpty()) {
        const auto stored = m_lnaDbByBand.constFind(m_currentBandKey);
        if (stored == m_lnaDbByBand.constEnd() || *stored != m_lnaGainDb) {
            m_lnaDbByBand.insert(m_currentBandKey, m_lnaGainDb);
            recordedBand = true;
        }
    }
    if (moved || endedPin || recordedBand) {
        notifyOperatingStateChanged();
    }
}

void Hl2Backend::applyPanBandwidth(double hz)
{
    const int rate = nearestIqSampleRateHz(hz);
    if (rate == m_sampleRateHz) {
        emitAllPanState();
        return;
    }

    const int previousRate = m_rateLedger.committed();

    const int allowed = maxReceiversAtRate(rate, static_cast<int>(m_rx.size()));
    if (allowed < static_cast<int>(m_rx.size())) {
        qCWarning(lcHl2).nospace()
            << "HL2: refusing " << rate / 1000 << " kHz span — "
            << m_rx.size() << " receivers would need "
            << QString::asprintf("%.1f", ep6BitsPerSecond(rate, static_cast<int>(m_rx.size())) / 1e6)
            << " Mbit/s on a 100BASE-T link (max " << allowed
            << " receivers at this span). Close a receiver to zoom out further.";
        emitAllPanState();
        return;
    }
    if (m_psEnabled && maxReceiversAtRate(rate, 4) < 4) {
        qCWarning(lcHl2).nospace()
            << "HL2: refusing " << rate / 1000 << " kHz span — PureSignal streams"
               " four receivers and they do not fit the link at this span."
               " Turn PureSignal off to zoom out further.";
        emitAllPanState();
        return;
    }

    m_sampleRateHz = rate;

    struct RebuildStep {
        QPointer<Hl2RxDsp> dsp;
        Hl2RxDsp::Config next;
        std::size_t index = 0;
    };
    std::vector<RebuildStep> steps;
    steps.reserve(m_rx.size());
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        Receiver& r = m_rx[i];
        if (!r.dsp)
            continue;
        RebuildStep st;
        st.dsp = r.dsp;
        st.index = i;
        st.next.inputSampleRateHz = m_sampleRateHz;
        st.next.audioSampleRateHz = 24000;
        st.next.mode = modeFromString(r.mode);
        std::tie(st.next.filterLowHz, st.next.filterHighHz) = dspFilterHz(r);
        st.next.agcMode = wdspAgcMode(r.agcMode);
        st.next.maximumAgcGainDb = m_dbRef.agcCeilingDb(r.agcThresholdDb);
        steps.push_back(st);
    }

    const quint64 generation = m_rateLedger.beginCrossing();
    const int targetRate = m_sampleRateHz;

    if (steps.empty()) {
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, "setSampleRate", Qt::QueuedConnection,
                Q_ARG(AetherSDR::hl2::SampleRate, sampleRateEnum(rate)));
            m_rateLedger.commit(rate);
        }
        Hl2Settings::setSpanMhz(static_cast<double>(m_sampleRateHz) / 1.0e6);
        announceReceiverCeilingRevision();
        emitAllPanState();
        notifyOperatingStateChanged();
        return;
    }

    MetisClient* const metis = m_metis;
    if (!metis) {
        finishRateChange(false, generation, targetRate, previousRate, {}, 0,
                         "HL2: no wire client to command the new rate");
        return;
    }

    QMetaObject::invokeMethod(metis, [this, metis, steps, generation, targetRate,
                                      previousRate] {
        struct BuildInput {
            Hl2RxDsp::Config cfg;
            WdspChannel::NoiseBlanker nbKind = WdspChannel::NoiseBlanker::Off;
            int nbLevel = 50;
            WdspChannel::NoiseBlankerFill nbFill = WdspChannel::NoiseBlankerFill::Zero;
        };
        std::vector<BuildInput> inputs;
        inputs.reserve(steps.size());
        for (const RebuildStep& st : steps) {
            BuildInput in;
            in.cfg = st.next;
            if (st.dsp) {
                st.dsp->beginRebuild(st.next);
                in.nbKind = st.dsp->noiseBlankerKind();
                in.nbLevel = st.dsp->noiseBlankerLevel();
                in.nbFill = st.dsp->noiseBlankerFill();
            }
            inputs.push_back(in);
        }

        QMetaObject::invokeMethod(m_dspBuildContext, [this, metis, steps, inputs,
                                                      generation, targetRate,
                                                      previousRate] {
            std::vector<Hl2RxDsp::RebuildResult> built;
            built.reserve(steps.size());
            bool ok = true;
            std::size_t failedAt = 0;
            std::string err;
            for (std::size_t n = 0; n < inputs.size(); ++n) {
                Hl2RxDsp::RebuildResult r = Hl2RxDsp::buildChannel(
                    inputs[n].cfg, inputs[n].nbKind, inputs[n].nbLevel,
                    inputs[n].nbFill);
                if (!r.channel) {
                    ok = false;
                    failedAt = n;
                    err = r.error;
                    break;
                }
                built.push_back(std::move(r));
            }
            const std::size_t failedIndex = ok ? 0 : steps[failedAt].index;

            QMetaObject::invokeMethod(metis, [this, metis, steps, generation,
                                              targetRate, previousRate, ok,
                                              failedIndex, err,
                                              b = std::move(built)]() mutable {
                const bool current = (m_rateLedger.isCurrent(generation));
                if (!ok || !current) {
                    for (const RebuildStep& st : steps) {
                        if (st.dsp)
                            st.dsp->abandonRebuild();
                    }
                    b.clear();
                } else {
                    for (std::size_t n = 0; n < steps.size(); ++n) {
                        if (steps[n].dsp)
                            steps[n].dsp->installRebuiltChannel(std::move(b[n]));
                        else
                            b[n] = Hl2RxDsp::RebuildResult {};
                    }
                    metis->setSampleRate(sampleRateEnum(targetRate));
                    m_rateLedger.commit(targetRate);
                }

                std::vector<QPointer<Hl2RxDsp>> covered;
                covered.reserve(steps.size());
                for (const RebuildStep& st : steps)
                    covered.push_back(st.dsp);

                QMetaObject::invokeMethod(this, [this, ok, generation, targetRate,
                                                 previousRate, failedIndex, err,
                                                 covered = std::move(covered)] {
                    finishRateChange(ok, generation, targetRate, previousRate,
                                     covered, failedIndex, err);
                }, Qt::QueuedConnection);
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void Hl2Backend::finishRateChange(bool ok, quint64 generation, int targetRate,
                                  int previousRate,
                                  const std::vector<QPointer<Hl2RxDsp>>& covered,
                                  std::size_t failedIndex,
                                  const std::string& error)
{
    if (!m_rateLedger.isCurrent(generation))
        return;
    requestDspChainsPublish();

    if (!ok) {
        qWarning() << "Hl2Backend: could not build RX DSP" << failedIndex
                   << "for" << targetRate << "Hz —"
                   << QString::fromStdString(error)
                   << "— staying at" << previousRate << "Hz";
        m_sampleRateHz = previousRate;
        announceReceiverCeilingRevision();
        emitAllPanState();
        return;
    }

    Hl2Settings::setSpanMhz(static_cast<double>(m_sampleRateHz) / 1.0e6);

    for (Receiver& r : m_rx) {
        if (!r.dsp || r.configuredRateHz == targetRate)
            continue;
        if (r.dspBuildInFlight)
            continue;
        const bool wasCovered =
            std::any_of(covered.begin(), covered.end(),
                        [&r](const QPointer<Hl2RxDsp>& p) { return p == r.dsp; });
        if (wasCovered) {
            r.configuredRateHz = targetRate;
            continue;
        }

        Hl2RxDsp::Config dc;
        dc.inputSampleRateHz = targetRate;
        dc.audioSampleRateHz = 24000;
        dc.mode = modeFromString(r.mode);
        std::tie(dc.filterLowHz, dc.filterHighHz) = dspFilterHz(r);
        dc.agcMode = wdspAgcMode(r.agcMode);
        dc.maximumAgcGainDb = m_dbRef.agcCeilingDb(r.agcThresholdDb);

        std::string err;
        bool built = false;
        Hl2RxDsp* dsp = r.dsp;
        QMetaObject::invokeMethod(dsp, [dsp, &dc, &err, &built] {
            built = dsp->configure(dc, &err);
        }, Qt::BlockingQueuedConnection);
        if (built) {
            r.configuredRateHz = targetRate;
            qCInfo(lcHl2) << "HL2: rebuilt receiver opened during the"
                          << targetRate << "Hz crossing";
        } else {
            qCWarning(lcHl2) << "HL2: receiver opened during the" << targetRate
                             << "Hz crossing could not be rebuilt —"
                             << QString::fromStdString(err)
                             << "— its audio and spectrum will be wrong until it"
                                " is reconfigured";
        }
    }

    announceReceiverCeilingRevision();

    for (const auto& ids : m_ids.all()) {
        if (const Receiver* r = rx(ids.ddcIndex))
            setSliceFrequency(ids.uiNumber, r->sliceFreqHz);
    }
    notifyOperatingStateChanged();
}

void Hl2Backend::setPanFrameRate(const QString& panId, int fps)
{
    const int ddc = ddcForPan(panId);
    Receiver* r = rx(ddc);
    if (!r || !r->dsp)
        return;
    QMetaObject::invokeMethod(r->dsp, "setSpectrumRateFps", Qt::QueuedConnection,
        Q_ARG(int, fps));
}

void Hl2Backend::setPanAverage(const QString& panId, int average)
{
    Receiver* r = rx(ddcForPan(panId));
    if (!r)
        return;
    r->panAverage = std::clamp(average, 0, 100);
    pushPanAveraging(*r);
}

void Hl2Backend::setPanWeightedAverage(const QString& panId, bool on)
{
    Receiver* r = rx(ddcForPan(panId));
    if (!r)
        return;
    r->panWeightedAverage = on;
    pushPanAveraging(*r);
}

void Hl2Backend::pushPanAveraging(const Receiver& r)
{
    if (!r.dsp)
        return;
    QMetaObject::invokeMethod(r.dsp, "setSpectrumAverageMs", Qt::QueuedConnection,
        Q_ARG(int, averageTimeMsForStep(r.panAverage)));
    QMetaObject::invokeMethod(r.dsp, "setSpectrumLogAverage", Qt::QueuedConnection,
        Q_ARG(bool, r.panWeightedAverage));
}

void Hl2Backend::dropPanAverage(const Receiver& r)
{
    if (!r.dsp || r.panAverage <= 0)
        return;
    ++m_panAverageDrops;
    QMetaObject::invokeMethod(r.dsp, "dropSpectrumAverage", Qt::QueuedConnection);
}

void Hl2Backend::restartPanDc(const Receiver& r)
{
    if (r.dsp) {
        QMetaObject::invokeMethod(r.dsp, "restartSpectrumDc", Qt::QueuedConnection);
    }
}

void Hl2Backend::setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    applyKeying(key, operation, completion, false);
}

void Hl2Backend::applyKeying(bool key, const TxCoordinator::Operation& operation,
                            const TxCoordinator::Completion& completion, bool cwBreakIn)
{
    if (!TxCoordinator::Command{operation, key}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    m_lastTxOperation = operation;
    if (!m_txAllowed) {
        if (key)
            qWarning() << "Hl2Backend: key refused — automation bridge is active "
                          "without AETHER_AUTOMATION_ALLOW_TX"
                          ", or with AETHER_AUTOMATION_NO_TX";
        return;
    }
    if (key && (!m_metis || !m_metis->isRunning())) {
        qWarning() << "Hl2Backend: key refused — the radio session is not running";
        return;
    }
    if (key && m_keyed && m_cwAutoKeyed) {
        if (m_cwHangTimer) {
            m_cwHangTimer->stop();
        }
        m_cwAutoKeyed = false;
        m_cwHangCompletion = {};
    }
    if (m_keyed && !key) {
        constexpr double kQuietMarginBelowTargetDb = 12.0;
        const double targetDbfs =
            20.0 * std::log10(std::max(1e-9, m_alcTargetPeak));
        const double quietBelowDbfs = targetDbfs - kQuietMarginBelowTargetDb;
        if (!m_txAudioClientLeveled && !m_txAudioEngineGenerated
            && m_txMicPeakMaxDbfs > -139.0f
            && m_txMicPeakMaxDbfs < static_cast<float>(quietBelowDbfs)) {
            const double shortfallDb = targetDbfs - m_txMicPeakMaxDbfs;
            const double travelLeftDb = -micPercentToGainDb(m_micLevel);
            if (travelLeftDb >= shortfallDb) {
                qCInfo(lcHl2) << "HL2 TX: microphone peaked at" << m_txMicPeakMaxDbfs
                              << "dBFS for the whole transmission, about"
                              << shortfallDb
                              << "dB under the ALC target of" << targetDbfs
                              << "dBFS — the ALC only reduces, so that audio went"
                                 " out quiet. Raise the MIC slider (currently"
                              << m_micLevel << "%).";
            } else {
                // The codec MIC jack does not pass through the operating system.
                const char* remedy =
                    m_micSource != hl2::MicSource::Codec
                        ? "Raise the microphone's input level in the operating system"
                          " (or the mic's own control)."
                    : m_hw.codecMicBoostOnWire()
                        ? "The codec's +20 dB mic boost is already on: raise the"
                          " level at the microphone itself."
                        : "Switch on Mic +20 dB Boost (Radio Setup, Phone & CW)"
                          " for the codec's MIC jack.";
                qCInfo(lcHl2) << "HL2 TX: microphone peaked at" << m_txMicPeakMaxDbfs
                              << "dBFS for the whole transmission, about"
                              << shortfallDb
                              << "dB under the ALC target of" << targetDbfs
                              << "dBFS, and the MIC slider at" << m_micLevel
                              << "% can give back only" << travelLeftDb
                              << "dB." << remedy;
            }
        }
    }
    if (key) {
        m_txMicPeakMaxDbfs = -140.0f;
        m_txAudioClientLeveled = false;
        m_txAudioEngineGenerated = false;
        m_fwdPeakWatts = 0.0;
        m_swrGate.reset();
    }

    const bool keyChanged = m_keyed != key;
    if (keyChanged && !key) {
        m_sinceUnkey.start();
        // The codec mic context lives for one over: the next key-on hands a
        // new one, or an empty one when that over is not the operator's voice.
        m_radioMicContext = {};
    }
    if (keyChanged && key) {
        m_keyedSwrGateClears = 0;
    }
    m_keyed = key;
    if (keyChanged && m_pureSignal) {
        QMetaObject::invokeMethod(m_pureSignal, "setKeyed", Qt::QueuedConnection,
                                  Q_ARG(bool, key));
    }
    if (keyChanged && !key)
        syncPureSignalMeasure();
    publishTransmitState();
    const bool muteWhileKeyed = (key || m_radioPtt) && !m_txMonitor;
    if (muteWhileKeyed) {
        if (m_unkeyUnmuteTimer) {
            m_unkeyUnmuteTimer->stop();
        }
        applyRxAudioMute(true);
    }
    for (auto& q : m_mixPending)
        q.clear();

    if (key) {
        cancelTxTail();
        applyBandFilter("key");
    }

    if (key && !m_tuning && m_toneFromTune)
        setTxTestTone(0.0, 0.0, operation);
    bool wasTuning = false;
    if (!key) {
        if (m_cwHangTimer) {
            m_cwHangTimer->stop();
        }
        m_cwHangCompletion = {};
        m_cwAutoKeyed = false;
        wasTuning = m_tuning;
        m_tuning = false;
        m_tuneOperation = {};
        applyAtuTuneRequest(false);
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, dsp = m_txDsp, key, operation, cwBreakIn] {
            const bool newOver = cwBreakIn ? metis->setCwMox(key, operation)
                                           : metis->setMox(key, operation);
            if (newOver && dsp) {
                dsp->reset();
            }
        }, Qt::QueuedConnection);
    }
    if (!key) {
        if (keyChanged || wasTuning) {
            beginTxTail();
        } else if (!m_txTailPending) {
            applyBandFilter("unkey");
        }
    }
    if (!muteWhileKeyed) {
        if (key) {
            if (m_unkeyUnmuteTimer) {
                m_unkeyUnmuteTimer->stop();
            }
            if (m_rxAudioMuted) {
                applyRxAudioMute(false);
            }
        } else if (cwBreakIn && m_cwHangTimer
                   && m_cwHangDelayMs < m_unkeyUnmuteHoldMs) {
            if (m_unkeyUnmuteTimer) {
                m_unkeyUnmuteTimer->stop();
            }
            if (m_rxAudioMuted) {
                applyRxAudioMute(false);
            }
        } else if (keyChanged) {
            releaseRxAudioMuteAfterHold();
        } else if (!m_unkeyUnmuteTimer || !m_unkeyUnmuteTimer->isActive()) {
            releaseRxAudioMuteAfterHold();
        }
    }
    if (!key) {
        if (m_txDsp) {
            QMetaObject::invokeMethod(m_txDsp, [dsp = m_txDsp, operation] {
                if (operation.permitsCleanup()) {
                    dsp->reset();
                }
            }, Qt::QueuedConnection);
        }
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, [metis = m_metis, operation] {
                if (operation.permitsCleanup()) {
                    metis->flushTxIq();
                }
            }, Qt::QueuedConnection);
        }
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, [metis = m_metis, operation] {
                if (operation.permitsCleanup()) {
                    metis->clearCwKeying();
                }
            }, Qt::QueuedConnection);
        }
        settleTxHandover();
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, [completion] { completion.finish(); }, Qt::QueuedConnection);
    }
}

ReceiveDispatch Hl2Backend::requestCwControl(const CwControlRequest& request,
                                           const TxCoordinator::Command& command)
{
    if (request.kind == CwControlRequest::Kind::PttEnvelope) {
        return IRadioBackend::requestCwControl(request, command);
    }
    if (request.kind != CwControlRequest::Kind::Carrier
        || !cwEdgeAdmitted(request, command, capabilities().canTransmit)) {
        return ReceiveDispatch::Unsupported;
    }
    const bool cut = !request.down && request.releaseAt != std::chrono::steady_clock::time_point{}
        && request.releaseAt < request.scheduledAt;
    keyCwEdge(request.down, request.breakIn, request.breakInDelayMs, command.operation,
              command.completion, cut ? request.releaseAt : request.scheduledAt,
              request.down ? request.releaseAt : std::chrono::steady_clock::time_point{});
    return ReceiveDispatch::Dispatched;
}

void Hl2Backend::setCwKeying(bool down, bool breakIn, int breakInDelayMs, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    keyCwEdge(down, breakIn, breakInDelayMs, operation, completion, {}, {});
}

void Hl2Backend::keyCwEdge(bool down, bool breakIn, int breakInDelayMs,
                           const TxCoordinator::Operation& operation,
                           const TxCoordinator::Completion& completion,
                           std::chrono::steady_clock::time_point scheduledAt,
                           std::chrono::steady_clock::time_point releaseAt)
{
    if (!TxCoordinator::Command{operation, down}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_txAllowed) {
        if (down) {
            qWarning() << "Hl2Backend: CW key refused — automation bridge is active "
                          "without AETHER_AUTOMATION_ALLOW_TX"
                          ", or with AETHER_AUTOMATION_NO_TX";
        }
        return;
    }

    const Receiver* txReceiver = rx(m_txDdc);
    const QString mode = txReceiver ? txReceiver->mode.toUpper() : QString();
    if (mode != QLatin1String("CW") && mode != QLatin1String("CWU")
        && mode != QLatin1String("CWL")) {
        if (down) {
            qCWarning(lcHl2) << "HL2 CW key ignored outside CW mode:" << mode;
            return;
        }
    }

    if (m_cwHangTimer) {
        m_cwHangTimer->stop();
    }
    m_cwHangCompletion = {};
    const bool rekeyInHang = down && breakIn && m_keyed && m_cwAutoKeyed;
    if (m_metis && rekeyInHang) {
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, dsp = m_txDsp, operation, completion, scheduledAt,
                                            releaseAt] {
            if (metis->setCwKeyDownRaisingMox(operation, scheduledAt, releaseAt, completion) && dsp) {
                dsp->reset();
            }
        }, Qt::QueuedConnection);
    } else if (m_metis) {
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, down, operation, completion, scheduledAt,
                                            releaseAt] {
            metis->setCwKeyDown(down, operation, scheduledAt, releaseAt, completion);
        }, Qt::QueuedConnection);
    }

    if (down) {
        if (breakIn && !m_keyed) {
            applyKeying(true, operation, {}, true);
            m_cwAutoKeyed = true;
        }
        return;
    }

    if (m_cwAutoKeyed && m_cwHangTimer) {
        constexpr int kCwEnvelopeReleaseMs = 6;
        m_cwHangOperation = operation;
        m_cwHangCompletion = completion;
        m_cwHangDelayMs = std::max(kCwEnvelopeReleaseMs, std::clamp(breakInDelayMs, 0, 2000));
        int untilOnAirMs = 0;
        if (scheduledAt != std::chrono::steady_clock::time_point{} && m_metis) {
            const auto onAir = scheduledAt + std::chrono::milliseconds(m_metis->cwEdgeLeadMs());
            const auto ahead = onAir - std::chrono::steady_clock::now();
            if (ahead > std::chrono::steady_clock::duration::zero()) {
                untilOnAirMs = static_cast<int>(
                    std::chrono::ceil<std::chrono::milliseconds>(ahead).count());
            }
        }
        m_cwHangTimer->start(m_cwHangDelayMs + untilOnAirMs);
    } else if (!m_keyed && m_metis) {
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, operation] {
            if (operation.permitsCleanup()) {
                metis->clearCwKeying();
            }
        }, Qt::QueuedConnection);
    }
}

void Hl2Backend::setTxFrequency(double hz)
{
    if (hz <= 0.0)
        return;
    const Receiver* txRx = rx(m_txDdc);
    const int xitHz = (txRx && txRx->xitOn) ? txRx->xitHz : 0;
    double txHz = hz + xitHz;
    if (txHz <= 0.0) {
        qCWarning(lcHl2) << "HL2: XIT" << xitHz << "Hz would put TX at" << txHz
                         << "Hz from a dial of" << hz
                         << "Hz; TX register holds the dial, XIT not applied";
        txHz = hz;
    }
    m_txRfHz = txHz;
    refreshDriveCeiling();
    if (!m_metis)
        return;
    QMetaObject::invokeMethod(m_metis, "setTxFrequencyHz", Qt::QueuedConnection,
        Q_ARG(std::uint32_t, ncoCommandHz(txHz)));
}

void Hl2Backend::setTransmitDriveCeiling(const TransmitDriveCeiling& ceiling)
{
    m_driveCeiling = ceiling;
    refreshDriveCeiling();
}

std::optional<double> Hl2Backend::driveCeilingWattsNow() const
{
    return m_driveCeiling.wattsAt(m_txRfHz);
}

void Hl2Backend::reportDriveCeiling()
{
    // Nothing after disconnected() (IRadioBackend.h rule 6); pushInitialState()
    // reports the held ceiling when the link comes up.
    if (!m_connected) {
        return;
    }
    TransmitDelta delta;
    delta.driveCeilingPercent = m_heldCeilingPercent.value_or(-1);
    delta.driveCeilingWatts = m_heldCeilingWatts;
    emit transmitChanged(delta);
}

void Hl2Backend::refreshDriveCeiling()
{
    std::optional<int> percent;
    const std::optional<double> watts = driveCeilingWattsNow();
    if (watts) {
        double fullWatts = 0.0;
        for (const TxPowerBand& band : hl2TxPowerBands()) {
            if (m_txRfHz >= band.lowHz && m_txRfHz <= band.highHz) {
                fullWatts = band.maxWatts;
            }
        }
        // Before the first TX frequency: the lowest rating in the table.
        if (fullWatts <= 0.0) {
            for (const TxPowerBand& band : hl2TxPowerBands()) {
                fullWatts = fullWatts <= 0.0 ? band.maxWatts : std::min(fullWatts, band.maxWatts);
            }
        }
        percent = driveCeilingPercent(*watts, fullWatts);
        // A ceiling that cannot be converted holds drive at 0 rather than lift.
        if (!percent) {
            percent = 0;
        }
    }
    if (percent == m_heldCeilingPercent
        && (!percent || watts.value_or(0.0) == m_heldCeilingWatts)) {
        m_driveCeilingRaiseOwed = false;
        return;
    }
    // A lower ceiling applies at once; a raise or a lift waits for the end of
    // the over, so a carrier on air never steps up into the amplifier.
    const bool raises = m_heldCeilingPercent && (!percent || *percent > *m_heldCeilingPercent);
    if (raises && transmittingForDriveCeiling()) {
        if (!m_driveCeilingRaiseOwed) {
            qCInfo(lcHl2) << "HL2: drive ceiling raise deferred to the end of the over";
        }
        m_driveCeilingRaiseOwed = true;
        return;
    }
    m_driveCeilingRaiseOwed = false;
    m_heldCeilingPercent = percent;
    m_heldCeilingWatts = percent ? watts.value_or(0.0) : 0.0;
    if (m_driveRequestPercent >= 0) {
        setTxDriveLevel(driveLevelFor(m_driveRequestPercent));
    }
    reportDriveCeiling();
    qCInfo(lcHl2) << "HL2: drive ceiling"
                  << (percent ? QString::number(*percent) + QStringLiteral(" %") : QStringLiteral("none"))
                  << "at" << m_txRfHz << "Hz";
}

bool Hl2Backend::transmittingForDriveCeiling() const noexcept
{
    return m_keyed || m_radioPtt || m_tuning || m_txTailPending;
}

void Hl2Backend::applyOwedDriveCeiling()
{
    if (m_driveCeilingRaiseOwed && !transmittingForDriveCeiling()) {
        refreshDriveCeiling();
    }
}

std::uint32_t Hl2Backend::ncoCommandHz(double trueHz) const noexcept
{
    return Hl2FreqCal::ncoCommandHz(trueHz, m_freqCalScale);
}

double Hl2Backend::dspShiftHz(double sliceTrueHz, double ncoTrueHz) const noexcept
{
    return Hl2FreqCal::dspShiftHz(sliceTrueHz, ncoCommandHz(ncoTrueHz),
                                  m_freqCalScale);
}

double Hl2Backend::cwBfoHz(const QString& mode) const noexcept
{
    return cwBfoOffsetHz(mode, m_cwPitchHz);
}

// RTTY demodulates lower sideband with the detector's zero a mark above the
// dial, so the dial (mark) plays at the mark and space at mark + shift.
double Hl2Backend::rxBfoHz(const Receiver& r) const noexcept
{
    return isRttyMode(r.mode) ? -static_cast<double>(r.rttyMarkHz) : cwBfoHz(r.mode);
}

std::pair<double, double> Hl2Backend::dspFilterHz(const Receiver& r) const noexcept
{
    const double bfo = rxBfoHz(r);
    return {static_cast<double>(r.filterLowHz) + bfo,
            static_cast<double>(r.filterHighHz) + bfo};
}

double Hl2Backend::rxShiftHz(const Receiver& r) const noexcept
{
    return dspShiftHz(rxTunedHz(r), r.ncoHz) - rxBfoHz(r);
}

ReceiveDispatch Hl2Backend::setRttyTone(int sliceId, bool mark, int hz)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r) {
        return ReceiveDispatch::Unsupported;
    }
    if (mark) {
        r->rttyMarkHz = std::clamp(hz, MemoryFields::kRttyMarkMinHz, MemoryFields::kRttyMarkMaxHz);
    } else {
        const std::pair<int, int> oldDefault = rttyPassbandHz(r->rttyShiftHz);
        r->rttyShiftHz = std::clamp(hz, MemoryFields::kRttyShiftMinHz,
                                    MemoryFields::kRttyShiftMaxHz);
        // The old shift's default follows the shift both ways. Any other
        // passband is kept only while it still holds both tones.
        const bool wasDefault = std::pair{r->filterLowHz, r->filterHighHz} == oldDefault;
        if (isRttyMode(r->mode)
            && (wasDefault
                || !(r->filterLowHz <= -r->rttyShiftHz - kRttyToneMarginHz
                     && r->filterHighHz >= kRttyToneMarginHz))) {
            std::tie(r->filterLowHz, r->filterHighHz) = rttyPassbandHz(r->rttyShiftHz);
        }
    }
    if (r->dsp && isRttyMode(r->mode)) {
        const auto [lo, hi] = dspFilterHz(*r);
        QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(*r)));
        QMetaObject::invokeMethod(r->dsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, lo), Q_ARG(double, hi));
        requestDspChainsPublish();
    }
    emitSliceState(ddc);
    notifyOperatingStateChanged();
    return ReceiveDispatch::Dispatched;
}

double Hl2Backend::rxTunedHz(const Receiver& r) const noexcept
{
    return r.sliceFreqHz + (r.ritOn ? r.ritHz : 0);
}

void Hl2Backend::retuneReceiver(int ddc)
{
    const Hl2ReceiverIds* ids = m_ids.byDdc(ddc);
    const Receiver* r = rx(ddc);
    if (ids && r) {
        setSliceFrequency(ids->uiNumber, r->sliceFreqHz);
    }
}

int Hl2Backend::clampRitXit(const char* what, int hz)
{
    const int clamped = std::clamp(hz, -kRitXitMaxHz, kRitXitMaxHz);
    if (clamped != hz) {
        qCWarning(lcHl2) << "HL2:" << what << "offset" << hz << "Hz clamped to" << clamped
                         << "Hz (limit +/-" << kRitXitMaxHz << "Hz)";
    }
    return clamped;
}

void Hl2Backend::logRitXit(const char* what, int ddc, bool on, int hz) const
{
    const Hl2ReceiverIds* ids = m_ids.byDdc(ddc);
    qCInfo(lcHl2) << "HL2:" << what << (on ? "on," : "off,") << "offset" << hz
                  << "Hz on receiver DDC" << ddc << "slice" << (ids ? ids->uiNumber : -1)
                  << (ddc == m_txDdc ? "(transmit)" : "(receive only)");
}

void Hl2Backend::pushGatewareSidetone()
{
    const bool present = m_hw.hasGatewareSidetone();
    const int volume = hl2::sidetoneVolumeFor(m_cwSidetoneOn, m_cwMonitorGainPct);
    if (m_pendingConnect) {
        m_pendingConnect->mp.gatewareSidetone = present;
        m_pendingConnect->mp.sidetoneVolume = volume;
        m_pendingConnect->mp.sidetonePitchHz = m_cwPitchHz;
        m_pendingConnect->mp.cwHangTimeMs = m_cwBreakInDelayMs;
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setGatewareSidetone", Qt::QueuedConnection,
                                  Q_ARG(bool, present), Q_ARG(int, volume),
                                  Q_ARG(int, m_cwPitchHz), Q_ARG(int, m_cwBreakInDelayMs));
    }
}

void Hl2Backend::pushGatewareKeyer()
{
    const bool present = m_hw.hasGatewareKeyer();
    if (m_pendingConnect) {
        m_pendingConnect->mp.gatewareKeyer = present;
        m_pendingConnect->mp.keyer = m_cwKeyer;
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, present, keyer = m_cwKeyer] {
            metis->setGatewareKeyer(present, keyer);
        }, Qt::QueuedConnection);
    }
}

void Hl2Backend::setCwPitch(int hz)
{
    hz = std::clamp(hz, 100, 6000);
    const auto reportPitch = [this, hz] {
        if (m_connected) {
            TransmitDelta delta;
            delta.cwPitch = hz;
            emit transmitChanged(delta);
        }
    };
    if (hz == m_cwPitchHz) {
        reportPitch();
        return;
    }
    m_cwPitchHz = hz;
    pushGatewareSidetone();

    for (Receiver& r : m_rx) {
        pushApf(r);
        if (!r.dsp || cwBfoHz(r.mode) == 0.0)
            continue;
        const auto [lo, hi] = dspFilterHz(r);
        QMetaObject::invokeMethod(r.dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(r)));
        QMetaObject::invokeMethod(r.dsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, lo), Q_ARG(double, hi));
    }
    requestDspChainsPublish();
    reportPitch();
}

void Hl2Backend::repushAllFrequencies()
{
    if (!m_metis)
        return;
    for (const auto& s : m_ids.all()) {
        const Receiver* r = rx(s.ddcIndex);
        if (!r)
            continue;
        QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
            Q_ARG(int, s.ddcIndex),
            Q_ARG(std::uint32_t, ncoCommandHz(r->ncoHz)));
        if (r->dsp)
            QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
                Q_ARG(double, rxShiftHz(*r)));
    }
    if (const Receiver* txRx = rx(m_txDdc); txRx && txRx->sliceFreqHz > 0.0)
        setTxFrequency(txRx->sliceFreqHz);
}

void Hl2Backend::forwardSpeakerAudioToCodec(const std::vector<float>& mixed)
{
    if (!m_metis || !m_hw.hasLocalCodec() || mixed.empty())
        return;

    const std::size_t frames = mixed.size() / 2;
    if (frames == 0)
        return;
    std::vector<std::int16_t> out;
    out.reserve(frames * 4);

    const float speakerGain = m_hw.speakerGain();
    if (speakerGain <= 0.0f) {
        m_codecLastL = mixed[2 * (frames - 1)];
        m_codecLastR = mixed[2 * (frames - 1) + 1];
        m_codecHavePrev = true;
        return;
    }

    const auto toI16 = [speakerGain](float v) -> std::int16_t {
        v *= speakerGain;
        if (!std::isfinite(v))
            return 0;
        v = std::clamp(v, -1.0f, 1.0f);
        return static_cast<std::int16_t>(v * 32767.0f);
    };

    float prevL = m_codecHavePrev ? m_codecLastL : (mixed.size() > 0 ? mixed[0] : 0.0f);
    float prevR = m_codecHavePrev ? m_codecLastR : (mixed.size() > 1 ? mixed[1] : 0.0f);
    for (std::size_t f = 0; f < frames; ++f) {
        const float l = mixed[2 * f];
        const float r = mixed[2 * f + 1];
        out.push_back(toI16(0.5f * (prevL + l)));
        out.push_back(toI16(0.5f * (prevR + r)));
        out.push_back(toI16(l));
        out.push_back(toI16(r));
        prevL = l;
        prevR = r;
    }
    m_codecLastL = prevL;
    m_codecLastR = prevR;
    m_codecHavePrev = true;

    QMetaObject::invokeMethod(
        m_metis, "submitSpeakerAudio", Qt::QueuedConnection,
        Q_ARG(QByteArray, QByteArray(reinterpret_cast<const char*>(out.data()),
                                     static_cast<qsizetype>(out.size()
                                         * sizeof(std::int16_t)))));
}

void Hl2Backend::applyAtuTuneRequest(bool tuning)
{
    if (!m_metis)
        return;
    const bool request = tuning && m_hw.atuGateware && m_txAllowed
                      && m_txRoute == hl2::TxRoute::Ant;
    QMetaObject::invokeMethod(m_metis, "setAtuTuneRequest", Qt::QueuedConnection,
                              Q_ARG(bool, request));
}

void Hl2Backend::loadBoardIdentity(const QString& gatewareVersion)
{
    const std::string text = gatewareVersion.toStdString();
    m_gatewareMajor = hl2::gatewareMajorFromVersionText(text);
    loadHardwareOptions(hl2::gatewareMinorFromVersionText(text));
}

void Hl2Backend::loadHardwareOptions(std::optional<std::uint8_t> gatewareMinor)
{
    std::optional<Hl2HardwareOptions::Codec> storedCodec;
    std::optional<Hl2HardwareOptions::FilterBoard> storedFilterBoard;
    m_hw = Hl2HardwareOptions::load(
        RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial), &storedCodec,
        &storedFilterBoard);
    m_gatewareBoard = hl2::boardForGatewareMinor(gatewareMinor);
    m_hw.codec = Hl2HardwareOptions::sessionCodec(storedCodec, m_gatewareBoard);
    m_hw.filterBoard =
        Hl2HardwareOptions::sessionFilterBoard(storedFilterBoard, m_gatewareBoard);
    m_hwCodecSuggested = !storedCodec && m_hw.codec != Hl2HardwareOptions::Codec::None;
    m_hwFilterBoardSuggested = !storedFilterBoard
        && m_hw.filterBoard != Hl2HardwareOptions::FilterBoard::N2adrRxTx;
    if (const char* board = hl2::gatewareBoardName(m_gatewareBoard)) {
        qCInfo(lcHl2) << "HL2: gateware identifies the board as" << board
                      << "— suggested, not stored: codec" << m_hwCodecSuggested
                      << "filter board" << m_hwFilterBoardSuggested;
    }
}

QVariantMap Hl2Backend::hardwareOptionsReport() const
{
    return QVariantMap{
        {QStringLiteral("codec"), static_cast<int>(m_hw.codec)},
        {QStringLiteral("ditherBit"), m_hw.ditherBit},
        {QStringLiteral("ditherBitOnWire"), m_hw.ditherBitOnWire()},
        {QStringLiteral("randomBit"), m_hw.randomBit},
        {QStringLiteral("filterBoard"), static_cast<int>(m_hw.filterBoard)},
        {QStringLiteral("n2adrHpf"), m_hw.n2adrHpf},
        {QStringLiteral("cl1RefClock"), m_hw.cl1RefClock},
        {QStringLiteral("atuGateware"), m_hw.atuGateware},
        {QStringLiteral("speakerLevelPercent"), m_hw.speakerLevelPercent},
        {QStringLiteral("codecSuggested"), m_hwCodecSuggested},
        {QStringLiteral("filterBoardSuggested"), m_hwFilterBoardSuggested},
        {QStringLiteral("detectedBoard"),
         QString::fromLatin1(hl2::gatewareBoardName(m_gatewareBoard))},
    };
}

void Hl2Backend::applyHardwareOptions(const Hl2HardwareOptions& next, bool persist)
{
    const Hl2HardwareOptions before = m_hw;
    m_hw = next;
    if (persist) {
        if (m_radioSerial.isEmpty()) {
            qCWarning(lcHl2) << "HL2: not persisting hardware options —"
                             << "no radio identity yet; applying for this session only";
        } else {
            Hl2HardwareOptions::save(
                RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial), m_hw,
                !m_hwCodecSuggested,
                !m_hwFilterBoardSuggested);
        }
    }
    const auto announce = qScopeGuard([this, changed = m_hw != before] {
        if (changed) {
            emit extensionStatus(QStringLiteral("hl2"), QStringLiteral("hw"),
                                 hardwareOptionsReport());
        }
    });
    if (!m_metis)
        return;

    if (m_hw.ditherBitOnWire() != before.ditherBitOnWire()
        || m_hw.randomBit != before.randomBit) {
        QMetaObject::invokeMethod(m_metis, "setDitherRandomBits", Qt::QueuedConnection,
                                  Q_ARG(bool, m_hw.ditherBitOnWire()),
                                  Q_ARG(bool, m_hw.randomBit));
    }
    if (m_hw.hasGatewareSidetone() != before.hasGatewareSidetone()) {
        pushGatewareSidetone();
    }
    if (m_hw.hasGatewareKeyer() != before.hasGatewareKeyer()) {
        pushGatewareKeyer();
    }
    if (m_hw.hasCodecMicInput() != before.hasCodecMicInput()) {
        if (!m_hw.hasCodecMicInput() && m_micSource == hl2::MicSource::Codec) {
            selectMicSource(hl2::MicSource::Pc);
            TransmitDelta delta;
            delta.micSelection = QStringLiteral("PC");
            emit transmitChanged(delta);
        }
        pushCodecMicBoost();
        TransmitDelta boost;
        boost.micBoost = m_hw.codecMicBoostOnWire();
        emit transmitChanged(boost);
        if (m_connected) {
            emit capabilitiesChanged();
        }
    }
    if (m_hw.hasLocalCodec() != before.hasLocalCodec()) {
        m_codecHavePrev = false;
        QMetaObject::invokeMethod(m_metis, "setLocalCodec", Qt::QueuedConnection,
                                  Q_ARG(bool, m_hw.hasLocalCodec()));
    }
    if (m_hw.hasLocalCodec() && m_hw.speakerLevelPercent == 0
        && before.speakerLevelPercent != 0) {
        QMetaObject::invokeMethod(m_metis, "clearSpeakerAudio", Qt::QueuedConnection);
    }
    if (m_hw.cl1RefClock != before.cl1RefClock) {
        if (m_pendingConnect) {
            m_pendingConnect->mp.cl1RefClock = m_hw.cl1RefClock;
        }
        QMetaObject::invokeMethod(m_metis, "setCl1RefClock", Qt::QueuedConnection,
                                  Q_ARG(bool, m_hw.cl1RefClock));
        if (normalizeCl1Calibration("CL1 external reference engaged")) {
            if (m_pendingConnect) {
                m_pendingConnect->mp.rxFrequencyHz = ncoCommandHz(m_rx.front().ncoHz);
            }
            repushAllFrequencies();
        }
    }
    if (m_hw.atuGateware != before.atuGateware) {
        applyAtuTuneRequest(m_tuning);
    }
    if (m_hw.filterBoard != before.filterBoard || m_hw.n2adrHpf != before.n2adrHpf) {
        applyBandFilter("hardware options");
        publishWideState();
    }
}

std::optional<int> Hl2Backend::pendingCwHangTimeMsForTest() const
{
    if (!m_pendingConnect) {
        return std::nullopt;
    }
    return m_pendingConnect->mp.cwHangTimeMs;
}

std::optional<std::pair<bool, std::uint32_t>> Hl2Backend::pendingCl1ReferenceForTest() const
{
    if (!m_pendingConnect) {
        return std::nullopt;
    }
    return std::pair(m_pendingConnect->mp.cl1RefClock, m_pendingConnect->mp.rxFrequencyHz);
}

bool Hl2Backend::normalizeCl1Calibration(const char* why)
{
    if (!m_hw.cl1RefClock || m_freqCalPpb == 0) {
        return false;
    }
    qCWarning(lcHl2) << "HL2:" << why << "— CL1 external reference is enabled with"
                     << "a manual frequency calibration of" << m_freqCalPpb
                     << "ppb standing; forcing it to 0";
    m_freqCalPpb = 0;
    m_freqCalScale = Hl2FreqCal::scaleForPpb(0);
    if (m_radioSerial.isEmpty()) {
        qCWarning(lcHl2) << "HL2: not persisting the forced zero —"
                         << "no radio identity yet; applying for this session only";
    } else {
        Hl2FreqCal::savePpb(RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial), 0);
    }
    return true;
}

void Hl2Backend::applyFreqCalPpb(int ppb, bool persist)
{
    const int clamped = Hl2FreqCal::clampPpb(ppb);
    if (persist) {
        if (m_radioSerial.isEmpty()) {
            qCWarning(lcHl2) << "HL2: not persisting frequency calibration —"
                             << "no radio identity yet; applying for this session only";
        } else {
            Hl2FreqCal::savePpb(RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial),
                                clamped);
        }
    }
    if (clamped == m_freqCalPpb)
        return;
    m_freqCalPpb = clamped;
    m_freqCalScale = Hl2FreqCal::scaleForPpb(clamped);
    qCInfo(lcHl2) << "HL2: frequency calibration" << clamped << "ppb"
                  << "— effective clock"
                  << Hl2FreqCal::effectiveClockHz(clamped) << "Hz";
    repushAllFrequencies();
}

QString Hl2Backend::applyRxFullScaleDbm(std::optional<double> fullScaleDbm)
{
    if (m_radioSerial.isEmpty()) {
        return QStringLiteral("levelcal: no radio identity yet — connect the radio first");
    }
    if (!Hl2LevelCal::saveFullScaleDbm(
            RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial), fullScaleDbm)) {
        return QStringLiteral("levelcal: the settings store refused the write; nothing changed");
    }
    if (fullScaleDbm) {
        m_dbRef.setFullScaleDbm(*fullScaleDbm);
    } else {
        m_dbRef.clearFullScaleDbm();
    }
    qCInfo(lcHl2) << "HL2: RX level calibration, full scale" << m_dbRef.fullScaleDbm()
                  << "dBm" << (fullScaleDbm ? "(measured)" : "(derived default)");
    for (auto& r : m_rx) {
        r.sMeter.reset();
    }
    emit capabilitiesChanged();
    return {};
}

QVariantMap Hl2Backend::levelCalReport() const
{
    return QVariantMap{
        {QStringLiteral("fullScaleDbm"), m_dbRef.fullScaleDbm()},
        {QStringLiteral("derivedFullScaleDbm"), hl2::Hl2DbReference::kFullScaleDbmAtZeroGain},
        {QStringLiteral("calibrated"), m_dbRef.isCalibrated()},
        {QStringLiteral("minFullScaleDbm"), Hl2LevelCal::kMinFullScaleDbm},
        {QStringLiteral("maxFullScaleDbm"), Hl2LevelCal::kMaxFullScaleDbm},
    };
}

void Hl2Backend::invokeLevelCal(const QString& verb, quint64 requestId, const QVariant& arg)
{
    auto refuse = [this, requestId](const QString& reason) {
        if (requestId != 0) {
            emit extensionError(requestId, reason);
        }
    };
    std::optional<double> target;
    double readDbm = 0.0;
    if (verb == QLatin1String("levelcal.get")) {
        if (requestId != 0) {
            emit extensionResult(requestId, levelCalReport());
        }
        return;
    }
    if (verb == QLatin1String("levelcal.set")) {
        bool ok = false;
        const double dbm = arg.toDouble(&ok);
        if (!ok || !std::isfinite(dbm) || dbm < Hl2LevelCal::kMinFullScaleDbm
            || dbm > Hl2LevelCal::kMaxFullScaleDbm) {
            refuse(QStringLiteral("levelcal: full scale must be %1 to %2 dBm")
                       .arg(Hl2LevelCal::kMinFullScaleDbm)
                       .arg(Hl2LevelCal::kMaxFullScaleDbm));
            return;
        }
        target = dbm;
    } else if (verb == QLatin1String("levelcal.calibrate")) {
        const QVariantMap m = arg.toMap();
        bool knownOk = false;
        const double knownDbm = m.value(QStringLiteral("knownDbm")).toDouble(&knownOk);
        const auto* ids = m_ids.byUi(m.value(QStringLiteral("slice"), -1).toInt());
        Receiver* r = ids ? rx(ids->ddcIndex) : nullptr;
        if (!knownOk || !std::isfinite(knownDbm)) {
            refuse(QStringLiteral("levelcal: no known signal level given"));
            return;
        }
        if (transmitPathBusy()) {
            refuse(QStringLiteral("levelcal: not while transmitting"));
            return;
        }
        if (m_lastFrontEndOverload.level != AetherSDR::FrontEndLevel::Unobserved
            && m_lastFrontEndOverload.level != AetherSDR::FrontEndLevel::Clean) {
            refuse(QStringLiteral("levelcal: the receiver is overloaded; lower the RF gain or "
                                  "the signal and try again"));
            return;
        }
        if (!r || !r->dsp) {
            refuse(QStringLiteral("levelcal: no receiver for slice %1")
                       .arg(m.value(QStringLiteral("slice"), -1).toInt()));
            return;
        }
        if (!r->sMeter.hasValue()) {
            refuse(QStringLiteral("levelcal: that slice has no S-meter reading yet"));
            return;
        }
        readDbm = r->sMeter.value();
        target = Hl2LevelCal::fullScaleFromReading(m_dbRef.fullScaleDbm(), knownDbm, readDbm);
        if (!target) {
            refuse(QStringLiteral("levelcal: the slice reads %1 dBm for a %2 dBm signal; that "
                                  "puts full scale outside %3 to %4 dBm (more than 20 dB from "
                                  "the datasheet value) — check the signal and the level entered")
                       .arg(readDbm, 0, 'f', 1)
                       .arg(knownDbm, 0, 'f', 1)
                       .arg(Hl2LevelCal::kMinFullScaleDbm)
                       .arg(Hl2LevelCal::kMaxFullScaleDbm));
            return;
        }
    } else if (verb != QLatin1String("levelcal.reset")) {
        refuse(QStringLiteral("hl2: unknown verb %1").arg(verb));
        return;
    }
    if (const QString reason = applyRxFullScaleDbm(target); !reason.isEmpty()) {
        refuse(reason);
        return;
    }
    if (requestId != 0) {
        QVariantMap report = levelCalReport();
        if (verb == QLatin1String("levelcal.calibrate")) {
            report.insert(QStringLiteral("readDbm"), readDbm);
        }
        emit extensionResult(requestId, report);
    }
}

void Hl2Backend::submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                               TxAudioSource source,
                               const TxCoordinator::Context& context)
{
    submitTxAudioBlock(int16Stereo, sampleRateHz, source, context,
                       TxStripFacts::assumedFor(source));
}

void Hl2Backend::submitTxAudioBlock(const QByteArray& int16Stereo, int sampleRateHz,
                                    TxAudioSource source,
                                    const TxCoordinator::Context& context,
                                    const TxStripFacts& strip)
{
    if (!context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_txDsp || !m_keyed || int16Stereo.isEmpty())
        return;
    if (!hl2::hostBlockPasses(m_micSource, source, strip.passesStrip)) {
        return;
    }
    if (m_micSource == hl2::MicSource::Codec) {
        m_otherTxAudioMs = TxCoordinator::monotonicMs();
    }
    m_txAudioClientLeveled =
        m_txAudioClientLeveled || (source == TxAudioSource::ClientLeveled);
    m_txAudioEngineGenerated =
        m_txAudioEngineGenerated || (source == TxAudioSource::EngineGenerated);
    if (sampleRateHz != 24000) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            qWarning() << "Hl2Backend: TX audio arrived at" << sampleRateHz
                       << "Hz, expected 24000 — not transmitting";
        }
        return;
    }

    const auto* pcm = reinterpret_cast<const qint16*>(int16Stereo.constData());
    const int frames = static_cast<int>(int16Stereo.size() / sizeof(qint16)) / 2;
    std::vector<float> mono(static_cast<std::size_t>(frames));
    for (int n = 0; n < frames; ++n) {
        const float l = static_cast<float>(pcm[2 * n]) / 32768.0f;
        const float r = static_cast<float>(pcm[2 * n + 1]) / 32768.0f;
        mono[static_cast<std::size_t>(n)] = 0.5f * (l + r);
    }
    QMetaObject::invokeMethod(m_txDsp,
                              [dsp = m_txDsp, mono = std::move(mono), source, context, strip] {
        dsp->processAudioBlock(mono, source, context, strip);
    }, Qt::QueuedConnection);
}

void Hl2Backend::setRadioMicrophoneContext(const TxCoordinator::Context& context)
{
    m_radioMicContext = context;
}

void Hl2Backend::setHostMicrophoneHeld(bool held)
{
    m_hostMicHeld = held;
}

void Hl2Backend::selectMicSource(hl2::MicSource source)
{
    const hl2::MicSource next = m_hw.hasCodecMicInput() ? source : hl2::MicSource::Pc;
    if (next != m_micSource) {
        m_micSource = next;
        m_otherTxAudioMs = -1;
        qCInfo(lcHl2) << "HL2: microphone input"
                      << (next == hl2::MicSource::Codec ? "MIC (AK4951 codec)" : "PC");
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setCodecMicCapture", Qt::QueuedConnection,
                                  Q_ARG(bool, m_micSource == hl2::MicSource::Codec));
    }
}

void Hl2Backend::setCodecMicBoost(bool on)
{
    if (on == m_hw.codecMicBoost) {
        return;
    }
    m_hw.codecMicBoost = on;
    qCInfo(lcHl2) << "HL2: AK4951 mic boost" << (on ? "+20 dB" : "off");
    if (m_radioSerial.isEmpty()) {
        qCWarning(lcHl2) << "HL2: not persisting the mic boost —"
                         << "no radio identity yet; applying for this session only";
    } else {
        Hl2HardwareOptions::save(RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial), m_hw,
                                 !m_hwCodecSuggested, !m_hwFilterBoardSuggested);
    }
    pushCodecMicBoost();
}

void Hl2Backend::pushCodecMicBoost()
{
    if (m_pendingConnect) {
        m_pendingConnect->mp.codecMicInput = m_hw.hasCodecMicInput();
        m_pendingConnect->mp.codecMicBoost = m_hw.codecMicBoostOnWire();
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setCodecMicBoost", Qt::QueuedConnection,
                                  Q_ARG(bool, m_hw.hasCodecMicInput()),
                                  Q_ARG(bool, m_hw.codecMicBoostOnWire()));
    }
}

void Hl2Backend::onCodecMic(const std::vector<float>& mono48)
{
    const qint64 now = TxCoordinator::monotonicMs();
    if (!hl2::codecMicFeeds(m_micSource, m_keyed, m_hostMicHeld, now, m_otherTxAudioMs)
        || !m_txDsp
        || !m_radioMicContext.permitsDispatch(now)) {
        if (m_codecMicResamplerPrimed) {
            m_codecMicResampler->reset();
            m_codecMicResamplerPrimed = false;
        }
        return;
    }
    m_codecMicResamplerPrimed = true;
    std::vector<float> mono24 =
        m_codecMicResampler->process(mono48, hl2::codecMicGain(m_micLevel));
    if (mono24.empty()) {
        return;
    }
    QMetaObject::invokeMethod(m_txDsp,
                              [dsp = m_txDsp, mono = std::move(mono24),
                               context = m_radioMicContext] {
        dsp->processAudioBlock(mono, TxAudioSource::Microphone, context,
                               TxStripFacts::assumedFor(TxAudioSource::Microphone));
    }, Qt::QueuedConnection);
}

void Hl2Backend::setTxTestTone(double offsetHz, double amplitude, const TxCoordinator::Operation& operation)
{
    if (!TxCoordinator::Command{operation, amplitude > 0.0}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_metis)
        return;
    m_toneFromTune = false;
    if (amplitude > 0.0 && !m_txAllowed) {
        qWarning() << "Hl2Backend: test tone refused — transmit not available";
        return;
    }
    QMetaObject::invokeMethod(m_metis, [metis = m_metis, offsetHz, amplitude, operation] {
        metis->setTxTestTone(offsetHz, amplitude, operation);
    }, Qt::QueuedConnection);
}

void Hl2Backend::setTxAudioMonitor(bool on)
{
    m_txMonitor = on;
    const bool keyed = m_keyed || m_radioPtt;
    if (keyed && !on) {
        if (m_unkeyUnmuteTimer) {
            m_unkeyUnmuteTimer->stop();
        }
        applyRxAudioMute(true);
    } else if (!on && !keyed && m_unkeyUnmuteTimer && m_unkeyUnmuteTimer->isActive()) {
    } else {
        applyRxAudioMute(false);
        if (m_unkeyUnmuteTimer) {
            m_unkeyUnmuteTimer->stop();
        }
    }
}

void Hl2Backend::setTune(bool on, int tunePowerPercent, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (!TxCoordinator::Command{operation, on}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (on && (!m_txAllowed || !m_metis || !m_metis->isRunning())) {
        qWarning() << "Hl2Backend: tune refused —"
                   << (m_txAllowed ? "the radio session is not running"
                                   : "transmit is not allowed");
        return;
    }
    if (on) {
        m_tuning = true;
        m_tuneOperation = operation;
        applyAtuTuneRequest(true);
        if (tunePowerPercent >= 0) {
            if (recordTunePower(tunePowerPercent)) {
                notifyOperatingStateChanged();
            }
            applyDrive(m_txRoute == hl2::TxRoute::Rf1 ? m_rf1DrivePercent : tunePowerPercent);
            m_rfDriveOwed = true;
        }
        setTxTestTone(0.0, kHl2CarrierAmplitude, operation);
        m_toneFromTune = true;
        setKeying(true, operation, completion);
    } else {
        setKeying(false, operation, completion);
        setTxTestTone(0.0, 0.0, operation);
        applyTuneMemoryFor(m_currentBandKey);
    }
}

void Hl2Backend::setTunePower(int percent)
{
    if (recordTunePower(percent)) {
        notifyOperatingStateChanged();
    }
    if (!m_tuning || m_txRoute == hl2::TxRoute::Rf1
        || !TxCoordinator::Command{m_tuneOperation, true}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    applyDrive(percent);
    m_rfDriveOwed = true;
}

bool Hl2Backend::recordTunePower(int percent)
{
    if (m_txRoute == hl2::TxRoute::Rf1) {
        return false;
    }
    const int clamped = std::clamp(percent, 0, 100);
    if (clamped == m_tunePowerPercent) {
        return false;
    }
    m_tunePowerPercent = clamped;
    if (!m_currentBandKey.isEmpty()) {
        m_tuneByBand.insert(m_currentBandKey, clamped);
    }
    if (m_tuneDefaultPercent < 0) {
        m_tuneDefaultPercent = clamped;
    }
    return true;
}

void Hl2Backend::applyTuneMemoryFor(const QString& bandKey)
{
    const int tune = m_tuneByBand.value(bandKey, m_tuneDefaultPercent);
    if (m_tuning || tune < 0 || tune == m_tunePowerPercent) {
        return;
    }
    m_tunePowerPercent = tune;
    TransmitDelta delta;
    delta.tunePower = tune;
    emit transmitChanged(delta);
}

void Hl2Backend::beginTxTail()
{
    m_txTailPending = true;
    if (m_txTailHoldMs <= 0) {
        finishTxTail();
        return;
    }
    if (!m_txTailTimer->isActive()) {
        m_txTailTimer->start(m_txTailHoldMs);
    }
}

void Hl2Backend::cancelTxTail()
{
    if (m_txTailTimer) {
        m_txTailTimer->stop();
    }
    m_txTailPending = false;
}

void Hl2Backend::finishTxTail()
{
    if (!m_txTailPending || m_keyed) {
        return;
    }
    m_txTailPending = false;
    applyBandFilter("unkey");
    if (!m_radioPtt
        && hl2::rxGainDuringTxShortfallDb(lnaEffectiveDb(), m_psEnabled) != 0) {
        for (const auto& r : m_rx) {
            dropPanAverage(r);
        }
    }
    if (m_rfDriveOwed && !m_tuning) {
        m_rfDriveOwed = false;
        applyDrive(operatorDrivePercent());
    }
    applyOwedDriveCeiling();
}

void Hl2Backend::applyDrive(int percent)
{
    m_driveRequestPercent = percent;
    setTxDriveLevel(driveLevelFor(percent));
}

int Hl2Backend::driveLevelFor(int percent) const noexcept
{
    if (!m_txAllowed) {
        return 0;
    }
    int clamped = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    // Every drive path ends here, so the ceiling holds on all of them.
    if (m_heldCeilingPercent) {
        clamped = std::min(clamped, *m_heldCeilingPercent);
    }
    return clamped * kTxDriveMax / 100;
}

int Hl2Backend::operatorDrivePercent() const noexcept
{
    return m_txRoute == hl2::TxRoute::Rf1 ? m_rf1DrivePercent : m_rfPowerPercent;
}

namespace {
QString txRouteToken(hl2::TxRoute route)
{
    return route == hl2::TxRoute::Rf1 ? txRouteRf1Token() : txRouteAntToken();
}
}

ReceiveDispatch Hl2Backend::requestTxRoute(const QString& token)
{
    std::optional<hl2::TxRoute> want;
    if (token == txRouteAntToken()) {
        want = hl2::TxRoute::Ant;
    } else if (token == txRouteRf1Token()) {
        want = hl2::TxRoute::Rf1;
    }
    if (!want) {
        refuseTxRoute(QStringLiteral("HL2: \"%1\" is not a transmit output of this radio "
                                     "(it has ANT and RF1); the output stays %2")
                          .arg(token, txRouteToken(m_txRoute)));
        return ReceiveDispatch::Dispatched;
    }
    if (*want == m_txRoute) {
        for (int ddc = 0; ddc < static_cast<int>(m_rx.size()); ++ddc) {
            emitSliceState(ddc, true);
        }
        return ReceiveDispatch::Dispatched;
    }
    if (m_keyed || m_radioPtt || m_tuning || m_txTailPending) {
        refuseTxRoute(QStringLiteral("HL2: the transmit output cannot change while "
                                     "transmitting; it stays %1. Unkey first.")
                          .arg(txRouteToken(m_txRoute)));
        return ReceiveDispatch::Dispatched;
    }
    applyTxRoute(*want);
    return ReceiveDispatch::Dispatched;
}

void Hl2Backend::applyTxRoute(hl2::TxRoute next)
{
    m_txRoute = next;
    if (next == hl2::TxRoute::Rf1) {
        m_rf1DrivePercent = kRf1StartDrivePercent;
    }
    const int percent = operatorDrivePercent();
    m_driveRequestPercent = percent;
    const int level = driveLevelFor(percent);
    if (m_metis) {
        m_txDriveRegister = level;
        QMetaObject::invokeMethod(m_metis, "setTxRoute", Qt::QueuedConnection,
                                  Q_ARG(int, static_cast<int>(next)), Q_ARG(int, level));
    }
    qCInfo(lcHl2) << "HL2: TX output" << txRouteToken(next) << "— drive" << percent << '%'
                  << (next == hl2::TxRoute::Rf1 ? "(PA off; RF1's own drive)" : "(band drive)");
    TransmitDelta delta;
    delta.rfPower = percent;
    emit transmitChanged(delta);
    for (int ddc = 0; ddc < static_cast<int>(m_rx.size()); ++ddc) {
        emitSliceState(ddc, true);
    }
    notifyOperatingStateChanged();
}

void Hl2Backend::refuseTxRoute(const QString& why)
{
    qCWarning(lcHl2).noquote() << why;
    emit configurationWarning(why);
    for (int ddc = 0; ddc < static_cast<int>(m_rx.size()); ++ddc) {
        emitSliceState(ddc, true);
    }
}

void Hl2Backend::onMetisTxRouteRefused(int actual)
{
    const hl2::TxRoute route = actual == static_cast<int>(hl2::TxRoute::Rf1)
        ? hl2::TxRoute::Rf1 : hl2::TxRoute::Ant;
    if (route != m_txRoute) {
        m_txRoute = route;
        applyDrive(operatorDrivePercent());
        TransmitDelta delta;
        delta.rfPower = operatorDrivePercent();
        emit transmitChanged(delta);
        notifyOperatingStateChanged();
    }
    refuseTxRoute(QStringLiteral("HL2: the radio was transmitting; the transmit output "
                                 "stays %1").arg(txRouteToken(m_txRoute)));
}

std::pair<int, int> Hl2Backend::effectiveTxPassband(const QString& mode) const
{
    const QString u = mode.toUpper();
    const bool ssbVoice = u == QLatin1String("USB") || u == QLatin1String("LSB");
    if (m_txFilterFromOperator && ssbVoice)
        return {m_txFilterLowHz, m_txFilterHighHz};
    return defaultTxPassbandForMode(mode);
}

void Hl2Backend::pushTxPassband(const QString& mode)
{
    const auto [lo, hi] = effectiveTxPassband(mode);
    if (m_txDsp) {
        m_txPassbandSentLowHz = lo;
        m_txPassbandSentHighHz = hi;
        QMetaObject::invokeMethod(m_txDsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, static_cast<double>(lo)),
            Q_ARG(double, static_cast<double>(hi)));
        requestDspChainsPublish();
    }
    TransmitDelta delta;
    delta.txFilterLow = lo;
    delta.txFilterHigh = hi;
    emit transmitChanged(delta);
}

void Hl2Backend::setTxFilter(int lowHz, int highHz)
{
    lowHz = std::clamp(lowHz, 0, kTxAudioMaxHz - 50);
    highHz = std::clamp(highHz, lowHz + 50, kTxAudioMaxHz);

    if (transmitKeyed()) {
        const Receiver* txRx = rx(m_txDdc);
        const auto [shownLo, shownHi] = effectiveTxPassband(txRx ? txRx->mode : QStringLiteral("USB"));
        if (lowHz != shownLo || highHz != shownHi) {
            const auto* txIds = m_ids.byDdc(m_txDdc);
            refuseTransmitChangeWhileKeyed(txIds ? txIds->uiNumber : -1,
                                           tr("TX filter can't change while transmitting."));
        }
        TransmitDelta delta;
        delta.txFilterLow = shownLo;
        delta.txFilterHigh = shownHi;
        emit transmitChanged(delta);
        return;
    }

    m_txFilterFromOperator = true;
    m_txFilterLowHz = lowHz;
    m_txFilterHighHz = highHz;

    qCInfo(lcHl2) << "HL2: TX passband set to" << lowHz << ".." << highHz << "Hz"
                  << "(operator override; mode defaults no longer apply)";

    const Receiver* txRx = rx(m_txDdc);
    const QString txMode = txRx ? txRx->mode : QStringLiteral("USB");
    const auto [applyLo, applyHi] = effectiveTxPassband(txMode);
    if (m_txDsp) {
        m_txPassbandSentLowHz = applyLo;
        m_txPassbandSentHighHz = applyHi;
        QMetaObject::invokeMethod(m_txDsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, static_cast<double>(applyLo)),
            Q_ARG(double, static_cast<double>(applyHi)));
        requestDspChainsPublish();
    }

    notifyOperatingStateChanged();
}

void Hl2Backend::setMicGain(int level)
{
    level = std::clamp(level, 0, 100);
    const bool moved = level != m_micLevel;
    m_micLevel = level;

    if (m_txDsp) {
        QMetaObject::invokeMethod(m_txDsp, "setMicGain", Qt::QueuedConnection,
            Q_ARG(double, 1.0));
        requestDspChainsPublish();
    }

    if (moved)
        notifyOperatingStateChanged();
}

void Hl2Backend::setTxPower(int percent)
{
    const int clamped = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    if (m_txRoute == hl2::TxRoute::Rf1) {
        if (m_applyingBandMemory) {
            return;
        }
        m_rf1DrivePercent = clamped;
        if (m_tuning || (m_rfDriveOwed && m_txTailPending)) {
            return;
        }
        m_rfDriveOwed = false;
        applyDrive(m_rf1DrivePercent);
        return;
    }
    const bool operatorChange = !m_applyingBandMemory
                                && clamped != m_rfPowerPercent;
    m_rfPowerPercent = clamped;
    if (operatorChange) {
        if (!m_currentBandKey.isEmpty())
            m_driveByBand.insert(m_currentBandKey, m_rfPowerPercent);
        if (m_driveDefaultPercent < 0)
            m_driveDefaultPercent = m_rfPowerPercent;
    }
    notifyOperatingStateChanged();
    if (m_tuning)
        return;
    if (m_rfDriveOwed && m_txTailPending)
        return;
    m_rfDriveOwed = false;
    applyDrive(m_rfPowerPercent);
}

void Hl2Backend::setTxDriveLevel(int level)
{
    if (!m_metis)
        return;
    m_txDriveRegister = level;
    QMetaObject::invokeMethod(m_metis, "setTxDriveLevel", Qt::QueuedConnection,
        Q_ARG(int, level));
}

namespace {

[[nodiscard]] int migrateRestoredMicLevel(int level, const QJsonObject& txSetpoints)
{
    const QJsonValue curve = txSetpoints.value(QStringLiteral("micLevelCurve"));
    const int storedCurve = curve.toInt(0);
    if (curve.isDouble() && storedCurve >= AetherSDR::hl2::kMicLevelCurve)
        return level;
    if (!curve.isUndefined() && (!curve.isDouble() || storedCurve < 1)) {
        qCInfo(lcHl2) << "HL2: restored mic level carries a malformed curve"
                      << curve.toVariant() << "- reading it as written";
        return level;
    }
    const int fromCurve = curve.isDouble() ? storedCurve : 1;
    const int migrated = AetherSDR::hl2::micPercentFromCurve2(level);
    if (migrated != level)
        qCInfo(lcHl2) << "HL2: restored mic level" << level
                      << "was stored against mic curve" << fromCurve << "; it is"
                      << migrated << "% on curve" << AetherSDR::hl2::kMicLevelCurve
                      << "(the client attenuator; gain above unity becomes 100 %)";
    return migrated;
}

QString agcModeName(int wdspMode)
{
    switch (wdspMode) {
    case 0:  return QStringLiteral("off");
    case 1:  return QStringLiteral("long");
    case 2:  return QStringLiteral("slow");
    case 3:  return QStringLiteral("med");
    case 4:  return QStringLiteral("fast");
    default: return QStringLiteral("unknown(%1)").arg(wdspMode);
    }
}

}

QVariantList Hl2Backend::gatherDspChains(const std::vector<Hl2RxDsp*>& rxDsps,
                                         Hl2TxDsp* txDsp)
{
    QVariantList chains;

    for (int i = 0; i < static_cast<int>(rxDsps.size()); ++i) {
        Hl2RxDsp* dsp = rxDsps[static_cast<std::size_t>(i)];
        QVariantMap e;
        e[QStringLiteral("chain")] = QStringLiteral("rx-wdsp");
        e[QStringLiteral("receiver")] = i;
        if (!dsp || !dsp->isConfigured()) {
            e[QStringLiteral("level")] = QStringLiteral("not-configured");
            chains.append(e);
            continue;
        }
        const WdspChannel::Config* c = dsp->channelConfig();
        if (!c) {
            e[QStringLiteral("level")] = QStringLiteral("not-configured");
            chains.append(e);
            continue;
        }
        e[QStringLiteral("level")] = QStringLiteral("channel-config");
        e[QStringLiteral("inputRateHz")] = c->inputSampleRate;
        e[QStringLiteral("dspRateHz")] = c->dspSampleRate;
        e[QStringLiteral("outputRateHz")] = c->outputSampleRate;
        e[QStringLiteral("inputBlockSize")] = static_cast<int>(c->inputBlockSize);
        e[QStringLiteral("dspBlockSize")] = static_cast<int>(c->dspBlockSize);
        e[QStringLiteral("outputBlockSize")] =
            static_cast<int>(dsp->channelOutputBlockSize());
        e[QStringLiteral("filterLowHz")] = c->filterLowHz;
        e[QStringLiteral("filterHighHz")] = c->filterHighHz;
        e[QStringLiteral("agcMode")] = agcModeName(c->agcMode);
        e[QStringLiteral("agcMaxGainDb")] = c->maximumAgcGainDb;
        e[QStringLiteral("agcSlopeDb")] = c->agcSlopeDb;
        e[QStringLiteral("agcFixedGainDb")] = c->agcFixedGainDb;
        e[QStringLiteral("apfRun")] = c->apfEnabled;
        e[QStringLiteral("apfCenterHz")] = c->apfCenterHz;
        e[QStringLiteral("apfBandwidthHz")] = c->apfBandwidthHz;
        e[QStringLiteral("apfGain")] = c->apfGain;
        e[QStringLiteral("nrRequested")] = dsp->noiseReductionRequested();
        e[QStringLiteral("nrRun")] = dsp->noiseReductionApplied();
        e[QStringLiteral("nrLevel")] = dsp->noiseReductionLevel();
        e[QStringLiteral("anfRequested")] = dsp->autoNotchRequested();
        e[QStringLiteral("anfRun")] = dsp->autoNotchApplied();
        e[QStringLiteral("anfLevel")] = dsp->autoNotchLevel();
        e[QStringLiteral("wdspNotchCount")] = dsp->wdspNotchCount();
        e[QStringLiteral("appliedNoiseBlanker")] =
            dsp->appliedNoiseBlankerEnabled();
        chains.append(e);
    }

    if (txDsp) {
        QVariantMap e;
        e[QStringLiteral("chain")] = QStringLiteral("hl2-tx");
        if (!txDsp->isConfigured()) {
            e[QStringLiteral("level")] = QStringLiteral("not-configured");
            chains.append(e);
            return chains;
        }
        const Hl2TxDsp::Config& t = txDsp->config();
        e[QStringLiteral("modulator")] =
            QString::fromLatin1(Hl2TxDsp::modulatorName());
        const int txChannelId = txDsp->wdspChannelId();
        const WdspChannel::Config* channel = txDsp->channelConfig();
        e[QStringLiteral("level")] = channel ? QStringLiteral("channel-config")
                                             : QStringLiteral("dsp-config");
        if (txChannelId >= 0) {
            e[QStringLiteral("wdspChannelId")] = txChannelId;
            e[QStringLiteral("modulatorFaultBlocks")] =
                static_cast<qulonglong>(txDsp->modulatorFaultBlocks());
            e[QStringLiteral("modulatorBlocks")] =
                static_cast<qulonglong>(txDsp->modulatorBlocks());
        }
        e[QStringLiteral("inputRateHz")] = t.inputSampleRateHz;
        e[QStringLiteral("outputRateHz")] = t.outputSampleRateHz;
        e[QStringLiteral("dspBlockSize")] = channel
            ? static_cast<int>(channel->dspBlockSize) : t.dspBlockSize;
        if (channel) {
            e[QStringLiteral("inputBlockSize")] = static_cast<int>(channel->inputBlockSize);
            e[QStringLiteral("dspRateHz")] = channel->dspSampleRate;
        }
        e[QStringLiteral("filterLowHz")] = channel ? channel->filterLowHz : t.filterLowHz;
        e[QStringLiteral("filterHighHz")] = channel ? channel->filterHighHz : t.filterHighHz;
        e[QStringLiteral("alcEnabled")] = t.alcEnabled;
        e[QStringLiteral("alcTargetPeak")] = t.alcTargetPeak;
        e[QStringLiteral("alcReleaseSec")] = t.alcReleaseSec;
        e[QStringLiteral("micGainLinear")] = txDsp->micGain();
        chains.append(e);
    }
    return chains;
}

QVariantList Hl2Backend::dspChains() const
{
    return m_dspChains;
}

void Hl2Backend::requestDspChainsPublish()
{
    if (m_dspChainsPublishTimer && !m_dspChainsPublishTimer->isActive()) {
        m_dspChainsPublishTimer->start();
    }
}

void Hl2Backend::postDspChainsGather()
{
    if (!m_metis || !m_ioThread || !m_ioThread->isRunning()) {
        return;
    }
    const quint64 generation = m_connectGeneration;
    const quint64 epoch = m_dspChainsEpoch;
    QMetaObject::invokeMethod(m_metis, [this, generation, epoch] {
        QVariantList chains = gatherDspChains(m_ioDsps, m_txDsp);
        QMetaObject::invokeMethod(this, [this, chains = std::move(chains), generation, epoch] {
            acceptDspChains(chains, generation, epoch);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void Hl2Backend::acceptDspChains(const QVariantList& chains, quint64 connectGeneration,
                                 quint64 epoch)
{
    if (connectGeneration != m_connectGeneration || epoch != m_dspChainsEpoch) {
        return;
    }
    m_dspChains = chains;
}

void Hl2Backend::withdrawCachedTxChain()
{
    ++m_dspChainsEpoch;
    for (QVariant& entry : m_dspChains) {
        if (entry.toMap().value(QStringLiteral("chain")).toString()
            == QLatin1String("hl2-tx")) {
            entry = notConfiguredTxChain();
        }
    }
    requestDspChainsPublish();
}

void Hl2Backend::settleDspChainsForTest()
{
    if (!m_metis || !m_ioThread || !m_ioThread->isRunning()
        || QThread::currentThread() == m_ioThread) {
        return;
    }
    postDspChainsGather();
    QMetaObject::invokeMethod(m_metis, [] {}, Qt::BlockingQueuedConnection);
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
}

void Hl2Backend::invokeExtension(const QString& ns, const QString& verb, quint64 requestId,
                                 const QVariant& arg)
{
    if (ns == QLatin1String("hl2")) {
        if (verb.startsWith(QLatin1String("puresignal."))) {
            invokePureSignal(verb, requestId, arg);
            return;
        }
        if (verb.startsWith(QLatin1String("txprocessing."))) {
            invokeTxProcessing(verb, requestId, arg);
            return;
        }
        if (verb.startsWith(QLatin1String("levelcal."))) {
            invokeLevelCal(verb, requestId, arg);
            return;
        }
        if (verb == QLatin1String("freqcal.set")) {
            if (m_hw.cl1RefClock && Hl2FreqCal::clampPpb(arg.toInt()) != 0) {
                if (requestId != 0) {
                    emit extensionError(requestId,
                        QStringLiteral("freqcal: the radio is locked to an external 10 MHz "
                                       "reference at CL1, which already removes the crystal's "
                                       "error — a manual correction would reintroduce it. "
                                       "Clear the CL1 setting on the HL2 Hardware page first."));
                }
                return;
            }
            applyFreqCalPpb(arg.toInt(), true);
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(m_freqCalPpb));
            return;
        }
        if (verb == QLatin1String("freqcal.set_live")) {
            if (m_hw.cl1RefClock && Hl2FreqCal::clampPpb(arg.toInt()) != 0) {
                if (requestId != 0) {
                    emit extensionError(requestId,
                        QStringLiteral("freqcal: locked to the external reference at CL1"));
                }
                return;
            }
            applyFreqCalPpb(arg.toInt(), false);
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(m_freqCalPpb));
            return;
        }
        if (verb == QLatin1String("hw.get")) {
            if (requestId != 0) {
                emit extensionResult(requestId, hardwareOptionsReport());
            }
            return;
        }
        if (verb == QLatin1String("hw.set")) {
            const QVariantMap in = arg.toMap();
            if (in.value(QStringLiteral("refuseWhileTransmitting")).toBool()
                && (m_keyed || m_radioPtt || m_tuning || m_txTailPending)) {
                qCWarning(lcHl2) << "HL2: hardware options not changed — transmitting";
                if (requestId != 0) {
                    emit extensionError(requestId,
                        QStringLiteral("hw.set: refused while transmitting"));
                }
                return;
            }
            Hl2HardwareOptions next = m_hw;
            const auto boolOr = [&in](const char* key, bool current) {
                const auto it = in.constFind(QLatin1String(key));
                return it == in.constEnd() ? current : it->toBool();
            };
            if (in.contains(QStringLiteral("codec"))) {
                m_hwCodecSuggested = false;
                next.codec = Hl2HardwareOptions::clampCodec(
                    in.value(QStringLiteral("codec")).toInt());
                if (next.codec != m_hw.codec) {
                    next.ditherBit = Hl2HardwareOptions::ditherBitOnCodecChange(
                        next.codec, m_hw.ditherBit);
                }
            }
            if (in.contains(QStringLiteral("filterBoard"))) {
                m_hwFilterBoardSuggested = false;
                next.filterBoard = Hl2HardwareOptions::clampFilterBoard(
                    in.value(QStringLiteral("filterBoard")).toInt());
            }
            next.ditherBit   = boolOr("ditherBit", next.ditherBit);
            next.randomBit   = boolOr("randomBit", next.randomBit);
            next.n2adrHpf    = boolOr("n2adrHpf", next.n2adrHpf);
            next.cl1RefClock = boolOr("cl1RefClock", next.cl1RefClock);
            next.atuGateware = boolOr("atuGateware", next.atuGateware);
            if (in.contains(QStringLiteral("speakerLevelPercent")))
                next.speakerLevelPercent = Hl2HardwareOptions::clampSpeakerLevel(
                    in.value(QStringLiteral("speakerLevelPercent")).toInt());
            applyHardwareOptions(next, true);
            if (requestId != 0) {
                emit extensionResult(requestId, hardwareOptionsReport());
            }
            return;
        }
        if (verb == QLatin1String("cwlead.get") || verb == QLatin1String("cwlead.set")) {
            int ms = Hl2Settings::cwEdgeLeadMs();
            if (verb == QLatin1String("cwlead.set")) {
                const QVariant v = arg.toMap().value(QStringLiteral("edgeLeadMs"));
                bool ok = false;
                const int asked = v.toInt(&ok);
                if (!v.isValid() || !ok) {
                    if (requestId != 0)
                        emit extensionError(requestId, QStringLiteral("cwlead.set needs edgeLeadMs"));
                    return;
                }
                ms = Hl2Settings::setCwEdgeLeadMs(asked);
                if (m_metis) {
                    QMetaObject::invokeMethod(m_metis, "setCwEdgeLeadMs", Qt::QueuedConnection,
                                              Q_ARG(int, ms));
                }
                qCInfo(lcHl2) << "HL2 CW: edge lead" << ms << "ms";
            }
            if (requestId != 0) {
                emit extensionResult(requestId, QVariantMap{
                    {QStringLiteral("edgeLeadMs"), ms},
                    {QStringLiteral("minMs"), Hl2Settings::kCwEdgeLeadMinMs},
                    {QStringLiteral("maxMs"), Hl2Settings::kCwEdgeLeadMaxMs},
                    {QStringLiteral("defaultMs"), Hl2Settings::kCwEdgeLeadDefaultMs},
                });
            }
            return;
        }
        if (verb == QLatin1String("freqcal.get")) {
            if (requestId != 0) {
                emit extensionResult(requestId, QVariantMap{
                    {QStringLiteral("ppb"), m_freqCalPpb},
                    {QStringLiteral("effectiveClockHz"),
                     Hl2FreqCal::effectiveClockHz(m_freqCalPpb)},
                    {QStringLiteral("scale"), m_freqCalScale},
                    {QStringLiteral("externalReference"), m_hw.cl1RefClock},
                });
            }
            return;
        }
        if (verb == QLatin1String("bandscope.enable")) {
            const bool on = arg.toBool() && m_connected;
            m_bandscopeOwnedByAutoGain = false;
            QMetaObject::invokeMethod(m_metis, "setBandscopeEnabled",
                                      Qt::QueuedConnection, Q_ARG(bool, on));
            if (requestId != 0) {
                emit extensionResult(requestId, QVariantMap{
                    {QStringLiteral("enabled"), on},
                });
            }
            return;
        }
        if (verb == QLatin1String("bandscope.frame")) {
            if (requestId == 0) {
                return;
            }
            if (!m_connected) {
                emit extensionError(requestId,
                                    QStringLiteral("Not connected to a radio."));
                return;
            }
            if (m_bandscopeFrameRequest != 0) {
                emit extensionError(
                    requestId,
                    QStringLiteral("A bandscope frame is already pending."));
                return;
            }
            m_bandscopeFrameRequest = requestId;
            QMetaObject::invokeMethod(m_metis, "requestBandscopeFrame",
                                      Qt::QueuedConnection);
            return;
        }
        if (verb == QLatin1String("ioboard.status")) {
            if (requestId == 0) {
                return;
            }
            if (!m_connected) {
                emit extensionError(requestId,
                                    QStringLiteral("Not connected to a radio."));
                return;
            }
            if (m_ioBoardStatusRequest != 0) {
                emit extensionError(
                    requestId, QStringLiteral("An IO board read is already pending."));
                return;
            }
            m_ioBoardStatusRequest = requestId;
            QMetaObject::invokeMethod(m_metis, "requestIoBoardStatus",
                                      Qt::QueuedConnection);
            return;
        }
        if (verb == QLatin1String("nb.get")) {
            if (requestId != 0) {
                QVariantList rxList;
                for (std::size_t i = 0; i < m_rx.size(); ++i) {
                    const Receiver& r = m_rx[i];
                    const auto* ids = m_ids.byDdc(static_cast<int>(i));
                    const WdspChannel::NoiseBlanker appliedKind =
                        r.dsp ? r.dsp->appliedNoiseBlankerKind()
                              : WdspChannel::NoiseBlanker::Off;
                    const bool appliedOn = appliedKind != WdspChannel::NoiseBlanker::Off;
                    const int appliedLevel =
                        r.dsp ? r.dsp->appliedNoiseBlankerLevel() : 0;
                    const WdspChannel::NoiseBlankerFill appliedFill =
                        r.dsp ? r.dsp->appliedNoiseBlankerFill()
                              : WdspChannel::NoiseBlankerFill::Zero;
                    rxList.append(QVariantMap{
                        {QStringLiteral("ddc"), static_cast<int>(i)},
                        {QStringLiteral("panId"), ids ? ids->panId : QString()},
                        {QStringLiteral("on"), appliedOn},
                        {QStringLiteral("kind"), static_cast<int>(appliedKind)},
                        {QStringLiteral("level"), appliedLevel},
                        {QStringLiteral("fill"), static_cast<int>(appliedFill)},
                        {QStringLiteral("requestedOn"),
                         r.nbKind != AetherSDR::NoiseBlankerKind::Off},
                        {QStringLiteral("requestedKind"), static_cast<int>(r.nbKind)},
                        {QStringLiteral("requestedLevel"), r.nbLevel},
                        {QStringLiteral("requestedFill"), static_cast<int>(r.nbFill)},
                        {QStringLiteral("hasChain"), r.dsp != nullptr},
                        {QStringLiteral("threshold"),
                         WdspChannel::noiseBlankerThresholdForLevel(appliedLevel)},
                    });
                }
                emit extensionResult(requestId, QVariantMap{
                    {QStringLiteral("receivers"), rxList},
                });
            }
            return;
        }
    }
    if (requestId != 0)
        emit extensionError(requestId, QStringLiteral("hl2: no extension verbs implemented"));
}

namespace {
const char* autoGainReasonText(AetherSDR::hl2::AutoGainReason r)
{
    using R = AetherSDR::hl2::AutoGainReason;
    switch (r) {
    case R::Disarmed:       return "off";
    case R::Warmup:         return "warming up";
    case R::Keyed:          return "held — transmitting";
    case R::UnkeyHoldoff:   return "held — settling after unkey";
    case R::Void:           return "waiting — too few observations";
    case R::Stale:          return "held — no observations (is the radio streaming?)";
    case R::Cooldown:       return "clipping — waiting out the attack cooldown";
    case R::AttackHot:      return "reducing gain — clipping most of the time";
    case R::AttackMarginal: return "reducing gain — clipping occasionally";
    case R::AtFloor:        return "AT FLOOR and still clipping";
    case R::Dwell:          return "clean — waiting before giving gain back";
    case R::ReleaseHold:    return "clean — holding at this band's known limit";
    case R::HeadroomHold:   return "clean — not enough measured headroom for a step";
    case R::HeadroomAbsent: return "held — no wideband headroom reading";
    case R::Release:        return "giving gain back";
    case R::Idle:           return "clean — nothing held";
    }
    return "unknown";
}
}

void Hl2Backend::publishFrontEndOverload()
{
    AetherSDR::FrontEndOverload s;

    using W = AetherSDR::hl2::AutoGainWindow;
    const W w = AetherSDR::hl2::classifyWindow(
        m_adcWindowSamples, m_adcOverloadWindowSamples, m_autoGainConfig);
    switch (w) {
    case W::Void:     s.level = AetherSDR::FrontEndLevel::Unobserved; break;
    case W::Clean:    s.level = AetherSDR::FrontEndLevel::Clean;      break;
    case W::Marginal: s.level = AetherSDR::FrontEndLevel::Marginal;   break;
    case W::Hot:      s.level = AetherSDR::FrontEndLevel::Hot;        break;
    }

    if (m_autoGainReason == AetherSDR::hl2::AutoGainReason::AtFloor) {
        s.level = AetherSDR::FrontEndLevel::AtFloor;
    }

    s.autoArmed = m_autoRfGainEnabled;
    s.autoOffsetDb = m_autoGainState.offsetDb;
    s.reason = QString::fromUtf8(autoGainReasonText(m_autoGainReason));

    if (s == m_lastFrontEndOverload) {
        return;
    }
    m_lastFrontEndOverload = s;
    emit frontEndOverloadChanged(s);
}

IRadioBackend::HealthSnapshot Hl2Backend::healthSnapshot() const
{
    return healthSnapshot(hl2::steadyNowNs());
}

IRadioBackend::HealthSnapshot Hl2Backend::healthSnapshot(std::int64_t nowNs) const
{
    HealthSnapshot h;
    h.swrPublication = HealthSnapshot::SwrPublication{
        m_connectGeneration, m_swrPublicationEpoch, m_sessionSwrForwardWindows,
        m_sessionSwrGateClears, m_keyed};
    auto put = [&h](const char* key, const QString& label, const QVariant& v) {
        const QString k = QString::fromLatin1(key);
        h.order.append(k);
        h.labels.insert(k, label);
        if (v.isValid())
            h.values.insert(k, v);
    };
    auto section = [&h](const char* key, const QString& title) {
        h.sections.insert(QString::fromLatin1(key), title);
    };
    auto opt = [](const auto& o) -> QVariant {
        return o ? QVariant(*o) : QVariant();
    };

    static const Hl2Telemetry kNoInBandReadings{};
    const bool inBandLive = telemetryLinkState() == Hl2LinkState::Streaming;
    const Hl2Telemetry& t = inBandLive ? m_telemetry : kNoInBandReadings;

    section("connected", QStringLiteral("Radio"));
    put("connected", QStringLiteral("Connected"), m_connected);
    put("model", QStringLiteral("Model"), QStringLiteral("Hermes-Lite 2"));
    put("firmwareVersion", QStringLiteral("Firmware version"),
        opt(t.firmwareVersion));

    section("adcOverload", QStringLiteral("Converter"));
    put("adcOverload", QStringLiteral("ADC overload (pre-DDC, 0–38.4 MHz)"),
        opt(t.adcOverload));
    for (const auto& ids : m_ids.all()) {
        const Receiver* r = rx(ids.ddcIndex);
        if (!r)
            continue;
        const QString suffix = m_ids.size() > 1
                                   ? QStringLiteral(" (RX%1)").arg(ids.uiNumber + 1)
                                   : QString();
        const std::optional<double> peak =
            r->dsp ? r->dsp->adcPeakDbfs() : std::nullopt;
        const bool realPeak = peak && hl2::adcMeterReadingIsReal(*peak);
        put(QStringLiteral("adcSlicePeakDbfs%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("ADC peak, post-DDC slice (uncalibrated dBFS)") + suffix,
            realPeak ? QVariant(QString::number(*peak, 'f', 2)) : QVariant());
        const std::optional<std::int64_t> ago =
            r->dsp ? hl2::slicePeakAgeMs(r->dsp->adcPeakObservedAtNs(), nowNs)
                   : std::nullopt;
        put(QStringLiteral("adcSliceObservedAgoMs%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("Post-DDC slice peak observed (ms ago)") + suffix,
            ago ? QVariant(static_cast<qulonglong>(*ago)) : QVariant());
        const hl2::AdcPairing verdict =
            hl2::adcPairing(realPeak,
                            realPeak ? *peak : std::numeric_limits<double>::quiet_NaN(),
                            hl2::slicePeakIsCurrent(ago),
                            m_sliceSampling.applied(
                                r->dsp ? r->dsp->adcPeakObservedAtNs() : 0),
                            t.adcOverload.has_value(),
                            t.adcOverload.value_or(false));
        const QString headroom =
            realPeak ? QString::number(hl2::sliceHeadroomDb(*peak), 'f', 1) : QString();
        const bool overFullScale = realPeak && hl2::sliceHeadroomDb(*peak) < 0.0;
        QVariant pairing;
        switch (verdict) {
        case hl2::AdcPairing::Unknown:
            break;
        case hl2::AdcPairing::BothClear:
            pairing = QStringLiteral(
                          "agree — no converter overload, slice %1 dB below full scale")
                          .arg(headroom);
            break;
        case hl2::AdcPairing::ConverterOnly:
            pairing = QStringLiteral(
                          "DISAGREE — converter overloading while this slice sits %1 dB "
                          "below full scale; the signal doing it is elsewhere in "
                          "0–38.4 MHz")
                          .arg(headroom);
            break;
        case hl2::AdcPairing::SliceOnly:
            pairing = overFullScale
                          ? QStringLiteral(
                                "DISAGREE — slice above full scale, converter not "
                                "overloading; the level is arriving through the DDC, "
                                "not at the front end")
                          : QStringLiteral(
                                "DISAGREE — slice within %1 dB of full scale, converter "
                                "not overloading; the level is arriving through the "
                                "DDC, not at the front end")
                                .arg(headroom);
            break;
        case hl2::AdcPairing::BothHot:
            pairing = overFullScale
                          ? QStringLiteral(
                                "agree — converter overloading and the slice is above "
                                "full scale; the strong signal is in this slice")
                          : QStringLiteral(
                                "agree — converter overloading and the slice is within "
                                "%1 dB of full scale; the strong signal is in this "
                                "slice")
                                .arg(headroom);
            break;
        }
        put(QStringLiteral("adcPairing%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("Pre-DDC vs post-DDC") + suffix, pairing);
    }
    put("lnaGainDb", QStringLiteral("LNA gain (dB)"), lnaEffectiveDb());
    put("lnaBaselineDb", QStringLiteral("LNA baseline (dB, operator)"), m_lnaGainDb);
    put("lnaAutoOffsetDb", QStringLiteral("LNA auto offset (dB below baseline)"),
        m_lnaAutoOffsetDb);
    put("adcClipWindowSamples", QStringLiteral("ADC observations (last window)"),
        m_adcWindowSamples > 0 ? QVariant(m_adcWindowSamples) : QVariant());
    put("adcClipWindowOverload", QStringLiteral("ADC clipped observations (last window)"),
        m_adcWindowSamples > 0 ? QVariant(m_adcOverloadWindowSamples) : QVariant());
    {
        const auto pct = AetherSDR::hl2::adcClipRatePercent(
            m_adcWindowSamples, m_adcOverloadWindowSamples, kAdcMinWindowSamples);
        put("adcClipWindowPct", QStringLiteral("ADC clip rate (last window, %)"),
            pct ? QVariant(*pct) : QVariant());
    }
    put("adcClipWindowMs", QStringLiteral("Window length (ms)"),
        m_adcWindowMs > 0 ? QVariant(m_adcWindowMs) : QVariant());
    put("adcClipTotalSamples", QStringLiteral("ADC observations (since connect)"),
        m_adcTotalSamples > 0 ? QVariant(m_adcTotalSamples) : QVariant());
    put("adcClipTotalOverload", QStringLiteral("ADC clipped observations (since connect)"),
        m_adcTotalSamples > 0 ? QVariant(m_adcTotalOverloadSamples) : QVariant());
    {
        const auto pct = AetherSDR::hl2::adcClipRatePercent(
            static_cast<int>(m_adcTotalSamples > 1'000'000'000u
                                 ? 1'000'000'000u : m_adcTotalSamples),
            static_cast<int>(m_adcTotalOverloadSamples > 1'000'000'000u
                                 ? 1'000'000'000u : m_adcTotalOverloadSamples),
            kAdcMinWindowSamples);
        put("adcClipSessionPct", QStringLiteral("ADC clip rate (since connect, %)"),
            pct ? QVariant(*pct) : QVariant());
    }
    put("adcObservedMsAgo", QStringLiteral("ADC last observed (ms ago)"),
        m_adcWindowClock.isValid() ? QVariant(qint64(m_adcWindowClock.elapsed()))
                                   : QVariant());
    put("autoRfGain", QStringLiteral("Auto RF gain"), m_autoRfGainEnabled);
    put("autoRfGainFloorDb", QStringLiteral("Auto RF gain floor (dB below baseline)"),
        m_autoGainConfig.maxOffsetDb);
    put("autoRfGainMode", QStringLiteral("Auto RF gain mode"), m_autoGainMode);
    put("autoRfGainProbeIntervalMs",
        QStringLiteral("Auto RF gain probe interval (ms, 0 = not probing)"),
        m_autoGainConfig.probeConfirmMs > 0
            ? QVariant(qint64(m_autoGainState.dwellRequiredMs > 0
                                  ? m_autoGainState.dwellRequiredMs
                                  : m_autoGainConfig.releaseDwellMs))
            : QVariant(qint64(0)));
    put("autoRfGainState", QStringLiteral("Auto RF gain state"),
        QString::fromLatin1(autoGainReasonText(m_autoGainReason)));

    if (m_autoGainConfig.requireHeadroomToRelease) {
        const AetherSDR::hl2::HeadroomObservation h =
            AetherSDR::hl2::bandscopeHeadroom(m_bandscopeBlock,
                                              bandscopeBlockAgeMs());
        put("autoRfGainReleaseNeedsDb",
            QStringLiteral("Auto RF gain: headroom needed to release (dB)"),
            QString::number(m_autoGainConfig.releaseStepDb
                                + m_autoGainConfig.headroomBiasDb
                                + m_autoGainConfig.releaseHeadroomMarginDb,
                            'f', 2));
        put("autoRfGainHeadroomBiasDb",
            QStringLiteral("Auto RF gain: gated-peak bias budgeted (dB)"),
            QString::number(m_autoGainConfig.headroomBiasDb, 'f', 2));
        put("autoRfGainHeadroomDb",
            QStringLiteral("Auto RF gain: measured headroom (dB below clip)"),
            h.isMeasurement() ? QVariant(QString::number(h.headroomDb, 'f', 2))
                              : QVariant());
    }

    section("txInhibited", QStringLiteral("Transmit"));
    put("txInhibited", QStringLiteral("TX inhibited"), opt(t.txInhibited));
    put("ptt", QStringLiteral("PTT (radio)"), inBandLive ? QVariant(t.ptt) : QVariant());
    put("keyed", QStringLiteral("Keyed (app)"), m_keyed);
    put("tuning", QStringLiteral("Tune carrier"), m_tuning);
    put("txFifoFillMsbs", QStringLiteral("TX FIFO fill (0-127, coarse)"),
        opt(t.txFifoFillMsbs));
    put("txFifoRecovery", QStringLiteral("TX pacing fault (under OR overrun)"),
        opt(t.txFifoRecovery));

    put("rfPowerPercent", QStringLiteral("Drive requested (0-100)"), m_rfPowerPercent);
    put("txDriveRegister", QStringLiteral("Drive written (raw 0-255)"),
        m_txDriveRegister >= 0 ? QVariant(m_txDriveRegister) : QVariant());
    put("txDriveGated", QStringLiteral("Drive held at 0 by the TX gate"), !m_txAllowed);
    put("driveCeilingPercent", QStringLiteral("Drive ceiling (0-100, amplifier input)"),
        m_heldCeilingPercent ? QVariant(*m_heldCeilingPercent) : QVariant());
    put("txRoute", QStringLiteral("TX output (RF1: PA off, forward power not measured)"),
        txRouteToken(m_txRoute));
    put("rf1DrivePercent", QStringLiteral("Drive requested on RF1 (0-100)"),
        m_txRoute == hl2::TxRoute::Rf1 ? QVariant(m_rf1DrivePercent) : QVariant());

    section("micLevel", QStringLiteral("Transmit voice chain"));
    put("micLevel", QStringLiteral("Mic slider (0-100 %, client PC mic gain, 100 = unity)"),
        m_micLevel);
    put("micGainDb", QStringLiteral("Mic gain requested (dB, client attenuator)"),
        micPercentToGainDb(m_micLevel));
    put("micMuted", QStringLiteral("Mic muted (slider at 0)"), m_micLevel == 0);
    put("micGainAppliedLinear", QStringLiteral("Mic gain at the modulator (linear)"),
        std::isnan(m_appliedMicGainLinear) ? QVariant()
                                           : QVariant(m_appliedMicGainLinear));
    put("txAudioSource", QStringLiteral("Audio source this over (mic slider applies?)"),
        [this]() -> QVariant {
            QStringList carried;
            if (m_txAudioEngineGenerated)
                carried << QStringLiteral("engine-generated (slider bypassed)");
            if (m_txAudioClientLeveled)
                carried << QStringLiteral("client-leveled (slider bypassed)");
            if (carried.isEmpty() && m_txMicPeakMaxDbfs > -139.0f)
                carried << QStringLiteral("microphone (slider applies)");
            if (carried.isEmpty())
                return QVariant();
            return carried.join(QStringLiteral(" + "));
        }());
    put("micInput", QStringLiteral("Microphone input (PC, or MIC on the AK4951 codec)"),
        m_micSource == hl2::MicSource::Codec ? QStringLiteral("MIC") : QStringLiteral("PC"));
    put("txMicPeakDbfs", QStringLiteral("Mic peak this over (dBFS)"),
        m_txMicPeakMaxDbfs > -139.0f ? QVariant(m_txMicPeakMaxDbfs) : QVariant());
    put("alcTargetPeak",
        QStringLiteral("ALC target peak (linear, all paths)"),
        m_alcTargetPeak);
    put("alcGainDb", QStringLiteral("ALC gain applied (dB)"),
        std::isnan(m_alcGainDb) ? QVariant() : QVariant(m_alcGainDb));
    put("alcPeakDbfs", QStringLiteral("Post-ALC peak (dBFS)"),
        std::isnan(m_alcPeakDbfs) ? QVariant() : QVariant(m_alcPeakDbfs));
    {
        put("txPassbandHz", QStringLiteral("TX passband in use (Hz)"),
            QStringLiteral("%1 .. %2").arg(m_txPassbandSentLowHz)
                .arg(m_txPassbandSentHighHz));
        put("txPassbandFromOperator", QStringLiteral("TX passband is an operator override"),
            m_txFilterFromOperator);
    }

    section("temperatureC", QStringLiteral("Analog / thermal"));
    put("temperatureC", QStringLiteral("PA temperature (°C)"),
        (inBandLive && m_havePaTemp) ? QVariant(m_paTempC) : QVariant());
    put("temperatureRaw", QStringLiteral("Temperature (raw counts)"),
        opt(t.temperatureRaw));
    put("paCurrentA", QStringLiteral("PA current (A)"),
        t.biasCurrentRaw ? QVariant(hl2PaCurrentAmps(*t.biasCurrentRaw)) : QVariant());
    put("biasCurrentRaw", QStringLiteral("PA bias current (raw counts)"),
        opt(t.biasCurrentRaw));

    section("forwardPowerRaw", QStringLiteral("Directional coupler (uncalibrated)"));
    put("forwardPowerRaw", QStringLiteral("Forward (raw counts)"),
        opt(t.forwardPowerRaw));
    put("forwardPowerW", QStringLiteral("Forward (W, approx — instantaneous)"),
        t.forwardPowerRaw
            ? QVariant(directionalWatts(*t.forwardPowerRaw)) : QVariant());
    put("forwardPowerPeakW",
        QStringLiteral("Forward (W, approx — peak HOLD, display only)"),
        t.forwardPowerRaw ? QVariant(m_fwdPeakWatts) : QVariant());
    put("forwardPowerSkippedTotal",
        QStringLiteral("Forward responses skipped, not measurements (since connect)"),
        m_fwdTotalResponses > 0 ? QVariant(m_fwdTotalSkipped) : QVariant());
    put("reversePowerRaw", QStringLiteral("Reverse (raw counts)"),
        opt(t.reversePowerRaw));
    put("reversePowerW", QStringLiteral("Reverse (W, approx)"),
        t.reversePowerRaw
            ? QVariant(directionalWatts(*t.reversePowerRaw)) : QVariant());
    put(HealthSnapshot::kSwrGateCounts,
        QStringLiteral("Forward counts required for SWR"),
        t.forwardPowerPeakRaw ? QVariant(kMinForwardCountsForSwr) : QVariant());
    put(HealthSnapshot::kSwrGateClearsWhileKeyed,
        QStringLiteral("Keyed windows clearing the SWR gate"),
        t.forwardPowerPeakRaw ? QVariant(m_keyedSwrGateClears) : QVariant());
    put(HealthSnapshot::kForwardWindowPeakRaw,
        QStringLiteral("Forward (raw counts, window peak)"),
        opt(t.forwardPowerPeakRaw));
    {
        QVariant swr;
        if (t.forwardPowerRaw && t.reversePowerRaw
            && *t.forwardPowerRaw >= kMinForwardCountsForSwr) {
            if (const auto v = swrFromRaw(*t.forwardPowerRaw,
                                          *t.reversePowerRaw))
                swr = *v;
        }
        put("swr", QStringLiteral("SWR"), swr);
    }

    section("telemetrySource", QStringLiteral("Telemetry source"));
    put("telemetrySource", QStringLiteral("Source"),
        hl2TelemetrySource(m_connected,
                           inBandLive && t.temperatureRaw.has_value(),
                           m_telemetryService
                               && m_telemetryService->lastReply().has_value()));

    section("bandFilter", QStringLiteral("Front end"));
    put("bandFilter", QStringLiteral("J16 filter byte"),
        (m_ocFilterByte >= 0 && m_ocFilterByte <= 0x7F)
            ? QVariant(QString::asprintf("0x%02X — %s", m_ocFilterByte,
                       ocFilterName(static_cast<std::uint8_t>(m_ocFilterByte))))
            : QVariant());
    for (const auto& ids : m_ids.all()) {
        const Receiver* r = rx(ids.ddcIndex);
        if (!r)
            continue;
        const QString suffix = m_ids.size() > 1
                                   ? QStringLiteral(" (RX%1)").arg(ids.uiNumber + 1)
                                   : QString();
        put(QStringLiteral("rxFrequencyHz%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("Slice frequency (Hz)") + suffix,
            static_cast<qulonglong>(r->sliceFreqHz < 0 ? 0 : r->sliceFreqHz));
        put(QStringLiteral("ncoHz%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DDC / pan centre (Hz)") + suffix,
            static_cast<qulonglong>(r->ncoHz < 0 ? 0 : r->ncoHz));
    }

    section("sampleRateHz", QStringLiteral("Link"));
    put("receivers", QStringLiteral("Active receivers"), m_ids.size());
    put("sampleRateHz", QStringLiteral("IQ sample rate (Hz)"), m_sampleRateHz);
    put("ep6MbitPerSec", QStringLiteral("EP6 wire rate (Mbit/s)"),
        QString::number(ep6BitsPerSecond(m_sampleRateHz, m_ids.empty() ? 1 : m_ids.size())
                            / 1.0e6, 'f', 1));
    put("droppedPackets", QStringLiteral("Dropped EP6 packets"),
        static_cast<qulonglong>(m_drops));
    put("silenceRecoveryAttempts", QStringLiteral("EP6 silence recoveries attempted"),
        static_cast<qulonglong>(m_silenceRecoveryAttempts));
    put("silenceRecoveriesCompleted", QStringLiteral("EP6 silence recoveries completed"),
        static_cast<qulonglong>(m_silenceRecoveriesCompleted));
    for (const auto& ids : m_ids.all()) {
        const Receiver* r = rx(ids.ddcIndex);
        if (!r)
            continue;
        const QString suffix = m_ids.size() > 1
                                   ? QStringLiteral(" (RX%1)").arg(ids.uiNumber + 1)
                                   : QString();
        put(QStringLiteral("spectrumGapDiscards%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("Panadapter frames discarded at a sequence gap") + suffix,
            r->dsp ? QVariant(static_cast<qulonglong>(r->dsp->spectrumGapDiscards()))
                   : QVariant());
    }
    put("bandscopeEnabled", QStringLiteral("Wideband bandscope (EP4)"),
        m_bandscopeEnabled);
    put("ep4Packets", QStringLiteral("Bandscope packets"),
        static_cast<qulonglong>(m_ep4Packets));
    put("ep4Drops", QStringLiteral("Dropped EP4 packets"),
        static_cast<qulonglong>(m_ep4Drops));
    put("ep4Rewinds", QStringLiteral("EP4 sequence rewinds"),
        static_cast<qulonglong>(m_ep4Rewinds));
    put("bandscopeBlocks", QStringLiteral("Bandscope blocks accepted"),
        static_cast<qulonglong>(m_ep4Blocks));
    put("bandscopeTimeouts", QStringLiteral("Bandscope block timeouts"),
        static_cast<qulonglong>(m_ep4Timeouts));

    bool dspSectionOpen = false;
    for (const auto& ids : m_ids.all()) {
        const Receiver* r = rx(ids.ddcIndex);
        if (!dspSectionOpen) {
            section(QStringLiteral("dspBlocks%1").arg(ids.uiNumber).toUtf8().constData(),
                    QStringLiteral("Receive DSP"));
            dspSectionOpen = true;
        }
        const QString suffix = m_ids.size() > 1
                                   ? QStringLiteral(" (RX%1)").arg(ids.uiNumber + 1)
                                   : QString();
        const WdspProcessTally::Counts tally =
            r && r->dsp ? r->dsp->processTally() : WdspProcessTally::Counts{};
        const bool seen = tally.blocks() > 0;
        put(QStringLiteral("dspBlocks%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DSP blocks processed") + suffix,
            seen ? QVariant(static_cast<qulonglong>(tally.blocks())) : QVariant());
        put(QStringLiteral("dspUnderruns%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DSP pipeline underruns") + suffix,
            seen ? QVariant(static_cast<qulonglong>(tally.underrun)) : QVariant());
        put(QStringLiteral("dspHeldDrops%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DSP input blocks dropped (worker behind)") + suffix,
            seen ? QVariant(static_cast<qulonglong>(r->dsp->heldInputDrops()))
                 : QVariant());
        QString faults;
        if (tally.faults() == 0) {
            faults = QStringLiteral("none");
        } else {
            QStringList parts;
            if (tally.allocationViolation)
                parts << QStringLiteral("allocation on the real-time path %1")
                             .arg(tally.allocationViolation);
            if (tally.engineError)
                parts << QStringLiteral("WDSP engine error %1").arg(tally.engineError);
            if (tally.invalidBuffer)
                parts << QStringLiteral("invalid buffer geometry %1")
                             .arg(tally.invalidBuffer);
            if (tally.busy)
                parts << QStringLiteral("busy %1").arg(tally.busy);
            faults = QStringLiteral("%1 - %2")
                         .arg(tally.faults())
                         .arg(parts.join(QStringLiteral(", ")));
        }
        put(QStringLiteral("dspProcessFaults%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DSP processing faults") + suffix,
            seen ? QVariant(faults) : QVariant());
        put(QStringLiteral("dspFaultCount%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DSP processing faults (count)") + suffix,
            seen ? QVariant(static_cast<qulonglong>(tally.faults())) : QVariant());
    }

    section("adcPeakDbfs", QStringLiteral("Converter"));
    const std::int64_t blockAgeMs = bandscopeBlockAgeMs();
    const bool haveObservation = m_bandscopeBlock.samples > 0;
    const bool haveBlock =
        AetherSDR::hl2::bandscopeBlockIsCurrent(m_bandscopeBlock, blockAgeMs);
    const double peak = haveBlock ? m_bandscopeBlock.peakDbfs() : 0.0;
    const double rms  = haveBlock ? m_bandscopeBlock.rmsDbfs()  : 0.0;
    auto dbfs = [haveBlock](double v) {
        return haveBlock ? QVariant(QString::number(v, 'f', 2)) : QVariant();
    };
    put("adcPeakDbfs", QStringLiteral("ADC peak (uncalibrated pre-DDC dBFS)"),
        dbfs(peak));
    put("adcRmsDbfs", QStringLiteral("ADC RMS, AC (uncalibrated pre-DDC dBFS)"),
        dbfs(rms));
    put("adcDcDbfs", QStringLiteral("ADC DC level (uncalibrated pre-DDC dBFS)"),
        dbfs(haveBlock ? m_bandscopeBlock.dcDbfs() : 0.0));
    put("adcDcCodes", QStringLiteral("ADC DC level (signed codes)"),
        haveBlock ? QVariant(QString::number(m_bandscopeBlock.meanCodes(), 'f', 2))
                  : QVariant());
    const std::optional<double> crest =
        haveBlock ? m_bandscopeBlock.crestDb() : std::nullopt;
    put("adcCrestDb", QStringLiteral("ADC crest factor (dB)"),
        crest ? QVariant(QString::number(*crest, 'f', 2)) : QVariant());
    put("adcClippedPerBlock", QStringLiteral("ADC samples at the rail (per 2048)"),
        haveBlock ? QVariant(static_cast<qulonglong>(m_bandscopeBlock.clippedSamples))
                  : QVariant());
    put("adcObservedAgoMs", QStringLiteral("ADC level observed (ms ago)"),
        (haveObservation && m_bandscopeBlockClock.isValid())
            ? QVariant(static_cast<qulonglong>(blockAgeMs))
            : QVariant());
    return h;
}

void Hl2Backend::applyRestoredState(const RestoredRadioState& state)
{
    m_restoredState = RestoredRadioState{};
    m_haveRestoredState = false;
    const bool wasRf1 = m_txRoute == hl2::TxRoute::Rf1;
    m_txRoute = hl2::TxRoute::Ant;
    m_rf1DrivePercent = kRf1StartDrivePercent;
    m_lnaDbByBand.clear();
    m_driveByBand.clear();
    m_lnaGainDb = hl2::kLnaDefaultGainDb;
    m_lnaAutoOffsetDb = 0;
    m_autoRfGainEnabled = false;
    m_autoRfGainRefusal.clear();
    m_autoGainState = AetherSDR::hl2::AutoGainState{};
    installDefaultAutoGainLaw();
    m_autoGainLawChosen = false;
    m_autoGainFloorChosen = false;
    m_tuneByBand.clear();
    m_tuneDefaultPercent = -1;
    m_tunePowerPercent = -1;
    m_restoredReceivers.clear();
    m_replayUnreopened.clear();
    m_restoredTxReceiver = 0;
    m_restoredNotches.clear();
    m_autoGainReason = AetherSDR::hl2::AutoGainReason::Disarmed;
    m_autoGainBandKey.clear();
    m_autoGainBaselineDb = 0;
    m_autoGainSampleRateHz = 0;
    m_sinceUnkey.invalidate();
    m_adcWindowSamples = 0;
    m_adcOverloadWindowSamples = 0;
    m_adcWindowMs = 0;
    m_adcTotalSamples = 0;
    m_adcTotalOverloadSamples = 0;
    m_adcWindowClock.invalidate();
    m_fwdTotalResponses = 0;
    m_fwdTotalSkipped = 0;
    m_lnaSessionPin = false;
    m_driveDefaultPercent = -1;
    m_cwSidetoneOn = state.cwSidetone < 0 ? true : state.cwSidetone != 0;
    m_cwMonitorGainPct = state.monGainCw >= 0 && state.monGainCw <= 100 ? state.monGainCw : 50;
    m_cwBreakInDelayMs = state.cwDelay >= 0 && state.cwDelay <= 2000 ? state.cwDelay : 500;
    pushGatewareSidetone();
    m_cwKeyer = hl2::CwKeyerSettings{};
    if (state.cwSpeed >= 5 && state.cwSpeed <= 100) {
        m_cwKeyer.speedWpm = state.cwSpeed;
    }
    if (state.cwIambic == 0 || state.cwIambic == 1) {
        m_cwKeyer.iambic = state.cwIambic != 0;
    }
    if (state.cwIambicMode == 0 || state.cwIambicMode == 1) {
        m_cwKeyer.iambicMode = state.cwIambicMode;
    }
    if (state.cwSwapPaddles == 0 || state.cwSwapPaddles == 1) {
        m_cwKeyer.swapPaddles = state.cwSwapPaddles != 0;
    }
    pushGatewareKeyer();
    m_rfPowerPercent = 100;
    m_sampleRateHz = 48000;
    m_currentBandKey.clear();
    m_txFilterFromOperator = false;
    m_txFilterLowHz = 300;
    m_txFilterHighHz = 2700;
    m_alcGainDb = std::numeric_limits<double>::quiet_NaN();
    m_alcPeakDbfs = std::numeric_limits<double>::quiet_NaN();
    m_fwdPeakWatts = 0.0;
    m_txMicPeakMaxDbfs = -140.0f;
    m_restoredMicLevel = -1;

    RestoredRadioState valid;
    if (restorableRfHz(state.rfFrequencyHz))
        valid.rfFrequencyHz = state.rfFrequencyHz;
    if (isKnownModeString(state.mode))
        valid.mode = canonicalOfferedMode(state.mode);
    if (restorablePassband(state.filterLowHz, state.filterHighHz, false))
    {
        valid.filterLowHz = state.filterLowHz;
        valid.filterHighHz = state.filterHighHz;
    }
    if (passbandSpansDial(valid.mode, m_cwPitchHz)
        && !(valid.filterLowHz < 0.0 && valid.filterHighHz > 0.0))
    {
        const auto [lo, hi] = defaultPassbandForMode(valid.mode);
        qCInfo(lcHl2) << "HL2: dropping a passband that misses the marker"
                      << valid.filterLowHz << ".." << valid.filterHighHz
                      << "for" << valid.mode << "-> mode default" << lo << ".." << hi;
        valid.filterLowHz  = static_cast<double>(lo);
        valid.filterHighHz = static_cast<double>(hi);
    }
    if (state.sampleRateHz > 0)
        valid.sampleRateHz = nearestIqSampleRateHz(state.sampleRateHz);
    if (isKnownAgcModeString(state.agcMode))
        valid.agcMode = state.agcMode.trimmed().toLower();
    if (state.agcThreshold >= 0 && state.agcThreshold <= 100)
        valid.agcThreshold = state.agcThreshold;
    for (qsizetype i = 0; i < state.agcOffLevels.size() && i < kMaxReceivers; ++i) {
        const int level = state.agcOffLevels.at(i);
        valid.agcOffLevels.append(level >= 0 && level <= 100 ? level : -1);
    }

    const QJsonObject rfGain =
        state.extension.value(QStringLiteral("rfGain")).toObject();
    if (rfGain.contains(QStringLiteral("defaultDb"))) {
        qCInfo(lcHl2) << "HL2: ignoring stale restored LNA default (#5829)"
                      << rfGain.value(QStringLiteral("defaultDb")).toVariant()
                      << "— unvisited bands come up on"
                      << hl2::kLnaDefaultGainDb << "dB";
    }

    m_autoRfGainWanted = rfGain.value(QStringLiteral("autoEnabled"))
                             .toBool(kAutoRfGainArmedByDefault);
    const QJsonObject lnaByBand =
        rfGain.value(QStringLiteral("lnaDbByBand")).toObject();
    for (auto it = lnaByBand.constBegin(); it != lnaByBand.constEnd(); ++it)
        m_lnaDbByBand.insert(it.key(),
                             qBound(kLnaGainMinDb, it.value().toInt(),
                                    kLnaGainMaxDb));
    if (const QString law = rfGain.value(QStringLiteral("autoLaw")).toString();
        !law.isEmpty()) {
        if (!setAutoRfGainMode(law)) {
            qCInfo(lcHl2) << "HL2 restore: dropping unknown auto RF gain law" << law;
        }
    }
    if (const QJsonValue floor = rfGain.value(QStringLiteral("autoFloorDb"));
        floor.isDouble()) {
        const int floorDb = floor.toInt(-1);
        if (floorDb >= 0 && floorDb <= kAutoRfGainFloorMaxDb) {
            m_autoGainConfig.maxOffsetDb = floorDb;
            m_autoGainFloorChosen = true;
        } else {
            qCInfo(lcHl2) << "HL2 restore: dropping out-of-range auto RF gain floor"
                          << floor.toVariant();
        }
    }

    const QJsonObject txSetpoints =
        state.extension.value(QStringLiteral("txSetpoints")).toObject();
    if (txSetpoints.contains(QStringLiteral("defaultPercent")))
        m_driveDefaultPercent = qBound(
            0, txSetpoints.value(QStringLiteral("defaultPercent")).toInt(), 100);
    const QJsonObject driveByBand =
        txSetpoints.value(QStringLiteral("driveByBand")).toObject();
    for (auto it = driveByBand.constBegin(); it != driveByBand.constEnd(); ++it)
        m_driveByBand.insert(it.key(), qBound(0, it.value().toInt(), 100));
    if (txSetpoints.contains(QStringLiteral("tuneDefaultPercent")))
        m_tuneDefaultPercent = qBound(
            0, txSetpoints.value(QStringLiteral("tuneDefaultPercent")).toInt(), 100);
    const QJsonObject tuneByBand =
        txSetpoints.value(QStringLiteral("tuneByBand")).toObject();
    for (auto it = tuneByBand.constBegin(); it != tuneByBand.constEnd(); ++it)
        m_tuneByBand.insert(it.key(), qBound(0, it.value().toInt(), 100));

    if (txSetpoints.contains(QStringLiteral("txRoute"))) {
        const QString route = txSetpoints.value(QStringLiteral("txRoute")).toString();
        if (route == txRouteRf1Token()) {
            m_txRoute = hl2::TxRoute::Rf1;
        } else if (route != txRouteAntToken()) {
            qCInfo(lcHl2) << "HL2 restore: dropping unknown TX route"
                          << txSetpoints.value(QStringLiteral("txRoute")).toVariant()
                          << "- ANT";
        }
    }
    if (wasRf1 && m_txRoute == hl2::TxRoute::Ant) {
        TransmitDelta delta;
        delta.rfPower = m_rfPowerPercent;
        emit transmitChanged(delta);
    }

    const bool hasPercent = txSetpoints.contains(QStringLiteral("micPercent"));
    const QString micKey = hasPercent ? QStringLiteral("micPercent")
                                      : QStringLiteral("micLevel");
    if (!txSetpoints.contains(micKey)) {
        m_restoredMicLevel = kMicLevelDefaultPercent;
    } else {
        const QJsonValue raw = txSetpoints.value(micKey);
        const int level = raw.toInt(-1);
        if (raw.isDouble() && level >= 0 && level <= 100) {
            m_restoredMicLevel = hasPercent
                ? level
                : migrateRestoredMicLevel(level, txSetpoints);
        } else {
            qCInfo(lcHl2) << "HL2: dropping invalid restored" << micKey
                          << raw.toVariant();
        }
    }

    if (txSetpoints.contains(QStringLiteral("filterLowHz"))
        && txSetpoints.contains(QStringLiteral("filterHighHz")))
    {
        const int lowHz = txSetpoints.value(QStringLiteral("filterLowHz")).toInt();
        const int highHz = txSetpoints.value(QStringLiteral("filterHighHz")).toInt();
        if (lowHz >= 0 && highHz <= kTxAudioMaxHz && lowHz + 50 <= highHz) {
            m_txFilterLowHz = lowHz;
            m_txFilterHighHz = highHz;
            m_txFilterFromOperator = true;
        } else {
            qCWarning(lcHl2) << "HL2 restore: dropping out-of-range TX passband"
                             << lowHz << ".." << highHz;
        }
    }

    const QJsonArray receivers =
        state.extension.value(QStringLiteral("receivers")).toArray();
    for (qsizetype i = 0; i < receivers.size() && i < kMaxReceivers; ++i) {
        const std::optional<Receiver> r = receiverFromMemory(receivers.at(i).toObject());
        if (!r) {
            qCInfo(lcHl2) << "HL2 restore: dropping remembered receiver" << i
                          << "and the ones after it";
            break;
        }
        m_restoredReceivers.push_back(*r);
        if (receivers.at(i).toObject().value(QStringLiteral("transmit")).toBool(false))
            m_restoredTxReceiver = static_cast<int>(i);
    }
    if (!m_restoredReceivers.empty()) {
        const Receiver& first = m_restoredReceivers.front();
        valid.rfFrequencyHz = first.sliceFreqHz;
        valid.mode = first.mode;
        valid.filterLowHz = first.filterLowHz;
        valid.filterHighHz = first.filterHighHz;
    }
    const QJsonArray notches =
        state.extension.value(QStringLiteral("notches")).toArray();
    const int maxNotches = capabilities().maxNotchFilters;
    for (const QJsonValue& value : notches) {
        const QJsonObject o = value.toObject();
        NotchRecord notch;
        notch.centerHz = o.value(QStringLiteral("centerHz")).toDouble();
        notch.widthHz = o.value(QStringLiteral("widthHz")).toDouble();
        notch.active = o.value(QStringLiteral("active")).toBool(true);
        if (!restorableRfHz(notch.centerHz)
            || !(notch.widthHz > 0.0 && notch.widthHz <= 12'000.0)) {
            qCInfo(lcHl2) << "HL2 restore: dropping invalid notch" << o;
            continue;
        }
        if (static_cast<int>(m_restoredNotches.size()) >= maxNotches) {
            break;
        }
        m_restoredNotches.push_back(notch);
    }

    m_restoredState = valid;
    m_haveRestoredState = true;
    const Receiver defaults;
    m_agcMode = m_restoredState.agcMode.isEmpty() ? defaults.agcMode
                                                  : m_restoredState.agcMode;
    m_agcThresholdDb = m_restoredState.agcThreshold >= 0
                           ? m_restoredState.agcThreshold
                           : defaults.agcThresholdDb;
    m_agcOffLevels = m_restoredState.agcOffLevels;
    m_agcOffLevelsLive = false;
    qCInfo(lcHl2) << "HL2 restore: freq" << valid.rfFrequencyHz << "mode"
                  << valid.mode << "filter" << valid.filterLowHz << ".."
                  << valid.filterHighHz << "rate" << valid.sampleRateHz
                  << "agc" << valid.agcMode << valid.agcThreshold
                  << "lna bands" << m_lnaDbByBand.size() << "drive bands"
                  << m_driveByBand.size() << "tune bands" << m_tuneByBand.size()
                  << "receivers" << m_restoredReceivers.size()
                  << "notches" << m_restoredNotches.size();
}

void Hl2Backend::seedReceiverAgc()
{
    const Receiver defaults;
    const bool haveMode =
        m_haveRestoredState && !m_restoredState.agcMode.isEmpty();
    const bool haveThreshold =
        m_haveRestoredState && m_restoredState.agcThreshold >= 0;
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        Receiver& r = m_rx[i];
        const int offLevel = rememberedAgcOffLevel(static_cast<int>(i));
        r.agcOffLevel = offLevel >= 0 ? offLevel : defaults.agcOffLevel;
        r.agcMode = haveMode ? m_restoredState.agcMode : defaults.agcMode;
        r.agcThresholdDb = haveThreshold ? m_restoredState.agcThreshold
                                         : defaults.agcThresholdDb;
        r.agcModeBeforeDigital.clear();
        followModeAgc(r, QString());
    }
    if (!m_rx.empty()) {
        const Receiver& first = m_rx.front();
        m_agcMode = first.agcModeBeforeDigital.isEmpty()
                        ? first.agcMode : first.agcModeBeforeDigital;
        m_agcThresholdDb = first.agcThresholdDb;
    }
    m_agcOffLevelsLive = true;
}

QJsonObject Hl2Backend::receiverMemoryJson(const Receiver& r)
{
    return QJsonObject{
        {QStringLiteral("freqHz"), r.sliceFreqHz},
        {QStringLiteral("ncoHz"), r.ncoHz},
        {QStringLiteral("mode"), r.mode},
        {QStringLiteral("filterLowHz"), r.filterLowHz},
        {QStringLiteral("filterHighHz"), r.filterHighHz},
        {QStringLiteral("nbKind"), static_cast<int>(r.nbKind)},
        {QStringLiteral("nbLevel"), r.nbLevel},
        {QStringLiteral("nbFill"), static_cast<int>(r.nbFill)},
        {QStringLiteral("apfOn"), r.apfOn},
        {QStringLiteral("apfLevel"), r.apfLevel},
        {QStringLiteral("nrOn"), r.nrOn},
        {QStringLiteral("nrLevel"), r.nrLevel},
        {QStringLiteral("anfOn"), r.anfOn},
        {QStringLiteral("anfLevel"), r.anfLevel},
        {QStringLiteral("squelchOn"), r.squelchOn},
        {QStringLiteral("squelchLevel"), r.squelchLevel},
        {QStringLiteral("ritOn"), r.ritOn},
        {QStringLiteral("ritHz"), r.ritHz},
        {QStringLiteral("xitOn"), r.xitOn},
        {QStringLiteral("xitHz"), r.xitHz},
        {QStringLiteral("audioGain"), qRound(r.audioGain * 100.0f)},
        {QStringLiteral("audioPan"), r.audioPanPercent},
        {QStringLiteral("rttyMarkHz"), r.rttyMarkHz},
        {QStringLiteral("rttyShiftHz"), r.rttyShiftHz},
    };
}

std::optional<Hl2Backend::Receiver> Hl2Backend::receiverFromMemory(const QJsonObject& o) const
{
    const double freqHz = o.value(QStringLiteral("freqHz")).toDouble();
    const QString mode = o.value(QStringLiteral("mode")).toString();
    if (!restorableRfHz(freqHz) || !isKnownModeString(mode)) {
        return std::nullopt;
    }
    Receiver r;
    r.sliceFreqHz = freqHz;
    r.ncoHz = freqHz;
    r.mode = canonicalOfferedMode(mode);
    const auto [defaultLo, defaultHi] = defaultPassbandForMode(r.mode);
    r.filterLowHz = defaultLo;
    r.filterHighHz = defaultHi;
    const int lo = o.value(QStringLiteral("filterLowHz")).toInt(defaultLo);
    const int hi = o.value(QStringLiteral("filterHighHz")).toInt(defaultHi);
    if (restorablePassband(lo, hi, passbandSpansDial(r.mode, m_cwPitchHz))) {
        r.filterLowHz = lo;
        r.filterHighHz = hi;
    }
    const double ncoHz = o.value(QStringLiteral("ncoHz")).toDouble();
    if (restorableRfHz(ncoHz)) {
        r.ncoHz = ncoHz;
    }
    auto percent = [&o](const char* key, int fallback) {
        const int v = o.value(QLatin1String(key)).toInt(-1);
        return (v >= 0 && v <= 100) ? v : fallback;
    };
    auto flag = [&o](const char* key, bool fallback) {
        const QJsonValue v = o.value(QLatin1String(key));
        return v.isBool() ? v.toBool() : fallback;
    };
    auto offset = [&o](const char* key) {
        const int v = o.value(QLatin1String(key)).toInt(0);
        return std::abs(v) <= kRitXitMaxHz ? v : 0;
    };
    if (const int kind = o.value(QStringLiteral("nbKind")).toInt(-1);
        isValidNoiseBlankerKind(kind)) {
        r.nbKind = static_cast<NoiseBlankerKind>(kind);
    }
    if (const int fill = o.value(QStringLiteral("nbFill")).toInt(-1);
        isValidNoiseBlankerFill(fill)) {
        r.nbFill = static_cast<NoiseBlankerFill>(fill);
    }
    r.nbLevel = percent("nbLevel", r.nbLevel);
    r.apfOn = flag("apfOn", r.apfOn);
    r.apfLevel = percent("apfLevel", r.apfLevel);
    r.nrOn = flag("nrOn", r.nrOn);
    r.nrLevel = percent("nrLevel", r.nrLevel);
    r.anfOn = flag("anfOn", r.anfOn);
    r.anfLevel = percent("anfLevel", r.anfLevel);
    r.squelchOn = flag("squelchOn", r.squelchOn);
    r.squelchLevel = percent("squelchLevel", r.squelchLevel);
    r.ritOn = flag("ritOn", false);
    r.ritHz = offset("ritHz");
    r.xitOn = flag("xitOn", false);
    r.xitHz = offset("xitHz");
    r.audioGain = static_cast<float>(percent("audioGain", 100)) / 100.0f;
    r.audioPanPercent = percent("audioPan", r.audioPanPercent);
    const auto bounded = [&o](const char* key, int lo, int hi, int fallback) {
        const int v = o.value(QLatin1String(key)).toInt(-1);
        return (v >= lo && v <= hi) ? v : fallback;
    };
    r.rttyMarkHz = bounded("rttyMarkHz", MemoryFields::kRttyMarkMinHz,
                           MemoryFields::kRttyMarkMaxHz, r.rttyMarkHz);
    r.rttyShiftHz = bounded("rttyShiftHz", MemoryFields::kRttyShiftMinHz,
                            MemoryFields::kRttyShiftMaxHz, r.rttyShiftHz);
    r.nbEchoPending = true;
    r.dspEchoPending = true;
    return r;
}

void Hl2Backend::seedOpenReceiversFromMemory()
{
    const std::size_t count = std::min(m_rx.size(), m_restoredReceivers.size());
    for (std::size_t i = 0; i < count; ++i) {
        Receiver& r = m_rx[i];
        const Receiver& memory = m_restoredReceivers[i];
        if (i > 0) {
            const QString previousMode = r.mode;
            r.sliceFreqHz = memory.sliceFreqHz;
            r.mode = memory.mode;
            r.filterLowHz = memory.filterLowHz;
            r.filterHighHz = memory.filterHighHz;
            followModeAgc(r, previousMode);
        }
        seedReceiverExtras(r, memory);
    }
}

void Hl2Backend::seedReceiverExtras(Receiver& r, const Receiver& memory) const
{
    r.nbKind = memory.nbKind;
    r.nbLevel = memory.nbLevel;
    r.nbFill = memory.nbFill;
    r.apfOn = memory.apfOn;
    r.apfLevel = memory.apfLevel;
    r.nrOn = memory.nrOn;
    r.nrLevel = memory.nrLevel;
    r.anfOn = memory.anfOn;
    r.anfLevel = memory.anfLevel;
    r.squelchOn = memory.squelchOn;
    r.squelchLevel = memory.squelchLevel;
    r.ritOn = memory.ritOn;
    r.ritHz = memory.ritHz;
    r.xitOn = memory.xitOn;
    r.xitHz = memory.xitHz;
    r.audioGain = memory.audioGain;
    r.audioPanPercent = memory.audioPanPercent;
    r.rttyMarkHz = memory.rttyMarkHz;
    r.rttyShiftHz = memory.rttyShiftHz;
    r.nbEchoPending = true;
    r.dspEchoPending = true;
    r.ncoHz = panCentreKeptOrRecentred(r, memory.ncoHz);
}

double Hl2Backend::panCentreKeptOrRecentred(const Receiver& r, double ncoHz) const
{
    const double usableHz = m_sampleRateHz / 2.0 * kUsablePassbandFraction;
    const double tunedHz = rxTunedHz(r);
    return std::abs(tunedHz - ncoHz) <= usableHz ? ncoHz : tunedHz;
}

void Hl2Backend::replayRestoredSession()
{
    if (!m_sessionReplayPending) {
        return;
    }
    m_sessionReplayPending = false;
    for (const NotchRecord& notch : m_restoredNotches) {
        const int before = m_nextNotchId;
        createNotch(notch.centerHz, notch.widthHz);
        if (!notch.active && m_nextNotchId != before) {
            AetherSDR::NotchDelta delta;
            delta.active = false;
            setNotch(before, delta);
        }
    }
    const double usableHz = m_sampleRateHz / 2.0 * kUsablePassbandFraction;
    m_replayUnreopened.clear();
    for (std::size_t i = m_rx.size(); i < m_restoredReceivers.size(); ++i) {
        Receiver seed = m_restoredReceivers[i];
        if (std::abs(rxTunedHz(seed) - seed.ncoHz) > usableHz) {
            seed.ncoHz = rxTunedHz(seed);
        }
        if (!addReceiver(seed)) {
            m_replayUnreopened.assign(m_restoredReceivers.begin()
                                          + static_cast<std::ptrdiff_t>(i),
                                      m_restoredReceivers.end());
            qCInfo(lcHl2) << "HL2 restore:" << m_replayUnreopened.size()
                          << "remembered receiver(s) not reopened; kept for the next connect";
            break;
        }
    }
    if (m_restoredTxReceiver > 0) {
        if (const auto* ids = m_ids.byDdc(m_restoredTxReceiver))
            setTxSlice(ids->uiNumber);
    }
}

RestoredRadioState Hl2Backend::currentOperatingState() const
{
    RestoredRadioState state;
    if (const Receiver* txRx = rx(m_txDdc)) {
        state.rfFrequencyHz = txRx->sliceFreqHz;
        state.mode = txRx->mode;
        state.filterLowHz = txRx->filterLowHz;
        state.filterHighHz = txRx->filterHighHz;
    }
    if (!m_agcMode.isEmpty()) {
        state.agcMode = m_agcMode;
        state.agcThreshold = m_agcThresholdDb;
    } else if (const Receiver* txRx = rx(m_txDdc)) {
        state.agcMode = txRx->agcModeBeforeDigital.isEmpty()
                            ? txRx->agcMode : txRx->agcModeBeforeDigital;
        state.agcThreshold = txRx->agcThresholdDb;
    }
    state.agcOffLevels = m_agcOffLevels;
    if (m_agcOffLevelsLive) {
        for (std::size_t i = 0; i < m_rx.size(); ++i) {
            while (state.agcOffLevels.size() <= static_cast<qsizetype>(i))
                state.agcOffLevels.append(-1);
            state.agcOffLevels[static_cast<qsizetype>(i)] = m_rx[i].agcOffLevel;
        }
    }
    state.sampleRateHz = m_sampleRateHz;

    QJsonObject lnaByBand;
    for (auto it = m_lnaDbByBand.constBegin(); it != m_lnaDbByBand.constEnd(); ++it)
        lnaByBand.insert(it.key(), it.value());
    QJsonObject driveByBand;
    for (auto it = m_driveByBand.constBegin(); it != m_driveByBand.constEnd(); ++it)
        driveByBand.insert(it.key(), it.value());
    if (!m_currentBandKey.isEmpty()) {
        lnaByBand.insert(
            m_currentBandKey,
            AetherSDR::hl2::bandMemoryWriteback(
                m_lnaGainDb, m_lnaSessionPin,
                m_lnaDbByBand.contains(m_currentBandKey),
                m_lnaDbByBand.value(m_currentBandKey)));
        driveByBand.insert(m_currentBandKey, m_rfPowerPercent);
    }

    QJsonObject rfGain{{QStringLiteral("lnaDbByBand"), lnaByBand},
                       {QStringLiteral("autoEnabled"), m_autoRfGainWanted}};
    if (m_autoGainLawChosen) {
        rfGain.insert(QStringLiteral("autoLaw"), m_autoGainMode);
    }
    if (m_autoGainFloorChosen) {
        rfGain.insert(QStringLiteral("autoFloorDb"), m_autoGainConfig.maxOffsetDb);
    }
    QJsonObject txSetpoints{{QStringLiteral("driveByBand"), driveByBand}};
    if (m_driveDefaultPercent >= 0)
        txSetpoints.insert(QStringLiteral("defaultPercent"), m_driveDefaultPercent);
    QJsonObject tuneByBand;
    for (auto it = m_tuneByBand.constBegin(); it != m_tuneByBand.constEnd(); ++it)
        tuneByBand.insert(it.key(), it.value());
    if (!tuneByBand.isEmpty())
        txSetpoints.insert(QStringLiteral("tuneByBand"), tuneByBand);
    if (m_tuneDefaultPercent >= 0)
        txSetpoints.insert(QStringLiteral("tuneDefaultPercent"), m_tuneDefaultPercent);
    txSetpoints.insert(QStringLiteral("txRoute"), txRouteToken(m_txRoute));

    if (m_txFilterFromOperator) {
        txSetpoints.insert(QStringLiteral("filterLowHz"), m_txFilterLowHz);
        txSetpoints.insert(QStringLiteral("filterHighHz"), m_txFilterHighHz);
    }

    txSetpoints.insert(QStringLiteral("micPercent"), m_micLevel);
    QJsonArray receivers;
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        QJsonObject entry = receiverMemoryJson(m_rx[i]);
        if (static_cast<int>(i) == m_txDdc)
            entry.insert(QStringLiteral("transmit"), true);
        receivers.append(entry);
    }
    for (const Receiver& r : m_replayUnreopened)
        receivers.append(receiverMemoryJson(r));
    QJsonArray notches;
    for (const NotchRecord& notch : m_sessionReplayPending ? m_restoredNotches : m_notches) {
        notches.append(QJsonObject{{QStringLiteral("centerHz"), notch.centerHz},
                                   {QStringLiteral("widthHz"), notch.widthHz},
                                   {QStringLiteral("active"), notch.active}});
    }
    if (m_rx.empty() || m_sessionReplayPending) {
        receivers = QJsonArray{};
        for (std::size_t i = 0; i < m_restoredReceivers.size(); ++i) {
            QJsonObject entry = receiverMemoryJson(m_restoredReceivers[i]);
            if (static_cast<int>(i) == m_restoredTxReceiver)
                entry.insert(QStringLiteral("transmit"), true);
            receivers.append(entry);
        }
    }
    state.extension = QJsonObject{{QStringLiteral("rfGain"), rfGain},
                                  {QStringLiteral("txSetpoints"), txSetpoints},
                                  {QStringLiteral("receivers"), receivers},
                                  {QStringLiteral("notches"), notches}};
    state.extensionSchemaVersion = 1;
    return state;
}

void Hl2Backend::applyLnaGainDb(int gainDb)
{
    m_lnaGainDb = gainDb;
    pushEffectiveLnaGain();
}

double Hl2Backend::displayOffsetDb() const noexcept
{
    const bool transmitting = m_keyed || m_radioPtt;
    const int shortfall = transmitting
        ? hl2::rxGainDuringTxShortfallDb(lnaEffectiveDb(), m_psEnabled) : 0;
    return m_dbRef.offsetDb() + static_cast<double>(shortfall);
}

int Hl2Backend::lnaEffectiveDb() const noexcept
{
    return AetherSDR::hl2::effectiveLnaGain(m_lnaGainDb, m_lnaAutoOffsetDb,
                                            kLnaGainMinDb, kLnaGainMaxDb)
        .effectiveDb;
}

void Hl2Backend::setLnaAutoOffsetDb(int offsetDb)
{
    const int requested = offsetDb < 0 ? 0 : offsetDb;
    if (requested == m_lnaAutoOffsetDb)
        return;
    m_lnaAutoOffsetDb = requested;
    pushEffectiveLnaGain();
}

void Hl2Backend::setAutoRfGain(bool on)
{
    if (on == m_autoRfGainEnabled && on == m_autoRfGainWanted) {
        return;
    }
    if (on) {
        if (m_lnaGainDb > kAutoRfGainMaxBaselineDb) {
            m_autoRfGainWanted = true;
            m_autoRfGainRefusal = tr(
                       "Auto RF gain declined — the RF Gain baseline is "
                       "%1 dB, above this radio's %2 dB maximum. Lower RF "
                       "Gain to %2 dB or below and try again. "
                       "Your setting has not been changed.")
                       .arg(m_lnaGainDb)
                       .arg(kAutoRfGainMaxBaselineDb);
            qWarning().noquote()
                << QStringLiteral("Hl2Backend: ") + m_autoRfGainRefusal;
            emit autoRfGainArmSettled(false);
            notifyOperatingStateChanged();
            return;
        }
        m_autoRfGainRefusal.clear();
        m_autoGainState = AetherSDR::hl2::AutoGainState{};
        m_autoGainBandKey = m_currentBandKey;
        m_autoGainBaselineDb = m_lnaGainDb;
        m_autoGainSampleRateHz = m_sampleRateHz;
        m_autoGainReason = AetherSDR::hl2::AutoGainReason::Warmup;
        m_sinceUnkey.invalidate();
        m_autoRfGainEnabled = true;
        m_autoRfGainWanted = true;
        applyBandscopeForAutoGain();
        qCInfo(lcHl2) << "HL2 auto RF gain: ARMED at baseline" << m_lnaGainDb
                      << "dB, floor" << m_autoGainConfig.maxOffsetDb << "dB below";
        emit autoRfGainArmSettled(true);
    } else {
        const bool wasRunning = m_autoRfGainEnabled;
        m_autoRfGainEnabled = false;
        m_autoRfGainWanted = false;
        m_autoRfGainRefusal.clear();
        applyBandscopeForAutoGain();
        m_autoGainReason = AetherSDR::hl2::AutoGainReason::Disarmed;
        m_autoGainState = AetherSDR::hl2::AutoGainState{};
        setLnaAutoOffsetDb(0);
        if (wasRunning) {
            qCInfo(lcHl2) << "HL2 auto RF gain: disarmed, baseline" << m_lnaGainDb
                          << "dB restored";
        } else {
            qCInfo(lcHl2) << "HL2 auto RF gain: request withdrawn; the loop was "
                             "not running, so there is no baseline to restore";
        }
        emit autoRfGainArmSettled(false);
    }
    notifyOperatingStateChanged();
}

void Hl2Backend::setAutoRfGainFloorDb(int floorDb)
{
    const int clamped = floorDb < 0 ? 0
                      : (floorDb > kAutoRfGainFloorMaxDb ? kAutoRfGainFloorMaxDb
                                                         : floorDb);
    if (clamped == m_autoGainConfig.maxOffsetDb) {
        return;
    }
    m_autoGainConfig.maxOffsetDb = clamped;
    m_autoGainFloorChosen = true;
    qCInfo(lcHl2) << "HL2 auto RF gain: floor set to" << clamped
                  << "dB below the operator's baseline";
    notifyOperatingStateChanged();
}

Hl2Backend::AutoGainLaw Hl2Backend::defaultAutoGainLaw()
{
    using namespace AetherSDR::hl2;
    return {QStringLiteral("bandscope"),
            bandscopeReleaseConfig(
                gatedPeakBiasDbForPeriod(MetisClient::bandscopeSamplePeriodMs()))};
}

void Hl2Backend::installDefaultAutoGainLaw()
{
    const AutoGainLaw law = defaultAutoGainLaw();
    m_autoGainConfig = law.config;
    m_autoGainMode = law.name;
}

bool Hl2Backend::setAutoRfGainMode(const QString& mode)
{
    using namespace AetherSDR::hl2;
    const QString m = mode.trimmed().toLower();
    AutoGainLaw law;
    if (m == QLatin1String("bandscope") || m == QLatin1String("default")) {
        law = defaultAutoGainLaw();
    } else if (m == QLatin1String("ramp")) {
        law = {QStringLiteral("ramp"), AutoGainConfig{}};
    } else if (m == QLatin1String("probe") || m == QLatin1String("probing")) {
        law = {QStringLiteral("probe"), probingReleaseConfig()};
    } else if (m == QLatin1String("binary")) {
        law = {QStringLiteral("binary"), binaryHighLowConfig()};
    } else {
        qWarning().noquote()
            << QStringLiteral("Hl2Backend: auto RF gain mode \"%1\" is not one of "
                              "bandscope|ramp|probe|binary. The law has not been "
                              "changed.")
                   .arg(mode);
        return false;
    }
    m_autoGainConfig = law.config;
    m_autoGainMode = law.name;
    m_autoGainLawChosen = (m != QLatin1String("default"));
    m_autoGainFloorChosen = false;
    notifyOperatingStateChanged();
    applyBandscopeForAutoGain();
    qCInfo(lcHl2) << "HL2 auto RF gain: law set to" << m_autoGainMode
                  << "- step" << m_autoGainConfig.attackStepDb
                  << "dB, floor" << m_autoGainConfig.maxOffsetDb
                  << "dB, probe confirm" << m_autoGainConfig.probeConfirmMs << "ms"
                  << ", headroom required" << m_autoGainConfig.requireHeadroomToRelease;
    return true;
}

void Hl2Backend::applyBandscopeForAutoGain()
{
    const bool wanted = m_connected && m_autoRfGainEnabled
                     && m_autoGainConfig.requireHeadroomToRelease;
    if (wanted) {
        if (m_bandscopeEnabled) {
            return;
        }
        m_bandscopeOwnedByAutoGain = true;
    } else {
        if (!m_bandscopeOwnedByAutoGain) {
            return;
        }
        m_bandscopeOwnedByAutoGain = false;
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setBandscopeEnabled",
                                  Qt::QueuedConnection,
                                  Q_ARG(bool, wanted));
    }
    qCInfo(lcHl2) << "HL2 auto RF gain: wideband bandscope"
                  << (wanted ? "enabled" : "released")
                  << "for the measured release";
}

void Hl2Backend::stepAutoGain(const Hl2Telemetry& t)
{
    using namespace AetherSDR::hl2;
    if (!m_autoRfGainEnabled) {
        return;
    }
    AutoGainObservation obs;
    obs.samples = t.adcSamples;
    obs.overloadSamples = t.adcOverloadSamples;
    obs.elapsedMs = t.adcWindowMs > 0 ? t.adcWindowMs : 0;
    obs.keyed = m_keyed || t.ptt;
    obs.msSinceUnkey = m_sinceUnkey.isValid() ? m_sinceUnkey.elapsed() : -1;
    obs.availableOffsetDb = m_lnaGainDb - kLnaGainMinDb;
    obs.bandChanged = (m_currentBandKey != m_autoGainBandKey);
    obs.baselineMoved = (m_lnaGainDb != m_autoGainBaselineDb);
    obs.resetWarmup = obs.bandChanged || obs.baselineMoved
                   || (m_sampleRateHz != m_autoGainSampleRateHz);
    m_autoGainBandKey = m_currentBandKey;
    m_autoGainBaselineDb = m_lnaGainDb;
    m_autoGainSampleRateHz = m_sampleRateHz;

    obs.headroom = bandscopeHeadroom(m_bandscopeBlock, bandscopeBlockAgeMs());

    const AutoGainAction a = autoGainStep(m_autoGainState, obs, m_autoGainConfig);
    m_autoGainState = a.next;
    m_autoGainReason = a.reason;
    publishFrontEndOverload();
    if (a.warnFloorOnce) {
        qWarning().noquote()
            << QStringLiteral(
                   "Hl2Backend: auto RF gain is at its floor (%1 dB below your "
                   "setting) and the converter is STILL clipping. No amount of LNA "
                   "will fix this — the front end needs attenuation ahead of the "
                   "radio, or a band-pass filter for whatever is outside the "
                   "passband.")
                   .arg(m_autoGainState.offsetDb);
    }
    if (a.deltaDb != 0) {
        setLnaAutoOffsetDb(m_autoGainState.offsetDb);
        qCDebug(lcHl2) << "HL2 auto RF gain:" << (a.deltaDb > 0 ? "attack" : "release")
                       << a.deltaDb << "dB -> offset" << m_autoGainState.offsetDb
                       << "dB, window" << obs.overloadSamples << "/" << obs.samples
                       << ", headroom"
                       << (obs.headroom.isMeasurement()
                               ? QString::number(obs.headroom.headroomDb, 'f', 1)
                               : QStringLiteral("absent"));
    }
}

void Hl2Backend::pushEffectiveLnaGain()
{
    const int effective = lnaEffectiveDb();
    m_dbRef.setLnaGainDb(effective);
    if (m_metis)
        QMetaObject::invokeMethod(m_metis, "setLnaGainDb", Qt::QueuedConnection,
            Q_ARG(int, effective));
    for (const auto& r : m_rx) {
        if (!r.dsp)
            continue;
        QMetaObject::invokeMethod(r.dsp, "setAgc", Qt::QueuedConnection,
            Q_ARG(int, wdspAgcMode(r.agcMode)),
            Q_ARG(double, m_dbRef.agcCeilingDb(r.agcThresholdDb)));
        pushSquelch(r);
    }
    requestDspChainsPublish();
    for (const auto& ids : m_ids.all())
        emit panRfGainChanged(ids.panId, effective);
}

void Hl2Backend::rememberCurrentBandState()
{
    if (m_currentBandKey.isEmpty())
        return;
    m_lnaDbByBand.insert(
        m_currentBandKey,
        AetherSDR::hl2::bandMemoryWriteback(
            m_lnaGainDb, m_lnaSessionPin,
            m_lnaDbByBand.contains(m_currentBandKey),
            m_lnaDbByBand.value(m_currentBandKey)));
    m_driveByBand.insert(m_currentBandKey, m_rfPowerPercent);
}

void Hl2Backend::applyPerBandStateFor(double freqHz, const char* reason)
{
    const QString newBand = hl2::bandKeyForHz(freqHz);
    if (newBand == m_currentBandKey) {
        return;
    }
    rememberCurrentBandState();
    m_lnaSessionPin = false;
    const QString oldBand = m_currentBandKey;
    m_currentBandKey = newBand;

    const int lna = qBound(kLnaGainMinDb,
                           m_lnaDbByBand.value(newBand, hl2::kLnaDefaultGainDb),
                           kLnaGainMaxDb);
    if (lna != m_lnaGainDb)
        applyLnaGainDb(lna);

    int drive = m_driveByBand.value(newBand, m_driveDefaultPercent);
    if (drive < 0) {
        drive = 0;
        qCInfo(lcHl2) << "HL2 band memory: first visit to" << newBand
                      << "with no drive baseline — drive set to 0 until the"
                         " operator chooses one";
    }
    if (m_txRoute == hl2::TxRoute::Rf1) {
        m_rfPowerPercent = drive;
    } else if (drive != m_rfPowerPercent) {
        m_applyingBandMemory = true;
        setTxPower(drive);
        m_applyingBandMemory = false;
        TransmitDelta delta;
        delta.rfPower = drive;
        emit transmitChanged(delta);
    }
    applyTuneMemoryFor(newBand);

    qCInfo(lcHl2) << "HL2 band memory (" << reason << "):" << oldBand << "->"
                  << newBand << "lna" << m_lnaGainDb << "dB drive"
                  << m_rfPowerPercent << "% tune" << m_tunePowerPercent << '%';
    notifyOperatingStateChanged();
}

void Hl2Backend::seedConnectDrive()
{
    if (m_haveRestoredState) {
        const int drive =
            m_driveByBand.value(m_currentBandKey, m_driveDefaultPercent);
        if (drive >= 0) {
            m_rfPowerPercent = drive;
            if (m_txRoute == hl2::TxRoute::Ant) {
                TransmitDelta delta;
                delta.rfPower = drive;
                emit transmitChanged(delta);
            }
        }
        applyTuneMemoryFor(m_currentBandKey);
    }
    if (m_txRoute == hl2::TxRoute::Rf1) {
        TransmitDelta delta;
        delta.rfPower = m_rf1DrivePercent;
        emit transmitChanged(delta);
    }
}

void Hl2Backend::notifyOperatingStateChanged()
{
    emit operatingStateChanged();
}

void Hl2Backend::pushInitialState()
{
    // The ceiling may have been held since construction, before RadioModel listened.
    reportDriveCeiling();
    if (const Receiver* txRx = rx(m_txDdc))
        setTxFrequency(txRx->sliceFreqHz);

    if (!m_passbandDerivedThisConnect) {
        for (Receiver& r : m_rx) {
            const auto [pbLowHz, pbHighHz] = defaultPassbandForMode(r.mode);
            r.filterLowHz = pbLowHz;
            r.filterHighHz = pbHighHz;
        }
        if (m_haveRestoredState) {
            if (Receiver* txRx = rx(m_txDdc)) {
                if (!m_restoredState.mode.isEmpty()) {
                    const QString previousMode = txRx->mode;
                    txRx->mode = m_restoredState.mode;
                    followModeAgc(*txRx, previousMode);
                    const auto [pbLowHz, pbHighHz] =
                        defaultPassbandForMode(txRx->mode);
                    txRx->filterLowHz = pbLowHz;
                    txRx->filterHighHz = pbHighHz;
                    pushTxPassband(txRx->mode);
                }
                if (m_restoredState.filterLowHz != 0.0
                    || m_restoredState.filterHighHz != 0.0) {
                    txRx->filterLowHz =
                        static_cast<int>(m_restoredState.filterLowHz);
                    txRx->filterHighHz =
                        static_cast<int>(m_restoredState.filterHighHz);
                }
            }
            const std::size_t count = std::min(m_rx.size(), m_restoredReceivers.size());
            for (std::size_t i = 0; i < count; ++i) {
                Receiver& r = m_rx[i];
                const Receiver& memory = m_restoredReceivers[i];
                if (&r == rx(m_txDdc) || r.mode != memory.mode)
                    continue;
                r.filterLowHz = memory.filterLowHz;
                r.filterHighHz = memory.filterHighHz;
            }
            const int drive =
                m_driveByBand.value(m_currentBandKey, m_driveDefaultPercent);
            if (drive >= 0 && m_txRoute == hl2::TxRoute::Ant) {
                m_applyingBandMemory = true;
                setTxPower(drive);
                m_applyingBandMemory = false;
                TransmitDelta delta;
                delta.rfPower = drive;
                emit transmitChanged(delta);
            }
            if (m_tunePowerPercent >= 0) {
                TransmitDelta delta;
                delta.tunePower = m_tunePowerPercent;
                emit transmitChanged(delta);
            }
        }
        m_passbandDerivedThisConnect = true;
    }

    for (Receiver& r : m_rx) {
        if (!r.dsp)
            continue;
        const auto [dspLo, dspHi] = dspFilterHz(r);
        QMetaObject::invokeMethod(r.dsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode, modeFromString(r.mode)));
        QMetaObject::invokeMethod(r.dsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, dspLo), Q_ARG(double, dspHi));
        QMetaObject::invokeMethod(r.dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(r)));
        QMetaObject::invokeMethod(r.dsp, "setAgc", Qt::QueuedConnection,
            Q_ARG(int, wdspAgcMode(r.agcMode)),
            Q_ARG(double, m_dbRef.agcCeilingDb(r.agcThresholdDb)));
        m_sliceSampling.setRequested(true, hl2::steadyNowNs());
        QMetaObject::invokeMethod(r.dsp, "setAudioMuted", Qt::QueuedConnection,
            Q_ARG(bool, false));
        seedNotches(r);
        pushNoiseBlanker(r);
        pushPanAveraging(r);
        pushSquelch(r);
        pushApf(r);
        pushChannelNoiseFilters(r);
        pushAgcOffLevel(r);
    }
    if (m_txDsp) {
        const Receiver* txRx = rx(m_txDdc);
        QMetaObject::invokeMethod(m_txDsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode,
                  modeFromString(txRx ? txRx->mode : QStringLiteral("USB"))));
        QMetaObject::invokeMethod(m_txDsp, "reset", Qt::QueuedConnection);
    }
    requestDspChainsPublish();

    if (m_restoredMicLevel >= 0) {
        const int restoredMicLevel = m_restoredMicLevel;
        m_restoredMicLevel = -1;
        setMicGain(restoredMicLevel);
        TransmitDelta delta;
        delta.micLevel = restoredMicLevel;
        emit transmitChanged(delta);
        qCInfo(lcHl2) << "HL2: restored mic level" << restoredMicLevel;
    }
    selectMicSource(hl2::MicSource::Pc);
    {
        TransmitDelta delta;
        delta.micSelection = QStringLiteral("PC");
        emit transmitChanged(delta);
    }
    const int running = m_ids.empty() ? 1 : m_ids.size();
    int widestHz = kIqSampleRatesHz[0];
    for (const int r : kIqSampleRatesHz) {
        if (r <= maxIqSampleRateHz() && maxReceiversAtRate(r, running) >= running)
            widestHz = std::max(widestHz, r);
    }
    for (const auto& ids : m_ids.all()) {
        emit panBandwidthLimitsChanged(
            ids.panId,
            static_cast<double>(kIqSampleRatesHz[0]) / 1.0e6,
            static_cast<double>(widestHz) / 1.0e6);
    }

    for (const auto& ids : m_ids.all()) {
        emit panRfGainInfoChanged(ids.panId,
                                  kLnaGainMinDb, kLnaGainMaxDb, kLnaGainStepDb);
        emit panRfGainChanged(ids.panId, lnaEffectiveDb());
    }

    m_keyed = false;
    m_txHandoverOwed = false;
    if (m_pureSignal) {
        QMetaObject::invokeMethod(m_pureSignal, "setKeyed", Qt::QueuedConnection,
                                  Q_ARG(bool, false));
    }
    m_radioPtt = false;
    m_swrGate.reset();
    ++m_swrPublicationEpoch;
    m_sessionSwrForwardWindows = 0;
    m_sessionSwrGateClears = 0;
    m_psAdcOverload = false;
    publishTransmitState();
    m_tuning = false;
    m_tuneOperation = {};
    cancelTxTail();
    m_rfDriveOwed = false;
    applyOwedDriveCeiling();
    applyAtuTuneRequest(false);
    if (m_lastTxOperation.permitsCleanup()) {
        setKeying(false, m_lastTxOperation);
    }
    if (m_unkeyUnmuteTimer) {
        m_unkeyUnmuteTimer->stop();
    }
    applyRxAudioMute(false);
}

void Hl2Backend::defineMeters()
{
    auto def = [this](int index, const QString& source, const QString& name,
                      const QString& unit, double low, double high,
                      const QString& desc) {
        MeterDef d;
        d.index = index;
        d.source = source;
        d.name = name;
        d.unit = unit;
        d.low = low;
        d.high = high;
        d.description = desc;
        emit meterDefined(d);
    };

    def(1, QStringLiteral("SLC"), QStringLiteral("LEVEL"),   QStringLiteral("dBm"),
        -140.0, 0.0,   QStringLiteral("Receive signal level"));
    def(2, QStringLiteral("TX"),  QStringLiteral("FWDPWR"),  QStringLiteral("dBm"),
        0.0, 41.0,     QStringLiteral("Forward power, peak estimate (uncalibrated)"));
    def(3, QStringLiteral("TX"),  QStringLiteral("REFPWR"),  QStringLiteral("dBm"),
        0.0, 41.0,     QStringLiteral("Reflected power (uncalibrated)"));
    def(4, QStringLiteral("TX"),  QStringLiteral("SWR"),     QStringLiteral("SWR"),
        1.0, 10.0,     QStringLiteral("Standing wave ratio"));
    def(5, QStringLiteral("RAD"), QStringLiteral("PATEMP"),  QStringLiteral("degC"),
        0.0, 100.0,    QStringLiteral("PA temperature"));
    def(6, QStringLiteral("TX"),  QStringLiteral("MICPEAK"), QStringLiteral("dBFS"),
        -100.0, 0.0,   QStringLiteral("Microphone peak"));
    def(7, QStringLiteral("TX"),  QStringLiteral("ALC"),     QStringLiteral("dBFS"),
        -100.0, 0.0,   QStringLiteral("Post-ALC audio peak, before the modulator"));
    def(8, QStringLiteral("TX"),  QStringLiteral("COMPPEAK"), QStringLiteral("dB"),
        0.0, 25.0,     QStringLiteral("Speech processor compression"));
    def(9, QStringLiteral("TX"),  QStringLiteral("ALCGAIN"), QStringLiteral("dB"),
        -20.0, 0.0,    QStringLiteral("Gain the ALC is applying"));
    def(10, QStringLiteral("TX"), QStringLiteral("SC_FILT_1"), QStringLiteral("dBFS"),
        -140.0, 0.0,   QStringLiteral("Transmit audio after the ALC, into the modulator"));
    def(11, QStringLiteral("TX"), QStringLiteral("SC_FILT_2"), QStringLiteral("dBFS"),
        -140.0, 0.0,   QStringLiteral("Modulated transmit IQ, the modulator's output"));
    def(12, QStringLiteral("RAD"), QStringLiteral("PACURRENT"), QStringLiteral("Amps"),
        0.0, hl2PaCurrentAmps(4095), QStringLiteral("PA drain current"));
    definePureSignalOutputMeter(false);
    defineTxStageMeters(false);
}

void Hl2Backend::definePureSignalOutputMeter(bool withdrawUnwanted)
{
    if (!m_psMeasureWanted) {
        if (withdrawUnwanted)
            emit meterRemoved(kPureSignalOutputMeterIndex);
        return;
    }
    MeterDef d;
    d.index = kPureSignalOutputMeterIndex;
    d.source = QStringLiteral("TX");
    d.name = QStringLiteral("EXTFWD");
    d.unit = QStringLiteral("dBm");
    d.low = 0.0;
    d.high = 70.0;
    d.description = QStringLiteral("Amplifier output, peak, measured from the PureSignal feedback");
    emit meterDefined(d);
}

void Hl2Backend::defineTxStageMeters(bool withdrawUnwanted)
{
    auto def = [this, withdrawUnwanted](bool wanted, int index, const QString& name,
                                        const QString& unit,
                      double low, double high, const QString& desc) {
        if (!wanted) {
            if (withdrawUnwanted) {
                emit meterRemoved(index);
            }
            return;
        }
        MeterDef d;
        d.index = index;
        d.source = QStringLiteral("TX");
        d.name = name;
        d.unit = unit;
        d.low = low;
        d.high = high;
        d.description = desc;
        emit meterDefined(d);
    };
    def(m_txStagesWanted.eq.enabled, 13, QStringLiteral("EQPEAK"), QStringLiteral("dBFS"),
        -100.0, 0.0, QStringLiteral("Transmit EQ output peak (radio's EQ)"));
    def(m_txStagesWanted.leveler.enabled, 14, QStringLiteral("LEVELERGAIN"), QStringLiteral("dB"),
        0.0, WdspChannel::kTxLevelerMaxGainDb, QStringLiteral("Gain the radio's leveler applies"));
    def(m_txStagesWanted.cfc.enabled, 15, QStringLiteral("CFCGAIN"), QStringLiteral("dB"),
        -20.0, 20.0, QStringLiteral("CFC: loudest bin relative to its limit"));
}

void Hl2Backend::publishTelemetry(const Hl2Telemetry& t)
{
    const bool windowPair = m_keyed && t.forwardPowerPeakRaw && t.reversePowerPeakRaw;
    const std::optional<int> swrFwd = windowPair ? t.forwardPowerPeakRaw : t.forwardPowerRaw;
    const std::optional<int> swrRev = windowPair ? t.reversePowerPeakRaw : t.reversePowerRaw;
    const bool swrModulated = !windowPair || m_swrGate.accept(*swrFwd);
    const bool swrGatesPassed =
        swrFwd && *swrFwd >= kMinForwardCountsForSwr && swrModulated;
    if (m_keyed && swrFwd) {
        ++m_sessionSwrForwardWindows;
    }
    if (m_keyed && swrGatesPassed) {
        ++m_keyedSwrGateClears;
        ++m_sessionSwrGateClears;
    }
    if (swrGatesPassed && swrRev) {
        if (const auto swr = swrFromRaw(*swrFwd, *swrRev))
            emit meterUpdate(QStringLiteral("TX:SWR"), *swr);
    }
    if (t.forwardPowerRaw) {
        const int fwdRaw = (m_keyed && t.forwardPowerPeakRaw)
            ? *t.forwardPowerPeakRaw : *t.forwardPowerRaw;
        const double instantW = directionalWatts(fwdRaw);
        m_fwdPeakWatts = fwdPeakHoldStep(m_fwdPeakWatts, instantW, m_keyed,
                                         kFwdPeakReleaseAlpha);
        emit meterUpdate(QStringLiteral("TX:FWDPWR"), wattsToDbm(m_fwdPeakWatts));
    }
    if (t.reversePowerRaw)
        emit meterUpdate(QStringLiteral("TX:REFPWR"),
                         wattsToDbm(directionalWatts(*t.reversePowerRaw)));
    if (t.forwardPowerRaw && (*t.forwardPowerRaw != m_lastFwdRaw)) {
        m_lastFwdRaw = *t.forwardPowerRaw;
        qCDebug(lcHl2Tx) << "HL2 directional: fwd" << *t.forwardPowerRaw
                         << "rev" << t.reversePowerRaw.value_or(-1)
                         << "-> fwd" << directionalWatts(*t.forwardPowerRaw) << "W"
                         << "(uncalibrated reference curve);"
                         << "window peak" << t.forwardPowerPeakRaw.value_or(-1)
                         << "rev peak" << t.reversePowerPeakRaw.value_or(-1)
                         << "of" << t.forwardPowerSamples << "RADDR-1 samples ("
                         << t.forwardPowerSkipped << "skipped) in"
                         << t.adcWindowMs << "ms";
    }
    m_fwdTotalResponses += static_cast<quint64>(t.forwardPowerSamples)
                           + static_cast<quint64>(t.forwardPowerSkipped);
    m_fwdTotalSkipped += static_cast<quint64>(t.forwardPowerSkipped);
    if (m_keyed && t.txFifoFillMsbs)
        qCDebug(lcHl2Tx) << "HL2 fifo: fill" << *t.txFifoFillMsbs << "/127"
                         << "pacingFault" << t.txFifoRecovery.value_or(false);
    if (t.temperatureRaw) {
        const double c = temperatureCelsius(*t.temperatureRaw);
        m_paTempC = m_havePaTemp ? (kPaTempAlpha * c + (1.0 - kPaTempAlpha) * m_paTempC)
                                 : c;
        m_havePaTemp = true;
        emit meterUpdate(QStringLiteral("RAD:PATEMP"), m_paTempC);
    }
    if (t.biasCurrentRaw)
        emit meterUpdate(QStringLiteral("RAD:PACURRENT"),
                         hl2PaCurrentAmps(*t.biasCurrentRaw));

    m_telemetry = t;
    m_adcWindowSamples = t.adcSamples;
    m_adcOverloadWindowSamples = t.adcOverloadSamples;
    m_adcWindowMs = t.adcWindowMs;
    publishFrontEndOverload();
    if (t.adcSamples > 0) {
        m_adcTotalSamples += static_cast<quint64>(t.adcSamples);
        m_adcTotalOverloadSamples += static_cast<quint64>(t.adcOverloadSamples);
        m_adcWindowClock.start();
    }
    stepAutoGain(t);
    if (t.adcOverload && *t.adcOverload != m_adcOverload) {
        m_adcOverload = *t.adcOverload;
        if (m_adcOverload)
            ++m_adcOverloadAssertions;
    }
    const AetherSDR::hl2::AdcOverloadWarn w = AetherSDR::hl2::adcOverloadWarn(
        m_adcOverloadAssertions,
        m_adcOverloadClock.isValid(),
        m_adcOverloadClock.isValid() ? m_adcOverloadClock.elapsed() : 0,
        kAdcOverloadWarnIntervalMs);
    if (w.warn) {
        if (w.aggregate) {
            qWarning().noquote()
                << "Hl2Backend: ADC OVERLOAD — reduce LNA gain or attenuate"
                << QStringLiteral("(%1 times in %2 ms)")
                       .arg(w.count)
                       .arg(m_adcOverloadClock.elapsed());
        } else {
            qWarning() << "Hl2Backend: ADC OVERLOAD — reduce LNA gain or attenuate";
        }
        if (w.restartClock) {
            m_adcOverloadClock.start();
        }
        m_adcOverloadAssertions = 0;
    }

    const bool feedbackWindow = t.psAdcGeneration != 0 && t.psAdcGeneration == m_psGeneration;
    const bool psOverload = AetherSDR::hl2::Hl2PsOverload::next(
        m_psAdcOverload, m_psEnabled, feedbackWindow, t.adcOverloadSamples > 0);
    if (psOverload != m_psAdcOverload) {
        m_psAdcOverload = psOverload;
        if (psOverload) {
            qWarning().noquote()
                << QStringLiteral("HL2 PureSignal: ADC overload while transmitting (%1 of %2 "
                                  "responses): feedback overdrives the receive input. "
                                  "Add an attenuator in the feedback path.")
                       .arg(t.adcOverloadSamples)
                       .arg(t.adcSamples);
        }
        emit extensionStatus(QStringLiteral("hl2"), QStringLiteral("puresignal"),
                             pureSignalFields());
    }
}

double Hl2Backend::wattsToDbm(double watts)
{
    constexpr double kFloorDbm = 0.0;
    if (!(watts > 0.0))
        return kFloorDbm;
    const double dbm = 10.0 * std::log10(watts * 1000.0);
    return dbm < kFloorDbm ? kFloorDbm : dbm;
}

double Hl2Backend::temperatureCelsius(int raw)
{
    return hl2TemperatureCelsius(raw);
}

void Hl2Backend::applyIoBoardFrequency()
{
    if (!m_metis || m_rx.empty())
        return;

    const Receiver* txRx = rx(m_txDdc);
    const double hz = txRx ? txRx->sliceFreqHz : m_rx[0].sliceFreqHz;
    if (!std::isfinite(hz) || hz <= 0.0 || hz > static_cast<double>(0xFF'FF'FF'FF'FFULL)) {
        return;
    }

    const auto target = static_cast<quint64>(hz + 0.5);

    const QString targetBand = bandKeyForHz(hz);
    const bool bandChanged = (targetBand != m_ioBoardBandKey);

    if (!m_ioBoardThrottle) {
        m_ioBoardThrottle = new QTimer(this);
        m_ioBoardThrottle->setSingleShot(true);
        m_ioBoardThrottle->setInterval(kIoBoardThrottleMs);
        connect(m_ioBoardThrottle, &QTimer::timeout, this, [this] {
            const quint64 pending = m_ioBoardSchedule.takePending();
            if (pending == 0) {
                return;
            }
            if (!sendIoBoardFrequency(pending))
                return;
            m_ioBoardThrottle->start();
        });
    }

    switch (m_ioBoardSchedule.request(m_connected, m_ioBoardThrottle->isActive(),
                                      bandChanged, target)) {
    case IoBoardAction::DropDisconnected:
    case IoBoardAction::Coalesce:
        return;
    case IoBoardAction::Send:
        break;
    }

    if (!sendIoBoardFrequency(target))
        return;
    m_ioBoardBandKey = targetBand;
    m_ioBoardThrottle->start();
}

bool Hl2Backend::sendIoBoardFrequency(quint64 hz)
{
    if (!m_connected) {
        m_ioBoardSchedule.reset();
        return false;
    }
    QMetaObject::invokeMethod(m_metis, "setIoBoardTxFrequencyHz",
                              Qt::QueuedConnection, Q_ARG(quint64, hz));
    return true;
}

void Hl2Backend::resetIoBoardSchedule()
{
    if (m_ioBoardThrottle)
        m_ioBoardThrottle->stop();
    m_ioBoardSchedule.reset();
    m_ioBoardBandKey.clear();
}

std::int64_t Hl2Backend::bandscopeBlockAgeMs() const
{
    return m_bandscopeBlockClock.isValid() ? m_bandscopeBlockClock.elapsed() : -1;
}

void Hl2Backend::resetBandscopeMirrors()
{
    m_bandscopeEnabled = false;
    m_bandscopeOwnedByAutoGain = false;
    m_ep4Packets = 0;
    m_ep4Drops = 0;
    m_ep4Rewinds = 0;
    m_ep4Blocks = 0;
    m_ep4Timeouts = 0;
    m_bandscopeBlock = AetherSDR::hl2::Ep4Stats{};
    m_bandscopeBlockClock.invalidate();
    m_bandscopeFrameRequest = 0;
}

void Hl2Backend::applyBandFilter(const char* reason)
{
    if (!m_metis || m_rx.empty())
        return;

    applyIoBoardFrequency();

    const bool transmitting = m_keyed || m_tuning || m_txTailPending;

    int oc = -1;
    bool spanned = false;
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        const int want = static_cast<int>(
            transmitting ? m_hw.ocTransmitByteForHz(m_rx[i].sliceFreqHz)
                         : m_hw.ocReceiveByteForHz(m_rx[i].sliceFreqHz));
        if (oc < 0)
            oc = want;
        else if (want != oc)
            spanned = true;
    }
    if (oc < 0)
        return;

    if (spanned) {
        if (transmitting) {
            const Receiver* txRx = rx(m_txDdc);
            oc = txRx ? static_cast<int>(m_hw.ocTransmitByteForHz(txRx->sliceFreqHz))
                      : static_cast<int>(kOcNone);
        } else {
            oc = static_cast<int>(kOcNone);
        }
    }

    if (oc == m_ocFilterByte)
        return;
    const int previous = m_ocFilterByte;
    m_ocFilterByte = oc;

    QString forWhat;
    if (spanned) {
        QStringList mhz;
        for (const Receiver& r : m_rx)
            mhz << QString::number(r.sliceFreqHz / 1.0e6, 'f', 3);
        forWhat = QStringLiteral("receivers spanning bands (%1 MHz)%2")
                      .arg(mhz.join(QStringLiteral(", ")),
                           (m_keyed || m_tuning)
                               ? QStringLiteral(" — TX receiver's filter forced")
                               : QStringLiteral(" — BYPASSED, AM-broadcast HPF is out"));
    } else {
        forWhat = QStringLiteral("%1 MHz")
                      .arg(QString::number(m_rx[0].sliceFreqHz / 1.0e6, 'f', 6));
    }

    qCInfo(lcHl2).nospace()
        << "HL2 band filter: " << QString::asprintf("0x%02X", oc)
        << " (" << ocFilterName(static_cast<std::uint8_t>(oc)) << ") for "
        << forWhat
        << " — was "
        << (previous < 0 || previous > 0x7F
                ? QStringLiteral("unset")
                : QString::asprintf("0x%02X", previous))
        << ", trigger=" << reason;

    QMetaObject::invokeMethod(m_metis, "setBandFilter", Qt::QueuedConnection,
        Q_ARG(int, oc));
}

void Hl2Backend::emitSliceState(int ddc, bool forceAntennas)
{
    Receiver* r = rx(ddc);
    const auto* ids = m_ids.byDdc(ddc);
    if (!r || !ids)
        return;

    SliceDelta d;
    d.panId = ids->panId;
    d.modeList = publishedModeStrings();
    d.rxAntennaList = QStringList{QStringLiteral("ANT")};
    if (!r->antennasPublished || forceAntennas) {
        d.rxAntenna = QStringLiteral("ANT");
        r->antennasPublished = true;
    }
    d.frequency = r->sliceFreqHz / 1.0e6;
    d.mode = r->mode;
    d.filterLow = r->filterLowHz;
    d.filterHigh = r->filterHighHz;
    d.rttyMark = r->rttyMarkHz;
    d.rttyShift = r->rttyShiftHz;
    d.audioGain = qRound(r->audioGain * 100.0f);
    d.audioMute = r->audioMuted;
    d.audioPan = r->audioPanPercent;
    if (r->nbEchoPending) {
        d.nb = r->nbKind != AetherSDR::NoiseBlankerKind::Off;
        d.nbKind = r->nbKind;
        d.nbLevel = r->nbLevel;
        d.nbFill = r->nbFill;
        r->nbEchoPending = false;
    }
    d.agcMode = r->agcMode;
    d.agcThreshold = r->agcThresholdDb;
    d.agcOffLevel = r->agcOffLevel;
    d.apf = r->apfOn;
    d.apfLevel = r->apfLevel;
    if (r->dspEchoPending || r->nrEchoPending) {
        d.nr = r->nrOn;
        d.nrLevel = r->nrLevel;
    }
    if (r->dspEchoPending || r->anfEchoPending) {
        d.anf = r->anfOn;
        d.anfLevel = r->anfLevel;
    }
    r->dspEchoPending = r->nrEchoPending = r->anfEchoPending = false;
    d.squelchOn = r->squelchOn;
    d.squelchLevel = r->squelchLevel;
    d.ritOn = r->ritOn;
    d.ritFreq = r->ritHz;
    d.xitOn = r->xitOn;
    d.xitFreq = r->xitHz;
    d.txSlice = (ddc == m_txDdc);
    d.active = (ddc == m_activeDdc);
    d.txAntennaList = QStringList{txRouteAntToken(), txRouteRf1Token()};
    const QString txAntenna = txRouteToken(m_txRoute);
    if (forceAntennas || r->publishedTxAntenna != txAntenna) {
        d.txAntenna = txAntenna;
        r->publishedTxAntenna = txAntenna;
    }
    emit sliceChanged(ids->uiNumber, d);
}

void Hl2Backend::emitPanState(int ddc)
{
    const Receiver* r = rx(ddc);
    const auto* ids = m_ids.byDdc(ddc);
    if (!r || !ids)
        return;
    emit panCenterBandwidthChanged(ids->panId, r->ncoHz / 1.0e6,
                                   static_cast<double>(m_sampleRateHz) / 1.0e6);
}

void Hl2Backend::emitAllSliceState(bool announceBlankers)
{
    if (announceBlankers) {
        for (Receiver& r : m_rx) {
            r.nbEchoPending = true;
            r.dspEchoPending = true;
        }
    }
    for (const auto& ids : m_ids.all())
        emitSliceState(ids.ddcIndex, true);
}

void Hl2Backend::emitAllPanState()
{
    for (const auto& ids : m_ids.all())
        emitPanState(ids.ddcIndex);
}

}
