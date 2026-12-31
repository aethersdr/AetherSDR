#pragma once

#include <QVector>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <utility>

namespace AetherSDR {

// Correct native Flex display transients without changing the row cadence.
// Pans can retain peaks at their old bin indices. Zooms can shift the
// background level while the radio changes the frequency resolution.
class WaterfallPanFilter {
public:
    QVector<float> process(const QVector<float>& raw, double lowMhz, double highMhz,
                           quint32 timecode, float msPerRow, float radioBlackRaw = 0.0f)
    {
        const double span = highMhz - lowMhz;
        if (raw.isEmpty() || !std::isfinite(span) || span <= 0.0) {
            *this = {};
            m_displayBlackRaw = radioBlackRaw;
            return raw;
        }

        const double binWidth = span / raw.size();
        const double shift = lowMhz - m_lowMhz;
        const bool consecutive = !m_clean.isEmpty() && timecode - m_timecode == 1u;
        const bool comparable = consecutive && raw.size() == m_clean.size()
            && std::abs(m_spanMhz - span) < binWidth * 0.5
            && std::abs(shift) < span;
        const bool moved = comparable && std::abs(shift) >= binWidth;
        const qsizetype offset = comparable ? std::llround(shift / binWidth) : 0;
        QVector<float> result = raw;
        constexpr float kFastRowMs = 100.0f;
        constexpr int kMaxZoomRows = 3;
        // One missing timecode breaks pan continuity. A resolution change
        // can still be verified independently from several RF landmarks.
        const bool missedRow = !m_clean.isEmpty() && timecode - m_timecode == 2u
            && msPerRow <= kFastRowMs;
        if (!consecutive && !missedRow) {
            m_zoomReference = {};
        } else if (!comparable) {
            const double previousWidth = m_spanMhz / m_clean.size();
            const bool overlapping = consecutive && m_zoomReference.rows > 0
                && (binWidth > previousWidth) == (previousWidth > m_zoomReference.binWidth());
            m_zoomReference = {m_clean, m_clean, m_lowMhz, m_spanMhz, overlapping};
            if (missedRow) {
                m_previous.clear();
            }
        }

        // A few rows can contain energy from both frequency grids. Normal
        // pan detection assumes equal bin widths throughout its reference.
        const bool zooming = !m_zoomReference.bins.isEmpty();
        bool levelStep = false;
        if (zooming) {
            const bool corrected = correctZoom(m_zoomReference, result, lowMhz, span, missedRow,
                                               msPerRow <= kFastRowMs);
            levelStep = corrected && m_zoomReference.rows == 0 && m_zoomReference.adjustLevel;
            if (!corrected || msPerRow > kFastRowMs || ++m_zoomReference.rows >= kMaxZoomRows) {
                m_zoomReference = {};
            }
            // The pan can advance at the new spacing before the zoom
            // finishes. Check this shift against the last corrected row.
            if (moved && std::abs(offset) > kPeakRadius) {
                const ZoomReference pan{m_clean, m_clean};
                const float floor = median(m_clean);
                if (gridVotes(pan, result, floor, 1.0, offset).dominant()) {
                    alignZoomRow(pan, result, floor, 1.0, offset, true);
                }
            }
        } else if (moved || (comparable && m_checkTail)) {
            correctPeaks(raw, result, shift / binWidth, moved);
        }
        const bool continuous = consecutive && msPerRow > 0 && msPerRow <= kFastRowMs;
        updateBlack(radioBlackRaw, msPerRow, continuous && (comparable || levelStep), levelStep);
        m_checkTail = !zooming && moved && msPerRow <= kFastRowMs;
        m_timecode = timecode;
        m_lowMhz = lowMhz;
        m_spanMhz = span;
        m_previous = comparable ? m_clean : QVector<float>{};
        m_previousOffset = offset;
        m_raw = raw;
        m_clean = result;
        return result;
    }

