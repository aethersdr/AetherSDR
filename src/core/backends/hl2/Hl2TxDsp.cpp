#include "core/backends/hl2/Hl2TxDsp.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <QDebug>
#include <QTimer>
#include <QLoggingCategory>

// Same category string as Hl2Backend.cpp's lcHl2Tx, so one switch enables the
// modulator and the backend together.
static Q_LOGGING_CATEGORY(lcTxMod, "aether.hl2.tx")

namespace AetherSDR::hl2 {

#if !AETHER_HL2_TX_TXA
namespace {

constexpr double kPi = 3.14159265358979323846;

// Blackman window — ~58 dB sidelobes, which is what sets the achievable
// opposite-sideband suppression.
double blackman(std::size_t n, std::size_t N)
{
    const double x = 2.0 * kPi * static_cast<double>(n) / static_cast<double>(N - 1);
    return 0.42 - 0.5 * std::cos(x) + 0.08 * std::cos(2.0 * x);
}

}  // namespace
#endif

Hl2TxDsp::Hl2TxDsp(QObject* parent) : QObject(parent) {}
Hl2TxDsp::~Hl2TxDsp() = default;

// AETHER_HL2_TX_TXA selects one implementation at compile time; the other is
// not in the binary (#5678). TXA needs only SetTXAMode and SetTXABandpassFreqs
// (applyModeAndFilter()) on top of create_txa's defaults, plus a paced caller.
// The first ~48.7 ms is the create_slews mute ramp and fill.
// Opposite-sideband suppression from unit-test IQ (TXA figures are lower bounds):
//     tone    mode    phasing     TXA
//     150 Hz  DIGU    22.06 dB    >= 180.6 dB
//       1 kHz  USB    87.15 dB    >= 297.2 dB
// EP2 packs signed 16-bit I/Q (ep2WriteTxIq, ~96 dB floor), so the real gain
// is the 150 Hz low edge of DIGU/DIGL (WSJT-X modes).

#if AETHER_HL2_TX_TXA

WdspChannel::Config Hl2TxDsp::modulatorChannelConfig(const Config& config)
{
    // One input block of dspBlockSize audio samples is `upsample` times that
    // at the DSP rate, so the channel consumes exactly one input block per
    // pass (mirror of Hl2RxDsp::configure). configure() has already refused a
    // zero or non-integral rate ratio.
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
    // No delay before the up-ramp on transmit (see kTxMuteDelayUpSec); the
    // 25 ms up-slew, the de-click, keeps WdspChannel::Config's default.
    c.muteDelayUpSec = kTxMuteDelayUpSec;
    // The bandpass: create_txa's length, explicit, and minimum phase in the
    // voice modes. See kTxFilterTaps and txMinimumPhaseFor().
    c.filterTaps = kTxFilterTaps;
    c.minimumPhase = txMinimumPhaseFor(config.mode);
    // blockForOutput = false (the default, and what the figures above were
    // measured at). Setting it true would block the audio I/O thread and make
    // fexchange2's underrun report unreachable; fix underruns by pacing.
    c.blockForOutput = false;

    // Signed, from the mode. See txaPassband().
    const auto [signedLow, signedHigh] =
        txaPassband(config.mode, config.filterLowHz, config.filterHighHz);
    c.filterLowHz = signedLow;
    c.filterHighHz = signedHigh;
    // WdspChannel::open() pushes both, and turns TXA's default-on CTCSS off.
    c.txAmCarrierLevel = config.amCarrierLevel;
    c.txFmDeviationHz = config.fmDeviationHz;
    // The source is not known until an over starts; processAudioBlock decides
    // again for it before the channel runs.
    c.txStages = effectiveTxVoiceStages(config.txStages, config.mode,
                                        TxAudioSource::Microphone);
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
        // Reported to the GUI via Hl2Backend::beginDspSetup's txOk/txErr.
        if (error) {
            *error = err.empty() ? "WDSP transmit channel refused" : err;
        }
        qCWarning(lcTxMod) << "HL2 TXA modulator: channel refused:"
                           << QString::fromStdString(err);
        return false;
    }

