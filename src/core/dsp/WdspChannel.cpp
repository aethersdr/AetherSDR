#include "core/dsp/WdspChannel.h"
#include "core/dsp/FftwPlannerLock.h"

#include <aether_wdsp.h>
#include <fftw3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

// Only ever used to make the wisdom cache's temp filename unique per process.
long long currentProcessId()
{
#ifdef _WIN32
    return static_cast<long long>(_getpid());
#else
    return static_cast<long long>(::getpid());
#endif
}

constexpr int kWdspChannelCount = 32;
constexpr int kRxChannelType = 0;
constexpr int kTxChannelType = 1;

// The prepared-WBFM geometry. validateConfig() refuses a wbfmReceive Config
// with any other, so open() hands exactly these to WDSP, and
// openWithExchangeDepthForTest() builds its call from the same constants.
constexpr int kWbfmInputSampleRate = 384000;
constexpr int kWbfmDspSampleRate = 192000;
constexpr int kWbfmOutputSampleRate = 48000;
constexpr std::size_t kWbfmInputBlockSize = 2048;
constexpr std::size_t kWbfmDspBlockSize = 1024;
// OpenChannelWithExchangeDepth's contract (aether_wdsp.h): depth 2..8, and
// channel.c refuses anything else before touching the channel.
constexpr int kMinExchangeDepth = 2;
constexpr int kMaxExchangeDepth = 8;
// Seven exchanges can emerge from one approved 8192-sample RTL callback.
// Depth 8 prepares seven output credits plus the existing worker stage:
// 2048 frames / 42.667 ms exchange-stage delay, 32 ms more than depth 2.
// It does not cover arbitrary starvation; every non-OK still withdraws.
constexpr int kPreparedWbfmExchangeDepth = 8;
static_assert(kPreparedWbfmExchangeDepth >= kMinExchangeDepth
              && kPreparedWbfmExchangeDepth <= kMaxExchangeDepth);

std::mutex g_channelMutex;
// Binds the single FFTW planner lock (FftwPlannerLock.h), shared with
// SpectralNR, Hl2Spectrum and AnanPanAnalyzer (#5895). Safe at dynamic init only
// because fftwPlannerMutex() is a function-local static and no WdspChannel
// entry point runs from a static constructor. Every WDSP control call here
// also takes it (RXASetNC/RXASetMP re-plan).
std::mutex& g_setupMutex = AetherSDR::fftwPlannerMutex();
// apfshadow.c's `selection`: 0 double-pole, 1 matched, 2 gaussian, 3 bi-quad.
constexpr int kApfSelectionDoublePole = 0;
std::array<bool, kWdspChannelCount> g_channelsInUse {};

// The variable's value; empty when it is unset. MSVC deprecates getenv in
// favor of _dupenv_s.
std::string envValue(const char* name)
{
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr)
        return {};
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

// WDSP plans FFTs with FFTW_PATIENT (~220 planner calls over 11 distinct
// kind/size pairs per RX open, ~a minute cold). Wisdom is global, so prime it
// from a persisted cache; the first run measures and caches. Called under
// g_setupMutex. Uses FFTW's portable wisdom API (WDSPwisdom() is Windows-only).
std::string wisdomPath()
{
    namespace fs = std::filesystem;
    fs::path dir;
    // Test-only override (never set by the app): points the cache at a
    // build-local dir so tests can't touch the operator's cache while keeping their
    // own persistent one. tests/TestWdspWisdomIsolation.cpp sets it before main()
    // so it also holds for test binaries run directly.
    if (const std::string override = envValue("AETHER_WDSP_WISDOM_DIR"); !override.empty()) {
        dir = override;
        std::error_code overrideEc;
        fs::create_directories(dir, overrideEc);   // best-effort
        return (dir / "wdsp-fftw-wisdom").string();
    }
#ifdef _WIN32
    dir = envValue("LOCALAPPDATA");
#else
    if (const std::string xdg = envValue("XDG_CACHE_HOME"); !xdg.empty()) dir = xdg;
    else if (const std::string home = envValue("HOME"); !home.empty()) dir = fs::path(home) / ".cache";
#endif
    if (dir.empty()) {
        std::error_code ec;
        dir = fs::temp_directory_path(ec);
    }
    dir /= "aethersdr";
    std::error_code ec;
    fs::create_directories(dir, ec);   // best-effort
    return (dir / "wdsp-fftw-wisdom").string();
}

// Test/CI only: AETHER_WDSP_FFTW_TIMELIMIT=<seconds> caps FFTW's per-plan
// measuring time via its global setting (cold FFTW_PATIENT planning costs
// 20-190 s per process). Per plan, not total; FFTW can't interrupt one
// measurement. Unset is the shipping path. A bounded process never writes the
// wisdom cache (see open()), since rushed plans would reach the operator's
// radio; that's why this is one knob.
double plannerTimeLimitSeconds()
{
    static const double limit = [] {
        const std::string value = envValue("AETHER_WDSP_FFTW_TIMELIMIT");
        if (value.empty())
            return -1.0;
        const char* raw = value.c_str();
        char* end = nullptr;
        const double parsed = std::strtod(raw, &end);
        // A malformed value is ignored rather than treated as 0: silently
        // rushing every plan because someone typed "yes" would be a very
        // quiet way to ship bad plans.
        if (end == raw || !std::isfinite(parsed) || parsed < 0.0)
            return -1.0;
        return parsed;
    }();
    return limit;
}

// True when this process is running with a bounded planner, i.e. its measured
// plans are not good enough to publish to the shared cache.
bool plannerIsBounded()
{
    return plannerTimeLimitSeconds() >= 0.0;
}

void loadWisdomOnce()
{
    static std::once_flag flag;
    std::call_once(flag, [] {
        // Before the first plan, so it governs every one of them. FFTW's
        // default is FFTW_NO_TIMELIMIT and we only ever move off it here.
        if (plannerIsBounded())
            fftw_set_timelimit(plannerTimeLimitSeconds());
        fftw_import_wisdom_from_filename(wisdomPath().c_str());
    });
}

// Write the wisdom cache now, at the end of open() under g_setupMutex. Eager
// because at-exit hooks don't run on FatalSignalRelease's re-raised signal,
// crashes or force-quit. Per-open cost is ~10-50 KB on the I/O thread.
// Write-then-rename because other processes (other instances, ctest -j8)
// share the file: fftw_export_wisdom_to_filename truncates first and FFTW
// rejects a partial file wholesale. rename(2) is atomic; the temp name carries
// the pid.
void exportWisdomNow()
{
    namespace fs = std::filesystem;
    const fs::path final = wisdomPath();
    const fs::path tmp = fs::path(final).concat(
        ".tmp." + std::to_string(currentProcessId()));
    if (!fftw_export_wisdom_to_filename(tmp.string().c_str())) {
        // It opens with "w", so a failure part way through still leaves a SHORT
        // file sitting next to the real cache. The name is per-process rather
        // than per-call, so an unwritable cache directory keeps exactly one of
        // them rather than accumulating — but a truncated wisdom file is a trap
        // for whoever debugs this next, so do not leave one.
        std::error_code rmEc;
        fs::remove(tmp, rmEc);
        return;
    }
    std::error_code ec;
    fs::rename(tmp, final, ec);
    if (ec)
        fs::remove(tmp, ec);   // leave no debris behind a failed publish
}

// Persist at process exit as well, so plans measured OUTSIDE an open() —
// SetRXAMode and SetRXABandpassFreqs build their own when the operator changes
// mode or drags a filter edge — are cached too. Those are not worth a file
// write each (a filter drag delivers them at ~30 Hz), so exit is the right
// moment for them, on the runs where exit is reached at all.
void armWisdomExportOnce()
{
    static std::once_flag flag;
    std::call_once(flag, [] {
        std::atexit([] {
            // The exit export reads FFTW's process-global wisdom store too.
            auto lock = AetherSDR::fftwPlannerLock();
            exportWisdomNow();
        });
    });
}

void releaseChannelId(int channel)
{
    if (channel < 0 || channel >= kWdspChannelCount) {
        return;
    }
    const std::scoped_lock lock(g_channelMutex);
    g_channelsInUse[static_cast<std::size_t>(channel)] = false;
}

void setError(std::string* error, const char* message)
{
    if (error != nullptr) {
        *error = message;
    }
}

// Valid fircore tap counts. fircore splits the filter into nfor = nc / size
// partitions and uses idxmask = nfor - 1 as a POWER-OF-TWO MASK (firmin.c
// xfircore; firmin.h: "nc ... power of two, >= size"). A non-power-of-two
// nfor skips ring partitions (nfor 3: in-band 74 dB down, out-of-band louder);
// a non-multiple of size truncates the impulse (passband intact, stopband
// gone). A power of two in [256, 16384] makes nc / size an exact power of two.
// The 256 floor is WDSP's: min_notch_width() (nbp.c) divides by int(nc / 256),
// and it keeps minimumNotchWidthHz() identical to WDSP's.
// GetWDSPVersion() of the vendored snapshot (third_party/wdsp/COMMIT): 2.2.0.
constexpr int kWdspVersion = 220;
constexpr int kMinFilterTaps = 256;
constexpr int kMaxFilterTaps = 16384;

bool filterTapsArePartitionable(int taps, std::size_t dspBlockSize) noexcept
{
    return taps >= kMinFilterTaps && taps <= kMaxFilterTaps &&
           (taps & (taps - 1)) == 0 && dspBlockSize != 0 &&
           static_cast<std::size_t>(taps) % dspBlockSize == 0;
}

} // namespace

namespace {

// The one place a Config becomes an OpenChannel call, shared by open() and
// openWithExchangeDepthForTest(). No exchangeDepth is the legacy OpenChannel
// (explicit depth 2, including reused slots). Returns 1 when WDSP opened the
// channel and 0 when it refused, which leaves the channel untouched. Caller
// holds g_setupMutex.
int openWdspChannel(int channelId, const WdspChannel::Config& config,
                    std::optional<int> exchangeDepth) noexcept
{
    const int inputBlock = static_cast<int>(config.inputBlockSize);
    const int dspBlock = static_cast<int>(config.dspBlockSize);
    const int type = config.direction == WdspChannel::Direction::Receive
        ? kRxChannelType : kTxChannelType;
    // Open STOPPED. Every reference client configures mode, filters and AGC
    // after OpenChannel, and opening in state 1 means any samples arriving
    // during that window are demodulated by a default-configured channel --
    // wrong mode, wrong passband, AGC wide open. open() starts it with
    // SetChannelState once it is set up.
    constexpr int state = 0;
    const int blockForOutput = config.blockForOutput ? 1 : 0;
    const int result = exchangeDepth
        ? OpenChannelWithExchangeDepth(channelId, inputBlock, dspBlock,
              config.inputSampleRate, config.dspSampleRate, config.outputSampleRate,
              type, state, config.muteDelayUpSec, config.muteSlewUpSec,
              config.muteDelayDownSec, config.muteSlewDownSec, blockForOutput,
              *exchangeDepth)
        : OpenChannel(channelId, inputBlock, dspBlock,
              config.inputSampleRate, config.dspSampleRate, config.outputSampleRate,
              type, state, config.muteDelayUpSec, config.muteSlewUpSec,
              config.muteDelayDownSec, config.muteSlewDownSec, blockForOutput);
    return result == AETHER_WDSP_OK ? 1 : 0;
}

// Apply the full AGC surface, mirroring pihpsdr's set_agc(). SetRXAAGCMode on
// its own leaves slope and the time constants at WDSP's defaults, and the
// default slope of 0 is total compression — it lifts the noise floor to the
// gain ceiling and clips. The per-mode constants match wcpAGC's own presets;
// setting them explicitly keeps the behaviour pinned if those defaults move.
void applyRxAgc(int channel, int mode, double topDb, int slopeDb, double fixedDb)
{
    SetRXAAGCMode(channel, mode);
    SetRXAAGCSlope(channel, slopeDb);
    SetRXAAGCTop(channel, topDb);
    SetRXAAGCFixed(channel, fixedDb);
    switch (mode) {
    case 1:   // long
        SetRXAAGCAttack(channel, 2);
        SetRXAAGCHang(channel, 2000);
        SetRXAAGCDecay(channel, 2000);
        SetRXAAGCHangThreshold(channel, 0);
        break;
    case 2:   // slow
        SetRXAAGCAttack(channel, 2);
        SetRXAAGCHang(channel, 1000);
        SetRXAAGCDecay(channel, 500);
        SetRXAAGCHangThreshold(channel, 0);
        break;
    case 3:   // medium
        SetRXAAGCAttack(channel, 2);
        SetRXAAGCHang(channel, 0);
        SetRXAAGCDecay(channel, 250);
        SetRXAAGCHangThreshold(channel, 100);
        break;
    case 4:   // fast
        SetRXAAGCAttack(channel, 2);
        SetRXAAGCHang(channel, 0);
        SetRXAAGCDecay(channel, 50);
        SetRXAAGCHangThreshold(channel, 100);
        break;
    default:  // off — only the fixed gain matters
        break;
    }
}

// WDSP LMS adaptation strength for a 0..100 level; the midpoint is RXA.c's
// default. Shared by ANR and ANF, recipe and live paths alike.
double lmsGainForLevel(int level)
{
    return 0.00001 * std::pow(100.0, std::clamp(level, 0, 100) / 100.0);
}

}  // namespace

