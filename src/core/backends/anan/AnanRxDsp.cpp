#include "core/backends/anan/AnanRxDsp.h"

#include <QDebug>
#include <QLoggingCategory>
#include <QMetaType>

#include <algorithm>
#include <cmath>
#include <cstdint>

Q_LOGGING_CATEGORY(lcAnanRxDsp, "aether.anan.rxdsp")

namespace AetherSDR::anan {

AnanRxDsp::AnanRxDsp(QObject* parent) : QObject(parent)
{
    qRegisterMetaType<std::vector<float>>("std::vector<float>");
    qRegisterMetaType<WdspChannel::Mode>("WdspChannel::Mode");
}

AnanRxDsp::~AnanRxDsp()
{
    if (m_channel && !m_channel->setRunning(false)) {
        qCWarning(lcAnanRxDsp)
            << "could not stop the WDSP channel before destroying it: a "
               "processIq callback was in flight. Teardown will pay WDSP's "
               "100 ms stop-and-flush timeout.";
    }
}

bool AnanRxDsp::configure(const Config& config, std::string* error)
{
    if (config.inputSampleRateHz <= 0 || config.audioSampleRateHz <= 0
        || config.dspBlockSize <= 0) {
        if (error) {
            *error = "AnanRxDsp: input/audio sample rate and DSP block size "
                     "must all be positive";
        }
        return false;
    }

    m_config = config;
    RebuildResult result = buildChannel(config);
    if (!result.channel || !result.analyzer) {
        if (error)
            *error = result.error;
        return false;
    }
    installChannel(std::move(result));
    return true;
}

AnanRxDsp::RebuildResult AnanRxDsp::buildChannel(const Config& config)
{
    RebuildResult result;

    if (config.inputSampleRateHz <= 0 || config.audioSampleRateHz <= 0
        || config.dspBlockSize <= 0) {
        result.error = "AnanRxDsp: input/audio sample rate and DSP block size "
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
    wc.agcFixedGainDb = config.agcFixedGainDb;
    wc.blockForOutput = config.blockForOutput;
    wc.noiseBlanker = config.noiseBlanker;
    wc.noiseBlankerLevel = config.noiseBlankerLevel;
    wc.noiseBlankerFill = config.noiseBlankerFill;
    wc.fmLimiter = true;
    wc.fmRxPanelGain = kFmRxPanelGain;
    wc.rxPanelMono = true;

    auto channel = WdspChannel::create(wc, &result.error);
    if (!channel)
        return result;
    AnanPanAnalyzer::Settings as;
    as.sampleRateHz = config.inputSampleRateHz;
    as.numPoints = config.panPoints;
    as.framesPerSecond = config.spectrumFps;
    as.averageTimeMs = config.spectrumAverageMs;
    as.logAverage = config.spectrumLogAverage;
    auto analyzer = AnanPanAnalyzer::create(channel->channelId(), as, &result.error);
    if (!analyzer)
        return result;
    result.outputBlockSize = channel->outputBlockSize();
    result.inputSampleRateHz = config.inputSampleRateHz;
    result.channel = std::move(channel);
    result.analyzer = std::move(analyzer);
    return result;
}

void AnanRxDsp::beginInitialBuild(const Config& config)
{
    m_config = config;
    m_rebuildInFlight = true;
}

void AnanRxDsp::beginRebuild()
{
    m_rebuildInFlight = true;
}

bool AnanRxDsp::installRebuiltChannel(RebuildResult result)
{
    m_rebuildInFlight = false;
    if (!result.channel || !result.analyzer)
        return false;
    installChannel(std::move(result));
    return true;
}

void AnanRxDsp::installChannel(RebuildResult result)
{
    m_config.inputSampleRateHz = result.inputSampleRateHz;

    m_iqBuffer.clear();
    m_i.assign(static_cast<std::size_t>(m_config.dspBlockSize), 0.0f);
    m_q.assign(static_cast<std::size_t>(m_config.dspBlockSize), 0.0f);
    m_left.assign(result.outputBlockSize, 0.0f);
    m_right.assign(result.outputBlockSize, 0.0f);
    m_stereo.assign(result.outputBlockSize * 2, 0.0f);
    const float pole = dcBlockerPole(kDcBlockerCornerHz,
                                     static_cast<double>(m_config.audioSampleRateHz));
    m_dcBlockL.r = pole;
    m_dcBlockR.r = pole;
    if (!m_pcmProducer.start(PcmPurpose::Speaker, -1,
                             {m_config.audioSampleRateHz, PcmLayout::Stereo})) {
        qWarning() << "AnanRxDsp: no PCM producer for audio rate"
                   << m_config.audioSampleRateHz
                   << "Hz - RX audio will be silent on this channel";
    }
    m_dcBlockL.reset();
    m_dcBlockR.reset();

    armMeterSettle();

    result.channel->setMode(m_config.mode);
    result.channel->setFilter(m_config.filterLowHz, m_config.filterHighHz);
    result.channel->setAgcFixedGain(m_config.agcFixedGainDb);
    result.channel->setAgc(m_config.agcMode, m_config.maximumAgcGainDb);
    if (m_shiftHz != 0.0)
        result.channel->setShift(m_shiftHz);
    if (!result.channel->setNoiseBlanker(m_config.noiseBlanker,
                                         m_config.noiseBlankerLevel,
                                         m_config.noiseBlankerFill)) {
        qCWarning(lcAnanRxDsp) << "noise blanker refused by the rebuilt channel";
    }
    if (!result.channel->setNoiseReduction(m_config.noiseReduction,
                                           m_config.noiseReductionLevel)) {
        qCWarning(lcAnanRxDsp) << "noise reduction refused by the rebuilt channel";
    }
    result.channel->setNoiseBlankerHold(m_audioMuted);

    if (m_channel && !m_channel->setRunning(false)) {
        qCWarning(lcAnanRxDsp)
            << "could not stop the outgoing WDSP channel before the swap: a "
               "processIq callback was in flight. The rebuild will pay WDSP's "
               "100 ms stop-and-flush timeout.";
    }
    result.analyzer->setFramesPerSecond(m_config.spectrumFps);
    result.analyzer->setNumPoints(m_config.panPoints);
    result.analyzer->setAverageTimeMs(m_config.spectrumAverageMs);
    result.analyzer->setLogAverage(m_config.spectrumLogAverage);
    m_analyzer = std::move(result.analyzer);
    m_channel = std::move(result.channel);
    publishNoiseBlankerState();
}

void AnanRxDsp::setMode(WdspChannel::Mode mode)
{
    m_config.mode = mode;
    if (m_channel && !m_rebuildInFlight)
        m_channel->setMode(mode);
}

void AnanRxDsp::setFilter(double lowHz, double highHz)
{
    m_config.filterLowHz = lowHz;
    m_config.filterHighHz = highHz;
    if (m_channel && !m_rebuildInFlight)
        m_channel->setFilter(lowHz, highHz);
}

void AnanRxDsp::setAgc(int agcMode, double maximumGainDb)
{
    m_config.agcMode = agcMode;
    m_config.maximumAgcGainDb = maximumGainDb;
    if (m_channel && !m_rebuildInFlight)
        m_channel->setAgc(agcMode, maximumGainDb);
}

void AnanRxDsp::setAgcFixedGain(double fixedGainDb)
{
    m_config.agcFixedGainDb = fixedGainDb;
    if (m_channel && !m_rebuildInFlight)
        m_channel->setAgcFixedGain(fixedGainDb);
}

void AnanRxDsp::setAudioMuted(bool muted)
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

void AnanRxDsp::setNoiseBlanker(WdspChannel::NoiseBlanker kind, int level,
                                WdspChannel::NoiseBlankerFill fill)
{
    m_config.noiseBlanker = kind;
    m_config.noiseBlankerLevel = std::clamp(level, 0, 100);
    m_config.noiseBlankerFill = fill;
    if (!m_channel || m_rebuildInFlight)
        return;
    if (!m_channel->setNoiseBlanker(m_config.noiseBlanker,
                                    m_config.noiseBlankerLevel,
                                    m_config.noiseBlankerFill)) {
        qCWarning(lcAnanRxDsp) << "noise blanker kind" << static_cast<int>(kind)
                               << "level" << m_config.noiseBlankerLevel
                               << "fill" << static_cast<int>(fill)
                               << "refused by the channel";
    }
    publishNoiseBlankerState();
}

void AnanRxDsp::publishNoiseBlankerState()
{
    const int state = m_channel
        ? m_channel->config().noiseBlankerLevel
              + kNbLevelStride * static_cast<int>(m_channel->noiseBlankerKind())
              + kNbLevelStride * kNbKindStride
                    * static_cast<int>(m_channel->noiseBlankerFill())
        : -1;
    m_nbAppliedState.store(state, std::memory_order_relaxed);
}

void AnanRxDsp::setSpectrumRateFps(int fps)
{
    m_spectrumIntervalMs = fps > 0 ? (1000 / fps) : 0;
    if (fps > 0) {
        m_config.spectrumFps = fps;
        if (m_analyzer && !m_rebuildInFlight)
            m_analyzer->setFramesPerSecond(fps);
    }
}

void AnanRxDsp::setSpectrumAverageMs(int ms)
{
    if (ms < 0)
        return;
    m_config.spectrumAverageMs = ms;
    if (m_analyzer && !m_rebuildInFlight)
        m_analyzer->setAverageTimeMs(ms);
}

void AnanRxDsp::setPanPoints(int points)
{
    if (points < 2)
        return;
    m_config.panPoints = std::min(points, AnanPanAnalyzer::kMaxPoints);
    if (m_analyzer && !m_rebuildInFlight)
        m_analyzer->setNumPoints(m_config.panPoints);
}

void AnanRxDsp::setSpectrumLogAverage(bool on)
{
    m_config.spectrumLogAverage = on;
    if (m_analyzer && !m_rebuildInFlight)
        m_analyzer->setLogAverage(on);
}

void AnanRxDsp::setDroopCorrectionTable(int rateKsps, const std::vector<float>& table)
{
    if (table.size() != kDroopCorrectionFftSize)
        return;
    bool valid = false;
    for (const int r : kDdc0RatesKsps)
        valid |= (r == rateKsps);
    if (!valid)
        return;
    DroopCorrectionTable t;
    std::copy(table.begin(), table.end(), t.begin());
    m_droopTables[rateKsps] = t;
}

void AnanRxDsp::setDroopCorrectionBypassed(bool bypassed)
{
    m_droopBypassed = bypassed;
}

void AnanRxDsp::clearDroopCorrectionTables()
{
    m_droopTables.clear();
}

const DroopCorrectionTable& AnanRxDsp::droopTableForRate(int rateKsps) const noexcept
{
    if (m_droopBypassed)
        return kDroopCorrectionZero;
    const auto it = m_droopTables.constFind(rateKsps);
    return it != m_droopTables.constEnd() ? it.value() : kDroopCorrectionZero;
}

void AnanRxDsp::setNoiseReduction(bool enabled, int level)
{
    m_config.noiseReduction = enabled;
    m_config.noiseReductionLevel = std::clamp(level, 0, 100);
    if (!m_channel || m_rebuildInFlight)
        return;
    if (!m_channel->setNoiseReduction(m_config.noiseReduction, m_config.noiseReductionLevel)) {
        qCWarning(lcAnanRxDsp) << "noise reduction" << enabled << "level"
                               << m_config.noiseReductionLevel << "refused by the channel";
    }
}

void AnanRxDsp::setShift(double shiftHz)
{
    m_shiftHz = shiftHz;
    if (m_channel && !m_rebuildInFlight)
        m_channel->setShift(shiftHz);
}

bool AnanRxDsp::spectrumFrameDue()
{
    if (m_spectrumIntervalMs <= 0)
        return true;
    if (!m_spectrumClock.isValid()) {
        m_spectrumClock.start();
        m_lastSpectrumMs = 0;
        return true;
    }
    return (m_spectrumClock.elapsed() - m_lastSpectrumMs) >= m_spectrumIntervalMs;
}

void AnanRxDsp::onSequenceGap()
{
    if (!m_analyzer) {
        return;
    }
    if (m_analyzer->dropStagedPartial() > 0) {
        m_spectrumGapDiscards.fetch_add(1, std::memory_order_relaxed);
    }
}

void AnanRxDsp::processIqBlock(const std::vector<std::complex<float>>& iq)
{
    if (!m_channel)
        return;

    m_analyzer->feed(iq);
    if (spectrumFrameDue() && m_analyzer->takeFrame(m_bins)) {
        const DroopCorrectionTable& droopTable =
            droopTableForRate(m_config.inputSampleRateHz / 1000);
        applyDroopCorrectionDbResampled(m_bins, droopTable);
        if (&droopTable != &kDroopCorrectionZero)
            applyEdgeFade(m_bins);
        emit spectrumReady(m_bins);
        m_lastSpectrumMs = m_spectrumClock.elapsed();
    }

    m_iqBuffer.insert(m_iqBuffer.end(), iq.begin(), iq.end());
    const std::size_t block = static_cast<std::size_t>(m_config.dspBlockSize);
    std::size_t consumed = 0;
    while (m_iqBuffer.size() - consumed >= block) {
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
                qCWarning(lcAnanRxDsp)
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
        QVector<float> samples(m_stereo.begin(), m_stereo.end());
        if (const auto frame = m_pcmProducer.produce(std::move(samples))) {
            emit pcmReady(*frame);
            emit audioReady(m_stereo);
        }
        if (!m_audioMuted && m_meterTap.tick()) {
            emit meterUpdate(static_cast<float>(
                m_channel->meter(WdspChannel::Meter::SignalAverage)));
        }
    }

    if (consumed > 0)
        m_iqBuffer.erase(m_iqBuffer.begin(),
                         m_iqBuffer.begin() + static_cast<std::ptrdiff_t>(consumed));
}

}