    float displayBlackRaw() const { return m_displayBlackRaw; }

private:
    // On the 6700 the first black estimate after a spacing change can
    // describe the transient rather than the settled background. Ignore
    // just that estimate, until a new one arrives or the hold expires.
    void updateBlack(float raw, float msPerRow, bool continuous, bool levelStep)
    {
        constexpr float kEstimatePeriodMs = 320.0f;
        constexpr float kMaxHoldMs = 400.0f;
        constexpr float kMinRowMs = 40.0f;
        constexpr float kBlackJumpRaw = 4.0f * 128.0f;
        if (!continuous || raw <= 0 || m_displayBlackRaw <= 0) {
            m_blackMs = 0;
        } else if (levelStep && raw != m_suspectBlackRaw) {
            // The 6700 updates the estimate about every 320 ms at both
            // 45 and 80 ms per row. Re-arm on a distinct zoom reversal.
            m_blackMs = kEstimatePeriodMs;
            m_suspectBlackRaw = 0;
        }
        if (m_blackMs > 0) {
            if (m_suspectBlackRaw == 0 && std::abs(raw - m_displayBlackRaw) >= kBlackJumpRaw) {
                m_suspectBlackRaw = raw;
                m_blackMs = kMaxHoldMs;
            }
            m_blackMs -= std::max(kMinRowMs, msPerRow);
            if (raw == m_suspectBlackRaw) {
                return;
            }
            if (m_suspectBlackRaw != 0) {
                m_blackMs = 0;
            }
        }
        m_suspectBlackRaw = 0;
        m_displayBlackRaw = raw;
    }

    struct ZoomReference {
        QVector<float> bins;  // Unmodified baseline for the level estimate.
        QVector<float> peaks; // Old-grid evidence for locating displaced energy.
        double lowMhz{0.0};
        double spanMhz{0.0};
        bool overlapping{false};
        int rows{0};
        qsizetype gridOffset{0};
        bool adjustLevel{true};

        double binWidth() const { return spanMhz / bins.size(); }
    };

    static float median(QVector<float> bins)
    {
        const auto middle = bins.begin() + bins.size() / 2;
        std::nth_element(bins.begin(), middle, bins.end());
        return *middle;
    }

