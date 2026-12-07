#include "core/backends/hl2/Hl2TxDsp.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <QDebug>
#include <QTimer>
#include <QLoggingCategory>

static Q_LOGGING_CATEGORY(lcTxMod, "aether.hl2.tx")

namespace AetherSDR::hl2 {

#if !AETHER_HL2_TX_TXA
namespace {

constexpr double kPi = 3.14159265358979323846;

double blackman(std::size_t n, std::size_t N)
{
    const double x = 2.0 * kPi * static_cast<double>(n) / static_cast<double>(N - 1);
    return 0.42 - 0.5 * std::cos(x) + 0.08 * std::cos(2.0 * x);
}

}
#endif

Hl2TxDsp::Hl2TxDsp(QObject* parent) : QObject(parent) {}
Hl2TxDsp::~Hl2TxDsp() = default;

#if AETHER_HL2_TX_TXA

WdspChannel::Config Hl2TxDsp::modulatorChannelConfig(const Config& config)
{
    const int upsample = config.inputSampleRateHz > 0
        ? config.outputSampleRateHz / config.inputSampleRateHz : 0;
    WdspChannel::Config c;
    c.direction = WdspChannel::Direction::Transmit;
    c.inputSampleRate = config.inputSampleRateHz;
    c.dspSampleRate = config.outputSampleRateHz;
    c.outputSampleRate = config.outputSampleRateHz;
    c.inputBlockSize = static_cast<std::size_t>(config.dspBlockSize);
    c.dspBlockSize = c.inputBlockSize * static_cast<std::size_t>(upsample);
    c.mode = config.mode;
    c.muteDelayUpSec = kTxMuteDelayUpSec;
    c.filterTaps = kTxFilterTaps;
    c.minimumPhase = txMinimumPhaseFor(config.mode);
    c.blockForOutput = false;

    const auto [signedLow, signedHigh] =
        txaPassband(config.mode, config.filterLowHz, config.filterHighHz);
    c.filterLowHz = signedLow;
    c.filterHighHz = signedHigh;
    c.txAmCarrierLevel = config.amCarrierLevel;
    c.txFmDeviationHz = config.fmDeviationHz;
    return c;
}

bool Hl2TxDsp::buildModulator(std::string* error)
{
    m_channel.reset();
    m_modulatorRunning = false;
    m_exchangePending.clear();
    m_headWait.invalidate();
    m_pendingWarned = false;
    if (m_exchangeTimer) {
        m_exchangeTimer->stop();
    }
    m_txBlocks = 0;
    m_txFaultBlocks = 0;
    m_txStallDrops = 0;

    const WdspChannel::Config c = modulatorChannelConfig(m_config);

    std::string err;
    m_channel = WdspChannel::create(c, &err);
    if (!m_channel) {
        if (error) {
            *error = err.empty() ? "WDSP transmit channel refused" : err;
        }
        qCWarning(lcTxMod) << "HL2 TXA modulator: channel refused:"
                           << QString::fromStdString(err);
        return false;
    }

    ++m_modulatorGeneration;
    m_zeroQ.assign(c.inputBlockSize, 0.0f);
    m_outI.assign(m_channel->outputBlockSize(), 0.0f);
    m_outQ.assign(m_channel->outputBlockSize(), 0.0f);

    qCInfo(lcTxMod).nospace()
        << "HL2 TXA modulator: channel " << m_channel->channelIdForTest()
        << " open, " << c.inputSampleRate << " Hz in / " << c.dspSampleRate
        << " Hz dsp, blocks " << static_cast<int>(c.inputBlockSize) << "/"
        << static_cast<int>(c.dspBlockSize) << ", passband "
        << c.filterLowHz << ".." << c.filterHighHz << " Hz";
    return true;
}

void Hl2TxDsp::applyModeAndFilter()
{
    if (!m_channel) {
        return;
    }
    const auto [lowHz, highHz] =
        txaPassband(m_config.mode, m_config.filterLowHz, m_config.filterHighHz);

    if (!m_channel->setMode(m_config.mode)) {
        qCWarning(lcTxMod) << "HL2 TXA modulator: mode change refused";
    }
    if (!m_channel->setMinimumPhase(txMinimumPhaseFor(m_config.mode))) {
        qCWarning(lcTxMod) << "HL2 TXA modulator: phase-mode change refused";
    }
    if (!m_channel->setFilter(lowHz, highHz)) {
        qCWarning(lcTxMod) << "HL2 TXA modulator: passband change refused,"
                           << lowHz << ".." << highHz << "Hz";
    }
}

void Hl2TxDsp::resetModulatorState()
{
    if (!m_channel) {
        return;
    }
    if (!m_channel->discardTransmitData()) {
        m_configured = false;
        qCWarning(lcTxMod) << "HL2 TXA modulator: discard refused; transmit disabled until reconfigured";
    }
    m_modulatorRunning = false;
    m_exchangePending.clear();
    m_headWait.invalidate();
    m_pendingWarned = false;
    if (m_exchangeTimer) {
        m_exchangeTimer->stop();
    }
}

void Hl2TxDsp::modulate(std::span<const float> audio)
{
    if (!m_channel) {
        return;
    }
    const std::size_t block = m_zeroQ.size();
    const std::size_t outBlock = m_outI.size();
    if (block == 0 || outBlock == 0) {
        return;
    }

    if (!m_modulatorRunning) {
        if (!m_channel->setRunning(true)) {
            qCWarning(lcTxMod) << "HL2 TXA modulator: start refused; this over "
                                  "will not reach the wire";
            return;
        }
        m_modulatorRunning = true;
    }

    m_exchangePending.insert(m_exchangePending.end(), audio.begin(), audio.end());
    const std::size_t depth = m_exchangePending.size() / block;
    if (m_exchangePending.size() > kPendingWarnSamples && !m_pendingWarned) {
        m_pendingWarned = true;
        qCWarning(lcTxMod).nospace()
            << "HL2 TXA modulator: " << depth << " blocks waiting for the "
               "channel (" << (1000.0 * static_cast<double>(depth * block)
                               / std::max(1, m_config.inputSampleRateHz))
            << " ms of transmit latency). The caller is feeding faster than "
               "the channel can drain.";
    }
    exchangeDueBlocks();
}

qint64 Hl2TxDsp::exchangeStallNs() const noexcept
{
    const std::size_t samples =
        std::max(kExchangeStallSamples, static_cast<std::size_t>(std::max(0, m_config.dspBlockSize)));
    return static_cast<qint64>(static_cast<double>(samples) * 1e9
                               / static_cast<double>(std::max(1, m_config.inputSampleRateHz)));
}

bool Hl2TxDsp::channelOutputReady()
{
    const bool ready = m_channel->outputReady();
    return m_outputReadyProbe ? (m_outputReadyProbe(ready) && ready) : ready;
}

void Hl2TxDsp::setOutputReadyProbeForTest(std::function<bool(bool channelReady)> probe)
{
    m_outputReadyProbe = std::move(probe);
}

void Hl2TxDsp::noteFault(const char* why)
{
    ++m_txFaultBlocks;
    if (m_txFaultBlocks == 1 || m_txFaultBlocks % 64 == 0) {
        qCWarning(lcTxMod).nospace()
            << "HL2 TXA modulator: block not placed on the wire (" << why
            << "), " << m_txFaultBlocks << " of " << m_txBlocks
            << " blocks so far, " << m_txStallDrops
            << " of them dropped on a stalled worker.";
    }
}

void Hl2TxDsp::exchangeDueBlocks()
{
    const std::size_t block = m_zeroQ.size();
    const std::size_t outBlock = m_outI.size();
    if (!m_channel || block == 0 || outBlock == 0) {
        m_exchangePending.clear();
        m_headWait.invalidate();
        return;
    }
    const qint64 stallNs = exchangeStallNs();
    std::size_t off = 0;
    while (m_exchangePending.size() - off >= block) {
        if (!m_headWait.isValid()) {
            m_headWait.start();
        }
        if (!channelOutputReady()) {
            if (m_headWait.nsecsElapsed() < stallNs) {
                break;
            }
            ++m_txBlocks;
            ++m_txStallDrops;
            noteFault("worker stalled; dropped unexchanged");
            m_headWait.invalidate();
            off += block;
            continue;
        }
        m_headWait.invalidate();
        const WdspChannel::ProcessResult r =
            m_channel->processIq(std::span<const float>(m_exchangePending.data() + off, block), m_zeroQ,
                                 m_outI, m_outQ);
        ++m_txBlocks;
        if (r != WdspChannel::ProcessResult::Ok) {
            noteFault(r == WdspChannel::ProcessResult::Underrun ? "underrun" : "engine refused");
            off += block;
            continue;
        }
        for (std::size_t k = 0; k < outBlock; ++k) {
            m_iq.emplace_back(m_outI[k], m_outQ[k]);
        }
        off += block;
    }
    if (off > 0) {
        m_exchangePending.erase(m_exchangePending.begin(),
                                m_exchangePending.begin() + static_cast<std::ptrdiff_t>(off));
    }
    if (m_exchangePending.size() < block) {
        m_headWait.invalidate();
        if (m_exchangePending.empty()) {
            m_pendingWarned = false;
        }
        return;
    }
    if (!m_exchangeTimer) {
        m_exchangeTimer = new QTimer(this);
        m_exchangeTimer->setSingleShot(true);
        m_exchangeTimer->setTimerType(Qt::PreciseTimer);
        connect(m_exchangeTimer, &QTimer::timeout, this, &Hl2TxDsp::onExchangeTimer);
    }
    if (!m_exchangeTimer->isActive()) {
        m_exchangeTimer->start(1);
    }
}

void Hl2TxDsp::onExchangeTimer()
{
    if (!m_txContext.permitsDispatch(TxCoordinator::monotonicMs())) {
        m_exchangePending.clear();
        m_headWait.invalidate();
        return;
    }
    m_iq.clear();
    exchangeDueBlocks();
    if (!m_iq.empty()) {
        noteFilterOutput(m_iq);
        emit iqReady(m_iq, m_txContext);
    }
}

const char* Hl2TxDsp::modulatorName() noexcept { return "wdsp-txa"; }

int Hl2TxDsp::wdspChannelId() const noexcept
{
    return m_channel ? m_channel->channelIdForTest() : -1;
}

WdspChannel* Hl2TxDsp::pureSignalChannel() noexcept
{
    return m_channel.get();
}

const WdspChannel::Config* Hl2TxDsp::channelConfig() const noexcept
{
    return m_channel ? &m_channel->config() : nullptr;
}

unsigned long long Hl2TxDsp::modulatorFaultBlocks() const noexcept
{
    return m_txFaultBlocks;
}

unsigned long long Hl2TxDsp::modulatorBlocks() const noexcept
{
    return m_txBlocks;
}

unsigned long long Hl2TxDsp::modulatorStallDrops() const noexcept
{
    return m_txStallDrops;
}

#else

bool Hl2TxDsp::buildModulator(std::string* error)
{
    (void)error;
    const double fs = static_cast<double>(m_config.outputSampleRateHz);
    const double lo = m_config.filterLowHz / fs;
    const double hi = m_config.filterHighHz / fs;
    const std::size_t N = kTaps;
    const double mid = static_cast<double>(N - 1) / 2.0;

    m_bandpass.assign(N, 0.0f);
    m_hilbert.assign(N, 0.0f);

    for (std::size_t n = 0; n < N; ++n) {
        const double k = static_cast<double>(n) - mid;
        const double w = blackman(n, N);

        double bp;
        if (k == 0.0) {
            bp = 2.0 * (hi - lo);
        } else {
            bp = (std::sin(2.0 * kPi * hi * k) - std::sin(2.0 * kPi * lo * k))
                 / (kPi * k);
        }
        m_bandpass[n] = static_cast<float>(bp * w);

        double hq;
        if (k == 0.0) {
            hq = 0.0;
        } else {
            hq = (std::cos(2.0 * kPi * lo * k) - std::cos(2.0 * kPi * hi * k))
                 / (kPi * k);
        }
        m_hilbert[n] = static_cast<float>(hq * w);
    }

    m_hist.assign(N, 0.0f);
    m_histPos = 0;
    return true;
}

void Hl2TxDsp::applyModeAndFilter()
{
}

void Hl2TxDsp::resetModulatorState()
{
    std::fill(m_hist.begin(), m_hist.end(), 0.0f);
    m_histPos = 0;
}

void Hl2TxDsp::modulate(std::span<const float> audio)
{
    const std::size_t N = m_bandpass.size();
    if (N == 0) {
        return;
    }
    const bool lsb = isLowerSideband();

    for (const float in : audio) {
        for (int u = 0; u < m_upsample; ++u) {
            const float x = (u == 0) ? in * static_cast<float>(m_upsample) : 0.0f;

            m_hist[m_histPos] = x;

            float bi = 0.0f, bq = 0.0f;
            std::size_t idx = m_histPos;
            for (std::size_t k = 0; k < N; ++k) {
                const float h = m_hist[idx];
                bi += h * m_bandpass[k];
                bq += h * m_hilbert[k];
                idx = (idx == 0) ? N - 1 : idx - 1;
            }
            m_histPos = (m_histPos + 1) % N;

            const float q = lsb ? -bq : bq;

            m_iq.emplace_back(bi, -q);
        }
    }
}

bool Hl2TxDsp::isLowerSideband() const
{
    switch (m_config.mode) {
    case WdspChannel::Mode::Lsb:
    case WdspChannel::Mode::Cwl:
    case WdspChannel::Mode::Digl:
        return true;
    default:
        return false;
    }
}

const char* Hl2TxDsp::modulatorName() noexcept { return "phasing"; }
int Hl2TxDsp::wdspChannelId() const noexcept { return -1; }
WdspChannel* Hl2TxDsp::pureSignalChannel() noexcept { return nullptr; }
const WdspChannel::Config* Hl2TxDsp::channelConfig() const noexcept { return nullptr; }
unsigned long long Hl2TxDsp::modulatorFaultBlocks() const noexcept { return 0; }
unsigned long long Hl2TxDsp::modulatorBlocks() const noexcept { return 0; }
unsigned long long Hl2TxDsp::modulatorStallDrops() const noexcept { return 0; }
void Hl2TxDsp::setOutputReadyProbeForTest(std::function<bool(bool)>) {}

#endif

bool Hl2TxDsp::configure(const Config& config, std::string* error)
{
    m_configured = false;
    if (config.inputSampleRateHz <= 0 || config.outputSampleRateHz <= 0) {
        if (error) *error = "invalid sample rate";
        return false;
    }
    if (config.outputSampleRateHz % config.inputSampleRateHz != 0) {
        if (error) *error = "output rate must be an integer multiple of the input rate";
        return false;
    }
    m_config = config;
    m_upsample = config.outputSampleRateHz / config.inputSampleRateHz;
    m_inBuffer.clear();
    if (!buildModulator(error)) {
        return false;
    }
    m_configured = true;
    return true;
}

void Hl2TxDsp::setMode(WdspChannel::Mode mode)
{
    m_config.mode = mode;
    applyModeAndFilter();
}

void Hl2TxDsp::setFilter(double lowHz, double highHz)
{
    m_config.filterLowHz = lowHz;
    m_config.filterHighHz = highHz;
#if AETHER_HL2_TX_TXA
    applyModeAndFilter();
#else
    buildModulator(nullptr);
#endif
}

void Hl2TxDsp::setMicGain(double linear)
{
    m_micGain = linear < 0.0 ? 0.0 : linear;
    emit micGainChanged(m_micGain);
}

double Hl2TxDsp::alcGainDb() const noexcept
{
    return 20.0 * std::log10(std::max(1e-9, m_alc.gain()));
}

void Hl2TxDsp::reset()
{
    m_alc.reset();
    m_inBuffer.clear();
    m_filterInPeak = m_filterOutPeak = 0.0f;
    m_filterWindowSamples = 0;
    m_filterWindowFaultMark = modulatorFaultBlocks();
    m_sourceChangeWarned = false;
    resetModulatorState();
}

std::pair<double, double> Hl2TxDsp::txaPassband(WdspChannel::Mode mode,
                                                double lowHz,
                                                double highHz) noexcept
{
    const double lo = std::min(std::abs(lowHz), std::abs(highHz));
    const double hi = std::max(std::abs(lowHz), std::abs(highHz));
    switch (mode) {
    case WdspChannel::Mode::Lsb:
    case WdspChannel::Mode::Cwl:
    case WdspChannel::Mode::Digl:
        return {-hi, -lo};
    case WdspChannel::Mode::Am:
    case WdspChannel::Mode::Sam:
    case WdspChannel::Mode::Dsb:
    case WdspChannel::Mode::Fm:
        return {-hi, hi};
    default:
        return {lo, hi};
    }
}

void Hl2TxDsp::processAudioBlock(const std::vector<float>& mono,
                                 TxAudioSource source,
                                 const TxCoordinator::Context& context)
{
    if (!context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_txContext.sameContext(context)) {
        reset();
        m_txContext = context;
    }
    if (!m_configured || mono.empty())
        return;

    if (source != m_lastSource && !m_inBuffer.empty()) {
        if (!m_sourceChangeWarned) {
            m_sourceChangeWarned = true;
            qWarning() << "Hl2TxDsp: transmit audio source changed mid-buffer ("
                       << static_cast<int>(m_lastSource) << "->"
                       << static_cast<int>(source) << "); dropping"
                       << m_inBuffer.size()
                       << "carried samples rather than levelling them as the"
                          " new source. Two producers are feeding one"
                          " transmission.";
        }
        m_inBuffer.clear();
    }
    m_lastSource = source;

    m_inBuffer.insert(m_inBuffer.end(), mono.begin(), mono.end());

    const std::size_t block = static_cast<std::size_t>(m_config.dspBlockSize);
    if (m_inBuffer.size() < block)
        return;

    const std::size_t blocks = m_inBuffer.size() / block;
    const std::size_t consumed = blocks * block;

    m_iq.clear();
    m_iq.reserve(consumed * static_cast<std::size_t>(m_upsample));
    if (m_levelled.size() < consumed)
        m_levelled.resize(consumed);
    const double micGain =
        (source == TxAudioSource::EngineGenerated) ? 1.0 : m_micGain;

    Hl2TxAlc::Settings alc;
    alc.enabled = m_config.alcEnabled;
    alc.targetPeak = m_config.alcTargetPeak;
    alc.releaseSec = m_config.alcReleaseSec;
    alc.sampleRateHz = static_cast<double>(m_config.inputSampleRateHz);
    const Hl2TxAlc::Levels levels = m_alc.process(
        std::span<const float>(m_inBuffer.data(), consumed), micGain, alc,
        std::span<float>(m_levelled.data(), consumed));
    const float peak = levels.micPeak;
    const float postAlcPeak = levels.postPeak;
    emit alcGain(static_cast<float>(alcGainDb()));

    modulate(std::span<const float>(m_levelled.data(), consumed));

    m_inBuffer.erase(m_inBuffer.begin(),
                     m_inBuffer.begin() + static_cast<std::ptrdiff_t>(consumed));

    if (!m_iq.empty()) {
        noteFilterOutput(m_iq);
        emit iqReady(m_iq, context);
    }
    emit micPeak(peak > 0.0f ? 20.0f * std::log10(peak) : -140.0f);
    emit alcPeak(postAlcPeak > 0.0f ? 20.0f * std::log10(postAlcPeak) : -140.0f);

    m_filterInPeak = std::max(m_filterInPeak, postAlcPeak);
    m_filterWindowSamples += consumed;
    if (m_filterWindowSamples
        >= static_cast<std::size_t>(m_config.inputSampleRateHz / 10)) {
        const unsigned long long faults = modulatorFaultBlocks();
        if (faults == m_filterWindowFaultMark) {
            const auto db = [](float v) { return v > 0.0f ? 20.0f * std::log10(v) : -140.0f; };
            emit filterLevels(db(m_filterInPeak), db(m_filterOutPeak));
        }
        m_filterInPeak = m_filterOutPeak = 0.0f;
        m_filterWindowSamples = 0;
        m_filterWindowFaultMark = faults;
    }
}

void Hl2TxDsp::noteFilterOutput(const std::vector<std::complex<float>>& iq)
{
    for (const auto& v : iq)
        m_filterOutPeak = std::max(m_filterOutPeak, std::abs(v));
}

}