std::unique_ptr<WdspChannel> WdspChannel::create(const Config& config,
                                                 std::string* error) noexcept
{
    if (!validateConfig(config, error)) {
        return nullptr;
    }
    if (GetWDSPVersion() != kWdspVersion) {
        setError(error, "The linked WDSP library is not version 2.2.0");
        return nullptr;
    }
    std::optional<Reservation> reservation = reserveChannels(1);
    if (!reservation) {
        setError(error, "All WDSP channel slots are in use");
        return nullptr;
    }
    return create(config, *reservation, error);
}

std::unique_ptr<WdspChannel> WdspChannel::create(const Config& config,
    Reservation& reservation, std::string* error) noexcept
{
    if (!validateConfig(config, error)) {
        return nullptr;
    }
    if (GetWDSPVersion() != kWdspVersion) {
        setError(error, "The linked WDSP library is not version 2.2.0");
        return nullptr;
    }
    if (reservation.m_count == 0) {
        setError(error, "No reserved WDSP channel slots remain");
        return nullptr;
    }
    const int channelId = reservation.m_ids[reservation.m_count - 1];

    std::unique_ptr<WdspChannel> channel(new (std::nothrow) WdspChannel(channelId, config));
    if (!channel) {
        setError(error, "Could not allocate the WDSP channel owner");
        return nullptr;
    }
    --reservation.m_count;
    if (!channel->open()) {
        setError(error, channel->m_openFailure);
        return nullptr;
    }
    return channel;
}

std::optional<WdspChannel::Reservation> WdspChannel::reserveChannels(std::size_t count)
{
    if (count == 0 || count > kWdspChannelCount) {
        return std::nullopt;
    }
    Reservation reservation;
    const std::scoped_lock lock(g_channelMutex);
    for (int id = 0; id < kWdspChannelCount && reservation.m_count < count; ++id) {
        if (!g_channelsInUse[static_cast<std::size_t>(id)]) {
            reservation.m_ids[reservation.m_count++] = id;
        }
    }
    if (reservation.m_count != count) {
        // Nothing was acquired: failed batches cannot consume a partial pool.
        reservation.m_count = 0;
        return std::nullopt;
    }
    for (std::size_t index = 0; index < count; ++index) {
        g_channelsInUse[static_cast<std::size_t>(reservation.m_ids[index])] = true;
    }
    return reservation;
}

WdspChannel::Reservation::Reservation(Reservation&& other) noexcept
    : m_ids(other.m_ids), m_count(std::exchange(other.m_count, 0))
{
}

WdspChannel::Reservation& WdspChannel::Reservation::operator=(Reservation&& other) noexcept
{
    if (this != &other) {
        release();
        m_ids = other.m_ids;
        m_count = std::exchange(other.m_count, 0);
    }
    return *this;
}

WdspChannel::Reservation::~Reservation()
{
    release();
}

void WdspChannel::Reservation::release() noexcept
{
    while (m_count != 0) {
        releaseChannelId(m_ids[--m_count]);
    }
}

struct WdspChannel::WbfmState
{
    explicit WbfmState(const Config& config)
        : input(2 * config.inputBlockSize), output(4 * config.inputBlockSize),
          i(config.inputBlockSize), q(config.inputBlockSize), gain(config.wbfmReceive->outputGain),
          filter(create_bps(1, 0, static_cast<int>(config.inputBlockSize), input.data(),
              output.data(), -config.filterHighHz, -config.filterLowHz,
              config.inputSampleRate, 0, 1.0), destroy_bps)
    {
        // WDSP fir_bandpass uses the negative complex-frequency convention.
        // Negate/swap edges so this prefilter follows mathematical RTL IQ.
        // 2048-frame blocks give 2049 BH4 taps and a 4096-point overlap-save
        // FFT. Unlike fircore, xbps has no control-update mutex on this path.
        // PATIENT planning can overwrite its scratch input; begin with a
        // defined overlap history after the plans have been constructed.
        flush_bps(filter.get());
    }
    std::vector<double> input;
    std::vector<double> output;
    std::vector<float> i;
    std::vector<float> q;
    double gain;
    std::unique_ptr<_bps, decltype(&destroy_bps)> filter;
};

WdspChannel::WdspChannel(int channelId, const Config& config) noexcept
    : m_channelId(channelId)
    , m_config(config)
    , m_outputBlockSize(computeOutputBlockSize(config))
{
}

WdspChannel::~WdspChannel()
{
    m_controlOperation.store(true, std::memory_order_seq_cst);
    while (m_callbacksInFlight.load(std::memory_order_seq_cst) != 0) {
        // Yield to the real-time thread we are draining rather than burning a
        // core; avoids priority inversion if it was preempted mid-fexchange2.
        std::this_thread::yield();
    }
    close();
    releaseChannelId(m_channelId);
}

bool WdspChannel::outputReady() noexcept
{
    if (m_controlOperation.load(std::memory_order_seq_cst)) {
        return false;
    }
    m_callbacksInFlight.fetch_add(1, std::memory_order_seq_cst);
    if (m_controlOperation.load(std::memory_order_seq_cst)) {
        m_callbacksInFlight.fetch_sub(1, std::memory_order_seq_cst);
        return false;
    }
    const bool ready = GetChannelOutputReady(m_channelId) != 0;
    m_callbacksInFlight.fetch_sub(1, std::memory_order_seq_cst);
    return ready;
}

WdspChannel::ProcessResult WdspChannel::processIq(std::span<const float> inputI,
                                                  std::span<const float> inputQ,
                                                  std::span<float> outputLeft,
                                                  std::span<float> outputRight) noexcept
{
    if (inputI.size() != m_config.inputBlockSize || inputQ.size() != inputI.size() ||
        outputLeft.size() != m_outputBlockSize || outputRight.size() != outputLeft.size()) {
        return ProcessResult::InvalidBuffer;
    }
    if (m_controlOperation.load(std::memory_order_seq_cst)) {
        return ProcessResult::Busy;
    }

    m_callbacksInFlight.fetch_add(1, std::memory_order_seq_cst);
    if (m_controlOperation.load(std::memory_order_seq_cst)) {
        m_callbacksInFlight.fetch_sub(1, std::memory_order_seq_cst);
        return ProcessResult::Busy;
    }

    const uint64_t allocationsBefore = wdspPortThreadAllocationSequence();
    int wdspError = 0;

    // ── Noise blanker, ahead of the channel ───────────────────────────────
    //
    // Inside the allocation-guarded window deliberately: neither xanb() nor
    // xnob() allocates today, and if a future WDSP snapshot changes that, this
    // reports AllocationViolation rather than letting a malloc land on the
    // real-time path unnoticed.
    const float* channelI = inputI.data();
    const float* channelQ = inputQ.data();
    if (m_nbActive.load(std::memory_order_relaxed)) {
        if (m_nbHold.load(std::memory_order_relaxed)) {
            // Transmitting. Skip the stage entirely — see setNoiseBlankerHold.
        } else {
            // Not flushed on leaving a hold: the stage was skipped, not fed, so its
            // running average still holds the pre-TX receive level and it's armed
            // for the first RX sample. A flush would re-seed the average from the
            // first RX block (aether_wdsp.h ARMING), which a T/R transient can
            // inflate, leaving the blanker blind until it decays (~200 ms at
            // backtau 0.05 s). The delay line carries only trans_count + adv_count
            // = 8 samples (0.17 ms) across.
            const std::size_t n = inputI.size();
            for (std::size_t k = 0; k < n; ++k) {
                m_nbInterleaved[2 * k] = static_cast<double>(inputI[k]);
                m_nbInterleaved[2 * k + 1] = static_cast<double>(inputQ[k]);
            }
            // In place: both blankers read and write the same buffer. Which one
            // is a relaxed load of the kind, inside the gate that already told
            // us one of them is running — the control path stores both, gate
            // last, so a kind seen here is a stage that is running.
            if (m_nbKind.load(std::memory_order_relaxed) == NoiseBlanker::Advanced) {
                xnobEXT(m_channelId, m_nbInterleaved.data(), m_nbInterleaved.data());
            } else {
                xanbEXT(m_channelId, m_nbInterleaved.data(), m_nbInterleaved.data());
            }
            for (std::size_t k = 0; k < n; ++k) {
                m_nbI[k] = static_cast<float>(m_nbInterleaved[2 * k]);
                m_nbQ[k] = static_cast<float>(m_nbInterleaved[2 * k + 1]);
            }
            channelI = m_nbI.data();
            channelQ = m_nbQ.data();
        }
    }

    if (m_wbfm) {
        for (std::size_t sample = 0; sample < inputI.size(); ++sample) {
            m_wbfm->input[2 * sample] = channelI[sample];
            m_wbfm->input[2 * sample + 1] = channelQ[sample];
        }
        xbps(m_wbfm->filter.get(), 0);
        for (std::size_t sample = 0; sample < inputI.size(); ++sample) {
            m_wbfm->i[sample] = static_cast<float>(m_wbfm->output[2 * sample]);
            m_wbfm->q[sample] = static_cast<float>(m_wbfm->output[2 * sample + 1]);
        }
        channelI = m_wbfm->i.data();
        channelQ = m_wbfm->q.data();
    }

    if (!m_running.load(std::memory_order_relaxed)) {
        // Once the down-slew finishes, fexchange2 neither writes nor zeroes the
        // output, so making "stopped" mean silence is our job. (WDSP's downslew2
        // currently leaves zeros anyway, but that isn't a contract.) Zero first, then
        // still call it: while the ramp runs it overwrites this with the slewed tail,
        // and the call is what advances the ramp.
        std::ranges::fill(outputLeft, 0.0f);
        std::ranges::fill(outputRight, 0.0f);
    }
    fexchange2(m_channelId,
               const_cast<float*>(channelI),
               const_cast<float*>(channelQ),
               outputLeft.data(), outputRight.data(), &wdspError);
    // fexchange2's result is a sum of flags: -1 this input overwrote input the
    // worker had not taken yet, -2 no output was ready and zeros came back, -3
    // both. 2.2.0 started reporting the overrun; 2.11 overwrote silently. An
    // overrun alone still returns a real output block, so it counts as output.
    const bool outputDelivered = wdspError == 0 || wdspError == -1;
    const bool outputUnderrun = wdspError == -2 || wdspError == -3;
    if (wdspError == -1 || wdspError == -3) {
        // Counted, not failed: the block still went out. A count that keeps
        // rising means the exchange ring is too shallow for the feed.
        m_inputOverruns.fetch_add(1, std::memory_order_relaxed);
    }
    if (m_config.amReceive && outputDelivered) {
        // AMD duplicates real audio into I/Q. The positive analytic audio
        // filter leaves opposite Hilbert terms; their mean restores the real
        // waveform and level, with equal mono channels for every receiver tap.
        for (std::size_t sample = 0; sample < outputLeft.size(); ++sample) {
            const float mono = 0.5f * (outputLeft[sample] + outputRight[sample]);
            outputLeft[sample] = mono;
            outputRight[sample] = mono;
        }
    }
    if (m_wbfm) {
        if (outputDelivered) {
            for (std::size_t sample = 0; sample < outputLeft.size(); ++sample) {
                outputLeft[sample] *= static_cast<float>(m_wbfm->gain);
                outputRight[sample] *= static_cast<float>(m_wbfm->gain);
            }
        }
        m_wbfmReception.reset();
        AetherWdspWbfmObservation observation{};
        if (outputDelivered && m_running.load(std::memory_order_relaxed)
            && GetRXAWBFMReception(m_channelId, &observation) && observation.valid) {
            m_wbfmReception = AetherSDR::WfmReceptionDiagnostics{
                true, observation.pilotMagnitude, observation.pilotLocked != 0,
                observation.lockDurationMs, observation.lockLossCount, observation.reacquisitionCount,
                observation.observationDurationMs, observation.stableDurationMs,
                observation.pilotEngageThreshold, observation.pilotReleaseThreshold,
                observation.consecutiveHighBlocks, observation.consecutiveLowBlocks,
                observation.engageBlocks, observation.releaseBlocks, observation.observationSequence};
        }
        const bool stereo = m_wbfmReception && m_wbfmReception->pilotLocked
            && !m_config.wbfmReceive->forceMono;
        m_wbfmStereo.store(stereo ? 1 : 0, std::memory_order_relaxed);
    }
    const uint64_t allocationsAfter = wdspPortThreadAllocationSequence();
    m_callbacksInFlight.fetch_sub(1, std::memory_order_seq_cst);

    if (allocationsAfter != allocationsBefore) {
        return ProcessResult::AllocationViolation;
    }
    if (outputUnderrun) {
        return ProcessResult::Underrun;
    }
    if (!outputDelivered) {
        return ProcessResult::EngineError;
    }
    return ProcessResult::Ok;
}

