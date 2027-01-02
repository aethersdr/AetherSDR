#include "DesktopPd.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <numbers>
extern "C" {
#include "pd_core.h"
#include "pd_align.h"
#include "pd_eq.h"
#include "pd_acquire.h"
}

namespace AetherSDR {
namespace {
std::atomic_flag channelOwned{};
constexpr int kBlock = 512;
constexpr int kDelay = 9600;
constexpr int kTrain = 24064;
constexpr double kPeak = .7;
constexpr double kFloor = kPeak * kPeak * 1e-4;
using PairBuffer = std::array<double, 2 * kBlock>;

// Candidate aefb55479 pd_waveform.c analytic filter and feedback decimator.
constexpr int kTaps = 127;
constexpr int kRate = 24000;
typedef struct {
    double hr[kTaps], hi[kTaps];   // complex taps
    double z[kTaps];              // real input history
    int pos;
} Passband;

// Complex band-pass for USB: a low-pass of half-width (hi-lo)/2 shifted to
// the band's centre. Fed a real signal, it outputs the analytic signal of
// the band lo..hi, which is upper-sideband I/Q.
static void initPassband(Passband* f, double lo, double hi)
{
    *f = {};
    double fc = (hi - lo) / 2 / kRate, f0 = (hi + lo) / 2 / kRate, sum = 0;
    double lp[kTaps];
    for (int n = 0; n < kTaps; n++) {
        int m = n - (kTaps - 1) / 2;
        double s = m == 0 ? 2 * fc : sin(2 * std::numbers::pi * fc * m) / (std::numbers::pi * m);
        double w = 0.42 - 0.5 * cos(2 * std::numbers::pi * n / (kTaps - 1)) + 0.08 * cos(4 * std::numbers::pi * n / (kTaps - 1));
        lp[n] = s * w;
        sum += lp[n];
    }
    for (int n = 0; n < kTaps; n++) {
        int m = n - (kTaps - 1) / 2;
        f->hr[n] = lp[n] / sum * cos(2 * std::numbers::pi * f0 * m);
        f->hi[n] = lp[n] / sum * sin(2 * std::numbers::pi * f0 * m);
    }
}

static void stepPassband(Passband* f, double x, double* i, double* q)
{
    f->z[f->pos] = x;
    double si = 0, sq = 0;
    int k = f->pos;
    for (int n = 0; n < kTaps; n++) {
        si += f->hr[n] * f->z[k];
        sq += f->hi[n] * f->z[k];
        k = k == 0 ? kTaps - 1 : k - 1;
    }
    f->pos = (f->pos + 1) % kTaps;
    // The real input's positive-frequency half carries half its amplitude.
    *i = 2 * si;
    *q = 2 * sq;
}

typedef struct {
    double h[kTaps];
    double zi[kTaps], zq[kTaps];
    int pos, phase, factor;
    double nco, step;            // feedback mix, radians
} Decimator;

// Mixes DAX IQ to the transmit frequency and decimates it to 24 kHz.
static void initDecimator(Decimator* d, int in_rate, double shift_hz)
{
    *d = {};
    d->factor = in_rate / kRate;
    if (d->factor < 1) {
        d->factor = 1;
    }
    double fc = 10000.0 / in_rate, sum = 0;
    for (int n = 0; n < kTaps; n++) {
        int m = n - (kTaps - 1) / 2;
        double s = m == 0 ? 2 * fc : sin(2 * std::numbers::pi * fc * m) / (std::numbers::pi * m);
        double w = 0.42 - 0.5 * cos(2 * std::numbers::pi * n / (kTaps - 1)) + 0.08 * cos(4 * std::numbers::pi * n / (kTaps - 1));
        d->h[n] = s * w;
        sum += d->h[n];
    }
    for (int n = 0; n < kTaps; n++) {
        d->h[n] /= sum;
    }
    d->step = -2 * std::numbers::pi * shift_hz / in_rate;
}

// Returns 1 and writes one 24 kHz sample when one is due.
static int stepDecimator(Decimator* d, double i, double q, double* oi, double* oq)
{
    double c = cos(d->nco), s = sin(d->nco);
    d->nco = fmod(d->nco + d->step, 2 * std::numbers::pi);
    d->zi[d->pos] = i * c - q * s;
    d->zq[d->pos] = i * s + q * c;
    int k = d->pos;
    d->pos = (d->pos + 1) % kTaps;
    if (++d->phase < d->factor) {
        return 0;
    }
    d->phase = 0;
    double si = 0, sq = 0;
    for (int n = 0; n < kTaps; n++) {
        si += d->h[n] * d->zi[k];
        sq += d->h[n] * d->zq[k];
        k = k == 0 ? kTaps - 1 : k - 1;
    }
    *oi = si;
    *oq = sq;
    return 1;
}

}

struct DesktopPd::Engine {
    std::unique_ptr<pd_core, decltype(&pd_core_destroy)> core{pd_core_create(kRate, kBlock, kPeak), pd_core_destroy};
    std::unique_ptr<pd_align, decltype(&pd_align_destroy)> align{pd_align_create(kDelay, kDelay + 2560), pd_align_destroy};
    std::unique_ptr<pd_eq, decltype(&pd_eq_destroy)> eq{pd_eq_create(31), pd_eq_destroy};
    std::unique_ptr<pd_acquire, decltype(&pd_acquire_destroy)> worker{
        pd_acquire_create_with_eq(kDelay, kTrain, kRate, 31), pd_acquire_destroy};
    Passband mod{};
    LossPolicy policy{LossPolicy::BenchAbort};
    std::complex<double> ratio{1, 0};
    int fadeLeft{};
    static constexpr int kFade = kRate / 200;
    Decimator decimator{};
    State state{State::Idle};
    std::uint64_t key{}, sent{}, received{}, paired{};
    std::array<double, 2 * kTrain> tx{}, rx{};
    std::array<SampleBlock, 8> history{};
    PairBuffer samples{};
    int collected{}, settle{kRate}, weak{};
    bool pending{};

