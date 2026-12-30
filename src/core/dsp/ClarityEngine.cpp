#include "core/dsp/ClarityEngine.h"

#include "core/dsp/FftwPlannerLock.h"

#include <QCryptographicHash>
#include <QtEndian>

#include <fftw3.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <numeric>
#include <tuple>
#include <utility>

namespace AetherSDR {

namespace {

constexpr double kPi = 3.14159265358979323846;

// The file: 8 bytes of magic, version, header size, SHA-256 of everything
// after it, then the fields read in parse(), then little-endian float32s.
constexpr char kMagic[] = "AECLARTY";
constexpr qsizetype kDigestAt = 16;
constexpr qsizetype kFieldsAt = 48;
constexpr qsizetype kHeaderBytes = 128;
constexpr float kMaxWeight = 1.0e4f;

// The gain law, as trained.
constexpr double kPowerFloor = 1.0e-9;
constexpr double kFeatureScaleDb = 12.0;
constexpr double kFeatureLevelOffsetDb = 20.0;
constexpr double kBandRangeDb = 15.0;
constexpr double kBandSlope = 3.0;
constexpr double kOverallRangeDb = 20.0;
constexpr double kOverallSlope = 2.0;
constexpr double kEvenOut = 0.6;
constexpr double kEvenOutMinDb = -10.0;
constexpr double kEvenOutMaxDb = 18.0;

constexpr double kFlushBelow = 1.0e-30;
constexpr std::int64_t kUnity = std::int64_t{1} << 30;

double besselI0(double x)
{
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 60; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}

// A Kaiser-windowed sinc at 4 kHz for 48 kHz audio, unity at DC. Down, the
// prototype's (beta 5). Up, a deeper stop band in the same length: the signal
// ends below 3 kHz and its images start at 5.1 kHz, so there is room for it.
constexpr double kDownBeta = 5.0;
constexpr double kUpBeta = 9.0;

// Where a complex band-pass is 6 dB below its peak, to the nearest 5 Hz.
std::pair<int, int> passBand(const std::vector<double>& tapsRe, const std::vector<double>& tapsIm)
{
    constexpr int kStepHz = 5;
    std::vector<double> magnitude;
    for (int hz = 0; hz <= ClarityModel::kSampleRate / 2; hz += kStepHz) {
        std::complex<double> sum{};
        std::complex<double> phasor{1.0, 0.0};
        const auto step = std::polar(1.0, -2.0 * kPi * hz / ClarityModel::kSampleRate);
        for (std::size_t n = 0; n < tapsRe.size(); ++n) {
            sum += std::complex<double>(tapsRe[n], tapsIm[n]) * phasor;
            phasor *= step;
        }
        magnitude.push_back(std::abs(sum));
    }
    const double half = 0.5 * *std::max_element(magnitude.begin(), magnitude.end());
    const auto passes = [half](double m) { return m >= half; };
    const auto low = std::find_if(magnitude.begin(), magnitude.end(), passes);
    const auto high = std::find_if(magnitude.rbegin(), magnitude.rend(), passes);
    // The step nearer half amplitude, on either side of the crossing.
    const auto nearest = [&](auto inside, auto outside) {
        return std::abs(*outside - half) < std::abs(*inside - half);
    };
    int lowAt = static_cast<int>(low - magnitude.begin());
    int highAt = static_cast<int>(magnitude.rend() - high) - 1;
    lowAt -= lowAt > 0 && nearest(low, low - 1) ? 1 : 0;
    highAt += high != magnitude.rbegin() && nearest(high, high - 1) ? 1 : 0;
    return {lowAt * kStepHz, highAt * kStepHz};
}

template <int kTaps>
std::array<double, kTaps> lowPass(double beta)
{
    constexpr int kCenter = kTaps / 2;
    std::array<double, kTaps> h{};
    for (int i = 0; i < kTaps; ++i) {
        const double t = i - kCenter;
        const double x = t / kCenter;
        const double a = kPi * t / ClarityEngine::kRatio;
        h[static_cast<std::size_t>(i)] = (i == kCenter ? 1.0 : std::sin(a) / a)
            * besselI0(beta * std::sqrt(std::max(0.0, 1.0 - x * x)));
    }
    const double dc = std::accumulate(h.begin(), h.end(), 0.0);
    for (double& v : h) {
        v /= dc;
    }
    return h;
}

double toDb(double power) noexcept
{
    return 10.0 * std::log10(power + kPowerFloor);
}

float sigmoid(float x) noexcept
{
    return 1.0f / (1.0f + std::exp(-x));
}

// y = bias + M x, M column-major.
void affine(const std::vector<float>& matrix, const std::vector<float>& bias,
            const std::vector<float>& x, std::vector<float>& y) noexcept
{
    const std::size_t rows = bias.size();
    std::copy(bias.begin(), bias.end(), y.begin());
    float* out = y.data();
    const float* column = matrix.data();
    for (const float v : x) {
        for (std::size_t r = 0; r < rows; ++r) {
            out[r] += column[r] * v;
        }
        column += rows;
    }
}

class PayloadReader {
public:
    explicit PayloadReader(const char* at) : m_at(at) {}