bool WdspChannel::discardTransmitData() noexcept
{
    if (m_config.direction != Direction::Transmit || !beginControlOperation()) {
        return false;
    }
    const bool discarded = DiscardTXAChannelData(m_channelId) != 0;
    if (discarded) {
        m_running.store(false, std::memory_order_relaxed);
    }
    endControlOperation();
    return discarded;
}

bool WdspChannel::setRunning(bool running) noexcept
{
    // Idempotent, and deliberately BEFORE the handshake: WDSP's own
    // SetChannelState already no-ops when the state matches, so taking the
    // control fence here would make a redundant T/R edge able to fail purely
    // because a block was in flight.
    if (m_running.load(std::memory_order_relaxed) == running) {
        return true;
    }
    if (!beginControlOperation()) {
        return false;
    }
    // dmode 0 (see the header): the drain is processIq()'s job. Outside
    // g_setupMutex, which only serialises the FFTW planner. The one
    // SetChannelState inside the lock is open()'s start, part of a planner-bound
    // build; wait_turnoff()'s flush wait can't fire there because pre_main_build
    // clears flushflag before OpenChannel starts the channel (channel.c), an
    // invariant of vendored code.
    if (m_wbfm) {
        if (running) { flush_bps(m_wbfm->filter.get()); }
        m_wbfmStereo.store(0, std::memory_order_relaxed);
        m_wbfmReception.reset();
    }
    if (running && m_filterChangeSlewArmed) {
        // Put the configured turn-on ramp back before this start arms its ramp
        // (see m_filterChangeSlewArmed in the header for why here). The channel
        // is stopped and processIq() is fenced out, so no ramp is in progress
        // to rescale.
        SetChannelTSlewUp(m_channelId, m_config.muteSlewUpSec);
        m_filterChangeSlewArmed = false;
    }
    SetChannelState(m_channelId, running ? 1 : 0, 0);
    m_running.store(running, std::memory_order_relaxed);
    endControlOperation();
    return true;
}

bool WdspChannel::reconfigure(const Config& config, std::string* error) noexcept
{
    if (!validateConfig(config, error) || !beginControlOperation()) {
        if (error != nullptr && error->empty()) {
            *error = "WDSP channel is processing audio";
        }
        return false;
    }

    const bool wasRunning = m_running.load(std::memory_order_relaxed);
    const Config previous = m_config;
    close();
    m_config = config;
    m_outputBlockSize = computeOutputBlockSize(m_config);
    if (!open()) {
        // Roll back: the old configuration opened before, so reopen it rather
        // than leave the owner holding a closed channel.
        std::string reason = m_openFailure;
        m_config = previous;
        m_outputBlockSize = computeOutputBlockSize(m_config);
        if (open()) {
            reason += "; the previous configuration was restored";
            if (!wasRunning) {
                SetChannelState(m_channelId, 0, 0);
                m_running.store(false, std::memory_order_relaxed);
            }
        } else {
            reason += "; the previous configuration could not be reopened";
        }
        setError(error, reason.c_str());
        endControlOperation();
        return false;
    }
    if (!wasRunning) {
        // Restore the state found, like WDSP's own rebuilds (channel.c
        // SetDSPBuffsize); open() always starts, so a stopped channel must be stopped
        // again. Leaving a down-ramp unclocked is safe: patch 7 makes case 1 end
        // and flush it. Outside g_setupMutex, like setRunning() and close().
        SetChannelState(m_channelId, 0, 0);
        m_running.store(false, std::memory_order_relaxed);
    }
    endControlOperation();
    return true;
}

bool WdspChannel::setMode(Mode mode) noexcept
{
    // An opt-in analog recipe changes family through full reconfiguration;
    // otherwise its filtering or normalization would leak into another mode.
    if ((m_config.amReceive && mode != Mode::Am && mode != Mode::Sam)
        || (m_config.fmReceive && mode != Mode::Fm)
        || (m_config.wbfmReceive && mode != Mode::Wbfm)) { return false; }
    if (!beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        if (m_config.direction == Direction::Receive) {
            // Lower the panel before FM starts and raise it after FM stops, so
            // WDSP's thread never runs an FM block at the non-FM gain.
            const bool movePanel = m_config.fmRxPanelGain.has_value();
            if (movePanel && mode == Mode::Fm) {
                SetRXAPanelGain1(m_channelId, rxPanelGainFor(m_config, mode));
            }
            SetRXAMode(m_channelId, wdspMode(mode));
            if (movePanel && mode != Mode::Fm) {
                SetRXAPanelGain1(m_channelId, rxPanelGainFor(m_config, mode));
            }
            // The squelch belongs to a mode family, so a mode change moves it
            // to the new family's stage and stops the old one — see
            // setSquelch() in the header.
            applySquelchLocked(mode);
        } else {
            SetTXAMode(m_channelId, wdspMode(mode));
        }
    }
    m_config.mode = mode;
    endControlOperation();
    return true;
}

bool WdspChannel::setFilter(double lowHz, double highHz) noexcept
{
    if (!std::isfinite(lowHz) || !std::isfinite(highHz) || lowHz >= highHz ||
        (m_config.amReceive && (lowHz > -100 || highHz < 100
            || lowHz < -12000 || highHz > 12000)) ||
        (m_config.wbfmReceive && (lowHz < -0.45 * m_config.inputSampleRate
            || highHz > 0.45 * m_config.inputSampleRate)) || !beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        if (m_wbfm) {
            setFreqs_bps(m_wbfm->filter.get(), -highHz, -lowHz);
            flush_bps(m_wbfm->filter.get());
        } else if (m_config.direction == Direction::Receive) {
            // RXASetPassband, not SetRXABandpassFreqs: the latter sets only the
            // bandpass and leaves the NBP stage — the filter actually in
            // circuit — untouched, so nothing selects a sideband. Both
            // reference clients use the composite call.
            SetRXABandpassFreqs(m_channelId, m_config.amReceive ? 50.0 : lowHz,
                m_config.amReceive ? std::max(-lowHz, highHz) : highHz);
            RXANBPSetFreqs(m_channelId, lowHz, highHz);
        } else {
            SetTXABandpassFreqs(m_channelId, lowHz, highHz);
        }
        m_config.filterLowHz = lowHz;
        m_config.filterHighHz = highHz;
        // fmsq's threshold follows the filter width; see fmSquelchThresholdFor().
        if (m_config.direction == Direction::Receive
            && squelchStageFor(m_config.mode) == SquelchStage::Fm) {
            applySquelchLocked(m_config.mode);
        }
    }
    endControlOperation();
    return true;
}

bool WdspChannel::setWbfmDeemphasis(WbfmReceive::Deemphasis deemphasis) noexcept
{
    if (!m_config.wbfmReceive
        || (deemphasis != WbfmReceive::Deemphasis::Us75 && deemphasis != WbfmReceive::Deemphasis::Us50)
        || !beginControlOperation()) { return false; }
    SetRXAWBFMdmph(m_channelId, 1, deemphasis == WbfmReceive::Deemphasis::Us50 ? 1 : 0);
    m_config.wbfmReceive->deemphasis = deemphasis;
    endControlOperation();
    return true;
}

std::optional<bool> WdspChannel::wbfmStereoDetected() const noexcept
{
    const int observed = m_wbfmStereo.load(std::memory_order_relaxed);
    if (observed < 0) { return std::nullopt; }
    return observed != 0;
}

bool WdspChannel::setFmDeviation(double deviationHz) noexcept
{
    // Out of range is refused rather than clamped, and RANGE is the word:
    // WDSP computes again = rate / (deviation * TWOPI), so zero divides by
    // zero, a negative value inverts the recovered audio — and a tiny positive
    // value, which a sign check waves through, sends again to infinity and the
    // detector emits inf. See Config::kMinFmDeviationHz.
    if (m_config.direction != Direction::Receive || !std::isfinite(deviationHz) ||
        deviationHz < Config::kMinFmDeviationHz ||
        deviationHz > Config::kMaxFmDeviationHz ||
        (m_config.fmReceive && deviationHz >= m_config.dspSampleRate / 2.0) ||
        !beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        SetRXAFMDeviation(m_channelId, deviationHz);
    }
    // Stored so open() can re-push it: reconfigure() frees the fmd stage.
    m_config.fmDeviationHz = deviationHz;
    endControlOperation();
    return true;
}

bool WdspChannel::setSquelch(bool on, int level, double levelOffsetDb) noexcept
{
    if (m_config.direction != Direction::Receive || !std::isfinite(levelOffsetDb)
        || !beginControlOperation()) {
        return false;
    }
    m_config.squelchEnabled = on;
    m_config.squelchLevel = std::clamp(level, 0, 100);
    m_config.levelSquelchOffsetDb = levelOffsetDb;
    {
        const std::scoped_lock setupLock(g_setupMutex);
        applySquelchLocked(m_config.mode);
    }
    endControlOperation();
    return true;
}

WdspChannel::SquelchStage WdspChannel::squelchStageFor(Mode mode) noexcept
{
    // See the header for why SSB is on amsq and CW on nothing.
    switch (mode) {
    case Mode::Fm:
        return SquelchStage::Fm;
    case Mode::Am:
    case Mode::Sam:
    case Mode::Dsb:
    case Mode::Lsb:
    case Mode::Usb:
        return SquelchStage::Level;
    case Mode::Cwl:
    case Mode::Cwu:
    case Mode::Digu:
    case Mode::Digl:
    case Mode::Spec:
    case Mode::Drm:
    case Mode::Wbfm:
        break;
    }
    return SquelchStage::None;
}

double WdspChannel::fmSquelchThresholdForLevel(int level) noexcept
{
    // pihpsdr's map (dl1ycf/pihpsdr src/receiver.c rx_set_squelch: "FM
    // squelch: 1.0 ... 0.01 expon. interpolation"). fmsq mutes when averaged
    // detector noise EXCEEDS the threshold, so 1.0 lets almost anything
    // through and 0.01 needs a near-quieting signal.
    const double clamped = std::clamp(static_cast<double>(level), 0.0, 100.0);
    return std::pow(10.0, -2.0 * clamped / 100.0);
}

double WdspChannel::fmSquelchNoiseLevelForHalfWidth(double halfWidthHz) noexcept
{
    // Quadratic in u = log10(W / 3000 Hz), fitted to the noise-alone 50 % duty
    // level on WDSP 2.2.0 over 1500..8000 Hz (max residual 1.9 levels). Outside
    // that range the half-width is held at the nearer end, not extrapolated.
    const double held = std::isfinite(halfWidthHz)
        ? std::clamp(halfWidthHz, kFmSquelchFitMinHalfWidthHz, kFmSquelchFitMaxHalfWidthHz)
        : kFmSquelchFitMaxHalfWidthHz;
    const double u = std::log10(held / 3000.0);
    return 44.01 - 103.21 * u + 34.80 * u * u;
}

double WdspChannel::fmSquelchWidthOffsetLevels(double halfWidthHz) noexcept
{
    // Moves noise-alone's 50 % point to the same target at every width,
    // including the HL2's FM default of ±8000, which on WDSP 2.2.0 needs an
    // offset of its own.
    return fmSquelchNoiseLevelForHalfWidth(halfWidthHz) - kFmSquelchNoiseTargetLevel;
}

double WdspChannel::fmSquelchThresholdFor(int level, double halfWidthHz) noexcept
{
    // Not clamped to 100 after the offset: a narrow filter keeps the slider's
    // whole travel above its noise point.
    const double effective = std::clamp(static_cast<double>(level), 0.0, 100.0)
                             + fmSquelchWidthOffsetLevels(halfWidthHz);
    return std::pow(10.0, -2.0 * effective / 100.0);
}

std::optional<bool> WdspChannel::fmSquelchGateOpen() const noexcept
{
    if (m_config.direction != Direction::Receive
        || !m_fmSquelchRunning.load(std::memory_order_acquire)) {
        return std::nullopt;
    }
    return GetRXAFMSQGateOpen(m_channelId) != 0;
}

double WdspChannel::levelSquelchThresholdDbfsForLevel(int level, double offsetDb) noexcept
{
    // Fitted to HL2 measurements at the offset-0 gain (#5982, #6092): level 50
    // sits between the no-signal floor and a strong broadcast carrier.
    const double clamped = std::clamp(static_cast<double>(level), 0.0, 100.0);
    return kLevelSquelchBaseDbfs + kLevelSquelchDbPerStep * clamped + offsetDb;
}

