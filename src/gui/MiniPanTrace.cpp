#include "gui/MiniPanTrace.h"

#include "gui/FftTraceSmoothing.h"
#include "gui/MiniPanReslice.h"
#include "gui/NoiseFloorEstimator.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

namespace AetherSDR {

namespace {

// SpectrumTemporalAverage floors power at -120 dB, above a quiet band's noise
// in dBm, so power averages run this much hotter.
constexpr float kPowerBiasDb = 100.0f;

constexpr double kFloorTauSec = 1.0;
constexpr float kFloorSnapDb = 10.0f;      // a band or antenna change: jump, don't glide
constexpr float kMinRangeDb = 10.0f;
constexpr float kMaxRangeDb = 200.0f;
constexpr double kFrameSlackSec = 0.002;   // delivery jitter

std::span<float> spanOf(QVector<float>& bins)
{
    return {bins.data(), static_cast<std::size_t>(bins.size())};
}

} // namespace

void MiniPanTrace::setSettings(const MiniPanSettings::Display& settings)
{
    m_settings = settings;
    if (!m_settings.peakHold) {
        m_peaks.clear();
    }
    if (m_settings.average <= 0) {
        m_average.reset();
    }
}

void MiniPanTrace::reset()
{
    if (m_average) {
        m_average->reset();
    }
    m_peaks.clear();
    m_floorDbm.reset();
    m_nextViewSec = 0.0;
}

std::optional<MiniPanTrace::View> MiniPanTrace::process(
    const Frame& frame, double viewCenterMhz, double viewSpanMhz, int viewWidthPx, double nowSec)
{
    if (frame.bins.size() < 4 || !(frame.bandwidthMhz > 0.0) || !(viewSpanMhz > 0.0)) {
        return std::nullopt;
    }
    if (frame.panId != m_panId) {
        reset();   // another antenna, perhaps, on the same frequencies
        m_panId = frame.panId;
    }
    const double elapsedSec = std::max(0.0, nowSec - m_lastFrameSec);
    m_lastFrameSec = nowSec;

    QVector<float> bins = frame.bins;
    const double lowMhz = frame.centerMhz - frame.bandwidthMhz / 2.0;
    const double hzPerBin = frame.bandwidthMhz * 1.0e6 / static_cast<double>(bins.size() - 1);
    average(bins, lowMhz * 1.0e6, hzPerBin, elapsedSec);
    trackFloor(bins, elapsedSec);

    const bool due = nowSec + kFrameSlackSec >= m_nextViewSec;
    if (!due && !m_settings.peakHold) {
        return std::nullopt;
    }
    // Outside the source pan: this frame's minimum, not an invented level.
    const float padDbm = *std::min_element(bins.cbegin(), bins.cend());
    const double windowPoints = decombWindowPoints(hzPerBin, m_settings.decombHz);
    if (windowPoints > 0.0) {
        decombTrace(spanOf(bins), windowPoints, m_envelope, m_decombScratch);
    }
    holdPeaks(bins, lowMhz * 1.0e6, hzPerBin, elapsedSec);   // undrawn frames count too
    if (!due) {
        return std::nullopt;
    }
    // Paced from the schedule, not from this frame, so a limit that is not a
    // divisor of the source rate still averages out to it.
    // More than an interval behind, the schedule restarts from here.
    const double interval = 1.0 / m_settings.fps;
    m_nextViewSec += interval;
    if (m_nextViewSec <= nowSec) {
        m_nextViewSec = nowSec + interval;
    }

    const double viewLowMhz = viewCenterMhz - viewSpanMhz / 2.0;
    const auto toView = [&](QVector<float> source) {
        smooth(source, hzPerBin, (viewLowMhz - lowMhz) * 1.0e6, viewSpanMhz * 1.0e6, viewWidthPx);
        return MiniPan::resliceWindow(source, lowMhz, frame.bandwidthMhz, viewLowMhz, viewSpanMhz,
                                      MiniPan::kResliceOutputBins, padDbm);
    };
    View view{toView(bins), m_settings.peakHold ? toView(m_peaks) : QVector<float>{},
              frame.minDbm, frame.maxDbm};
    const bool floorPlaced = m_settings.floorAuto && m_floorDbm;
    const float floorFrac = static_cast<float>(m_settings.floorPosition) / 100.0f;
    const float top = static_cast<float>(m_settings.scaleMaxDbm);
    if (m_settings.scaleMaxFixed && floorPlaced) {
        // The fixed top always holds; the range stretches to put the floor in its
        // place. A top at or under the floor leaves no place for it.
        view.maxDbm = top;
        view.minDbm = top - std::clamp((top - *m_floorDbm) / floorFrac, kMinRangeDb, kMaxRangeDb);
    } else if (m_settings.scaleMaxFixed) {
        view.maxDbm = top;
        view.minDbm = std::min(view.minDbm, top - kMinRangeDb);
    } else if (floorPlaced) {
        const float range = frame.maxDbm - frame.minDbm;
        view.maxDbm = *m_floorDbm + range * floorFrac;
        view.minDbm = view.maxDbm - range;
    }
    return view;
}

void MiniPanTrace::average(QVector<float>& bins, double lowHz, double hzPerBin, double elapsedSec)
{
    if (m_settings.average <= 0) {
        m_average.reset();
        return;
    }
    if (!m_average || m_averageBins != bins.size()) {
        m_average.emplace(static_cast<std::size_t>(bins.size()));
        m_averageBins = static_cast<int>(bins.size());
    }
    const bool inDb = m_settings.weightedAverage;
    if (!inDb) {
        for (float& v : bins) {
            v = std::pow(10.0f, (v + kPowerBiasDb) / 10.0f);
        }
    }
    m_average->processFrame(spanOf(bins), m_settings.average, inDb, elapsedSec, lowHz, hzPerBin,
                            0, static_cast<std::size_t>(bins.size()));
    if (!inDb) {
        for (float& v : bins) {
            v -= kPowerBiasDb;
        }
    }
}

// FFT Smooth over the visible window only, sized in the mini-pan's own pixels.
void MiniPanTrace::smooth(QVector<float>& bins, double hzPerBin, double viewLowHz,
                          double viewSpanHz, int viewWidthPx)
{
    if (m_settings.smoothPx <= 0 || viewWidthPx < 2) {
        return;
    }
    const int half = static_cast<int>(
        std::lround(m_settings.smoothPx * viewSpanHz / viewWidthPx / hzPerBin));
    const double last = static_cast<double>(bins.size() - 1);
    const int from = static_cast<int>(
        std::clamp(std::floor(viewLowHz / hzPerBin) - half, 0.0, last));
    const int to = static_cast<int>(
        std::clamp(std::ceil((viewLowHz + viewSpanHz) / hzPerBin) + half, 0.0, last));
    if (half <= 0 || to <= from) {
        return;
    }
    const std::span<float> visible = spanOf(bins).subspan(
        static_cast<std::size_t>(from), static_cast<std::size_t>(to - from + 1));
    smoothFftTraceLinearPower(visible, visible, half, m_smoothScratch);
}

void MiniPanTrace::holdPeaks(const QVector<float>& bins, double lowHz, double hzPerBin,
                             double elapsedSec)
{
    if (!m_settings.peakHold) {
        m_peaks.clear();
        return;
    }
    // Follow a retuned pan by whole bins, so peaks stay on their frequencies. The
    // origin moves by the same amount, so the remainder never accumulates.
    const double shift = std::round((lowHz - m_peakLowHz) / hzPerBin);
    const qsizetype size = bins.size();
    if (m_peaks.size() != size || m_peakHzPerBin != hzPerBin
        || !(std::abs(shift) < static_cast<double>(size))) {
        m_peaks = bins;
        m_peakLowHz = lowHz;
        m_peakHzPerBin = hzPerBin;
        return;
    }
    if (const auto by = static_cast<qsizetype>(shift); by != 0) {
        QVector<float> moved = bins;   // newly visible bins start from this frame
        for (qsizetype i = std::max<qsizetype>(0, -by); i < std::min(size, size - by); ++i) {
            moved[i] = m_peaks[i + by];
        }
        m_peaks = std::move(moved);
        m_peakLowHz += shift * hzPerBin;
    }
    const float fall = static_cast<float>(m_settings.peakDecayDbPerSec * elapsedSec);
    for (qsizetype i = 0; i < size; ++i) {
        m_peaks[i] = std::max(bins[i], m_peaks[i] - fall);
    }
}

void MiniPanTrace::trackFloor(const QVector<float>& bins, double elapsedSec)
{
    if (!m_settings.floorAuto) {
        m_floorDbm.reset();
        return;
    }
    const float seen = estimateNoiseFloorDbm(
        std::span<const float>(bins.constData(), static_cast<std::size_t>(bins.size())));
    if (seen <= -500.0f) {
        return;   // no usable bins
    }
    if (!m_floorDbm || std::abs(seen - *m_floorDbm) > kFloorSnapDb) {
        m_floorDbm = seen;
        return;
    }
    const float alpha = static_cast<float>(-std::expm1(-elapsedSec / kFloorTauSec));
    *m_floorDbm += alpha * (seen - *m_floorDbm);
}

} // namespace AetherSDR
