#include "core/backends/anan/AnanPanAnalyzer.h"

#include "core/dsp/WdspChannel.h"

#include <aether_wdsp.h>

#include <QLoggingCategory>

#include <algorithm>
#include <cmath>

Q_LOGGING_CATEGORY(lcAnanPan, "aether.anan.pan", QtWarningMsg)

namespace AetherSDR::anan {

namespace {

constexpr int kWindowKaiser = 5;
constexpr double kKaiserPiAlpha = 14.0;
constexpr int kDetectorAverage = 2;
constexpr int kAverageNone = 0;
constexpr int kAverageLinearRecursive = 1;
constexpr int kAverageLogRecursive = 3;
constexpr int kMaxDisplays = 72;
constexpr int kMaxAverage = 60;

int nextPowerOfTwo(int n) noexcept
{
    int p = 1;
    while (p < n && p < AnanPanAnalyzer::kMaxFftSize)
        p <<= 1;
    return p;
}

}

AnanPanAnalyzer::Derived AnanPanAnalyzer::derive(const Settings& s) noexcept
{
    Derived d;
    const int fps = std::max(1, s.framesPerSecond);
    const double rate = static_cast<double>(std::max(1, s.sampleRateHz));

    d.fftSize = std::max(kMinFftSize, nextPowerOfTwo(std::max(1, s.numPoints)));

    d.overlap = static_cast<int>(
        std::max(0.0, std::ceil(static_cast<double>(d.fftSize) - rate / fps)));

    const double ahead = std::min(0.1 * rate, 0.1 * d.fftSize * fps);
    d.maxWriteahead = std::min(d.fftSize + static_cast<int>(ahead),
                               2 * kMaxFftSize - kBlockSize);

    if (s.averageTimeMs > 0) {
        const double fftsPerSecond =
            rate / static_cast<double>(std::max(1, d.fftSize - d.overlap));
        const double framesPerTau = fftsPerSecond * (s.averageTimeMs / 1000.0);
        d.avBackmult = std::exp(-1.0 / framesPerTau);
        d.numAverage = std::clamp(static_cast<int>(framesPerTau), 2, kMaxAverage);
    } else {
        d.avBackmult = 0.0;
        d.numAverage = 2;
    }
    return d;
}

std::unique_ptr<AnanPanAnalyzer> AnanPanAnalyzer::create(int disp, const Settings& settings,
                                                         std::string* error)
{
    if (disp < 0 || disp >= kMaxDisplays) {
        if (error) *error = "analyzer slot out of range";
        return nullptr;
    }
    if (settings.numPoints < 2 || settings.numPoints > AnanPanAnalyzer::kMaxPoints) {
        if (error) *error = "analyzer point count out of range";
        return nullptr;
    }

    int ok = -1;
    {
        auto lock = WdspChannel::fftwSetupLock();
        XCreateAnalyzer(disp, &ok, kMaxFftSize, 1, 1, nullptr);
    }
    if (ok != 0) {
        if (error) *error = "XCreateAnalyzer failed";
        return nullptr;
    }

    std::unique_ptr<AnanPanAnalyzer> a(new AnanPanAnalyzer(disp, settings));
    a->applySettings();
    return a;
}

AnanPanAnalyzer::AnanPanAnalyzer(int disp, const Settings& settings)
    : m_disp(disp), m_settings(settings)
{
    m_staged.assign(static_cast<std::size_t>(2 * kBlockSize), 0.0);
    m_scratch.assign(static_cast<std::size_t>(settings.numPoints), 0.0f);
}

AnanPanAnalyzer::~AnanPanAnalyzer()
{
    const Derived d = derive(m_settings);
    int highSideLo = 0;
    auto lock = WdspChannel::fftwSetupLock();
    SetAnalyzer(m_disp, 1, 1, 1, &highSideLo, d.fftSize, kBlockSize, kWindowKaiser,
                kKaiserPiAlpha, d.overlap, 0, 0.0, 0.0, m_settings.numPoints, 1, 0, 0.0,
                0.0, d.maxWriteahead);
    DestroyAnalyzer(m_disp);
}

void AnanPanAnalyzer::applySettings()
{
    const Derived d = derive(m_settings);
    m_fftSize = d.fftSize;
    int highSideLo = 0;
    int result = 0;
    {
        auto lock = WdspChannel::fftwSetupLock();
        result = SetAnalyzer(m_disp,
                    1,
                    1,
                    1,
                    &highSideLo,
                    d.fftSize,
                    kBlockSize,
                    kWindowKaiser,
                    kKaiserPiAlpha,
                    d.overlap,
                    0,
                    0.0, 0.0,
                    m_settings.numPoints,
                    1,
                    0,
                    0.0, 0.0,
                    d.maxWriteahead);
    }
    if (result != 0) {
        // derive() keeps every value inside SetAnalyzer's ranges, so this is a
        // vendored-code mismatch; the analyzer keeps its previous geometry.
        qCWarning(lcAnanPan) << "analyzer slot" << m_disp << "refused its settings: WDSP code"
                             << result << "(FFT" << d.fftSize << ", overlap" << d.overlap
                             << ", points" << m_settings.numPoints << ")";
    }
    SetDisplayDetectorMode(m_disp, 0, kDetectorAverage);
    applyAveraging();
    SetDisplayNormOneHz(m_disp, 0, 1);
    SetDisplaySampleRate(m_disp, m_settings.numPoints);
}

void AnanPanAnalyzer::applyAveraging()
{
    const Derived d = derive(m_settings);
    m_avBackmult = d.avBackmult;
    qCInfo(lcAnanPan).nospace()
        << "analyzer slot " << m_disp << ": " << m_settings.sampleRateHz << " Hz, "
        << m_settings.numPoints << " points, FFT " << d.fftSize << ", overlap "
        << d.overlap << ", " << m_settings.framesPerSecond << " fps, average "
        << m_settings.averageTimeMs << " ms "
        << (m_settings.averageTimeMs <= 0 ? "(none)"
                                          : (m_settings.logAverage ? "(log)" : "(linear)"))
        << ", history weight " << d.avBackmult << (m_seeded ? "" : " (seeding)");
    SetDisplayNumAverage(m_disp, 0, d.numAverage);
    if (m_settings.averageTimeMs <= 0) {
        SetDisplayAverageMode(m_disp, 0, kAverageNone);
        return;
    }
    if (!m_seeded) {
        int stale = 0;
        GetPixels(m_disp, 0, m_scratch.data(), &stale);
    }
    SetDisplayAvBackmult(m_disp, 0, m_seeded ? m_avBackmult : 0.0);
    SetDisplayAverageMode(m_disp, 0,
                          m_settings.logAverage ? kAverageLogRecursive : kAverageLinearRecursive);
}

void AnanPanAnalyzer::setAverageTimeMs(int ms)
{
    ms = std::max(0, ms);
    if (ms == m_settings.averageTimeMs)
        return;
    if (m_settings.averageTimeMs <= 0)
        m_seeded = false;
    m_settings.averageTimeMs = ms;
    applyAveraging();
}

void AnanPanAnalyzer::setLogAverage(bool on)
{
    if (on == m_settings.logAverage)
        return;
    m_settings.logAverage = on;
    if (m_settings.averageTimeMs > 0)
        m_seeded = false;
    applyAveraging();
}

void AnanPanAnalyzer::setFramesPerSecond(int fps)
{
    if (fps <= 0 || fps == m_settings.framesPerSecond)
        return;
    m_settings.framesPerSecond = fps;
    m_stagedCount = 0;
    applySettings();
}

void AnanPanAnalyzer::setNumPoints(int points)
{
    points = std::clamp(points, 2, kMaxPoints);
    if (points == m_settings.numPoints)
        return;
    m_settings.numPoints = points;
    m_scratch.assign(static_cast<std::size_t>(points), 0.0f);
    m_seeded = false;
    m_stagedCount = 0;
    applySettings();
}

void AnanPanAnalyzer::feed(std::span<const std::complex<float>> iq)
{
    for (const auto& s : iq) {
        m_staged[2 * m_stagedCount] = static_cast<double>(s.real());
        m_staged[2 * m_stagedCount + 1] = static_cast<double>(s.imag());
        if (++m_stagedCount == static_cast<std::size_t>(kBlockSize)) {
            Spectrum0(1, m_disp, 0, 0, m_staged.data());
            m_stagedCount = 0;
        }
    }
}

std::size_t AnanPanAnalyzer::dropStagedPartial() noexcept
{
    const std::size_t dropped = m_stagedCount;
    m_stagedCount = 0;
    return dropped;
}

bool AnanPanAnalyzer::takeFrame(std::vector<float>& pointsDb)
{
    int flag = 0;
    GetPixels(m_disp, 0, m_scratch.data(), &flag);
    if (flag == 0)
        return false;
    if (!m_seeded) {
        m_seeded = true;
        if (m_settings.averageTimeMs > 0)
            SetDisplayAvBackmult(m_disp, 0, m_avBackmult);
    }
    pointsDb.assign(m_scratch.begin(), m_scratch.end());
    return true;
}

}