    float next()
    {
        const quint32 bits = qFromLittleEndian<quint32>(m_at);
        m_at += sizeof bits;
        float v = 0.0f;
        std::memcpy(&v, &bits, sizeof v);
        m_ok = m_ok && std::isfinite(v) && std::fabs(v) <= kMaxWeight;
        return v;
    }

    template <typename T>
    void read(std::vector<T>& out, std::size_t n)
    {
        out.resize(n);
        for (T& v : out) {
            v = static_cast<T>(next());
        }
    }

    void readTaps(std::vector<double>& re, std::vector<double>& im, int taps)
    {
        re.resize(static_cast<std::size_t>(taps));
        im.resize(re.size());
        for (std::size_t i = 0; i < re.size(); ++i) {
            re[i] = static_cast<double>(next());
            im[i] = static_cast<double>(next());
        }
    }

    void readMatrix(std::vector<float>& columnMajor, int rows, int columns)
    {
        columnMajor.resize(static_cast<std::size_t>(rows) * static_cast<std::size_t>(columns));
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < columns; ++c) {
                columnMajor[static_cast<std::size_t>(c) * static_cast<std::size_t>(rows)
                            + static_cast<std::size_t>(r)] = next();
            }
        }
    }

    bool ok() const { return m_ok; }

private:
    const char* m_at;
    bool m_ok{true};
};

}  // namespace