    ++m_modulatorGeneration;
    m_ownedStages = c.txStages;
    m_releaseMask = 0;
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
    // Both calls, every time: SetTXAMode does not pick an SSB sideband (the
    // passband sign does), so a mode-only USB->LSB change would stay on USB.
    const auto [lowHz, highHz] =
        txaPassband(m_config.mode, m_config.filterLowHz, m_config.filterHighHz);

    if (!m_channel->setMode(m_config.mode)) {
        qCWarning(lcTxMod) << "HL2 TXA modulator: mode change refused";
    }
    // The phase mode follows the operating mode (txMinimumPhaseFor); a no-op
    // when it already matches.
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
    // HL2 stops supplying audio on unkey. setRunning(false) only schedules a
    // fade/flush, which cannot complete without further processIq calls. A
    // restart cancels that pending fade and would replay the previous over.
    // Discard under the channel's control fence before another context can emit.
    if (!m_channel->discardTransmitData()) {
        m_configured = false;
        qCWarning(lcTxMod) << "HL2 TXA modulator: discard refused; transmit disabled until reconfigured";
    }
    m_modulatorRunning = false;
    // Unkeyed now, with history flushed: the place a change requested during
    // the over takes effect, and where released stages drop their run flags.
    decideTxVoiceStages();
    // The over is over: the strip may run anything again.
    publishRadioHeld(0);
    // Blocks still waiting for their exchange belong to the over that just
    // ended; the next over must not open with them, nor with a stall deadline
    // started in the previous over.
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

    // Started on the first block of an over (reset() is the only transition
    // this stage sees); WDSP's mute envelope ramps up from there.
    if (!m_modulatorRunning) {
        // processAudioBlock decided this over's stages; unchanged is a no-op.
        decideTxVoiceStages();
        if (!m_channel->setRunning(true)) {
            qCWarning(lcTxMod) << "HL2 TXA modulator: start refused; this over "
                                  "will not reach the wire";
            return;
        }
        m_modulatorRunning = true;
    }

    // Queued behind anything still waiting for its exchange, so order is kept
    // whichever path -- this call or the timer -- ends up exchanging it.
    m_exchangePending.insert(m_exchangePending.end(), audio.begin(), audio.end());
    // A caller faster than real time on average shows as queue depth and
    // latency, not faults: warn once per excursion.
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

// How long the head block may wait for the worker before it is dropped, from
// when it reached the head: kExchangeStallSamples, or one block period if
// longer. The worker turns a TXA block round in well under a millisecond, so
// that long without output is a stall (preempted, or held by a control operation).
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
    // Rate-limited, but the first fault is always logged.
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
        // This block is at the head from now, if it was not already.
        if (!m_headWait.isValid()) {
            m_headWait.start();
        }
        // Exchange only once the worker has produced the output this call
        // reads. Earlier it can only underrun, and fexchange2 then advances its
        // read index anyway, so every later block comes from the wrong slot of
        // a two-slot ring. Asked of the worker, not timed: a loaded worker
        // outlasts any fixed spacing.
        if (!channelOutputReady()) {
            if (m_headWait.nsecsElapsed() < stallNs) {
                break;   // the timer below retries
            }
            // Stalled: drop the block, do not exchange it. Both lose its audio;
            // only the exchange puts the ring out of step for the rest of the
            // over. The next block's wait starts now, so a backlog survives.
            ++m_txBlocks;
            ++m_txStallDrops;
            noteFault("worker stalled; dropped unexchanged");
            m_headWait.invalidate();
            off += block;
            continue;
        }
        m_headWait.invalidate();
        // A released stage moves one step toward neutral per block exchanged.
        advanceReleaseRamp();
        // Mono audio in I, zeros in Q: xpanel inselect = 2 zeroes Q (measured).
        const WdspChannel::ProcessResult r =
            m_channel->processIq(std::span<const float>(m_exchangePending.data() + off, block), m_zeroQ,
                                 m_outI, m_outQ);
        ++m_txBlocks;
        if (r != WdspChannel::ProcessResult::Ok) {
            noteFault(r == WdspChannel::ProcessResult::Underrun ? "underrun" : "engine refused");
            // Dropped, not zero-filled: an underrun already slips the output
            // by a whole DSP buffer, so those samples are gone either way.
            off += block;
            continue;
        }
        for (std::size_t k = 0; k < outBlock; ++k) {
            // No conjugation (opposite of the phasing build): the signed
            // passband already gives the HPSDR wire's handedness. Adding -imag()
            // here would put every SSB mode on the wrong sideband.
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
        // Invariant: exchangeDueBlocks() runs only on the I/O thread (from
        // processAudioBlock() and onExchangeTimer()). A QObject belongs to the
        // thread that constructs it, so the timer is created lazily here;
        // created on another thread it would be refused as a child of `this`
        // and never fire.
        m_exchangeTimer = new QTimer(this);
        m_exchangeTimer->setSingleShot(true);
        m_exchangeTimer->setTimerType(Qt::PreciseTimer);
        connect(m_exchangeTimer, &QTimer::timeout, this, &Hl2TxDsp::onExchangeTimer);
    }
    // 1 ms retry: the worker needs well under a millisecond per block, and the
    // burst's first block already queued one block of IQ, so the host FIFO does
    // not run dry while the rest wait.
    if (!m_exchangeTimer->isActive()) {
        m_exchangeTimer->start(1);
    }
}