void WdspChannel::applySquelchLocked(Mode mode) noexcept
{
    // EVERY RUN FLAG, EVERY TIME. Writing only the stage being turned on
    // would leave the previous mode's stage running after a mode change: amsq
    // left on across AM -> FM gates FM on carrier level, and fmsq left on
    // outside FM gates on a trigger buffer nothing refreshes any more.
    AppliedSquelch applied;
    applied.stage = squelchStageFor(mode);
    {
        const std::scoped_lock recordLock(m_appliedSquelchMutex);
        applied.applications = m_appliedSquelch.applications + 1;
    }
    // Level 0 runs nothing: "open" by construction, whatever the stage would
    // have made of its bottom threshold.
    const bool run = m_config.squelchEnabled && m_config.squelchLevel > 0;
    const int level = m_config.squelchLevel;
    switch (applied.stage) {
    case SquelchStage::Fm:
        applied.fmHalfWidthHz = 0.5 * (m_config.filterHighHz - m_config.filterLowHz);
        applied.fmEffectiveLevel = std::clamp(level, 0, 100)
                                   + fmSquelchWidthOffsetLevels(applied.fmHalfWidthHz);
        applied.threshold = fmSquelchThresholdFor(level, applied.fmHalfWidthHz);
        SetRXAFMSQThreshold(m_channelId, applied.threshold);
        applied.fmRun = run;
        break;
    case SquelchStage::Level:
        applied.threshold =
            levelSquelchThresholdDbfsForLevel(level, m_config.levelSquelchOffsetDb);
        SetRXAAMSQThreshold(m_channelId, applied.threshold);
        applied.amRun = run;
        break;
    case SquelchStage::None:
        break;
    }
    SetRXAFMSQRun(m_channelId, applied.fmRun ? 1 : 0);
    SetRXAAMSQRun(m_channelId, applied.amRun ? 1 : 0);
    m_fmSquelchRunning.store(applied.fmRun, std::memory_order_release);
    const std::scoped_lock recordLock(m_appliedSquelchMutex);
    m_appliedSquelch = applied;
}

WdspChannel::AppliedSquelch WdspChannel::appliedSquelch() const
{
    const std::scoped_lock recordLock(m_appliedSquelchMutex);
    return m_appliedSquelch;
}

bool WdspChannel::setAgc(int agcMode, double maximumGainDb) noexcept
{
    // RX-only: SetRXAAGC* has no transmit counterpart, and a TX channel has no
    // AGC stage to configure.
    if (m_config.direction != Direction::Receive || !std::isfinite(maximumGainDb) ||
        !beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        applyRxAgc(m_channelId, agcMode, maximumGainDb,
                   m_config.agcSlopeDb, m_config.agcFixedGainDb);
    }
    m_config.agcMode = agcMode;
    m_config.maximumAgcGainDb = maximumGainDb;
    endControlOperation();
    return true;
}

bool WdspChannel::setAgcFixedGain(double fixedGainDb) noexcept
{
    if (m_config.direction != Direction::Receive || !std::isfinite(fixedGainDb) ||
        !beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        SetRXAAGCFixed(m_channelId, fixedGainDb);
    }
    // Stored so setAgc() and open() push the operator's value, not the
    // construction default: applyRxAgc() re-sends it on every mode change.
    m_config.agcFixedGainDb = fixedGainDb;
    endControlOperation();
    return true;
}

bool WdspChannel::apfParametersValid(double centerHz, double bandwidthHz,
                                     double gain) noexcept
{
    // The double-pole design divides by the centre (H(f) = (bw/fc) / ...), and
    // calc_dpole_nc sizes its FIR from the bandwidth; a zero or non-finite
    // value in either is a filter WDSP cannot build. A zero gain is not a
    // filter at all — it is a mute that looks like an APF.
    return std::isfinite(centerHz) && std::isfinite(bandwidthHz) && std::isfinite(gain)
           && centerHz > 0.0 && bandwidthHz > 0.0 && gain > 0.0;
}

bool WdspChannel::setApf(bool enabled, double centerHz, double bandwidthHz,
                         double gain) noexcept
{
    if (m_config.direction != Direction::Receive ||
        !apfParametersValid(centerHz, bandwidthHz, gain)) {
        return false;
    }
    // Unchanged: return before the handshake and g_setupMutex (the global FFTW
    // planner lock, held on the EP2-pacing I/O thread), like setMinimumPhase().
    // applyApf() runs on every mode change, mostly to keep an off stage off.
    // Exact equality holds: m_config is only what an accepted setApf() or
    // open() gave WDSP, and nothing else writes SPCW.
    if (enabled == m_config.apfEnabled && centerHz == m_config.apfCenterHz
        && bandwidthHz == m_config.apfBandwidthHz && gain == m_config.apfGain) {
        return true;
    }
    if (!beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        // Shape before run: switching on first would run one block through
        // whatever design the stage last held.
        SetRXASPCWFreq(m_channelId, centerHz);
        SetRXASPCWBandwidth(m_channelId, bandwidthHz);
        SetRXASPCWGain(m_channelId, gain);
        SetRXASPCWRun(m_channelId, enabled ? 1 : 0);
    }
    m_config.apfEnabled = enabled;
    m_config.apfCenterHz = centerHz;
    m_config.apfBandwidthHz = bandwidthHz;
    m_config.apfGain = gain;
    endControlOperation();
    return true;
}

bool WdspChannel::setFilterTaps(int taps) noexcept
{
    // The SAME predicate validateConfig() applies, so the setter and open()
    // cannot disagree about what fircore can run. nc >= size is only half of
    // it; see filterTapsArePartitionable() for the other half and for what it
    // costs to be missing.
    if (m_config.direction != Direction::Receive ||
        !filterTapsArePartitionable(taps, m_config.dspBlockSize)) {
        return false;
    }
    if (taps == m_config.filterTaps) {
        // Already there. Returning early rather than paying the stop/re-plan
        // keeps this cheap enough for a caller that recomputes a desired length
        // on every notch edit.
        return true;
    }
    if (!beginControlOperation()) {
        return false;
    }

    // Stop the channel ourselves, outside g_setupMutex, before RXASetNC. Its own
    // SetChannelState(ch, 0, 1) waits for flushflag, which only fexchange2's
    // down-ramp clears, and processIq() now returns Busy, so the wait always times
    // out: 155-227 ms per call (nanosleep port) under the global FFTW lock, which
    // Hl2Spectrum takes on the EP2-pacing I/O thread (#5424). Pre-stopping makes
    // both of RXASetNC's SetChannelState calls no-ops, so the lock covers only
    // the six FIR re-plans. Same convention as setRunning(), reconfigure() and
    // close(): dmode 0, outside the lock. An unclocked down-ramp is safe (patch 7
    // ends and flushes it and clears its flushflag, so wait_turnoff() returns
    // at once).
    const bool wasRunning = m_running.load(std::memory_order_relaxed);
    if (wasRunning) {
        SetChannelState(m_channelId, 0, 0);
    }
    int result = AETHER_WDSP_OK;
    {
        // setNc_fircore re-plans six FIR cores and FFTW's planner is process
        // global. This, and only this, is what the lock is for.
        const std::scoped_lock setupLock(g_setupMutex);
        result = RXASetNC(m_channelId, taps);
    }
    if (wasRunning) {
        // The restart flushed the bandpass, so a carrier just outside the
        // passband enters an empty filter as an onset and its start-up
        // transient lands in band for about one filter length. The turn-on
        // ramp runs ahead of the filter, on the input, so a longer ramp
        // softens that onset (see kFilterChangeSlewUpSec in the header). Set
        // while stopped, before the start arms the ramp; the next
        // setRunning(true) restores the configured one.
        SetChannelTSlewUp(m_channelId, kFilterChangeSlewUpSec);
        m_filterChangeSlewArmed = true;
        SetChannelState(m_channelId, 1, 0);
    }
    // A refusal changed nothing, so the configured length stays what it was.
    if (result == AETHER_WDSP_OK) {
        m_config.filterTaps = taps;
    }
    endControlOperation();
    return result == AETHER_WDSP_OK;
}

bool WdspChannel::setMinimumPhase(bool on) noexcept
{
    if (on == m_config.minimumPhase) {
        return true;
    }
    if (!beginControlOperation()) {
        return false;
    }
    {
        // RXASetMP does not stop the channel, but it does run every mask
        // through mp_imp_exec, which plans and executes FFTs at nc * pfactor.
        // Same planner, same lock.
        // TXASetMP, the transmit counterpart, is the same shape: it re-runs
        // the transmit bandpasses and FM filters through the same conversion
        // and does not stop the channel either.
        const std::scoped_lock setupLock(g_setupMutex);
        if (m_config.direction == Direction::Receive) {
            RXASetMP(m_channelId, on ? 1 : 0);
        } else {
            TXASetMP(m_channelId, on ? 1 : 0);
        }
    }
    m_config.minimumPhase = on;
    endControlOperation();
    return true;
}

bool WdspChannel::setNoiseReduction(bool enabled, int level) noexcept
{
    if (m_config.direction != Direction::Receive || m_config.analogReceiveDsp
        || !beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        m_liveNrSet = true;
        m_liveNrEnabled = enabled;
        m_liveNrLevel = std::clamp(level, 0, 100);
        SetRXAANRVals(m_channelId, 64, 16, lmsGainForLevel(m_liveNrLevel), 0.1);
        SetRXAANRRun(m_channelId, m_liveNrEnabled ? 1 : 0);
    }
    endControlOperation();
    return true;
}

bool WdspChannel::setAutoNotch(bool enabled, int level) noexcept
{
    if (m_config.direction != Direction::Receive || m_config.analogReceiveDsp
        || !beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        m_liveAnfSet = true;
        m_liveAnfEnabled = enabled;
        m_liveAnfLevel = std::clamp(level, 0, 100);
        SetRXAANFVals(m_channelId, 64, 16, lmsGainForLevel(m_liveAnfLevel), 0.1);
        SetRXAANFRun(m_channelId, m_liveAnfEnabled ? 1 : 0);
    }
    endControlOperation();
    return true;
}

bool WdspChannel::setShift(double shiftHz) noexcept
{
    if (m_config.direction != Direction::Receive || !std::isfinite(shiftHz)
        || !beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        SetRXAShiftFreq(m_channelId, shiftHz);
        // Running the stage at 0 Hz costs a pointless rotate per sample, so
        // switch it off when there is no offset to apply.
        SetRXAShiftRun(m_channelId, shiftHz != 0.0 ? 1 : 0);
        m_shiftHz = shiftHz;
        // The notch database tracks the shift separately and WDSP never links
        // the two itself. Both reference clients set them together (Thetis
        // radio.cs RXOsc sets SetRXAShiftFreq and RXANBPSetShiftFrequency on
        // the same line); setting only the first leaves every notch offset by
        // the shift, which stays invisible until someone tunes off centre.
        applyNotchShift();
    }
    endControlOperation();
    return true;
}

void WdspChannel::applyNotchShift() noexcept
{
    // Caller holds g_setupMutex.
    //
    // The SAME value the shift stage got, not a negation of it. Thetis sets
    // both on one line from one variable (radio.cs RXOsc) for the same reason:
    // the notch database is not a second opinion about the shift, it is the
    // copy the filter-mask rebuild reads.
    RXANBPSetShiftFrequency(m_channelId, m_shiftHz);
}

bool WdspChannel::addNotch(int index, double centerHz, double widthHz,
                           bool active) noexcept
{
    if (m_config.direction != Direction::Receive || index < 0
        || !std::isfinite(centerHz) || !std::isfinite(widthHz) || widthHz <= 0.0
        || !beginControlOperation()) {
        return false;
    }
    int result = -1;
    {
        const std::scoped_lock setupLock(g_setupMutex);
        result = RXANBPAddNotch(m_channelId, index, centerHz, widthHz,
                                active ? 1 : 0);
    }
    endControlOperation();
    return result == 0;
}

bool WdspChannel::editNotch(int index, double centerHz, double widthHz,
                            bool active) noexcept
{
    if (m_config.direction != Direction::Receive || index < 0
        || !std::isfinite(centerHz) || !std::isfinite(widthHz) || widthHz <= 0.0
        || !beginControlOperation()) {
        return false;
    }
    int result = -1;
    {
        const std::scoped_lock setupLock(g_setupMutex);
        result = RXANBPEditNotch(m_channelId, index, centerHz, widthHz,
                                 active ? 1 : 0);
    }
    endControlOperation();
    return result == 0;
}

bool WdspChannel::removeNotch(int index) noexcept
{
    if (m_config.direction != Direction::Receive || index < 0
        || !beginControlOperation()) {
        return false;
    }
    int result = -1;
    {
        const std::scoped_lock setupLock(g_setupMutex);
        result = RXANBPDeleteNotch(m_channelId, index);
    }
    endControlOperation();
    return result == 0;
}

bool WdspChannel::setNotchesEnabled(bool on) noexcept
{
    if (m_config.direction != Direction::Receive || !beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        RXANBPSetNotchesRun(m_channelId, on ? 1 : 0);
    }
    endControlOperation();
    return true;
}

bool WdspChannel::setNotchTuneFrequency(double tuneHz) noexcept
{
    if (m_config.direction != Direction::Receive || !std::isfinite(tuneHz)
        || !beginControlOperation()) {
        return false;
    }
    {
        const std::scoped_lock setupLock(g_setupMutex);
        RXANBPSetTuneFrequency(m_channelId, tuneHz);
    }
    endControlOperation();
    return true;
}