std::shared_ptr<const ClarityModel> ClarityModel::parse(const QByteArray& bytes, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error) {
            *error = why;
        }
        return std::shared_ptr<const ClarityModel>();
    };
    if (bytes.size() < kHeaderBytes || !bytes.startsWith(kMagic)) {
        return fail(QStringLiteral("not a clarity weight file"));
    }
    const char* data = bytes.constData();
    if (const quint32 version = qFromLittleEndian<quint32>(data + 8); version != kFormatVersion) {
        return fail(QStringLiteral("format version %1, this build reads %2")
                        .arg(version).arg(kFormatVersion));
    }
    if (qFromLittleEndian<quint32>(data + 12) != kHeaderBytes) {
        return fail(QStringLiteral("unexpected header size"));
    }
    if (QCryptographicHash::hash(QByteArrayView(bytes).sliced(kFieldsAt), QCryptographicHash::Sha256)
        != QByteArrayView(bytes).sliced(kDigestAt, kFieldsAt - kDigestAt)) {
        return fail(QStringLiteral("checksum mismatch (truncated or damaged file)"));
    }

    const auto field = [data](int index) {
        return qFromLittleEndian<quint32>(data + kFieldsAt + 4 * index);
    };
    const auto inRange = [](quint32 v, quint32 lo, quint32 hi) { return v >= lo && v <= hi; };
    if (field(0) != kArchitecture) {
        return fail(QStringLiteral("unknown network architecture"));
    }
    if (field(1) != static_cast<quint32>(kSampleRate)) {
        return fail(QStringLiteral("unsupported network sample rate"));
    }
    if (!inRange(field(2), 32, 1024) || field(2) % 2 != 0 || !inRange(field(3), 8, 512)
        || field(2) % field(3) != 0 || field(2) / field(3) < 2 || !inRange(field(4), 1, 128)
        || !inRange(field(5), 1, 512) || !inRange(field(6), 0, 8) || !inRange(field(7), 1, 8)
        || !inRange(field(8), 0, 16) || !inRange(field(9), 1, 513) || field(9) % 2 == 0
        || !inRange(field(10), 1, 513) || field(10) % 2 == 0) {
        return fail(QStringLiteral("a dimension is out of range"));
    }
    PayloadReader scalars(data + kFieldsAt + 4 * 11);

    auto m = std::make_shared<ClarityModel>();
    m->window = static_cast<int>(field(2));
    m->hop = static_cast<int>(field(3));
    m->bands = static_cast<int>(field(4));
    m->hidden = static_cast<int>(field(5));
    m->lookahead = static_cast<int>(field(6));
    m->passes = static_cast<int>(field(7));
    m->rotatorStages = static_cast<int>(field(8));
    const int inputTaps = static_cast<int>(field(9));
    const int clipTaps = static_cast<int>(field(10));
    m->rotatorHz = static_cast<double>(scalars.next());
    m->driveDb = static_cast<double>(scalars.next());
    if (!scalars.ok() || m->rotatorHz <= 0.0 || m->rotatorHz >= kSampleRate / 2.0
        || m->driveDb < 0.0 || m->driveDb > 40.0) {
        return fail(QStringLiteral("the rotator frequency or drive is out of range"));
    }
    LevelTracker& level = m->level;
    level.start = static_cast<double>(scalars.next());
    level.gate = static_cast<double>(scalars.next());
    level.attack = static_cast<double>(scalars.next());
    level.release = static_cast<double>(scalars.next());
    const double hold = static_cast<double>(scalars.next());
    level.leakDbPerSecond = static_cast<double>(scalars.next());
    level.floorDb = static_cast<double>(scalars.next());
    if (!scalars.ok() || level.start <= 0.0 || level.gate < 0.0 || level.gate > 1.0
        || level.attack <= 0.0 || level.attack > 1.0 || level.release <= 0.0
        || level.release > 1.0 || hold < 0.0 || hold != std::floor(hold)
        || level.leakDbPerSecond < 0.0 || level.floorDb < -120.0 || level.floorDb > 0.0) {
        return fail(QStringLiteral("a level tracker constant is out of range"));
    }
    level.holdHops = static_cast<int>(hold);

    const qsizetype bins = m->bins();
    const qsizetype bands = m->bands;
    const qsizetype hidden = m->hidden;
    const qsizetype floats = m->window + 2 * bins * bands + bands + 2 * (inputTaps + clipTaps)
        + hidden * (2 * bands + 1) + hidden + 2 * (3 * hidden * hidden + 3 * hidden)
        + (bands + 1) * hidden + bands + 1;
    if (bytes.size() != kHeaderBytes + 4 * floats) {
        return fail(QStringLiteral("the size does not match the dimensions"));
    }

    PayloadReader in(data + kHeaderBytes);
    in.read(m->windowShape, static_cast<std::size_t>(m->window));
    in.read(m->bandSynthesis, static_cast<std::size_t>(bins * bands));
    in.read(m->bandAnalysis, static_cast<std::size_t>(bins * bands));
    in.read(m->baseGainDb, static_cast<std::size_t>(bands));
    in.readTaps(m->inputTapsRe, m->inputTapsIm, inputTaps);
    in.readTaps(m->clipTapsRe, m->clipTapsIm, clipTaps);
    in.readMatrix(m->inputWeights, m->hidden, 2 * m->bands + 1);
    in.read(m->inputBias, static_cast<std::size_t>(hidden));
    in.readMatrix(m->gruInput, 3 * m->hidden, m->hidden);
    in.readMatrix(m->gruHidden, 3 * m->hidden, m->hidden);
    in.read(m->gruInputBias, static_cast<std::size_t>(3 * hidden));
    in.read(m->gruHiddenBias, static_cast<std::size_t>(3 * hidden));
    in.readMatrix(m->outputWeights, m->bands + 1, m->hidden);
    in.read(m->outputBias, static_cast<std::size_t>(bands + 1));
    if (!in.ok()) {
        return fail(QStringLiteral("a weight is not finite or is out of range"));
    }
    std::tie(m->passLowHz, m->passHighHz) = passBand(m->clipTapsRe, m->clipTapsIm);
    return m;
}

struct ClarityEngine::Fft {
    int size{0};
    fftw_complex* time{nullptr};
    fftw_complex* spectrum{nullptr};
    fftw_plan forward{nullptr};
    fftw_plan inverse{nullptr};

