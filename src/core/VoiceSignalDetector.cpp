#include "VoiceSignalDetector.h"
#include "LogManager.h"

#include <QStringView>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {
    // Minimum width for a detected region to be considered a voice signal.
    constexpr double kVoiceMinHz = 1800.0;

    // Upper bound for voice signals.  Regions wider than this cannot be voice —
    // they are wideband interference (OTH radar, broadcast splatter, etc.) and
    // are emitted as a single QRM entry at the region center.
    constexpr double kVoiceMaxHz = 8000.0;

    // Region boundary: bins at least this far above the EMA floor are included
    // in the contiguous-region scan.  6 dB keeps the region edges accurate.
    constexpr float kThresholdDb = 6.0f;

    // Minimum peak above the EMA floor for a region to be REPORTED.
    // A region can be found at 6 dB but only shown when its peak is ≥ 13 dB —
    // this filters broad noise bumps that barely exceed the boundary threshold
    // while retaining weak-but-genuine voice signals that have a clear peak.
    constexpr float kMinPeakAboveFloorDb = 13.0f;

    // Percentile used for noise floor.  10th is more robust on crowded bands.
    constexpr int kNoisePctile = 10;

    // Gap-fill window: max of this many Hz either side of each bin.
    // Bridges the natural gaps in SSB speech without merging narrow digital signals
    // (CW ~50 Hz, FT8 ~50 Hz) whose expanded footprint still falls under kVoiceMinHz.
    constexpr double kFillHz = 400.0;
}

bool isVoiceSegmentLabel(const QString& label)
{
    // IARU and SSA use ALL and ALLA for all modes. Match the first
    // token so qualifiers survive without treating FM CALL as all modes.
    const QStringView mode = QStringView(label).left(label.indexOf(u'/'));
    const QStringView token = mode.left(mode.indexOf(u' '));
    return token == u"ALL" || token == u"ALLA" ||
           label.contains(QStringLiteral("PHONE"))  ||
           label.contains(QStringLiteral("SSB"))    ||
           label.contains(QStringLiteral("USB"))    ||
           label.contains(QStringLiteral("AM"))     ||
           label.contains(QStringLiteral("FM/RPT"));
}

struct VoiceSignalDetector::Frame {
    const QVector<float>& binsDbm;
    double startMhz;
    double bandwidthMhz;
    double hzPerBin;
    float noiseFloor;
};

void VoiceSignalDetector::tryAppend(const Frame& frame, QVector<DetectedVoiceSignal>& results,
                                    int lo, int hi, const QString& mode)
{
    if (lo > hi) { return; }
    const auto& [binsDbm, startMhz, bandwidthMhz, hzPerBin, noiseFloor] = frame;
    const qsizetype N = binsDbm.size();
    const auto peakIt = std::max_element(binsDbm.constBegin() + lo,
                                         binsDbm.constBegin() + hi + 1);
    const float pk = *peakIt;
    if (pk < noiseFloor + kMinPeakAboveFloorDb) {
        qCDebug(lcSHistory,
            "  sub-region @ %.4f MHz: peak=%.1f dBm — rejected (< floor+%.0f dB)",
            startMhz + (lo / static_cast<double>(N)) * bandwidthMhz,
            static_cast<double>(pk),
            static_cast<double>(kMinPeakAboveFloorDb));
        return;
    }
    const double segWidthHz = (hi - lo + 1) * hzPerBin;
    // The peak bin identifies the brightest part of the signal without the
    // frequency bias introduced by the sliding-max extension.
    const int peakBin = static_cast<int>(peakIt - binsDbm.constBegin());
    const double rawFreqMhz = startMhz + (peakBin + 0.5) / N * bandwidthMhz;
    double fMhz;
    if (segWidthHz < kVoiceMinHz) {
        // Narrow carrier / QRM tone: use raw peak bin — QRM tones live
        // anywhere and kHz snapping would misplace them.
        fMhz = rawFreqMhz;
    } else {
        // Snap toward the carrier, which is typically on a whole kHz. A USB peak
        // more than 1 kHz above its carrier reports 1 kHz high; a passband-bias
        // fix would break the more common case of a peak under 700 Hz.
        fMhz = mode == QStringLiteral("USB")
            ? std::floor(rawFreqMhz * 1000.0) / 1000.0
            : std::ceil (rawFreqMhz * 1000.0) / 1000.0;
    }
    qCDebug(lcSHistory,
        "  DETECTED: %.4f MHz  %s  peak=%.1f dBm (%s)  width=%.0f Hz%s",
        fMhz, qPrintable(mode),
        static_cast<double>(pk), qPrintable(sLabel(pk)),
        static_cast<double>(segWidthHz),
        segWidthHz < kVoiceMinHz ? " [narrow/QRM candidate]" : "");
    results.append({fMhz, pk, mode, segWidthHz});
}