int WdspChannel::notchCount() const noexcept
{
    if (m_config.direction != Direction::Receive)
        return 0;
    // RXANBPGetNumNotches takes the channel's own csDSP, so it is safe against
    // the DSP thread — but not against close() on another thread, which frees
    // the NOTCHDB under g_setupMutex. Every other accessor on this class either
    // goes through beginControlOperation() or takes that lock; these two are
    // read-only and cheap, so the lock is all they need to match the contract.
    const std::scoped_lock setupLock(g_setupMutex);
    if (!m_open)
        return 0;
    int count = 0;
    RXANBPGetNumNotches(m_channelId, &count);
    return count;
}

bool WdspChannel::notchAt(int index, double* centerHz, double* widthHz,
                          bool* active) const noexcept
{
    if (m_config.direction != Direction::Receive || index < 0)
        return false;
    // See notchCount() — same interlock, same reason.
    const std::scoped_lock setupLock(g_setupMutex);
    if (!m_open)
        return false;
    double center = 0.0;
    double width = 0.0;
    int isActive = 0;
    if (RXANBPGetNotch(m_channelId, index, &center, &width, &isActive) != 0)
        return false;
    if (centerHz != nullptr) *centerHz = center;
    if (widthHz != nullptr) *widthHz = width;
    if (active != nullptr) *active = isActive != 0;
    return true;
}

double WdspChannel::minimumNotchWidthHz() const noexcept
{
    // WDSP's min_notch_width() (nbp.c) for wintype 0, mirrored so widths can be
    // offered before a notch exists. nc / 256 is INTEGER division in WDSP (NBP::nc
    // is int); keep it so if the power-of-two tap guard is ever widened. NBP::rate
    // is a double, so the rate division stays real.
    if (m_config.direction != Direction::Receive
        || m_config.filterTaps < kMinFilterTaps || m_config.dspSampleRate <= 0) {
        return 0.0;
    }
    return 1600.0 / static_cast<double>(m_config.filterTaps / 256)
           * (static_cast<double>(m_config.dspSampleRate) / 48000.0);
}

double WdspChannel::meter(Meter which) const noexcept
{
    if (m_config.direction != Direction::Receive)
        return -300.0;
    return GetRXAMeter(m_channelId, static_cast<int>(which));
}

double WdspChannel::txAlcReductionDbForTest() const noexcept
{
    if (m_config.direction != Direction::Transmit)
        return std::numeric_limits<double>::quiet_NaN();
    return GetTXAMeter(m_channelId, AETHER_WDSP_TXA_ALC_GAIN);
}

bool WdspChannel::txCfcDisplayCompressionForTest(std::vector<double>& out) const
{
    if (m_config.direction != Direction::Transmit)
        return false;
    std::vector<double> values(1025, 0.0);
    int ready = 0;
    GetTXACFCOMPDisplayCompression(m_channelId, values.data(), &ready);
    if (!ready)
        return false;
    out = std::move(values);
    return true;
}

double WdspChannel::txMeter(TxMeter which) const noexcept
{
    if (m_config.direction != Direction::Transmit)
        return -std::numeric_limits<double>::infinity();
    int type = AETHER_WDSP_TXA_MIC_PK;
    switch (which) {
    case TxMeter::MicPeak:    type = AETHER_WDSP_TXA_MIC_PK;   break;
    case TxMeter::AlcPeak:    type = AETHER_WDSP_TXA_ALC_PK;   break;
    case TxMeter::AlcAverage: type = AETHER_WDSP_TXA_ALC_AV;   break;
    case TxMeter::AlcGain:    type = AETHER_WDSP_TXA_ALC_GAIN; break;
    case TxMeter::OutputPeak: type = AETHER_WDSP_TXA_OUT_PK;   break;
    case TxMeter::MicAverage:     type = AETHER_WDSP_TXA_MIC_AV;    break;
    case TxMeter::EqPeak:         type = AETHER_WDSP_TXA_EQ_PK;     break;
    case TxMeter::EqAverage:      type = AETHER_WDSP_TXA_EQ_AV;     break;
    case TxMeter::LevelerPeak:    type = AETHER_WDSP_TXA_LVLR_PK;   break;
    case TxMeter::LevelerAverage: type = AETHER_WDSP_TXA_LVLR_AV;   break;
    case TxMeter::LevelerGain:    type = AETHER_WDSP_TXA_LVLR_GAIN; break;
    case TxMeter::CfcPeak:        type = AETHER_WDSP_TXA_CFC_PK;    break;
    case TxMeter::CfcAverage:     type = AETHER_WDSP_TXA_CFC_AV;    break;
    case TxMeter::CfcGain:        type = AETHER_WDSP_TXA_CFC_GAIN;  break;
    case TxMeter::CompPeak:       type = AETHER_WDSP_TXA_COMP_PK;   break;
    case TxMeter::CompAverage:    type = AETHER_WDSP_TXA_COMP_AV;   break;
    }
    return GetTXAMeter(m_channelId, type);
}

namespace {

bool finiteIn(double v, double lo, double hi) noexcept
{
    return std::isfinite(v) && v >= lo && v <= hi;
}

}  // namespace

bool WdspChannel::txVoiceStagesValid(const TxVoiceStages& stages, int dspRate,
                                     std::string* error) noexcept
{
    const double nyquist = 0.5 * static_cast<double>(dspRate);
    const auto refuse = [error](const char* why) {
        setError(error, why);
        return false;
    };
    if (dspRate <= 0) {
        return refuse("TX voice stages need a positive DSP rate");
    }
    const TxPhaseRotator& phrot = stages.phaseRotator;
    if (!finiteIn(phrot.cornerHz, kTxPhaseRotatorMinCornerHz, kTxPhaseRotatorMaxCornerHz)
        || phrot.stages < 1 || phrot.stages > kTxPhaseRotatorMaxStages) {
        return refuse("TX phase rotator corner must be 50..2000 Hz and stages 1..16");
    }
    const TxEq& eq = stages.eq;
    if (!finiteIn(eq.preampDb, -kTxEqMaxGainDb, kTxEqMaxGainDb)
        || eq.bands.size() > kTxEqMaxBands
        || (eq.enabled && eq.bands.size() < kTxEqMinBands)) {
        return refuse("TX EQ needs 4..64 bands and a preamp within +-24 dB");
    }
    for (std::size_t i = 0; i < eq.bands.size(); ++i) {
        const TxEqBand& band = eq.bands[i];
        if (!finiteIn(band.hz, 0.0, nyquist) || !finiteIn(band.gainDb, -kTxEqMaxGainDb, kTxEqMaxGainDb)
            || (i > 0 && band.hz <= eq.bands[i - 1].hz)) {
            return refuse("TX EQ bands must ascend within 0..dspRate/2 Hz, gains within +-24 dB");
        }
    }
    const TxLeveler& lvl = stages.leveler;
    if (!finiteIn(lvl.maxGainDb, 0.0, kTxLevelerMaxGainDb) || lvl.attackMs < 1
        || lvl.attackMs > kTxLevelerMaxAttackMs || lvl.decayMs < 1
        || lvl.decayMs > kTxLevelerMaxDecayMs) {
        return refuse("TX leveler needs max gain 0..20 dB, attack 1..10 ms, decay 1..5000 ms");
    }
    const TxCfc& cfc = stages.cfc;
    if (!finiteIn(cfc.precompDb, 0.0, kTxCfcMaxPrecompDb)
        || !finiteIn(cfc.postEqPreDb, -kTxCfcMaxPostEqDb, kTxCfcMaxPostEqDb)
        || cfc.points.size() > kTxCfcMaxPoints || (cfc.enabled && cfc.points.empty())) {
        return refuse("TX CFC needs 1..64 points, precomp 0..16 dB, post-EQ preamp within +-24 dB");
    }
    for (std::size_t i = 0; i < cfc.points.size(); ++i) {
        const TxCfcPoint& point = cfc.points[i];
        // calc_compG divides by (fmax - F[last]): a point at dspRate/2 is NaN.
        if (!std::isfinite(point.hz) || point.hz <= 0.0 || point.hz >= nyquist
            || (i > 0 && point.hz <= cfc.points[i - 1].hz)
            || !finiteIn(point.compressDb, 0.0, kTxCfcMaxCompressDb)
            || !finiteIn(point.postEqDb, -kTxCfcMaxPostEqDb, kTxCfcMaxPostEqDb)) {
            return refuse("TX CFC points must ascend strictly inside 0..dspRate/2 Hz, "
                          "compression 0..16 dB, post-EQ within +-24 dB");
        }
    }
    if (!finiteIn(stages.compressor.gainDb, 0.0, kTxCompressorMaxGainDb)) {
        return refuse("TX compressor gain must be 0..20 dB");
    }
    return true;
}

bool WdspChannel::txVoiceStagesFitBlock(const TxVoiceStages& stages,
                                        std::size_t dspBlockSize) noexcept
{
    // create_txa's CFC: fsize 4096, overlap 4 (WDSP 2.2.0 TXA.c). A block of
    // at most a quarter of the FFT (incr, 1024) keeps calc_cfcomp on its
    // fsize - bsize delay path. Measured on 2.2.0: 2048 still passes a flat
    // tone, but at fsize - incr delay, and 4096 outputs silence.
    constexpr std::size_t kCfcMaxBlock = 1024;
    return !stages.cfc.enabled
        || (dspBlockSize != 0 && (dspBlockSize & (dspBlockSize - 1)) == 0
            && dspBlockSize <= kCfcMaxBlock);
}

void WdspChannel::applyTxVoiceStagesLocked(const TxVoiceStages& from,
                                           const TxVoiceStages& to) noexcept
{
    const int ch = m_channelId;
    const bool fromCessb = from.compressor.enabled && from.compressor.cessb;
    const bool toCessb = to.compressor.enabled && to.compressor.cessb;

    // Off first, CESSB before the compressor so bp2 never runs without bp1.
    if (fromCessb && !toCessb) {
        SetTXAosctrlRun(ch, 0);
    }
    if (from.compressor.enabled && !to.compressor.enabled) {
        SetTXACompressorRun(ch, 0);
        // A stopped compressor leaves no bypass behind for its next start.
        if (from.compressor.bypassed) {
            SetTXACompressorBypass(ch, 0);
        }
    }
    if (from.cfc.enabled && !to.cfc.enabled) {
        SetTXACFCOMPRun(ch, 0);
        if (from.cfc.postEqEnabled) {
            SetTXACFCOMPPeqRun(ch, 0);
        }
    }
    if (from.leveler.enabled && !to.leveler.enabled) {
        SetTXALevelerSt(ch, 0);
    }
    if (from.eq.enabled && !to.eq.enabled) {
        SetTXAEQRun(ch, 0);
    }
    if (from.phaseRotator.enabled && !to.phaseRotator.enabled) {
        SetTXAPHROTRun(ch, 0);
    }

    // Parameters of every enabled stage: all of them on the off -> on edge,
    // only what changed otherwise (a corner or stage-count change zeroes the
    // all-pass state, so it is not repeated needlessly).
    const TxPhaseRotator& phrot = to.phaseRotator;
    if (phrot.enabled) {
        const bool fresh = !from.phaseRotator.enabled;
        if (fresh || phrot.cornerHz != from.phaseRotator.cornerHz) {
            SetTXAPHROTCorner(ch, phrot.cornerHz);
        }
        if (fresh || phrot.stages != from.phaseRotator.stages) {
            SetTXAPHROTNstages(ch, phrot.stages);
        }
    }
    const TxEq& eq = to.eq;
    if (eq.enabled && (!from.eq.enabled || eq.bands != from.eq.bands
                       || eq.preampDb != from.eq.preampDb)) {
        std::vector<double> f(eq.bands.size() + 1, 0.0);
        std::vector<double> g(eq.bands.size() + 1, 0.0);
        g[0] = eq.preampDb;
        for (std::size_t i = 0; i < eq.bands.size(); ++i) {
            f[i + 1] = eq.bands[i].hz;
            g[i + 1] = eq.bands[i].gainDb;
        }
        SetTXAEQProfile(ch, static_cast<int>(eq.bands.size()), f.data(), g.data());
    }
    const TxLeveler& lvl = to.leveler;
    if (lvl.enabled) {
        const bool fresh = !from.leveler.enabled;
        if (fresh || lvl.maxGainDb != from.leveler.maxGainDb) {
            SetTXALevelerTop(ch, lvl.maxGainDb);
        }
        if (fresh || lvl.attackMs != from.leveler.attackMs) {
            SetTXALevelerAttack(ch, lvl.attackMs);
        }
        if (fresh || lvl.decayMs != from.leveler.decayMs) {
            SetTXALevelerDecay(ch, lvl.decayMs);
        }
    }
    const TxCfc& cfc = to.cfc;
    if (cfc.enabled) {
        const bool fresh = !from.cfc.enabled;
        if (fresh || cfc.points != from.cfc.points) {
            std::vector<double> f, g, e;
            f.reserve(cfc.points.size());
            g.reserve(cfc.points.size());
            e.reserve(cfc.points.size());
            for (const TxCfcPoint& point : cfc.points) {
                f.push_back(point.hz);
                g.push_back(point.compressDb);
                e.push_back(point.postEqDb);
            }
            SetTXACFCOMPprofile(ch, static_cast<int>(f.size()), f.data(), g.data(), e.data());
        }
        if (fresh || cfc.precompDb != from.cfc.precompDb) {
            SetTXACFCOMPPrecomp(ch, cfc.precompDb);
        }
        if (fresh || cfc.postEqPreDb != from.cfc.postEqPreDb) {
            SetTXACFCOMPPrePeq(ch, cfc.postEqPreDb);
        }
        if (fresh || cfc.postEqEnabled != from.cfc.postEqEnabled) {
            SetTXACFCOMPPeqRun(ch, cfc.postEqEnabled ? 1 : 0);
        }
    }
    const TxCompressor& comp = to.compressor;
    if (comp.enabled && (!from.compressor.enabled || comp.gainDb != from.compressor.gainDb)) {
        SetTXACompressorGain(ch, comp.gainDb);
    }
    // Before the run flag: a compressor started bypassed never clips a buffer.
    const bool fromBypass = from.compressor.enabled && from.compressor.bypassed;
    if (comp.enabled && comp.bypassed != fromBypass) {
        SetTXACompressorBypass(ch, comp.bypassed ? 1 : 0);
    }

    // Run flags last, compressor before CESSB.
    if (phrot.enabled && !from.phaseRotator.enabled) {
        SetTXAPHROTRun(ch, 1);
    }
    if (eq.enabled && !from.eq.enabled) {
        SetTXAEQRun(ch, 1);
    }
    if (lvl.enabled && !from.leveler.enabled) {
        SetTXALevelerSt(ch, 1);
    }
    if (cfc.enabled && !from.cfc.enabled) {
        SetTXACFCOMPRun(ch, 1);
    }
    if (comp.enabled && !from.compressor.enabled) {
        SetTXACompressorRun(ch, 1);
    }
    if (toCessb && !fromCessb) {
        SetTXAosctrlRun(ch, 1);
    }
}