    explicit Fft(int n) : size(n)
    {
        auto lock = fftwPlannerLock();
        time = fftw_alloc_complex(static_cast<std::size_t>(n));
        spectrum = fftw_alloc_complex(static_cast<std::size_t>(n));
        if (time && spectrum) {
            forward = fftw_plan_dft_1d(n, time, spectrum, FFTW_FORWARD, FFTW_ESTIMATE);
            inverse = fftw_plan_dft_1d(n, spectrum, time, FFTW_BACKWARD, FFTW_ESTIMATE);
        }
    }
    ~Fft()
    {
        auto lock = fftwPlannerLock();
        if (forward) {
            fftw_destroy_plan(forward);
        }
        if (inverse) {
            fftw_destroy_plan(inverse);
        }
        fftw_free(time);
        fftw_free(spectrum);
    }
    Fft(const Fft&) = delete;
    Fft& operator=(const Fft&) = delete;
};

void ClarityEngine::BlockFir::configure(int taps, int block)
{
    re.assign(static_cast<std::size_t>(taps - 1 + block), 0.0);
    im.assign(re.size(), 0.0);
}

void ClarityEngine::BlockFir::clear() noexcept
{
    std::fill(re.begin(), re.end(), 0.0);
    std::fill(im.begin(), im.end(), 0.0);
}

void ClarityEngine::BlockFir::run(const std::vector<double>& tapsRe,
                                  const std::vector<double>& tapsIm, const double* inRe,
                                  const double* inIm, double* outRe, double* outIm,
                                  int block) noexcept
{
    const std::size_t history = tapsRe.size() - 1;
    std::copy_n(inRe, block, re.data() + history);
    std::copy_n(inIm, block, im.data() + history);
    std::fill_n(outRe, block, 0.0);
    std::fill_n(outIm, block, 0.0);
    // One tap at a time over the whole block: independent sums, which the
    // compiler vectorizes as written.
    for (std::size_t k = 0; k < tapsRe.size(); ++k) {
        const double hr = tapsRe[k];
        const double hi = tapsIm[k];
        const double* xr = re.data() + history - k;
        const double* xi = im.data() + history - k;
        for (int n = 0; n < block; ++n) {
            outRe[n] += hr * xr[n] - hi * xi[n];
        }
        for (int n = 0; n < block; ++n) {
            outIm[n] += hr * xi[n] + hi * xr[n];
        }
    }
    std::copy_n(re.data() + block, history, re.data());
    std::copy_n(im.data() + block, history, im.data());
}

ClarityEngine::ClarityEngine(std::shared_ptr<const ClarityModel> model)
    : m_model(std::move(model)), m_fft(std::make_unique<Fft>(m_model->window))
{
    const ClarityModel& m = *m_model;
    const auto size = [](int n) { return static_cast<std::size_t>(n); };

    m_downTaps = lowPass<kResamplerTaps>(kDownBeta);
    m_upTaps = lowPass<kResamplerTaps>(kUpBeta);

    for (auto* v : {&m_hopIn, &m_zero, &m_hopRe, &m_hopIm, &m_outRe, &m_outIm}) {
        v->assign(size(m.hop), 0.0);
    }
    m_inputFir.configure(static_cast<int>(m.inputTapsRe.size()), m.hop);
    m_clipFir.resize(size(m.passes));
    for (BlockFir& fir : m_clipFir) {
        fir.configure(static_cast<int>(m.clipTapsRe.size()), m.hop);
    }
    m_frameRe.assign(size(m.window), 0.0);
    m_frameIm.assign(size(m.window), 0.0);
    m_overlapRe.assign(size(m.window), 0.0);
    m_overlapIm.assign(size(m.window), 0.0);
    m_spectra.assign(size((m.lookahead + 1) * m.bins() * 2), 0.0);

    m_bandPower.assign(size(m.bands), 0.0f);
    m_bandHz.assign(size(m.bands), 0.0f);
    for (int b = 0; b < m.bands; ++b) {
        double weight = 0.0;
        double sum = 0.0;
        for (int k = 0; k < m.bins(); ++k) {
            const double w = std::abs(m.bandAnalysis[size(k * m.bands + b)]);
            weight += w;
            sum += w * k;
        }
        m_bandHz[size(b)] = weight > 0.0
            ? static_cast<float>(sum / weight * ClarityModel::kSampleRate / m.window) : 0.0f;
    }
    m_bandDb = m_bandPower;
    m_lastBandDb = m_bandPower;
    m_gainDb = m_bandPower;
    m_features.assign(size(2 * m.bands + 1), 0.0f);
    m_projected.assign(size(m.hidden), 0.0f);
    m_state = m_projected;
    m_gateInput.assign(size(3 * m.hidden), 0.0f);
    m_gateHidden = m_gateInput;
    m_networkOut.assign(size(m.bands + 1), 0.0f);

    m_levelLeak = std::pow(
        10.0, -m.level.leakDbPerSecond * m.hop / (10.0 * ClarityModel::kSampleRate));
    m_levelFloor = std::pow(10.0, m.level.floorDb / 10.0);

    const double t = std::tan(kPi * m.rotatorHz / ClarityModel::kSampleRate);
    m_rotatorCoefficient = (t - 1.0) / (t + 1.0);
    m_rotatorState.assign(size(4 * m.rotatorStages), 0.0);
    reset();
}