void Hl2TxDsp::onExchangeTimer()
{
    // The over these blocks belong to may have ended while they waited. reset()
    // clears them on unkey; this covers a grant that lapsed without one.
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

#else   // !AETHER_HL2_TX_TXA — the in-tree phasing modulator, the way back

// A windowed-sinc bandpass and a matching quadrature filter, sharing one delay
// line. Fifty lines, no hidden state, and its correctness is a number
// hl2_txdsp_test measures directly.
bool Hl2TxDsp::buildModulator(std::string* error)
{
    (void)error;
    const double fs = static_cast<double>(m_config.outputSampleRateHz);
    const double lo = m_config.filterLowHz / fs;      // normalised
    const double hi = m_config.filterHighHz / fs;
    const std::size_t N = kTaps;
    const double mid = static_cast<double>(N - 1) / 2.0;

    m_bandpass.assign(N, 0.0f);
    m_hilbert.assign(N, 0.0f);

    for (std::size_t n = 0; n < N; ++n) {
        const double k = static_cast<double>(n) - mid;
        const double w = blackman(n, N);

        // Bandpass = difference of two lowpass sincs.
        double bp;
        if (k == 0.0) {
            bp = 2.0 * (hi - lo);
        } else {
            bp = (std::sin(2.0 * kPi * hi * k) - std::sin(2.0 * kPi * lo * k))
                 / (kPi * k);
        }
        m_bandpass[n] = static_cast<float>(bp * w);

        // Quadrature filter = imaginary part of the SAME analytic bandpass, not
        // a wideband Hilbert (2/(pi*k)): that is all-pass in magnitude, so
        // out-of-band audio reaches Q only and goes out double-sideband
        // (measured: 5 kHz tone vs 2700 Hz filter at +/-5 kHz, 6 dB down). One
        // prototype ha[k] = (exp(j*2*pi*hi*k) - exp(j*2*pi*lo*k)) / (j*2*pi*k)
        // gives I and Q the same passband and group delay.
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
    // The mode is read per block by isLowerSideband() and the passband is baked
    // into the kernels, so a passband change is a rebuild and a mode change is
    // nothing at all. configure()/setFilter() call buildModulator() directly.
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
            // Zero-stuff: only the first sub-sample carries energy. The bandpass
            // below doubles as the anti-imaging filter, and the m_upsample
            // factor restores the amplitude that stuffing divides away.
            const float x = (u == 0) ? in * static_cast<float>(m_upsample) : 0.0f;

            m_hist[m_histPos] = x;

            // One pass over the shared history feeding both filters.
            float bi = 0.0f, bq = 0.0f;
            std::size_t idx = m_histPos;
            for (std::size_t k = 0; k < N; ++k) {
                const float h = m_hist[idx];
                bi += h * m_bandpass[k];
                bq += h * m_hilbert[k];
                idx = (idx == 0) ? N - 1 : idx - 1;
            }
            m_histPos = (m_histPos + 1) % N;

            // bi and bq are the in-phase and quadrature halves of the analytic
            // signal; negating Q mirrors the spectrum, which is the sideband
            // choice.
            const float q = lsb ? -bq : bq;

            // Conjugate for the wire: HPSDR wire order has the opposite
            // handedness to the analytic convention (RX conjugates its spectrum).
            // Without it TX goes out on the wrong sideband, invisibly to our
            // own panadapter. A TXA channel must NOT do this.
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
// Arithmetic cannot starve. Always zero, so a health snapshot reports the same
// field in both builds rather than omitting it in one.
unsigned long long Hl2TxDsp::modulatorFaultBlocks() const noexcept { return 0; }
unsigned long long Hl2TxDsp::modulatorBlocks() const noexcept { return 0; }
unsigned long long Hl2TxDsp::modulatorStallDrops() const noexcept { return 0; }
void Hl2TxDsp::setOutputReadyProbeForTest(std::function<bool(bool)>) {}

#endif  // AETHER_HL2_TX_TXA

bool Hl2TxDsp::configure(const Config& config, std::string* error)
{
    m_configured = false;
    if (config.inputSampleRateHz <= 0 || config.outputSampleRateHz <= 0) {
        if (error) *error = "invalid sample rate";
        return false;
    }
    if (config.outputSampleRateHz % config.inputSampleRateHz != 0) {
        // Zero-stuffing needs an integer ratio, and every rate this backend uses
        // is one. Fail loudly rather than transmit at the wrong pitch.
        if (error) *error = "output rate must be an integer multiple of the input rate";
        return false;
    }
    m_config = config;
    m_upsample = config.outputSampleRateHz / config.inputSampleRateHz;
    m_inBuffer.clear();
    // The TXA build can be refused a channel here (pool of 32 shared with the
    // receivers); m_configured then stays false.
    if (!buildModulator(error)) {
        return false;
    }
    m_configured = true;
    // The new channel opened with the microphone's share; record the owners.
    decideTxVoiceStages();
    return true;
}

void Hl2TxDsp::setMode(WdspChannel::Mode mode)
{
    m_config.mode = mode;
    // In the TXA build this is NOT a no-op and must not become one: the
    // sideband rides on the sign of the passband, so a mode change has to
    // re-push the passband too. applyModeAndFilter() does both.
    applyModeAndFilter();
    // The owner step follows the mode: unkeyed at once; keyed, a closed voice
    // gate stops the radio's stages at once and a start waits for the next over.
    decideTxVoiceStages();
}

WdspChannel::TxVoiceStages Hl2TxDsp::effectiveTxVoiceStages(
    const WdspChannel::TxVoiceStages& requested, WdspChannel::Mode mode,
    TxAudioSource source)
{
    return effectiveTxVoiceStages(requested, mode, source, TxStripFacts::assumedFor(source));
}

WdspChannel::TxVoiceStages Hl2TxDsp::effectiveTxVoiceStages(
    const WdspChannel::TxVoiceStages& requested, WdspChannel::Mode mode,
    TxAudioSource source, const TxStripFacts& strip)
{
    TxProcessingState fresh;
    return hl2TxVoiceOwnerStep(fresh, requested, WdspChannel::TxVoiceStages{}, mode, source,
                               strip, /*overRunning=*/false, AETHER_HL2_TX_TXA != 0)
        .stages;
}

bool Hl2TxDsp::setTxVoiceStages(const WdspChannel::TxVoiceStages& stages)
{
    if (!WdspChannel::txVoiceStagesValid(stages, m_config.outputSampleRateHz)) {
        return false;
    }
#if !AETHER_HL2_TX_TXA
    if (stages.anyEnabled()) {
        return false;
    }
#endif
    m_config.txStages = stages;
    decideTxVoiceStages();
    return true;
}

const WdspChannel::TxVoiceStages* Hl2TxDsp::appliedTxVoiceStages() const noexcept
{
#if AETHER_HL2_TX_TXA
    return m_channel ? &m_channel->config().txStages : nullptr;
#else
    return nullptr;
#endif
}

Hl2TxDsp::TxStageMeterReadings Hl2TxDsp::txStageMeterReadings(
    const WdspChannel::TxVoiceStages& running, const TxMeterReader& read)
{
    using M = WdspChannel::TxMeter;
    TxStageMeterReadings r;
    if (!read) {
        return r;
    }
    // A meter at or below the flushed value has not measured anything yet.
    const auto live = [](double v) {
        return std::isfinite(v) && v > WdspChannel::kTxMeterFlushedDb;
    };
    if (running.eq.enabled) {
        const double v = read(M::EqPeak);
        if (live(v)) {
            r.eqPeakDbfs = static_cast<float>(v);
        }
    }
    if (running.leveler.enabled) {
        // WDSP's TXA_LVLR_GAIN reads negative for a boost (wdsp_tx_stages_test
        // T-LVL-1); published the way round an operator reads a gain.
        const double v = read(M::LevelerGain);
        if (live(v)) {
            r.levelerGainDb = static_cast<float>(-v);
        }
    }
    if (running.cfc.enabled) {
        const double v = read(M::CfcGain);
        if (live(v)) {
            r.cfcGainDb = static_cast<float>(v);
        }
    }
    if (running.compressor.enabled && !running.compressor.bypassed) {
        // WDSP's compressor is a clipper at envelope 1.0 after its gain
        // (compress.c), so what it removes at the peak is how far its input
        // peak, raised by the gain, goes over 0 dBFS. Its input is metered by
        // the last stage meter that runs before it in xtxa (TXA.c: mic, EQ,
        // leveler, CFC, then bp0). COMP_PK is not used: it is the clipped
        // level, and a read between the two meters' updates would mix blocks.
        const M before = running.cfc.enabled     ? M::CfcPeak
                       : running.leveler.enabled ? M::LevelerPeak
                       : running.eq.enabled      ? M::EqPeak
                                                 : M::MicPeak;
        const double in = read(before);
        if (live(in)) {
            const double over = in + running.compressor.gainDb;
            r.compressionDb = static_cast<float>(std::clamp(over, 0.0, 25.0));
        }
    }
    return r;
}

void Hl2TxDsp::publishTxStageMeters()
{
#if AETHER_HL2_TX_TXA
    const WdspChannel::TxVoiceStages* running = appliedTxVoiceStages();
    if (!m_channel || running == nullptr || !running->anyEnabled()) {
        return;
    }
    const WdspChannel* channel = m_channel.get();
    const TxStageMeterReadings r = txStageMeterReadings(
        *running, [channel](WdspChannel::TxMeter m) { return channel->txMeter(m); });
    // A stage's meter is the owner's: one the radio has released (ramping out,
    // stopped or bypassed) is no longer the radio's to report.
    if (r.eqPeakDbfs && m_ownedStages.eq.enabled) {
        emit eqPeak(*r.eqPeakDbfs);
    }
    if (r.levelerGainDb && m_ownedStages.leveler.enabled) {
        emit levelerGain(*r.levelerGainDb);
    }
    if (r.cfcGainDb && m_ownedStages.cfc.enabled) {
        emit cfcGain(*r.cfcGainDb);
    }
    // TX:COMPPEAK has one writer: the radio while it holds compression (the
    // hold bit gates MainWindow's ClientComp poll), the poll otherwise. Held
    // but released (the voice gate closed mid-over) the compressor is bypassed
    // and compresses nothing: 0. The strip ran it: not held, not written here.
    if ((m_radioHeld & txFunctionBit(TxVoiceFunction::Compressor)) != 0) {
        if (!m_ownedStages.compressor.enabled) {
            emit compression(0.0f);
        } else if (r.compressionDb) {
            emit compression(*r.compressionDb);
        }
    }
#endif
}

void Hl2TxDsp::decideTxVoiceStages()
{
#if AETHER_HL2_TX_TXA
    // reset() below re-enters through resetModulatorState(); the guard makes
    // that a no-op, and this call then applies the step to the stopped channel.
    if (!m_channel || m_deciding) {
        return;
    }
    m_deciding = true;
    const WdspChannel::TxVoiceStages before = m_ownedStages;
    // The latch is the transmission's, not the channel's: a source change
    // inside one transmission starts and raises nothing (txProcessingStep).
    const Hl2TxVoiceOwnerStep step = hl2TxVoiceOwnerStep(
        m_txOwners, m_config.txStages, before, m_config.mode,
        m_lastSource, m_lastStrip, m_overLatched, true);
    m_txVoiceDecision = step.decision;
    if (!m_modulatorRunning) {
        // Nothing streaming: run flags follow the owners; nothing is releasing.
        m_releaseMask = 0;
        m_compressorBypassed = false;
    } else {
        // Mid-over release (Hl2TxVoiceOwners.h): the rotator and EQ stop by
        // their flags (m_ownedStages has them off), the compressor is bypassed
        // and the leveler and CFC ramp to neutral. All of it reaches the
        // channel below, before this block is processed.
        if ((step.releasedMidOver & txFunctionBit(TxVoiceFunction::Compressor)) != 0) {
            m_compressorBypassed = true;
            m_releaseBase.compressor = before.compressor;
        }
        for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
            const auto f = static_cast<TxVoiceFunction>(i);
            if ((step.releasedMidOver & txFunctionBit(f)) == 0 || !txStageRampsOnRelease(f)) {
                continue;
            }
            m_releaseMask = static_cast<std::uint8_t>(m_releaseMask | txFunctionBit(f));
            m_releaseStep[i] = 0;
            switch (f) {
            case TxVoiceFunction::Leveler:    m_releaseBase.leveler = before.leveler; break;
            case TxVoiceFunction::Cfc:        m_releaseBase.cfc = before.cfc; break;
            default: break;
            }
        }
    }
    m_ownedStages = step.stages;
    pushChannelTxVoiceStages();
    m_deciding = false;
#endif
}

#if AETHER_HL2_TX_TXA
WdspChannel::TxVoiceStages Hl2TxDsp::channelTxVoiceStages() const
{
    WdspChannel::TxVoiceStages out = m_ownedStages;
    if (m_compressorBypassed) {
        out.compressor = m_releaseBase.compressor;
        out.compressor.cessb = false;
        out.compressor.bypassed = true;
    }
    if (m_releaseMask == 0) {
        return out;
    }
    const int blocks = std::max(0, m_config.txStageReleaseRampBlocks);
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        const auto f = static_cast<TxVoiceFunction>(i);
        const std::uint8_t bit = txFunctionBit(f);
        if ((m_releaseMask & bit) == 0) {
            continue;
        }
        const double fraction = blocks == 0 ? 1.0
            : static_cast<double>(m_releaseStep[i]) / static_cast<double>(blocks);
        const WdspChannel::TxVoiceStages ramped = hl2TxNeutralised(m_releaseBase, bit, fraction);
        switch (f) {
        case TxVoiceFunction::Leveler:    out.leveler = ramped.leveler; break;
        case TxVoiceFunction::Cfc:        out.cfc = ramped.cfc; break;
        default: break;
        }
    }
    return out;
}

void Hl2TxDsp::pushChannelTxVoiceStages()
{
    m_stagePushRefused = false;
    if (m_channel && !m_channel->setTxVoiceStages(channelTxVoiceStages())) {
        m_stagePushRefused = true;
        ++m_txStageFailures;
        qCWarning(lcTxMod) << "HL2 TXA modulator: voice-stage change refused;"
                              " the channel keeps its previous stages";
    }
}
#endif

void Hl2TxDsp::advanceReleaseRamp()
{
#if AETHER_HL2_TX_TXA
    const int blocks = std::max(0, m_config.txStageReleaseRampBlocks);
    bool moved = false;
    for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
        if ((m_releaseMask >> i & 1u) != 0 && m_releaseStep[i] < blocks) {
            ++m_releaseStep[i];
            moved = true;
        }
    }
    // Also retries a push the channel refused (a racing control operation),
    // so a stop or bypass is in place before this exchange if it can be.
    // Nothing is built or compared otherwise: no allocation per block.
    if (moved || m_stagePushRefused) {
        pushChannelTxVoiceStages();
    }
#endif
}