bool WdspChannel::setTxVoiceStages(const TxVoiceStages& stages) noexcept
{
    if (m_config.direction != Direction::Transmit
        || !txVoiceStagesValid(stages, m_config.dspSampleRate, nullptr)
        || !txVoiceStagesFitBlock(stages, m_config.dspBlockSize)) {
        return false;
    }
    // Unchanged: return before the fence and g_setupMutex, which the HL2's
    // EP2-pacing I/O thread would otherwise wait on.
    if (stages == m_config.txStages) {
        return true;
    }
    if (!beginControlOperation()) {
        return false;
    }
    {
        // EQ profiles and bp1/bp2 redesigns plan FFTW.
        const std::scoped_lock setupLock(g_setupMutex);
        applyTxVoiceStagesLocked(m_config.txStages, stages);
    }
    m_config.txStages = stages;
    endControlOperation();
    return true;
}

bool WdspChannel::setTxPhaseRotator(const TxPhaseRotator& stage) noexcept
{
    TxVoiceStages next = m_config.txStages;
    next.phaseRotator = stage;
    return setTxVoiceStages(next);
}

bool WdspChannel::setTxEq(const TxEq& stage) noexcept
{
    TxVoiceStages next = m_config.txStages;
    next.eq = stage;
    return setTxVoiceStages(next);
}

bool WdspChannel::setTxLeveler(const TxLeveler& stage) noexcept
{
    TxVoiceStages next = m_config.txStages;
    next.leveler = stage;
    return setTxVoiceStages(next);
}

bool WdspChannel::setTxCfc(const TxCfc& stage) noexcept
{
    TxVoiceStages next = m_config.txStages;
    next.cfc = stage;
    return setTxVoiceStages(next);
}

bool WdspChannel::setTxCompressor(const TxCompressor& stage) noexcept
{
    TxVoiceStages next = m_config.txStages;
    next.compressor = stage;
    return setTxVoiceStages(next);
}

std::optional<WdspChannel::TxPhaseRotatorState> WdspChannel::txPhaseRotatorState() const noexcept
{
    if (m_config.direction != Direction::Transmit || !m_open) {
        return std::nullopt;
    }
    TxPhaseRotatorState s;
    GetTXAPHROTAsymmetry(m_channelId, &s.inPositive, &s.inNegative, &s.inRatio,
                         &s.outPositive, &s.outNegative, &s.outRatio, &s.cornerHz,
                         &s.autoStep);
    return s;
}

std::size_t WdspChannel::outputBlockSize() const noexcept
{
    return m_outputBlockSize;
}

std::size_t WdspChannel::computeOutputBlockSize(const Config& config) noexcept
{
    // Exact: validateConfig() guarantees inputSampleRate > 0 and that
    // inputBlockSize * outputSampleRate is a whole multiple of inputSampleRate.
    return config.inputBlockSize * static_cast<std::size_t>(config.outputSampleRate) /
           static_cast<std::size_t>(config.inputSampleRate);
}

uint64_t WdspChannel::allocationSequenceForTest() noexcept
{
    return wdspPortAllocationSequence();
}

uint64_t WdspChannel::outstandingAllocationsForTest() noexcept
{
    return wdspPortOutstandingAllocations();
}

uint64_t WdspChannel::threadAllocationSequenceForTest() noexcept
{
    return wdspPortThreadAllocationSequence();
}

void WdspChannel::setRxPanelBinauralForTest(int channelId, int binaural) noexcept
{
    // WDSP indexes rxa[] with the id unchecked; -1 is wdspChannelId() before a
    // channel opens.
    if (channelId < 0 || channelId >= kWdspChannelCount)
        return;
    SetRXAPanelBinaural(channelId, binaural);
}

int WdspChannel::openWithExchangeDepthForTest(int channelId, int exchangeDepth) noexcept
{
    // A refusal probe only. A call WDSP would accept would open a channel
    // nothing owns or closes, or rebuild one a live WdspChannel owns, so it is
    // refused here and never reaches WDSP.
    if (channelId >= 0 && channelId < kWdspChannelCount
        && exchangeDepth >= kMinExchangeDepth && exchangeDepth <= kMaxExchangeDepth) {
        return kOpenProbeWouldOpen;
    }
    Config config;
    config.mode = Mode::Wbfm;
    config.wbfmReceive.emplace();
    config.blockForOutput = false;
    config.inputSampleRate = kWbfmInputSampleRate;
    config.dspSampleRate = kWbfmDspSampleRate;
    config.outputSampleRate = kWbfmOutputSampleRate;
    config.inputBlockSize = kWbfmInputBlockSize;
    config.dspBlockSize = kWbfmDspBlockSize;
    // The same lock and setup order as open().
    const std::scoped_lock setupLock(g_setupMutex);
    loadWisdomOnce();
    return openWdspChannel(channelId, config, exchangeDepth);
}

namespace {
std::atomic<bool> g_refuseNextFilterLength {false};
// Consumes the one-shot refusal; false on every shipping open().
bool filterLengthRefusedForTest() noexcept
{
    return g_refuseNextFilterLength.exchange(false, std::memory_order_relaxed);
}
} // namespace

void WdspChannel::refuseNextFilterLengthForTest() noexcept
{
    g_refuseNextFilterLength.store(true, std::memory_order_relaxed);
}

void WdspChannel::setWorkerHandoffPauseForTest(unsigned microseconds) noexcept
{
    wdspPortSetHandoffPauseForTest(microseconds);
}

void WdspChannel::setWorkerHandoffHoldForTest(bool enabled) noexcept
{
    wdspPortSetHandoffHoldForTest(enabled ? 1 : 0);
}

bool WdspChannel::workerHandoffHeldForTest() noexcept
{
    return wdspPortHandoffHeldForTest() != 0;
}

void WdspChannel::setWorkerOutputCopyHoldForTest(bool enabled) noexcept
{
    wdspPortSetOutputCopyHoldForTest(enabled ? 1 : 0);
}

bool WdspChannel::workerOutputCopyHeldForTest() noexcept
{
    return wdspPortOutputCopyHeldForTest() != 0;
}

int WdspChannel::outputSamplesReadyForTest() const noexcept
{
    return GetChannelOutputSamplesForTest(m_channelId);
}

void WdspChannel::synchronizeWorkerForTest() const noexcept
{
    SynchronizeChannelWorkerForTest(m_channelId);
}

bool WdspChannel::pureSignalFeed(int size, double* tx, double* rx) noexcept
{
    if (m_config.direction != Direction::Transmit || size <= 0 || !tx || !rx)
        return false;
    pscc(m_channelId, size, tx, rx);
    return true;
}

bool WdspChannel::pureSignalControl(bool reset, bool mancal, bool automode,
                                    bool turnon) noexcept
{
    if (m_config.direction != Direction::Transmit)
        return false;
    SetPSControl(m_channelId, reset ? 1 : 0, mancal ? 1 : 0, automode ? 1 : 0,
                 turnon ? 1 : 0);
    return true;
}

bool WdspChannel::pureSignalMox(bool mox) noexcept
{
    if (m_config.direction != Direction::Transmit)
        return false;
    SetPSMox(m_channelId, mox ? 1 : 0);
    return true;
}

bool WdspChannel::pureSignalRunCal(bool run) noexcept
{
    if (m_config.direction != Direction::Transmit)
        return false;
    SetPSRunCal(m_channelId, run ? 1 : 0);
    return true;
}

bool WdspChannel::pureSignalConfigure(double hwPeak, int feedbackRateHz, double moxDelaySec,
                                      double loopDelaySec, double txDelaySec) noexcept
{
    if (m_config.direction != Direction::Transmit || feedbackRateHz <= 0)
        return false;
    // Rate first: SetPSFeedbackRate rebuilds both delay lines from the stored
    // tx delay and recomputes the sample counts of the two delays below.
    SetPSFeedbackRate(m_channelId, feedbackRateHz);
    SetPSHWPeak(m_channelId, hwPeak);
    SetPSMoxDelay(m_channelId, moxDelaySec);
    SetPSLoopDelay(m_channelId, loopDelaySec);
    (void)SetPSTXDelay(m_channelId, txDelaySec);
    return true;
}

bool WdspChannel::pureSignalInfo(PureSignalInfo* out) const noexcept
{
    if (m_config.direction != Direction::Transmit || !out)
        return false;
    int info[16] = {};
    GetPSInfo(m_channelId, info);
    double maxTx = 0.0;
    GetPSMaxTX(m_channelId, &maxTx);
    out->feedbackLevel = info[4];
    out->feedbackFresh = (info[0] & 1) == 0;
    out->calibrationCount = info[5];
    out->attempts = info[7];
    out->fileError = info[12];
    out->correcting = info[14] != 0;
    out->state = info[15];
    out->maxTx = maxTx;
    return true;
}

bool WdspChannel::pureSignalSave(const char* path) noexcept
{
    if (m_config.direction != Direction::Transmit || !path)
        return false;
    PSSaveCorr(m_channelId, const_cast<char*>(path));
    return true;
}

bool WdspChannel::pureSignalRestore(const char* path) noexcept
{
    if (m_config.direction != Direction::Transmit || !path)
        return false;
    PSRestoreCorr(m_channelId, const_cast<char*>(path));
    return true;
}

void WdspChannel::restorePureSignalCorrectionForTest(const char* path) const noexcept
{
    // PSRestoreCorr only copies the name; WDSP's signature is just not const.
    PSRestoreCorr(m_channelId, const_cast<char*>(path));
}

std::unique_lock<std::mutex> WdspChannel::fftwSetupLock()
{
    // Forwards, and keeps its name so Hl2Spectrum, AnanPanAnalyzer and
    // wdsp_channel_test need no churn. The lock itself lives in
    // FftwPlannerLock.h; new code outside this class should take
    // fftwPlannerLock() directly rather than reaching through WDSP.
    return AetherSDR::fftwPlannerLock();
}