ClarityEngine::~ClarityEngine() = default;

bool ClarityEngine::isValid() const noexcept
{
    return m_fft->forward != nullptr && m_fft->inverse != nullptr;
}

int ClarityEngine::latencyFrames() const noexcept
{
    const ClarityModel& m = *m_model;
    const int inputFilter = static_cast<int>(m.inputTapsRe.size()) / 2;
    const int clipFilter = static_cast<int>(m.clipTapsRe.size()) / 2;
    return 2 * (kResamplerTaps / 2)
        + kRatio * (inputFilter + m.window + m.lookahead * m.hop + m.passes * clipFilter)
        + kLimiterLookahead;
}

void ClarityEngine::setDriveDb(double db) noexcept
{
    m_driveTarget = std::pow(10.0, db / 20.0);
}

void ClarityEngine::reset() noexcept
{
    const ClarityModel& m = *m_model;
    m_downHistory.fill(0.0);
    m_upRe.fill(0.0);
    m_upIm.fill(0.0);
    m_downPos = 0;
    m_upPos = 0;
    m_phase = 0;
    m_baseband = {};

    for (auto* v : {&m_hopIn, &m_outRe, &m_outIm, &m_frameRe, &m_frameIm, &m_overlapRe,
                    &m_overlapIm, &m_spectra, &m_rotatorState}) {
        std::fill(v->begin(), v->end(), 0.0);
    }
    m_inputFir.clear();
    for (BlockFir& fir : m_clipFir) {
        fir.clear();
    }
    // Start the hop grid where the filters ahead of it put the first input
    // sample, so hops cover the same samples as the offline prototype's.
    const int ahead = kResamplerTaps / 2 / kRatio + static_cast<int>(m.inputTapsRe.size()) / 2;
    m_hopPos = (m.hop - ahead % m.hop) % m.hop;
    m_spectrumPos = 0;
    m_frames = 0;
    m_level = m.level.start;
    m_closedHops = 0;
    std::fill(m_state.begin(), m_state.end(), 0.0f);
    std::fill(m_lastBandDb.begin(), m_lastBandDb.end(), 0.0f);
    m_snapDrive = true;

    m_limitDelay.fill({});
    m_limitPos = 0;
    m_minHead = 0;
    m_minCount = 0;
    m_limitTime = 0;
    m_boxA.fill(kUnity);
    m_boxB.fill(kUnity * kLimiterBox);
    m_boxPos = 0;
    m_sumA = kUnity * kLimiterBox;
    m_sumB = kUnity * kLimiterBox * kLimiterBox;
}

ClarityEngine::Sample ClarityEngine::tick(double x) noexcept
{
    m_downPos = m_downPos == 0 ? kResamplerTaps - 1 : m_downPos - 1;
    m_downHistory[static_cast<std::size_t>(m_downPos)] = x;
    m_downHistory[static_cast<std::size_t>(m_downPos + kResamplerTaps)] = x;

    if (m_phase == 0) {
        const double* newest = m_downHistory.data() + m_downPos;
        double low = 0.0;
        for (int k = 0; k < kResamplerTaps; ++k) {
            low += m_downTaps[static_cast<std::size_t>(k)] * newest[k];
        }
        const auto at = static_cast<std::size_t>(m_hopPos);
        m_baseband = {m_outRe[at], m_outIm[at]};
        m_hopIn[at] = low;
        if (++m_hopPos == m_model->hop) {
            runHop();
            m_hopPos = 0;
        }
        m_upPos = m_upPos == 0 ? kPolyphaseTaps - 1 : m_upPos - 1;
        for (const int i : {m_upPos, m_upPos + kPolyphaseTaps}) {
            m_upRe[static_cast<std::size_t>(i)] = m_baseband.re;
            m_upIm[static_cast<std::size_t>(i)] = m_baseband.im;
        }
    }

    Sample z;
    for (int k = 0; m_phase + kRatio * k < kResamplerTaps; ++k) {
        const double h = m_upTaps[static_cast<std::size_t>(m_phase + kRatio * k)];
        z.re += h * m_upRe[static_cast<std::size_t>(m_upPos + k)];
        z.im += h * m_upIm[static_cast<std::size_t>(m_upPos + k)];
    }
    z.re *= kRatio;
    z.im *= kRatio;
    m_phase = m_phase + 1 == kRatio ? 0 : m_phase + 1;
    return limit(z);
}