void Hl2TxDsp::publishRadioHeld(std::uint8_t mask)
{
    if (mask != m_radioHeld) {
        m_radioHeld = mask;
        emit radioHeldFunctionsChanged(mask);
    }
}

const WdspChannel::TxVoiceStages* Hl2TxDsp::radioOwnedTxVoiceStages() const noexcept
{
#if AETHER_HL2_TX_TXA
    return m_channel ? &m_ownedStages : nullptr;
#else
    return nullptr;
#endif
}

void Hl2TxDsp::setFilter(double lowHz, double highHz)
{
    m_config.filterLowHz = lowHz;
    m_config.filterHighHz = highHz;
#if AETHER_HL2_TX_TXA
    // A control call on the open channel, not a rebuild (that would be FFTW
    // planning on the I/O thread). A running channel keeps producing across
    // it, and an inverted pair is refused.
    applyModeAndFilter();
#else
    buildModulator(nullptr);
#endif
}

void Hl2TxDsp::setMicGain(double linear)
{
    m_micGain = linear < 0.0 ? 0.0 : linear;
    // Echo what was actually stored, not the argument — the clamp above is
    // exactly the sort of thing a readout needs to see rather than assume.
    emit micGainChanged(m_micGain);
}

double Hl2TxDsp::alcGainDb() const noexcept
{
    return 20.0 * std::log10(std::max(1e-9, m_alc.gain()));
}