bool WdspChannel::validateConfig(const Config& config, std::string* error) noexcept
{
    if (config.inputBlockSize == 0 || config.dspBlockSize == 0 ||
        config.inputBlockSize > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        config.dspBlockSize > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        setError(error, "WDSP block sizes must be positive 32-bit values");
        return false;
    }
    if (config.inputSampleRate <= 0 || config.dspSampleRate <= 0 ||
        config.outputSampleRate <= 0) {
        setError(error, "WDSP sample rates must be positive");
        return false;
    }
    if ((config.inputSampleRate % config.dspSampleRate != 0 &&
         config.dspSampleRate % config.inputSampleRate != 0) ||
        (config.outputSampleRate % config.dspSampleRate != 0 &&
         config.dspSampleRate % config.outputSampleRate != 0) ||
        (config.inputBlockSize * static_cast<std::size_t>(config.outputSampleRate)) %
            static_cast<std::size_t>(config.inputSampleRate) != 0) {
        setError(error, "WDSP rates and block sizes must have integral ratios");
        return false;
    }
    if (!std::isfinite(config.filterLowHz) || !std::isfinite(config.filterHighHz) ||
        config.filterLowHz >= config.filterHighHz) {
        setError(error, "WDSP filter edges are invalid");
        return false;
    }
    if (config.amReceive && (config.direction != Direction::Receive
        || (config.mode != Mode::Am && config.mode != Mode::Sam)
        || config.fmReceive || config.wbfmReceive
        || config.filterLowHz > -100 || config.filterHighHz < 100
        || config.filterLowHz < -12000 || config.filterHighHz > 12000)) {
        setError(error, "WDSP AM receive recipe requires a carrier-spanning RF passband");
        return false;
    }
    if (config.fmReceive && (config.direction != Direction::Receive || config.mode != Mode::Fm
        || !std::isfinite(config.fmDeviationHz) || config.fmDeviationHz <= 0.0
        || config.fmDeviationHz >= config.dspSampleRate / 2.0)) {
        setError(error, "WDSP receive FM deviation is invalid for this channel");
        return false;
    }
    if (config.wbfmReceive && (config.fmReceive || config.direction != Direction::Receive
        || config.mode != Mode::Wbfm || config.inputSampleRate != kWbfmInputSampleRate
        || config.dspSampleRate != kWbfmDspSampleRate
        || config.outputSampleRate != kWbfmOutputSampleRate
        || config.inputBlockSize != kWbfmInputBlockSize
        || config.dspBlockSize != kWbfmDspBlockSize
        || config.filterLowHz < -0.45 * config.inputSampleRate
        || config.filterHighHz > 0.45 * config.inputSampleRate
        || !std::isfinite(config.wbfmReceive->outputGain)
        || config.wbfmReceive->outputGain < 0.0 || config.wbfmReceive->outputGain > 1.0
        || (config.wbfmReceive->deemphasis != WbfmReceive::Deemphasis::Us75
            && config.wbfmReceive->deemphasis != WbfmReceive::Deemphasis::Us50))) {
        setError(error, "Invalid WDSP broadcast receive profile");
        return false;
    }
    if (config.direction == Direction::Receive && config.txStages != TxVoiceStages{}) {
        setError(error, "WDSP TX voice stages belong to a transmit channel");
        return false;
    }
    if (config.direction == Direction::Transmit
        && (!txVoiceStagesValid(config.txStages, config.dspSampleRate, error)
            || !txVoiceStagesFitBlock(config.txStages, config.dspBlockSize))) {
        if (error != nullptr && error->empty()) {
            *error = "WDSP CFC needs a power-of-two DSP block of at most 1024";
        }
        return false;
    }
    if (config.direction == Direction::Transmit && config.mode == Mode::Wbfm) {
        setError(error, "WDSP TX does not define a WBFM mode");
        return false;
    }
    // The TXA modulator settings open() pushes; a receive Config never uses them.
    if (config.direction == Direction::Transmit &&
        (!std::isfinite(config.txAmCarrierLevel) || config.txAmCarrierLevel < 0.0 ||
         config.txAmCarrierLevel > 1.0)) {
        setError(error, "WDSP TX AM carrier level must be within [0, 1]");
        return false;
    }
    if (config.direction == Direction::Transmit &&
        (!std::isfinite(config.txFmDeviationHz) ||
         config.txFmDeviationHz < Config::kMinFmDeviationHz ||
         config.txFmDeviationHz > Config::kMaxFmDeviationHz)) {
        setError(error,
            "WDSP TX FM deviation is outside Config::kMinFmDeviationHz..kMaxFmDeviationHz");
        return false;
    }
    // Both directions: filterTaps reaches WDSP through RXASetNC on receive and
    // TXASetNC on transmit, and fircore partitions the same way behind both.
    //
    // THIS IS THE SAME CLAUSE setFilterTaps() APPLIES, deliberately. Without it
    // here, create() and reconfigure() were a second door into exactly the
    // corruption the setter refuses -- see filterTapsArePartitionable() above
    // for the measured cost of walking through it.
    if (!filterTapsArePartitionable(config.filterTaps, config.dspBlockSize)) {
        setError(error,
                 "WDSP filter taps must be a power of two in [256, 16384] and "
                 "an exact multiple of the DSP block size");
        return false;
    }
    // Refused here as well as in setFmDeviation(), because open() pushes the
    // Config value straight into SetRXAFMDeviation, which divides by it — and
    // refused by RANGE, not by sign, for the reason on kMinFmDeviationHz.
    // Direction-gated like the WBFM refusal above it: open() pushes this on
    // the RXA path only, so a transmit Config never reaches the call and has
    // no business being failed by it.
    if (config.direction == Direction::Receive &&
        (!std::isfinite(config.fmDeviationHz) ||
         config.fmDeviationHz < Config::kMinFmDeviationHz ||
         config.fmDeviationHz > Config::kMaxFmDeviationHz)) {
        setError(error,
            "WDSP FM deviation is outside Config::kMinFmDeviationHz..kMaxFmDeviationHz");
        return false;
    }
    // Same door as setApf(), for the same reason as the deviation above: open()
    // pushes these straight into the peaking-filter design.
    if (config.direction == Direction::Receive &&
        !apfParametersValid(config.apfCenterHz, config.apfBandwidthHz, config.apfGain)) {
        setError(error, "WDSP APF centre, bandwidth and gain must be positive and finite");
        return false;
    }
    if (config.direction == Direction::Receive && !std::isfinite(config.agcFixedGainDb)) {
        setError(error, "WDSP AGC fixed gain must be finite");
        return false;
    }
    if (config.analogReceiveDsp) {
        const auto& receive = *config.analogReceiveDsp;
        if (receive.trackingNotches.size() > 32
            || std::ranges::any_of(receive.trackingNotches, [&](const ReceiveNotch& notch) {
                return !std::isfinite(notch.centerHz) || std::abs(notch.centerHz) > config.dspSampleRate
                    || !std::isfinite(notch.widthHz) || notch.widthHz < 200 || notch.widthHz > 12000;
            })) {
            setError(error, "WDSP tracking notch bank is outside its valid range");
            return false;
        }
        if (config.direction != Direction::Receive
            || receive.nrLevel < 0 || receive.nrLevel > 100
            || receive.anfLevel < 0 || receive.anfLevel > 100
            || !std::isfinite(receive.manualNotchCenterHz)
            || std::abs(receive.manualNotchCenterHz) >= config.dspSampleRate / 2.0
            || !std::isfinite(receive.manualNotchWidthHz)
            || receive.manualNotchWidthHz <= 0
            || receive.manualNotchWidthHz >= config.dspSampleRate / 2.0) {
            setError(error, "WDSP analog receive controls are outside their valid range");
            return false;
        }
    }
    if (config.rxPanelMono && config.direction != Direction::Receive) {
        setError(error, "WDSP rxPanelMono is receive-only");
        return false;
    }
    const std::pair<const std::optional<double>&, const char*> panelGains[] = {
        {config.rxPanelGain, "WDSP rxPanelGain must be finite, non-negative and receive-only"},
        {config.fmRxPanelGain, "WDSP fmRxPanelGain must be finite, non-negative and receive-only"},
    };
    for (const auto& [gain, message] : panelGains) {
        if (gain && (config.direction != Direction::Receive
            || !std::isfinite(*gain) || *gain < 0.0)) {
            setError(error, message);
            return false;
        }
    }
    return true;
}

double WdspChannel::rxPanelGainFor(const Config& config, Mode mode) noexcept
{
    if (mode == Mode::Fm && config.fmRxPanelGain) {
        return *config.fmRxPanelGain;
    }
    return config.rxPanelGain.value_or(kWdspDefaultRxPanelGain);
}

int WdspChannel::wdspMode(Mode mode) noexcept
{
    return static_cast<int>(mode);
}

double WdspChannel::noiseBlankerThresholdForLevel(int level) noexcept
{
    const double clamped = std::clamp(static_cast<double>(level), 0.0, 100.0);
    // Geometric from 100 down to 4 — see the header. 0.04 is 4/100, so the
    // exponent form makes the endpoints readable: 100 * 0.04^0 = 100 and
    // 100 * 0.04^1 = 4, with the midpoint at 100 * 0.2 = 20.
    return 100.0 * std::pow(0.04, clamped / 100.0);
}

void WdspChannel::openNoiseBlanker() noexcept
{
    if (m_nbOpen || m_config.direction != Direction::Receive) {
        return;
    }
    // Staging buffers first: processIq() may run the moment the channel starts,
    // and it must never be the thing that sizes them.
    m_nbInterleaved.assign(2 * m_config.inputBlockSize, 0.0);
    m_nbI.assign(m_config.inputBlockSize, 0.0f);
    m_nbQ.assign(m_config.inputBlockSize, 0.0f);

    // Created whether or not the operator has one switched on, so that enabling
    // one later is a run-flag store rather than an allocation on a live channel.
    // Times are pihpsdr's and deskHPSDR's (receiver.c create_anbEXT /
    // create_nobEXT, identical in both); only the threshold is ours to move,
    // because only the threshold has a control above the seam.
    const int runAnb = m_config.noiseBlanker == NoiseBlanker::Impulse ? 1 : 0;
    const int runNob = m_config.noiseBlanker == NoiseBlanker::Advanced ? 1 : 0;
    const double threshold = noiseBlankerThresholdForLevel(m_config.noiseBlankerLevel);
    create_anbEXT(m_channelId,
                  runAnb,
                  static_cast<int>(m_config.inputBlockSize),
                  static_cast<double>(m_config.inputSampleRate),
                  0.0001,   // tau       — signal<->zero transition time
                  0.0001,   // hangtime  — hold at zero after the impulse
                  0.0001,   // advtime   — blank this far ahead of it
                  0.05,     // backtau   — averaging time for the trigger level
                  threshold);
    // Same numbers in the same order, with the fill mode NOB adds. Deliberately
    // the same: a switch between the two blankers is meant to change what fills
    // the window, not how the impulse is detected, so the detector's four times
    // and its trigger stay put.
    create_nobEXT(m_channelId,
                  runNob,
                  static_cast<int>(m_config.noiseBlankerFill),
                  static_cast<int>(m_config.inputBlockSize),
                  static_cast<double>(m_config.inputSampleRate),
                  0.0001,   // slewtime — nobII names tau this way
                  0.0001,   // hangtime
                  0.0001,   // advtime
                  0.05,     // backtau
                  threshold);
    m_nbOpen = true;
    m_nbKind.store(m_config.noiseBlanker, std::memory_order_relaxed);
    m_nbActive.store(m_config.noiseBlanker != NoiseBlanker::Off,
                     std::memory_order_relaxed);
}

void WdspChannel::closeNoiseBlanker() noexcept
{
    if (!m_nbOpen) {
        return;
    }
    m_nbActive.store(false, std::memory_order_relaxed);
    m_nbKind.store(NoiseBlanker::Off, std::memory_order_relaxed);
    destroy_anbEXT(m_channelId);
    destroy_nobEXT(m_channelId);
    m_nbOpen = false;
}

bool WdspChannel::setNoiseBlanker(NoiseBlanker kind, int level,
                                  NoiseBlankerFill fill) noexcept
{
    if (m_config.direction != Direction::Receive) {
        return false;
    }
    if (!beginControlOperation()) {
        return false;
    }
    m_config.noiseBlanker = kind;
    m_config.noiseBlankerLevel = std::clamp(level, 0, 100);
    m_config.noiseBlankerFill = fill;
    if (m_nbOpen) {
        const double threshold =
            noiseBlankerThresholdForLevel(m_config.noiseBlankerLevel);
        SetEXTANBThreshold(m_channelId, threshold);
        SetEXTNOBThreshold(m_channelId, threshold);
        SetEXTNOBMode(m_channelId, static_cast<int>(fill));
        // Flush BEFORE running, and only the stage being started. Whatever its
        // delay line holds is a fragment of the last enabled period, and on the
        // HL2 that can be a transmit-era gap; playing it out is an audible tick
        // at the exact moment the operator asked for less noise. The stage being
        // STOPPED is not flushed: it is about to stop being read, and flushing it
        // would only cost time on the control path.
        if (kind == NoiseBlanker::Impulse) {
            flush_anbEXT(m_channelId);
        } else if (kind == NoiseBlanker::Advanced) {
            flush_nobEXT(m_channelId);
        }
        // processIq feeds only the chosen stage, which is what keeps the two
        // exclusive; the run flags only follow the kind.
        SetEXTANBRun(m_channelId, kind == NoiseBlanker::Impulse ? 1 : 0);
        SetEXTNOBRun(m_channelId, kind == NoiseBlanker::Advanced ? 1 : 0);
    }
    m_nbKind.store(m_nbOpen ? kind : NoiseBlanker::Off, std::memory_order_relaxed);
    m_nbActive.store(kind != NoiseBlanker::Off && m_nbOpen,
                     std::memory_order_relaxed);
    endControlOperation();
    return true;
}