void ClarityEngine::runHop() noexcept
{
    const ClarityModel& m = *m_model;
    m_inputFir.run(m.inputTapsRe, m.inputTapsIm, m_hopIn.data(), m_zero.data(), m_hopRe.data(),
                   m_hopIm.data(), m.hop);
    analyze();
    updateGains();
    synthesize();
    shapeEnvelope();
    ++m_frames;
}

void ClarityEngine::analyze() noexcept
{
    const ClarityModel& m = *m_model;
    for (auto [frame, hop] : {std::pair{&m_frameRe, &m_hopRe}, std::pair{&m_frameIm, &m_hopIm}}) {
        std::copy(frame->begin() + m.hop, frame->end(), frame->begin());
        std::copy(hop->begin(), hop->end(), frame->end() - m.hop);
    }
    for (int i = 0; i < m.window; ++i) {
        const auto at = static_cast<std::size_t>(i);
        m_fft->time[i][0] = m_frameRe[at] * m.windowShape[at];
        m_fft->time[i][1] = m_frameIm[at] * m.windowShape[at];
    }
    fftw_execute(m_fft->forward);

    const int bins = m.bins();
    double* spectrum = m_spectra.data() + static_cast<std::ptrdiff_t>(m_spectrumPos) * bins * 2;
    std::fill(m_bandPower.begin(), m_bandPower.end(), 0.0f);
    for (int k = 0; k < bins; ++k) {
        const double re = m_fft->spectrum[k][0];
        const double im = m_fft->spectrum[k][1];
        spectrum[2 * k] = re;
        spectrum[2 * k + 1] = im;
        const auto power = static_cast<float>((re * re + im * im) / m.window);
        const double* row = m.bandAnalysis.data() + static_cast<std::ptrdiff_t>(k) * m.bands;
        for (int b = 0; b < m.bands; ++b) {
            m_bandPower[static_cast<std::size_t>(b)] += power * static_cast<float>(row[b]);
        }
    }
}

void ClarityEngine::trackLevel(double power) noexcept
{
    const ClarityModel::LevelTracker& t = m_model->level;
    m_speech = power > t.gate * m_level;
    if (m_speech) {
        m_closedHops = 0;
        m_level += (power - m_level) * (power > m_level ? t.attack : t.release);
        return;
    }
    // Without the leak, a level a loud noise left more than the gate above
    // speech would never move again.
    if (m_closedHops < t.holdHops) {
        ++m_closedHops;
    } else {
        m_level = std::max(m_level * m_levelLeak, std::min(m_level, m_levelFloor));
    }
}

void ClarityEngine::updateGains() noexcept
{
    const auto bands = static_cast<std::size_t>(m_model->bands);
    const double mean = std::accumulate(m_bandPower.begin(), m_bandPower.end(), 0.0)
        / static_cast<double>(bands);
    trackLevel(mean);
    const double levelDb = toDb(m_level);
    m_levelDb = levelDb;
    for (std::size_t b = 0; b < bands; ++b) {
        m_bandDb[b] = static_cast<float>(toDb(static_cast<double>(m_bandPower[b])));
        m_features[b] = static_cast<float>((m_bandDb[b] - levelDb) / kFeatureScaleDb);
        m_features[bands + b] = m_frames == 0
            ? 0.0f
            : static_cast<float>((m_bandDb[b] - m_lastBandDb[b]) / kFeatureScaleDb);
    }
    m_features[2 * bands] = static_cast<float>((levelDb + kFeatureLevelOffsetDb) / kFeatureScaleDb);
    std::copy(m_bandDb.begin(), m_bandDb.end(), m_lastBandDb.begin());

    networkStep();

    const double evenOut = kEvenOut * std::clamp(levelDb - toDb(mean), kEvenOutMinDb, kEvenOutMaxDb);
    const double overall = kOverallRangeDb
        * std::tanh(static_cast<double>(m_networkOut[bands]) / kOverallSlope);
    for (std::size_t b = 0; b < bands; ++b) {
        m_gainDb[b] = static_cast<float>(
            -levelDb + static_cast<double>(m_model->baseGainDb[b])
            + kBandRangeDb * std::tanh(static_cast<double>(m_networkOut[b]) / kBandSlope) + overall
            + evenOut);
    }
}