    bool fail()
    {
        state = State::Fault;
        pd_core_pause(core.get(), 0);
        return false;
    }

    bool degrade()
    {
        if (policy == LossPolicy::BenchAbort || state == State::Fault) {
            return fail();
        }
        if (state != State::Degraded) {
            fadeLeft = kFade;
            pd_core_pause(core.get(), 0);
            state = State::Degraded;
        }
        return false;
    }

    bool train(const PairBuffer& drive)
    {
        if (state == State::Bypass) {
            return true;
        }
        PairBuffer x{}, y{};
        int count = kBlock;
        const bool acquiring = state == State::Acquiring;
        if (acquiring) {
            if (settle > 0) {
                settle -= kBlock;
                return true;
            }
            if (pending) {
                pd_acquire_result result{};
                const int ready = pd_acquire_take(worker.get(), key, &result);
                if (!ready) {
                    return true;
                }
                pending = false;
                collected = 0;
                if (ready != 1 || result.delay < PD_ALIGN_MIN_DELAY || result.delay > kDelay) {
                    return degrade();
                }
                pd_align_apply_estimate(align.get(), result.delay, result.envelope_correlation,
                                        result.phase_correlation, result.offset_hz, kRate);
                state = State::Equalizing;
                settle = kRate / 2;
                return true;
            }
            x = drive;
            y = samples;
        } else {
            count = pd_align_push(align.get(), drive.data(), samples.data(), kBlock, x.data(), y.data());
            if (count <= 0) {
                return true;
            }
            const bool signal = pd_align_signal_present(align.get());
            if (signal && pd_align_coherence(align.get()) < .9) {
                if (state == State::Correcting || ++weak >= 8) {
                    return degrade();
                }
                return true;
            }
            if (signal) {
                weak = 0;
            }
            if (state != State::Equalizing) {
                PairBuffer a{}, b{};
                const int n = pd_eq_apply(eq.get(), x.data(), y.data(), count, a.data(), b.data());
                if (signal && n > 0) {
                    pd_core_calibrate(core.get(), a.data(), b.data(), n);
                }
                state = pd_core_correcting(core.get()) ? State::Correcting : State::Learning;
                return true;
            }
            if (settle > 0) {
                if (signal) {
                    settle -= count;
                }
                return true;
            }
            if (pending) {
                const int ready = pd_acquire_take_eq(worker.get(), key, eq.get());
                if (!ready) {
                    return true;
                }
                if (ready != 1 || !(pd_eq_residual(eq.get()) < .1)) {
                    return degrade();
                }
                state = State::Learning;
                return true;
            }
        }
        const int target = acquiring ? kDelay + 8192 : kTrain;
        const int n = std::min(count, target - collected);
        std::copy_n(x.begin(), 2 * n, tx.begin() + 2 * collected);
        std::copy_n(y.begin(), 2 * n, rx.begin() + 2 * collected);
        collected += n;
        if (collected == target) {
            double energy = 0;
            for (int i = 0; i < 2 * target; ++i) {
                energy += tx[i] * tx[i];
            }
            if (energy < kFloor * target) {
                return degrade();
            }
            pending = (acquiring ? pd_acquire_submit : pd_acquire_submit_eq)(
                worker.get(), key, tx.data(), rx.data(), target);
            return pending || degrade();
        }
        return true;
    }
};

DesktopPd::DesktopPd() = default;
DesktopPd::~DesktopPd() { stop(); }

void DesktopPd::stop()
{
    if (m_engine) {
        m_visible.store(0);
        if (m_engine->core) {
            pd_core_pause(m_engine->core.get(), 0);
        }
        m_engine.reset();
        channelOwned.clear();
    }
}

bool DesktopPd::start(std::uint64_t session, bool lower, double shift, bool learn, LossPolicy policy)
{
    if (m_engine || !session || !std::isfinite(shift) || std::abs(shift) > 14000) {
        return false;
    }
    if (session <= m_lastSession || channelOwned.test_and_set()) {
        return false;
    }
    m_lastSession = session;
    m_engine = std::make_unique<Engine>();
    Engine& e = *m_engine;
    if (!e.core || !e.align || !e.worker || !e.eq || !pd_align_set_reference_floor(e.align.get(), kFloor)) {
        stop();
        return false;
    }
    e.key = session;
    m_visible.store(session);
    initPassband(&e.mod, lower ? -2800 : 200, lower ? -200 : 2800);
    e.policy = policy;
    initDecimator(&e.decimator, kRate * 2, shift);
    pd_core_set_keyed(e.core.get(), 1);
    e.state = learn ? State::Acquiring : State::Bypass;
    return true;
}

bool DesktopPd::lostFeedback(std::uint64_t session)
{
    if (!m_engine || m_engine->key != session) {
        return false;
    }
    m_engine->degrade();
    return m_engine->state == State::Degraded;
}

bool DesktopPd::observe(std::uint64_t session, bool radioApd, bool nativePd, bool rad2, bool pathChanged)
{
    if (!m_engine || m_engine->key != session || m_engine->state == State::Fault) {
        return false;
    }
    if (radioApd || nativePd || rad2) {
        return m_engine->fail();
    }
    return !pathChanged || lostFeedback(session);
}

bool DesktopPd::process(std::uint64_t session, std::int64_t arrivalNs, const Audio& mic, SampleBlock& drive)
{
    drive = {};
    if (!m_engine || session != m_engine->key || m_engine->state == State::Fault) {
        return false;
    }
    Engine& e = *m_engine;
    if (arrivalNs < 0) {
        return e.fail();
    }
    if (e.sent - e.paired >= e.history.size() && !lostFeedback(session)) {
        return e.fail();
    }
    std::array<double, 256> iq{};
    for (size_t i = 0; i < mic.size(); ++i) {
        if (!std::isfinite(mic[i]) || std::abs(mic[i]) > 4) {
            return e.fail();
        }
        double x, y;
        stepPassband(&e.mod, mic[i], &x, &y);
        const double scale = kPeak / std::max(kPeak, std::hypot(x, y));
        iq[i * 2] = x * scale;
        iq[i * 2 + 1] = y * scale;
    }
    const auto clean = iq;
    if (e.state == State::Degraded) {
        // Decay the last bounded complex gain, without using any stale curve.
        for (size_t i = 0; i < mic.size() && e.fadeLeft; ++i) {
            const double weight = double(e.fadeLeft--) / Engine::kFade;
            const std::complex<double> sample(clean[2 * i], clean[2 * i + 1]);
            const auto value = sample * (1. + weight * (e.ratio - 1.));
            iq[2 * i] = value.real();
            iq[2 * i + 1] = value.imag();
        }
    } else if (e.state != State::Bypass) {
        pd_core_correct(e.core.get(), iq.data(), mic.size());
    }
    SampleBlock output{session, e.sent, arrivalNs};
    for (size_t i = 0; i < mic.size(); ++i) {
        const double x = iq[i * 2], y = iq[i * 2 + 1];
        const double a = std::hypot(x, y);
        if (!std::isfinite(a)) {
            return e.fail();
        }
        // Offline normalized ceilings. No conversion to watts is implied.
        const double limit = std::min(kPeak, 1.2 * std::hypot(clean[2 * i], clean[2 * i + 1]));
        const double scale = a > limit ? limit / a : 1.;
        output.iq[i] = {float(x * scale), float(y * scale)};
        const std::complex<double> original(clean[2 * i], clean[2 * i + 1]);
        if (e.state != State::Degraded && std::norm(original) > kFloor) {
            e.ratio = std::complex<double>(output.iq[i]) / original;
        }
    }
    e.history[e.sent % e.history.size()] = drive = output;
    ++e.sent;
    return true;
}

bool DesktopPd::feedback(const SampleBlock& raw)
{
    if (!m_engine || raw.session != m_engine->key || m_engine->state == State::Fault) {
        return false;
    }
    Engine& e = *m_engine;
    if (e.state == State::Degraded) {
        return false;
    }
    if (raw.index != e.received || raw.arrivalNs < 0 || e.received >= 2 * e.sent) {
        return e.degrade();
    }
    int pos = int(e.received % 8) * 128;
    for (const auto& sample : raw.iq) {
        // The synthetic sampler uses normalized complex full scale.
        if (!(std::abs(sample) < 1.f)) {
            return e.degrade();
        }
        if (stepDecimator(&e.decimator, sample.real(), sample.imag(), &e.samples[pos], &e.samples[pos + 1])) {
            pos += 2;
        }
    }
    m_monitor.push(SampleBlock(raw));
    if (++e.received % 8 != 0) {
        return true;
    }
    PairBuffer drive{};
    int offset = 0;
    for (int i = 0; i < 4; ++i) {
        const SampleBlock& block = e.history[e.paired % e.history.size()];
        if (block.session != e.key || block.index != e.paired) {
            return e.fail();
        }
        for (const auto& sample : block.iq) {
            drive[offset++] = sample.real();
            drive[offset++] = sample.imag();
        }
        ++e.paired;
    }
    return e.train(drive);
}

DesktopPd::Status DesktopPd::status() const
{
    if (!m_engine) {
        return {};
    }
    const Engine& e = *m_engine;
    int counts[16]{};
    return {e.state, pd_align_delay(e.align.get()), pd_align_coherence(e.align.get()),
            pd_eq_residual(e.eq.get()), pd_core_fits(e.core.get()), pd_core_fit_flags(e.core.get()),
            pd_core_collection_counts(e.core.get(), counts), pd_core_rejected_fits(e.core.get())};
}
}