    // Native Flex tiles change resolution in factors of two. Compare the
    // narrow tile with only its RF interval in the wider one. A new signal
    // outside that interval must not move the reference.
    bool correctZoom(ZoomReference& before, QVector<float>& bins,
                     double lowMhz, double span, bool missedRow, bool fast) const
    {
        const double oldWidth = before.binWidth();
        const double width = span / bins.size();
        const bool zoomOut = width > oldWidth;
        const double narrow = zoomOut ? before.spanMhz : span;
        const double wide = zoomOut ? span : before.spanMhz;
        const double coarse = std::max(width, oldWidth);
        const double fine = std::min(width, oldWidth);
        const double offset = zoomOut ? before.lowMhz - lowMhz : lowMhz - before.lowMhz;
        const qsizetype fineCount = zoomOut ? before.bins.size() : bins.size();
        const qsizetype coarseCount = zoomOut ? bins.size() : before.bins.size();
        // A fast zoom can cross two resolution boundaries between
        // consecutive timecodes, with no tile at the intervening spacing.
        const qsizetype ratio = coarse > 3.0 * fine ? 4 : 2;
        if (fineCount < ratio || coarseCount < 2 || fineCount / ratio > coarseCount
            || fineCount % ratio != 0 || coarseCount % 2 != 0
            || std::abs(coarse - ratio * fine) * coarseCount > coarse * 0.5
            || offset < 0.0 || offset + narrow > wide) {
            return false;
        }

        const qsizetype count = fineCount / ratio;
        const qsizetype start = std::clamp<qsizetype>(
            std::llround(offset / coarse), 0, coarseCount - count);
        const float previous = median(zoomOut ? before.bins : before.bins.sliced(start, count));
        const float current = median(zoomOut ? bins.sliced(start, count) : bins);
        const float correction = previous - current;

        // The 6700 dips on zoom-out and brightens on zoom-in. Ignore
        // jitter and cap corrections in Flex intensity units.
        const float excursion = zoomOut ? correction : -correction;
        constexpr float kMaxCorrection = 8.0f;
        constexpr float kLimit = 2 * kMaxCorrection;
        if (!zoomOut && fast && before.rows > 0 && before.adjustLevel && excursion > kLimit) {
            return correctSlopingRise(bins, previous);
        }
        if (std::abs(correction) > kLimit || (before.rows == 0 && excursion < -1.0f)) {
            return false;
        }
        // A zoom-out dip can briefly overshoot in the other direction.
        // Correct one small rebound only after the dip was observed.
        if (zoomOut && before.rows > 0 && before.adjustLevel && excursion <= -1.0f
            && excursion >= -3.0f) {
            shiftFloor(bins, current, correction);
        }

        const double scale = width / oldWidth;
        if (before.rows == 0 && !prepareGrid(before, bins.size(), lowMhz, width, previous)) {
            return false;
        }
        const double offsetBins = (lowMhz - before.lowMhz) / oldWidth;
        double shift = offsetBins - before.gridOffset;
        GridVotes votes = gridVotes(before, bins, previous, scale, shift);
        bool displaced = votes.dominant();
        if (missedRow && !gridVotes(before, bins, previous, scale, shift, 1).strong()) {
            return false;
        }
        // A new center may take effect before a pending change in spacing.
        // Compare the same carriers around both centers before moving them.
        if (before.rows > 0 && !displaced && excursion >= 1.0f) {
            ZoomReference moving = before;
            if (prepareGrid(moving, bins.size(), lowMhz, width, previous)
                && moving.gridOffset != before.gridOffset) {
                const double movedShift = offsetBins - moving.gridOffset;
                const GridVotes recentered = gridVotes(moving, bins, previous, scale, movedShift, 1);
                if (recentered.unanimous(4)) {
                    before = std::move(moving);
                    shift = movedShift;
                    votes = recentered;
                    displaced = true;
                }
            }
        }
        before.adjustLevel = before.adjustLevel && excursion >= 1.0f
            && (!zoomOut || before.rows < 2 || displaced);
        // Frequency spacing and background level need not settle together.
        // Large corrections and a change without a dip or rise both need
        // independent evidence from several separated carriers.
        const bool large = std::abs(correction) > kMaxCorrection;
        const bool needEvidence = before.rows == 0 && (ratio == 4 || !before.adjustLevel);
        if (large && !before.adjustLevel) {
            return false;
        }
        if ((large || needEvidence) && !displaced) {
            const GridVotes tight = gridVotes(before, bins, previous, scale, shift, 1);
            displaced = tight.unanimous();
            if (!displaced && !tight.mixed()) {
                // A fourfold jump can leave no usable carriers. Require the
                // two-step level shift across the shared band, and change
                // only the background when spacing cannot be confirmed.
                if (fast && !missedRow && ratio == 4 && before.rows == 0 && before.adjustLevel
                    && std::abs(excursion - kFourfoldFloorStep) <= kFloorStepTolerance
                    && matchesFloorStep(zoomOut ? before.bins : bins,
                                        zoomOut ? bins : before.bins, start, count)) {
                    shiftFloor(bins, current, correction);
                    return true;
                }
                return false;
            }
        }
        const float limit = large ? kLimit : kMaxCorrection;
        if (before.adjustLevel) {
            shiftFloor(bins, current, correction);
        }
        const bool oldGrid = (before.adjustLevel || needEvidence)
            && (displaced || gridVotes(before, bins, previous, scale, shift).dominant());
        if (oldGrid) {
            if (before.rows == 0) {
                removeCenterCopies(before, bins, previous, scale);
            }
            includeZoomPeaks(before, bins, previous, scale, shift);
        }
        const qsizetype panStep = std::llround((lowMhz - m_lowMhz) / width);
        alignZoomRow(before, bins, previous, scale, shift, oldGrid, panStep, votes.mixed());
        if (oldGrid && before.adjustLevel) {
            const float remapped = median(zoomOut ? bins.sliced(start, count) : bins);
            // Zooming can change which samples set the median. Keep the
            // combined adjustment inside the original gain limit.
            const float total = std::clamp(correction + previous - remapped,
                                           zoomOut ? 0.0f : -limit,
                                           zoomOut ? limit : 0.0f);
            shiftFloor(bins, remapped, total - correction);
        }
        return true;
    }