void ClarityEngine::readLive(ClarityLive& live) const noexcept
{
    live.hops = static_cast<std::uint32_t>(m_frames);
    live.bands = m_model->bands <= ClarityLive::kMaxBands ? m_model->bands : 0;
    live.speech = m_speech && m_frames > 0;
    live.lowHz = m_model->passLowHz;
    live.highHz = m_model->passHighHz;
    for (int b = 0; b < live.bands; ++b) {
        const auto at = static_cast<std::size_t>(b);
        live.hz[at] = m_bandHz[at];
        live.gainDb[at] = static_cast<float>(
            m_amount * (static_cast<double>(m_gainDb[at]) + m_levelDb));
        live.levelDb[at] = static_cast<float>(static_cast<double>(m_bandDb[at]) - m_levelDb);
    }
}

// A linear layer into a GRU (reset, update and candidate gates, in that order)
// and a linear layer out.
void ClarityEngine::networkStep() noexcept
{
    const ClarityModel& m = *m_model;
    affine(m.inputWeights, m.inputBias, m_features, m_projected);
    for (float& v : m_projected) {
        v = std::tanh(v);
    }
    affine(m.gruInput, m.gruInputBias, m_projected, m_gateInput);
    affine(m.gruHidden, m.gruHiddenBias, m_state, m_gateHidden);
    const auto hidden = static_cast<std::size_t>(m.hidden);
    for (std::size_t i = 0; i < hidden; ++i) {
        const float reset = sigmoid(m_gateInput[i] + m_gateHidden[i]);
        const float update = sigmoid(m_gateInput[hidden + i] + m_gateHidden[hidden + i]);
        const float candidate =
            std::tanh(m_gateInput[2 * hidden + i] + reset * m_gateHidden[2 * hidden + i]);
        m_state[i] = (1.0f - update) * candidate + update * m_state[i];
    }
    affine(m.outputWeights, m.outputBias, m_state, m_networkOut);
}

// Shapes the spectrum the gains look ahead from and overlap-adds it: the hop
// that is now complete lands in m_hopRe/Im.
void ClarityEngine::synthesize() noexcept
{
    const ClarityModel& m = *m_model;
    const int bins = m.bins();
    const int held = m.lookahead + 1;
    m_spectrumPos = (m_spectrumPos + 1) % held;  // now the oldest
    if (m_frames >= m.lookahead) {
        const double* spectrum =
            m_spectra.data() + static_cast<std::ptrdiff_t>(m_spectrumPos) * bins * 2;
        for (int k = 0; k < bins; ++k) {
            const double* row = m.bandSynthesis.data() + static_cast<std::ptrdiff_t>(k) * m.bands;
            double db = 0.0;
            for (int b = 0; b < m.bands; ++b) {
                db += row[b] * static_cast<double>(m_gainDb[static_cast<std::size_t>(b)]);
            }
            const double gain = std::pow(10.0, m_amount * db / 20.0);
            m_fft->spectrum[k][0] = gain * spectrum[2 * k];
            m_fft->spectrum[k][1] = gain * spectrum[2 * k + 1];
        }
        for (int k = bins; k < m.window; ++k) {
            m_fft->spectrum[k][0] = 0.0;
            m_fft->spectrum[k][1] = 0.0;
        }
        fftw_execute(m_fft->inverse);
        // 1/window undoes the FFT pair, 2*hop/window the squared window's sum.
        const double scale = 2.0 * m.hop / (static_cast<double>(m.window) * m.window);
        for (int i = 0; i < m.window; ++i) {
            const auto at = static_cast<std::size_t>(i);
            m_overlapRe[at] += scale * m.windowShape[at] * m_fft->time[i][0];
            m_overlapIm[at] += scale * m.windowShape[at] * m_fft->time[i][1];
        }
    }
    for (auto [overlap, hop] :
         {std::pair{&m_overlapRe, &m_hopRe}, std::pair{&m_overlapIm, &m_hopIm}}) {
        std::copy_n(overlap->begin(), m.hop, hop->begin());
        std::copy(overlap->begin() + m.hop, overlap->end(), overlap->begin());
        std::fill(overlap->end() - m.hop, overlap->end(), 0.0);
    }
}