QVector<DetectedVoiceSignal> VoiceSignalDetector::detect(
    const QVector<float>& binsDbm,
    double centerMhz,
    double bandwidthMhz,
    const QVector<QPair<double, double>>& voiceRangesMhz,
    std::optional<float> rollingNoiseFloorDbm,
    const QString& sliceMode)
{
    QVector<DetectedVoiceSignal> results;
    const int N = binsDbm.size();
    if (N < 20 || bandwidthMhz <= 0.0) { return results; }

    const double hzPerBin = bandwidthMhz * 1.0e6 / N;
    const double startMhz = centerMhz - bandwidthMhz / 2.0;

    // ── Noise floor ───────────────────────────────────────────────────────
    // Prefer caller-supplied rolling average (EMA across ~10 frames) over the
    // per-frame 10th-percentile estimate to reduce the effect of transient QRM.
    float noiseFloor;
    if (rollingNoiseFloorDbm) {
        noiseFloor = *rollingNoiseFloorDbm;
    } else {
        m_percentileScratch.resizeForOverwrite(N);
        std::copy(binsDbm.cbegin(), binsDbm.cend(), m_percentileScratch.begin());
        const auto pctIt = m_percentileScratch.begin() + N * kNoisePctile / 100;
        std::nth_element(m_percentileScratch.begin(), pctIt, m_percentileScratch.end());
        noiseFloor = *pctIt;
    }
    const Frame frame{binsDbm, startMhz, bandwidthMhz, hzPerBin, noiseFloor};
    const float threshold = noiseFloor + kThresholdDb;

    qCDebug(lcSHistory,
        "S-History: center=%.3f MHz  bw=%.3f MHz  bins=%d  hz/bin=%.1f  "
        "noise=%.1f dBm  thr=%.1f dBm  ranges=%d",
        centerMhz, bandwidthMhz, N, hzPerBin,
        static_cast<double>(noiseFloor), static_cast<double>(threshold),
        static_cast<int>(voiceRangesMhz.size()));

    // ── Voice-range mask ──────────────────────────────────────────────────
    // Supplied ranges mask voice-width regions even when none overlaps the pan;
    // only an empty list leaves the whole pan open. A range that misses every
    // bin center cannot set the mask, so it is skipped.
    if (!voiceRangesMhz.isEmpty()) {
        const double firstBinMhz = startMhz + 0.5 / N * bandwidthMhz;
        const double lastBinMhz = startMhz + (N - 0.5) / N * bandwidthMhz;
        m_panRangesScratch.clear();
        for (const auto& r : voiceRangesMhz) {
            if (r.second >= firstBinMhz && r.first <= lastBinMhz) { m_panRangesScratch.append(r); }
        }
        m_inVoiceScratch.fill(false, N);
        for (int j = 0; j < N && !m_panRangesScratch.isEmpty(); ++j) {
            const double f = startMhz + (j + 0.5) / N * bandwidthMhz;
            for (const auto& r : m_panRangesScratch) {
                if (f >= r.first && f <= r.second) { m_inVoiceScratch[j] = true; break; }
            }
        }
    }

    // ── Sliding-max fill ──────────────────────────────────────────────────
    // SSB speech has natural spectral gaps (unvoiced consonants, pauses).
    // A sliding max across ±kFillHz bridges those gaps so the contiguous-
    // region detector sees the full 2-3 kHz footprint instead of fragments.
    // Narrow digital signals (CW, FT8) expand by ≤ 2×kFillHz, keeping
    // their total below kVoiceMinHz when kFillHz < (kVoiceMinHz / 2).
    // A deque of bin indices, levels falling front to back, gives each window
    // max in O(N).
    const int fillBins = std::max(1, static_cast<int>(kFillHz / hzPerBin));
    const int reach = std::min(fillBins, N - 1);
    m_filledScratch.resizeForOverwrite(N);
    m_windowScratch.resizeForOverwrite(N);
    int* const window = m_windowScratch.data();
    int head = 0;
    int tail = 0;
    int nextBin = 0;
    for (int j = 0; j < N; ++j) {
        for (const int last = std::min(N - 1, j + reach); nextBin <= last; ++nextBin) {
            while (tail > head && binsDbm[window[tail - 1]] <= binsDbm[nextBin]) { --tail; }
            window[tail++] = nextBin;
        }
        while (window[head] < j - reach) { ++head; }
        m_filledScratch[j] = binsDbm[window[head]];
    }

    // ── Contiguous-region detection on the filled spectrum ────────────────
    // The voice-range mask is applied at REGION level for voice-width signals only.
    // Narrow carriers (QRM tones) are scanned across the full visible spectrum
    // because interference does not respect band-plan boundaries.
    int i = 0;
    while (i < N) {
        if (m_filledScratch[i] < threshold) { ++i; continue; }

        const int start = i;
        while (i < N && m_filledScratch[i] >= threshold) { ++i; }
        const int end = i - 1;

        const double widthHz = (end - start + 1) * hzPerBin;
        const bool   isNarrow = (widthHz < kVoiceMinHz);

        // Voice-width signals: honour the band-plan voice allocation filter.
        // Narrow carrier QRM bypasses it — it can sit anywhere in the pan.
        if (!isNarrow && !voiceRangesMhz.isEmpty()) {
            bool anyInVoice = false;
            for (int j = start; j <= end && !anyInVoice; ++j) { anyInVoice = m_inVoiceScratch[j]; }
            if (!anyInVoice) {
                qCDebug(lcSHistory,
                    "  region @ %.4f MHz: width=%.0f Hz — outside voice allocation, skipped",
                    startMhz + (start / static_cast<double>(N)) * bandwidthMhz, widthHz);
                continue;
            }
        }

        // Use caller-supplied slice mode when it is USB or LSB; otherwise fall
        // back to the energy-asymmetry heuristic (useful for AM/FM pans).
        const bool callerKnowsMode = (sliceMode == QStringLiteral("USB") ||
                                      sliceMode == QStringLiteral("LSB"));
        QString mode;
        if (callerKnowsMode) {
            mode = sliceMode;
        } else {
            float lowerE = 0.0f, upperE = 0.0f;
            const int mid = (start + end) / 2;
            for (int j = start; j <= mid; ++j) { lowerE += binsDbm[j] - noiseFloor; }
            for (int j = mid+1; j <= end; ++j) { upperE += binsDbm[j] - noiseFloor; }
            mode = (lowerE >= upperE) ? QStringLiteral("USB") : QStringLiteral("LSB");
        }

        const bool isUsb = (mode == QStringLiteral("USB"));
        if (isNarrow) {
            // Narrow carrier (continuous tone, staggered OFDM QRM, etc.):
            // one entry at its peak bin.
            tryAppend(frame, results, start, end, mode);
        } else if (widthHz > kVoiceMaxHz) {
            // Wideband interference (OTH radar, broadcast splatter, etc.) is too
            // wide to be voice: one entry at the region center, tracked as a
            // single QRM source.
            const float pk = *std::max_element(binsDbm.constBegin() + start,
                                               binsDbm.constBegin() + end + 1);
            if (pk >= noiseFloor + kMinPeakAboveFloorDb) {
                const int   centerBin = (start + end) / 2;
                const double fMhz = startMhz + (centerBin + 0.5) / N * bandwidthMhz;
                qCDebug(lcSHistory,
                    "  WIDEBAND: %.4f MHz  peak=%.1f dBm (%s)  width=%.0f Hz [QRM candidate]",
                    fMhz, static_cast<double>(pk), qPrintable(sLabel(pk)), widthHz);
                results.append({fMhz, pk, mode, widthHz});
            }
        } else {
            // Voice-width signal (1.8–8 kHz).
            // Natural SSB rolloff: USB is strongest on the left (carrier edge) and
            // weakens toward the right; LSB is the mirror.  A single station, even
            // a wide one, becomes ONE marker.  A second marker is only emitted when
            // there is a genuine secondary station: a valley followed by a new peak
            // rising ≥ kSplitValleyDb above the valley floor.
            constexpr float kSplitValleyDb = 8.0f;

            // Fill-corrected carrier-edge boundaries.
            const int adjLo = isUsb ? std::min(start + fillBins, end) : start;
            const int adjHi = isUsb ? end : std::max(end - fillBins, start);

            // Locate the primary (global) peak.
            const auto primIt  = std::max_element(binsDbm.constBegin() + adjLo,
                                                   binsDbm.constBegin() + adjHi + 1);
            const int  primBin = static_cast<int>(primIt - binsDbm.constBegin());

            // Search for a valley + secondary peak on the far side of the primary.
            const int sLo = isUsb ? (primBin + 1) : adjLo;
            const int sHi = isUsb ? adjHi          : (primBin > adjLo ? primBin - 1 : adjLo);

            int splitAt = -1;
            if (sLo < sHi) {
                const auto valleyIt  = std::min_element(binsDbm.constBegin() + sLo,
                                                         binsDbm.constBegin() + sHi + 1);
                const int   valleyBin = static_cast<int>(valleyIt - binsDbm.constBegin());
                const float valleyDb  = *valleyIt;

                const int p2Lo = isUsb ? (valleyBin + 1) : sLo;
                const int p2Hi = isUsb ? sHi : (valleyBin > sLo ? valleyBin - 1 : sLo);
                if (p2Lo <= p2Hi) {
                    const float p2Peak = *std::max_element(binsDbm.constBegin() + p2Lo,
                                                            binsDbm.constBegin() + p2Hi + 1);
                    if (p2Peak >= valleyDb + kSplitValleyDb) {
                        splitAt = valleyBin;
                    }
                }
            }

            if (splitAt < 0) {
                // Single station: one marker at the carrier edge.
                tryAppend(frame, results, adjLo, adjHi, mode);
            } else if (isUsb) {
                tryAppend(frame, results, adjLo, splitAt - 1, mode);
                tryAppend(frame, results, splitAt + 1, adjHi, mode);
            } else {
                tryAppend(frame, results, splitAt + 1, adjHi, mode);
                tryAppend(frame, results, adjLo, splitAt - 1, mode);
            }
        }
    }

    if (results.isEmpty()) {
        qCDebug(lcSHistory, "  no voice-width signals found in this frame");
    }

    return results;
}

QString sLabel(float dbm)
{
    if (dbm >= -73.0f) {
        const int plus = static_cast<int>(std::ceil(dbm + 73.0f));
        return plus > 0 ? QString("S9+%1").arg(plus) : QStringLiteral("S9");
    }
    int sNum = static_cast<int>(std::ceil((dbm + 127.0f) / 6.0f));
    sNum = std::clamp(sNum, 0, 9);
    return QString("S%1").arg(sNum);
}

} // namespace AetherSDR