    // The first tile after a resolution change can carry the old spacing
    // around a new center. Flex places center one bin past the midpoint.
    bool prepareGrid(ZoomReference& before, qsizetype count, double lowMhz,
                     double width, float floor) const
    {
        if (before.rows == 0) {
            includePreviousPeaks(before.peaks, floor);
        }
        const qsizetype lastOffset = before.gridOffset;
        const double oldWidth = before.binWidth();
        const double gridLow = lowMhz + (count / 2 + 1) * (width - oldWidth);
        const qsizetype trim = (before.bins.size() - count) / 2;
        const qsizetype offset = std::llround((gridLow - before.lowMhz) / oldWidth);
        before.gridOffset = std::abs(offset - trim) <= kPeakRadius ? trim : offset;
        const qsizetype delta = before.gridOffset - lastOffset;
        if (delta == 0 && before.peaks.size() == count) {
            return true;
        }
        const qsizetype src = std::max<qsizetype>(0, delta);
        const qsizetype dst = std::max<qsizetype>(0, -delta);
        if (src >= before.peaks.size() || dst >= count) {
            return false;
        }
        QVector<float> centered(count, floor);
        std::copy_n(before.peaks.cbegin() + src,
                    std::min(before.peaks.size() - src, count - dst), centered.begin() + dst);
        before.peaks = std::move(centered);
        return true;
    }

    // A simultaneous center step can leave two copies even on the old
    // grid. Do not promote an unshifted copy into the new peak reference.
    void removeCenterCopies(const ZoomReference& before, QVector<float>& bins,
                            float floor, double scale) const
    {
        const qsizetype trim = (m_raw.size() - bins.size()) / 2;
        const bool nestedZoomIn = before.overlapping && scale < 1.0;
        if (before.gridOffset == trim && !nestedZoomIn) {
            return;
        }
        const qsizetype center = bins.size() / 2 + 1;
        const QVector<float> source = bins;
        for (qsizetype i = 0; i < bins.size(); ++i) {
            if (source[i] <= floor + kStrong || nearbyPeak(before.peaks, i, 1) >= floor + kGridPeak) {
                continue;
            }
            const qsizetype old = i + trim;
            // During successive zoom-ins a copy can still be at the
            // oldest spacing. Check for its carrier on the intermediate
            // grid before promoting it to the reference for the next row.
            const qsizetype mid = center + std::llround((i - center) / scale);
            if ((before.gridOffset != trim && old >= 0 && old < m_raw.size()
                 && nearbyPeak(m_raw, old, 1) > floor + kStrong)
                || (nestedZoomIn && mid >= 0 && mid < source.size()
                    && std::abs(mid - i) > kPeakRadius && nearbyPeak(source, mid) > floor + kStrong
                    && nearbyPeak(before.peaks, mid) > floor + kStrong)) {
                bins[i] = before.peaks[i];
            }
        }
    }

    static constexpr float kFourfoldFloorStep = 10.0f;
    static constexpr float kFloorStepTolerance = 1.0f;

    static bool matchesFloorStep(const QVector<float>& narrow, const QVector<float>& wide,
                                 qsizetype start, qsizetype count)
    {
        constexpr float kSectionTolerance = 1.5f;
        if (count < 128) {
            return false;
        }
        for (qsizetype part = 0; part < 4; ++part) {
            const qsizetype first = count * part / 4;
            const qsizetype length = count * (part + 1) / 4 - first;
            const QVector<float> coarse = wide.sliced(start + first, length);
            const float floor = median(coarse);
            const float fine = median(narrow.sliced(first * 4, length * 4));
            if (std::abs(fine - floor - kFourfoldFloorStep) > kSectionTolerance
                || std::ranges::count_if(coarse, [floor](float v) {
                    return std::abs(v - floor) >= 1.0f;
                }) < length / 4) {
                return false;
            }
        }
        return true;
    }

    // A second or third zoom-in tile on the 6700 can have a steep
    // background slope. A uniform gain step or localized rise must pass
    // through. Interpolate the measured floor to avoid vertical seams.
    static bool correctSlopingRise(QVector<float>& bins, float previous)
    {
        constexpr qsizetype kSections = 8;
        constexpr float kMinRise = 16.0f;
        constexpr float kMaxRise = 48.0f;
        constexpr float kSectionJitter = 1.0f;
        constexpr float kMinDrop = 2.0f;
        if (bins.size() < kSections * 32) {
            return false;
        }
        std::array<float, kSections> floor{};
        for (qsizetype j = 0; j < kSections; ++j) {
            const qsizetype first = j * bins.size() / kSections;
            floor[j] = median(bins.sliced(first, (j + 1) * bins.size() / kSections - first));
            const float rise = floor[j] - previous;
            if (rise < kMinRise || rise > kMaxRise
                || (j > 0 && floor[j] > floor[j - 1] + kSectionJitter)) {
                return false;
            }
        }
        if (floor.front() - floor.back() < kMinDrop) {
            return false;
        }
        for (qsizetype i = 0; i < bins.size(); ++i) {
            const double pos = std::clamp((i + 0.5) * kSections / bins.size() - 0.5,
                                          0.0, double(kSections - 1));
            const qsizetype j = std::min(qsizetype(pos), kSections - 2);
            const float local = std::lerp(floor[j], floor[j + 1], float(pos - j));
            shiftBin(bins[i], local, previous - local);
        }
        return true;
    }

