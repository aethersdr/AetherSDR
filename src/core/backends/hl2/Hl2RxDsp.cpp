#include "core/backends/hl2/Hl2RxDsp.h"

#include "core/backends/hl2/Hl2AdcPairing.h"

#include <QLoggingCategory>
#include <QMetaType>

#include <algorithm>
#include <cmath>
#include <cstdint>

Q_LOGGING_CATEGORY(lcHl2RxDsp, "aether.hl2.rxdsp")

namespace AetherSDR::hl2 {

namespace {

int tapsForBlock(int taps, std::size_t dspBlockSize)
{
    while (static_cast<std::size_t>(taps) < dspBlockSize && taps < Hl2RxDsp::kRxFilterTaps)
        taps *= 2;
    return taps;
}

}

Hl2RxDsp::Hl2RxDsp(QObject* parent) : QObject(parent)
{
    qRegisterMetaType<std::vector<float>>("std::vector<float>");
    qRegisterMetaType<WdspChannel::Mode>("WdspChannel::Mode");
    qRegisterMetaType<AetherSDR::SquelchGateState>("AetherSDR::SquelchGateState");
}

Hl2RxDsp::~Hl2RxDsp()
{
    if (m_channel && !m_channel->setRunning(false)) {
        qCWarning(lcHl2RxDsp)
            << "could not stop the WDSP channel before destroying it: a "
               "processIq callback was in flight. Teardown will pay WDSP's "
               "100 ms stop-and-flush timeout.";
    }
}

bool Hl2RxDsp::configure(const Config& config, std::string* error)
{
    if (config.inputSampleRateHz <= 0 || config.audioSampleRateHz <= 0
        || config.dspBlockSize <= 0) {
        if (error) {
            *error = "Hl2RxDsp: input/audio sample rate and DSP block size "
                     "must all be positive";
        }
        return false;
    }

    m_config = config;

    RebuildResult result = buildChannel(config, m_nbKind, m_nbLevel, m_nbFill);
    if (!result.channel) {
        if (error)
            *error = result.error;
        return false;
    }
    installChannel(std::move(result));
    return true;
}

Hl2RxDsp::RebuildResult Hl2RxDsp::buildChannel(
    const Config& config, WdspChannel::NoiseBlanker noiseBlanker,
    int noiseBlankerLevel, WdspChannel::NoiseBlankerFill noiseBlankerFill)
{
    RebuildResult result;

    if (config.inputSampleRateHz <= 0 || config.audioSampleRateHz <= 0
        || config.dspBlockSize <= 0) {
        result.error = "Hl2RxDsp: input/audio sample rate and DSP block size "
                       "must all be positive";
        return result;
    }

    WdspChannel::Config wc;
    wc.direction = WdspChannel::Direction::Receive;
    wc.inputBlockSize = static_cast<std::size_t>(config.dspBlockSize);
    wc.dspBlockSize = static_cast<std::size_t>(config.dspBlockSize) *
                      static_cast<std::size_t>(kWdspDspSampleRateHz) /
                      static_cast<std::size_t>(config.inputSampleRateHz);
    wc.inputSampleRate = config.inputSampleRateHz;
    wc.dspSampleRate = kWdspDspSampleRateHz;
    wc.outputSampleRate = config.audioSampleRateHz;
    wc.mode = config.mode;
    wc.filterLowHz = config.filterLowHz;
    wc.filterHighHz = config.filterHighHz;
    wc.agcMode = config.agcMode;
    wc.maximumAgcGainDb = config.maximumAgcGainDb;
    wc.blockForOutput = config.blockForOutput;
    wc.noiseBlanker = noiseBlanker;
    wc.noiseBlankerLevel = noiseBlankerLevel;
    wc.noiseBlankerFill = noiseBlankerFill;
    wc.filterTaps = tapsForBlock(
        rxFilterTapsFor(config.mode, config.filterLowHz, config.filterHighHz, 0),
        wc.dspBlockSize);
    wc.minimumPhase = rxMinimumPhaseFor(config.mode);
    wc.rxPanelGain = kRxPanelGain;
    wc.rxPanelMono = true;
    wc.fmLimiter = true;

    auto channel = WdspChannel::create(wc, &result.error);
    if (!channel)
        return result;
    result.outputBlockSize = channel->outputBlockSize();
    result.built = config;
    result.builtNbKind = noiseBlanker;
    result.builtNbLevel = noiseBlankerLevel;
    result.builtNbFill = noiseBlankerFill;
    result.spectrum = std::make_unique<Hl2Spectrum>(
        config.fftSize, static_cast<double>(config.inputSampleRateHz));
    result.channel = std::move(channel);
    return result;
}

void Hl2RxDsp::beginRebuild(const Config& config)
{
    ++m_rebuildsInFlight;
    m_config.mode = config.mode;
    m_config.filterLowHz = config.filterLowHz;
    m_config.filterHighHz = config.filterHighHz;
    m_config.agcMode = config.agcMode;
    m_config.maximumAgcGainDb = config.maximumAgcGainDb;
}

void Hl2RxDsp::abandonRebuild()
{
    if (m_rebuildsInFlight > 0)
        --m_rebuildsInFlight;
}

bool Hl2RxDsp::installRebuiltChannel(RebuildResult result)
{
    abandonRebuild();
    if (!result.channel)
        return false;
    installChannel(std::move(result));
    return true;
}

void Hl2RxDsp::installChannel(RebuildResult result)
{
    m_installing = true;
    struct InstallScope {
        bool& flag;
        ~InstallScope() { flag = false; }
    } scope {m_installing};

    const Config& config = result.built;
    m_config.inputSampleRateHz = config.inputSampleRateHz;
    m_config.audioSampleRateHz = config.audioSampleRateHz;
    m_config.dspBlockSize = config.dspBlockSize;
    m_config.fftSize = config.fftSize;
    m_config.blockForOutput = config.blockForOutput;

    const int outgoingFilterTaps = m_channel ? m_channel->config().filterTaps : 0;
    if (m_channel && !m_channel->setRunning(false)) {
        qCWarning(lcHl2RxDsp)
            << "could not stop the outgoing WDSP channel before the swap: a "
               "processIq callback was in flight. The rebuild will pay WDSP's "
               "100 ms stop-and-flush timeout.";
    }
    m_channel = std::move(result.channel);
    if (m_spectrum && result.spectrum) {
        result.spectrum->carryDcFrom(*m_spectrum);
    }
    m_spectrum = std::move(result.spectrum);
    if (m_spectrum) {
        m_spectrum->setAverageTimeMs(static_cast<double>(m_spectrumAverageMs));
        m_spectrum->setLogAverage(m_spectrumLogAverage);
        m_spectrum->setTransmitting(m_spectrumTransmitting);
    }

    m_iqBuffer.clear();
    m_i.assign(static_cast<std::size_t>(config.dspBlockSize), 0.0f);
    m_q.assign(static_cast<std::size_t>(config.dspBlockSize), 0.0f);
    const std::size_t outN = result.outputBlockSize;
    m_left.assign(outN, 0.0f);
    m_right.assign(outN, 0.0f);
    m_stereo.assign(outN * 2, 0.0f);
    const float pole = dcBlockerPole(kDcBlockerCornerHz,
                                     static_cast<double>(config.audioSampleRateHz));
    m_dcBlockL.r = pole;
    m_dcBlockR.r = pole;
    m_dcBlockL.reset();
    m_dcBlockR.reset();
    m_channel->setMode(m_config.mode);
    applyMinimumPhaseForMode();
    m_channel->setFilter(m_config.filterLowHz, m_config.filterHighHz);
    m_channel->setAgc(m_config.agcMode, m_config.maximumAgcGainDb);
    pushSquelchToChannel();
    applyAgcOffLevel();
    applyApf();
    m_nrApplied = m_anfApplied = false;
    applyNoiseReduction();
    applyAutoNotch();
    if (m_shiftHz != 0.0)
        m_channel->setShift(m_shiftHz);
    m_channel->setNotchTuneFrequency(m_notchTuneHz);
    applyFilterTaps(static_cast<int>(m_notches.size()), outgoingFilterTaps);
    std::vector<Notch> pending;
    pending.swap(m_notches);
    for (std::size_t index = 0; index < pending.size(); ++index) {
        const Notch& notch = pending[index];
        addNotch(static_cast<int>(index), notch.centerHz, notch.widthHz, notch.active);
    }
    m_channel->setNotchesEnabled(m_notchesEnabled);
    m_channel->setNoiseBlankerHold(m_audioMuted);
    m_nbAppliedKind.store(result.builtNbKind, std::memory_order_relaxed);
    m_nbAppliedLevel.store(result.builtNbLevel, std::memory_order_relaxed);
    m_nbAppliedFill.store(result.builtNbFill, std::memory_order_relaxed);
    if (m_nbKind != result.builtNbKind || m_nbLevel != result.builtNbLevel
        || m_nbFill != result.builtNbFill)
        setNoiseBlanker(m_nbKind, m_nbLevel, m_nbFill);
    m_adcPeakDbfs.store(std::numeric_limits<float>::quiet_NaN(),
                        std::memory_order_relaxed);
    m_adcPeakAtNs.store(0, std::memory_order_relaxed);
    armMeterSettle();
}

void Hl2RxDsp::armMeterSettle()
{
    m_meterTap.arm(m_config.inputSampleRateHz, m_config.dspBlockSize,
                   kWdspDspSampleRateHz);
}

void Hl2RxDsp::setNoiseBlanker(WdspChannel::NoiseBlanker kind, int level,
                               WdspChannel::NoiseBlankerFill fill)
{
    m_nbKind = kind;
    m_nbLevel = std::clamp(level, 0, 100);
    m_nbFill = fill;
    if (!canPushToChannel())
        return;
    if (!m_channel->setNoiseBlanker(m_nbKind, m_nbLevel, m_nbFill)) {
        qCWarning(lcHl2RxDsp) << "noise blanker kind" << static_cast<int>(m_nbKind)
                         << "level" << m_nbLevel << "fill" << static_cast<int>(m_nbFill)
                         << "refused by the channel; the request is "
                            "held and re-applied on the next configure()";
        return;
    }
    m_nbAppliedKind.store(m_nbKind, std::memory_order_relaxed);
    m_nbAppliedLevel.store(m_nbLevel, std::memory_order_relaxed);
    m_nbAppliedFill.store(m_nbFill, std::memory_order_relaxed);
}

void Hl2RxDsp::setSquelch(bool on, int level, double levelOffsetDb)
{
    m_squelchOn = on;
    m_squelchLevel = std::clamp(level, 0, 100);
    if (std::isfinite(levelOffsetDb)) {
        m_squelchOffsetDb = levelOffsetDb;
    } else {
        qCWarning(lcHl2RxDsp) << "squelch level offset" << levelOffsetDb
                              << "is not finite; keeping" << m_squelchOffsetDb << "dB";
    }
    if (!canPushToChannel())
        return;
    pushSquelchToChannel();
}

void Hl2RxDsp::pushSquelchToChannel()
{
    if (m_channel->setSquelch(m_squelchOn, m_squelchLevel, m_squelchOffsetDb)) {
        m_squelchPending = false;
        return;
    }
    if (!m_squelchPending) {
        qCWarning(lcHl2RxDsp) << "squelch" << (m_squelchOn ? "on" : "off") << "level"
                              << m_squelchLevel << "refused by the channel; retrying "
                                 "on the next IQ block";
    }
    m_squelchPending = true;
}

void Hl2RxDsp::setMode(WdspChannel::Mode mode)
{
    m_config.mode = mode;
    if (canPushToChannel()) {
        m_channel->setMode(mode);
        applyMinimumPhaseForMode();
        applyFilterTaps(static_cast<int>(m_notches.size()));
        applyApf();
        applyNoiseReduction();
        applyAutoNotch();
    }
}

void Hl2RxDsp::setAgcOffLevel(int level)
{
    m_agcOffLevel = std::clamp(level, 0, 100);
    if (canPushToChannel())
        applyAgcOffLevel();
}

void Hl2RxDsp::applyAgcOffLevel()
{
    const double db = agcFixedGainDbForOffLevel(m_agcOffLevel);
    if (!m_channel->setAgcFixedGain(db)) {
        qCWarning(lcHl2RxDsp) << "AGC-off level" << m_agcOffLevel << "(" << db
                              << "dB ) refused by the channel; held and re-applied"
                                 " on the next configure()";
    }
}

void Hl2RxDsp::setApf(bool on, int level, double centerHz)
{
    m_apfOn = on;
    m_apfLevel = std::clamp(level, 0, 100);
    if (std::isfinite(centerHz) && centerHz > 0.0)
        m_apfCenterHz = centerHz;
    if (canPushToChannel())
        applyApf();
}

void Hl2RxDsp::applyApf()
{
    const bool run = apfInCircuit();
    if (!m_channel->setApf(run, m_apfCenterHz, apfBandwidthHzForLevel(m_apfLevel),
                           kApfGain)) {
        qCWarning(lcHl2RxDsp) << "APF" << (run ? "on" : "off") << "at" << m_apfCenterHz
                              << "Hz level" << m_apfLevel
                              << "refused by the channel; held and re-applied on"
                                 " the next configure()";
    }
}

void Hl2RxDsp::setNoiseReduction(bool on, int level)
{
    ++m_nrDeliveries;
    m_nrOn = on;
    m_nrLevel = std::clamp(level, 0, 100);
    if (canPushToChannel()) {
        applyNoiseReduction();
    }
}

void Hl2RxDsp::applyNoiseReduction()
{
    const bool run = noiseReductionInCircuit();
    if (!m_channel->setNoiseReduction(run, m_nrLevel)) {
        qCWarning(lcHl2RxDsp) << "channel NR" << (run ? "on" : "off") << "level" << m_nrLevel
                              << "refused by the channel; held and re-applied on"
                                 " the next configure()";
        return;
    }
    m_nrApplied = run;
}

void Hl2RxDsp::setAutoNotch(bool on, int level)
{
    ++m_anfDeliveries;
    m_anfOn = on;
    m_anfLevel = std::clamp(level, 0, 100);
    if (canPushToChannel()) {
        applyAutoNotch();
    }
}

void Hl2RxDsp::applyAutoNotch()
{
    const bool run = autoNotchInCircuit();
    if (!m_channel->setAutoNotch(run, m_anfLevel)) {
        qCWarning(lcHl2RxDsp) << "channel ANF" << (run ? "on" : "off") << "level" << m_anfLevel
                              << "refused by the channel; held and re-applied on"
                                 " the next configure()";
        return;
    }
    m_anfApplied = run;
}

bool Hl2RxDsp::applyFilterTaps(int notchCount, int hysteresisFromTaps)
{
    const int current = m_channel->config().filterTaps;
    const int basis = hysteresisFromTaps > 0 ? hysteresisFromTaps : current;
    const int wanted = tapsForBlock(rxFilterTapsFor(m_config.mode, m_config.filterLowHz,
                                                    m_config.filterHighHz, notchCount,
                                                    basis),
                                    m_channel->config().dspBlockSize);
    if (wanted == current)
        return true;
    if (m_refuseFilterTapsForTest || !m_channel->setFilterTaps(wanted)) {
        qCWarning(lcHl2RxDsp) << "could not change the RX filter length" << current
                              << "->" << wanted << "taps; it stays at" << current
                              << "until the next mode, filter or notch change";
        return false;
    }
    // The restart flushed WDSP's S-meter average to -400 dB (flush_meter()),
    // so withhold readings while it recovers, as on an install or an unmute.
    armMeterSettle();
    return true;
}

void Hl2RxDsp::applyMinimumPhaseForMode()
{
    const bool wanted = rxMinimumPhaseFor(m_config.mode);
    if (!m_channel->setMinimumPhase(wanted)) {
        qCWarning(lcHl2RxDsp) << "could not switch the RX filter to"
                              << (wanted ? "minimum" : "linear")
                              << "phase for the new mode; receive latency stays"
                                 " as it was until the next mode change or"
                                 " rebuild";
    }
}

void Hl2RxDsp::setFilter(double lowHz, double highHz)
{
    m_config.filterLowHz = lowHz;
    m_config.filterHighHz = highHz;
    if (canPushToChannel()) {
        m_channel->setFilter(lowHz, highHz);
        applyFilterTaps(static_cast<int>(m_notches.size()));
    }
}

void Hl2RxDsp::setAgc(int agcMode, double maximumGainDb)
{
    m_config.agcMode = agcMode;
    m_config.maximumAgcGainDb = maximumGainDb;
    if (canPushToChannel())
        m_channel->setAgc(agcMode, maximumGainDb);
}

void Hl2RxDsp::setAudioMuted(bool muted)
{
    if (m_audioMuted && !muted) {
        armMeterSettle();
        m_unmuteFade.start();
    } else if (muted) {
        m_unmuteFade.cancel();
    }
    m_audioMuted = muted;
    if (m_channel)
        m_channel->setNoiseBlankerHold(muted);
}

void Hl2RxDsp::setSpectrumRateFps(int fps)
{
    m_spectrumIntervalMs = fps > 0 ? (1000 / fps) : 0;
}

void Hl2RxDsp::setSpectrumAverageMs(int ms)
{
    m_spectrumAverageMs = ms > 0 ? ms : 0;
    if (m_spectrum)
        m_spectrum->setAverageTimeMs(static_cast<double>(m_spectrumAverageMs));
}

void Hl2RxDsp::setSpectrumLogAverage(bool on)
{
    m_spectrumLogAverage = on;
    if (m_spectrum)
        m_spectrum->setLogAverage(on);
}

void Hl2RxDsp::dropSpectrumAverage()
{
    if (!m_spectrum)
        return;
    m_spectrum->discardPartialFrame();
    m_spectrum->dropAverage();
}

void Hl2RxDsp::restartSpectrumDc()
{
    if (m_spectrum) {
        m_spectrum->restartDc();
    }
}

void Hl2RxDsp::setSpectrumTransmitting(bool on, int releaseHoldMs)
{
    m_spectrumTransmitting = on;
    if (m_spectrum) {
        m_spectrum->setTransmitting(on, static_cast<double>(releaseHoldMs));
    }
}

void Hl2RxDsp::setShift(double shiftHz)
{
    m_shiftHz = shiftHz;
    if (canPushToChannel())
        m_channel->setShift(shiftHz);
}

void Hl2RxDsp::addNotch(int index, double centerHz, double widthHz, bool active)
{
    widthHz = std::max(widthHz, kMinNotchWidthHz);
    if (index < 0 || index > static_cast<int>(m_notches.size()))
        return;
    if (canPushToChannel() && !applyFilterTaps(static_cast<int>(m_notches.size()) + 1)) {
        qCWarning(lcHl2RxDsp) << "notch at" << centerHz << "Hz not applied: the RX filter"
                              << "could not be lengthened to the" << kRxFilterTaps
                              << "taps its" << widthHz << "Hz width needs";
        return;
    }
    if (canPushToChannel() && !m_channel->addNotch(index, centerHz, widthHz, active))
        return;
    m_notches.insert(m_notches.begin() + index, Notch {centerHz, widthHz, active});
}

void Hl2RxDsp::clearNotches()
{
    for (int index = static_cast<int>(m_notches.size()) - 1; index >= 0; --index) {
        if (canPushToChannel() && !m_channel->removeNotch(index))
            return;
        m_notches.pop_back();
    }
}

void Hl2RxDsp::editNotch(int index, double centerHz, double widthHz, bool active)
{
    widthHz = std::max(widthHz, kMinNotchWidthHz);
    if (index < 0 || index >= static_cast<int>(m_notches.size()))
        return;
    if (canPushToChannel() && !m_channel->editNotch(index, centerHz, widthHz, active))
        return;
    m_notches[static_cast<std::size_t>(index)] = Notch {centerHz, widthHz, active};
}

void Hl2RxDsp::removeNotch(int index)
{
    if (index < 0 || index >= static_cast<int>(m_notches.size()))
        return;
    if (canPushToChannel() && !m_channel->removeNotch(index))
        return;
    m_notches.erase(m_notches.begin() + index);
    if (canPushToChannel())
        applyFilterTaps(static_cast<int>(m_notches.size()));
}

void Hl2RxDsp::setNotchesEnabled(bool on)
{
    m_notchesEnabled = on;
    if (canPushToChannel()) {
        m_channel->setNotchesEnabled(on);
        applyFilterTaps(static_cast<int>(m_notches.size()));
    }
}

int Hl2RxDsp::notchCount() const
{
    return static_cast<int>(m_notches.size());
}

int Hl2RxDsp::rxFilterTapsInForce() const
{
    return m_channel ? m_channel->config().filterTaps : 0;
}

double Hl2RxDsp::minimumNotchWidthInForceHz() const
{
    return m_channel ? m_channel->minimumNotchWidthHz() : 0.0;
}

int Hl2RxDsp::wdspNotchCount() const
{
    return m_channel ? m_channel->notchCount() : 0;
}

void Hl2RxDsp::setNotchTuneFrequency(double tuneHz)
{
    m_notchTuneHz = tuneHz;
    if (canPushToChannel())
        m_channel->setNotchTuneFrequency(tuneHz);
}

bool Hl2RxDsp::processSpectrumBlock(const std::vector<std::complex<float>>& iq,
                                   std::optional<qint64> pacedTimeMs)
{
    if (pacedTimeMs && *pacedTimeMs - m_lastSpectrumMs < m_spectrumIntervalMs) {
        m_spectrum->accumulate(iq);
        return false;
    }
    if (m_spectrum->process(iq, m_bins) <= 0) {
        return false;
    }
    emit spectrumReady(m_bins);
    return true;
}

void Hl2RxDsp::onSequenceGap()
{
    if (!m_spectrum) {
        return;
    }
    if (m_spectrum->reset() > 0) {
        m_spectrumGapDiscards.fetch_add(1, std::memory_order_relaxed);
    }
}

void Hl2RxDsp::processIqBlock(const std::vector<std::complex<float>>& iq)
{
    if (!m_channel)
        return;

    if (m_squelchPending && canPushToChannel())
        pushSquelchToChannel();

    m_conjugated.resize(iq.size());
    for (std::size_t n = 0; n < iq.size(); ++n)
        m_conjugated[n] = std::conj(iq[n]);

    paceSpectrum(m_conjugated, m_spectrumClock);

    if (m_iqTap.load(std::memory_order_relaxed)) {
        if (m_iqTapOut.capacity() < 2 * kIqTapPairs)
            m_iqTapOut.reserve(2 * kIqTapPairs + 2 * m_conjugated.size());
        for (const auto& c : m_conjugated) {
            m_iqTapOut.push_back(c.real());
            m_iqTapOut.push_back(c.imag());
        }
        if (m_iqTapOut.size() >= 2 * kIqTapPairs) {
            emit iqReady(m_iqTapOut);
            m_iqTapOut.clear();
        }
    } else if (!m_iqTapOut.empty()) {
        m_iqTapOut.clear();
    }

    m_iqBuffer.insert(m_iqBuffer.end(), iq.begin(), iq.end());
    const std::size_t block = static_cast<std::size_t>(m_config.dspBlockSize);
    std::size_t consumed = 0;
    while (m_iqBuffer.size() - consumed >= block) {
        // An exchange into an underrun advances WDSP's output ring without
        // consuming it, and later blocks then replay a stale slot (#8057).
        if (!m_config.blockForOutput && !m_channel->outputReady())
            break;
        if (m_audioMuted) {
            std::fill(m_i.begin(), m_i.end(), 0.0f);
            std::fill(m_q.begin(), m_q.end(), 0.0f);
        } else {
            for (std::size_t n = 0; n < block; ++n) {
                m_i[n] = m_iqBuffer[consumed + n].real();
                m_q[n] = m_iqBuffer[consumed + n].imag();
            }
            if (m_unmuteFade.active())
                m_unmuteFade.apply(m_i.data(), m_q.data(), block,
                                   m_config.inputSampleRateHz);
        }
        consumed += block;

        const auto res = m_channel->processIq(m_i, m_q, m_left, m_right);
        const std::uint64_t seen = m_processTally.record(res);
        if (res != WdspChannel::ProcessResult::Ok) {
            if (res != WdspChannel::ProcessResult::Underrun
                && WdspProcessTally::shouldLog(seen)) {
                qCWarning(lcHl2RxDsp)
                    << "WDSP processIq failed:" << WdspProcessTally::name(res)
                    << "- occurrence" << seen
                    << "on WDSP channel" << m_channel->channelId()
                    << "- this block produces no audio";
            }
            continue;
        }

        const std::size_t outN = m_left.size();
        for (std::size_t k = 0; k < outN; ++k) {
            m_stereo[2 * k] = m_dcBlockL.process(m_left[k]);
            m_stereo[2 * k + 1] = m_dcBlockR.process(m_right[k]);
        }
        emit audioReady(m_stereo);
        if (const auto gate = m_gateReporter.feed(
                m_audioMuted ? std::nullopt : m_channel->fmSquelchGateOpen(),
                static_cast<double>(block) / m_config.inputSampleRateHz)) {
            emit squelchGateChanged(*gate);
        }
        if (!m_audioMuted && m_meterTap.tick()) {
            emit meterUpdate(static_cast<float>(
                m_channel->meter(WdspChannel::Meter::SignalAverage)));
        }
        if (!m_audioMuted) {
            const double pk = m_channel->meter(WdspChannel::Meter::AdcPeak);
            if (adcMeterReadingIsReal(pk)) {
                m_adcPeakDbfs.store(static_cast<float>(pk), std::memory_order_relaxed);
                m_adcPeakAtNs.store(steadyNowNs(), std::memory_order_relaxed);
            }
        }
    }

    const std::size_t held = std::max<std::size_t>(
        2 * block, static_cast<std::size_t>(m_config.inputSampleRateHz) * kMaxHeldInputMs / 1000);
    while (m_iqBuffer.size() - consumed > held) {
        consumed += block;
        const quint64 drops = m_heldInputDrops.fetch_add(1, std::memory_order_relaxed) + 1;
        if (WdspProcessTally::shouldLog(drops)) {
            qCWarning(lcHl2RxDsp)
                << "WDSP worker behind by more than" << kMaxHeldInputMs
                << "ms of input on WDSP channel" << m_channel->channelId()
                << "- dropped the oldest block unexchanged, occurrence" << drops;
        }
    }

    if (consumed > 0)
        m_iqBuffer.erase(m_iqBuffer.begin(),
                         m_iqBuffer.begin() + static_cast<std::ptrdiff_t>(consumed));
}

}