void WdspChannel::setNoiseBlankerHold(bool hold) noexcept
{
    // No beginControlOperation(): called from the processIq() thread on a TX
    // edge, where the handshake would deadlock. The atomic is read on the next
    // block. No flush is scheduled; the hold makes processIq skip the blanker so
    // its average survives TX. The only flush_anbEXT is in setNoiseBlanker, on
    // enable (#5499).
    m_nbHold.store(hold, std::memory_order_relaxed);
}

namespace { bool filterLengthRefusedForTest() noexcept; }

// Undo a partial open() after OpenChannel succeeded. m_open is still false,
// so close() would skip this. Also drops the receive state open() built, so a
// rollback to a non-WBFM configuration cannot inherit a WBFM stage. The
// channel was opened stopped and the blanker is not open yet. Caller holds
// g_setupMutex.
void WdspChannel::abandonOpenLocked(const char* reason) noexcept
{
    CloseChannel(m_channelId);
    m_wbfm.reset();
    m_wbfmStereo.store(-1, std::memory_order_relaxed);
    m_wbfmReception.reset();
    m_openFailure = reason;
}

bool WdspChannel::open() noexcept
{
    const std::scoped_lock setupLock(g_setupMutex);
    m_filterChangeSlewArmed = false;   // OpenChannel takes the ramp from m_config
    loadWisdomOnce();   // import cached FFTW wisdom so PATIENT plans don't re-measure
    const bool preparedWbfm = m_config.wbfmReceive && !m_config.blockForOutput;
    if (openWdspChannel(m_channelId, m_config,
                        preparedWbfm ? std::optional<int>(kPreparedWbfmExchangeDepth)
                                     : std::nullopt) == 0) {
        // OpenChannel refuses block sizes and rates whose derived sizes or
        // exchange ring do not divide (channel.c), and an exchange depth
        // outside 2..8. validateConfig() does not repeat that arithmetic.
        m_openFailure = "WDSP refused to open the channel: its block sizes, rates or "
                        "exchange depth do not fit";
        return false;
    }
    if (m_config.direction == Direction::Receive) {
        SetRXAMode(m_channelId, wdspMode(m_config.mode));
        if (m_config.fmReceive) {
            // Upstream RX panel gain defaults to 4 and the FM limiter is off.
            // Together with FM de-emphasis this clips valid modulation at
            // unity monitor gain. Normalize inside the FM chain, including
            // pre-monitor taps. FM bypasses the main RX AGC.
            SetRXAPanelGain1(m_channelId, 1.0);
        }
        if (m_config.fmReceive || m_config.fmLimiter) {
            // close() frees the fmd stage, so the limiter is pushed on every open.
            SetRXAFMLimGain(m_channelId, 0.0);
            SetRXAFMLimRun(m_channelId, 1);
        }
        // A set rxPanelGain wins over the FmReceive value above; in FM, a set
        // fmRxPanelGain wins over both.
        if (m_config.rxPanelGain) {
            SetRXAPanelGain1(m_channelId, *m_config.rxPanelGain);
        }
        if (m_config.fmRxPanelGain) {
            SetRXAPanelGain1(m_channelId, rxPanelGainFor(m_config, m_config.mode));
        }
        if (m_config.rxPanelMono) {
            SetRXAPanelBinaural(m_channelId, 0);
        }
        if (m_config.wbfmReceive) {
            m_wbfm = std::make_unique<WbfmState>(m_config);
            SetRXAWBFMDiscriminatorCompensation(m_channelId, 1);
            SetRXAWBFMForceMono(m_channelId, m_config.wbfmReceive->forceMono ? 1 : 0);
            SetRXAWBFMdmph(m_channelId, 1,
                m_config.wbfmReceive->deemphasis == WbfmReceive::Deemphasis::Us50 ? 1 : 0);
            m_wbfmStereo.store(0, std::memory_order_relaxed);
            m_wbfmReception.reset();
        } else {
            // AMD emits carrier/DC along with modulation. Its post-detector
            // filter selects positive audio (gain two in RXAbp1Check); the NBP
            // retains the independent signed RF cuts ahead of the detector.
            SetRXABandpassFreqs(m_channelId, m_config.amReceive ? 50.0 : m_config.filterLowHz,
                m_config.amReceive ? std::max(-m_config.filterLowHz, m_config.filterHighHz)
                                   : m_config.filterHighHz);
            RXANBPSetFreqs(m_channelId, m_config.filterLowHz, m_config.filterHighHz);
        }
        if (m_config.amReceive) {
            SetRXAAMDSBMode(m_channelId, 0);
            SetRXAAMDFadeLevel(m_channelId, 1);
        }
        applyRxAgc(m_channelId, m_config.agcMode, m_config.maximumAgcGainDb,
                   m_config.agcSlopeDb, m_config.agcFixedGainDb);
        // Filter length / phase mode. RXASetNC internally stops and restarts
        // the channel (SetChannelState 0 then restore), so it is control-path
        // work — safe here inside open(), never from processIq().
        if (RXASetNC(m_channelId, m_config.filterTaps) != AETHER_WDSP_OK
            || filterLengthRefusedForTest()) {
            // validateConfig() admits only lengths WDSP accepts, so this is a
            // vendored-code mismatch.
            abandonOpenLocked("WDSP refused the channel's filter length");
            return false;
        }
        RXASetMP(m_channelId, m_config.minimumPhase ? 1 : 0);
        // The fmd stage is built by create_rxa with a hard 5000.0 and freed
        // again by close(), so this has to be re-pushed on every open or a
        // reconfigure() silently returns the operator to a 5 kHz assumption.
        SetRXAFMDeviation(m_channelId, m_config.fmDeviationHz);
        // Same reason again: create_rxa builds all three squelch stages with
        // run = 0 and close() frees them, so a reconfigure() would otherwise
        // open the operator's squelch without anything saying so.
        applySquelchLocked(m_config.mode);
        // close() frees the peaking stages, so the APF is re-pushed on every
        // open. The selection is stated, not inherited: everything here assumes
        // the double-pole (its centre divide, calc_dpole_nc sizing, the mode-2
        // I-into-Q copy that lets one positive centre serve CWL and CWU).
        SetRXASPCWSelection(m_channelId, kApfSelectionDoublePole);
        SetRXASPCWFreq(m_channelId, m_config.apfCenterHz);
        SetRXASPCWBandwidth(m_channelId, m_config.apfBandwidthHz);
        SetRXASPCWGain(m_channelId, m_config.apfGain);
        SetRXASPCWRun(m_channelId, m_config.apfEnabled ? 1 : 0);
        if (m_config.analogReceiveDsp) {
            const auto& receive = *m_config.analogReceiveDsp;
            SetRXAANRVals(m_channelId, 64, 16, lmsGainForLevel(receive.nrLevel), 0.1);
            SetRXAANFVals(m_channelId, 64, 16, lmsGainForLevel(receive.anfLevel), 0.1);
            SetRXAANRRun(m_channelId, receive.nrEnabled ? 1 : 0);
            SetRXAANFRun(m_channelId, receive.anfEnabled ? 1 : 0);
            RXANBPSetTuneFrequency(m_channelId, 0.0);
            int notchIndex = 0;
            for (const auto& notch : receive.trackingNotches) {
                if (RXANBPAddNotch(m_channelId, notchIndex++, notch.centerHz,
                                  notch.widthHz, notch.active ? 1 : 0) != 0) {
                    CloseChannel(m_channelId); return false;
                }
            }
            if (receive.manualNotchEnabled) {
                if (RXANBPAddNotch(m_channelId, notchIndex++, receive.manualNotchCenterHz,
                                  receive.manualNotchWidthHz, 1) != 0) {
                    CloseChannel(m_channelId);
                    return false;
                }
            }
            // A real AM audio tone occupies both RF sidebands. The mirror is
            // part of the manual control, leaving all tracking slots available.
            if (m_config.amReceive && receive.manualNotchEnabled
                && RXANBPAddNotch(m_channelId, notchIndex, -receive.manualNotchCenterHz,
                                 receive.manualNotchWidthHz, 1) != 0) {
                CloseChannel(m_channelId);
                return false;
            }
            RXANBPSetNotchesRun(m_channelId,
                receive.manualNotchEnabled || !receive.trackingNotches.empty() ? 1 : 0);
        } else {
            // close() frees the ANR and ANF stages; restore a live caller's requests.
            if (m_liveNrSet) {
                SetRXAANRVals(m_channelId, 64, 16, lmsGainForLevel(m_liveNrLevel), 0.1);
                SetRXAANRRun(m_channelId, m_liveNrEnabled ? 1 : 0);
            }
            if (m_liveAnfSet) {
                SetRXAANFVals(m_channelId, 64, 16, lmsGainForLevel(m_liveAnfLevel), 0.1);
                SetRXAANFRun(m_channelId, m_liveAnfEnabled ? 1 : 0);
            }
        }
    } else {
        SetTXAMode(m_channelId, wdspMode(m_config.mode));
        SetTXABandpassFreqs(m_channelId, m_config.filterLowHz, m_config.filterHighHz);
        // Pushed in every transmit mode: a later setMode() into AM or FM must
        // find them set, and SetTXAMode touches neither.
        SetTXAAMCarrierLevel(m_channelId, m_config.txAmCarrierLevel);
        SetTXAFMDeviation(m_channelId, m_config.txFmDeviationHz);
        // CTCSS encode off, unconditionally: create_txa() builds fmmod with
        // ctcss_run = 1 (100 Hz, level 0.10), and no host-modulated radio here
        // has a tone-encode control to carry a value in Config.
        SetTXACTCSSRun(m_channelId, 0);
        // The transmit mirror of RXASetNC / RXASetMP above. With the defaults
        // (2048, linear) this changes nothing: create_txa already builds 2048.
        if (TXASetNC(m_channelId, m_config.filterTaps) != AETHER_WDSP_OK
            || filterLengthRefusedForTest()) {
            abandonOpenLocked("WDSP refused the channel's filter length");
            return false;
        }
        TXASetMP(m_channelId, m_config.minimumPhase ? 1 : 0);
        // Disabled stages get no call here: the default is create_txa()'s.
        applyTxVoiceStagesLocked(TxVoiceStages{}, m_config.txStages);
    }
    // Cache what this open measured, right now, while we still hold the setup
    // lock -- a kill or a crash before exit must not throw the measurement away.
    // Bounded planner => rushed plans => do not publish them. See
    // plannerTimeLimitSeconds(): this cache is shared with the running app, so
    // a test run that exported would degrade the operator's next connect.
    if (!plannerIsBounded()) {
        exportWisdomNow();
        armWisdomExportOnce();   // and again at exit, for later setMode/setFilter plans
    }
    // Before the channel starts, so the first block through processIq() finds
    // its staging buffers sized and the stage already created.
    openNoiseBlanker();
    // Fully configured -- now run. dmode 0: nothing to flush on the way up.
    SetChannelState(m_channelId, 1, 0);
    m_running.store(true, std::memory_order_relaxed);
    m_open = true;
    return true;
}

void WdspChannel::close() noexcept
{
    if (!m_open) {
        return;
    }
    // Teardown, the only CloseChannel in the process. Stop first: closing a
    // running channel frees buffers under the mute ramp and skips the flush.
    // dmode 1 here: nothing clocks the channel behind the control fence, so the
    // wait hits WDSP's 100 ms timeout, whose branch force-clears exchange,
    // flushflag and slew.downflag as CloseChannel wants (dmode 0 skips that).
    // Already-stopped is benign: pre_main_destroy/build and destroy_iobuffs reset
    // them. WDSP 2.2.0 runs the flushChannel handshake in pre_main_destroy
    // (runCloseAfterStoppedClockingTest). Outside g_setupMutex (per-channel state
    // only), so N closes don't serialise N timeouts.
    SetChannelState(m_channelId, 0, 1);
    m_running.store(false, std::memory_order_relaxed);
    {
        const std::scoped_lock setupLock(g_setupMutex);
        // Refuses only a channel id that is not open, which m_open rules out.
        CloseChannel(m_channelId);
        // After the channel has stopped and drained: while it is still running
        // a callback can be inside processIq(), and destroying the stage under
        // one frees the delay line out from under xanb().
        closeNoiseBlanker();
        m_wbfm.reset();
        m_wbfmStereo.store(-1, std::memory_order_relaxed);
        m_wbfmReception.reset();
    }
    m_open = false;
}

bool WdspChannel::beginControlOperation() noexcept
{
    // Test hook — see refuseControlOperationsForTest().
    if (m_refuseControlForTest.load(std::memory_order_relaxed) != 0) {
        m_refuseControlForTest.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    bool expected = false;
    if (!m_controlOperation.compare_exchange_strong(expected, true,
                                                    std::memory_order_seq_cst)) {
        return false;
    }
    if (m_callbacksInFlight.load(std::memory_order_seq_cst) != 0) {
        m_controlOperation.store(false, std::memory_order_seq_cst);
        return false;
    }
    return true;
}

void WdspChannel::endControlOperation() noexcept
{
    m_controlOperation.store(false, std::memory_order_seq_cst);
}