    static void shiftBin(float& bin, float current, float correction)
    {
        // Keep detail near the floor. Fade the shift over more than its
        // maximum magnitude so bin ordering is preserved even on zoom-out.
        constexpr float kFadeStart = 5.0f;
        const float fadeWidth = std::max(10.0f, correction + 1.0f);
        const float weight = std::clamp(
            (current + kFadeStart + fadeWidth - bin) / fadeWidth, 0.0f, 1.0f);
        bin += weight * correction;
    }

    static void shiftFloor(QVector<float>& bins, float current, float correction)
    {
        for (float& bin : bins) {
            shiftBin(bin, current, correction);
        }
    }

    // On a 6700 a peak can still occupy its old index after the reported
    // bin width changes. Allow for a small center shift during anchored zoom.
    static constexpr qsizetype kPeakRadius = 5;
    static constexpr float kSupport = 10.0f;
    static constexpr float kStrong = 15.0f;
    static constexpr float kGridPeak = 12.0f;

    static float nearbyPeak(const QVector<float>& bins, qsizetype index,
                            qsizetype radius = kPeakRadius)
    {
        const qsizetype start = std::max<qsizetype>(0, index - radius);
        const qsizetype end = std::min(bins.size(), index + radius + 1);
        return *std::max_element(bins.cbegin() + start, bins.cbegin() + end);
    }

    // Preserve a carrier through a brief fade. The preceding row has the
    // same bin width, but a moving zoom anchor can change the first bin.
    void includePreviousPeaks(QVector<float>& peaks, float floor) const
    {
        const qsizetype start = std::max<qsizetype>(0, -m_previousOffset);
        const qsizetype end = std::min(peaks.size(), m_previous.size() - m_previousOffset);
        for (qsizetype i = start; i < end; ++i) {
            const float peak = m_previous[i + m_previousOffset];
            if (peak > floor + kSupport) {
                peaks[i] = std::max(peaks.at(i), peak);
            }
        }
    }

    struct GridVotes {
        int old{0};
        int current{0};
        int pairs{0};

        bool dominant() const { return old >= 3 && old >= 3 * current; }
        bool strong() const { return old >= 5 && old >= 4 * current; }
        bool unanimous(int minimum = 5) const { return old >= minimum && current == 0; }
        bool mixed() const { return pairs >= 3; }
    };

    // A 6700 can advertise the new spacing while the entire first row is
    // still on the old grid. Require several distinct peaks to favor the
    // old indices over their RF positions before moving a new carrier.
    static GridVotes gridVotes(const ZoomReference& reference, const QVector<float>& bins,
                               float floor, double scale, double shift,
                               qsizetype radius = kPeakRadius)
    {
        // Recentered references already account for the center step.
        // Allow only fractional-bin rounding when voting on a crowded band.
        if (reference.bins.size() != bins.size() || reference.gridOffset != 0) {
            radius = 1;
        }
        const qsizetype separation = scale == 1.0 ? 2 * kPeakRadius : radius + kPeakRadius;
        GridVotes votes;
        for (qsizetype i = 0; i < bins.size(); ++i) {
            const qsizetype rf = std::llround(i * scale + shift);
            if (i + reference.gridOffset < 0 || i + reference.gridOffset >= reference.bins.size()
                || bins[i] < floor + kGridPeak || std::abs(i - rf) <= separation
                || bins[i] < nearbyPeak(bins, i)) {
                continue;
            }
            const float old = nearbyPeak(reference.peaks, i, radius);
            const float aligned = rf >= 0 && rf < bins.size()
                ? nearbyPeak(reference.peaks, rf, radius) : floor;
            if (old > floor + kSupport && old > aligned + 4.0f) {
                ++votes.old;
                const qsizetype dest = std::llround((i - shift) / scale);
                if (dest >= 0 && dest < bins.size() && std::abs(i - dest) > 2 * kPeakRadius
                    && old > floor + kStrong && nearbyPeak(bins, dest, 2) > floor + kStrong) {
                    ++votes.pairs;
                }
            } else if (aligned > floor + kSupport && aligned > old + 4.0f) {
                ++votes.current;
            } else {
                continue;
            }
            i += kPeakRadius;
        }
        return votes;
    }