void ClarityEngine::shapeEnvelope() noexcept
{
    const ClarityModel& m = *m_model;
    // Phase rotator: a cascade of first-order all-passes.
    const double c = m_rotatorCoefficient;
    for (int s = 0; s < m.rotatorStages; ++s) {
        double* st = m_rotatorState.data() + static_cast<std::ptrdiff_t>(s) * 4;
        for (int part = 0; part < 2; ++part) {
            double* hop = part == 0 ? m_hopRe.data() : m_hopIm.data();
            double x1 = st[part];
            double y1 = st[2 + part];
            for (int n = 0; n < m.hop; ++n) {
                const double y = c * hop[n] + x1 - c * y1;
                x1 = hop[n];
                y1 = y;
                hop[n] = y;
            }
            st[part] = std::fabs(x1) < kFlushBelow ? 0.0 : x1;
            st[2 + part] = std::fabs(y1) < kFlushBelow ? 0.0 : y1;
        }
    }

    if (m_snapDrive) {
        m_drive = m_driveTarget;
        m_snapDrive = false;
    }
    const double step = (m_driveTarget - m_drive) / m.hop;
    for (int n = 0; n < m.hop; ++n) {
        const double gain = m_drive + step * (n + 1);
        m_hopRe[static_cast<std::size_t>(n)] *= gain;
        m_hopIm[static_cast<std::size_t>(n)] *= gain;
    }
    m_drive = m_driveTarget;

    for (BlockFir& fir : m_clipFir) {
        for (std::size_t n = 0; n < m_hopRe.size(); ++n) {
            const double magnitude = std::hypot(m_hopRe[n], m_hopIm[n]);
            if (magnitude > 1.0) {
                m_hopRe[n] /= magnitude;
                m_hopIm[n] /= magnitude;
            }
        }
        fir.run(m.clipTapsRe, m.clipTapsIm, m_hopRe.data(), m_hopIm.data(), m_outRe.data(),
                m_outIm.data(), m.hop);
        m_hopRe.swap(m_outRe);
        m_hopIm.swap(m_outIm);
    }
    m_hopRe.swap(m_outRe);
    m_hopIm.swap(m_outIm);
}

// The last filter rings a little above the clip level. This holds the envelope
// at 1: the gain is a weighted mean of sliding minima, each of which covers the
// sample it is applied to, so it never exceeds what that sample needs. The
// running sums are integers, so they never drift.
ClarityEngine::Sample ClarityEngine::limit(Sample z) noexcept
{
    const double magnitude = std::sqrt(z.re * z.re + z.im * z.im);
    std::int64_t need = kUnity;
    if (!std::isfinite(magnitude)) {
        z = {};
    } else if (magnitude > 1.0) {
        need = static_cast<std::int64_t>(static_cast<double>(kUnity) / magnitude);
    }

    const auto wrap = [](int i) {
        return static_cast<std::size_t>(i >= kLimiterWindow ? i - kLimiterWindow : i);
    };
    if (m_minCount > 0
        && m_minAt[static_cast<std::size_t>(m_minHead)] <= m_limitTime - kLimiterWindow) {
        m_minHead = static_cast<int>(wrap(m_minHead + 1));
        --m_minCount;
    }
    while (m_minCount > 0 && m_minValue[wrap(m_minHead + m_minCount - 1)] >= need) {
        --m_minCount;
    }
    m_minValue[wrap(m_minHead + m_minCount)] = need;
    m_minAt[wrap(m_minHead + m_minCount)] = m_limitTime;
    ++m_minCount;
    ++m_limitTime;

    const auto box = static_cast<std::size_t>(m_boxPos);
    const std::int64_t minimum = m_minValue[static_cast<std::size_t>(m_minHead)];
    m_sumA += minimum - m_boxA[box];
    m_boxA[box] = minimum;
    m_sumB += m_sumA - m_boxB[box];
    m_boxB[box] = m_sumA;
    m_boxPos = m_boxPos + 1 == kLimiterBox ? 0 : m_boxPos + 1;
    const double gain = static_cast<double>(m_sumB)
        / static_cast<double>(kUnity * kLimiterBox * kLimiterBox);

    m_limitDelay[static_cast<std::size_t>(m_limitPos)] = z;
    m_limitPos = m_limitPos + 1 == kLimiterWindow ? 0 : m_limitPos + 1;
    const Sample delayed = m_limitDelay[static_cast<std::size_t>(m_limitPos)];
    return {gain * delayed.re, gain * delayed.im};
}

}  // namespace AetherSDR