void Hl2TxDsp::reset()
{
    // The transmission ends here: the next block's decision is an over start.
    m_overLatched = false;
    // A new transmission starts from unity. It does not TRANSMIT at unity: the
    // first sample that needs reduction has it, with no attack constant.
    m_alc.reset();
    m_inBuffer.clear();
    m_filterInPeak = m_filterOutPeak = 0.0f;
    m_filterWindowSamples = 0;
    m_filterWindowFaultMark = modulatorFaultBlocks();
    m_filterWindowStagesRan = false;
    m_filterPrevWindowStagesRan = false;
    // Re-arm the mid-buffer source-change warning for the next transmission.
    m_sourceChangeWarned = false;
    // The modulator's own state, per build. In the phasing build this is the
    // delay line; in the TXA build it deliberately does NOT rebuild the
    // channel. See resetModulatorState().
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
    // TXASetupBPFilters runs bp0 on these edges before the modulator, so they
    // are an audio low-pass and must straddle zero. See the header.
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
    processAudioBlock(mono, source, context, TxStripFacts::assumedFor(source));
}

void Hl2TxDsp::processAudioBlock(const std::vector<float>& mono,
                                 TxAudioSource source,
                                 const TxCoordinator::Context& context,
                                 const TxStripFacts& strip)
{
    if (!context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_txContext.sameContext(context)) {
        reset();
        m_txContext = context;
    }
    // Readiness is independent of the selected modulator.
    if (!m_configured || mono.empty())
        return;

    // Residue carried from the previous call is not this block's to level:
    // micGain below follows THIS block's source, and EngineGenerated bypasses
    // m_micGain (up to 40 dB apart). AudioEngine should never interleave
    // sources in one transmission (startWsprPump sets DAX TX mode; feedDaxTxAudio
    // returns while the beacon is active), but if it does, the residue
    // (<= dspBlockSize-1 samples, ~11 ms) is dropped rather than mislevelled.
    if (source != m_lastSource && !m_inBuffer.empty()) {
        // Once per transmission, not once per block: this runs on the DSP
        // worker, and a sustained interleave would alternate every block.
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
    // This block's own owner decision, before any of it is modulated. A source
    // change mid-over that changes the stages resets the modulator here.
    m_lastStrip = strip;
    decideTxVoiceStages();
    if (!m_configured) {
        return;
    }
    // From here to reset() the transmission's stages are latched.
    m_overLatched = true;
    // Keyed audio is flowing: what the radio owns now, it holds to the end of
    // the over, and the strip skips it until then (sticky within the over).
    {
        std::uint8_t owned = 0;
        for (std::size_t i = 0; i < kTxVoiceFunctionCount; ++i) {
            if (m_txVoiceDecision[i].owner == TxFunctionOwner::Radio) {
                owned = static_cast<std::uint8_t>(owned | (1u << i));
            }
        }
        // A function the strip ran on this block is the strip's from now on
        // (the radio's was released, or never ran): it must not be held.
        const std::uint8_t stripRan = strip.passesStrip ? strip.ranMask : 0;
        publishRadioHeld(static_cast<std::uint8_t>((m_radioHeld | owned) & ~stripRan));
    }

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
    // ALC, protection only: peak tracking, no attack constant, smoothed
    // release, unity ceiling on every path, then a hard limit below full scale.
    // No makeup gain and no hold: the operator's mic gain (+40 dB,
    // Hl2TxLevelPolicy.h) closes the speech gap, as WDSP's create_txa runs
    // `alc` at max_gain 1.0 with `leveler` off. Below alcTargetPeak output is
    // proportional to input. micGain (not applied to EngineGenerated) is chosen
    // once per block so the ALC measures what the modulator receives.
    const double micGain =
        (source == TxAudioSource::EngineGenerated) ? 1.0 : m_micGain;

    // One decision per call, applied as a path inside it (Hl2TxAlc.h) so a
    // moving gain does not step at the block rate (#5912).
    Hl2TxAlc::Settings alc;
    alc.enabled = m_config.alcEnabled;
    alc.targetPeak = m_config.alcTargetPeak;
    alc.releaseSec = m_config.alcReleaseSec;
    alc.sampleRateHz = static_cast<double>(m_config.inputSampleRateHz);
    const Hl2TxAlc::Levels levels = m_alc.process(
        std::span<const float>(m_inBuffer.data(), consumed), micGain, alc,
        std::span<float>(m_levelled.data(), consumed));
    // Mic peak is pre-ALC: a post-ALC meter would sit at the target. ALC
    // effort is reported separately (TX:ALCGAIN).
    const float peak = levels.micPeak;
    const float postAlcPeak = levels.postPeak;
    // Published unconditionally (even a flat 0 dB) so TX:ALCGAIN never looks
    // stuck. TX:ALC is the post-ALC level, from alcPeak below.
    emit alcGain(static_cast<float>(alcGainDb()));

    // Everything above is the level chain (mic gain, ALC, hard clamp, meters),
    // shared by both builds; the modulator below is the only thing
    // AETHER_HL2_TX_TXA selects.
    modulate(std::span<const float>(m_levelled.data(), consumed));

    m_inBuffer.erase(m_inBuffer.begin(),
                     m_inBuffer.begin() + static_cast<std::ptrdiff_t>(consumed));

    if (!m_iq.empty()) {
        noteFilterOutput(m_iq);
        emit iqReady(m_iq, context);
    }
    // PRE-modulation level: this is what a mic-gain control acts on, so it is
    // the number that tells an operator whether they are overdriving.
    emit micPeak(peak > 0.0f ? 20.0f * std::log10(peak) : -140.0f);
    // POST-ALC audio peak, before the modulator: it sits at the ALC target while
    // the ALC reduces. The envelope of the modulated IQ is not measured here.
    emit alcPeak(postAlcPeak > 0.0f ? 20.0f * std::log10(postAlcPeak) : -140.0f);
    // The radio's own stages, beside the levels above (condition 3 of #7524).
    publishTxStageMeters();

    // TX filter taps, once per ~100 ms of input. TXA's output lags its input
    // by a few blocks, so a per-block pair would read a loss at every key-down;
    // a held window keeps that lag inside one report.
    m_filterInPeak = std::max(m_filterInPeak, postAlcPeak);
    // Any block of the window: a stage released mid-over (EQ, rotator) stops
    // inside a window, and the part before it must not read as a filter loss.
    if (const WdspChannel::TxVoiceStages* now = appliedTxVoiceStages(); now && now->anyEnabled()) {
        m_filterWindowStagesRan = true;
    }
    m_filterWindowSamples += consumed;
    if (m_filterWindowSamples
        >= static_cast<std::size_t>(m_config.inputSampleRateHz / 10)) {
        // A window with a dropped block has audio in and no IQ out for it: a
        // stalled or underrunning worker, not a filter. Publish nothing then,
        // so the card cannot name the passband for a loss it did not measure.
        const unsigned long long faults = modulatorFaultBlocks();
        // TXA's output lags its input by a few blocks, so the window after one
        // in which a stage ran still carries its output: skipped too.
        const bool stagesRan = m_filterWindowStagesRan || m_filterPrevWindowStagesRan;
        m_filterPrevWindowStagesRan = m_filterWindowStagesRan;
        if (faults == m_filterWindowFaultMark && !stagesRan) {
            const auto db = [](float v) { return v > 0.0f ? 20.0f * std::log10(v) : -140.0f; };
            emit filterLevels(db(m_filterInPeak), db(m_filterOutPeak));
        }
        m_filterInPeak = m_filterOutPeak = 0.0f;
        m_filterWindowSamples = 0;
        m_filterWindowFaultMark = faults;
        m_filterWindowStagesRan = false;
    }
}

void Hl2TxDsp::noteFilterOutput(const std::vector<std::complex<float>>& iq)
{
    for (const auto& v : iq)
        m_filterOutPeak = std::max(m_filterOutPeak, std::abs(v));
}

}  // namespace AetherSDR::hl2