    // The first row can reveal a carrier absent from both earlier rows.
    // Later rows can contain both grids. Require a second observation at
    // the predicted frequency and protect established new-grid signals.
    static void includeZoomPeaks(ZoomReference& reference, const QVector<float>& bins,
                                 float floor, double scale, double shift)
    {
        const QVector<float> prior = reference.peaks;
        const bool mixed = reference.rows > 0;
        const float threshold = floor + (mixed ? kGridPeak : kStrong);
        for (qsizetype i = 0; i < bins.size(); ++i) {
            if (bins[i] <= threshold) {
                continue;
            }
            if (mixed) {
                const qsizetype rf = std::llround(i * scale + shift);
                const qsizetype dest = std::llround((i - shift) / scale);
                if (dest < 0 || dest >= bins.size() || nearbyPeak(bins, dest) <= threshold
                    || (rf >= 0 && rf < prior.size() && nearbyPeak(prior, rf) > threshold)) {
                    continue;
                }
            }
            reference.peaks[i] = std::max(prior[i], bins[i]);
        }
    }

    void alignZoomRow(const ZoomReference& reference, QVector<float>& bins,
                      float floor, double scale, double shift, bool oldGrid,
                      qsizetype panStep = 0, bool mixed = false) const
    {
        // Read only the received peaks. A restored peak must never supply
        // evidence for a second one elsewhere in the same row.
        const QVector<float>& before = reference.peaks;
        const QVector<float> source = bins;
        constexpr float kMargin = 7.0f;
        const qsizetype center = bins.size() / 2 + 1;
        const qsizetype centerStep = std::llround(shift + center * (scale - 1.0));

        for (qsizetype i = 0; i < bins.size(); ++i) {
            const double position = i * scale + shift;
            qsizetype rf = std::llround(position);
            if (std::abs(i - rf) <= (oldGrid && scale != 1.0 ? 1 : kPeakRadius)) {
                continue;
            }

            // The noise floor also varies across the band. Move quiet bins
            // with their grid so that a slope in the floor stays in place.
            if (oldGrid && rf >= 0 && rf < before.size()
                && source[i] <= floor + kMargin && source[rf] <= floor + kMargin) {
                bins[i] = source[rf];
            }

            // Keep the strongest old sample in each wider output bin,
            // including narrow carriers between output bin centers.
            if (scale > 1.0 && rf > 0 && rf < before.size() - 1) {
                const qsizetype half = std::llround(scale * 0.5);
                const qsizetype start = rf - half + (position >= rf ? 1 : 0);
                for (qsizetype k = std::max<qsizetype>(0, start);
                     k < std::min(before.size(), start + 2 * half); ++k) {
                    if (before[k] > before[rf]) {
                        rf = k;
                    }
                }
            }
            const bool covered = rf >= 0 && rf < before.size();
            const float aligned = covered ? before[rf] : floor;
            const qsizetype shifted = i + centerStep;
            // On the second row we have an observation on each grid.
            // Reject a copy only if both were quiet at its apparent RF.
            // In a mixed tile the corrected row can also confirm a fading
            // carrier at its true frequency.
            const qsizetype previous = i + panStep;
            const qsizetype base = rf + reference.gridOffset;
            const bool quietOnBoth = reference.rows == 1 && scale < 1.0
                && base >= 0 && base < reference.bins.size()
                && previous >= 0 && previous < m_clean.size()
                && nearbyPeak(reference.bins, base, 1) < floor + kGridPeak
                && nearbyPeak(m_clean, previous, 2) < floor + kGridPeak;
            if (quietOnBoth && source[i] > floor + kStrong && std::abs(shifted - rf) > kPeakRadius
                && shifted >= 0 && shifted < before.size()) {
                const qsizetype dest = std::llround((shifted - shift) / scale);
                const qsizetype last = dest + panStep;
                const bool prior = nearbyPeak(before, shifted, 1) > floor + kStrong;
                const bool paired = dest >= 0 && dest < source.size()
                    && nearbyPeak(source, dest, 2) > floor + kStrong;
                const bool established = mixed && last >= 0 && last < m_clean.size()
                    && nearbyPeak(m_clean, last, 2) > floor + kStrong;
                if (prior && (established || paired || dest < 0 || dest >= source.size())) {
                    bins[i] = reference.bins[base];
                    continue;
                }
            }
            if (source[i] > std::max(floor, aligned) + kMargin) {
                // A shorter tile can trim a real carrier out of the
                // recentered grid. Check the full tile, allowing for
                // rounding to either side of a wider bin.
                const qsizetype original = std::llround(position) + reference.gridOffset;
                if (reference.rows == 0 && scale > 1.0 && (!oldGrid || mixed)
                    && original >= 0 && original < reference.bins.size()
                    && nearbyPeak(reference.bins, original, std::llround(scale / 2)) > floor + kGridPeak) {
                    continue;
                }
                if (!oldGrid && reference.rows == 0 && covered && scale < 1.0
                    && nearbyPeak(before, rf, 1) > floor + kGridPeak) {
                    continue;
                }
                float oldPeak = nearbyPeak(before, i);
                // A center step can also move the old grid. Within the
                // current coverage require a matching peak at the true RF.
                if (reference.rows > 0 && std::abs(centerStep) > kPeakRadius
                    && shifted >= 0 && shifted < before.size() && covered) {
                    const float candidate = nearbyPeak(before, shifted, 1);
                    const qsizetype dest = std::llround((shifted - shift) / scale);
                    if (candidate > std::max(floor + kStrong, nearbyPeak(before, rf, 1) + kMargin)
                        && (dest < 0 || dest >= source.size()
                            || (nearbyPeak(source, dest, 2) > floor + kStrong
                                && nearbyPeak(before, rf, 2) < floor + kSupport
                                && source[i] > floor + kStrong))) {
                        oldPeak = std::max(oldPeak, candidate);
                    }
                }
                if (oldPeak > std::max(floor, aligned) + kMargin
                    && (oldPeak > floor + kStrong || source[i] <= oldPeak + 12.0f)) {
                    const qsizetype old = rf + reference.gridOffset;
                    bins[i] = old >= 0 && old < reference.bins.size() ? reference.bins[old] : floor;
                }
            } else if (covered && aligned > std::max(source[i], floor) + kMargin) {
                // Restore only energy still present at the old index,
                // bounded by its last measured strength at this frequency.
                // During a moving zoom, a carrier can match two different
                // centers. Do not restore it a second time in a place
                // where both preceding tiles were quiet.
                const qsizetype other = rf + centerStep;
                if (mixed && quietOnBoth && std::abs(centerStep) > kPeakRadius
                    && other >= 0 && other < before.size() && nearbyPeak(before, other, 1) > floor + kStrong) {
                    continue;
                }
                const float measured = std::min(aligned, nearbyPeak(source, rf));
                if (measured > std::max(source[i], floor) + kMargin) {
                    bins[i] = measured;
                }
            }
        }
    }

    // The old-position match has one bin of slack. Follow that station
    // from its measured bin, excluding the candidate itself as evidence.
    bool stationMoved(const QVector<float>& raw, qsizetype candidate, qsizetype stepFloor,
                      qsizetype stepCeil, float threshold) const
    {
        for (qsizetype old = candidate - 1; old <= candidate + 1; ++old) {
            if (old < 0 || old >= m_clean.size() || m_clean[old] <= threshold) {
                continue;
            }
            for (qsizetype bin = old - stepCeil; bin <= old - stepFloor; ++bin) {
                if (bin != candidate && bin >= 0 && bin < raw.size() && raw[bin] > threshold) {
                    return true;
                }
            }
        }
        return false;
    }

    void correctPeaks(const QVector<float>& raw, QVector<float>& result,
                      double step, bool moved) const
    {
        const qsizetype count = raw.size();
        const qsizetype offset = std::llround(step);
        const qsizetype stepFloor = static_cast<qsizetype>(std::floor(step));
        const qsizetype stepCeil = static_cast<qsizetype>(std::ceil(step));
        const float mean = std::accumulate(m_raw.cbegin(), m_raw.cend(), 0.0) / count;
        // A reversal must not treat a previously removed copy as a source.
        const QVector<float>& source = moved ? m_clean : m_raw;
        // Some pan steps arrive one row before the samples move. Only
        // reproject when at least five peaks agree and none favor the
        // announced center. A mixed row needs per-peak checks instead.
        const bool stale = moved && std::abs(offset) > 2 * kPeakRadius
            && gridVotes({m_clean, m_clean}, raw, mean, 1.0, offset, 1).unanimous();
        for (qsizetype i = 0; i < count; ++i) {
            if (!moved && m_raw[i] == m_clean[i]) {
                continue;
            }
            // Allow one bin for fractional center steps. At a newly exposed
            // edge there is no earlier RF sample, so use the tile mean.
            float oldPeak = nearbyPeak(source, i, 1);
            const qsizetype rf = i + offset;
            constexpr float kPeakMargin = 6.0f; // Flex tile intensity units
            if (stale && rf >= 0 && rf < count) {
                // Move only supported peaks. A new signal without a
                // prior match could already be on the announced grid.
                const bool fromOld = raw[i] <= mean + kSupport || oldPeak > mean + kPeakMargin;
                const bool toNew = raw[rf] <= mean + kSupport
                    || nearbyPeak(m_clean, rf, 2) > mean + kSupport;
                if (fromOld && toNew) {
                    result[i] = raw[rf];
                    continue;
                }
            }
            const float aligned = rf >= 0 && rf < count ? m_clean[rf] : mean;
            // A fade or a preceding correction can weaken the reference.
            // Check both preceding rows at the true frequency before
            // accepting another observation of a displaced peak.
            const qsizetype earlier = rf + m_previousOffset;
            if (moved && std::abs(offset) > 2 * kPeakRadius && raw[i] > mean + kSupport
                && rf >= 0 && rf < count && nearbyPeak(m_clean, rf, 2) < mean + kSupport
                && (earlier < 0 || earlier >= m_previous.size()
                    || nearbyPeak(m_previous, earlier, 2) < mean + kSupport)) {
                const qsizetype previous = i + m_previousOffset;
                if (oldPeak > mean + 5.0f && previous >= 0 && previous < m_previous.size()) {
                    oldPeak = std::max(oldPeak, nearbyPeak(m_previous, previous, 1));
                }
                const qsizetype dest = i - offset;
                if (dest >= 0 && dest < count && nearbyPeak(raw, dest, 1) > mean + kGridPeak) {
                    oldPeak = std::max(oldPeak, nearbyPeak(m_raw, i, 1));
                }
            }
            const float peak = std::min(raw[i], oldPeak);
            if (peak <= std::max(mean, aligned) + kPeakMargin) {
                continue;
            }
            // A two-bin rounded step can move a carrier just one bin,
            // inside the old-position window. Preserve that match at RF.
            const qsizetype adjacent = i + (offset > 0 ? 1 : -1);
            if (std::abs(offset) == 2 && peak <= m_clean.value(adjacent, mean) + kPeakMargin) {
                continue;
            }
            // A new station one pan step away may be suppressed once.
            // Trust its previous raw sample only on a steady drag where
            // the other station also moved. Either RF bin can match.
            if (moved && (m_previousOffset == stepFloor || m_previousOffset == stepCeil)) {
                const float prior = std::max(m_raw.value(i + stepFloor, mean),
                                             m_raw.value(i + stepCeil, mean));
                if (peak <= prior + kPeakMargin
                    && stationMoved(raw, i, stepFloor, stepCeil, mean + kPeakMargin)) {
                    continue;
                }
            }
            result[i] = aligned;
        }
    }

    ZoomReference m_zoomReference;
    float m_displayBlackRaw{0.0f};
    float m_suspectBlackRaw{0.0f};
    float m_blackMs{0};
    QVector<float> m_previous;
    qsizetype m_previousOffset{0};
    QVector<float> m_raw;
    QVector<float> m_clean;
    double m_lowMhz{0.0};
    double m_spanMhz{0.0};
    quint32 m_timecode{0};
    bool m_checkTail{false};
};

} // namespace AetherSDR
